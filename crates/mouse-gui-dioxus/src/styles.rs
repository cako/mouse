pub const APP_CSS: &str = r#"
:root {
  --bg-app: #F8FAFC;
  --bg-panel: #FFFFFF;
  --bg-panel-alt: #F1F5F9;
  --bg-hover: #EEF2FF;
  --border: #E2E8F0;
  --border-focus: #818CF8;
  --text-primary: #0F172A;
  --text-secondary: #475569;
  --text-muted: #94A3B8;
  --accent: #4F46E5;
  --accent-hover: #4338CA;
  --accent-active: #3730A3;
  --accent-subtle: #EEF2FF;
  --accent-border: #C7D2FE;
  --success: #10B981;
  --success-bg: #ECFDF5;
  --badge-arxiv-bg: #FEE2E2;
  --badge-arxiv-text: #991B1B;
  --badge-doi-bg: #DBEAFE;
  --badge-doi-text: #1E40AF;
  --badge-year-bg: #F1F5F9;
  --badge-year-text: #334155;
  --code-bg: #0F172A;
  --code-text: #A7F3D0;
}

[data-theme="dark"] {
  --bg-app: #0B0F19;
  --bg-panel: #131B2E;
  --bg-panel-alt: #1E293B;
  --bg-hover: #1E1B4B;
  --border: #223049;
  --border-focus: #6366F1;
  --text-primary: #F8FAFC;
  --text-secondary: #94A3B8;
  --text-muted: #64748B;
  --accent: #6366F1;
  --accent-hover: #818CF8;
  --accent-active: #4F46E5;
  --accent-subtle: #1E1B4B;
  --accent-border: #3730A3;
  --success: #34D399;
  --success-bg: #064E3B;
  --badge-arxiv-bg: #451A1A;
  --badge-arxiv-text: #FCA5A5;
  --badge-doi-bg: #1E3A8A;
  --badge-doi-text: #93C5FD;
  --badge-year-bg: #1E293B;
  --badge-year-text: #CBD5E1;
  --code-bg: #0A0D14;
  --code-text: #6EE7B7;
}

* {
  box-sizing: border-box;
  margin: 0;
  padding: 0;
  user-select: none;
}

body {
  font-family: -apple-system, BlinkMacSystemFont, "Inter", "Segoe UI", Roboto, Helvetica, Arial, sans-serif;
  font-size: 13.5px;
  background-color: var(--bg-app);
  color: var(--text-primary);
  line-height: 1.45;
  overflow: hidden;
  height: 100vh;
  width: 100vw;
}

/* App Layout */
.app-shell {
  display: flex;
  flex-direction: column;
  height: 100vh;
  width: 100vw;
  background: var(--bg-app);
}

/* Header */
.app-header {
  height: 98px;
  background: var(--bg-panel);
  border-bottom: 1px solid var(--border);
  display: flex;
  flex-direction: column;
  padding: 10px 18px;
  gap: 8px;
  flex-shrink: 0;
}

.header-row-1 {
  display: flex;
  align-items: center;
  justify-content: space-between;
}

.brand-section {
  display: flex;
  align-items: center;
  gap: 10px;
}

.brand-title {
  font-size: 18px;
  font-weight: 700;
  color: var(--text-primary);
  letter-spacing: -0.3px;
}

.brand-subtitle {
  font-size: 13px;
  color: var(--text-muted);
}

.dataset-pill {
  padding: 4px 10px;
  border-radius: 12px;
  font-size: 12px;
  font-weight: 600;
  border: 1px solid var(--accent-border);
  background: var(--accent-subtle);
  color: var(--accent);
  cursor: pointer;
  transition: all 0.15s ease;
}

.dataset-pill:hover {
  filter: brightness(0.95);
}

.header-actions {
  display: flex;
  align-items: center;
  gap: 8px;
}

