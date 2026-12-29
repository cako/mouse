# Release Procedure

Releases are published automatically by `.github/workflows/release.yml` whenever a `v*` git tag is pushed.

## Pre-Release Checks
1. Ensure `main` is clean and CI (`.github/workflows/ci.yml`) is green across Linux and Windows for both Rust and Qt6.
2. Run local verification:
   - `cargo fmt --all -- --check`
   - `cargo check --workspace --all-targets`
   - `cargo test --workspace`
   - `cmake --build gui-qt/build -j && QT_QPA_PLATFORM=offscreen ctest --test-dir gui-qt/build --output-on-failure`

## Cutting a Release (`X.Y.Z`)
1. Inspect commits since the previous tag (`git log v<prev>..HEAD --oneline`) to choose the next Semantic Versioning number (`X.Y.Z`).
2. Bump `[workspace.package].version` in root `Cargo.toml` to `"X.Y.Z"`.
   - All workspace crates (`mouse-core`, `mouse-cli`, `mouse-mcp`) inherit this version; `release.yml` derives the Qt/installer version directly from the git tag (`vX.Y.Z`).
3. Refresh `Cargo.lock` by running `cargo check --workspace --all-targets` (required because `release.yml` builds with `cargo build --release --locked`).
4. Update `CHANGELOG.md` following Keep a Changelog format (`## [X.Y.Z] - YYYY-MM-DD` with `Added`, `Changed`, `Fixed` sections as applicable).
5. Commit the release bump:
   ```bash
   git add Cargo.toml Cargo.lock CHANGELOG.md
   git commit -m "Bump version to X.Y.Z"
   ```
6. Create an annotated tag and push both `main` and the tag:
   ```bash
   git tag -a vX.Y.Z -m "Release vX.Y.Z"
   git push origin main vX.Y.Z
   ```
7. Monitor the **Release** workflow (`gh run list -w release.yml -L 1`) until the Linux `.tar.gz`, Windows `-setup.exe`, `SHA256SUMS.txt`, and GitHub Release are published.
