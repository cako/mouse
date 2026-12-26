# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.7] - 2026-12-25

### Fixed
- **ALL-CAPS & footnote normalization (`mouse-core`)**: Normalize ALL-CAPS titles to sentence case (preserving punctuation boundaries, HTML tags, digit-attached tokens like `2D`/`3D`/`2-D`, and Roman numerals after `Part `) and ALL-CAPS author name words (preserving dotted initials like `A.P.E.`, `J.P.M.`, Roman numerals, and mixed-case names). Strip bare trailing footnote markers (`*`, `∗`, `†`, `‡`, `§`, `#`) from titles.
- **Short structured book titles (`mouse-core`)**: Replace raw book filename stems when `parse_book_filename_fallback()` succeeds with valid authors, and protect valid short parsed titles like `A=B` from being overwritten on subsequent Stage 1 runs.
- **Math symbols in titles (`mouse-core`)**: Tightened `AFFIL_NUM_RE` in `is_author_or_stop_line()` so math tokens like `S3`, `R3`, `L2`, `SE3`, and `CO2` do not truncate multi-line titles; tightened `DUP_COUNTER_RE` in `clean_title()` so numeric arguments of short uppercase groups like `SO(3)`, `SE(3)`, `SU(2)`, and `U(1)` are not stripped.
- **Import guards (`mouse-core`)**: Filter out `arXiv Query:` and `Error` entries in `parse_atom_feed()`; reject `arXiv Query:` and JSTOR cover-page banners in `is_valid_embedded_title()` and `is_header_or_skip_line()`; strip IEEE Xplore trailing journal suffixes and bare trailing hyphens/en-dashes in `clean_title()`.
- **PDF viewer (`gui-qt`)**: Made content-centering bounds probing asynchronous and skipped stale off-screen renders.

## [0.1.6] - 2026-12-25

### Added
- **Onboarding wizard (`gui-qt`)**: First-run 6-step onboarding wizard with API key links, screenshots, zoom, dark/light Import Activity previews, and animations.
- **PDF reading tones (`gui-qt`)**: Added Dark Sepia, Duotone Light, and Duotone Dark reading tones.
- **Content centering (`gui-qt`)**: Decoupled content centering from zoom and polished the Settings dialog UI.

### Fixed
- **CrossRef metadata (`mouse-core`)**: Fold author diacritics and backfill references after OpenAlex fallback.
- **Onboarding & Settings UI (`gui-qt`)**: Improved dialog sizing, scroll areas, AI Keys layout, keyring trust note, UTF-8 text, embeddings guide, fonts, non-cyclic carousel, and wizard animations.

## [0.1.5] - 2026-12-25

### Added
- **Dockable Import Activity & resume enrich (`gui-qt`, `mouse-cli`)**: Made the Import Activity panel dockable and added resume support for enrichment.
- **Documentation**: Added theme-aware dark/light README screenshots and icon; synced reader tones and `.env.example` keys.

### Fixed
- **Windows chrome & UX (`gui-qt`)**: Improved frameless window chrome, scrollbars, resize behavior, and enrich/embed UX.
- **MSVC portability (`gui-qt`)**: Replaced `std::getenv` with `qgetenv` / `qEnvironmentVariable` to fix MSVC C4996.

## [0.1.4] - 2026-12-25

### Changed
- Prepared repository for public release and synced `Cargo.lock`.

## [0.1.3] - 2026-12-25

### Added
- **UI & navigation (`gui-qt`)**: Modern hairline UI, frameless windows, themes, Auto PDF reading tone, configurable DOI resolver, dockable library panels, auto-hiding import drawer, global search bar above tabs, unified Library/Map filter, persisted Map docks, and auto-fitted library columns.
- **Canonical filenames (`mouse-core`)**: Rename managed library files to canonical names after enrichment.
- **Reader framing (`gui-qt`)**: Smoothly interpolate `FitContent` zoom and horizontal framing on scroll, with improved margin filtering and crash logging.
- **Contributor docs**: Added C++/Qt6 memory management, latency, and footprint guidelines.

### Fixed
- **Safety & lifetimes (`gui-qt`)**: Wrapped C-FFI handles in RAII; hardened dialog lifetimes, async network client teardown, and MuPDF/CrashLogger safety; fixed modal/reload UAFs, cross-thread `QPointer` UAFs, `QProcess` races, thread-pool teardown, cache bounds, and dead UI pointers.
- **Viewer & Map polish (`gui-qt`)**: Fixed `FitContent` zoom clamping to 25% on tab close/show, `menuBar` eventFilter recursion, maximize/completer Enter handling, stray `dy` checks, duplicate reference link activation, and unselected Map document dimming.
- **References & metadata (`mouse-core`, `gui-qt`)**: Expanded vision fallback windows, hardened JSON parsing, added editable merge roles and publisher venue fallback, and standardized `Document` wording.

## [0.1.2] - 2026-12-25

### Added
- **Single source of truth for version**: Read application version directly from workspace `Cargo.toml`.
- **Unified rendering & thumbnails (`gui-qt`)**: Made MuPDF the default PDF backend on Windows & Linux, replaced `ddjvu` CLI thumbnails with `DjvuDocument`, and moved PDF/DjVu thumbnail rendering to a bounded `QThreadPool`.
- **Live Import Activity (`gui-qt`)**: Decoupled Qt inbox watching/ingest from background enrich/embed (separate process) and synced row stages live from SQLite.

### Changed
- **Library sorting (`gui-qt`)**: Defaulted table sort to most recently added and preserved sort order across reloads.
- **Metadata matching (`mouse-core`)**: Detect consortium reports and require author match for CrossRef exact titles.

## [0.1.1] - 2026-12-24

### Added
- **Built-in updater (`gui-qt`)**: Added `UpdateChecker` with SHA-256 verification and 1-click Linux self-update.
- **Packaging**: Added WinGet `v0.1.0` manifests.

## [0.1.0] - 2026-12-24

### Added
- **Initial public release**: Local-first research paper manager (`mouse-core`, `mouse-cli` / `mouse`, `mouse-mcp`, and `mouse-qt` Qt6 desktop app), relicensed to AGPL-3.0-or-later.
- **Installers & CI**: Added Linux curl installer, Windows Inno Setup installer (`installer/mouse.iss`), bundled `sqlite3.dll`, and hardened CI/release workflows targeting `mouse-qt`.
- **Library management**: Added Clean Duplicates action to move Inbox duplicates to Trash, upfront queued progress events, and refreshed README with rendered Topic Map and CLI-to-GUI mapping.

### Fixed
- **Windows & security**: Fixed Windows keyring compilation, SQLite FTS5 in vcpkg, `expand_tilde` (`USERPROFILE`), MSVC test portability (`sqlite3_open` path, `qputenv`), and updated `zip`, `rustls`, and `office_oxide` for Dependabot alerts.

[0.1.7]: https://github.com/cako/mouse/compare/v0.1.6...v0.1.7
[0.1.6]: https://github.com/cako/mouse/compare/v0.1.5...v0.1.6
[0.1.5]: https://github.com/cako/mouse/compare/v0.1.4...v0.1.5
[0.1.4]: https://github.com/cako/mouse/compare/v0.1.3...v0.1.4
[0.1.3]: https://github.com/cako/mouse/compare/v0.1.2...v0.1.3
[0.1.2]: https://github.com/cako/mouse/compare/v0.1.1...v0.1.2
[0.1.1]: https://github.com/cako/mouse/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/cako/mouse/releases/tag/v0.1.0