/* Tactile Buttons */
.btn {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  gap: 6px;
  padding: 6px 12px;
  font-size: 13px;
  font-weight: 500;
  border-radius: 6px;
  border: 1px solid var(--border);
  background: var(--bg-panel);
  color: var(--text-primary);
  cursor: pointer;
  transition: all 0.1s ease;
  box-shadow: 0 1px 2px rgba(0, 0, 0, 0.04);
}

.btn:hover {
  background: var(--bg-hover);
  border-color: var(--accent);
  color: var(--accent);
}

.btn:active {
  background: var(--accent);
  border-color: var(--accent-active);
  color: #FFFFFF !important;
  transform: translateY(1px);
  box-shadow: inset 0 1px 2px rgba(0, 0, 0, 0.2);
}

.btn-primary {
  background: var(--accent);
  border-color: var(--accent-active);
  color: #FFFFFF;
  font-weight: 600;
}

.btn-primary:hover {
  background: var(--accent-hover);
  color: #FFFFFF;
}

.btn-primary:active {
  background: var(--accent-active);
  transform: translateY(1px);
}

.btn-success {
  background: var(--success-bg);
  border-color: var(--success);
  color: var(--success);
  font-weight: 600;
}

/* Header Row 2: Search Bar & Count */
.header-row-2 {
  display: flex;
  align-items: center;
  gap: 12px;
}

.search-container {
  display: flex;
  align-items: center;
  flex: 1;
  background: var(--bg-panel-alt);
  border: 1px solid var(--border);
  border-radius: 6px;
  padding: 4px 10px;
  gap: 8px;
  transition: border-color 0.15s ease;
}

.search-container:focus-within {
  border-color: var(--border-focus);
  box-shadow: 0 0 0 2px var(--accent-subtle);
  background: var(--bg-panel);
}

.search-input {
  flex: 1;
  border: none;
  background: transparent;
  outline: none;
  font-size: 13px;
  color: var(--text-primary);
}

.search-input::placeholder {
  color: var(--text-muted);
}

.search-clear-btn {
  background: none;
  border: none;
  color: var(--text-muted);
  font-size: 12px;
  cursor: pointer;
  padding: 2px 4px;
  border-radius: 4px;
}

.search-clear-btn:hover {
  color: var(--text-primary);
  background: var(--border);
}

.results-count {
  font-size: 12.5px;
  color: var(--text-muted);
  white-space: nowrap;
}

/* Main Body: 3-column layout */
.app-body {
  display: flex;
  flex: 1;
  overflow: hidden;
}

/* Sidebar */
.app-sidebar {
  width: 250px;
  background: var(--bg-panel);
  border-right: 1px solid var(--border);
  display: flex;
  flex-direction: column;
  overflow-y: auto;
  padding: 14px 10px;
  gap: 18px;
  flex-shrink: 0;
}

.sidebar-section-title {
  font-size: 11px;
  font-weight: 700;
  text-transform: uppercase;
  letter-spacing: 0.5px;
  color: var(--text-muted);
  margin-bottom: 6px;
  padding-left: 8px;
}

.sidebar-item {
  display: flex;
  align-items: center;
  justify-content: space-between;
  padding: 6px 10px;
  border-radius: 6px;
  font-size: 13px;
  color: var(--text-secondary);
  cursor: pointer;
  transition: all 0.1s ease;
}

.sidebar-item:hover {
  background: var(--bg-hover);
  color: var(--accent);
}

.sidebar-item.active {
  background: var(--accent-subtle);
  color: var(--accent);
  font-weight: 600;
}

.sidebar-badge {
  font-size: 11px;
  background: var(--bg-panel-alt);
  color: var(--text-muted);
  padding: 1px 6px;
  border-radius: 10px;
}

/* Main Content: Table or Stacked List */
.app-content {
  flex: 1;
  background: var(--bg-app);
  display: flex;
  flex-direction: column;
  overflow: hidden;
}

/* Table View */
.table-container {
  flex: 1;
  overflow-y: auto;
  overflow-x: auto;
}

.doc-table {
  width: 100%;
  border-collapse: collapse;
  text-align: left;
}

