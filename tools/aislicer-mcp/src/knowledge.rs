// SPDX-License-Identifier: AGPL-3.0-only
//! The slicing knowledge base, served read-only as MCP resources: `aislicer://knowledge` lists the
//! documents and `aislicer://knowledge/<slug>` is one of them. The documents come from orcaslicer-mcp
//! (https://github.com/maxellis/orcaslicer-mcp), Copyright (C) Max Ellis, AGPL-3.0-only; see
//! knowledge/NOTICE.md. They are compiled in, so the set and its size are fixed and no file is read.

use rmcp::model::Resource;

pub const INDEX_URI: &str = "aislicer://knowledge";

macro_rules! docs {
    ($($slug:literal),* $(,)?) => { &[$(($slug, include_str!(concat!("../knowledge/", $slug, ".md")))),*] };
}

const DOCS: &[(&str, &str)] = docs![
    "considerations/dimensional-accuracy",
    "considerations/large-nozzle",
    "considerations/material-environment",
    "considerations/small-features",
    "considerations/speed-vs-quality",
    "considerations/strength",
    "considerations/surface-quality",
    "failures/elephant-foot",
    "failures/first-layer-adhesion",
    "failures/layer-splitting",
    "failures/overhangs",
    "failures/ringing",
    "failures/seam-defects",
    "failures/stringing",
    "failures/under-extrusion",
    "failures/warping",
    "interview",
    "physics/cooling",
    "physics/couplings",
    "physics/flow-limits",
    "physics/retraction",
];

fn uri(slug: &str) -> String {
    format!("{INDEX_URI}/{slug}")
}

/// The document's `# ` heading and the `topics: [..]` list of its front matter.
fn title_and_topics(text: &str) -> (&str, Vec<&str>) {
    let title = text.lines().find_map(|l| l.strip_prefix("# ")).map_or("", str::trim);
    let topics = text
        .lines()
        .find_map(|l| l.trim().strip_prefix("topics:"))
        .map(|l| l.trim().trim_start_matches('[').trim_end_matches(']').split(',').map(str::trim).filter(|t| !t.is_empty()).collect())
        .unwrap_or_default();
    (title, topics)
}

fn index() -> String {
    let mut out = String::from(
        "# Slicing knowledge\n\nFailure modes, print physics and trade-offs, with the OrcaSlicer setting keys each one involves \
         (orca_keys). From orcaslicer-mcp by Max Ellis (AGPL-3.0-only).\n\n",
    );
    for (slug, text) in DOCS {
        let (title, topics) = title_and_topics(text);
        out += &format!("- {} — {title} (topics: {})\n", uri(slug), topics.join(", "));
    }
    out
}

/// The index first, then one resource per document.
pub fn resources() -> Vec<Resource> {
    let mut out = vec![
        Resource::new(INDEX_URI, "knowledge")
            .with_title("Slicing knowledge index")
            .with_description("The documents of the slicing knowledge base, each with its URI and topics.")
            .with_mime_type("text/markdown"),
    ];
    for (slug, text) in DOCS {
        let (title, topics) = title_and_topics(text);
        out.push(
            Resource::new(uri(slug), format!("knowledge/{slug}"))
                .with_title(title)
                .with_description(format!("Slicing knowledge, topics: {}", topics.join(", ")))
                .with_mime_type("text/markdown"),
        );
    }
    out
}

/// The text of a knowledge resource; None for any other URI.
pub fn read(uri_: &str) -> Option<String> {
    if uri_ == INDEX_URI {
        return Some(index());
    }
    let slug = uri_.strip_prefix(INDEX_URI)?.strip_prefix('/')?;
    DOCS.iter().find(|(s, _)| *s == slug).map(|(_, text)| (*text).to_owned())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_document_is_listed_titled_and_attributed() {
        let index = read(INDEX_URI).unwrap();
        assert_eq!(resources().len(), DOCS.len() + 1);
        for (slug, text) in DOCS {
            let (title, topics) = title_and_topics(text);
            assert!(!title.is_empty() && !topics.is_empty(), "{slug}");
            assert!(index.contains(&uri(slug)), "{slug} missing from the index");
            assert!(text.contains("Copyright (C) Max Ellis"), "{slug} lost its attribution");
            assert_eq!(read(&uri(slug)).as_deref(), Some(*text));
        }
    }

    #[test]
    fn only_known_documents_are_read() {
        for bad in ["aislicer://knowledge/", "aislicer://knowledge/stringing", "aislicer://knowledge/../interview",
                    "aislicer://knowledge/failures/stringing.md", "aislicer://knowledgefailures/stringing", "file:///etc/passwd"] {
            assert_eq!(read(bad), None, "{bad}");
        }
    }
}
