pub const APP_CSS: &str = r#"
:root {
  /* Solarized Light / Warm Editorial Paper Palette */
  --bg-app: #FDF6E3;        /* Solarized base3: warm parchment */
  --bg-panel: #EEE8D5;      /* Solarized base2: soft linen surface */
  --bg-panel-alt: #E6DFCB;  /* shaded panel */
  --bg-hover: #E3DBC5;      /* warm subtle hover */
  --border: #D5CCA8;        /* soft muted border */
  --border-focus: #268BD2;  /* Solarized blue */
  --text-primary: #073642;  /* Solarized base02: deep reading slate, gentle on eyes */
  --text-secondary: #586E75;/* Solarized base01 */
  --text-muted: #839496;    /* Solarized base00 */
  --accent: #268BD2;        /* Solarized Blue: calm, academic */
  --accent-hover: #1F73AE;
  --accent-active: #185E8E;
  --accent-subtle: #E3EDE4; /* soft warm highlight */
  --accent-border: #9DC1D8;
  --success: #859900;       /* Solarized Green */
  --success-bg: #EAF0D2;
  --badge-arxiv-bg: #FBECE5;/* Terracotta/Rust tinted */
  --badge-arxiv-text: #CB4B16; /* Solarized Orange */
  --badge-doi-bg: #E1EFEF;  /* Cyan tinted */
  --badge-doi-text: #2AA198; /* Solarized Cyan */
  --badge-year-bg: #E3DBC7;
  --badge-year-text: #586E75;
  --code-bg: #002B36;       /* Solarized base03 */
  --code-text: #93A1A1;     /* Solarized base1 */
}

[data-theme="dark"] {
  /* Solarized Dark Palette */
  --bg-app: #002B36;        /* Solarized base03 */
  --bg-panel: #073642;      /* Solarized base02 */
  --bg-panel-alt: #0C414E;
  --bg-hover: #0E4856;
  --border: #135261;
  --border-focus: #268BD2;
  --text-primary: #93A1A1;  /* Solarized base1 */
  --text-secondary: #839496;/* Solarized base0 */
  --text-muted: #586E75;    /* Solarized base01 */
  --accent: #268BD2;        /* Solarized Blue */
  --accent-hover: #2AA198;  /* Solarized Cyan */
  --accent-active: #1D73A6;
  --accent-subtle: #09424F;
  --accent-border: #1B6577;
  --success: #859900;
  --success-bg: #153C1B;
  --badge-arxiv-bg: #381E15;
  --badge-arxiv-text: #CB4B16;
  --badge-doi-bg: #13383B;
  --badge-doi-text: #2AA198;
  --badge-year-bg: #0A3C4A;
  --badge-year-text: #839496;
  --code-bg: #001F27;
  --code-text: #859900;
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

/* App Shell */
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
  font-size: 17px;
  font-weight: 600;
  color: var(--text-primary);
  letter-spacing: -0.2px;
}

.brand-subtitle {
  font-size: 13px;
  color: var(--text-muted);
}

.dataset-pill {
  padding: 4px 10px;
  border-radius: 12px;
  font-size: 12px;
  font-weight: 500;
  border: 1px solid var(--accent-border);
  background: var(--accent-subtle);
  color: var(--accent);
  cursor: pointer;
  transition: all 0.12s ease;
}

.dataset-pill:hover {
  filter: brightness(0.96);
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
  box-shadow: inset 0 1px 2px rgba(0, 0, 0, 0.15);
}

.btn-primary {
  background: var(--accent);
  border-color: var(--accent-active);
  color: #FFFFFF;
  font-weight: 500;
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
  font-weight: 500;
}

/* Header Row 2: Search Bar */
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

/* Main Body Layout */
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
  gap: 16px;
  flex-shrink: 0;
}

.sidebar-section-title {
  font-size: 11px;
  font-weight: 600;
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
  font-weight: 400;
  color: var(--text-secondary);
  cursor: pointer;
  transition: all 0.1s ease;
}

.sidebar-item:hover {
  background: var(--bg-hover);
  color: var(--text-primary);
}

.sidebar-item.active {
  background: var(--accent-subtle);
  color: var(--accent);
  font-weight: 500;
}

.sidebar-badge {
  font-size: 11px;
  background: var(--bg-panel-alt);
  color: var(--text-muted);
  padding: 1px 6px;
  border-radius: 10px;
}

/* Main Content */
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
}

.doc-table td {
  padding: 8px 12px;
  font-size: 13px;
  font-weight: 400;
  vertical-align: middle;
}

/* Normal weight titles - no bolding on hover */
.doc-title-cell {
  font-weight: 400;
  color: var(--text-primary);
  max-width: 440px;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.doc-authors-cell {
  font-weight: 400;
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
  font-weight: 500;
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
  padding: 12px 14px;
  cursor: pointer;
  transition: all 0.1s ease;
  display: flex;
  flex-direction: column;
  gap: 5px;
}

.stacked-card:hover {
  border-color: var(--accent);
  box-shadow: 0 1px 4px rgba(0, 0, 0, 0.05);
}

.stacked-card.selected {
  border-color: var(--accent);
  background: var(--accent-subtle);
}

.card-title {
  font-size: 14.5px;
  font-weight: 500;
  color: var(--text-primary);
}

.card-meta {
  display: flex;
  align-items: center;
  gap: 8px;
  font-size: 12.5px;
  font-weight: 400;
  color: var(--text-secondary);
}

/* Right Inspector Panel */
.app-inspector {
  width: 390px;
  background: var(--bg-panel);
  border-left: 1px solid var(--border);
  display: flex;
  flex-direction: column;
  overflow-y: auto;
  padding: 16px;
  gap: 14px;
  flex-shrink: 0;
}

.inspector-header-section {
  display: flex;
  flex-direction: column;
  gap: 6px;
  border-bottom: 1px solid var(--border);
  padding-bottom: 12px;
}

.inspector-title {
  font-size: 15.5px;
  font-weight: 500;
  line-height: 1.35;
  color: var(--text-primary);
}

.inspector-authors {
  font-size: 13px;
  font-weight: 400;
  color: var(--text-secondary);
  line-height: 1.4;
}

.inspector-actions-row {
  display: flex;
  flex-wrap: wrap;
  gap: 6px;
}

/* Metadata Table in Inspector */
.meta-table {
  width: 100%;
  border-collapse: collapse;
  font-size: 12.5px;
}

.meta-table tr {
  border-bottom: 1px solid var(--border);
}

.meta-table td {
  padding: 6px 4px;
  vertical-align: top;
}

.meta-label {
  color: var(--text-muted);
  width: 95px;
  font-weight: 500;
  text-transform: uppercase;
  font-size: 11px;
  letter-spacing: 0.3px;
}

.meta-value {
  color: var(--text-primary);
  word-break: break-word;
}

.meta-code-val {
  font-family: "JetBrains Mono", monospace;
  font-size: 11.5px;
  background: var(--bg-panel-alt);
  padding: 1px 5px;
  border-radius: 3px;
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
  max-height: 180px;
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
  font-weight: 500;
}
"#;
