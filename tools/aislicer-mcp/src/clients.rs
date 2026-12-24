// SPDX-License-Identifier: AGPL-3.0-only
//! `--detect`, `--register <client>`, `--unregister <client>`: add this adapter as the stdio MCP
//! server "elegooslicer" to an AI app's user config, or take it out again (the Windows installer
//! calls these). Only our own entry is touched: other settings and their order stay, the old file is
//! copied to `<file>.elegooslicer-ai.bak` first, the new one is written to a temp file and renamed
//! over it, and a file that does not parse is left alone. A config file is only created when the
//! app's config folder already exists.

use std::path::{Path, PathBuf};

use serde_json::{Map, Value, json};

/// Server name in every app (the name Claude Desktop and Claude Code already use for it).
pub const NAME: &str = "elegooslicer";
const BAK: &str = "elegooslicer-ai.bak";
const TMP: &str = "elegooslicer-ai.tmp";

/// Per-user folders the configs live in (from the environment; tests use temp folders).
pub struct Paths {
    pub home: PathBuf,
    /// %APPDATA% on Windows, ~/Library/Application Support on macOS, ~/.config elsewhere.
    pub appdata: PathBuf,
    /// $CODEX_HOME, default ~/.codex.
    pub codex_home: PathBuf,
    /// $CLAUDE_CONFIG_DIR, default ~/.claude.
    pub claude_dir: PathBuf,
    /// Claude Code's `claude` command, when on PATH: it then adds and removes the entry itself.
    /// Always None in tests, so they never touch the real config.
    pub claude_cli: Option<PathBuf>,
}

impl Paths {
    pub fn from_env() -> Result<Paths, String> {
        let var = |k: &str| std::env::var_os(k).filter(|v| !v.is_empty()).map(PathBuf::from);
        let home = var(if cfg!(windows) { "USERPROFILE" } else { "HOME" }).ok_or("cannot find the home folder")?;
        let settings = if cfg!(target_os = "macos") { "Library/Application Support" } else { ".config" };
        let appdata = var("APPDATA").unwrap_or_else(|| home.join(settings));
        let codex_home = var("CODEX_HOME").unwrap_or_else(|| home.join(".codex"));
        let claude_dir = var("CLAUDE_CONFIG_DIR").unwrap_or_else(|| home.join(".claude"));
        let claude_cli = std::env::var_os("PATH").and_then(|path| {
            std::env::split_paths(&path)
                .flat_map(|d| ["claude.exe", "claude.cmd", "claude"].map(|n| d.join(n)))
                .find(|f| f.is_file() && (cfg!(windows) == f.extension().is_some()))
        });
        Ok(Paths { home, appdata, codex_home, claude_dir, claude_cli })
    }
}

