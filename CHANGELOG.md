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

[0.1.7]: https://github.com/cako/mouse/compare/v0.1.6...v0.1.7
[0.1.6]: https://github.com/cako/mouse/compare/v0.1.5...v0.1.6
