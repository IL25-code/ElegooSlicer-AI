// SPDX-License-Identifier: AGPL-3.0-only
//! `--http`: the same MCP server over Streamable HTTP, for clients that only take a URL.
//! Guards, since a TCP port has no "same Windows user" check like the pipe: loopback address only,
//! a bearer token (the core's own token file, readable by this user only), and rmcp's Host check
//! (loopback names only, against DNS rebinding) and Origin check (any Origin is refused, so a web
//! page in a browser can't call it).

use std::convert::Infallible;
use std::net::SocketAddr;
use std::sync::Arc;
use std::time::Duration;

use bytes::Bytes;
use http_body_util::{BodyExt, Full, combinators::BoxBody};
use hyper::body::Incoming;
use hyper::{Request, Response, StatusCode, header};
use hyper_util::rt::TokioIo;
use rmcp::transport::streamable_http_server::session::local::LocalSessionManager;
use rmcp::transport::streamable_http_server::{StreamableHttpServerConfig, StreamableHttpService};

use crate::adapter::{Adapter, Config};
use crate::core::read_token;

pub const PATH: &str = "/mcp";

/// `127.0.0.1:<port>` or `[::1]:<port>`; anything that isn't loopback is refused.
pub fn parse_addr(s: &str) -> Result<SocketAddr, String> {
    let addr: SocketAddr = s
        .parse()
        .map_err(|_| format!("--http wants 127.0.0.1:<port>, got {s:?}"))?;
    if !addr.ip().is_loopback() {
        return Err(format!(
            "--http only listens on a loopback address, not {}",
            addr.ip()
        ));
    }
    Ok(addr)
}

/// `Authorization: Bearer <token>`, compared in constant time so timing doesn't leak the token.
pub fn authorized(header: Option<&str>, token: &str) -> bool {
    let Some(given) = header.and_then(|h| h.strip_prefix("Bearer ")) else {
        return false;
    };
    let (a, b) = (given.trim().as_bytes(), token.as_bytes());
    !b.is_empty()
        && a.len() == b.len()
        && a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

fn plain(status: StatusCode, text: &'static str) -> Response<BoxBody<Bytes, Infallible>> {
    let mut res = Response::new(Full::new(Bytes::from_static(text.as_bytes())).boxed());
    *res.status_mut() = status;
    if status == StatusCode::UNAUTHORIZED {
        res.headers_mut().insert(
            header::WWW_AUTHENTICATE,
            header::HeaderValue::from_static("Bearer"),
        );
    }
    res
}

pub async fn serve(addr: SocketAddr, cfg: Config) -> Result<(), String> {
    let token: Arc<str> = read_token(&cfg.token_file)
        .map_err(|e| e.to_string())?
        .into();
    if token.is_empty() {
        return Err(format!("token file {} is empty", cfg.token_file.display()));
    }
    let listener = tokio::net::TcpListener::bind(addr)
        .await
        .map_err(|e| format!("cannot listen on {addr}: {e}"))?;
    let bound = listener.local_addr().map_err(|e| e.to_string())?;
    // shortcut: one Adapter (one core connection) for every HTTP session, because an Adapter keeps
    // itself alive through its event task and one per session would leak; progress and resource
    // updates go to the latest client. Fine for one local user; break that cycle to serve several.
    let adapter = Adapter::new(cfg);
    let mcp = StreamableHttpService::new(
        move || Ok(adapter.clone()),
        Arc::new(LocalSessionManager::default()),
        StreamableHttpServerConfig::default().enforce_origin_validation(),
    );
    // The slicer and the tests read the port from this line.
    eprintln!("aislicer-mcp: serving MCP on http://{bound}{PATH}");
    loop {
        let stream = match listener.accept().await {
            Ok((stream, _)) => stream,
            Err(e) => {
                eprintln!("aislicer-mcp: accept failed: {e}");
                tokio::time::sleep(Duration::from_millis(100)).await;
                continue;
            }
        };
        let (mcp, token) = (mcp.clone(), token.clone());
        tokio::spawn(async move {
            let svc = hyper::service::service_fn(move |req: Request<Incoming>| {
                let (mcp, token) = (mcp.clone(), token.clone());
                async move {
                    if req.uri().path() != PATH {
                        return Ok::<_, Infallible>(plain(
                            StatusCode::NOT_FOUND,
                            "not found; the MCP endpoint is /mcp",
                        ));
                    }
                    let auth = req
                        .headers()
                        .get(header::AUTHORIZATION)
                        .and_then(|v| v.to_str().ok());
                    if !authorized(auth, &token) {
                        return Ok(plain(
                            StatusCode::UNAUTHORIZED,
                            "missing or wrong bearer token",
                        ));
                    }
                    Ok(mcp.handle(req).await)
                }
            });
            if let Err(e) = hyper::server::conn::http1::Builder::new()
                // A client that never finishes its headers must not hold the connection forever.
                .timer(hyper_util::rt::TokioTimer::new())
                .header_read_timeout(Duration::from_secs(10))
                .serve_connection(TokioIo::new(stream), svc)
                .await
            {
                eprintln!("aislicer-mcp: HTTP connection: {e}");
            }
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_loopback_addresses() {
        assert!(parse_addr("127.0.0.1:8765").is_ok());
        assert!(parse_addr("[::1]:8765").is_ok());
        assert!(parse_addr("0.0.0.0:8765").is_err());
        assert!(parse_addr("192.168.1.5:8765").is_err());
        assert!(
            parse_addr("localhost:8765").is_err(),
            "names are not resolved"
        );
    }

    #[test]
    fn bearer_token_must_match_exactly() {
        assert!(authorized(Some("Bearer abc"), "abc"));
        assert!(!authorized(Some("Bearer abd"), "abc"));
        assert!(!authorized(Some("Bearer ab"), "abc"));
        assert!(!authorized(Some("abc"), "abc"));
        assert!(!authorized(None, "abc"));
        assert!(
            !authorized(Some("Bearer "), ""),
            "an empty token never authorizes"
        );
    }
}