#[derive(Clone, Copy)]
enum Format {
    /// `{ <key>: { "elegooslicer": {...} } }`; `typed` adds `"type": "stdio"` to the entry.
    Json { key: &'static str, typed: bool },
    /// Codex: `[mcp_servers.elegooslicer]`.
    Toml,
}

pub struct Client {
    pub id: &'static str,
    pub label: &'static str,
    /// The app's config folder: the app counts as installed when it exists.
    dir: fn(&Paths) -> PathBuf,
    file: fn(&Paths) -> PathBuf,
    format: Format,
}

// Sources (checked 2026-12-07): code.claude.com/docs/en/mcp, learn.chatgpt.com/docs/config-file/config-reference,
// antigravity.google/docs/mcp, geminicli.com/docs/tools/mcp-server, docs.grok.com/build/agents-window/mcp (Cursor),
// code.visualstudio.com/docs/agents/reference/mcp-configuration. Windsurf is left out: its docs name two files.
pub const CLIENTS: &[Client] = &[
    Client {
        id: "claude-code",
        label: "Claude Code",
        dir: |p| p.claude_dir.clone(),
        // User scope is ~/.claude.json, or .claude.json inside $CLAUDE_CONFIG_DIR when that is set.
        file: |p| match p.claude_dir == p.home.join(".claude") {
            true => p.home.join(".claude.json"),
            false => p.claude_dir.join(".claude.json"),
        },
        format: Format::Json { key: "mcpServers", typed: true },
    },
    Client {
        id: "codex",
        label: "Codex",
        dir: |p| p.codex_home.clone(),
        file: |p| p.codex_home.join("config.toml"),
        format: Format::Toml,
    },
    Client {
        id: "antigravity",
        label: "Antigravity",
        dir: |p| p.home.join(".gemini").join("config"),
        file: |p| p.home.join(".gemini").join("config").join("mcp_config.json"),
        format: Format::Json { key: "mcpServers", typed: false },
    },
    Client {
        id: "gemini",
        label: "Gemini CLI",
        dir: |p| p.home.join(".gemini"),
        file: |p| p.home.join(".gemini").join("settings.json"),
        format: Format::Json { key: "mcpServers", typed: false },
    },
    Client {
        id: "cursor",
        label: "Cursor",
        dir: |p| p.home.join(".cursor"),
        file: |p| p.home.join(".cursor").join("mcp.json"),
        format: Format::Json { key: "mcpServers", typed: true },
    },
    Client {
        id: "vscode",
        label: "VS Code",
        dir: |p| p.appdata.join("Code").join("User"),
        file: |p| p.appdata.join("Code").join("User").join("mcp.json"),
        format: Format::Json { key: "servers", typed: true },
    },
];

pub fn find(id: &str) -> Option<&'static Client> {
    CLIENTS.iter().find(|c| c.id == id)
}

impl Client {
    pub fn installed(&self, p: &Paths) -> bool {
        (self.dir)(p).is_dir()
    }

    pub fn config_file(&self, p: &Paths) -> PathBuf {
        (self.file)(p)
    }

    /// Runs `claude mcp ...` for Claude Code when its command is there; Some(message) on success.
    fn claude_cli(&self, p: &Paths, args: &[&str]) -> Option<String> {
        let cli = p.claude_cli.as_ref().filter(|_| self.id == "claude-code")?;
        let out = std::process::Command::new(cli).args(["mcp"]).args(args).output().ok()?;
        out.status.success().then(|| format!("{}: claude mcp {} ({})", self.label, args.join(" "), cli.display()))
    }

    /// Adds (or replaces) our entry pointing at `exe`. Returns what was done.
    pub fn register(&self, p: &Paths, exe: &Path) -> Result<String, String> {
        if !self.installed(p) {
            return Err(format!("{} not found ({} does not exist)", self.label, (self.dir)(p).display()));
        }
        let exe = exe.to_str().ok_or("the program path is not valid Unicode")?;
        // `claude mcp add` refuses a name that exists, so take the old entry out first.
        let _ = self.claude_cli(p, &["remove", "--scope", "user", NAME]);
        if let Some(done) = self.claude_cli(p, &["add", "--scope", "user", NAME, "--", exe]) {
            return Ok(done);
        }
        self.edit(p, |text| match self.format {
            Format::Json { key, typed } => {
                let mut entry = Map::new();
                if typed {
                    entry.insert("type".into(), json!("stdio"));
                }
                entry.insert("command".into(), json!(exe));
                entry.insert("args".into(), json!([]));
                json_edit(text, key, Some(Value::Object(entry)))
            }
            Format::Toml => toml_edit_doc(text, Some(exe)),
        })
        .map(|f| format!("{}: added {NAME} to {}", self.label, f.display()))
    }

    /// Removes our entry if it is there.
    pub fn unregister(&self, p: &Paths) -> Result<String, String> {
        if let Some(done) = self.claude_cli(p, &["remove", "--scope", "user", NAME]) {
            return Ok(done);
        }
        let file = self.config_file(p);
        if !file.exists() {
            return Ok(format!("{}: nothing to remove ({} does not exist)", self.label, file.display()));
        }
        self.edit(p, |text| match self.format {
            Format::Json { key, .. } => json_edit(text, key, None),
            Format::Toml => toml_edit_doc(text, None),
        })
        .map(|f| format!("{}: {NAME} is not in {}", self.label, f.display()))
    }

