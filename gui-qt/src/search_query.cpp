#include "search_query.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <utility>

namespace mouse {

namespace {

[[nodiscard]] bool is_space(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v';
}

[[nodiscard]] std::string to_ascii_lower(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

[[nodiscard]] std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() && is_space(sv.front())) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_space(sv.back())) {
        sv.remove_suffix(1);
    }
    return sv;
}

[[nodiscard]] std::optional<int> parse_strict_int(std::string_view sv) noexcept {
    sv = trim_ascii(sv);
    if (sv.empty()) {
        return std::nullopt;
    }
    int val = 0;
    const char* begin = sv.data();
    const char* end = sv.data() + sv.size();
    const auto [ptr, ec] = std::from_chars(begin, end, val);
    if (ec != std::errc{} || ptr != end) {
        return std::nullopt;
    }
    return val;
}

struct QualifierAlias {
    std::string_view alias;
    QualifierKind kind;
};

constexpr std::array<QualifierAlias, 27> kQualifierAliases{{
    {"author", QualifierKind::Author},
    {"a", QualifierKind::Author},
    {"title", QualifierKind::Title},
    {"t", QualifierKind::Title},
    {"abstract", QualifierKind::Abstract},
    {"abs", QualifierKind::Abstract},
    {"text", QualifierKind::Text},
    {"fulltext", QualifierKind::Text},
    {"keyword", QualifierKind::Keyword},
    {"kw", QualifierKind::Keyword},
    {"venue", QualifierKind::Venue},
    {"v", QualifierKind::Venue},
    {"journal", QualifierKind::Venue},
    {"j", QualifierKind::Venue},
    {"publisher", QualifierKind::Publisher},
    {"pub", QualifierKind::Publisher},
    {"tag", QualifierKind::Tag},
    {"type", QualifierKind::Type},
    {"doi", QualifierKind::Doi},
    {"arxiv", QualifierKind::Arxiv},
    {"year", QualifierKind::Year},
    {"y", QualifierKind::Year},
    {"has", QualifierKind::Has},
    {"is", QualifierKind::Is},
    {"cites", QualifierKind::Cites},
    {"cited-by", QualifierKind::CitedBy},
    {"citedby", QualifierKind::CitedBy},
}};

[[nodiscard]] std::optional<QualifierKind> lookup_qualifier(std::string_view key) {
    const std::string lower = to_ascii_lower(key);
    for (const auto& entry : kQualifierAliases) {
        if (lower == entry.alias) {
            return entry.kind;
        }
    }
    return std::nullopt;
}

[[nodiscard]] bool is_valid_has_value(std::string_view val) {
    const std::string lower = to_ascii_lower(trim_ascii(val));
    static constexpr std::array<std::string_view, 16> kAllowed{{
        "pdf", "abstract", "abs", "text", "fulltext", "tex", "mathpix", "doi", "arxiv",
        "embedding", "embeddings", "emb", "refs", "references", "citations", "cited",
    }};
    return std::ranges::find(kAllowed, lower) != kAllowed.end();
}

[[nodiscard]] bool is_valid_is_value(std::string_view val) {
    const std::string lower = to_ascii_lower(trim_ascii(val));
    static constexpr std::array<std::string_view, 7> kAllowed{{
        "enriched", "unresolved", "pending", "needs-review", "review",
        "embedded", "unembedded",
    }};
    return std::ranges::find(kAllowed, lower) != kAllowed.end();
}

struct Token {
    enum class Kind {
        LParen,
        RParen,
        And,
        Or,
        Not,
        QualifierPrefix,  // e.g. `author:` (value may follow if non-operator)
        QualifierFull,    // e.g. `author:wapenaar` or `author:"Kees Wapenaar"`
        Word,             // free text or quoted phrase
    };

    Kind kind = Kind::Word;
    QualifierKind qualifier = QualifierKind::FreeText;
    std::string value;
    bool exact = false;
    std::size_t start = 0;
    std::size_t end = 0;
};

[[nodiscard]] std::string read_quoted_text(std::string_view s, std::size_t& i) {
    std::string out;
    const std::size_t n = s.size();
    ++i;  // consume opening quote
    while (i < n) {
        if (s[i] == '"') {
            if (i + 1 < n && s[i + 1] == '"') {
                out.push_back('"');
                i += 2;
            } else {
                ++i;
                break;
            }
        } else {
            out.push_back(s[i++]);
        }
    }
    return out;
}

