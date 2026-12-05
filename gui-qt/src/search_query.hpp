#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mouse {

inline constexpr std::size_t kMaxQueryPredicates = 32;

enum class QualifierKind {
    FreeText,
    Author,
    Title,
    Abstract,
    Text,
    Keyword,
    Venue,
    Publisher,
    Tag,
    Type,
    Doi,
    Arxiv,
    Year,
    Has,
    Is,
    Cites,
    CitedBy,
};

struct YearRange {
    std::optional<int> min_year;
    std::optional<int> max_year;
    bool valid = false;
};

struct QueryPredicate {
    QualifierKind kind = QualifierKind::FreeText;
    std::string value;
    bool exact = false;
    YearRange year;
    std::size_t span_start = 0;
    std::size_t span_end = 0;
};

struct QueryNode {
    enum class Kind {
        And,
        Or,
        Not,
        Predicate,
    };

    Kind kind = Kind::Predicate;
    std::vector<QueryNode> children;
    QueryPredicate predicate;
    std::size_t span_start = 0;
    std::size_t span_end = 0;
};

struct FilterChip {
    QualifierKind kind = QualifierKind::FreeText;
    std::string key_label;
    std::string value_label;
    bool negated = false;
    std::size_t span_start = 0;
    std::size_t span_end = 0;
};

struct ParsedQuery {
    std::optional<QueryNode> root;
    std::vector<FilterChip> chips;
    std::vector<std::string> warnings;
    bool has_structured_filters = false;
    bool has_boolean_ops = false;
    bool uses_text_or_abstract = false;
};

struct CompletionContext {
    enum class Mode {
        None,
        QualifierKey,
        QualifierValue,
    };

    Mode mode = Mode::None;
    std::optional<QualifierKind> qualifier;
    std::string prefix;
    std::size_t replace_start = 0;
    std::size_t replace_end = 0;
    bool negated = false;
    bool passive = false;
};

/// Parses a composable boolean + qualifier query into an AST, filter chips, and warnings.
[[nodiscard]] ParsedQuery parse_search_query(std::string_view raw_input);

/// Parses a year specification (`2024`, `2015..2024`, `2015-2024`, `2018..`, `..2015`, `>=2020`, `>2020`, `<=2010`, `<2010`).
[[nodiscard]] YearRange parse_year_range(std::string_view raw_value);

/// Returns the canonical lowercase qualifier name (without trailing `:`).
[[nodiscard]] std::string canonical_qualifier_name(QualifierKind kind);

/// Formats a `key:value` token, quoting `value` if it contains spaces, quotes, or parentheses.
[[nodiscard]] std::string format_filter_token(std::string_view key,
                                              std::string_view value,
                                              bool negated = false);

/// Removes byte range `[start, end)` from `raw_input` and normalizes surrounding whitespace/operators.
[[nodiscard]] std::string remove_query_span(std::string_view raw_input,
                                            std::size_t start,
                                            std::size_t end);

/// Appends a filter token to `raw_input` separated by a single space if non-empty.
[[nodiscard]] std::string append_filter_token(std::string_view raw_input, std::string_view token);

/// Analyzes the cursor position within `input` to determine autocomplete mode and replacement span.
[[nodiscard]] CompletionContext analyze_completion_context(std::string_view input,
                                                             std::size_t cursor_byte_pos,
                                                             bool manual_trigger);

}  // namespace mouse
