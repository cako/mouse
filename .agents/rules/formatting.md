# Formatting Standards & IDE (rust-analyzer) Parity for Mouse

This rule establishes code formatting requirements and CLI-to-IDE alignment across the `mouse` workspace.

---

## 1. Rustfmt Standards & Automated Formatting

1. **Mandatory Formatting**:
   - Every file change **must** be formatted before concluding an agent turn.
   - Run:
     ```bash
     cargo fmt --all
     ```
   - Verify that no unformatted code remains:
     ```bash
     cargo fmt --all -- --check
     ```
   - No task should leave formatting differences that trigger dirty git states upon editor save.

2. **Dioxus RSX Macro Formatting & Safety**:
   - In `crates/mouse-gui-dioxus`, avoid placing complex logic, closures, or strings with nested quotes directly inside `rsx!` element bodies or interpolated strings (e.g. `"{doc.field.map(|x| format!(...))}"`).
   - Pre-compute string representations and formatting outside `rsx!` into local variables (e.g., `let simhash_str = ...;`), then interpolate the simple identifier `"{simhash_str}"`.
   - Wrap raw Rust expressions and function calls inside `{ ... }` blocks within elements.
   - Keep RSX trees modular by breaking large subtrees into dedicated helper functions (e.g. `render_metadata_inspector`, `render_context_menu`). This prevents macro expansion diagnostic spans from covering hundreds of lines in `rust-analyzer`.

---

## 2. CLI vs. rust-analyzer Parity

A common disconnect occurs when CLI checks report success but `rust-analyzer` in the IDE shows errors or red squigglies:

| Dimension | CLI Agent Command | Why It Matters |
| :--- | :--- | :--- |
| **Target Scope** | `cargo check --workspace --all-targets` | Plain `cargo check` ignores `tests/`, `benches/`, and `#[cfg(test)]` modules. `rust-analyzer` checks all targets by default. |
| **Workspace Members** | Always pass `--workspace` | `Cargo.toml` sets `default-members = ["crates/mouse-core", "crates/mouse-gui-dioxus"]`. Omitting `--workspace` skips `mouse-gui-eframe`. |
| **Code Formatting** | `cargo fmt --all -- --check` | `rust-analyzer` and IDE format-on-save reformat files on save; unformatted commits create format thrashing and syntax confusion. |
| **Lints** | `cargo clippy --workspace --all-targets` | Matches the IDE language server diagnostics when check-on-save uses clippy. |

---

## 3. Mandatory Verification Checklist

Before concluding any refactor, feature, or bugfix:
1. `cargo fmt --all` (verify clean with `cargo fmt --all -- --check`)
2. `cargo check --workspace --all-targets`
3. `cargo test -p <crate>` (or `cargo test --workspace`)
