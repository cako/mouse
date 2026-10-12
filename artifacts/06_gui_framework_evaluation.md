# 06: GUI Framework Evaluation (Dioxus, egui, Tauri & Web)

This document evaluates the desktop GUI framework options for **Mouse**, focusing on responsiveness, visual elegance ("sleekness"), and Linux system compatibility.

---

## 1. Candidate Frameworks Comparison

| Framework | Architecture | Linux Header Requirements | Performance & Startup | Visual Elegance ("Sleekness") | Evaluation Result |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **egui / `eframe`** | Immediate-mode Rust canvas (Vulkan / OpenGL / Software). | **Zero dev headers needed** (verified on system). | **Instant (< 10 ms)**, 60+ FPS, minimal memory (~35 MB). | Can look functional/retro by default; requires custom styling/cards for modern look. | **Active in Phase 1** (Proven, fast, stable). |
| **Dioxus Desktop** | Declarative Rust (React-like `rsx!`) rendering inside WebKitGTK. | **Requires `libglib2.0-dev` & `libwebkit2gtk-4.1-dev`** (`glib-2.0.pc` missing). | Moderate (~80–120 MB RAM), depends on WebKit process. | Exceptional: full Tailwind CSS, flexbox, modern glassmorphism. | **Desktop blocked on missing C dev headers**; Dioxus Web is viable. |
| **Tauri (Rust + TS)** | Rust core IPC + WebKitGTK webview with TypeScript/React. | **Requires `libwebkit2gtk-4.1-dev` & `libgtk-3-dev`**. | Fast IPC, WebKit memory footprint. | Maximum ecosystem: Shadcn/ui, Tailwind, Cytoscape.js, KaTeX. | **Desktop build blocked without headers**; Web mode viable. |
| **Axum + Web UI (React/TS)** | Rust core running local HTTP/WebSocket daemon + browser/PWA. | **Zero dev headers needed** (runs standard Node/Vite & local browser). | Ultra-fast Rust backend + hardware-accelerated Chrome/Firefox. | Unmatched: standard modern web design, Cytoscape knowledge graph, KaTeX. | **Top alternative for ultra-sleek UI** without Linux package friction. |

---

## 2. Technical Findings on Current Linux System

During test compilation on this machine:
1. `eframe` (egui) compiled and ran immediately with native Vulkan acceleration on Wayland/X11, indexing all 1,400+ papers without missing any dependencies.
2. `dioxus 0.6` desktop failed during build because `glib-sys` requires `glib-2.0.pc` (provided by `libglib2.0-dev`, which is not installed and requires root `sudo` to install).

---

## 3. Recommended Path Forward

To achieve the user's primary goal: **a sleek, highly responsive UI**:

### Strategy A: Polished Native `egui` (Current Active Implementation)
- We refine the `egui` theme with custom rounded cards, subtle border strokes, high-contrast academic typography, status badges, and collapsible inspector panels.
- Benefits: Single native binary, zero web browser overhead, sub-10ms startup.

### Strategy B: Rust Core + TypeScript Web Frontend (Decoupled & Modern)
- `mouse-core` exposes a fast local Axum REST/WebSocket server on `127.0.0.1:8080`.
- The frontend is built with React + TypeScript + Tailwind + Lucide + Cytoscape.js.
- Benefits:
  - Gives the absolute highest visual polish available today.
  - Allows interactive citation graphs with Cytoscape/D3.
  - Math formula rendering with KaTeX.
  - Works on any machine without needing WebKitGTK dev headers.
