# Testing Standards & Best Practices for Mouse

This rule specifies the required testing structure, organization, and fixture guidelines for the `mouse` workspace.

---

## 1. Two-Tier Test Structure

| Tier | Location | Scope & Visibility | Primary Purpose |
| :--- | :--- | :--- | :--- |
| **Unit Tests** | `crates/<crate>/src/` | Internal & private items (`super::*`) | Logic verification, edge cases, parser behavior, internal state transitions |
| **Integration Tests** | `crates/<crate>/tests/` | Public API only (`pub`) | Multi-component workflows, real filesystem parsing, external pipelines |

---

## 2. File Organization for Unit Tests

1. **Small/Medium Modules (<300 lines)**:
   - It is acceptable to keep `#[cfg(test)] mod tests { ... }` at the bottom of the source file if the test block is compact (under ~100 lines).

2. **Large Modules or Heavy Test Suites (>300 lines or >100 lines of tests)**:
   - **Do not inflate implementation files with hundreds of lines of tests and fixtures.**
   - Extract the test suite into a dedicated submodule file `src/<module>/tests.rs` (or `src/<module>/tests/`):
     ```rust
     // In src/<module>.rs
     #[cfg(test)]
     mod tests;
     ```
   - In `src/<module>/tests.rs`:
     ```rust
     use super::*;
     use crate::test_utils::{mock_document, mock_author};
     // ...
     ```
   - *Example*: See `src/db/tests.rs` and `src/model/tests.rs`.

---

## 3. Integration Test Consolidation in `tests/`

- **The Cargo Link-Time Rule**: Every `.rs` file placed directly in the `tests/` root directory compiles into a distinct executable binary. Creating dozens of individual test files will cause `cargo test` linking times to multiply.
- Group integration tests into 1–2 primary test runners (e.g. `tests/integration.rs` or `tests/real_data.rs`), using submodules (`mod test_foo;`) to organize tests into a single binary.

---

## 4. Centralized Test Fixtures (`test_utils`)

- `Document` contains 25+ fields. **Never manually construct a 25-field `Document { ... }` struct in unit or integration tests.**
- Use the shared builders in `crates/mouse-core/src/test_utils.rs`:
  - `mock_document(id, title)`: returns a valid `Document` with sensible defaults. Tests should only mutate the specific fields relevant to their test case.
  - `mock_author(first, last)`: creates a valid `Author`.
  - `mock_file(path, role, size)`: creates a `DocumentFile`.
  - `mock_reference(id, title)`: creates a `ReferenceNode`.

---

## 5. Verification Commands

Before concluding any refactor or feature addition:
1. `cargo fmt --all`: Ensure all workspace crates are formatted (verify clean with `cargo fmt --all -- --check`).
2. `cargo check --workspace --all-targets`: Ensure all workspace targets (lib, bin, tests, benches) compile cleanly without errors (ensuring parity with `rust-analyzer`).
3. `cargo test -p <crate>`: Run both unit and integration tests.