    /// Reads the config (missing = empty), applies `change` (None = nothing to change) and saves it.
    fn edit(&self, p: &Paths, change: impl FnOnce(&str) -> Result<Option<String>, String>) -> Result<PathBuf, String> {
        let file = self.config_file(p);
        let old = match std::fs::read(&file) {
            Ok(b) => Some(String::from_utf8(b).map_err(|_| format!("{} is not UTF-8 text; nothing changed", file.display()))?),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => None,
            Err(e) => return Err(format!("cannot read {}: {e}", file.display())),
        };
        let new = change(old.as_deref().unwrap_or(""))
            .map_err(|e| format!("{} cannot be read as its app's settings ({e}); nothing changed", file.display()))?;
        let Some(new) = new else { return Ok(file) };
        let with_ext = |ext: &str| {
            let mut s = file.clone().into_os_string();
            s.push(format!(".{ext}"));
            PathBuf::from(s)
        };
        if old.is_some() {
            std::fs::copy(&file, with_ext(BAK)).map_err(|e| format!("cannot write the backup of {}: {e}", file.display()))?;
        }
        let tmp = with_ext(TMP);
        std::fs::write(&tmp, new)
            .and_then(|()| std::fs::rename(&tmp, &file))
            .map_err(|e| {
                let _ = std::fs::remove_file(&tmp);
                format!("cannot write {}: {e}", file.display())
            })?;
        Ok(file)
    }
}

/// Sets (`Some`) or removes (`None`) `<key>.elegooslicer` in a JSON object document, keeping key
/// order. Ok(None) when nothing changes.
fn json_edit(text: &str, key: &str, entry: Option<Value>) -> Result<Option<String>, String> {
    let mut doc: Value = if text.trim().is_empty() { json!({}) } else { serde_json::from_str(text).map_err(|e| e.to_string())? };
    let root = doc.as_object_mut().ok_or("not a JSON object")?;
    let changed = match entry {
        Some(entry) => {
            let servers = root.entry(key).or_insert_with(|| json!({}));
            let servers = servers.as_object_mut().ok_or_else(|| format!("\"{key}\" is not an object"))?;
            servers.get(NAME) != Some(&entry) && {
                servers.insert(NAME.into(), entry);
                true
            }
        }
        None => match root.get_mut(key) {
            Some(Value::Object(servers)) => servers.shift_remove(NAME).is_some(),
            Some(_) => return Err(format!("\"{key}\" is not an object")),
            None => false,
        },
    };
    if !changed {
        return Ok(None);
    }
    let mut out = serde_json::to_string_pretty(&doc).map_err(|e| e.to_string())?;
    out.push('\n');
    Ok(Some(if text.contains("\r\n") { out.replace('\n', "\r\n") } else { out }))
}

/// Sets (`Some(exe)`) or removes (`None`) `[mcp_servers.elegooslicer]`, keeping the rest of the file
/// as written (comments included). Ok(None) when nothing changes.
fn toml_edit_doc(text: &str, exe: Option<&str>) -> Result<Option<String>, String> {
    use toml_edit::{Array, DocumentMut, Item, Table, value};
    let mut doc: DocumentMut = text.parse().map_err(|e: toml_edit::TomlError| e.message().to_string())?;
    let servers = doc.as_table_mut().entry("mcp_servers").or_insert_with(|| {
        let mut t = Table::new();
        t.set_implicit(true); // no empty [mcp_servers] header
        Item::Table(t)
    });
    let servers = servers.as_table_like_mut().ok_or("mcp_servers is not a table")?;
    match exe {
        Some(exe) => {
            let current = servers.get(NAME).and_then(Item::as_table_like);
            let same = current.is_some_and(|t| {
                t.len() == 2
                    && t.get("command").and_then(Item::as_str) == Some(exe)
                    && t.get("args").and_then(Item::as_array).is_some_and(Array::is_empty)
            });
            if same {
                return Ok(None);
            }
            let mut entry = Table::new();
            entry["command"] = value(exe);
            entry["args"] = value(Array::new());
            servers.insert(NAME, Item::Table(entry));
        }
        None => {
            if servers.remove(NAME).is_none() {
                return Ok(None);
            }
        }
    }
    Ok(Some(doc.to_string()))
}

