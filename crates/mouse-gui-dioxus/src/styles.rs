pub const APP_CSS: &str = r#"
:root {
  /* Modern Cool Neutral / Slate Palette (Linear, Raycast & Stripe standard) */
  --bg-app: #F8FAFC;        /* Slate-50: crisp, ultra-clean neutral */
  --bg-panel: #FFFFFF;      /* Pure white for panels, tables, cards, inspector */
  --bg-panel-alt: #F1F5F9;  /* Slate-100: search container, subtle backgrounds */
  --bg-hover: #F1F5F9;      /* Slate-100: clean subtle hover */
  --border: #E2E8F0;        /* Slate-200: clean hair-thin borders */
  --border-focus: #3B82F6;  /* Blue-500 focus ring */
  --text-primary: #0F172A;  /* Slate-900: high-contrast, deeply legible dark slate */
  --text-secondary: #475569;/* Slate-600: balanced subtitle/author text */
  --text-muted: #94A3B8;    /* Slate-400: subtle labels, icons, hints */
  --accent: #2563EB;        /* Blue-600: crisp, modern, authoritative accent */
  --accent-hover: #1D4ED8;  /* Blue-700 */
  --accent-active: #1E40AF; /* Blue-800 */
  --accent-subtle: #EFF6FF; /* Blue-50: very soft clean tint for selected rows */
  --accent-border: #BFDBFE; /* Blue-200 */
  --success: #16A34A;       /* Green-600 */
  --success-bg: #DCFCE7;    /* Green-100 */
  --badge-arxiv-bg: #FFF1F2;/* Rose-50 */
  --badge-arxiv-text: #E11D48; /* Rose-600 */
  --badge-doi-bg: #F0FDF4;  /* Emerald-50 */
  --badge-doi-text: #059669; /* Emerald-600 */
  --badge-year-bg: #F1F5F9; /* Slate-100 */
  --badge-year-text: #475569; /* Slate-600 */
  --badge-enriched-bg: #ECFDF5; /* Emerald-50 */
  --badge-enriched-text: #059669; /* Emerald-600 */
  --badge-enriched-border: #A7F3D0; /* Emerald-200 */
  --badge-unprocessed-bg: #FFFBEB; /* Amber-50 */
  --badge-unprocessed-text: #D97706; /* Amber-600 */
  --badge-unprocessed-border: #FDE68A; /* Amber-200 */
  --code-bg: #0F172A;       /* Slate-900 */
  --code-text: #E2E8F0;     /* Slate-200 */
}

[data-theme="dark"] {
  /* Modern Slate / Obsidian Dark Palette */
  --bg-app: #0B0F17;        /* Deep Obsidian */
  --bg-panel: #111827;      /* Gray-900 */
  --bg-panel-alt: #1F2937;  /* Gray-800 */
  --bg-hover: #1E293B;      /* Slate-800 */
  --border: #1E293B;        /* Slate-800 */
  --border-focus: #3B82F6;
  --text-primary: #F8FAFC;  /* Slate-50 */
  --text-secondary: #94A3B8;/* Slate-400 */
  --text-muted: #64748B;    /* Slate-500 */
  --accent: #3B82F6;        /* Blue-500 */
  --accent-hover: #60A5FA;  /* Blue-400 */
  --accent-active: #2563EB;
  --accent-subtle: #1E3A8A33; /* Soft dark blue wash */
  --accent-border: #1E40AF;
  --success: #22C55E;
  --success-bg: #14532D33;
  --badge-arxiv-bg: #88133733;
  --badge-arxiv-text: #FB7185;
  --badge-doi-bg: #064E3B33;
  --badge-doi-text: #34D399;
  --badge-year-bg: #1E293B;
  --badge-year-text: #94A3B8;
  --badge-enriched-bg: #064E3B40;
  --badge-enriched-text: #34D399;
  --badge-enriched-border: #059669;
  --badge-unprocessed-bg: #78350F33;
  --badge-unprocessed-text: #FBBF24;
  --badge-unprocessed-border: #B45309;
  --code-bg: #020617;
  --code-text: #93C5FD;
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
  -webkit-font-smoothing: antialiased;
  -moz-osx-font-smoothing: grayscale;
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
  box-shadow: 0 1px 3px 0 rgba(0, 0, 0, 0.02);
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
  letter-spacing: -0.3px;
}

