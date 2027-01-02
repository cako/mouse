# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [0.1.22] - 2027-01-01

### Fixed
- **Publisher acronym detection (`mouse-core`)**: Matched publisher acronyms on word boundaries in `detect_publisher_in_text` (case-sensitive for `AGU`, `SEG`, `ACM`; case-insensitive for `SBGf`, `IEEE`) to stop false-positive `"American Geophysical Union (AGU)"` tags from words containing `agu` (e.g., *Prague*, *Montague*, *The Hague*, *Laguna*, *vague*, *plagued*).
- **Windows maximize behavior (`gui-qt`)**: Removed `Qt::FramelessWindowHint` on Windows (relying on `WM_NCCALCSIZE` + `DwmExtendFrameIntoClientArea` + `WM_NCHITTEST` instead) so Qt6's `QWindowsWindow` treats the main window as a normal overlapped window and maximizes to the work area instead of fullscreen.

## [0.1.21] - 2027-01-01

### Changed
- **Link labelling (`mouse-core`)**: Preferred decompiled text and resolved cited-year mismatches when extracting passages for citation link labels.
- **Release build performance (`.github/workflows`, `Cargo.toml`)**: Added `sccache` (backed by GitHub Actions cache) to Windows Rust and Qt release jobs, switched Windows `mouse-qt` CMake builds from MSBuild to Ninja (`msvc-dev-cmd`), and set `[profile.release.package."*"] opt-level = 2` to cut third-party LLVM compile time.
- **Cargo manifests**: Removed unused `homepage` fields from workspace and crate `Cargo.toml` files.

## [0.1.20] - 2027-01-01

### Changed
- **Release CI & supply-chain security (`.github/workflows`)**: Parallelized Windows release builds into separate `build-windows-rust`, `build-windows-qt`, and `package-windows` jobs, added `ccache` for Linux `mouse-qt` builds, enabled `cache-on-failure` on `rust-cache`, and pinned all GitHub Actions in `ci.yml` and `release.yml` to full commit SHAs.

## [0.1.19] - 2027-01-01

### Changed
- **Pure-Rust `pdf_oxide` primary (`mouse-core`)**: Switched `extract_pages_text` to run `pdf_oxide::PdfDocument::to_plain_text` (XY-cut reading order) ahead of Poppler `pdftotext` so Linux and Windows share the same extraction pipeline.

### Fixed
- **Header year & author heuristics (`mouse-core`)**: Prioritized explicit arXiv stamp dates, copyright/published/accepted/received dates, and parenthesized venue years (up to 4,000 bytes) in `extract_year_from_header_text`, and handled flattened multi-column author+affiliation lines in `extract_candidate_authors_from_text`.

## [0.1.18] - 2027-01-01

### Added
- **Pure-Rust PDF metadata & Windows fallback (`mouse-core`)**: Switched `extract_pdf_embedded_info` to native `lopdf` first (reading `/Info` and XMP `/Metadata`) and `get_pdf_page_count` to `pdf_oxide`/`lopdf` first with `pdfinfo` fallback, added raw PDF `D:YYYY...` `CreationDate` parsing, and added a `pdf_oxide` fallback to `extract_pages_text` so DOI/metadata/header extraction works on Windows without Poppler.
- **Selective page-level Mathpix OCR (`mouse-core`)**: Added `detect_math_pages`, `format_page_ranges`, `page_has_math_signals`, `splice_mathpix_pages`, and `MathpixClient::convert_pdf_pages` so Mathpix only processes pages containing equations (and skips prose-only papers).
- **Family tree resolver lookup (`gui-qt`)**: Resolved outside papers via online resolvers on double-click in the family tree and kept the active column strictly centered across zoom levels.

### Fixed
- **Import activity & Windows console (`gui-qt`)**: Hid the Windows console window for background CLI calls, throttled import DB reloads, tracked enrich/embed/mathpix tasks independently, and prevented the import activity stats bar from stretching vertically.
- **PDF layout fidelity (`mouse-core`)**: Restored `pdftotext` ahead of `pdf_oxide` in `extract_pages_text` when Poppler is available so multi-column title/year heuristics remain accurate.

## [0.1.17] - 2027-01-01

### Fixed
- **Windows maximize behavior (`gui-qt`)**: Cleared `WS_POPUP` when applying frameless window styles, initialized the native frame style before maximizing, checked `SW_SHOWMAXIMIZED` placement during `WM_NCCALCSIZE`, and left a 1 px margin when taskbar auto-hide is enabled so maximizing keeps the taskbar visible instead of becoming fullscreen.
- **Windows auto-updater relaunch (`gui-qt`)**: Automatically relaunch Mouse after a silent update on Windows.

