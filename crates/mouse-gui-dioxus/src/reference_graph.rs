use dioxus::prelude::*;
use mouse_core::{db::Database, model::Document};
use serde_json::json;

pub fn render_reference_explorer(
    db: Database,
    mut selected_id: Signal<Option<String>>,
    documents: Signal<Vec<Document>>,
    mut notification: Signal<Option<String>>,
) -> Element {
    let projections = db.get_document_projections().unwrap_or_default();
    let edges = db.get_all_internal_citation_edges().unwrap_or_default();
    let in_degrees = db.get_citation_in_degrees().unwrap_or_default();

    let docs = documents.read();
    let doc_map: std::collections::HashMap<&str, &Document> =
        docs.iter().map(|d| (d.id.as_str(), d)).collect();

    let mut nodes = Vec::with_capacity(projections.len());
    for p in &projections {
        if let Some(doc) = doc_map.get(p.document_id.as_str()) {
            let author_str = doc
                .authors
                .first()
                .map(|a| a.last_name.clone())
                .unwrap_or_else(|| "Unknown".to_string());
            nodes.push(json!({
                "id": doc.id,
                "title": doc.title,
                "author": author_str,
                "year": doc.year,
                "venue": doc.venue,
                "x": p.x,
                "y": p.y,
                "cluster": p.cluster,
                "in_degree": in_degrees.get(&doc.id).copied().unwrap_or(0),
                "out_degree": doc.references.len(),
            }));
        }
    }

    let edges_json: Vec<serde_json::Value> = edges
        .iter()
        .map(|(src, tgt)| {
            json!({
                "source": src,
                "target": tgt,
            })
        })
        .collect();

    let total_nodes = nodes.len();
    let total_edges = edges_json.len();
    let cur_sel = selected_id.read().clone().unwrap_or_default();

    let graph_data_json = serde_json::to_string(&json!({
        "nodes": nodes,
        "edges": edges_json,
        "selected_id": cur_sel,
    }))
    .unwrap_or_else(|_| "{}".to_string());

    // Setup interactive communication between JS canvas and Rust
    use_hook(|| {
        let mut eval = document::eval(
            r#"
            window.__sendGraphMsg = function(msg) {
                try {
                    dioxus.send(msg);
                } catch(e) {
                    console.error("dioxus.send failed", e);
                }
            };
            "#,
        );
        let docs_clone = documents.clone();
        spawn(async move {
            while let Ok(msg) = eval.recv::<String>().await {
                if let Some(id) = msg.strip_prefix("SELECT:") {
                    selected_id.set(Some(id.to_string()));
                } else if let Some(id) = msg.strip_prefix("OPEN:") {
                    let docs = docs_clone.read();
                    if let Some(doc) = docs.iter().find(|d| d.id == id).cloned() {
                        if let Err(e) = doc.open_in_system_viewer() {
                            notification.set(Some(format!("Error opening PDF: {e}")));
                        } else {
                            notification.set(Some(format!("Opened {}", doc.file_name)));
                        }
                    }
                }
            }
        });
    });

    // Provide graph data and initialize engine
    let escaped_json = graph_data_json
        .replace('\\', "\\\\")
        .replace('\'', "\\'")
        .replace('\n', " ");

    let script = include_str!("reference_graph.js");
    let _ = document::eval(script);
    let init_call = format!("window.__mountReferenceGraph('{escaped_json}');");
    let _ = document::eval(&init_call);

    rsx! {
        div { class: "reference-explorer-container",
            canvas {
                id: "reference-graph-canvas",
                class: "graph-canvas",
            }
            div { class: "graph-toolbar",
                div { class: "graph-stats",
                    span { class: "stat-badge", "📄 {total_nodes} Papers" }
                    span { class: "stat-badge", "🔗 {total_edges} Citations" }
                }
                button {
                    class: "btn btn-sm",
                    onclick: move |_| {
                        let _ = document::eval("window.__refGraph && window.__refGraph.resetView();");
                    },
                    "🔄 Reset View"
                }
                button {
                    class: "btn btn-sm",
                    onclick: move |_| {
                        let _ = document::eval("window.__refGraph && window.__refGraph.focusSelected();");
                    },
                    "🎯 Center Selected"
                }
            }
            div { class: "graph-legend",
                div { class: "legend-item",
                    span { class: "legend-dot", style: "background: #38bdf8;" }
                    span { "Outbound Reference (Cited by selected)" }
                }
                div { class: "legend-item",
                    span { class: "legend-dot", style: "background: #f59e0b;" }
                    span { "Inbound Citation (Citing selected)" }
                }
            }
            div {
                id: "graph-tooltip",
                class: "graph-tooltip hidden",
            }
            if total_nodes == 0 {
                div { class: "graph-empty-state",
                    h3 { style: "margin-bottom: 8px; font-weight: 600;", "Computing Embedding Projections..." }
                    p { "Semantic vector projections are currently being computed and saved in the SQLite database." }
                }
            }
        }
    }
}
