#include "search_filter_popover.hpp"

#include "icons.hpp"
#include "search_query.hpp"
#include "theme.hpp"

#include <QAbstractItemView>
#include <QComboBox>
#include <QCompleter>
#include <QFontMetrics>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIntValidator>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSizePolicy>
#include <QStringList>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <cctype>
#include <utility>
#include <vector>

namespace mouse {

namespace {

[[nodiscard]] std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

[[nodiscard]] std::string canonical_has_name(std::string_view raw) {
    const std::string lower = to_lower_ascii(raw);
    if (lower == "abs") {
        return "abstract";
    }
    if (lower == "fulltext") {
        return "text";
    }
    if (lower == "emb") {
        return "embeddings";
    }
    if (lower == "references") {
        return "refs";
    }
    if (lower == "cited") {
        return "citations";
    }
    return lower;
}

[[nodiscard]] std::string canonical_is_name(std::string_view raw) {
    const std::string lower = to_lower_ascii(raw);
    if (lower == "review") {
        return "needs-review";
    }
    return lower;
}

[[nodiscard]] bool is_managed_positive_qualifier(QualifierKind kind) noexcept {
    switch (kind) {
        case QualifierKind::Author:
        case QualifierKind::Venue:
        case QualifierKind::Year:
        case QualifierKind::Type:
        case QualifierKind::Keyword:
        case QualifierKind::Tag:
        case QualifierKind::Title:
        case QualifierKind::Abstract:
        case QualifierKind::Text:
        case QualifierKind::Cites:
        case QualifierKind::CitedBy:
        case QualifierKind::Is:
        case QualifierKind::Has:
            return true;
        case QualifierKind::FreeText:
        case QualifierKind::Publisher:
        case QualifierKind::Doi:
        case QualifierKind::Arxiv:
            return false;
    }
    return false;
}

[[nodiscard]] std::vector<std::string> parse_exclude_terms(std::string_view raw) {
    std::vector<std::string> terms;
    const std::size_t n = raw.size();
    std::size_t i = 0;

    auto is_sep = [](char ch) noexcept {
        return ch == ',' || ch == ';' || ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r';
    };

    while (i < n) {
        while (i < n && is_sep(raw[i])) {
            ++i;
        }
        if (i >= n) {
            break;
        }
        if (raw[i] == '"') {
            ++i;
            std::string phrase;
            while (i < n) {
                if (raw[i] == '"') {
                    if (i + 1 < n && raw[i + 1] == '"') {
                        phrase.push_back('"');
                        i += 2;
                    } else {
                        ++i;
                        break;
                    }
                } else {
                    phrase.push_back(raw[i++]);
                }
            }
            if (!phrase.empty()) {
                terms.push_back(std::move(phrase));
            }
        } else {
            const std::size_t start = i;
            while (i < n && !is_sep(raw[i]) && raw[i] != '"') {
                ++i;
            }
            std::string word(raw.substr(start, i - start));
            if (word.starts_with('-') || word.starts_with('!')) {
                word.erase(word.begin());
            }
            if (!word.empty()) {
                terms.push_back(std::move(word));
            }
        }
    }
    return terms;
}

[[nodiscard]] std::string format_exclude_token(std::string_view term) {
    const bool needs_quotes =
        std::any_of(term.begin(), term.end(), [](unsigned char ch) {
            return ch <= ' ' || ch == '"' || ch == '(' || ch == ')' || ch == '&' || ch == '|';
        });
    if (!needs_quotes) {
        return std::string("-") + std::string(term);
    }
    std::string out = "-\"";
    for (char ch : term) {
        if (ch == '"') {
            out.push_back('"');
        }
        out.push_back(ch);
    }
    out.push_back('"');
    return out;
}

[[nodiscard]] std::optional<int> parse_year_edit(const QLineEdit* edit) {
    if (edit == nullptr) {
        return std::nullopt;
    }
    const QString trimmed = edit->text().trimmed();
    if (trimmed.isEmpty()) {
        return std::nullopt;
    }
    bool ok = false;
    const int val = trimmed.toInt(&ok);
    return ok ? std::optional<int>(val) : std::nullopt;
}

}  // namespace

SearchFilterPopover::SearchFilterPopover(QWidget* parent) : QFrame(parent) {
    setObjectName(QStringLiteral("filterPopover"));

    auto* root_layout = new QVBoxLayout(this);
    root_layout->setContentsMargins(14, 12, 14, 12);
    root_layout->setSpacing(10);

    // Header
    header_widget_ = new QWidget(this);
    auto* header_row = new QHBoxLayout(header_widget_);
    header_row->setContentsMargins(0, 0, 0, 0);
    header_row->setSpacing(8);
    auto* title_lbl = new QLabel(QStringLiteral("Advanced Filters"), header_widget_);
    title_lbl->setObjectName(QStringLiteral("filterPopoverTitle"));

    reset_btn_ = new QPushButton(QStringLiteral("Reset"), header_widget_);
    reset_btn_->setObjectName(QStringLiteral("ghostButton"));
    reset_btn_->setFocusPolicy(Qt::NoFocus);
    connect(reset_btn_, &QPushButton::clicked, this, &SearchFilterPopover::clear_inputs);

    close_btn_ = new QToolButton(header_widget_);
    close_btn_->setObjectName(QStringLiteral("iconButton"));
    close_btn_->setAutoRaise(true);
    close_btn_->setFocusPolicy(Qt::NoFocus);
    close_btn_->setIconSize(QSize(14, 14));
    close_btn_->setToolTip(QStringLiteral("Close (Esc)"));
    connect(close_btn_, &QToolButton::clicked, this, &SearchFilterPopover::close_popover);

    header_row->addWidget(title_lbl);
    header_row->addStretch(1);
    header_row->addWidget(reset_btn_);
    header_row->addWidget(close_btn_);
    root_layout->addWidget(header_widget_);

    // Scrollable Body
    scroll_area_ = new QScrollArea(this);
    scroll_area_->setWidgetResizable(true);
    scroll_area_->setFrameShape(QFrame::NoFrame);
    scroll_area_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    body_widget_ = new QWidget(scroll_area_);
    body_widget_->setObjectName(QStringLiteral("filterPopoverBody"));
    auto* body_layout = new QVBoxLayout(body_widget_);
    body_layout->setContentsMargins(0, 0, 0, 0);
    body_layout->setSpacing(10);

    auto* grid = new QGridLayout();
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(7);
    grid->setColumnStretch(1, 1);
    grid->setColumnStretch(3, 1);

    auto make_field_label = [this](const char* text) {
        auto* lbl = new QLabel(QString::fromLatin1(text), body_widget_);
        lbl->setObjectName(QStringLiteral("filterFieldLabel"));
        lbl->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        return lbl;
    };

    author_combo_ = make_facet_combo();
    author_combo_->lineEdit()->setPlaceholderText(QStringLiteral("Any author"));
    venue_combo_ = make_facet_combo();
    venue_combo_->lineEdit()->setPlaceholderText(QStringLiteral("Any venue or journal"));

    // Year range + presets
    auto* year_row = new QHBoxLayout();
    year_row->setContentsMargins(0, 0, 0, 0);
    year_row->setSpacing(4);
    year_from_ = make_line_edit(QStringLiteral("From"));
    year_from_->setClearButtonEnabled(false);
    year_from_->setValidator(new QIntValidator(1800, 2100, year_from_));
    auto* dash_lbl = new QLabel(QStringLiteral("–"), body_widget_);
    dash_lbl->setObjectName(QStringLiteral("filterFieldLabel"));
    year_to_ = make_line_edit(QStringLiteral("To"));
    year_to_->setClearButtonEnabled(false);
    year_to_->setValidator(new QIntValidator(1800, 2100, year_to_));

    auto make_preset_btn = [this](const char* label) {
        auto* b = new QToolButton(body_widget_);
        b->setObjectName(QStringLiteral("filterPresetBtn"));
        b->setText(QString::fromLatin1(label));
        b->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        b->setFocusPolicy(Qt::NoFocus);
        return b;
    };
    preset_5y_btn_ = make_preset_btn("5y");
    preset_5y_btn_->setToolTip(QStringLiteral("Last 5 years"));
    connect(preset_5y_btn_, &QToolButton::clicked, this, [this]() {
        year_from_->setText(QString::number(max_library_year_ - 5));
        year_to_->setText(QString::number(max_library_year_));
    });
    preset_2020_btn_ = make_preset_btn("2020+");
    connect(preset_2020_btn_, &QToolButton::clicked, this, [this]() {
        year_from_->setText(QStringLiteral("2020"));
        year_to_->clear();
    });
    preset_pre2010_btn_ = make_preset_btn("<2010");
    connect(preset_pre2010_btn_, &QToolButton::clicked, this, [this]() {
        year_from_->clear();
        year_to_->setText(QStringLiteral("2009"));
    });

    year_row->addWidget(year_from_);
    year_row->addWidget(dash_lbl);
    year_row->addWidget(year_to_);
    year_row->addWidget(preset_5y_btn_);
    year_row->addWidget(preset_2020_btn_);
    year_row->addWidget(preset_pre2010_btn_);
    year_row->addStretch(1);

    type_combo_ = make_facet_combo();
    type_combo_->lineEdit()->setPlaceholderText(QStringLiteral("Any type"));
    keyword_combo_ = make_facet_combo();
    keyword_combo_->lineEdit()->setPlaceholderText(QStringLiteral("Any keyword"));
    tag_combo_ = make_facet_combo();
    tag_combo_->lineEdit()->setPlaceholderText(QStringLiteral("Any tag"));

    title_edit_ = make_line_edit(QStringLiteral("Words in title"));
    text_edit_ = make_line_edit(QStringLiteral("Words in full text"));
    abstract_edit_ = make_line_edit(QStringLiteral("Words in abstract"));
    exclude_edit_ = make_line_edit(QStringLiteral("e.g. elastic, acoustic"));

    cites_combo_ = make_facet_combo();
    cites_combo_->lineEdit()->setPlaceholderText(QStringLiteral("Author, title, or ID"));
    cited_by_combo_ = make_facet_combo();
    cited_by_combo_->lineEdit()->setPlaceholderText(QStringLiteral("Author, title, or ID"));

    grid->addWidget(make_field_label("Author"), 0, 0);
    grid->addWidget(author_combo_, 0, 1);
    grid->addWidget(make_field_label("Venue"), 0, 2);
    grid->addWidget(venue_combo_, 0, 3);

    grid->addWidget(make_field_label("Year"), 1, 0);
    grid->addLayout(year_row, 1, 1);
    grid->addWidget(make_field_label("Type"), 1, 2);
    grid->addWidget(type_combo_, 1, 3);

    grid->addWidget(make_field_label("Keyword"), 2, 0);
    grid->addWidget(keyword_combo_, 2, 1);
    grid->addWidget(make_field_label("Tag"), 2, 2);
    grid->addWidget(tag_combo_, 2, 3);

    grid->addWidget(make_field_label("Title"), 3, 0);
    grid->addWidget(title_edit_, 3, 1);
    grid->addWidget(make_field_label("Full text"), 3, 2);
    grid->addWidget(text_edit_, 3, 3);

    grid->addWidget(make_field_label("Abstract"), 4, 0);
    grid->addWidget(abstract_edit_, 4, 1);
    grid->addWidget(make_field_label("Exclude (-)"), 4, 2);
    grid->addWidget(exclude_edit_, 4, 3);

    grid->addWidget(make_field_label("Cites"), 5, 0);
    grid->addWidget(cites_combo_, 5, 1);
    grid->addWidget(make_field_label("Cited by"), 5, 2);
    grid->addWidget(cited_by_combo_, 5, 3);

    body_layout->addLayout(grid);

    // Status pills (mutually exclusive)
    auto* status_hdr = new QLabel(QStringLiteral("Status (is:)"), body_widget_);
    status_hdr->setObjectName(QStringLiteral("filterSectionLabel"));
    body_layout->addWidget(status_hdr);

    auto* status_row = new QHBoxLayout();
    status_row->setContentsMargins(0, 0, 0, 0);
    status_row->setSpacing(6);
    struct PillDef {
        const char* label;
        const char* value;
    };
    static constexpr std::array<PillDef, 4> kIsDefs{{
        {"Enriched", "enriched"},
        {"Unresolved", "unresolved"},
        {"Pending", "pending"},
        {"Needs review", "needs-review"},
    }};
    for (std::size_t i = 0; i < kIsDefs.size(); ++i) {
        auto* btn = new QToolButton(body_widget_);
        btn->setObjectName(QStringLiteral("filterTogglePill"));
        btn->setText(QString::fromLatin1(kIsDefs[i].label));
        btn->setCheckable(true);
        btn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        btn->setFocusPolicy(Qt::NoFocus);
        connect(btn, &QToolButton::clicked, this, [this, i](bool checked) {
            if (checked) {
                for (std::size_t j = 0; j < is_pills_.size(); ++j) {
                    if (j != i && is_pills_[j].button != nullptr) {
                        is_pills_[j].button->setChecked(false);
                    }
                }
            }
        });
        is_pills_[i] = TogglePill{kIsDefs[i].value, btn, {}, PillState::Off};
        status_row->addWidget(btn);
    }
    status_row->addStretch(1);
    body_layout->addLayout(status_row);

    // Has pills (tri-state: off -> has:<x> -> -has:<x>) in two compact flow-aligned rows
    auto* has_hdr = new QLabel(QStringLiteral("Has / Missing (click twice for missing)"), body_widget_);
    has_hdr->setObjectName(QStringLiteral("filterSectionLabel"));
    body_layout->addWidget(has_hdr);

    auto* has_row_1 = new QHBoxLayout();
    has_row_1->setContentsMargins(0, 0, 0, 0);
    has_row_1->setSpacing(6);
    auto* has_row_2 = new QHBoxLayout();
    has_row_2->setContentsMargins(0, 0, 0, 0);
    has_row_2->setSpacing(6);
    static constexpr std::array<PillDef, 10> kHasDefs{{
        {"PDF", "pdf"},
        {"TeX", "tex"},
        {"Mathpix", "mathpix"},
        {"Abstract", "abstract"},
        {"Full text", "text"},
        {"DOI", "doi"},
        {"arXiv", "arxiv"},
        {"Embeddings", "embeddings"},
        {"References", "refs"},
        {"Citations", "citations"},
    }};
    for (std::size_t i = 0; i < kHasDefs.size(); ++i) {
        auto* btn = new QToolButton(body_widget_);
        btn->setObjectName(QStringLiteral("filterTogglePill"));
        btn->setText(QString::fromLatin1(kHasDefs[i].label));
        btn->setCheckable(true);
        btn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setToolTip(QStringLiteral("Click once: has:%1  •  Click twice: -has:%1 (missing)")
                            .arg(QString::fromLatin1(kHasDefs[i].value)));
        has_pills_[i] = TogglePill{kHasDefs[i].value, btn,
                                   QString::fromLatin1(kHasDefs[i].label), PillState::Off};
        connect(btn, &QToolButton::clicked, this, [this, i](bool) {
            TogglePill& pill = has_pills_[i];
            switch (pill.state) {
                case PillState::Off:
                    pill.state = PillState::Include;
                    break;
                case PillState::Include:
                    pill.state = PillState::Exclude;
                    break;
                case PillState::Exclude:
                    pill.state = PillState::Off;
                    break;
            }
            apply_has_pill_visual(pill);
        });
        if (i < 5) {
            has_row_1->addWidget(btn);
        } else {
            has_row_2->addWidget(btn);
        }
    }
    has_row_1->addStretch(1);
    has_row_2->addStretch(1);
    body_layout->addLayout(has_row_1);
    body_layout->addLayout(has_row_2);

    scroll_area_->setWidget(body_widget_);
    root_layout->addWidget(scroll_area_, 1);

    // Footer
    footer_widget_ = new QWidget(this);
    auto* footer_row = new QHBoxLayout(footer_widget_);
    footer_row->setContentsMargins(0, 2, 0, 0);
    footer_row->setSpacing(8);
    clear_all_btn_ = new QPushButton(QStringLiteral("Clear filters"), footer_widget_);
    clear_all_btn_->setObjectName(QStringLiteral("ghostButton"));
    clear_all_btn_->setFocusPolicy(Qt::NoFocus);
    connect(clear_all_btn_, &QPushButton::clicked, this, [this]() {
        clear_inputs();
        apply_and_close();
    });

    cancel_btn_ = new QPushButton(QStringLiteral("Cancel"), footer_widget_);
    cancel_btn_->setObjectName(QStringLiteral("secondaryButton"));
    cancel_btn_->setFocusPolicy(Qt::NoFocus);
    connect(cancel_btn_, &QPushButton::clicked, this, &SearchFilterPopover::close_popover);

    apply_btn_ = new QPushButton(QStringLiteral("Apply Filters"), footer_widget_);
    apply_btn_->setObjectName(QStringLiteral("primaryButton"));
    apply_btn_->setFocusPolicy(Qt::NoFocus);
    connect(apply_btn_, &QPushButton::clicked, this, &SearchFilterPopover::apply_and_close);

    footer_row->addWidget(clear_all_btn_);
    footer_row->addStretch(1);
    footer_row->addWidget(cancel_btn_);
    footer_row->addWidget(apply_btn_);
    root_layout->addWidget(footer_widget_);

    apply_font(font());
    refresh_theme_icons();
    hide();
}

QComboBox* SearchFilterPopover::make_facet_combo() {
    auto* combo = new QComboBox(this);
    combo->setObjectName(QStringLiteral("filterCombo"));
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(12);
    if (QCompleter* comp = combo->completer()) {
        comp->setCompletionMode(QCompleter::PopupCompletion);
        comp->setFilterMode(Qt::MatchContains);
        comp->setCaseSensitivity(Qt::CaseInsensitive);
    }
    if (QLineEdit* le = combo->lineEdit()) {
        connect(le, &QLineEdit::returnPressed, this, [this, combo]() {
            if (QCompleter* comp = combo->completer()) {
                if (comp->popup() != nullptr && comp->popup()->isVisible()) {
                    return;
                }
            }
            apply_and_close();
        });
    }
    return combo;
}

QLineEdit* SearchFilterPopover::make_line_edit(const QString& placeholder) {
    auto* edit = new QLineEdit(this);
    edit->setPlaceholderText(placeholder);
    edit->setClearButtonEnabled(true);
    connect(edit, &QLineEdit::returnPressed, this, &SearchFilterPopover::apply_and_close);
    return edit;
}

void SearchFilterPopover::populate_combo(QComboBox* combo, const std::vector<FacetValue>& values) {
    if (combo == nullptr) {
        return;
    }
    const QString prev = combo->currentText();
    combo->clear();
    QStringList items;
    items.reserve(static_cast<int>(values.size()));
    for (const FacetValue& fv : values) {
        items.append(fv.value);
    }
    combo->addItems(items);
    combo->setCurrentText(prev);
}

void SearchFilterPopover::set_facets(const SearchFacets& facets) {
    max_library_year_ = facets.max_year.value_or(2025);
    populate_combo(author_combo_, facets.authors);
    populate_combo(venue_combo_, facets.venues);
    populate_combo(type_combo_, facets.types);
    populate_combo(keyword_combo_, facets.keywords);
    populate_combo(tag_combo_, facets.tags);
    populate_combo(cites_combo_, facets.authors);
    populate_combo(cited_by_combo_, facets.authors);
}

void SearchFilterPopover::clear_inputs() {
    author_combo_->setCurrentText(QString());
    venue_combo_->setCurrentText(QString());
    year_from_->clear();
    year_to_->clear();
    type_combo_->setCurrentText(QString());
    keyword_combo_->setCurrentText(QString());
    tag_combo_->setCurrentText(QString());
    title_edit_->clear();
    text_edit_->clear();
    abstract_edit_->clear();
    exclude_edit_->clear();
    cites_combo_->setCurrentText(QString());
    cited_by_combo_->setCurrentText(QString());
    for (const TogglePill& p : is_pills_) {
        if (p.button != nullptr) {
            p.button->setChecked(false);
        }
    }
    for (TogglePill& p : has_pills_) {
        p.state = PillState::Off;
        apply_has_pill_visual(p);
    }
}

void SearchFilterPopover::apply_has_pill_visual(TogglePill& pill) {
    if (pill.button == nullptr) {
        return;
    }
    const QSignalBlocker blocker(pill.button);
    switch (pill.state) {
        case PillState::Off:
            pill.button->setChecked(false);
            pill.button->setProperty("negated", false);
            pill.button->setText(pill.base_label);
            break;
        case PillState::Include:
            pill.button->setChecked(true);
            pill.button->setProperty("negated", false);
            pill.button->setText(pill.base_label);
            break;
        case PillState::Exclude:
            pill.button->setChecked(true);
            pill.button->setProperty("negated", true);
            pill.button->setText(QStringLiteral("No ") + pill.base_label);
            break;
    }
    pill.button->style()->unpolish(pill.button);
    pill.button->style()->polish(pill.button);
}

void SearchFilterPopover::open_for_query(QWidget* anchor, std::string_view current_query) {
    base_query_ = std::string(current_query);
    clear_inputs();

    const ParsedQuery parsed = parse_search_query(current_query);
    std::vector<std::string> exclude_parts;

    auto populate_node = [&](const QueryNode& node) {
        if (node.kind == QueryNode::Kind::Predicate) {
            const QueryPredicate& p = node.predicate;
            const QString val_q = QString::fromUtf8(p.value.data(), static_cast<int>(p.value.size()));
            switch (p.kind) {
                case QualifierKind::Author:
                    if (author_combo_->currentText().isEmpty()) {
                        author_combo_->setCurrentText(val_q);
                    }
                    break;
                case QualifierKind::Venue:
                    if (venue_combo_->currentText().isEmpty()) {
                        venue_combo_->setCurrentText(val_q);
                    }
                    break;
                case QualifierKind::Year:
                    if (p.year.valid) {
                        if (p.year.min_year.has_value()) {
                            year_from_->setText(QString::number(*p.year.min_year));
                        }
                        if (p.year.max_year.has_value()) {
                            year_to_->setText(QString::number(*p.year.max_year));
                        }
                    }
                    break;
                case QualifierKind::Type:
                    if (type_combo_->currentText().isEmpty()) {
                        type_combo_->setCurrentText(val_q);
                    }
                    break;
                case QualifierKind::Keyword:
                    if (keyword_combo_->currentText().isEmpty()) {
                        keyword_combo_->setCurrentText(val_q);
                    }
                    break;
                case QualifierKind::Tag:
                    if (tag_combo_->currentText().isEmpty()) {
                        tag_combo_->setCurrentText(val_q);
                    }
                    break;
                case QualifierKind::Title:
                    if (title_edit_->text().isEmpty()) {
                        title_edit_->setText(val_q);
                    }
                    break;
                case QualifierKind::Abstract:
                    if (abstract_edit_->text().isEmpty()) {
                        abstract_edit_->setText(val_q);
                    }
                    break;
                case QualifierKind::Text:
                    if (text_edit_->text().isEmpty()) {
                        text_edit_->setText(val_q);
                    }
                    break;
                case QualifierKind::Cites:
                    if (cites_combo_->currentText().isEmpty()) {
                        cites_combo_->setCurrentText(val_q);
                    }
                    break;
                case QualifierKind::CitedBy:
                    if (cited_by_combo_->currentText().isEmpty()) {
                        cited_by_combo_->setCurrentText(val_q);
                    }
                    break;
                case QualifierKind::Is: {
                    const std::string norm = canonical_is_name(p.value);
                    for (const TogglePill& pill : is_pills_) {
                        if (pill.button != nullptr && norm == pill.value) {
                            pill.button->setChecked(true);
                        }
                    }
                    break;
                }
                case QualifierKind::Has: {
                    const std::string norm = canonical_has_name(p.value);
                    for (TogglePill& pill : has_pills_) {
                        if (pill.button != nullptr && norm == pill.value) {
                            pill.state = PillState::Include;
                            apply_has_pill_visual(pill);
                        }
                    }
                    break;
                }
                default:
                    break;
            }
        } else if (node.kind == QueryNode::Kind::Not && node.children.size() == 1 &&
                   node.children.front().kind == QueryNode::Kind::Predicate &&
                   node.children.front().predicate.kind == QualifierKind::Has) {
            const std::string norm = canonical_has_name(node.children.front().predicate.value);
            for (TogglePill& pill : has_pills_) {
                if (pill.button != nullptr && norm == pill.value) {
                    pill.state = PillState::Exclude;
                    apply_has_pill_visual(pill);
                }
            }
        } else if (node.kind == QueryNode::Kind::Not && node.children.size() == 1 &&
                   node.children.front().kind == QueryNode::Kind::Predicate &&
                   node.children.front().predicate.kind == QualifierKind::FreeText) {
            const std::string& v = node.children.front().predicate.value;
            const bool has_space = std::any_of(v.begin(), v.end(), [](unsigned char c) {
                return c <= ' ' || c == ',';
            });
            exclude_parts.push_back(has_space ? ("\"" + v + "\"") : v);
        }
    };

    if (parsed.root.has_value()) {
        if (parsed.root->kind == QueryNode::Kind::And) {
            for (const QueryNode& child : parsed.root->children) {
                populate_node(child);
            }
        } else {
            populate_node(*parsed.root);
        }
    }

    if (!exclude_parts.empty()) {
        std::string joined;
        for (std::size_t i = 0; i < exclude_parts.size(); ++i) {
            if (i > 0) {
                joined.append(", ");
            }
            joined.append(exclude_parts[i]);
        }
        exclude_edit_->setText(
            QString::fromUtf8(joined.data(), static_cast<int>(joined.size())));
    }

    reposition(anchor);
    show();
    reposition(anchor);
    raise();
    if (author_combo_->lineEdit() != nullptr) {
        author_combo_->lineEdit()->setFocus();
    }
}

void SearchFilterPopover::close_popover() {
    if (!isVisible()) {
        return;
    }
    hide();
    emit closed();
}

void SearchFilterPopover::reposition(QWidget* anchor) {
    if (anchor == nullptr || parentWidget() == nullptr) {
        return;
    }
    last_anchor_ = anchor;
    ensurePolished();
    if (body_widget_ != nullptr) {
        body_widget_->ensurePolished();
        if (QLayout* bl = body_widget_->layout()) {
            bl->activate();
        }
        body_widget_->updateGeometry();
    }
    if (QLayout* rl = layout()) {
        rl->activate();
    }

    const QPoint anchor_bl = anchor->mapTo(parentWidget(), QPoint(0, anchor->height() + 6));
    const QPoint anchor_br =
        anchor->mapTo(parentWidget(), QPoint(anchor->width(), anchor->height() + 6));
    const int pw = parentWidget()->width();
    const int ph = parentWidget()->height();

    const QSize body_hint_raw =
        body_widget_ != nullptr
            ? body_widget_->sizeHint().expandedTo(body_widget_->minimumSizeHint())
            : QSize(560, 320);
    const int header_h = header_widget_ != nullptr ? header_widget_->sizeHint().height() : 32;
    const int footer_h = footer_widget_ != nullptr ? footer_widget_->sizeHint().height() : 36;
    const QMargins lm =
        layout() != nullptr ? layout()->contentsMargins() : QMargins(14, 12, 14, 12);
    const int frame_pad = 2 * frameWidth();
    const int root_v_pad = lm.top() + lm.bottom() + frame_pad + 20 + 8;
    const int root_h_pad = lm.left() + lm.right() + frame_pad + 8;

    const int needed_h = header_h + body_hint_raw.height() + footer_h + root_v_pad;
    const int avail_h = std::max(220, ph - anchor_bl.y() - 10);
    const bool needs_vscroll = needed_h > avail_h;

    if (scroll_area_ != nullptr) {
        scroll_area_->setVerticalScrollBarPolicy(
            needs_vscroll ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
    }
    if (body_widget_ != nullptr && body_widget_->layout() != nullptr) {
        body_widget_->layout()->setContentsMargins(0, 0, needs_vscroll ? 10 : 2, 0);
        body_widget_->layout()->activate();
        body_widget_->updateGeometry();
    }

    const QSize body_hint =
        body_widget_ != nullptr
            ? body_widget_->sizeHint().expandedTo(body_widget_->minimumSizeHint())
            : body_hint_raw;
    const int sb_w =
        needs_vscroll ? (style()->pixelMetric(QStyle::PM_ScrollBarExtent) + 12) : 0;
    const int max_w = std::max(400, pw - 20);
    int w = std::min(std::max(body_hint.width() + root_h_pad + sb_w, 540), max_w);
    int h = std::min(header_h + body_hint.height() + footer_h + root_v_pad, avail_h);

    auto place = [&](int width_px, int height_px) {
        int x = anchor_br.x() - width_px;
        if (x < 8) {
            x = std::min(anchor_bl.x(), std::max(8, pw - width_px - 8));
        }
        x = std::clamp(x, 8, std::max(8, pw - width_px - 8));
        setGeometry(x, anchor_bl.y(), width_px, height_px);
    };

    place(w, h);
    if (isVisible() && scroll_area_ != nullptr && scroll_area_->viewport() != nullptr) {
        if (QLayout* rl = layout()) {
            rl->activate();
        }
        const int w_deficit = body_hint.width() - scroll_area_->viewport()->width();
        const int h_deficit = body_hint.height() - scroll_area_->viewport()->height();
        if (w_deficit > 0 || (h_deficit > 0 && h < avail_h)) {
            if (w_deficit > 0) {
                w = std::min(w + w_deficit, max_w);
            }
            if (h_deficit > 0 && h < avail_h) {
                h = std::min(h + h_deficit, avail_h);
            }
            place(w, h);
        }
    }
}

void SearchFilterPopover::apply_font(const QFont& font) {
    setFont(font);
    for (QWidget* w : findChildren<QWidget*>()) {
        w->setFont(font);
    }
    if (QLabel* title_lbl = findChild<QLabel*>(QStringLiteral("filterPopoverTitle"))) {
        QFont tf = font;
        if (tf.pointSizeF() > 0.0) {
            tf.setPointSizeF(tf.pointSizeF() + 1.0);
        }
        tf.setBold(true);
        title_lbl->setFont(tf);
    }

    const QFontMetrics fm(font);
    const int year_text_w = std::max(
        fm.horizontalAdvance(QStringLiteral("2024")),
        fm.horizontalAdvance(QStringLiteral("From")));
    const int year_w = std::max(74, year_text_w + 36);
    if (year_from_ != nullptr) {
        year_from_->setFixedWidth(year_w);
    }
    if (year_to_ != nullptr) {
        year_to_->setFixedWidth(year_w);
    }
    const int min_field_w =
        std::max(145, fm.horizontalAdvance(QStringLiteral("Words in abstract")) + 34);
    for (QComboBox* cb : findChildren<QComboBox*>(QStringLiteral("filterCombo"))) {
        cb->setMinimumWidth(min_field_w);
    }
    for (QLineEdit* le : {title_edit_, text_edit_, abstract_edit_, exclude_edit_}) {
        if (le != nullptr) {
            le->setMinimumWidth(min_field_w);
        }
    }

    if (isVisible() && last_anchor_ != nullptr) {
        reposition(last_anchor_);
    }
}

void SearchFilterPopover::refresh_theme_icons() {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    if (close_btn_ != nullptr) {
        close_btn_->setIcon(icon(IconId::Close, t.text_secondary, 14));
    }
}

std::string SearchFilterPopover::build_updated_query(std::string_view existing_query) const {
    std::string result(existing_query);
    const ParsedQuery parsed = parse_search_query(existing_query);

    std::vector<std::pair<std::size_t, std::size_t>> spans;
    auto maybe_mark_span = [&](const QueryNode& node) {
        if (node.kind == QueryNode::Kind::Predicate &&
            is_managed_positive_qualifier(node.predicate.kind)) {
            spans.emplace_back(node.predicate.span_start, node.predicate.span_end);
        } else if (node.kind == QueryNode::Kind::Not && node.children.size() == 1 &&
                   node.children.front().kind == QueryNode::Kind::Predicate &&
                   node.children.front().predicate.kind == QualifierKind::Has) {
            spans.emplace_back(node.span_start, node.span_end);
        } else if (node.kind == QueryNode::Kind::Not && node.children.size() == 1 &&
                   node.children.front().kind == QueryNode::Kind::Predicate &&
                   node.children.front().predicate.kind == QualifierKind::FreeText) {
            spans.emplace_back(node.span_start, node.span_end);
        }
    };

    if (parsed.root.has_value()) {
        if (parsed.root->kind == QueryNode::Kind::And) {
            for (const QueryNode& child : parsed.root->children) {
                maybe_mark_span(child);
            }
        } else {
            maybe_mark_span(*parsed.root);
        }
    }

    std::ranges::sort(spans, [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [s, e] : spans) {
        result = remove_query_span(result, s, e);
    }

    auto append_kv = [&](const char* key, const QString& val_q) {
        const QString trimmed = val_q.trimmed();
        if (!trimmed.isEmpty()) {
            result = append_filter_token(
                result, format_filter_token(key, trimmed.toUtf8().toStdString()));
        }
    };

    append_kv("author", author_combo_->currentText());
    append_kv("venue", venue_combo_->currentText());

    const std::optional<int> y_from = parse_year_edit(year_from_);
    const std::optional<int> y_to = parse_year_edit(year_to_);
    if (y_from.has_value() && y_to.has_value()) {
        const int lo = std::min(*y_from, *y_to);
        const int hi = std::max(*y_from, *y_to);
        if (lo == hi) {
            result = append_filter_token(result, "year:" + std::to_string(lo));
        } else {
            result = append_filter_token(
                result, "year:" + std::to_string(lo) + ".." + std::to_string(hi));
        }
    } else if (y_from.has_value()) {
        result = append_filter_token(result, "year:>=" + std::to_string(*y_from));
    } else if (y_to.has_value()) {
        result = append_filter_token(result, "year:<=" + std::to_string(*y_to));
    }

    append_kv("type", type_combo_->currentText());
    append_kv("keyword", keyword_combo_->currentText());
    append_kv("tag", tag_combo_->currentText());
    append_kv("title", title_edit_->text());
    append_kv("abstract", abstract_edit_->text());
    append_kv("text", text_edit_->text());
    append_kv("cites", cites_combo_->currentText());
    append_kv("cited-by", cited_by_combo_->currentText());

    for (const TogglePill& p : is_pills_) {
        if (p.button != nullptr && p.button->isChecked()) {
            result = append_filter_token(result, std::string("is:") + p.value);
            break;
        }
    }
    for (const TogglePill& p : has_pills_) {
        if (p.state == PillState::Include) {
            result = append_filter_token(result, std::string("has:") + p.value);
        } else if (p.state == PillState::Exclude) {
            result = append_filter_token(result, std::string("-has:") + p.value);
        }
    }

    const std::string exclude_utf8 = exclude_edit_->text().toUtf8().toStdString();
    for (const std::string& term : parse_exclude_terms(exclude_utf8)) {
        result = append_filter_token(result, format_exclude_token(term));
    }

    return result;
}

void SearchFilterPopover::apply_and_close() {
    const std::string updated = build_updated_query(base_query_);
    hide();
    emit closed();
    emit apply_requested(
        QString::fromUtf8(updated.data(), static_cast<int>(updated.size())));
}

void SearchFilterPopover::keyPressEvent(QKeyEvent* event) {
    if (event != nullptr && event->key() == Qt::Key_Escape) {
        close_popover();
        event->accept();
        return;
    }
    QFrame::keyPressEvent(event);
}

}  // namespace mouse