### Changed
- **Dependencies & CI**: Bumped `lopdf` and upgraded GitHub Actions to Node.js 24 versions.

## [0.1.16] - 2027-01-01

### Added
- **Citation Family Tree in onboarding wizard & README (`gui-qt`, `docs`)**: Added a dedicated **Family** showcase step with labeled dark/light screenshots to the 7-step setup wizard, added native `1920×1040` PNG screenshots to the 1×4 README gallery, and documented `mouse cited-by` and `mouse label-links`.
- **Family tree revamp & link labelling (`gui-qt`, `mouse-cli`, `mouse-core`)**: Added 2D pan/zoom navigation, orientation setting, multi-link selection, `Ctrl+A`/`Escape` shortcuts, a **Focus tree here** card context action, a resizable details bar with library abstracts, a 30s per-link timeout in `FamilyLabeller`, 3-line arrow labels, 2–10 word concept labels with a 1-sentence summary, and passage ranking by contribution cues (up to `MAX_PASSAGES = 20`).
- **Unified ModelPicker & OpenRouter pricing (`gui-qt`)**: Unified model selection with a shared `ModelPicker`, provider default override, and OpenRouter models sorted cheapest-first with average pricing shown in the dropdown.
- **Filter & Mathpix routing (`gui-qt`, `mouse-core`)**: Added the `has:mathpix` pill to the `+Filter` search popover, default Mathpix routing, and cross-platform pending quota catch-up.

### Changed
- **Onboarding API Keys step (`gui-qt`)**: Renamed **AI Keys** to **API Keys**, displayed both **Gemini** and **OpenRouter** key fields side by side with always-visible signup links, added Mathpix to the optional keys note, removed `.env` wording, switched the Ready preview to a 2×2 grid, and made embeddings copy model-agnostic.
- **Toolbar cleanup (`gui-qt`)**: Removed redundant Needs Review, PDF, and Embed toolbar buttons.

### Fixed
- **Metadata & citation resolution (`mouse-core`, `mouse-cli`)**: Backfilled missing abstracts and arXiv IDs from OpenAlex, tightened document type inference, resolved arXiv DOI/version references, used temperature `0` for JSON link labels, and fell back to `year+1` when matching citations.
- **Vertical arrow rendering (`gui-qt`)**: Fixed vertical arrow layout in the family tree.

## [0.1.15] - 2026-12-31

Happy New Years!

### Added
- **Family tree & link labelling (`gui-qt`, `mouse-cli`, `mouse-core`)**: Added an interactive family tree view showing ancestors and descendants together, plus on-demand citation link labelling via `mouse label-links` with plain-language status errors (`UnknownModel`, `CutOff`).
- **Unified LLM configuration & provider priority (`mouse-core`, `gui-qt`)**: Added shared `~/.mouse/config.json` fields for `llm_provider_priority` (default: Google Gemini first), unified per-provider text/vision/search models (`gemini-3.8-flash` / `google/gemini-3.8-flash`), and separate embedding models (`gemini-embedding-2` / `google/gemini-embedding-2`). Added a drag-reorderable provider priority list in Settings, per-provider model dropdowns inside each API Keys tab, and a locked embedding model dropdown with an unlock warning dialog.
- **Keyring pool rotation in Rust (`mouse-core`)**: Read the full ordered API key pool from the OS keyring and rotate across keys on HTTP 429 in both `GeminiExtractor` and `GeminiEmbeddingClient`.
- **OpenAlex graph expansion & abstract hydration (`mouse-core`, `mouse-cli`)**: Added resumable `--expand-graph`, `--hydrate-abstracts`, free single-record `referenced_works` helpers, and cross-process OpenAlex turn-taking between `mouse-qt` and `mouse-cli`.
- **Mathpix OCR v3 & API keys UI (`mouse-core`, `gui-qt`)**: Added Mathpix OCR v3 support with citation-prioritized backfill and a compact App ID / App Key credentials tab; read OpenAlex and Semantic Scholar keys from the OS keyring.
- **UI persistence & ergonomics (`gui-qt`)**: Added draggable paper tab reordering, persisted library/topic map view state, and a Reset to Factory Settings action.

### Changed
- **Keyring-only API keys in Qt (`gui-qt`)**: Dropped environment variable API key loading in `SecretStore` so Settings/OS keyring is the source of truth for the desktop app.
- **OpenRouter token limits (`mouse-core`)**: Limit answer lengths (`max_tokens`) and request minimal reasoning effort on OpenRouter calls.