[[nodiscard]] std::vector<Token> tokenize_query(std::string_view input) {
    std::vector<Token> tokens;
    const std::size_t n = input.size();
    std::size_t i = 0;

    while (i < n) {
        while (i < n && is_space(input[i])) {
            ++i;
        }
        if (i >= n) {
            break;
        }

        const std::size_t tok_start = i;
        const char ch = input[i];

        if (ch == '(') {
            tokens.push_back(Token{Token::Kind::LParen, QualifierKind::FreeText, "(", false,
                                   tok_start, i + 1});
            ++i;
            continue;
        }
        if (ch == ')') {
            tokens.push_back(Token{Token::Kind::RParen, QualifierKind::FreeText, ")", false,
                                   tok_start, i + 1});
            ++i;
            continue;
        }
        if (ch == '&') {
            tokens.push_back(
                Token{Token::Kind::And, QualifierKind::FreeText, "&", false, tok_start, i + 1});
            ++i;
            continue;
        }
        if (ch == '|') {
            tokens.push_back(
                Token{Token::Kind::Or, QualifierKind::FreeText, "|", false, tok_start, i + 1});
            ++i;
            continue;
        }

        // Unary '-' or '!' only at start of token when followed by non-whitespace (and not ')')
        if ((ch == '-' || ch == '!') && i + 1 < n && !is_space(input[i + 1]) &&
            input[i + 1] != ')') {
            tokens.push_back(Token{Token::Kind::Not, QualifierKind::FreeText,
                                   std::string(1, ch), false, tok_start, i + 1});
            ++i;
            continue;
        }

        // Quoted phrase
        if (ch == '"') {
            std::string val = read_quoted_text(input, i);
            val = std::string(trim_ascii(val));
            if (!val.empty()) {
                tokens.push_back(Token{Token::Kind::Word, QualifierKind::FreeText, std::move(val),
                                       true, tok_start, i});
            }
            continue;
        }

        // Read unquoted segment up to whitespace, '(', ')', '&', '|', or '"',
        // checking if a known `key:` prefix appears before a value or quote.
        std::size_t j = i;
        std::optional<std::size_t> colon_pos;
        while (j < n && !is_space(input[j]) && input[j] != '(' && input[j] != ')' &&
               input[j] != '&' && input[j] != '|' && input[j] != '"') {
            if (input[j] == ':' && !colon_pos.has_value()) {
                colon_pos = j;
            }
            ++j;
        }

        if (colon_pos.has_value()) {
            const std::string_view key_sv = input.substr(tok_start, *colon_pos - tok_start);
            if (const auto qk = lookup_qualifier(key_sv)) {
                const std::size_t after_colon = *colon_pos + 1;
                if (after_colon < n && input[after_colon] == '"') {
                    // e.g. author:"Kees Wapenaar"
                    std::size_t q_idx = after_colon;
                    std::string val = read_quoted_text(input, q_idx);
                    val = std::string(trim_ascii(val));
                    i = q_idx;
                    if (!val.empty()) {
                        tokens.push_back(Token{Token::Kind::QualifierFull, *qk, std::move(val),
                                               true, tok_start, i});
                    } else {
                        tokens.push_back(Token{Token::Kind::QualifierPrefix, *qk, {}, false,
                                               tok_start, i});
                    }
                    continue;
                }
                if (after_colon < j) {
                    // e.g. venue:Geophysics or year:2015..2024
                    std::string val(input.substr(after_colon, j - after_colon));
                    i = j;
                    tokens.push_back(Token{Token::Kind::QualifierFull, *qk, std::move(val), false,
                                           tok_start, i});
                    continue;
                }
                // Dangling `author:` followed by whitespace, ')', EOF, etc.
                i = after_colon;
                tokens.push_back(
                    Token{Token::Kind::QualifierPrefix, *qk, {}, false, tok_start, i});
                continue;
            }
        }

        // Regular word (may include unknown `foo:bar`, `10.1190/x`, `3-D`, or boolean keyword)
        std::string word(input.substr(tok_start, j - tok_start));
        i = j;

        if (word == "AND") {
            tokens.push_back(Token{Token::Kind::And, QualifierKind::FreeText, std::move(word),
                                   false, tok_start, i});
        } else if (word == "OR") {
            tokens.push_back(Token{Token::Kind::Or, QualifierKind::FreeText, std::move(word),
                                   false, tok_start, i});
        } else if (word == "NOT") {
            tokens.push_back(Token{Token::Kind::Not, QualifierKind::FreeText, std::move(word),
                                   false, tok_start, i});
        } else {
            tokens.push_back(Token{Token::Kind::Word, QualifierKind::FreeText, std::move(word),
                                   false, tok_start, i});
        }
    }

    return tokens;
}