.brand-subtitle {
  font-size: 13px;
  color: var(--text-muted);
}

.dataset-pill {
  padding: 3px 9px;
  border-radius: 12px;
  font-size: 11.5px;
  font-weight: 500;
  border: 1px solid var(--border);
  background: var(--bg-panel-alt);
  color: var(--text-secondary);
  cursor: pointer;
  transition: all 0.12s ease;
}

.dataset-pill:hover {
  background: var(--bg-hover);
  color: var(--text-primary);
  border-color: #CBD5E1;
}

.header-actions {
  display: flex;
  align-items: center;
  gap: 8px;
}

/* Clickable Paths */
.meta-clickable-path {
  color: var(--accent);
  cursor: pointer;
  text-decoration: underline;
  word-break: break-all;
  transition: opacity 0.1s ease;
}

.meta-clickable-path:hover {
  opacity: 0.8;
  color: var(--accent-hover);
}

.path-actions {
  display: flex;
  align-items: center;
  gap: 8px;
  margin-top: 4px;
}

.path-btn {
  font-size: 11px;
  padding: 2px 7px;
  border-radius: 4px;
  background: var(--bg-hover);
  border: 1px solid var(--border);
  color: var(--text-primary);
  cursor: pointer;
  transition: all 0.1s ease;
}

.path-btn:hover {
  background: var(--accent);
  color: #FFFFFF;
  border-color: var(--accent);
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
  transition: all 0.12s cubic-bezier(0.4, 0, 0.2, 1);
  box-shadow: 0 1px 2px 0 rgba(0, 0, 0, 0.05);
}

.btn:hover {
  background: var(--bg-hover);
  border-color: #CBD5E1;
  color: var(--text-primary);
}

.btn:active {
  background: var(--bg-panel-alt);
  border-color: #94A3B8;
  transform: translateY(1px);
  box-shadow: inset 0 1px 2px rgba(0, 0, 0, 0.08);
}

.btn-primary {
  background: var(--accent);
  border-color: var(--accent);
  color: #FFFFFF;
  font-weight: 500;
  box-shadow: 0 1px 3px 0 rgba(37, 99, 235, 0.25);
}

.btn-primary:hover {
  background: var(--accent-hover);
  border-color: var(--accent-hover);
  color: #FFFFFF;
}

.btn-primary:active {
  background: var(--accent-active);
  border-color: var(--accent-active);
  transform: translateY(1px);
}

.btn-success {
  background: var(--success-bg);
  border-color: var(--success);
  color: var(--success);
  font-weight: 500;
}

.btn-danger {
  background: #EF4444;
  border-color: #DC2626;
  color: #FFFFFF;
  font-weight: 500;
  box-shadow: 0 1px 2px 0 rgba(239, 68, 68, 0.2);
}

.btn-danger:hover {
  background: #DC2626;
  border-color: #B91C1C;
  color: #FFFFFF;
}

.btn-danger:active {
  background: #B91C1C;
  transform: translateY(1px);
}

.duplicate-alert-box {
  background: #FEF2F2;
  border: 1px solid #FECACA;
  border-left: 4px solid #EF4444;
  border-radius: 6px;
  padding: 12px;
  margin-bottom: 14px;
}

[data-theme="dark"] .duplicate-alert-box {
  background: #450A0A33;
  border-color: #7F1D1D;
  border-left-color: #EF4444;
}

.badge-duplicate {
  background: #FEF2F2;
  color: #DC2626;
  border: 1px solid #FECACA;
  font-weight: 600;
}

[data-theme="dark"] .badge-duplicate {
  background: #7F1D1D44;
  color: #F87171;
  border-color: #7F1D1D;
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
  background: var(--bg-panel);
  border: 1px solid var(--border);
  border-radius: 6px;
  padding: 5px 12px;
  gap: 8px;
  transition: all 0.15s ease;
  box-shadow: 0 1px 2px 0 rgba(0, 0, 0, 0.03);
}