### Fixed
- **Metadata & citation parsing (`mouse-core`, `gui-qt`)**: Extract authors before inline affiliations, reject section headers, support historical years in `extract_year`, strip HTML tags from library titles, skip XML/URL titles, and fix LaTeX `\doi`/arXiv/year parsing in `citation_parser`.
- **Build & test isolation (`mouse-core`, `gui-qt`)**: Gate the `keyring` feature cleanly and isolate credential tests from real user keys.

## [0.1.14] - 2026-12-29

### Added
- **MCP write tools & cross-process rate limiting (`mouse-mcp`, `mouse-core`)**: Added serialized write tools to `mouse-mcp` and cross-process API rate limiting across external metadata resolvers.
- **Interactive citation hover preview (`gui-qt`)**: Added citation hover preview with clickable embedded/text links, sparse reference fallback, incoming edge resolution, and switching to Details on reference double-click.
- **Paper navigation history (`gui-qt`)**: Added `Alt+Left` / `Alt+Right` paper navigation history in the desktop reader.
- **Reference DOI hydration (`mouse-core`)**: Prefer CrossRef + OpenAlex DOI hydration and hardened LLM extraction guards when resolving references.

### Fixed
- **Windows PDF live-reload & rename locking (`gui-qt`)**: Buffer PDFs up to 64 MiB into memory on Windows via `fz_open_memory` so open PDFs no longer lock files against atomic renames, live-reload, or metadata auto-rename.
- **Zero-page MuPDF FD leak (`gui-qt`)**: Drop zero-page MuPDF documents immediately to stop file descriptor leaks during PDF reloads.
- **Author & venue metadata handling (`gui-qt`, `mouse-core`)**: Preserve multi-word surnames with braces when editing authors, pass publication year when normalizing venues, tighten CrossRef bibliographic title matching, and detect/replace sparse reference stub lists in `--under-extracted`.
- **CI & headers (`mouse-core`, `gui-qt`)**: Fixed Windows OCR `PixelWidth` type, font-independent offscreen `pdf_viewer_test` strokes, ignored live CrossRef ISBN network test, and updated the OpenRouter `HTTP-Referer` header.

## [0.1.13] - 2026-12-27

### Added
- **Scanned PDF column detection fallback (`gui-qt`)**: Added a pure-C++ GBDT image-only column detection fallback for scanned PDFs without embedded text layers.
- **Sentence selection on triple-click (`gui-qt`)**: Select the enclosing sentence when triple-clicking in the built-in PDF viewer.

### Fixed
- **Auto-rename managed files on metadata edit (`gui-qt`)**: Automatically rename files inside `library_dir` to match the canonical `{author} - {year} - {title}` template when saving manual metadata edits or applying DOI/arXiv/ISBN lookups, keep open PDF tabs pointed at the renamed path, and align **Rename from Metadata** with `mouse-core` surname formatting.
- **PDF viewer scrolling & centering (`gui-qt`)**: Track real `Shift` key state to ignore stale Wayland modifiers on wheel scroll, restore content centering on `Alt+Left` back navigation, and keep `smooth_target_shift_x_` synced during content centering.
- **PDF tab bar sizing (`gui-qt`)**: Dynamically size PDF tabs while locking tab width during consecutive closes.
- **Metadata extraction (`mouse-core`)**: Generalize journal masthead and copyright header skipping when extracting titles and authors.

## [0.1.12] - 2026-12-26

### Added
- **Auto-column detection setting (`gui-qt`)**: Added **Auto-detect multi-column layout when opening PDFs** in **Settings → Reading** (enabled by default) to disable automatic column mode switching for newly opened PDFs.
- **Cross-platform OCR & invisible PDF text-layer injector (`mouse-core`, `mouse-cli`)**: Added WinRT/Tesseract TSV OCR and invisible PDF text-layer injection.
- **Standalone file open with live reload (`gui-qt`)**: Added standalone PDF/file opening with live reload and portrait maximize fix.

### Fixed
- **Fulltext extraction (`mouse-core`)**: Reject garbled Type-3 CMap text in fulltext extraction.

## [0.1.11] - 2026-12-26

### Added
- **Non-PDF double-click setting (`gui-qt`)**: Added **Open non-PDF items in browser on double-click** in **Settings → Reading** to toggle resolving metadata-only papers and unresolved references in the browser (DOI, arXiv, ISBN, or fallback search) while keeping resolver URLs active for links and context menus.
- **Exact PDF scroll offset persistence (`gui-qt`)**: Save and restore exact PDF vertical and horizontal scroll offsets across sessions.