.doc-table th {
  position: sticky;
  top: 0;
  background: var(--bg-panel);
  color: var(--text-muted);
  font-size: 11.5px;
  font-weight: 600;
  text-transform: uppercase;
  letter-spacing: 0.4px;
  padding: 8px 12px;
  border-bottom: 1px solid var(--border);
  z-index: 10;
}

.doc-table tr {
  border-bottom: 1px solid var(--border);
  cursor: pointer;
  transition: background-color 0.1s ease;
}

.doc-table tr:hover {
  background-color: var(--bg-hover);
}

.doc-table tr.selected {
  background-color: var(--accent-subtle);
  font-weight: 500;
}

.doc-table td {
  padding: 9px 12px;
  font-size: 13px;
  vertical-align: middle;
}

.doc-title-cell {
  font-weight: 600;
  color: var(--text-primary);
  max-width: 420px;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.doc-authors-cell {
  color: var(--text-secondary);
  max-width: 220px;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

/* Badge Pills */
.badge {
  display: inline-block;
  padding: 2px 7px;
  border-radius: 4px;
  font-size: 11px;
  font-weight: 600;
  font-family: "JetBrains Mono", monospace;
}

.badge-arxiv {
  background: var(--badge-arxiv-bg);
  color: var(--badge-arxiv-text);
}

.badge-doi {
  background: var(--badge-doi-bg);
  color: var(--badge-doi-text);
}

.badge-year {
  background: var(--badge-year-bg);
  color: var(--badge-year-text);
}

/* Stacked List View */
.stacked-list {
  display: flex;
  flex-direction: column;
  gap: 8px;
  padding: 12px;
  overflow-y: auto;
  flex: 1;
}

.stacked-card {
  background: var(--bg-panel);
  border: 1px solid var(--border);
  border-radius: 8px;
  padding: 14px;
  cursor: pointer;
  transition: all 0.12s ease;
  display: flex;
  flex-direction: column;
  gap: 6px;
}

.stacked-card:hover {
  border-color: var(--accent);
  box-shadow: 0 2px 6px rgba(0, 0, 0, 0.05);
}

.stacked-card.selected {
  border-color: var(--accent);
  background: var(--accent-subtle);
}

.card-title {
  font-size: 15px;
  font-weight: 600;
  color: var(--text-primary);
}

.card-meta {
  display: flex;
  align-items: center;
  gap: 8px;
  font-size: 12.5px;
  color: var(--text-secondary);
}

/* Inspector Panel */
.app-inspector {
  width: 380px;
  background: var(--bg-panel);
  border-left: 1px solid var(--border);
  display: flex;
  flex-direction: column;
  overflow-y: auto;
  padding: 18px;
  gap: 14px;
  flex-shrink: 0;
}

.inspector-title {
  font-size: 16px;
  font-weight: 700;
  line-height: 1.35;
  color: var(--text-primary);
}

.inspector-authors {
  font-size: 13.5px;
  color: var(--text-secondary);
}

.inspector-actions-row {
  display: flex;
  flex-wrap: wrap;
  gap: 6px;
}

.bibtex-preview {
  background: var(--code-bg);
  color: var(--code-text);
  font-family: "JetBrains Mono", monospace;
  font-size: 12px;
  padding: 12px;
  border-radius: 6px;
  overflow-x: auto;
  white-space: pre-wrap;
  line-height: 1.4;
  border: 1px solid var(--border);
}

.text-preview-box {
  background: var(--bg-panel-alt);
  border: 1px solid var(--border);
  border-radius: 6px;
  padding: 10px;
  font-size: 12px;
  line-height: 1.5;
  color: var(--text-secondary);
  max-height: 200px;
  overflow-y: auto;
}

/* Footer / Status Bar */
.app-footer {
  height: 28px;
  background: var(--bg-panel);
  border-top: 1px solid var(--border);
  display: flex;
  align-items: center;
  justify-content: space-between;
  padding: 0 14px;
  font-size: 12px;
  color: var(--text-muted);
  flex-shrink: 0;
}

.footer-notification {
  color: var(--success);
  font-weight: 600;
}
"#;