.search-container:focus-within {
  border-color: var(--border-focus);
  box-shadow: 0 0 0 3px rgba(59, 130, 246, 0.15);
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
  padding: 2px 5px;
  border-radius: 4px;
}

.search-clear-btn:hover {
  color: var(--text-primary);
  background: var(--bg-panel-alt);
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
  min-width: 160px;
  max-width: 650px;
  background: var(--bg-app);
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
  min-width: 0;
  gap: 8px;
}

.sidebar-item > span:first-child {
  flex: 1;
  min-width: 0;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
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
  color: var(--text-secondary);
  padding: 1px 7px;
  border-radius: 10px;
  flex-shrink: 0;
}

/* Main Content */
.app-content {
  flex: 1;
  min-width: 0;
  background: var(--bg-panel);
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
  table-layout: fixed;
}

.doc-table th {
  position: sticky;
  top: 0;
  background: var(--bg-app);
  color: var(--text-muted);
  font-size: 11.5px;
  font-weight: 600;
  text-transform: uppercase;
  letter-spacing: 0.4px;
  padding: 9px 12px;
  border-bottom: 1px solid var(--border);
  z-index: 10;
  box-sizing: border-box;
  user-select: none;
  cursor: pointer;
  transition: color 0.12s ease;
}

.doc-table th:hover {
  color: var(--text-primary);
}

.sort-indicator {
  margin-left: 5px;
  font-size: 10px;
  color: var(--accent);
  display: inline-block;
  vertical-align: middle;
}

.col-resizer {
  position: absolute;
  top: 0;
  right: 0;
  width: 8px;
  height: 100%;
  cursor: col-resize;
  user-select: none;
  z-index: 12;
}

.col-resizer::after {
  content: "";
  position: absolute;
  top: 20%;
  bottom: 20%;
  right: 0;
  width: 1px;
  background: var(--border);
  transition: all 0.15s ease;
}

.col-resizer:hover::after,
.col-resizer.active::after {
  top: 0;
  bottom: 0;
  width: 3px;
  background: var(--accent);
}

.th-label {
  display: block;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
  pointer-events: none;
}

.doc-table tr {
  height: 37px;
  max-height: 37px;
  box-sizing: border-box;
  background: var(--bg-panel);
  border-bottom: 1px solid #F1F5F9;
  cursor: pointer;
  transition: background-color 0.1s ease;
}

[data-theme="dark"] .doc-table tr {
  border-bottom: 1px solid #1E293B;
}

.doc-table tr:hover {
  background-color: var(--bg-hover);
}

.doc-table tr.selected {
  background-color: var(--accent-subtle);
}

.doc-table td {
  height: 37px;
  max-height: 37px;
  padding: 6px 12px;
  font-size: 13px;
  font-weight: 400;
  vertical-align: middle;
  box-sizing: border-box;
  overflow: hidden;
  white-space: nowrap;
}

.col-title {
  box-sizing: border-box;
}

.col-authors {
  box-sizing: border-box;
}

.col-year {
  text-align: center;
  box-sizing: border-box;
}

.col-venue {
  box-sizing: border-box;
}

