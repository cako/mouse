pub mod arxiv;
pub mod bibtex;
pub mod bibtex_import;
pub mod citation_parser;
pub mod config;
pub mod crossref;
pub mod db;
pub mod duplicates;
pub mod embeddings;
pub mod http_client;
pub mod isbn;
#[cfg(feature = "keyring")]
pub mod keyring;
pub mod link_labels;
pub mod llm_extractor;
pub mod lookup;
pub mod mathpix;
pub mod metadata_engine;
pub mod model;
pub mod ocr;
pub mod openalex;
pub mod projection;
pub mod publisher;
pub mod scanner;
pub mod semantic_scholar;
pub mod simhash;
pub mod taxonomy;
pub mod test_utils;
pub mod text_utils;
pub mod thumbnails;
pub mod vector_search;
pub mod venue;

pub use citation_parser::{parse_citation_string, ParsedCitation};

pub use taxonomy::{Taxonomy, GLOBAL_TAXONOMY};
pub use text_utils::{
    clean_author_raw_str, clean_author_token, clean_title_html, contains_unprintable_or_control,
    html_to_bibtex, is_plausible_author_name, is_plausible_title, normalize_all_caps_author,
    normalize_all_caps_title, parse_title_tokens, strip_control_and_unprintable, strip_html_tags,
    strip_trailing_title_footnote, unescape_html, TitleToken,
};

pub use bibtex::{generate_bibtex, generate_formatted_citation};
pub use config::{
    copy_or_move_file, default_config_path, format_canonical_filename, is_ready_for_inbox_ingest,
    load_config, load_config_from, resolve_collision_safe_path, sanitize_filename_segment,
    save_config, save_config_to, ImportMode, MouseConfig,
};
pub use db::Database;
pub use duplicates::{
    find_duplicate_candidates, DuplicateCandidate, DuplicateKind, DuplicateStatus,
};
pub use embeddings::{
    EmbeddingError, GeminiEmbeddingClient, DEFAULT_EMBED_BATCH_SIZE, EMBEDDING_DIM,
    EMBEDDING_MODEL_ID, MAX_CONTEXT_TOKENS,
};
pub use http_client::{create_blocking_http_client, run_blocking_safe};
pub use isbn::{
    extract_isbn_from_filename, extract_isbn_from_text, normalize_isbn, BookMetadata, IsbnClient,
    IsbnError,
};
pub use llm_extractor::{
    find_gemini_api_key, find_llm_credential, find_openrouter_api_key, LlmCredential, LlmProvider,
};
pub use lookup::{
    build_document_from_arxiv, build_document_from_doi, build_document_from_isbn,
    download_arxiv_pdf_into_library, extract_arxiv_query, find_existing_by_identifiers,
};
pub use mathpix::{
    configured_monthly_page_limit, configured_rate_limit_per_min, current_mathpix_usage,
    default_mathpix_cache_dir, default_mathpix_usage_path, detect_math_pages,
    find_mathpix_credentials, format_page_ranges, page_has_math_signals, splice_mathpix_pages,
    MathPageScan, MathpixClient, MathpixCredentials, MathpixError, MathpixPdfResult, MathpixUsage,
    DEFAULT_MATHPIX_BASE_URL, DEFAULT_MATHPIX_MONTHLY_PAGE_LIMIT,
    DEFAULT_MATHPIX_RATE_LIMIT_PER_MIN,
};
pub use metadata_engine::{
    compute_path_hash, estimate_reference_count, extract_fulltext_detailed,
    extract_references_snippet_from_text, locate_bibliography_for_doc, smart_extract_local,
    EngineError, EnrichmentReport, FulltextExtractionError, MetadataEngine, ResolvedDoiMetadata,
};
pub use model::{
    check_pdf_file_health, is_better_canonical, is_preprint_doi, is_preprint_path,
    is_presentation_path, is_supplementary_path, is_valid_pdf_file, normalize_arxiv_id,
    normalize_doi, normalize_title, Article, Author, CitationStyle, Document,
    DocumentChunkProjection, DocumentFile, DocumentProjection, DocumentType, ExternalLandmarkNode,
    FileRole, FulltextFormat, MetadataHealth, ProcessingStatus, ReferenceNode, ReferenceProjection,
    Venue,
};
pub use ocr::{
    inject_ocr_text_layer, ocr_pages_to_plain_text, ocr_pdf_in_place_atomic, parse_tesseract_tsv,
    recognize_pdf_pages, OcrPage, OcrRunResult, OcrWord,
};
pub use openalex::{OpenAlexClient, OpenAlexError, OpenAlexMetadata};
pub use projection::{
    fit_sne_2d, kmeans_2d, project_multichunk_centroids, CentroidProjectionResult,
    DocumentChunkEmbedding, ProjectionError, ProjectionOptions,
};
pub use publisher::normalize_publisher;
pub use scanner::{
    expand_tilde, is_djvu_path, is_pdf_path, is_supported_document_path,
    parse_article_from_pdf_path, parse_document_from_pdf_path, strip_document_extension,
    LibraryScanner,
};
pub use semantic_scholar::{SemanticScholarClient, SemanticScholarError, SemanticScholarMetadata};
pub use simhash::{compute_paper_simhash, hamming_distance, is_simhash_match};
pub use vector_search::{
    compute_pseudo_embedding, cosine_similarity, decode_f32_le, encode_f32_le, l2_normalize,
    rrf_fuse, strip_tex_comments, ChunkEmbeddingRecord, ChunkSearchMatch, DocumentSearchMatch,
    DocumentSummary, LibraryStats, SearchFilter,
};
pub use venue::{normalize_venue, NormalizedVenue};