/// The client ids found here, with their config file.
pub fn detect(p: &Paths) -> Vec<(&'static Client, PathBuf)> {
    CLIENTS.iter().filter(|c| c.installed(p)).map(|c| (c, c.config_file(p))).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Tmp(PathBuf);
    impl Drop for Tmp {
        fn drop(&mut self) {
            let _ = std::fs::remove_dir_all(&self.0);
        }
    }

    fn temp_paths(tag: &str) -> (Tmp, Paths) {
        let n = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos();
        let root = std::env::temp_dir().join(format!("aislicer-clients-{tag}-{}-{n}", std::process::id()));
        std::fs::create_dir_all(&root).unwrap();
        let home = root.join("home");
        let p = Paths {
            appdata: root.join("appdata"),
            codex_home: home.join(".codex"),
            claude_dir: home.join(".claude"),
            claude_cli: None,
            home,
        };
        std::fs::create_dir_all(&p.home).unwrap();
        (Tmp(root), p)
    }

    const EXE: &str = r"C:\Program Files\ElegooSlicerAI\aislicer-mcp.exe";

    /// A config holding a setting before and after the servers and another server, per format.
    fn sample(c: &Client) -> String {
        match c.format {
            Format::Json { key, .. } => format!(
                "{{\n  \"zeta\": 1,\n  \"{key}\": {{\n    \"other\": {{\n      \"command\": \"x\"\n    }}\n  }},\n  \"alpha\": \"a\"\n}}\n"
            ),
            Format::Toml => "# my settings\nmodel = \"gpt\"\n\n[mcp_servers.other]\ncommand = \"x\" # keep me\n\n[profiles.a]\nk = 1\n".into(),
        }
    }

    fn read(c: &Client, p: &Paths) -> String {
        std::fs::read_to_string(c.config_file(p)).unwrap()
    }

    #[test]
    fn every_client_add_readd_remove() {
        for c in CLIENTS {
            let (_t, p) = temp_paths(c.id);
            // Not installed: nothing created.
            assert!(c.register(&p, Path::new(EXE)).is_err(), "{}", c.id);
            assert!(!c.config_file(&p).exists(), "{}", c.id);
            assert!(detect(&p).iter().all(|(d, _)| d.id != c.id));

            std::fs::create_dir_all((c.dir)(&p)).unwrap();
            assert!(detect(&p).iter().any(|(d, _)| d.id == c.id));

            // Fresh file.
            c.register(&p, Path::new(EXE)).unwrap();
            let fresh = read(c, &p);
            assert!(fresh.contains(NAME) && fresh.contains("aislicer-mcp.exe"), "{}: {fresh}", c.id);
            c.unregister(&p).unwrap();
            assert!(!read(c, &p).contains(NAME), "{}", c.id);

            // Existing file with other settings: kept, in order; re-adding is idempotent.
            let before = sample(c);
            std::fs::write(c.config_file(&p), &before).unwrap();
            c.register(&p, Path::new(EXE)).unwrap();
            let once = read(c, &p);
            let bak = PathBuf::from(format!("{}.{BAK}", c.config_file(&p).display()));
            assert_eq!(std::fs::read_to_string(&bak).unwrap(), before, "{}", c.id);
            c.register(&p, Path::new(EXE)).unwrap();
            assert_eq!(read(c, &p), once, "{}", c.id);
            assert_eq!(once.matches(NAME).count(), 1, "{}: {once}", c.id);
            for kept in ["other", "alpha", "zeta"].iter().filter(|_| matches!(c.format, Format::Json { .. })) {
                assert!(once.contains(kept), "{}: {once}", c.id);
            }
            if let Format::Json { key, typed } = c.format {
                let v: Value = serde_json::from_str(&once).unwrap();
                assert_eq!(v.as_object().unwrap().keys().collect::<Vec<_>>(), ["zeta", key, "alpha"], "{}", c.id);
                assert_eq!(v[key].as_object().unwrap().keys().collect::<Vec<_>>(), ["other", NAME]);
                assert_eq!(v[key][NAME]["command"], EXE);
                assert_eq!(v[key][NAME]["args"], json!([]));
                assert_eq!(v[key][NAME].get("type").is_some(), typed);
            } else {
                let doc: toml_edit::DocumentMut = once.parse().unwrap();
                assert_eq!(doc["mcp_servers"][NAME]["command"].as_str(), Some(EXE));
                assert!(once.starts_with("# my settings\nmodel = \"gpt\"\n") && once.contains("command = \"x\" # keep me"));
                assert!(once.contains("[profiles.a]"));
            }
            // A changed path replaces our entry only.
            c.register(&p, Path::new(r"D:\other\aislicer-mcp.exe")).unwrap();
            let moved = read(c, &p);
            assert!(!moved.contains("Program Files") && moved.matches(NAME).count() == 1, "{}: {moved}", c.id);

            // Removing restores the original content.
            c.unregister(&p).unwrap();
            assert_eq!(read(c, &p), before, "{}", c.id);
            c.unregister(&p).unwrap();
            assert_eq!(read(c, &p), before, "{}", c.id);
        }
    }

    #[test]
    fn broken_or_odd_files_are_left_alone() {
        for c in CLIENTS {
            let (_t, p) = temp_paths(&format!("broken-{}", c.id));
            std::fs::create_dir_all((c.dir)(&p)).unwrap();
            let file = c.config_file(&p);
            let broken = match c.format {
                Format::Json { key, .. } => vec!["{ \"a\": 1, ".to_string(), "[1, 2]".into(), format!("{{\"{key}\": 5}}")],
                Format::Toml => vec!["[mcp_servers\ncommand = ".to_string(), "mcp_servers = 5\n".into()],
            };
            for text in broken {
                std::fs::write(&file, &text).unwrap();
                let err = c.register(&p, Path::new(EXE)).unwrap_err();
                assert!(err.contains("nothing changed"), "{}: {err}", c.id);
                assert_eq!(std::fs::read_to_string(&file).unwrap(), text, "{}", c.id);
                assert!(c.unregister(&p).is_err() || std::fs::read_to_string(&file).unwrap() == text);
                assert!(!PathBuf::from(format!("{}.{BAK}", file.display())).exists(), "{}", c.id);
            }
        }
    }

    #[test]
    fn empty_file_and_crlf() {
        let c = find("gemini").unwrap();
        let (_t, p) = temp_paths("empty");
        std::fs::create_dir_all((c.dir)(&p)).unwrap();
        std::fs::write(c.config_file(&p), "").unwrap();
        c.register(&p, Path::new(EXE)).unwrap();
        assert!(read(c, &p).contains(NAME));
        std::fs::write(c.config_file(&p), "{\r\n  \"a\": 1\r\n}\r\n").unwrap();
        c.register(&p, Path::new(EXE)).unwrap();
        let text = read(c, &p);
        assert!(text.contains(NAME) && !text.replace("\r\n", "").contains('\n'), "{text:?}");
    }

    #[test]
    fn codex_inline_and_dotted_tables() {
        for before in ["mcp_servers = { other = { command = \"x\" } }
", "mcp_servers.other.command = \"x\"
"] {
            let out = toml_edit_doc(before, Some(EXE)).unwrap().unwrap();
            let doc: toml_edit::DocumentMut = out.parse().unwrap();
            assert_eq!(doc["mcp_servers"][NAME]["command"].as_str(), Some(EXE), "{out}");
            assert_eq!(doc["mcp_servers"]["other"]["command"].as_str(), Some("x"), "{out}");
            assert_eq!(toml_edit_doc(&out, None).unwrap().unwrap(), before);
        }
    }

    #[test]
    fn claude_code_file_is_next_to_its_folder() {
        let (_t, mut p) = temp_paths("cc");
        let c = find("claude-code").unwrap();
        assert_eq!(c.config_file(&p), p.home.join(".claude.json"));
        p.claude_dir = p.home.join("elsewhere");
        assert_eq!(c.config_file(&p), p.home.join("elsewhere").join(".claude.json"));
    }
}