/* Normal weight titles - no bolding on hover */
.doc-title-cell {
  font-weight: 400;
  color: var(--text-primary);
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.formatted-title {
  display: inline;
}

.formatted-title i,
.formatted-title em {
  font-style: italic;
}

.formatted-title b,
.formatted-title strong {
  font-weight: 600;
}

.formatted-title sup,
.formatted-title sub {
  font-size: 75%;
  line-height: 0;
  position: relative;
  vertical-align: baseline;
}

.formatted-title sup {
  top: -0.45em;
}

.formatted-title sub {
  bottom: -0.2em;
}

.doc-authors-cell {
  font-weight: 400;
  color: var(--text-secondary);
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.author-bubbles-container {
  display: flex;
  flex-wrap: nowrap;
  gap: 4px;
  align-items: center;
  overflow: hidden;
}

.author-bubble {
  display: inline-flex;
  align-items: center;
  padding: 1px 7px;
  border-radius: 12px;
  font-size: 11px;
  font-weight: 500;
  background: var(--bg-panel-alt);
  color: var(--text-secondary);
  border: 1px solid var(--border);
  cursor: pointer;
  white-space: nowrap;
  flex-shrink: 0;
  transition: all 0.12s ease;
  user-select: none;
}

.author-bubble:hover {
  background: var(--accent-subtle);
  color: var(--accent);
  border-color: var(--accent);
  transform: translateY(-1px);
}

.author-bubble.active {
  background: var(--accent);
  color: #FFFFFF;
  border-color: var(--accent);
  font-weight: 600;
}

.doc-year-cell {
  text-align: center;
  white-space: nowrap;
}

.doc-venue-cell {
  color: var(--text-secondary);
  font-size: 12.5px;
  overflow: hidden;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.venue-badge {
  color: var(--text-secondary);
  font-size: 12.5px;
  cursor: pointer;
  transition: all 0.12s ease;
  padding: 1px 4px;
  border-radius: 4px;
}

.venue-badge:hover {
  color: var(--accent);
  background: var(--accent-subtle);
}

.venue-badge.active {
  color: var(--accent);
  font-weight: 600;
  background: var(--accent-subtle);
  border: 1px solid var(--accent);
}

/* Badge Pills */
.badge {
  display: inline-block;
  padding: 2px 7px;
  border-radius: 4px;
  font-size: 11px;
  font-weight: 500;
  font-family: -apple-system, BlinkMacSystemFont, "Inter", monospace;
  border: 1px solid transparent;
}

.badge-arxiv {
  background: var(--badge-arxiv-bg);
  color: var(--badge-arxiv-text);
  border-color: #FECDD3;
}

[data-theme="dark"] .badge-arxiv {
  border-color: #881337;
}

.badge-doi {
  background: var(--badge-doi-bg);
  color: var(--badge-doi-text);
  border-color: #BBF7D0;
}

[data-theme="dark"] .badge-doi {
  border-color: #064E3B;
}

.badge-year {
  background: var(--badge-year-bg);
  color: var(--badge-year-text);
  border-color: var(--border);
  cursor: pointer;
  transition: all 0.12s ease;
  user-select: none;
}

.badge-year:hover {
  background: var(--accent-subtle);
  color: var(--accent);
  border-color: var(--accent);
}

.badge-year.active {
  background: var(--accent);
  color: #FFFFFF;
  border-color: var(--accent);
  font-weight: 600;
}

.badge-enriched {
  background: var(--badge-enriched-bg);
  color: var(--badge-enriched-text);
  border-color: var(--badge-enriched-border);
  font-weight: 600;
}

.badge-unprocessed {
  background: var(--badge-unprocessed-bg);
  color: var(--badge-unprocessed-text);
  border-color: var(--badge-unprocessed-border);
  font-weight: 500;
}

/* Status Cards in Detail Inspector */
.status-card-enriched {
  background: var(--badge-enriched-bg);
  border: 1px solid var(--badge-enriched-border);
  border-radius: 8px;
  padding: 10px 12px;
  margin-bottom: 10px;
}

.status-card-unprocessed {
  background: var(--badge-unprocessed-bg);
  border: 1px solid var(--badge-unprocessed-border);
  border-radius: 8px;
  padding: 10px 12px;
  margin-bottom: 10px;
}

.status-card-title {
  font-size: 13px;
  font-weight: 600;
  display: flex;
  align-items: center;
  justify-content: space-between;
}

.status-card-enriched .status-card-title {
  color: var(--badge-enriched-text);
}

.status-card-unprocessed .status-card-title {
  color: var(--badge-unprocessed-text);
}

.status-card-desc {
  font-size: 12px;
  color: var(--text-secondary);
  margin-top: 5px;
  line-height: 1.45;
}

.status-chips-row {
  display: flex;
  flex-wrap: wrap;
  gap: 6px;
  margin-top: 8px;
}

.status-chip {
  font-size: 11px;
  padding: 2px 7px;
  border-radius: 4px;
  background: var(--bg-panel);
  border: 1px solid var(--border);
  color: var(--text-primary);
  font-weight: 500;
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
  height: 76px;
  min-height: 76px;
  max-height: 76px;
  box-sizing: border-box;
  background: var(--bg-panel);
  border: 1px solid var(--border);
  border-radius: 8px;
  padding: 10px 14px;
  cursor: pointer;
  transition: all 0.12s ease;
  display: flex;
  flex-direction: column;
  justify-content: center;
  gap: 5px;
  box-shadow: 0 1px 2px 0 rgba(0, 0, 0, 0.02);
  flex-shrink: 0;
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
  min-width: 240px;
  max-width: 850px;
  background: var(--bg-panel);
  border-left: 1px solid var(--border);
  display: flex;
  flex-direction: column;
  overflow-y: auto;
  height: 100%;
  padding: 16px;
  gap: 14px;
  flex-shrink: 0;
}

/* Resizer Splitter between Panels (Sidebar & Inspector) */
.panel-resizer {
  width: 6px;
  margin-left: -3px;
  margin-right: -3px;
  cursor: col-resize;
  background: transparent;
  transition: background-color 0.15s ease;
  flex-shrink: 0;
  position: relative;
  z-index: 20;
  user-select: none;
}

.panel-resizer:hover,
.panel-resizer.active {
  background: var(--accent);
}

/* Fullscreen Overlay during active drag-resizing */
.resize-overlay {
  position: fixed;
  inset: 0;
  z-index: 99999;
  cursor: col-resize !important;
  user-select: none;
  background: transparent;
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
  font-size: 12px;
}

.meta-table th {
  position: sticky;
  top: 0;
  background: var(--bg-app);
  color: var(--text-muted);
  font-size: 11px;
  font-weight: 600;
  text-transform: uppercase;
  letter-spacing: 0.4px;
  padding: 7px 8px;
  border-bottom: 1px solid var(--border);
  text-align: left;
}

.meta-th-name {
  width: 125px;
}

.meta-th-val {
  /* flexible */
}

.meta-table tr {
  border-bottom: 1px solid var(--border);
}

.meta-table tr:hover {
  background-color: var(--bg-hover);
}

.meta-table td {
  padding: 6px 8px;
  vertical-align: top;
}

.meta-label {
  color: var(--text-secondary);
  width: 125px;
  font-weight: 600;
  font-size: 11px;
  font-family: ui-monospace, SFMono-Regular, "SF Mono", Menlo, Consolas, "Liberation Mono", monospace;
  letter-spacing: 0.2px;
  word-break: break-all;
}

.meta-value {
  color: var(--text-primary);
  word-break: break-word;
  user-select: text;
  line-height: 1.4;
}

.meta-code-val {
  font-family: -apple-system, BlinkMacSystemFont, "JetBrains Mono", monospace;
  font-size: 11.5px;
  background: var(--bg-panel-alt);
  padding: 2px 6px;
  border-radius: 4px;
  border: 1px solid var(--border);
  color: var(--text-secondary);
}

/* Context Menu */
.context-menu {
  position: fixed;
  min-width: 220px;
  background: var(--bg-panel);
  border: 1px solid var(--border);
  border-radius: 8px;
  box-shadow: 0 10px 25px -5px rgba(0, 0, 0, 0.18), 0 8px 10px -6px rgba(0, 0, 0, 0.12);
  padding: 5px;
  display: flex;
  flex-direction: column;
  z-index: 1000;
  backdrop-filter: blur(8px);
}

.context-menu-item {
  display: flex;
  align-items: center;
  gap: 8px;
  padding: 6px 10px;
  font-size: 12.5px;
  color: var(--text-primary);
  border-radius: 5px;
  cursor: pointer;
  transition: all 0.1s ease;
  user-select: none;
}

.context-menu-item:hover {
  background: var(--accent);
  color: #FFFFFF;
}

.context-menu-item.danger {
  color: #EF4444;
}

.context-menu-item.danger:hover {
  background: #EF4444;
  color: #FFFFFF;
}

.context-menu-divider {
  height: 1px;
  background: var(--border);
  margin: 4px 2px;
}

/* Modal Confirmation Dialog */
.modal-backdrop {
  position: fixed;
  inset: 0;
  background: rgba(15, 23, 42, 0.45);
  backdrop-filter: blur(4px);
  -webkit-backdrop-filter: blur(4px);
  display: flex;
  align-items: center;
  justify-content: center;
  z-index: 2000;
  animation: fadeIn 0.15s ease-out;
}

.modal-dialog {
  background: var(--bg-panel);
  border: 1px solid var(--border);
  border-radius: 12px;
  width: 100%;
  max-width: 480px;
  padding: 22px 24px;
  box-shadow: 0 20px 25px -5px rgba(0, 0, 0, 0.25), 0 8px 10px -6px rgba(0, 0, 0, 0.15);
  display: flex;
  flex-direction: column;
  gap: 16px;
  animation: modalScale 0.15s cubic-bezier(0.16, 1, 0.3, 1);
}

.modal-header {
  display: flex;
  align-items: center;
  gap: 10px;
}

.modal-icon-danger {
  width: 36px;
  height: 36px;
  border-radius: 50%;
  background: #FEE2E2;
  color: #DC2626;
  display: flex;
  align-items: center;
  justify-content: center;
  font-size: 18px;
  flex-shrink: 0;
}

[data-theme="dark"] .modal-icon-danger {
  background: #7F1D1D40;
  color: #F87171;
}

.modal-title {
  font-size: 16px;
  font-weight: 600;
  color: var(--text-primary);
  margin: 0;
}

.modal-close-btn {
  background: transparent;
  border: none;
  color: var(--text-muted);
  font-size: 16px;
  cursor: pointer;
  margin-left: auto;
  padding: 4px 8px;
  border-radius: 4px;
  line-height: 1;
}

.modal-close-btn:hover {
  background: var(--bg-hover);
  color: var(--text-primary);
}

.modal-body {
  font-size: 13.5px;
  line-height: 1.5;
  color: var(--text-secondary);
  display: flex;
  flex-direction: column;
  gap: 10px;
}

.modal-body p {
  margin: 0;
}

.modal-doc-highlight {
  font-weight: 600;
  color: var(--text-primary);
  background: var(--bg-panel-alt);
  border: 1px solid var(--border);
  border-radius: 6px;
  padding: 8px 12px;
  max-height: 80px;
  overflow-y: auto;
  word-break: break-word;
}

.modal-note {
  font-size: 12px;
  color: var(--text-muted);
}

.modal-actions {
  display: flex;
  justify-content: flex-end;
  gap: 10px;
  margin-top: 6px;
}

@keyframes modalScale {
  from {
    opacity: 0;
    transform: scale(0.96);
  }
  to {
    opacity: 1;
    transform: scale(1);
  }
}

.text-preview-box {
  background: var(--bg-app);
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

/* Header Stage Pipeline Tracker */
.header-stage-tracker {
  display: flex;
  align-items: center;
  gap: 6px;
  background: var(--bg-panel-alt);
  border: 1px solid var(--border);
  border-radius: 20px;
  padding: 3px 8px;
}

.stage-pill {
  display: flex;
  align-items: center;
  gap: 5px;
  font-size: 11.5px;
  font-weight: 500;
  padding: 2px 6px;
  border-radius: 12px;
  user-select: none;
}

.stage-pill-num {
  width: 16px;
  height: 16px;
  border-radius: 50%;
  background: var(--accent);
  color: #FFFFFF;
  font-size: 10px;
  font-weight: 700;
  display: flex;
  align-items: center;
  justify-content: center;
}

.stage-pill-label {
  color: var(--text-secondary);
}

.stage-pill-count {
  font-weight: 700;
  color: var(--text-primary);
  background: var(--bg-hover);
  padding: 1px 5px;
  border-radius: 8px;
  font-size: 11px;
}

.stage-pill-arrow {
  color: var(--text-muted);
  font-size: 11px;
  user-select: none;
}

.stage-pill-planned {
  opacity: 0.65;
}

.stage-pill-planned .stage-pill-num {
  background: var(--text-muted);
}

/* Inspector Stage Progress Card */
.inspector-stage-card {
  background: var(--bg-panel-alt);
  border: 1px solid var(--border);
  border-radius: 8px;
  padding: 10px 12px;
  margin-bottom: 12px;
}

.inspector-stage-header {
  display: flex;
  justify-content: space-between;
  align-items: center;
  margin-bottom: 8px;
  font-size: 12px;
}

.stage-header-title {
  font-weight: 600;
  color: var(--text-primary);
}

.stage-header-pct {
  font-weight: 700;
  color: var(--accent);
  background: var(--accent-subtle);
  padding: 2px 7px;
  border-radius: 10px;
  border: 1px solid var(--accent-border);
}

.stage-progress-bar-track {
  width: 100%;
  height: 6px;
  background: var(--border);
  border-radius: 3px;
  overflow: hidden;
  margin-bottom: 10px;
}

.stage-progress-bar-fill {
  height: 100%;
  background: linear-gradient(90deg, var(--accent), #10B981);
  border-radius: 3px;
  transition: width 0.3s ease;
}

/* Header Batch Pipeline Toolbar */
.header-batch-toolbar {
  display: flex;
  align-items: center;
  gap: 6px;
  margin-left: 10px;
}

.btn-batch {
  display: inline-flex;
  align-items: center;
  gap: 4px;
  padding: 3px 9px;
  font-size: 11.5px;
  font-weight: 600;
  border-radius: 14px;
  border: 1px solid var(--border);
  background: var(--bg-panel-alt);
  color: var(--text-primary);
  cursor: pointer;
  transition: all 0.15s ease;
  user-select: none;
}

.btn-batch:hover:not(:disabled) {
  background: var(--bg-hover);
  border-color: var(--accent);
  color: var(--accent);
}

.btn-batch-all {
  background: var(--accent);
  color: #FFFFFF;
  border-color: var(--accent);
}

.btn-batch-all:hover:not(:disabled) {
  background: var(--accent-hover);
  color: #FFFFFF;
}

.btn-batch:disabled {
  opacity: 0.5;
  cursor: not-allowed;
}

/* Inspector Stage Progress Card & In-Stage Actions */
.stage-sections-list {
  display: flex;
  flex-direction: column;
  gap: 8px;
  margin-top: 10px;
}

.stage-section-item {
  background: var(--bg-app);
  border: 1px solid var(--border);
  border-radius: 6px;
  padding: 8px 10px;
  display: flex;
  flex-direction: column;
  gap: 6px;
}

.stage-section-item.completed {
  border-color: rgba(16, 185, 129, 0.4);
}

.stage-section-header {
  display: flex;
  justify-content: space-between;
  align-items: center;
}

.stage-section-title-wrap {
  display: flex;
  align-items: center;
  gap: 6px;
}

.stage-section-name {
  font-weight: 600;
  font-size: 12px;
  color: var(--text-primary);
}

.stage-section-badge {
  font-size: 11px;
  font-weight: 500;
  color: var(--accent);
  background: var(--accent-subtle);
  padding: 1px 6px;
  border-radius: 10px;
}

.stage-section-item.completed .stage-section-badge {
  color: var(--success);
  background: var(--success-subtle);
}

.stage-section-actions {
  display: flex;
  flex-wrap: wrap;
  gap: 6px;
}

.btn-stage-action {
  flex: 1;
  min-width: 65px;
  padding: 5px 8px;
  font-size: 11.5px;
  font-weight: 500;
  background: var(--bg-panel-alt);
  border: 1px solid var(--border);
  color: var(--text-primary);
  border-radius: 4px;
  cursor: pointer;
  display: inline-flex;
  align-items: center;
  justify-content: center;
  gap: 4px;
  transition: all 0.15s ease;
  user-select: none;
}

.btn-stage-action:hover {
  background: var(--bg-hover);
  border-color: var(--accent);
  color: var(--accent);
}

.btn-stage-primary {
  background: var(--accent-subtle);
  color: var(--accent);
  border-color: var(--accent);
  font-weight: 600;
}

.btn-stage-primary:hover {
  background: var(--accent);
  color: #FFFFFF;
}

.btn-stage-planned {
  opacity: 0.65;
  border-style: dashed;
}

/* Virtual Windowing Spacers */
.virtual-spacer-row {
  pointer-events: none !important;
  background: transparent !important;
  border: none !important;
  margin: 0 !important;
  padding: 0 !important;
}

.virtual-spacer-cell {
  pointer-events: none !important;
  background: transparent !important;
  border: none !important;
  margin: 0 !important;
  padding: 0 !important;
}

.virtual-spacer-card {
  pointer-events: none !important;
  background: transparent !important;
  border: none !important;
  margin: 0 !important;
  padding: 0 !important;
  flex-shrink: 0;
}

/* Reference Explorer Graph View */
.reference-explorer-container {
  position: relative;
  width: 100%;
  height: 100%;
  flex: 1;
  min-height: 0;
  overflow: hidden;
  background: var(--bg-app);
  display: flex;
  flex-direction: column;
}

.graph-canvas {
  width: 100%;
  height: 100%;
  flex: 1;
  min-height: 0;
  display: block;
  cursor: grab;
}

.graph-canvas:active {
  cursor: grabbing;
}

.graph-toolbar {
  position: absolute;
  top: 12px;
  left: 16px;
  display: flex;
  gap: 8px;
  align-items: center;
  background: var(--bg-panel);
  border: 1px solid var(--border);
  border-radius: 8px;
  padding: 6px 12px;
  box-shadow: 0 4px 12px rgba(0, 0, 0, 0.08);
  z-index: 10;
  backdrop-filter: blur(8px);
}

.graph-stats {
  display: flex;
  gap: 8px;
  margin-right: 6px;
  font-size: 12px;
  font-weight: 500;
  color: var(--text-secondary);
}

.stat-badge {
  background: var(--bg-panel-alt);
  padding: 3px 8px;
  border-radius: 6px;
  border: 1px solid var(--border);
}

.graph-legend {
  position: absolute;
  bottom: 16px;
  left: 16px;
  display: flex;
  flex-direction: column;
  gap: 5px;
  background: var(--bg-panel);
  border: 1px solid var(--border);
  border-radius: 8px;
  padding: 8px 12px;
  box-shadow: 0 4px 12px rgba(0, 0, 0, 0.12);
  z-index: 10;
  font-size: 11.5px;
  color: var(--text-secondary);
  pointer-events: auto;
  max-width: 320px;
}

.legend-item {
  display: flex;
  align-items: center;
  gap: 6px;
}

.legend-item.clickable {
  cursor: pointer;
  padding: 3px 6px;
  border-radius: 5px;
  transition: all 0.12s ease;
  user-select: none;
}

.legend-item.clickable:hover {
  background: var(--bg-hover);
  color: var(--text-primary);
}

.legend-item.clickable.active {
  background: rgba(59, 130, 246, 0.18);
  border: 1px solid #3b82f6;
  font-weight: 600;
  color: var(--text-primary);
}

.legend-label {
  flex: 1;
  white-space: nowrap;
  overflow: hidden;
  text-overflow: ellipsis;
}

.legend-count {
  font-size: 10px;
  opacity: 0.65;
  margin-left: 4px;
}

.legend-dot {
  width: 10px;
  height: 10px;
  border-radius: 50%;
  display: inline-block;
  flex-shrink: 0;
}

.graph-tooltip {
  position: absolute;
  pointer-events: none;
  background: var(--bg-panel);
  border: 1px solid var(--border);
  border-radius: 8px;
  padding: 10px 14px;
  box-shadow: 0 8px 24px rgba(0, 0, 0, 0.15);
  z-index: 20;
  max-width: 320px;
  font-size: 12px;
  color: var(--text-primary);
  transition: opacity 0.12s ease;
  transform: translate(-50%, -100%);
  margin-top: -12px;
}

.graph-tooltip.hidden {
  opacity: 0;
  pointer-events: none;
}

.graph-tooltip-title {
  font-weight: 600;
  font-size: 13px;
  line-height: 1.35;
  margin-bottom: 4px;
  color: var(--text-primary);
}

.graph-tooltip-meta {
  color: var(--text-secondary);
  font-size: 11.5px;
  margin-bottom: 6px;
}

.graph-tooltip-citations {
  display: flex;
  gap: 12px;
  font-size: 11px;
  font-weight: 500;
  border-top: 1px solid var(--border);
  padding-top: 6px;
  margin-top: 6px;
}

.graph-empty-state {
  position: absolute;
  top: 50%;
  left: 50%;
  transform: translate(-50%, -50%);
  text-align: center;
  color: var(--text-muted);
}
"#;
