use dioxus::prelude::*;
use mouse_core::{db::Database, model::Document};
use serde_json::json;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum LandscapeMode {
    Reference,
    Semantic,
}

#[allow(dead_code)]
pub fn render_reference_explorer(
    db: Database,
    selected_id: Signal<Option<String>>,
    documents: Signal<Vec<Document>>,
    notification: Signal<Option<String>>,
) -> Element {
    render_landscape(
        LandscapeMode::Reference,
        db,
        selected_id,
        documents,
        notification,
    )
}

pub fn render_landscape(
    mode: LandscapeMode,
    db: Database,
    mut selected_id: Signal<Option<String>>,
    documents: Signal<Vec<Document>>,
    mut notification: Signal<Option<String>>,
) -> Element {
    let edges = db.get_all_internal_citation_edges().unwrap_or_default();
    let in_degrees = db.get_citation_in_degrees().unwrap_or_default();

    let docs = documents.read();
    let doc_map: std::collections::HashMap<&str, &Document> =
        docs.iter().map(|d| (d.id.as_str(), d)).collect();

    let mut nodes = Vec::new();
    let mut show_ghosts = use_signal(|| true);
    let mut min_citations = use_signal(|| 1usize);
    let mut show_semantic_citations = use_signal(|| false);
    let mut selected_cluster = use_signal(|| None::<i64>);

    let cluster_metadata = [
        (0, "Data Regularization & Stacking", "#3b82f6"),
        (1, "Reciprocity & Interferometry", "#10b981"),
        (2, "Full Waveform Inversion & Multiples", "#8b5cf6"),
        (3, "Rock Physics & Wavefronts", "#ec4899"),
        (4, "Green's Functions & Marchenko", "#f97316"),
        (5, "Kirchhoff Migration & Angle Gathers", "#06b6d4"),
        (6, "Ultrasound & Ray Tracing", "#eab308"),
        (7, "Neural Networks & Optimization", "#6366f1"),
    ];

    let mut edges_json: Vec<serde_json::Value> = edges
        .iter()
        .map(|(src, tgt)| {
            json!({
                "source": src,
                "target": tgt,
            })
        })
        .collect();

    let mut ghost_count = 0;

    if mode == LandscapeMode::Reference {
        // Reference Landscape: FastEmbed Title+Venue embeddings of all reference nodes (library & external landmarks)
        let mut ref_projections = db.get_reference_projections().unwrap_or_default();
        if ref_projections.is_empty() {
            let _ = db.recompute_reference_landscape_fastembed(1);
            ref_projections = db.get_reference_projections().unwrap_or_default();
        }

        let ref_proj_map: std::collections::HashMap<&str, &mouse_core::model::ReferenceProjection> =
            ref_projections.iter().map(|p| (p.id.as_str(), p)).collect();

        // 1. Library papers
        for p in &ref_projections {
            if !p.is_external {
                if let Some(doc) = doc_map.get(p.id.as_str()) {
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
                        "is_external": false,
                    }));
                }
            }
        }

        // 2. External Landmark Discovery papers
        if *show_ghosts.read() {
            let min_c = *min_citations.read();
            if let Ok(landmarks) = db.get_external_landmark_references(min_c) {
                ghost_count = landmarks.len();
                for l in landmarks {
                    let node_id = format!("ext:{}", l.key);
                    let (x, y, cluster) = if let Some(p) = ref_proj_map.get(node_id.as_str()) {
                        (p.x, p.y, p.cluster)
                    } else {
                        (0.0, 0.0, -1)
                    };

                    nodes.push(json!({
                        "id": node_id,
                        "title": l.title,
                        "author": l.author,
                        "year": l.year,
                        "venue": l.venue,
                        "x": x,
                        "y": y,
                        "cluster": cluster,
                        "in_degree": l.in_degree,
                        "out_degree": 0,
                        "is_external": true,
                        "doi": l.doi,
                        "global_citations": l.global_citations,
                        "abstract": l.abstract_text,
                    }));

                    for citing_id in &l.citing_doc_ids {
                        edges_json.push(json!({
                            "source": citing_id,
                            "target": node_id,
                            "is_external": true,
                        }));
                    }
                }
            }
        }
    } else {
        // Semantic Landscape: Deep full-text in-library embeddings
        let projections = db.get_document_projections().unwrap_or_default();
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
                    "is_external": false,
                }));
            }
        }
    }

    // Compute cluster counts and screen centroids across all active landscape nodes
    let mut cluster_counts: std::collections::HashMap<i64, usize> =
        std::collections::HashMap::new();
    let mut cluster_sums: std::collections::HashMap<i64, (f64, f64, usize)> =
        std::collections::HashMap::new();

    for n in &nodes {
        if let Some(c_id) = n.get("cluster").and_then(|c| c.as_i64()) {
            if (0..8).contains(&c_id) {
                let x = n.get("x").and_then(|v| v.as_f64()).unwrap_or(0.0);
                let y = n.get("y").and_then(|v| v.as_f64()).unwrap_or(0.0);
                let entry = cluster_sums.entry(c_id).or_insert((0.0, 0.0, 0));
                entry.0 += x;
                entry.1 += y;
                entry.2 += 1;
                *cluster_counts.entry(c_id).or_insert(0) += 1;
            }
        }
    }

    let cluster_labels_json: Vec<serde_json::Value> = cluster_metadata
        .iter()
        .filter_map(|&(c_id, label, color)| {
            if let Some(&(sum_x, sum_y, cnt)) = cluster_sums.get(&(c_id as i64)) {
                if cnt > 0 {
                    Some(json!({
                        "cluster": c_id,
                        "label": label,
                        "color": color,
                        "x": sum_x / cnt as f64,
                        "y": sum_y / cnt as f64,
                        "count": cnt,
                    }))
                } else {
                    None
                }
            } else {
                None
            }
        })
        .collect();

    let total_nodes = nodes.len();
    let total_edges = edges_json.len();
    let cur_sel = selected_id.read().clone().unwrap_or_default();

    let show_citations_val = match mode {
        LandscapeMode::Reference => true,
        LandscapeMode::Semantic => *show_semantic_citations.read(),
    };

    let graph_data_json = serde_json::to_string(&json!({
        "mode": match mode {
            LandscapeMode::Reference => "reference",
            LandscapeMode::Semantic => "semantic",
        },
        "nodes": nodes,
        "edges": edges_json,
        "selected_id": cur_sel,
        "selected_cluster": *selected_cluster.read(),
        "show_citations": show_citations_val,
        "cluster_labels": cluster_labels_json,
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
                    if id.starts_with("ext:") {
                        let title_part = id.trim_start_matches("ext:");
                        notification.set(Some(format!("Selected Reference: {title_part}")));
                    }
                } else if let Some(c_str) = msg.strip_prefix("SELECT_CLUSTER:") {
                    if let Ok(c_id) = c_str.parse::<i64>() {
                        selected_cluster.set(Some(c_id));
                        if let Some(&(_, label, _)) =
                            cluster_metadata.iter().find(|(id, _, _)| *id == c_id)
                        {
                            notification.set(Some(format!("Focused Group: {label}")));
                        }
                    }
                } else if msg == "CLEAR_CLUSTER" {
                    selected_cluster.set(None);
                } else if msg == "DESELECT" {
                    selected_id.set(None);
                } else if let Some(id) = msg.strip_prefix("OPEN:") {
                    if id.starts_with("ext:") {
                        notification.set(Some(
                            "External landmark paper — not stored in local library (~/Articles)"
                                .to_string(),
                        ));
                    } else {
                        let docs = docs_clone.read();
                        if let Some(doc) = docs.iter().find(|d| d.id == id).cloned() {
                            if let Err(e) = doc.open_in_system_viewer() {
                                notification.set(Some(format!("Error opening PDF: {e}")));
                            } else {
                                notification.set(Some(format!("Opened {}", doc.file_name)));
                            }
                        }
                    }
                } else if let Some(err) = msg.strip_prefix("ERROR:") {
                    eprintln!("[Landscape JS ERROR] {err}");
                } else if let Some(log) = msg.strip_prefix("LOG:") {
                    eprintln!("[Landscape JS LOG] {log}");
                }
            }
        });
    });

    let script = include_str!("reference_graph.js");
    let _ = document::eval(script);
    let init_call = format!("window.__mountReferenceGraph({});", graph_data_json);
    let _ = document::eval(&init_call);

    // Pre-compute RSX classes and labels
    let ghost_btn_class = if *show_ghosts.read() {
        "btn btn-sm btn-primary"
    } else {
        "btn btn-sm"
    };
    let ghost_btn_text = if *show_ghosts.read() {
        format!("🔭 Discovery ({ghost_count})")
    } else {
        "🔭 Discovery (Off)".to_string()
    };

    let sem_mesh_class = if *show_semantic_citations.read() {
        "btn btn-sm btn-primary"
    } else {
        "btn btn-sm"
    };
    let sem_mesh_text = if *show_semantic_citations.read() {
        "🔗 Citations: ON".to_string()
    } else {
        "🔗 Citations: OFF".to_string()
    };

    rsx! {
        div { class: "reference-explorer-container",
            canvas {
                id: "reference-graph-canvas",
                class: "graph-canvas",
            }
            div { class: "graph-toolbar",
                if mode == LandscapeMode::Reference {
                    div { class: "graph-stats",
                        span { class: "stat-badge", "📄 {total_nodes} Papers" }
                        span { class: "stat-badge", "🔗 {total_edges} Citations" }
                    }
                    button {
                        class: "{ghost_btn_class}",
                        onclick: move |_| {
                            let cur = *show_ghosts.read();
                            show_ghosts.set(!cur);
                        },
                        title: "Literature Discovery: Toggle external references cited by your library",
                        "{ghost_btn_text}"
                    }
                    if *show_ghosts.read() {
                        div { style: "display: inline-flex; align-items: center; gap: 2px; background: var(--bg-secondary); border-radius: 6px; padding: 2px; border: 1px solid var(--border-color);",
                            button {
                                class: if *min_citations.read() == 1 { "btn btn-sm btn-primary" } else { "btn btn-sm" },
                                onclick: move |_| min_citations.set(1),
                                title: "Show ALL cited references (10k+ papers)",
                                "All (12k)"
                            }
                            button {
                                class: if *min_citations.read() == 2 { "btn btn-sm btn-primary" } else { "btn btn-sm" },
                                onclick: move |_| min_citations.set(2),
                                title: "Show references cited at least 2 times",
                                "Cited ≥2"
                            }
                            button {
                                class: if *min_citations.read() == 3 { "btn btn-sm btn-primary" } else { "btn btn-sm" },
                                onclick: move |_| min_citations.set(3),
                                title: "Show seminal foundational references cited 3+ times",
                                "Cited ≥3"
                            }
                        }
                    }
                } else {
                    div { class: "graph-stats",
                        span { class: "stat-badge", "🌌 {total_nodes} Library Papers" }
                        span { class: "stat-badge", "🏷️ 8 Clusters" }
                    }
                    button {
                        class: "{sem_mesh_class}",
                        onclick: move |_| {
                            let cur = *show_semantic_citations.read();
                            show_semantic_citations.set(!cur);
                        },
                        title: "Toggle citation link mesh overlay on semantic clusters",
                        "{sem_mesh_text}"
                    }
                }

                // Active Cluster Filter Clear Badge
                if let Some(active_c) = *selected_cluster.read() {
                    if let Some(&(_, label, color)) = cluster_metadata.iter().find(|(id, _, _)| *id == active_c) {
                        button {
                            class: "btn btn-sm btn-primary",
                            style: "border-color: {color};",
                            onclick: move |_| {
                                selected_cluster.set(None);
                                let _ = document::eval("window.__refGraph && window.__refGraph.clearClusterFocus();");
                            },
                            title: "Click to reset cluster filter and show all groups",
                            "🏷️ {label} ✕"
                        }
                    }
                }

                // Universal Navigation & Deep Zoom Controls
                button {
                    class: "btn btn-sm",
                    onclick: move |_| {
                        let _ = document::eval("window.__refGraph && window.__refGraph.zoomIn();");
                    },
                    title: "Zoom In (or scroll wheel)",
                    "➕"
                }
                button {
                    class: "btn btn-sm",
                    onclick: move |_| {
                        let _ = document::eval("window.__refGraph && window.__refGraph.zoomOut();");
                    },
                    title: "Zoom Out (or scroll wheel)",
                    "➖"
                }
                span {
                    id: "graph-zoom-badge",
                    class: "stat-badge",
                    title: "Current Zoom Level",
                    "100%"
                }
                button {
                    class: "btn btn-sm",
                    onclick: move |_| {
                        let _ = document::eval("window.__refGraph && window.__refGraph.fitToBounds();");
                    },
                    title: "Fit entire landscape to screen",
                    "🎯 Fit View"
                }
                button {
                    class: "btn btn-sm",
                    onclick: move |_| {
                        let _ = document::eval("window.__refGraph && window.__refGraph.focusSelected();");
                    },
                    title: "Center viewport on selected paper",
                    "🎯 Focus Selected"
                }
            }

            // Legend Panel
            if mode == LandscapeMode::Reference {
                div { class: "graph-legend", style: "max-height: 260px; overflow-y: auto;",
                    div { class: "legend-item",
                        span { class: "legend-dot", style: "background: #38bdf8;" }
                        span { "Outbound Reference (Cited by selected)" }
                    }
                    div { class: "legend-item",
                        span { class: "legend-dot", style: "background: #f59e0b;" }
                        span { "Inbound Citation (Citing selected)" }
                    }
                    if *show_ghosts.read() {
                        div { class: "legend-item",
                            span { class: "legend-dot", style: "border: 2px dashed #c084fc; background: rgba(192, 132, 252, 0.25);" }
                            span { "Discovered Landmark ({ghost_count} unowned seminal works)" }
                        }
                    }
                    div { style: "height: 1px; background: var(--border); margin: 3px 0;" }
                    div { style: "display: flex; align-items: center; justify-content: space-between; margin-bottom: 2px;",
                        span { style: "font-weight: 600; font-size: 11px; color: var(--text-primary);", "Topic Groups" }
                        if selected_cluster.read().is_some() {
                            button {
                                class: "btn btn-xs",
                                style: "font-size: 10px; padding: 1px 6px;",
                                onclick: move |_| {
                                    selected_cluster.set(None);
                                    let _ = document::eval("window.__refGraph && window.__refGraph.clearClusterFocus();");
                                },
                                "Show All"
                            }
                        }
                    }
                    for &(c_id, label, color) in cluster_metadata.iter() {
                        {
                            let is_active = *selected_cluster.read() == Some(c_id);
                            let item_class = if is_active { "legend-item clickable active" } else { "legend-item clickable" };
                            let cnt = cluster_counts.get(&c_id).copied().unwrap_or(0);
                            rsx! {
                                div {
                                    key: "{c_id}",
                                    class: "{item_class}",
                                    onclick: move |_| {
                                        let cur = *selected_cluster.read();
                                        if cur == Some(c_id) {
                                            selected_cluster.set(None);
                                            let _ = document::eval("window.__refGraph && window.__refGraph.clearClusterFocus();");
                                        } else {
                                            selected_cluster.set(Some(c_id));
                                            let js = format!("window.__refGraph && window.__refGraph.focusCluster({c_id});");
                                            let _ = document::eval(&js);
                                        }
                                    },
                                    span { class: "legend-dot", style: "background: {color};" }
                                    span { class: "legend-label", "{label}" }
                                    if cnt > 0 {
                                        span { class: "legend-count", "({cnt})" }
                                    }
                                }
                            }
                        }
                    }
                }
            } else {
                div { class: "graph-legend",
                    style: "max-height: 260px; overflow-y: auto;",
                    div { style: "display: flex; align-items: center; justify-content: space-between; margin-bottom: 4px;",
                        span { style: "font-weight: 600; font-size: 11px; color: var(--text-primary);", "Semantic Topic Groups" }
                        if selected_cluster.read().is_some() {
                            button {
                                class: "btn btn-xs",
                                style: "font-size: 10px; padding: 1px 6px;",
                                onclick: move |_| {
                                    selected_cluster.set(None);
                                    let _ = document::eval("window.__refGraph && window.__refGraph.clearClusterFocus();");
                                },
                                "Show All"
                            }
                        }
                    }
                    for &(c_id, label, color) in cluster_metadata.iter() {
                        {
                            let is_active = *selected_cluster.read() == Some(c_id);
                            let item_class = if is_active { "legend-item clickable active" } else { "legend-item clickable" };
                            let cnt = cluster_counts.get(&c_id).copied().unwrap_or(0);
                            rsx! {
                                div {
                                    key: "{c_id}",
                                    class: "{item_class}",
                                    onclick: move |_| {
                                        let cur = *selected_cluster.read();
                                        if cur == Some(c_id) {
                                            selected_cluster.set(None);
                                            let _ = document::eval("window.__refGraph && window.__refGraph.clearClusterFocus();");
                                        } else {
                                            selected_cluster.set(Some(c_id));
                                            let js = format!("window.__refGraph && window.__refGraph.focusCluster({c_id});");
                                            let _ = document::eval(&js);
                                        }
                                    },
                                    span { class: "legend-dot", style: "background: {color};" }
                                    span { class: "legend-label", "{label}" }
                                    if cnt > 0 {
                                        span { class: "legend-count", "({cnt})" }
                                    }
                                }
                            }
                        }
                    }
                }
            }

            div {
                id: "graph-tooltip",
                class: "graph-tooltip hidden",
            }

            if total_nodes == 0 {
                div { class: "graph-empty-state",
                    h3 { style: "margin-bottom: 8px; font-weight: 600;", "No Projections Found" }
                    p { "Semantic vector projections are currently being computed and saved in the SQLite database." }
                }
            }
        }
    }
}