### Fixed
- **Double-column reading navigation (`gui-qt`)**: Improved tight IEEE gutter detection (doubled column histogram resolution), always pan to the target column when crossing page boundaries, stay on the left column when scrolling up past short title headers, prevent column panning from overriding scrollbar thumb drags, and added viewport leeway for smoother column navigation triggers.
- **Duplicate merge during enrich (`mouse-cli`)**: Merge metadata-only duplicates during `enrich` while preserving `created_at`.
- **Window & settings polish (`gui-qt`)**: Exposed `apply_target_screen` and kept window/settings changes clean.

## [0.1.10] - 2026-12-25

### Added
- **arXiv PDF/TeX download & search sort preservation (`gui-qt`, `mouse-cli`)**: Added arXiv PDF/TeX download action and preserved the active sort order when clearing search.
- **Multi-column detection (`gui-qt`)**: Upgraded column detection to multi-column valley detection with sub-band fallback.

## [0.1.9] - 2026-12-25

### Added
- **Double-column reading mode (`gui-qt`)**: Added double-column reading mode with smooth column panning, column autodetection, autosnap, and improved scanned gutter detection.

## [0.1.8] - 2026-12-25

### Added
- **BibTeX metadata-only importer (`mouse-core`, `mouse-cli`, `gui-qt`)**: Import metadata-only entries (skipping entries with an existing local PDF) from `.bib` files using `biblatex`, with duplicate cite-key disambiguation, LaTeX accent decoding, optional generic `--groups-as-tags` (`groups` / `mendeley-groups`), **File → Import from BibTeX…** dialog, and automatic background reference enrichment.
- **Standalone `Needs PDF` quick filter & tri-state filter pills (`gui-qt`)**: Added a `Needs PDF` button (with icon, positioned between `Needs Review` and `Needs Embed`) synced with `-has:pdf`, and turned `Has / Missing` pills in the Filter popover tri-state (`has:<x>` / `-has:<x>`).
- **Configurable URL templates & fallback search (`gui-qt`)**: Added `{doi}`, `{arxiv}`, `{isbn}`, `{title}`, `{authors}`, `{year}` template expansion, configurable **ISBN Resolver** and **Fallback Search** URLs in **Settings → Reading**, default placeholder templates (`https://dx.doi.org/{doi}`, `https://openlibrary.org/isbn/{isbn}`), and browser fallback (DOI → arXiv → ISBN → search) when double-clicking metadata-only library entries or unresolved references.
- **About Mouse dialog (`gui-qt`)**: Added **Settings → About Mouse…** and widened `SettingsDialog` default width by 10% (`1034×580`).
- **Dynamic update status (`gui-qt`)**: Replaced the modal Update Available popup with a status-bar **Restart to Update** pill synced with **Settings → Check for Updates...** (dynamically transitions to `Restart to Update` / `Downloading Update…`, and skips auto-updates on local Linux `/build/` dev binaries).

### Fixed
- **Automatic PDF attachment to metadata-only records (`mouse-cli`)**: Attach incoming PDFs to matching metadata-only records during `import` (both pre-enrichment and post-enrichment by DOI/ISBN/`is_same_article`), preserving tags, keywords, abstracts, and references.
- **Frameless dialog dragging & borders on GNOME Wayland (`gui-qt`)**: Stopped `MainWindow::eventFilter` from hijacking dialog edge resizes, kept the dialog title bar top strip strictly draggable, unparented frameless dialogs on Wayland so Mutter cannot attach them to `MainWindow`, and removed the `QDialog` outer border.
- **Import Activity & `Needs Embed` accuracy (`gui-qt`)**: Keyed Activity rows by `doc_id` first so multi-entry imports batch cleanly, persisted CLI errors as `Needs Review` rows, and excluded documents without a local file/fulltext from `Needs Embed` counts.
- **Merge Documents dialog (`gui-qt`)**: Added and auto-inferred the `Conference Proceedings` file role and fixed `&` mnemonic rendering on labels and radio buttons.
- **Details preview & layout (`gui-qt`)**: Included `file_path` in `inspector_key` so thumbnails refresh immediately when a PDF is attached, and fixed vertical clipping of wrapped Venue/metadata lines in `PaperDetailsWidget`.
- **Search bar spacing & CI (`gui-qt`, `mouse-core`)**: Tightened search bar button spacing/padding and updated expected casing in `test_extract_candidate_title_multiline_heuristics`.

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
