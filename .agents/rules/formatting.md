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

2. **Qt6 (`gui-qt`) & Windows MSVC Portability**:
   - Build and test Qt changes with `cmake --build build -j && ctest --test-dir build --output-on-failure`.
   - Pass `path.string().c_str()` (not `path.c_str()`, which is `wchar_t*` on Windows) to C APIs like `sqlite3_open*`.
   - Use `qputenv`/`qunsetenv` instead of POSIX `setenv`/`unsetenv` in tests.
   - Ensure Windows CI/Release uses `vcpkg` feature `sqlite3[core,fts5]:x64-windows` so FTS5 search works.

---

## 2. CLI vs. rust-analyzer Parity

A common disconnect occurs when CLI checks report success but `rust-analyzer` in the IDE shows errors or red squigglies:

| Dimension | CLI Agent Command | Why It Matters |
| :--- | :--- | :--- |
| **Target Scope** | `cargo check --workspace --all-targets` | Plain `cargo check` ignores `tests/`, `benches/`, and `#[cfg(test)]` modules. `rust-analyzer` checks all targets by default. |
| **Workspace Members** | Always pass `--workspace` | `Cargo.toml` includes `mouse-core`, `mouse-cli`, and `mouse-mcp` (legacy GUIs are archived on separate branches). |
| **Code Formatting** | `cargo fmt --all -- --check` | `rust-analyzer` and IDE format-on-save reformat files on save; unformatted commits create format thrashing and syntax confusion. |
| **Lints** | `cargo clippy --workspace --all-targets` | Matches the IDE language server diagnostics when check-on-save uses clippy. |

---

## 3. Mandatory Verification Checklist

Before concluding any refactor, feature, or bugfix:
1. `cargo fmt --all` (verify clean with `cargo fmt --all -- --check`)
2. `cargo check --workspace --all-targets`
3. `cargo test -p <crate>` (or `cargo test --workspace`)