class QueryParser {
public:
    explicit QueryParser(std::vector<Token> tokens, ParsedQuery& out)
        : tokens_(std::move(tokens)), out_(out) {}

    std::optional<QueryNode> parse() {
        std::vector<QueryNode> or_terms;
        while (pos_ < tokens_.size()) {
            skip_stray_rparen_and_binary_ops();
            if (pos_ >= tokens_.size()) {
                break;
            }
            if (auto expr = parse_or()) {
                or_terms.push_back(std::move(*expr));
            }
        }
        return combine(QueryNode::Kind::And, std::move(or_terms));
    }

private:
    void skip_stray_rparen_and_binary_ops() {
        while (pos_ < tokens_.size()) {
            const auto k = tokens_[pos_].kind;
            if (k == Token::Kind::RParen || k == Token::Kind::And || k == Token::Kind::Or) {
                ++pos_;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] std::optional<QueryNode> combine(QueryNode::Kind kind,
                                                   std::vector<QueryNode> items) {
        if (items.empty()) {
            return std::nullopt;
        }
        if (items.size() == 1) {
            return std::move(items.front());
        }
        if (kind == QueryNode::Kind::Or) {
            out_.has_boolean_ops = true;
        }
        QueryNode node;
        node.kind = kind;
        node.span_start = items.front().span_start;
        node.span_end = items.back().span_end;
        node.children = std::move(items);
        return node;
    }

    std::optional<QueryNode> parse_or() {
        std::vector<QueryNode> branches;
        if (auto first = parse_and()) {
            branches.push_back(std::move(*first));
        }

        while (pos_ < tokens_.size() && tokens_[pos_].kind == Token::Kind::Or) {
            ++pos_;  // consume OR
            while (pos_ < tokens_.size() &&
                   (tokens_[pos_].kind == Token::Kind::Or ||
                    tokens_[pos_].kind == Token::Kind::And)) {
                ++pos_;
            }
            if (pos_ >= tokens_.size() || tokens_[pos_].kind == Token::Kind::RParen) {
                break;
            }
            if (auto rhs = parse_and()) {
                branches.push_back(std::move(*rhs));
            }
        }
        return combine(QueryNode::Kind::Or, std::move(branches));
    }

    std::optional<QueryNode> parse_and() {
        std::vector<QueryNode> terms;
        while (pos_ < tokens_.size()) {
            const auto k = tokens_[pos_].kind;
            if (k == Token::Kind::RParen || k == Token::Kind::Or) {
                break;
            }
            if (k == Token::Kind::And) {
                ++pos_;
                continue;
            }
            if (auto factor = parse_not()) {
                terms.push_back(std::move(*factor));
            }
        }
        return combine(QueryNode::Kind::And, std::move(terms));
    }

    std::optional<QueryNode> parse_not() {
        if (pos_ < tokens_.size() && tokens_[pos_].kind == Token::Kind::Not) {
            const std::size_t not_start = tokens_[pos_].start;
            ++pos_;
            while (pos_ < tokens_.size() &&
                   (tokens_[pos_].kind == Token::Kind::And ||
                    tokens_[pos_].kind == Token::Kind::Or)) {
                ++pos_;
            }
            if (pos_ >= tokens_.size() || tokens_[pos_].kind == Token::Kind::RParen) {
                return std::nullopt;
            }
            if (auto inner = parse_not()) {
                out_.has_boolean_ops = true;
                QueryNode node;
                node.kind = QueryNode::Kind::Not;
                node.span_start = not_start;
                node.span_end = inner->span_end;
                node.children.push_back(std::move(*inner));
                return node;
            }
            return std::nullopt;
        }
        return parse_primary();
    }

    std::optional<QueryNode> parse_primary() {
        if (pos_ >= tokens_.size()) {
            return std::nullopt;
        }

        const Token& tok = tokens_[pos_];
        if (tok.kind == Token::Kind::LParen) {
            const std::size_t lp_start = tok.start;
            ++pos_;
            auto inner = parse_or();
            std::size_t rp_end = inner ? inner->span_end : tok.end;
            if (pos_ < tokens_.size() && tokens_[pos_].kind == Token::Kind::RParen) {
                rp_end = tokens_[pos_].end;
                ++pos_;
            }
            if (inner) {
                inner->span_start = lp_start;
                inner->span_end = rp_end;
            }
            return inner;
        }

        if (tok.kind == Token::Kind::QualifierFull) {
            ++pos_;
            return make_predicate_node(tok.qualifier, tok.value, tok.exact, tok.start, tok.end);
        }

        if (tok.kind == Token::Kind::QualifierPrefix) {
            const QualifierKind qk = tok.qualifier;
            const std::size_t p_start = tok.start;
            ++pos_;
            if (pos_ < tokens_.size() && tokens_[pos_].kind == Token::Kind::Word) {
                const Token& next = tokens_[pos_++];
                return make_predicate_node(qk, next.value, next.exact, p_start, next.end);
            }
            return std::nullopt;  // Dangling `key:` without value
        }

        if (tok.kind == Token::Kind::Word) {
            ++pos_;
            return make_predicate_node(QualifierKind::FreeText, tok.value, tok.exact, tok.start,
                                       tok.end);
        }

        ++pos_;
        return std::nullopt;
    }

    std::optional<QueryNode> make_predicate_node(QualifierKind kind,
                                                 std::string value,
                                                 bool exact,
                                                 std::size_t span_start,
                                                 std::size_t span_end) {
        if (predicate_count_ >= kMaxQueryPredicates) {
            return std::nullopt;
        }
        ++predicate_count_;

        QueryPredicate pred;
        pred.kind = kind;
        pred.value = std::move(value);
        pred.exact = exact;
        pred.span_start = span_start;
        pred.span_end = span_end;

        if (kind != QualifierKind::FreeText) {
            out_.has_structured_filters = true;
        }
        if (kind == QualifierKind::Year) {
            pred.year = parse_year_range(pred.value);
            if (!pred.year.valid) {
                out_.warnings.push_back("Invalid year filter: '" + pred.value + "'");
            }
        } else if (kind == QualifierKind::Has) {
            if (!is_valid_has_value(pred.value)) {
                out_.warnings.push_back("Unknown has: filter '" + pred.value + "'");
            }
        } else if (kind == QualifierKind::Is) {
            if (!is_valid_is_value(pred.value)) {
                out_.warnings.push_back("Unknown is: filter '" + pred.value + "'");
            }
        } else if (kind == QualifierKind::Text || kind == QualifierKind::Abstract) {
            out_.uses_text_or_abstract = true;
        }

        QueryNode node;
        node.kind = QueryNode::Kind::Predicate;
        node.predicate = std::move(pred);
        node.span_start = span_start;
        node.span_end = span_end;
        return node;
    }

    std::vector<Token> tokens_;
    ParsedQuery& out_;
    std::size_t pos_ = 0;
    std::size_t predicate_count_ = 0;
};

void extract_top_level_chips(const QueryNode& root, std::vector<FilterChip>& chips) {
    auto maybe_push_chip = [&](const QueryNode& node) {
        if (node.kind == QueryNode::Kind::Predicate &&
            node.predicate.kind != QualifierKind::FreeText) {
            FilterChip chip;
            chip.kind = node.predicate.kind;
            chip.key_label = canonical_qualifier_name(node.predicate.kind);
            chip.value_label = node.predicate.value;
            chip.negated = false;
            chip.span_start = node.predicate.span_start;
            chip.span_end = node.predicate.span_end;
            chips.push_back(std::move(chip));
        } else if (node.kind == QueryNode::Kind::Not && node.children.size() == 1 &&
                   node.children.front().kind == QueryNode::Kind::Predicate &&
                   node.children.front().predicate.kind != QualifierKind::FreeText) {
            const QueryPredicate& inner = node.children.front().predicate;
            FilterChip chip;
            chip.kind = inner.kind;
            chip.key_label = canonical_qualifier_name(inner.kind);
            chip.value_label = inner.value;
            chip.negated = true;
            chip.span_start = node.span_start;
            chip.span_end = node.span_end;
            chips.push_back(std::move(chip));
        }
    };

    if (root.kind == QueryNode::Kind::And) {
        for (const QueryNode& child : root.children) {
            maybe_push_chip(child);
        }
    } else {
        maybe_push_chip(root);
    }
}

[[nodiscard]] bool is_bool_keyword_token(std::string_view tok) noexcept {
    return tok == "AND" || tok == "OR" || tok == "NOT" || tok == "&" || tok == "|";
}

[[nodiscard]] std::string cleanup_query_whitespace_and_ops(std::string_view raw) {
    // Collapse runs of whitespace and prune dangling boolean operators left by chip removal.
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    const std::size_t n = raw.size();
    std::size_t i = 0;
    bool in_quotes = false;
    while (i < n) {
        while (i < n && is_space(raw[i])) {
            ++i;
        }
        if (i >= n) {
            break;
        }
        const std::size_t start = i;
        while (i < n) {
            if (raw[i] == '"') {
                in_quotes = !in_quotes;
                ++i;
            } else if (!in_quotes && is_space(raw[i])) {
                break;
            } else {
                ++i;
            }
        }
        spans.emplace_back(start, i);
    }

    // Remove leading/trailing/consecutive AND/OR operators when dangling
    std::vector<std::string_view> kept;
    kept.reserve(spans.size());
    for (const auto& [s, e] : spans) {
        const std::string_view tok = raw.substr(s, e - s);
        if (tok == "AND" || tok == "&" || tok == "OR" || tok == "|") {
            if (kept.empty()) {
                continue;
            }
            const std::string_view prev = kept.back();
            if (is_bool_keyword_token(prev) || prev == "(") {
                continue;
            }
        }
        kept.push_back(tok);
    }
    while (!kept.empty() && is_bool_keyword_token(kept.back())) {
        kept.pop_back();
    }

    std::string out;
    for (std::size_t idx = 0; idx < kept.size(); ++idx) {
        if (idx > 0) {
            out.push_back(' ');
        }
        out.append(kept[idx]);
    }
    return out;
}

}  // namespace

YearRange parse_year_range(std::string_view raw_value) {
    const std::string_view v = trim_ascii(raw_value);
    if (v.empty()) {
        return {};
    }

    if (v.starts_with(">=")) {
        if (const auto y = parse_strict_int(v.substr(2))) {
            return YearRange{y, std::nullopt, true};
        }
        return {};
    }
    if (v.starts_with("<=")) {
        if (const auto y = parse_strict_int(v.substr(2))) {
            return YearRange{std::nullopt, y, true};
        }
        return {};
    }
    if (v.starts_with('>')) {
        if (const auto y = parse_strict_int(v.substr(1))) {
            return YearRange{*y + 1, std::nullopt, true};
        }
        return {};
    }
    if (v.starts_with('<')) {
        if (const auto y = parse_strict_int(v.substr(1))) {
            return YearRange{std::nullopt, *y - 1, true};
        }
        return {};
    }

    if (const std::size_t dots = v.find(".."); dots != std::string_view::npos) {
        const std::string_view left = trim_ascii(v.substr(0, dots));
        const std::string_view right = trim_ascii(v.substr(dots + 2));
        if (left.empty() && right.empty()) {
            return {};
        }
        std::optional<int> min_y;
        std::optional<int> max_y;
        if (!left.empty()) {
            min_y = parse_strict_int(left);
            if (!min_y.has_value()) {
                return {};
            }
        }
        if (!right.empty()) {
            max_y = parse_strict_int(right);
            if (!max_y.has_value()) {
                return {};
            }
        }
        if (min_y.has_value() && max_y.has_value() && *min_y > *max_y) {
            std::swap(*min_y, *max_y);
        }
        return YearRange{min_y, max_y, true};
    }

    if (const std::size_t dash = v.find('-'); dash != std::string_view::npos && dash > 0) {
        const std::string_view left = trim_ascii(v.substr(0, dash));
        const std::string_view right = trim_ascii(v.substr(dash + 1));
        const auto min_y = parse_strict_int(left);
        const auto max_y = parse_strict_int(right);
        if (min_y.has_value() && max_y.has_value()) {
            if (*min_y <= *max_y) {
                return YearRange{min_y, max_y, true};
            }
            return YearRange{max_y, min_y, true};
        }
        return {};
    }

    if (const auto exact_y = parse_strict_int(v)) {
        return YearRange{exact_y, exact_y, true};
    }
    return {};
}

std::string canonical_qualifier_name(QualifierKind kind) {
    switch (kind) {
        case QualifierKind::FreeText:
            return {};
        case QualifierKind::Author:
            return "author";
        case QualifierKind::Title:
            return "title";
        case QualifierKind::Abstract:
            return "abstract";
        case QualifierKind::Text:
            return "text";
        case QualifierKind::Keyword:
            return "keyword";
        case QualifierKind::Venue:
            return "venue";
        case QualifierKind::Publisher:
            return "publisher";
        case QualifierKind::Tag:
            return "tag";
        case QualifierKind::Type:
            return "type";
        case QualifierKind::Doi:
            return "doi";
        case QualifierKind::Arxiv:
            return "arxiv";
        case QualifierKind::Year:
            return "year";
        case QualifierKind::Has:
            return "has";
        case QualifierKind::Is:
            return "is";
        case QualifierKind::Cites:
            return "cites";
        case QualifierKind::CitedBy:
            return "cited-by";
    }
    return {};
}

std::string format_filter_token(std::string_view key, std::string_view value, bool negated) {
    const std::string_view trimmed = trim_ascii(value);
    const bool needs_quotes = trimmed.empty() ||
                              std::any_of(trimmed.begin(), trimmed.end(), [](char c) {
                                  return is_space(c) || c == '"' || c == '(' || c == ')' ||
                                         c == '&' || c == '|';
                              });

    std::string out;
    if (negated) {
        out.push_back('-');
    }
    out.append(key);
    out.push_back(':');
    if (needs_quotes) {
        out.push_back('"');
        for (char c : trimmed) {
            if (c == '"') {
                out.push_back('"');
            }
            out.push_back(c);
        }
        out.push_back('"');
    } else {
        out.append(trimmed);
    }
    return out;
}

std::string remove_query_span(std::string_view raw_input, std::size_t start, std::size_t end) {
    if (start >= raw_input.size() || start >= end) {
        return cleanup_query_whitespace_and_ops(raw_input);
    }
    const std::size_t clamped_end = std::min(end, raw_input.size());
    std::string combined;
    combined.reserve(raw_input.size() - (clamped_end - start) + 1);
    combined.append(raw_input.substr(0, start));
    combined.push_back(' ');
    combined.append(raw_input.substr(clamped_end));
    return cleanup_query_whitespace_and_ops(combined);
}

std::string append_filter_token(std::string_view raw_input, std::string_view token) {
    const std::string_view trimmed_in = trim_ascii(raw_input);
    const std::string_view trimmed_tok = trim_ascii(token);
    if (trimmed_tok.empty()) {
        return std::string(trimmed_in);
    }
    if (trimmed_in.empty()) {
        return std::string(trimmed_tok);
    }
    std::string out;
    out.reserve(trimmed_in.size() + 1 + trimmed_tok.size());
    out.append(trimmed_in);
    out.push_back(' ');
    out.append(trimmed_tok);
    return out;
}

ParsedQuery parse_search_query(std::string_view raw_input) {
    ParsedQuery result;
    std::vector<Token> tokens = tokenize_query(raw_input);
    if (tokens.empty()) {
        return result;
    }

    QueryParser parser(std::move(tokens), result);
    result.root = parser.parse();
    if (result.root.has_value()) {
        extract_top_level_chips(*result.root, result.chips);
    }
    return result;
}

CompletionContext analyze_completion_context(std::string_view input,
                                             std::size_t cursor_byte_pos,
                                             bool manual_trigger) {
    CompletionContext ctx;
    const std::size_t cursor = std::min(cursor_byte_pos, input.size());

    // Scan backward from cursor to find current token start (respecting quotes).
    bool in_quotes = false;
    std::size_t tok_start = 0;
    for (std::size_t i = 0; i < cursor; ++i) {
        const char c = input[i];
        if (c == '"') {
            in_quotes = !in_quotes;
        } else if (!in_quotes && (is_space(c) || c == '(' || c == ')' || c == '&' || c == '|')) {
            tok_start = i + 1;
        }
    }

    // Find end of current token if cursor is inside it
    std::size_t tok_end = cursor;
    bool scan_quotes = in_quotes;
    while (tok_end < input.size()) {
        const char c = input[tok_end];
        if (c == '"') {
            if (scan_quotes && tok_end + 1 < input.size() && input[tok_end + 1] == '"') {
                tok_end += 2;
                continue;
            }
            scan_quotes = !scan_quotes;
            ++tok_end;
            if (!scan_quotes) {
                break;
            }
        } else if (!scan_quotes &&
                   (is_space(c) || c == '(' || c == ')' || c == '&' || c == '|')) {
            break;
        } else {
            ++tok_end;
        }
    }

    std::size_t core_start = tok_start;
    bool negated = false;
    if (core_start < cursor && (input[core_start] == '-' || input[core_start] == '!')) {
        negated = true;
        ++core_start;
    }

    const std::string_view before_cursor = input.substr(core_start, cursor - core_start);
    const std::size_t colon_rel = before_cursor.find(':');
    if (colon_rel != std::string_view::npos) {
        const std::string_view key_sv = before_cursor.substr(0, colon_rel);
        if (const auto qk = lookup_qualifier(key_sv)) {
            const std::size_t val_start = core_start + colon_rel + 1;
            std::string_view typed = input.substr(val_start, cursor - val_start);
            if (!typed.empty() && typed.front() == '"') {
                typed.remove_prefix(1);
            }
            if (!typed.empty() && typed.back() == '"') {
                typed.remove_suffix(1);
            }
            ctx.mode = CompletionContext::Mode::QualifierValue;
            ctx.qualifier = *qk;
            ctx.prefix = std::string(typed);
            ctx.replace_start = val_start;
            ctx.replace_end = std::max(val_start, tok_end);
            ctx.negated = negated;
            return ctx;
        }
    }

    if (!in_quotes) {
        // Also handle optional space after a dangling `<qualifier>:`, e.g. `author: wap` or `author: `.
        std::size_t prev_end = tok_start;
        while (prev_end > 0 && is_space(input[prev_end - 1])) {
            --prev_end;
        }
        if (prev_end < tok_start && prev_end > 0 && input[prev_end - 1] == ':') {
            std::size_t prev_start = prev_end - 1;
            while (prev_start > 0 && !is_space(input[prev_start - 1]) &&
                   input[prev_start - 1] != '(' && input[prev_start - 1] != ')' &&
                   input[prev_start - 1] != '&' && input[prev_start - 1] != '|') {
                --prev_start;
            }
            std::size_t prev_core = prev_start;
            bool prev_negated = false;
            if (prev_core < prev_end - 1 &&
                (input[prev_core] == '-' || input[prev_core] == '!')) {
                prev_negated = true;
                ++prev_core;
            }
            const std::string_view prev_key =
                input.substr(prev_core, (prev_end - 1) - prev_core);
            if (const auto qk = lookup_qualifier(prev_key)) {
                std::string_view typed = before_cursor;
                if (!typed.empty() && typed.front() == '"') {
                    typed.remove_prefix(1);
                }
                if (!typed.empty() && typed.back() == '"') {
                    typed.remove_suffix(1);
                }
                ctx.mode = CompletionContext::Mode::QualifierValue;
                ctx.qualifier = *qk;
                ctx.prefix = std::string(typed);
                ctx.replace_start = prev_end;
                ctx.replace_end = std::max(prev_end, tok_end);
                ctx.negated = prev_negated;
                ctx.passive = false;
                return ctx;
            }
        }
    }

    if (in_quotes) {
        return ctx;
    }

    if (!manual_trigger) {
        if (before_cursor.size() < 2 || before_cursor.find(':') != std::string_view::npos) {
            return ctx;
        }
        const std::string lower_prefix = to_ascii_lower(before_cursor);
        static constexpr std::array<std::string_view, 16> kCanonicalNames{{
            "author", "year", "venue", "title", "abstract", "text", "keyword", "tag",
            "has", "is", "cites", "cited-by", "doi", "arxiv", "type", "publisher",
        }};
        const bool matches_any = std::ranges::any_of(kCanonicalNames, [&](std::string_view name) {
            return name.starts_with(lower_prefix);
        });
        if (!matches_any) {
            return ctx;
        }
    }

    ctx.mode = CompletionContext::Mode::QualifierKey;
    ctx.prefix = std::string(before_cursor);
    ctx.replace_start = core_start;
    ctx.replace_end = std::max(core_start, tok_end);
    ctx.negated = negated;
    ctx.passive = !manual_trigger;
    return ctx;
}

}  // namespace mouse
