#include "main_window.hpp"

#include "api_keys_dialog.hpp"
#include "onboarding_dialog.hpp"
#include "family_tree_widget.hpp"
#include "icons.hpp"
#include "import_activity_widget.hpp"
#include "merge_papers_dialog.hpp"
#include "settings_dialog.hpp"
#include "paper_details_widget.hpp"
#include "paper_references_widget.hpp"
#include "paper_table_model.hpp"
#include "pdf_thumbnail_widget.hpp"
#include "pdf_viewer_tab.hpp"
#include "search_chip_bar.hpp"
#include "search_filter_popover.hpp"
#include "theme.hpp"
#include "topic_map_widget.hpp"
#include "update_checker.hpp"
#include "workspace_tab_widget.hpp"

#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QMimeData>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QJsonObject>
#include <QItemSelectionModel>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMetaObject>
#include <QMouseEvent>
#include <QMoveEvent>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QRunnable>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QShortcut>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QSplitterHandle>
#include <QStatusBar>
#include <QStyle>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QThreadPool>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <QGuiApplication>
#include <QScreen>
#include <QWindow>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <unordered_set>
#include <utility>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <dwmapi.h>
#include <windows.h>
#include <windowsx.h>
#endif

namespace mouse {

namespace {

constexpr std::array<int, 5> kPersistentColumns{{
    PaperTableModel::ColYear,
    PaperTableModel::ColAuthors,
    PaperTableModel::ColTitle,
    PaperTableModel::ColVenue,
    PaperTableModel::ColAdded,
}};

constexpr SearchField kDefaultLibrarySearchFields =
    SearchField::Author | SearchField::Title | SearchField::Abstract | SearchField::Keyword;

[[nodiscard]] QString expand_home_path(const QString& raw_path) {
    if (raw_path.startsWith(QStringLiteral("~/"))) {
        return QDir::homePath() + raw_path.mid(1);
    }
    return raw_path;
}

void repolish_widget(QWidget* widget) {
    if (widget != nullptr && widget->style() != nullptr) {
        widget->style()->unpolish(widget);
        widget->style()->polish(widget);
        widget->update();
    }
}

class AsyncLibrarySearchTask final : public QRunnable {
public:
    using Callback = std::function<void(std::uint64_t,
                                        QString,
                                        double,
                                        std::expected<std::vector<Paper>, std::string>)>;

    AsyncLibrarySearchTask(QPointer<MainWindow> owner,
                           std::filesystem::path db_path,
                           Database::SchemaCaps caps,
                           std::shared_ptr<std::atomic<std::uint64_t>> gen_counter,
                           std::uint64_t gen,
                           std::string query_utf8,
                           Callback on_done)
        : owner_(std::move(owner)),
          db_path_(std::move(db_path)),
          caps_(caps),
          gen_counter_(std::move(gen_counter)),
          gen_(gen),
          query_utf8_(std::move(query_utf8)),
          on_done_(std::move(on_done)) {
        setAutoDelete(true);
    }

    void run() override {
        if (!gen_counter_ || gen_counter_->load(std::memory_order_relaxed) != gen_ ||
            owner_.isNull()) {
            return;
        }

        const auto t0 = std::chrono::steady_clock::now();
        auto search_db = Database::open_readonly_lightweight(db_path_, caps_);
        std::expected<std::vector<Paper>, std::string> res;
        if (!search_db) {
            res = std::unexpected(search_db.error());
        } else if (gen_counter_->load(std::memory_order_relaxed) != gen_) {
            return;
        } else {
            res = search_db->search(query_utf8_, kDefaultLibrarySearchFields);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

        if (gen_counter_->load(std::memory_order_relaxed) != gen_ || owner_.isNull()) {
            return;
        }

        QPointer<MainWindow> target = owner_;
        Callback cb = std::move(on_done_);
        const std::uint64_t done_gen = gen_;
        QString query_qstr =
            QString::fromUtf8(query_utf8_.data(), static_cast<int>(query_utf8_.size()));
        QMetaObject::invokeMethod(
            target,
            [target,
             done_gen,
             q = std::move(query_qstr),
             elapsed_ms,
             out_res = std::move(res),
             done_cb = std::move(cb)]() mutable {
                if (!target.isNull() && done_cb) {
                    done_cb(done_gen, q, elapsed_ms, std::move(out_res));
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<MainWindow> owner_;
    std::filesystem::path db_path_;
    Database::SchemaCaps caps_;
    std::shared_ptr<std::atomic<std::uint64_t>> gen_counter_;
    std::uint64_t gen_ = 0;
    std::string query_utf8_;
    Callback on_done_;
};

class AsyncAiHybridSearchTask final : public QRunnable {
public:
    using Callback = std::function<void(std::uint64_t,
                                        double,
                                        std::expected<AiHybridSearchResult, std::string>)>;

    AsyncAiHybridSearchTask(QPointer<MainWindow> owner,
                            std::filesystem::path db_path,
                            Database::SchemaCaps caps,
                            std::shared_ptr<std::atomic<std::uint64_t>> gen_counter,
                            std::uint64_t gen,
                            AiHybridQuery query,
                            Callback on_done)
        : owner_(std::move(owner)),
          db_path_(std::move(db_path)),
          caps_(caps),
          gen_counter_(std::move(gen_counter)),
          gen_(gen),
          query_(std::move(query)),
          on_done_(std::move(on_done)) {
        setAutoDelete(true);
    }

    void run() override {
        if (!gen_counter_ || gen_counter_->load(std::memory_order_relaxed) != gen_ ||
            owner_.isNull()) {
            return;
        }

        const auto t0 = std::chrono::steady_clock::now();
        auto search_db = Database::open_readonly_lightweight(db_path_, caps_);
        std::expected<AiHybridSearchResult, std::string> res;
        if (!search_db) {
            res = std::unexpected(search_db.error());
        } else if (gen_counter_->load(std::memory_order_relaxed) != gen_) {
            return;
        } else {
            res = search_db->search_hybrid_ai(query_, 100);
        }
        const auto t1 = std::chrono::steady_clock::now();
        const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

        if (gen_counter_->load(std::memory_order_relaxed) != gen_ || owner_.isNull()) {
            return;
        }

        QPointer<MainWindow> target = owner_;
        Callback cb = std::move(on_done_);
        const std::uint64_t done_gen = gen_;
        QMetaObject::invokeMethod(
            target,
            [target,
             done_gen,
             elapsed_ms,
             out_res = std::move(res),
             done_cb = std::move(cb)]() mutable {
                if (!target.isNull() && done_cb) {
                    done_cb(done_gen, elapsed_ms, std::move(out_res));
                }
            },
            Qt::QueuedConnection);
    }

private:
    QPointer<MainWindow> owner_;
    std::filesystem::path db_path_;
    Database::SchemaCaps caps_;
    std::shared_ptr<std::atomic<std::uint64_t>> gen_counter_;
    std::uint64_t gen_ = 0;
    AiHybridQuery query_;
    Callback on_done_;
};

struct SplitAiInput {
    std::string explicit_filter_query;
    QString clean_question;
};

[[nodiscard]] SplitAiInput split_explicit_filters_and_question(const QString& raw_input) {
    const std::string utf8 = raw_input.toUtf8().toStdString();
    const ParsedQuery parsed = parse_search_query(utf8);

    std::vector<FilterChip> chips = parsed.chips;
    std::sort(chips.begin(), chips.end(), [](const FilterChip& a, const FilterChip& b) {
        return a.span_start < b.span_start;
    });

    std::string filters;
    for (const FilterChip& chip : chips) {
        if (chip.span_end <= utf8.size() && chip.span_start < chip.span_end) {
            if (!filters.empty()) {
                filters.push_back(' ');
            }
            filters.append(utf8.substr(chip.span_start, chip.span_end - chip.span_start));
        }
    }

    std::string stripped = utf8;
    std::sort(chips.begin(), chips.end(), [](const FilterChip& a, const FilterChip& b) {
        return a.span_start > b.span_start;
    });
    for (const FilterChip& chip : chips) {
        stripped = remove_query_span(stripped, chip.span_start, chip.span_end);
    }

    return SplitAiInput{
        std::move(filters),
        QString::fromUtf8(stripped.data(), static_cast<int>(stripped.size())).simplified(),
    };
}

[[nodiscard]] std::string build_inferred_filter_query(const AiQueryFilter& filters) {
    std::vector<std::string> parts;
    if (filters.author.has_value() && !filters.author->trimmed().isEmpty()) {
        parts.push_back(
            format_filter_token("author", filters.author->trimmed().toUtf8().toStdString()));
    }
    if (filters.venue.has_value() && !filters.venue->trimmed().isEmpty()) {
        parts.push_back(
            format_filter_token("venue", filters.venue->trimmed().toUtf8().toStdString()));
    }
    if (filters.year_min.has_value() || filters.year_max.has_value()) {
        if (filters.year_min.has_value() && filters.year_max.has_value()) {
            if (*filters.year_min == *filters.year_max) {
                parts.push_back("year:" + std::to_string(*filters.year_min));
            } else {
                parts.push_back("year:" + std::to_string(*filters.year_min) + ".." +
                                std::to_string(*filters.year_max));
            }
        } else if (filters.year_min.has_value()) {
            parts.push_back("year:>=" + std::to_string(*filters.year_min));
        } else {
            parts.push_back("year:<=" + std::to_string(*filters.year_max));
        }
    }

    std::string out;
    for (const std::string& part : parts) {
        if (!out.empty()) {
            out.push_back(' ');
        }
        out.append(part);
    }
    return out;
}

[[nodiscard]] std::vector<std::string> extract_fallback_lexical_terms(const QString& question) {
    static const std::unordered_set<std::string> kStopWords{
        "hey",  "hi",    "hello", "where", "was",   "were",  "that", "this",  "those",
        "the",  "paper", "papers","which", "they",  "them",  "show", "showed","shows",
        "did",  "does",  "about", "with",  "from",  "for",   "into", "using", "what",
        "when", "how",   "who",   "find",  "look",  "there", "their","have",  "has",
        "and",  "or",    "in",    "on",    "of",    "to",    "by",   "is",    "are",
    };

    static const QRegularExpression tok_re(QStringLiteral("[A-Za-z0-9][A-Za-z0-9\\-]{1,}"));
    QRegularExpressionMatchIterator it = tok_re.globalMatch(question);
    std::unordered_set<std::string> seen;
    std::vector<std::string> terms;
    while (it.hasNext()) {
        const QString tok = it.next().captured(0);
        const std::string lower = tok.toLower().toUtf8().toStdString();
        if (lower.size() < 2 || kStopWords.contains(lower)) {
            continue;
        }
        if (seen.insert(lower).second) {
            terms.push_back(tok.toUtf8().toStdString());
            if (terms.size() >= 6) {
                break;
            }
        }
    }
    return terms;
}

struct SynthCandidateRef {
    QString doc_id;
    QString short_label;
};

[[nodiscard]] QString make_short_candidate_label(const Paper& p) {
    QString surname;
    if (!p.authors.isEmpty()) {
        const QString first_author = p.authors.section(QLatin1Char(','), 0, 0).trimmed();
        const qsizetype sp = first_author.lastIndexOf(QLatin1Char(' '));
        surname = (sp >= 0) ? first_author.mid(sp + 1) : first_author;
        if (surname.size() > 18) {
            surname = surname.left(18);
        }
    }
    if (!surname.isEmpty() && p.year.has_value()) {
        return QStringLiteral("%1, %2").arg(surname).arg(*p.year);
    }
    if (!surname.isEmpty()) {
        return surname;
    }
    if (p.year.has_value()) {
        return QString::number(*p.year);
    }
    return (p.title.size() > 28) ? (p.title.left(25) + QStringLiteral("...")) : p.title;
}

[[nodiscard]] QString format_synthesized_answer_html(
    const QString& answer_text,
    const std::vector<SynthCandidateRef>& refs,
    const QColor& link_color) {
    static const QRegularExpression bracket_re(QStringLiteral("\\[(\\d+)\\]"));
    QRegularExpressionMatchIterator it = bracket_re.globalMatch(answer_text);
    const QString color_css = link_color.isValid() ? link_color.name() : QStringLiteral("#4a8fd9");

    QString html;
    qsizetype cursor = 0;
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        if (m.capturedStart(0) > cursor) {
            html.append(answer_text.mid(cursor, m.capturedStart(0) - cursor).toHtmlEscaped());
        }
        bool ok = false;
        const int idx = m.captured(1).toInt(&ok);
        if (ok && idx >= 1 && static_cast<std::size_t>(idx) <= refs.size()) {
            const SynthCandidateRef& ref = refs[static_cast<std::size_t>(idx - 1)];
            html.append(QStringLiteral("<a href=\"mouse-doc:%1\" style=\"color:%2; "
                                       "font-weight:600; text-decoration:underline;\">[%3] "
                                       "%4</a>")
                            .arg(ref.doc_id.toHtmlEscaped(), color_css)
                            .arg(idx)
                            .arg(ref.short_label.toHtmlEscaped()));
        } else {
            html.append(m.captured(0).toHtmlEscaped());
        }
        cursor = m.capturedEnd(0);
    }
    if (cursor < answer_text.size()) {
        html.append(answer_text.mid(cursor).toHtmlEscaped());
    }
    return html;
}

[[nodiscard]] QString standard_search_placeholder() {
    return QStringLiteral(
        "Search documents (e.g. wapenaar, venue:geophysics, year:2020..2025, text:marchenko)  (Ctrl+F)");
}

[[nodiscard]] QString ai_search_placeholder() {
    return QStringLiteral(
        "Ask in plain English (e.g. true amplitude diffraction-stack weights for 3D waz rtm?)  — press Enter");
}

[[nodiscard]] QString format_zoom_badge(int zoom_level) {
    if (zoom_level == 0) {
        return QStringLiteral("Normal");
    }
    if (zoom_level > 0) {
        return QStringLiteral("+%1").arg(zoom_level);
    }
    return QString::number(zoom_level);
}

[[nodiscard]] QString truncate_for_banner(const QString& title) {
    if (title.size() <= 80) {
        return title;
    }
    return title.left(77) + QStringLiteral("...");
}

[[nodiscard]] QString format_author_year_for_banner(const Paper& paper) {
    const QString authors = paper.authors.trimmed();
    const bool has_year = paper.year.has_value() && *paper.year > 0;
    if (!authors.isEmpty()) {
        const QString base = truncate_for_banner(authors);
        return has_year ? QStringLiteral("%1 (%2)").arg(base).arg(*paper.year) : base;
    }
    const QString title = truncate_for_banner(paper.title.trimmed());
    if (!title.isEmpty()) {
        return has_year ? QStringLiteral("%1 (%2)").arg(title).arg(*paper.year) : title;
    }
    return has_year ? QString::number(*paper.year) : paper.id;
}

[[nodiscard]] QString format_tab_title(const QString& title) {
    const QString clean = title.simplified();
    return clean.isEmpty() ? QStringLiteral("PDF") : clean;
}

[[nodiscard]] QString citation_format_label(CitationFormat fmt) {
    switch (fmt) {
        case CitationFormat::BibTeX:
            return QStringLiteral("BibTeX");
        case CitationFormat::Apa:
            return QStringLiteral("APA");
        case CitationFormat::Ieee:
            return QStringLiteral("IEEE");
    }
    return QStringLiteral("BibTeX");
}

}  // namespace

MainWindow::MainWindow(std::filesystem::path db_path,
                       std::filesystem::path settings_path,
                       AppSettings settings,
                       QWidget* parent)
    : QMainWindow(parent),
      db_path_(std::move(db_path)),
      settings_path_(std::move(settings_path)),
      settings_(std::move(settings)),
      search_gen_(std::make_shared<std::atomic<std::uint64_t>>(0)),
      ai_search_gen_(std::make_shared<std::atomic<std::uint64_t>>(0)) {
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowMinMaxButtonsHint |
                   Qt::WindowCloseButtonHint);
    setMouseTracking(true);
    setup_ui();
    setup_menu_bar();
    setup_shortcuts();
    apply_zoom(false);
    restore_layout();
    reload_database();
    restore_open_tabs();
    restoring_layout_ = false;
}

MainWindow::~MainWindow() {
    restoring_layout_ = true;
    if (search_timer_ != nullptr) {
        search_timer_->stop();
    }
    if (search_gen_) {
        search_gen_->fetch_add(1, std::memory_order_relaxed);
    }
    if (ai_search_gen_) {
        ai_search_gen_->fetch_add(1, std::memory_order_relaxed);
    }
    if (gemini_client_ != nullptr) {
        gemini_client_->cancel_all();
    }
    if (search_pool_ != nullptr) {
        search_pool_->clear();
        search_pool_->waitForDone();
    }
    if (layout_save_timer_ != nullptr) {
        layout_save_timer_->stop();
    }
    if (import_activity_ != nullptr) {
        disconnect(import_activity_, nullptr, this, nullptr);
    }
    if (details_widget_ != nullptr) {
        disconnect(details_widget_, nullptr, this, nullptr);
    }
    if (references_widget_ != nullptr) {
        disconnect(references_widget_, nullptr, this, nullptr);
    }
    if (thumbnail_widget_ != nullptr) {
        disconnect(thumbnail_widget_, nullptr, this, nullptr);
    }
    if (workspace_tabs_ != nullptr) {
        disconnect(workspace_tabs_, nullptr, this, nullptr);
        for (int i = workspace_tabs_->pdf_tab_offset(); i < workspace_tabs_->count(); ++i) {
            if (QWidget* w = workspace_tabs_->widget(i)) {
                disconnect(w, nullptr, this, nullptr);
            }
        }
    }
}

void MainWindow::setup_ui() {
    setWindowTitle(QStringLiteral("Mouse"));

    const double app_pt = QApplication::font().pointSizeF();
    base_font_pt_ = (app_pt > 0.0) ? app_pt : 10.0;

    auto* central_host = new QWidget(this);
    auto* root_layout = new QVBoxLayout(central_host);
    root_layout->setContentsMargins(0, 0, 0, 0);
    root_layout->setSpacing(0);
    setCentralWidget(central_host);

    auto* search_row_wrap = new QWidget(central_host);
    auto* search_row = new QHBoxLayout(search_row_wrap);
    search_row->setContentsMargins(12, 6, 12, 4);
    search_row->setSpacing(2);

    search_edit_ = new QLineEdit(search_row_wrap);
    search_edit_->setObjectName(QStringLiteral("searchInput"));
    search_edit_->setClearButtonEnabled(true);
    search_edit_->setPlaceholderText(standard_search_placeholder());
    search_edit_->setToolTip(QStringLiteral(
        "Combine filters freely: author:wapenaar year:2015..2024 venue:geophysics -elastic\n"
        "Boolean & graph: (\"optimal transport\" OR wasserstein) has:tex is:unresolved cites:tarantola\n"
        "AI Search: toggle AI Search (Ctrl+Shift+F), press Shift+Enter, or prefix ? to ask in plain English"));
    search_icon_action_ = search_edit_->addAction(QIcon(), QLineEdit::LeadingPosition);
    search_edit_->installEventFilter(this);
    search_row->addWidget(search_edit_, 1);

    gemini_client_ = new GeminiClient(this);

    ai_search_btn_ = new QToolButton(search_row_wrap);
    ai_search_btn_->setObjectName(QStringLiteral("aiSearchButton"));
    ai_search_btn_->setText(QStringLiteral("AI Search"));
    ai_search_btn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    ai_search_btn_->setIconSize(QSize(13, 13));
    ai_search_btn_->setCheckable(true);
    ai_search_btn_->setAutoRaise(false);
    ai_search_btn_->setFocusPolicy(Qt::NoFocus);
    ai_search_btn_->setToolTip(QStringLiteral(
        "Search with natural language & AI embeddings (Ctrl+Shift+F) — or press Shift+Enter"));
    connect(ai_search_btn_, &QToolButton::clicked, this,
            [this](bool checked) { set_ai_search_mode(checked, true); });
    search_row->addWidget(ai_search_btn_);

    add_filter_btn_ = new QToolButton(search_row_wrap);
    add_filter_btn_->setObjectName(QStringLiteral("addFilterButton"));
    add_filter_btn_->setText(QStringLiteral("Filter"));
    add_filter_btn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    add_filter_btn_->setIconSize(QSize(13, 13));
    add_filter_btn_->setCheckable(true);
    add_filter_btn_->setAutoRaise(false);
    add_filter_btn_->setFocusPolicy(Qt::NoFocus);
    add_filter_btn_->setToolTip(QStringLiteral("Open advanced filters panel"));
    connect(add_filter_btn_, &QToolButton::clicked, this, &MainWindow::toggle_filter_popover);
    search_row->addWidget(add_filter_btn_);

    chip_bar_ = new SearchChipBar(central_host);
    chip_bar_->setContentsMargins(12, 0, 12, 4);
    connect(chip_bar_, &SearchChipBar::remove_chip_requested, this,
            &MainWindow::on_remove_chip_requested);
    connect(chip_bar_, &SearchChipBar::edit_chip_requested, this,
            &MainWindow::on_edit_chip_requested);
    connect(chip_bar_, &SearchChipBar::clear_all_chips_requested, this,
            &MainWindow::on_clear_all_chips_requested);

    completer_popup_ = new SearchCompleterPopup(central_host);
    connect(completer_popup_, &SearchCompleterPopup::suggestion_chosen, this,
            &MainWindow::apply_completion_suggestion);

    filter_popover_ = new SearchFilterPopover(central_host);
    connect(filter_popover_, &SearchFilterPopover::apply_requested, this,
            [this](const QString& new_query) {
                if (completer_popup_ != nullptr) {
                    completer_popup_->hide_popup();
                }
                {
                    const QSignalBlocker blocker(search_edit_);
                    search_edit_->setText(new_query);
                    search_edit_->setCursorPosition(new_query.size());
                }
                update_chip_bar();
                search_timer_->stop();
                refresh_active_search();
            });
    connect(filter_popover_, &SearchFilterPopover::closed, this, [this]() {
        if (add_filter_btn_ != nullptr) {
            add_filter_btn_->setChecked(false);
        }
    });
    if (qApp != nullptr) {
        qApp->installEventFilter(this);
    }

    unresolved_btn_ = new QToolButton(search_row_wrap);
    unresolved_btn_->setText(QStringLiteral("Needs Review"));
    unresolved_btn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    unresolved_btn_->setIconSize(QSize(14, 14));
    unresolved_btn_->setToolTip(
        QStringLiteral("Filter to unresolved and pending documents — press F5 to refresh"));
    unresolved_btn_->setCheckable(true);
    unresolved_btn_->setAutoRaise(false);
    unresolved_btn_->setFocusPolicy(Qt::NoFocus);
    unresolved_btn_->setObjectName(QStringLiteral("unresolvedButton"));
    connect(unresolved_btn_, &QToolButton::toggled, this, [this](bool) {
        focus_table_on_search_done_ = false;
        search_timer_->stop();
        refresh_active_search();
    });
    search_row->addWidget(unresolved_btn_);

    no_pdf_btn_ = new QToolButton(search_row_wrap);
    no_pdf_btn_->setText(QStringLiteral("Needs PDF"));
    no_pdf_btn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    no_pdf_btn_->setIconSize(QSize(14, 14));
    no_pdf_btn_->setToolTip(
        QStringLiteral("Filter to documents without a local PDF/DjVu file (-has:pdf)"));
    no_pdf_btn_->setCheckable(true);
    no_pdf_btn_->setAutoRaise(false);
    no_pdf_btn_->setFocusPolicy(Qt::NoFocus);
    no_pdf_btn_->setObjectName(QStringLiteral("unresolvedButton"));
    connect(no_pdf_btn_, &QToolButton::clicked, this, [this](bool checked) {
        if (search_edit_ == nullptr) {
            return;
        }
        std::string q = search_edit_->text().toUtf8().toStdString();
        const ParsedQuery parsed = parse_search_query(q);
        std::vector<std::pair<std::size_t, std::size_t>> spans;
        auto mark = [&](const QueryNode& n) {
            if (n.kind == QueryNode::Kind::Not && n.children.size() == 1 &&
                n.children.front().kind == QueryNode::Kind::Predicate &&
                n.children.front().predicate.kind == QualifierKind::Has &&
                n.children.front().predicate.value == "pdf") {
                spans.emplace_back(n.span_start, n.span_end);
            }
        };
        if (parsed.root.has_value()) {
            if (parsed.root->kind == QueryNode::Kind::And) {
                for (const QueryNode& c : parsed.root->children) {
                    mark(c);
                }
            } else {
                mark(*parsed.root);
            }
        }
        std::sort(spans.begin(), spans.end(),
                  [](const auto& a, const auto& b) { return a.first > b.first; });
        for (const auto& [s, e] : spans) {
            if (s <= e && e <= q.size()) {
                q.erase(s, e - s);
            }
        }
        QString next = QString::fromStdString(q).simplified();
        if (checked) {
            next = next.isEmpty() ? QStringLiteral("-has:pdf")
                                  : (next + QStringLiteral(" -has:pdf"));
        }
        {
            const QSignalBlocker blocker(search_edit_);
            search_edit_->setText(next);
            search_edit_->setCursorPosition(next.size());
        }
        update_chip_bar();
        search_timer_->stop();
        refresh_active_search();
    });
    search_row->addWidget(no_pdf_btn_);

    unembedded_btn_ = new QToolButton(search_row_wrap);
    unembedded_btn_->setText(QStringLiteral("Needs Embed"));
    unembedded_btn_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    unembedded_btn_->setIconSize(QSize(14, 14));
    unembedded_btn_->setToolTip(
        QStringLiteral("Filter to documents without embeddings — press F5 to refresh"));
    unembedded_btn_->setCheckable(true);
    unembedded_btn_->setAutoRaise(false);
    unembedded_btn_->setFocusPolicy(Qt::NoFocus);
    unembedded_btn_->setObjectName(QStringLiteral("unresolvedButton"));
    connect(unembedded_btn_, &QToolButton::toggled, this, [this](bool) {
        focus_table_on_search_done_ = false;
        search_timer_->stop();
        refresh_active_search();
    });
    search_row->addWidget(unembedded_btn_);

    relation_banner_ = new QFrame(central_host);
    relation_banner_->setObjectName(QStringLiteral("relationBanner"));
    auto* banner_vbox = new QVBoxLayout(relation_banner_);
    banner_vbox->setContentsMargins(12, 6, 8, 6);
    banner_vbox->setSpacing(4);
    auto* banner_layout = new QHBoxLayout();
    banner_layout->setContentsMargins(0, 0, 0, 0);
    banner_layout->setSpacing(8);

    relation_mode_badge_ = new QLabel(relation_banner_);
    relation_mode_badge_->setObjectName(QStringLiteral("relationModeBadge"));
    relation_mode_badge_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    relation_label_ = new QLabel(relation_banner_);
    relation_label_->setObjectName(QStringLiteral("relationBannerLabel"));
    relation_label_->setWordWrap(false);

    relation_clear_btn_ = new QPushButton(QStringLiteral("Clear (Esc)"), relation_banner_);
    relation_clear_btn_->setObjectName(QStringLiteral("ghostButton"));
    relation_clear_btn_->setIconSize(QSize(13, 13));
    relation_clear_btn_->setFocusPolicy(Qt::NoFocus);
    connect(relation_clear_btn_, &QPushButton::clicked, this, &MainWindow::clear_relation_mode);

    banner_layout->addWidget(relation_mode_badge_);
    banner_layout->addWidget(relation_label_, 1);
    banner_layout->addWidget(relation_clear_btn_);

    ai_answer_label_ = new QLabel(relation_banner_);
    ai_answer_label_->setObjectName(QStringLiteral("aiAnswerLabel"));
    ai_answer_label_->setWordWrap(true);
    ai_answer_label_->setTextFormat(Qt::RichText);
    ai_answer_label_->setTextInteractionFlags(Qt::TextBrowserInteraction);
    ai_answer_label_->setOpenExternalLinks(false);
    connect(ai_answer_label_, &QLabel::linkActivated, this, [this](const QString& link) {
        static constexpr QStringView kDocPrefix = u"mouse-doc:";
        if (link == QStringLiteral("mouse-action:api-keys")) {
            open_api_keys_dialog();
            return;
        }
        if (link.startsWith(kDocPrefix)) {
            select_paper_by_id(link.mid(kDocPrefix.size()));
            if (table_view_ != nullptr) {
                table_view_->setFocus();
            }
        }
    });
    ai_answer_label_->hide();

    banner_vbox->addLayout(banner_layout);
    banner_vbox->addWidget(ai_answer_label_);
    relation_banner_->hide();

    workspace_tabs_ = new WorkspaceTabWidget(central_host);
    root_layout->addWidget(search_row_wrap);
    root_layout->addWidget(chip_bar_);
    root_layout->addWidget(relation_banner_);
    root_layout->addWidget(workspace_tabs_, 1);

    library_page_ = new QWidget(workspace_tabs_);
    library_page_->setObjectName(QStringLiteral("libraryPage"));
    auto* layout = new QVBoxLayout(library_page_);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    library_dock_host_ = new QMainWindow(library_page_);
    library_dock_host_->setWindowFlags(Qt::Widget);
    library_dock_host_->setAnimated(false);
    library_dock_host_->setDockNestingEnabled(true);
    library_dock_host_->setObjectName(QStringLiteral("libraryDockHost"));

    model_ = new PaperTableModel(this);

    table_view_ = new QTableView(library_dock_host_);
    table_view_->setModel(model_);
    table_view_->setItemDelegate(new PaperItemDelegate(table_view_));
    table_view_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_view_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table_view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_view_->setAlternatingRowColors(false);
    table_view_->setShowGrid(false);
    table_view_->setWordWrap(false);
    table_view_->setTextElideMode(Qt::ElideRight);
    table_view_->setSortingEnabled(true);
    table_view_->setContextMenuPolicy(Qt::CustomContextMenu);
    table_view_->verticalHeader()->setVisible(false);
    table_view_->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    table_view_->verticalHeader()->setDefaultSectionSize(
        ThemeManager::instance().tokens().table_row_height);
    if (table_view_->viewport() != nullptr) {
        table_view_->viewport()->setAttribute(Qt::WA_Hover, true);
        table_view_->viewport()->installEventFilter(this);
    }
    table_view_->installEventFilter(this);

    auto* header = table_view_->horizontalHeader();
    header->setSectionResizeMode(PaperTableModel::ColSimilarity, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColYear, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColAuthors, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColTitle, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColVenue, QHeaderView::Interactive);
    header->setSectionResizeMode(PaperTableModel::ColAdded, QHeaderView::Interactive);
    header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    header->setStretchLastSection(true);
    header->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(header, &QHeaderView::customContextMenuRequested, this,
            &MainWindow::show_header_context_menu);
    table_view_->setColumnWidth(PaperTableModel::ColSimilarity, 108);
    table_view_->setColumnHidden(PaperTableModel::ColSimilarity, true);
    table_view_->setItemDelegateForColumn(PaperTableModel::ColSimilarity,
                                          new SimilarityDelegate(table_view_));
    table_view_->setColumnWidth(PaperTableModel::ColYear, 72);
    table_view_->setColumnWidth(PaperTableModel::ColAuthors, 180);
    table_view_->setColumnWidth(PaperTableModel::ColTitle, 440);
    table_view_->setColumnWidth(PaperTableModel::ColVenue, 140);
    table_view_->setColumnWidth(PaperTableModel::ColAdded, 136);
    header->setSortIndicator(PaperTableModel::ColAdded, Qt::DescendingOrder);
    header->setSortIndicatorShown(true);

    library_dock_host_->setCentralWidget(table_view_);

    inspector_dock_ = new QDockWidget(QStringLiteral("Inspector"), library_dock_host_);
    inspector_dock_->setObjectName(QStringLiteral("libraryInspectorDock"));
    inspector_dock_->setAllowedAreas(Qt::AllDockWidgetAreas);
    inspector_dock_->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);

    inspector_tabs_ = new QTabWidget(inspector_dock_);
    inspector_tabs_->setObjectName(QStringLiteral("inspectorTabs"));
    details_widget_ = new PaperDetailsWidget(inspector_tabs_);
    details_widget_->set_doi_resolver(settings_.doi_resolver);
    references_widget_ = new PaperReferencesWidget(inspector_tabs_);
    references_widget_->set_database_path(db_path_);
    references_widget_->set_doi_resolver(settings_.doi_resolver);
    references_widget_->set_resolve_non_pdf_on_double_click(
        settings_.resolve_non_pdf_on_double_click);
    inspector_tabs_->addTab(details_widget_, QStringLiteral("Details"));
    inspector_tabs_->addTab(references_widget_, QStringLiteral("References"));
    inspector_dock_->setWidget(inspector_tabs_);

    thumbnail_dock_ = new QDockWidget(QStringLiteral("Preview"), library_dock_host_);
    thumbnail_dock_->setObjectName(QStringLiteral("libraryPreviewDock"));
    thumbnail_dock_->setAllowedAreas(Qt::AllDockWidgetAreas);
    thumbnail_dock_->setFeatures(QDockWidget::DockWidgetMovable | QDockWidget::DockWidgetFloatable);

    thumbnail_widget_ = new PdfThumbnailWidget(thumbnail_dock_);
    connect(thumbnail_widget_, &PdfThumbnailWidget::file_activated, this,
            [this](const QString& doc_id, const QString& path, const QString& role) {
                QString title = doc_id;
                if (db_) {
                    auto res = db_->get_paper_details(doc_id.toUtf8().toStdString());
                    if (res && res->has_value()) {
                        title = (*res)->title;
                    }
                }
                // Distinct tab id per file so each version opens in its own in-app tab.
                create_or_focus_pdf_tab(doc_id + QStringLiteral("::") + role + QStringLiteral("::") +
                                            QFileInfo(path).fileName(),
                                        title + QStringLiteral(" [") + role + QLatin1Char(']'),
                                        path, true);
            });
    thumbnail_dock_->setWidget(thumbnail_widget_);

    library_dock_host_->addDockWidget(Qt::RightDockWidgetArea, inspector_dock_);
    library_dock_host_->splitDockWidget(inspector_dock_, thumbnail_dock_, Qt::Vertical);
    library_dock_host_->resizeDocks({inspector_dock_, thumbnail_dock_}, {370, 360}, Qt::Vertical);
    library_dock_host_->resizeDocks({inspector_dock_}, {410}, Qt::Horizontal);
    library_dock_host_->setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);
    library_dock_host_->setCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);

    layout->addWidget(library_dock_host_, 1);

    setAcceptDrops(true);
    import_reload_timer_ = new QTimer(this);
    import_reload_timer_->setSingleShot(true);
    import_reload_timer_->setInterval(350);
    connect(import_reload_timer_, &QTimer::timeout, this, &MainWindow::reload_database);

    import_activity_dock_ = new QDockWidget(QStringLiteral("Import Activity"), library_dock_host_);
    import_activity_dock_->setObjectName(QStringLiteral("importActivityDock"));
    import_activity_dock_->setAllowedAreas(Qt::AllDockWidgetAreas);
    import_activity_dock_->setFeatures(QDockWidget::DockWidgetMovable |
                                       QDockWidget::DockWidgetFloatable |
                                       QDockWidget::DockWidgetClosable);
    import_activity_ = new ImportActivityWidget(db_path_, import_activity_dock_);
    import_activity_dock_->setWidget(import_activity_);
    library_dock_host_->addDockWidget(Qt::BottomDockWidgetArea, import_activity_dock_);
    import_activity_dock_->setVisible(false);
    connect(import_activity_, &ImportActivityWidget::drawer_visibility_requested, this,
            [this](bool visible) {
                if (import_activity_dock_ != nullptr) {
                    import_activity_dock_->setVisible(visible);
                    if (visible) {
                        import_activity_dock_->raise();
                    }
                }
            });
    statusBar()->addPermanentWidget(import_activity_->status_pill());
    connect(import_activity_, &ImportActivityWidget::library_changed, this, [this]() {
        if (import_reload_timer_ != nullptr) {
            import_reload_timer_->start();
        }
    });
    connect(import_activity_, &ImportActivityWidget::status_message, this,
            [this](const QString& msg) { statusBar()->showMessage(msg, 5000); });
    connect(import_activity_, &ImportActivityWidget::reveal_document_requested, this,
            [this](const QString& doc_id) {
                workspace_tabs_->setCurrentIndex(0);
                select_paper_by_id(doc_id);
                if (table_view_ != nullptr) {
                    table_view_->setFocus();
                }
            });
    // Quietly sweep Inbox shortly after launch so files dropped while closed are picked up,
    // and resume any interrupted enrichment if auto_enrich is enabled.
    QTimer::singleShot(1500, this, [this]() {
        if (import_activity_ != nullptr) {
            import_activity_->sync_inbox(/*quiet=*/true);
            import_activity_->resume_pending_if_enabled();
        }
    });

    const bool is_dev_build =
#ifdef Q_OS_WIN
        false;
#else
        qEnvironmentVariableIsEmpty("APPIMAGE") &&
        QCoreApplication::applicationFilePath().contains(QStringLiteral("/build/"));
#endif

    update_pill_ = new QToolButton(this);
    update_pill_->setObjectName(QStringLiteral("unresolvedButton"));
    update_pill_->setAutoRaise(false);
    update_pill_->setFocusPolicy(Qt::NoFocus);
    update_pill_->hide();
    connect(update_pill_, &QToolButton::clicked, this, [this, is_dev_build]() {
        if (!pending_update_.has_value() || update_checker_ == nullptr || is_dev_build) {
            return;
        }
        update_pill_->setEnabled(false);
        update_pill_->setText(QStringLiteral("Downloading…"));
        if (update_act_ != nullptr) {
            update_act_->setEnabled(false);
            update_act_->setText(QStringLiteral("Downloading Update…"));
        }
#ifdef Q_OS_WIN
        update_checker_->download_and_install_windows(*pending_update_);
#else
        update_checker_->download_and_install_linux(*pending_update_);
#endif
    });
    statusBar()->addPermanentWidget(update_pill_);

    update_checker_ = new UpdateChecker(this);
    connect(update_checker_, &UpdateChecker::update_available, this,
            [this, is_dev_build](const UpdateInfo& info) {
                pending_update_ = info;
                if (update_pill_ != nullptr) {
                    update_pill_->setText(QStringLiteral("Restart to Update"));
                    update_pill_->setEnabled(!is_dev_build);
                    update_pill_->setToolTip(
                        is_dev_build
                            ? QStringLiteral("Mouse %1 is available (you have %2) — self-update is "
                                             "disabled in dev builds")
                                  .arg(info.tag_name, QCoreApplication::applicationVersion())
                            : QStringLiteral("Mouse %1 is available (you have %2) — click to "
                                             "install and restart")
                                  .arg(info.tag_name, QCoreApplication::applicationVersion()));
                    update_pill_->show();
                }
                if (update_act_ != nullptr) {
                    update_act_->setText(
                        is_dev_build
                            ? QStringLiteral("Restart to Update (disabled in dev)")
                            : QStringLiteral("Restart to Update (%1)").arg(info.tag_name));
                    update_act_->setEnabled(!is_dev_build);
                }
                statusBar()->showMessage(
                    is_dev_build
                        ? QStringLiteral("Update available: Mouse %1 (disabled in dev build).")
                              .arg(info.tag_name)
                        : QStringLiteral("Update available: Mouse %1 — click \"Restart to Update\" "
                                         "when ready.")
                              .arg(info.tag_name),
                    8000);
            });
    connect(update_checker_, &UpdateChecker::no_update_available, this,
            [this](const QString& cur) {
                statusBar()->showMessage(
                    QStringLiteral("Mouse %1 is the latest version.").arg(cur), 5000);
            });
    connect(update_checker_, &UpdateChecker::check_failed, this, [this](const QString& err) {
        statusBar()->showMessage(QStringLiteral("Update check failed: %1").arg(err), 5000);
    });
    connect(update_checker_, &UpdateChecker::install_status, this,
            [this](const QString& msg) { statusBar()->showMessage(msg, 10000); });
    connect(update_checker_, &UpdateChecker::install_failed, this, [this](const QString& err) {
        if (update_pill_ != nullptr && pending_update_.has_value()) {
            update_pill_->setEnabled(true);
            update_pill_->setText(QStringLiteral("Restart to Update"));
        }
        if (update_act_ != nullptr && pending_update_.has_value()) {
            update_act_->setEnabled(true);
            update_act_->setText(
                QStringLiteral("Restart to Update (%1)").arg(pending_update_->tag_name));
        }
        statusBar()->showMessage(QStringLiteral("Update failed: %1").arg(err), 8000);
    });
    connect(update_checker_, &UpdateChecker::ready_to_restart, qApp, &QCoreApplication::quit);
    if (!is_dev_build) {
        QTimer::singleShot(4000, this, [this]() {
            if (update_checker_ != nullptr) {
                update_checker_->check_for_updates(/*manual=*/false);
            }
        });
    }

    workspace_tabs_->set_library_page(library_page_, QStringLiteral("Library"));
    map_tab_ = new TopicMapTab(db_path_, workspace_tabs_);
    workspace_tabs_->set_map_page(map_tab_, QStringLiteral("Map"));
    connect(map_tab_, &TopicMapTab::paper_open_requested, this,
            [this](const QString& doc_id) { open_paper_by_id_in_tab(doc_id); });
    connect(map_tab_, &TopicMapTab::paper_reveal_in_library_requested, this,
            &MainWindow::select_paper_by_id);
    connect(map_tab_, &TopicMapTab::dock_layout_changed, this,
            [this]() { schedule_layout_save(); });
    connect(map_tab_, &TopicMapTab::clear_library_filter_requested, this, [this]() {
        if (search_edit_ != nullptr) {
            const QSignalBlocker blocker(search_edit_);
            search_edit_->clear();
        }
        if (unresolved_btn_ != nullptr) {
            const QSignalBlocker blocker(unresolved_btn_);
            unresolved_btn_->setChecked(false);
        }
        if (unembedded_btn_ != nullptr) {
            const QSignalBlocker blocker(unembedded_btn_);
            unembedded_btn_->setChecked(false);
        }
        clear_relation_mode();
    });

    connect(workspace_tabs_, &WorkspaceTabWidget::tabCloseRequested, this, &MainWindow::close_tab);
    connect(workspace_tabs_, &WorkspaceTabWidget::tabMoved, this,
            [this](int /*from*/, int /*to*/) { schedule_layout_save(); });
    if (QTabBar* pdf_bar = workspace_tabs_->pdf_tab_bar()) {
        pdf_bar->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(pdf_bar, &QTabBar::customContextMenuRequested, this, [this, pdf_bar](const QPoint& pos) {
            const int pdf_idx = pdf_bar->tabAt(pos);
            if (pdf_idx < 0) {
                return;
            }
            const int ws_idx = pdf_idx + workspace_tabs_->pdf_tab_offset();
            const QPointer<PdfViewerTab> pdf_tab(
                qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(ws_idx)));
            if (pdf_tab.isNull()) {
                return;
            }
            QString base_id = pdf_tab->doc_id();
            const qsizetype sep = base_id.indexOf(QStringLiteral("::"));
            if (sep >= 0) {
                base_id = base_id.left(sep);
            }

            QMenu menu(this);
            QAction* reveal_lib_act = menu.addAction(QStringLiteral("Reveal in Library"));
            QAction* show_map_act = menu.addAction(QStringLiteral("Show on Topic Map"));
            QAction* family_act = menu.addAction(QStringLiteral("Family Tree"));
            menu.addSeparator();
            QAction* close_act = menu.addAction(QStringLiteral("Close Tab"));
            QAction* close_others_act = nullptr;
            if (pdf_bar->count() > 1) {
                close_others_act = menu.addAction(QStringLiteral("Close Other Tabs"));
            }

            QAction* chosen = menu.exec(pdf_bar->mapToGlobal(pos));
            if (chosen == nullptr) {
                return;
            }
            if (chosen == reveal_lib_act) {
                workspace_tabs_->setCurrentIndex(0);
                select_paper_by_id(base_id);
            } else if (chosen == show_map_act) {
                show_on_topic_map(base_id);
            } else if (chosen == family_act) {
                open_family_tree(base_id);
            } else if (chosen == close_act) {
                if (!pdf_tab.isNull()) {
                    const int cur_idx = workspace_tabs_->indexOf(pdf_tab.data());
                    if (cur_idx >= 0) {
                        close_tab(cur_idx);
                    }
                }
            } else if (chosen == close_others_act) {
                const int keep_idx = pdf_tab.isNull() ? -1 : workspace_tabs_->indexOf(pdf_tab.data());
                const int offset = workspace_tabs_->pdf_tab_offset();
                for (int i = workspace_tabs_->count() - 1; i >= offset; --i) {
                    if (i != keep_idx) {
                        close_tab(i);
                    }
                }
            }
        });
    }
    connect(workspace_tabs_, &WorkspaceTabWidget::currentChanged, this, [this](int idx) {
        if (map_tab_ != nullptr && workspace_tabs_->widget(idx) == map_tab_) {
            map_tab_->ensure_loaded();
        } else if (library_page_ != nullptr && workspace_tabs_->widget(idx) == library_page_ &&
                   pending_initial_scroll_y_.has_value() && !initial_scroll_restore_scheduled_) {
            initial_scroll_restore_scheduled_ = true;
            QTimer::singleShot(0, this, [this]() {
                initial_scroll_restore_scheduled_ = false;
                if (!pending_initial_scroll_y_.has_value() || table_view_ == nullptr ||
                    !table_view_->isVisible()) {
                    return;
                }
                const int target_y = *pending_initial_scroll_y_;
                pending_initial_scroll_y_.reset();
                if (QScrollBar* vbar = table_view_->verticalScrollBar();
                    vbar != nullptr && model_ != nullptr && model_->rowCount() > 0) {
                    vbar->setValue(std::clamp(target_y, vbar->minimum(), vbar->maximum()));
                }
                if (QScrollBar* hbar = table_view_->horizontalScrollBar();
                    hbar != nullptr && settings_.library_state.scroll_x.has_value()) {
                    hbar->setValue(std::clamp(*settings_.library_state.scroll_x,
                                              hbar->minimum(), hbar->maximum()));
                }
            });
        }
        schedule_layout_save();
    });

    // Precompute the topic map in the background as soon as the event loop starts.
    if (map_tab_ != nullptr) {
        QTimer::singleShot(0, map_tab_, &TopicMapTab::ensure_loaded);
    }

    connect(&ThemeManager::instance(), &ThemeManager::theme_changed, this, [this]() {
        refresh_theme_icons();
        apply_zoom(false);
        if (table_view_ != nullptr && table_view_->viewport() != nullptr) {
            table_view_->viewport()->update();
        }
    });
    refresh_theme_icons();

    search_pool_ = new QThreadPool(this);
    search_pool_->setMaxThreadCount(1);

    search_timer_ = new QTimer(this);
    search_timer_->setSingleShot(true);
    search_timer_->setInterval(180);

    layout_save_timer_ = new QTimer(this);
    layout_save_timer_->setSingleShot(true);
    layout_save_timer_->setInterval(400);
    connect(layout_save_timer_, &QTimer::timeout, this, [this]() {
        capture_layout_into_settings();
        persist_settings();
    });

    connect(header, &QHeaderView::sectionResized, this,
            [this](int logical_index, int, int) {
                if (!fitting_columns_ && logical_index != PaperTableModel::ColSimilarity) {
                    schedule_layout_save();
                }
            });
    connect(header, &QHeaderView::sortIndicatorChanged, this,
            [this](int, Qt::SortOrder) { schedule_layout_save(); });
    if (QScrollBar* vbar = table_view_->verticalScrollBar()) {
        connect(vbar, &QScrollBar::valueChanged, this,
                [this](int) {
                    if (!restoring_layout_ && !pending_initial_scroll_y_.has_value()) {
                        schedule_layout_save();
                    }
                });
    }
    if (QScrollBar* hbar = table_view_->horizontalScrollBar()) {
        connect(hbar, &QScrollBar::valueChanged, this,
                [this](int) {
                    if (!restoring_layout_ && !pending_initial_scroll_y_.has_value()) {
                        schedule_layout_save();
                    }
                });
    }
    if (inspector_tabs_ != nullptr) {
        connect(inspector_tabs_, &QTabWidget::currentChanged, this,
                [this](int) { schedule_layout_save(); });
    }
    if (QItemSelectionModel* sel_model = table_view_->selectionModel()) {
        connect(sel_model, &QItemSelectionModel::selectionChanged, this,
                [this](const QItemSelection&, const QItemSelection&) {
                    schedule_layout_save();
                });
    }
    connect(inspector_dock_, &QDockWidget::dockLocationChanged, this,
            [this](Qt::DockWidgetArea) { schedule_layout_save(); });
    connect(inspector_dock_, &QDockWidget::topLevelChanged, this,
            [this](bool) { schedule_layout_save(); });
    connect(thumbnail_dock_, &QDockWidget::dockLocationChanged, this,
            [this](Qt::DockWidgetArea) { schedule_layout_save(); });
    connect(thumbnail_dock_, &QDockWidget::topLevelChanged, this,
            [this](bool) { schedule_layout_save(); });

    connect(search_edit_, &QLineEdit::textEdited, this, [this](const QString& text) {
        focus_table_on_search_done_ = false;
        const QString trimmed = text.trimmed();
        const std::string query_utf8 = trimmed.toUtf8().toStdString();
        const ParsedQuery parsed = parse_search_query(query_utf8);
        if (chip_bar_ != nullptr) {
            chip_bar_->set_state(parsed.chips, parsed.warnings);
        }

        if (ai_search_mode_) {
            search_timer_->stop();
            const std::size_t cursor_bytes = static_cast<std::size_t>(
                text.left(search_edit_->cursorPosition()).toUtf8().size());
            const CompletionContext ctx =
                analyze_completion_context(text.toUtf8().toStdString(), cursor_bytes, false);
            if (ctx.mode == CompletionContext::Mode::QualifierValue) {
                trigger_autocomplete(false);
            } else if (completer_popup_ != nullptr) {
                completer_popup_->hide_popup();
            }
            if (trimmed.isEmpty() && relation_mode_ == RelationMode::AiSearch) {
                clear_relation_mode();
            }
            return;
        }

        if (relation_mode_ != RelationMode::None) {
            reset_relation_banner();
        }
        trigger_autocomplete(false);

        search_timer_->setInterval(parsed.uses_text_or_abstract ? 350 : 180);
        search_timer_->start();
    });
    connect(search_edit_, &QLineEdit::cursorPositionChanged, this, [this](int, int) {
        if (completer_popup_ != nullptr && completer_popup_->isVisible()) {
            trigger_autocomplete(false);
        }
    });
    connect(search_timer_, &QTimer::timeout, this, [this]() { run_query(false); });
    connect(search_edit_, &QLineEdit::returnPressed, this, [this]() {
        search_timer_->stop();
        const QString trimmed = search_edit_->text().trimmed();
        if (ai_search_mode_) {
            run_ai_search();
            return;
        }
        if (trimmed.startsWith(QLatin1Char('?')) && trimmed.mid(1).trimmed().size() > 0) {
            const QString stripped = trimmed.mid(1).trimmed();
            {
                const QSignalBlocker blocker(search_edit_);
                search_edit_->setText(stripped);
                search_edit_->setCursorPosition(stripped.size());
            }
            update_chip_bar();
            set_ai_search_mode(true, false);
            run_ai_search();
            return;
        }
        if (relation_mode_ != RelationMode::None) {
            reset_relation_banner();
        }
        focus_table_on_search_done_ = true;
        run_query(false);
    });
    connect(table_view_, &QTableView::clicked, this, [this](const QModelIndex& idx) {
        if (const Paper* paper = model_->paper_at(idx.row())) {
            record_paper_navigation(paper->id);
        }
    });
    connect(table_view_, &QTableView::doubleClicked, this,
            [this](const QModelIndex& idx) { open_paper_row(idx.row()); });
    connect(table_view_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex& current, const QModelIndex&) {
                if (current.isValid()) {
                    if (const Paper* paper = model_->paper_at(current.row())) {
                        record_paper_navigation(paper->id);
                    }
                }
                update_inspector_for_row(current.isValid() ? current.row() : -1);
                update_merge_action_state();
            });
    connect(table_view_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this](const QItemSelection&, const QItemSelection&) {
                update_merge_action_state();
            });
    connect(details_widget_, &PaperDetailsWidget::find_similar_requested, this,
            [this]() { show_similar_for_row(selected_row()); });
    connect(details_widget_, &PaperDetailsWidget::find_references_requested, this,
            [this]() { show_references_for_row(selected_row()); });
    connect(details_widget_, &PaperDetailsWidget::find_cited_by_requested, this,
            [this]() { show_cited_by_for_row(selected_row()); });
    connect(details_widget_, &PaperDetailsWidget::find_coupling_requested, this,
            [this]() { show_bibliographic_coupling_for_row(selected_row()); });
    connect(details_widget_, &PaperDetailsWidget::author_clicked, this,
            &MainWindow::filter_by_author);
    connect(details_widget_, &PaperDetailsWidget::keyword_clicked, this,
            &MainWindow::filter_by_keyword);
    connect(details_widget_, &PaperDetailsWidget::snippet_clicked, this,
            [this](const TextSnippet& snip) {
                if (const auto& d = details_widget_->current_details()) {
                    open_paper_by_id_in_tab(
                        d->id, snip.search_term, snip.occurrence_index, snip.context_plain);
                }
            });
    connect(details_widget_, &PaperDetailsWidget::copy_citation_requested, this,
            &MainWindow::copy_citation_for_current);
    connect(details_widget_, &PaperDetailsWidget::crossref_search_requested, this,
            [this](const QString& candidate_doi) {
                edit_metadata_lookup_for_row(
                    selected_row(), DoiCrossRefDialog::LookupMode::Doi, candidate_doi, true);
            });
    connect(details_widget_, &PaperDetailsWidget::arxiv_search_requested, this,
            [this](const QString& candidate_arxiv_id) {
                edit_metadata_lookup_for_row(
                    selected_row(), DoiCrossRefDialog::LookupMode::Arxiv, candidate_arxiv_id, true);
            });
    connect(details_widget_, &PaperDetailsWidget::isbn_search_requested, this,
            [this](const QString& candidate_isbn) {
                edit_metadata_lookup_for_row(
                    selected_row(), DoiCrossRefDialog::LookupMode::Isbn, candidate_isbn, true);
            });
    connect(details_widget_, &PaperDetailsWidget::metadata_save_requested, this,
            [this](const QString& doc_id, const EditablePaperMetadata& metadata) {
                const auto res = Database::update_document_metadata(
                    db_path_, doc_id.toUtf8().toStdString(), metadata);
                if (!res) {
                    statusBar()->showMessage(
                        QStringLiteral("Failed to save metadata: %1")
                            .arg(QString::fromStdString(res.error())),
                        5000);
                    return;
                }
                const QString renamed_to = rename_document_to_canonical(
                    doc_id, /*only_if_managed=*/true, /*show_dialogs=*/false);
                last_inspected_key_.clear();
                reload_database();
                select_paper_by_id(doc_id);
                if (!renamed_to.isEmpty()) {
                    statusBar()->showMessage(
                        QStringLiteral("Saved metadata changes & renamed to %1").arg(renamed_to),
                        4000);
                } else {
                    statusBar()->showMessage(QStringLiteral("Saved metadata changes"), 3000);
                }
            });
    connect(details_widget_, &PaperDetailsWidget::family_tree_requested, this,
            &MainWindow::open_family_tree);
    connect(details_widget_, &PaperDetailsWidget::mark_resolved_requested, this,
            [this](const QString& doc_id) {
                mark_documents_resolved({doc_id.toUtf8().toStdString()}, doc_id);
            });
    connect(details_widget_, &PaperDetailsWidget::status_message, this,
            [this](const QString& msg) { statusBar()->showMessage(msg, 2500); });

    connect(references_widget_, &PaperReferencesWidget::select_paper_requested, this,
            [this](const QString& doc_id) {
                select_paper_by_id(doc_id);
                if (inspector_tabs_ != nullptr) {
                    inspector_tabs_->setCurrentIndex(0);
                }
            });
    connect(references_widget_, &PaperReferencesWidget::open_paper_in_tab_requested, this,
            [this](const QString& doc_id) { open_paper_by_id_in_tab(doc_id); });
    connect(references_widget_, &PaperReferencesWidget::open_paper_external_requested, this,
            &MainWindow::open_paper_by_id_external);
    connect(references_widget_, &PaperReferencesWidget::search_title_requested, this,
            &MainWindow::filter_by_title);
    connect(references_widget_, &PaperReferencesWidget::status_message, this,
            [this](const QString& msg) { statusBar()->showMessage(msg, 2500); });

    connect(table_view_, &QTableView::customContextMenuRequested, this,
            &MainWindow::show_context_menu);
    connect(header, &QHeaderView::sectionClicked, this,
            [this, header](int) {
                header->setSortIndicatorShown(true);
                schedule_layout_save();
            });

    search_edit_->setFocus();
}

void MainWindow::setup_menu_bar() {
    file_menu_ = menuBar()->addMenu(QStringLiteral("&File"));

    QAction* open_file_act = file_menu_->addAction(QStringLiteral("Open File..."));
    open_file_act->setShortcut(QKeySequence(QStringLiteral("Ctrl+O")));
    open_file_act->setToolTip(
        QStringLiteral("Open a PDF/DjVu directly without copying it into your library (auto-reloads on save)"));
    connect(open_file_act, &QAction::triggered, this, &MainWindow::open_file_dialog);

    file_menu_->addSeparator();

    QAction* import_pdfs_act = file_menu_->addAction(QStringLiteral("Import File(s)..."));
    import_pdfs_act->setToolTip(QStringLiteral("Copy selected PDF/DjVu files into your library"));
    connect(import_pdfs_act, &QAction::triggered, this, &MainWindow::import_pdfs_dialog);

    QAction* import_folder_act = file_menu_->addAction(QStringLiteral("Import Folder..."));
    import_folder_act->setToolTip(QStringLiteral("Copy PDF/DjVu files from a folder into your library"));
    connect(import_folder_act, &QAction::triggered, this, &MainWindow::import_folder_dialog);

    QAction* import_bibtex_act = file_menu_->addAction(QStringLiteral("Import from BibTeX..."));
    import_bibtex_act->setToolTip(
        QStringLiteral("Import entries from a BibTeX (.bib) file"));
    connect(import_bibtex_act, &QAction::triggered, this, &MainWindow::import_bibtex_dialog);

    QAction* add_id_act = file_menu_->addAction(QStringLiteral("Add by DOI / arXiv / ISBN..."));
    add_id_act->setToolTip(
        QStringLiteral("Add by DOI/ISBN (metadata-only) or arXiv ID/URL (downloads PDF + .tex)"));
    connect(add_id_act, &QAction::triggered, this, &MainWindow::add_by_identifier_dialog);

    QAction* sync_inbox_act = file_menu_->addAction(QStringLiteral("Sync Inbox Now"));
    sync_inbox_act->setToolTip(QStringLiteral("Move and rename new documents waiting in your Inbox folder"));
    connect(sync_inbox_act, &QAction::triggered, this, &MainWindow::sync_inbox);

    file_menu_->addSeparator();

    QAction* quit_act = file_menu_->addAction(QStringLiteral("Quit"));
    quit_act->setShortcut(QKeySequence(QStringLiteral("Ctrl+Q")));
    connect(quit_act, &QAction::triggered, this, &QWidget::close);

    library_menu_ = menuBar()->addMenu(QStringLiteral("&Library"));

    QAction* import_activity_act = library_menu_->addAction(QStringLiteral("Show Import Activity"));
    import_activity_act->setToolTip(
        QStringLiteral("Open the Import Activity drawer to view progress, enrich, or embed documents"));
    connect(import_activity_act, &QAction::triggered, this, [this]() {
        workspace_tabs_->setCurrentIndex(0);
        if (import_activity_ != nullptr) {
            import_activity_->show_drawer();
        }
    });

    library_menu_->addSeparator();

    QAction* enrich_pending_act = library_menu_->addAction(QStringLiteral("Enrich Pending Documents"));
    enrich_pending_act->setToolTip(
        QStringLiteral("Run online metadata + reference enrichment on pending documents"));
    connect(enrich_pending_act, &QAction::triggered, this, [this]() {
        workspace_tabs_->setCurrentIndex(0);
        if (import_activity_ != nullptr) {
            import_activity_->enrich_pending(false);
        }
    });

    QAction* embed_pending_act = library_menu_->addAction(QStringLiteral("Embed Pending Documents"));
    embed_pending_act->setToolTip(
        QStringLiteral("Generate embeddings for unembedded documents (uses paid API)"));
    connect(embed_pending_act, &QAction::triggered, this, [this]() {
        workspace_tabs_->setCurrentIndex(0);
        if (import_activity_ != nullptr) {
            import_activity_->embed_pending(false);
        }
    });

    connect(library_menu_, &QMenu::aboutToShow, this,
            [this, enrich_pending_act, embed_pending_act]() {
                if (import_activity_ != nullptr) {
                    enrich_pending_act->setEnabled(import_activity_->pending_enrich_count() > 0);
                    embed_pending_act->setEnabled(import_activity_->pending_embed_count() > 0 &&
                                                  import_activity_->has_embedding_key());
                }
            });

    QAction* re_enrich_all_act = library_menu_->addAction(QStringLiteral("Re-Enrich All Documents..."));
    re_enrich_all_act->setToolTip(
        QStringLiteral("Force re-enrichment of all documents (including already enriched)"));
    connect(re_enrich_all_act, &QAction::triggered, this, [this]() {
        if (import_activity_ == nullptr) {
            return;
        }
        const auto choice = QMessageBox::question(
            this, QStringLiteral("Re-Enrich All Documents"),
            QStringLiteral("Re-run online metadata and reference enrichment on all documents in the "
                           "library, including ones already enriched?"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (choice == QMessageBox::Yes) {
            workspace_tabs_->setCurrentIndex(0);
            import_activity_->enrich_pending(true);
        }
    });

    QAction* re_embed_all_act = library_menu_->addAction(QStringLiteral("Re-Embed All Documents..."));
    re_embed_all_act->setToolTip(
        QStringLiteral("Force regenerating embeddings for all documents (uses paid API)"));
    connect(re_embed_all_act, &QAction::triggered, this, [this]() {
        if (import_activity_ == nullptr) {
            return;
        }
        const auto choice = QMessageBox::question(
            this, QStringLiteral("Re-Embed All Documents"),
            QStringLiteral("Regenerate embeddings for all documents in the library?\n\n"
                           "This calls your configured embedding API and incurs usage charges."),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (choice == QMessageBox::Yes) {
            workspace_tabs_->setCurrentIndex(0);
            import_activity_->embed_pending(true);
        }
    });

    library_menu_->addSeparator();

    QAction* edit_doi_act =
        library_menu_->addAction(QStringLiteral("Lookup Metadata (DOI / arXiv)..."));
    connect(edit_doi_act, &QAction::triggered, this,
            [this]() { edit_doi_for_row(selected_row()); });

    QAction* copy_bib_act = library_menu_->addAction(QStringLiteral("Copy BibTeX Citation"));
    copy_bib_act->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+C")));
    connect(copy_bib_act, &QAction::triggered, this,
            [this]() { copy_citation_for_current(CitationFormat::BibTeX); });

    merge_menu_act_ = library_menu_->addAction(QStringLiteral("Merge Selected Documents..."));
    merge_menu_act_->setEnabled(false);
    connect(merge_menu_act_, &QAction::triggered, this, &MainWindow::merge_selected_papers);

    delete_menu_act_ = library_menu_->addAction(QStringLiteral("Remove Selected from Database..."));
    delete_menu_act_->setEnabled(false);
    connect(delete_menu_act_, &QAction::triggered, this, &MainWindow::delete_selected_papers);

    library_menu_->addSeparator();

    QAction* reload_act = library_menu_->addAction(QStringLiteral("Reload Database"));
    reload_act->setShortcuts(
        {QKeySequence(QStringLiteral("Ctrl+R")), QKeySequence(Qt::Key_F5)});
    connect(reload_act, &QAction::triggered, this, [this]() {
        if (workspace_tabs_ != nullptr) {
            if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
                pdf_tab->reload_document(true);
                return;
            }
        }
        reload_database();
    });

    settings_menu_ = menuBar()->addMenu(QStringLiteral("&Settings"));

    QAction* prefs_act = settings_menu_->addAction(QStringLiteral("Preferences..."));
    prefs_act->setShortcut(QKeySequence(QStringLiteral("Ctrl+,")));
    connect(prefs_act, &QAction::triggered, this, &MainWindow::open_settings_dialog);

    QAction* setup_wizard_act = settings_menu_->addAction(QStringLiteral("Setup Wizard..."));
    connect(setup_wizard_act, &QAction::triggered, this, &MainWindow::open_onboarding_dialog);

    update_act_ = settings_menu_->addAction(QStringLiteral("Check for Updates..."));
    connect(update_act_, &QAction::triggered, this, [this]() {
        if (pending_update_.has_value() && update_pill_ != nullptr && update_pill_->isEnabled()) {
            update_pill_->click();
        } else if (update_checker_ != nullptr) {
            update_checker_->check_for_updates(/*manual=*/true);
        }
    });

    QAction* about_act = settings_menu_->addAction(QStringLiteral("About Mouse..."));
    connect(about_act, &QAction::triggered, this, [this]() {
        QDialog dialog(this);
        dialog.setWindowTitle(QStringLiteral("About Mouse"));
        dialog.setMinimumWidth(420);

        auto* outer = new QVBoxLayout(&dialog);
        outer->setContentsMargins(0, 0, 0, 0);
        outer->setSpacing(0);
        outer->addWidget(make_dialog_title_bar(&dialog, QStringLiteral("About Mouse")));

        auto* body = new QVBoxLayout();
        body->setContentsMargins(24, 22, 24, 20);
        body->setSpacing(12);

        auto* header = new QHBoxLayout();
        header->setSpacing(12);
        auto* icon_lbl = new QLabel(&dialog);
        icon_lbl->setPixmap(app_icon().pixmap(40, 40));
        icon_lbl->setFixedSize(40, 40);
        header->addWidget(icon_lbl, 0, Qt::AlignTop);

        auto* title_col = new QVBoxLayout();
        title_col->setSpacing(2);
        auto* name_lbl = new QLabel(
            QStringLiteral("<b>Mouse</b> v%1").arg(QCoreApplication::applicationVersion()),
            &dialog);
        auto* desc_lbl = new QLabel(
            QStringLiteral("Local-first research paper manager, PDF/DjVu reader, and citation graph."),
            &dialog);
        desc_lbl->setWordWrap(true);
        title_col->addWidget(name_lbl);
        title_col->addWidget(desc_lbl);
        header->addLayout(title_col, 1);
        body->addLayout(header);

        auto* meta_lbl = new QLabel(
            QStringLiteral("License: AGPL-3.0-or-later<br>"
                           "Repository: <a href=\"https://github.com/cako/mouse\">"
                           "https://github.com/cako/mouse</a>"),
            &dialog);
        meta_lbl->setTextFormat(Qt::RichText);
        meta_lbl->setOpenExternalLinks(true);
        body->addWidget(meta_lbl);

        auto* btn_row = new QHBoxLayout();
        btn_row->addStretch(1);
        auto* close_btn = new QPushButton(QStringLiteral("Close"), &dialog);
        close_btn->setDefault(true);
        connect(close_btn, &QPushButton::clicked, &dialog, &QDialog::accept);
        btn_row->addWidget(close_btn);
        body->addLayout(btn_row);

        outer->addLayout(body);
        dialog.exec();
    });

    settings_menu_->addSeparator();
    fullscreen_act_ = settings_menu_->addAction(QStringLiteral("Toggle Fullscreen\tF11"));
    fullscreen_act_->setCheckable(true);
    connect(fullscreen_act_, &QAction::triggered, this, &MainWindow::toggle_fullscreen);

    auto* win_controls = new QWidget(menuBar());
    win_controls->setObjectName(QStringLiteral("windowControls"));
    auto* ctrl_layout = new QHBoxLayout(win_controls);
    ctrl_layout->setContentsMargins(0, 0, 0, 0);
    ctrl_layout->setSpacing(0);

    auto make_ctrl_btn = [&](const char* obj_name, const QString& glyph, const QString& tip) {
        auto* btn = new QToolButton(win_controls);
        btn->setObjectName(QString::fromLatin1(obj_name));
        btn->setText(glyph);
        btn->setToolTip(tip);
        btn->setFocusPolicy(Qt::NoFocus);
        btn->setAutoRaise(true);
        ctrl_layout->addWidget(btn);
        return btn;
    };

    auto* min_btn = make_ctrl_btn("winMinBtn", QStringLiteral("\u2014"), QStringLiteral("Minimize"));
    win_max_btn_ = make_ctrl_btn("winMaxBtn", QStringLiteral("\u25A1"), QStringLiteral("Maximize"));
    auto* close_btn = make_ctrl_btn("winCloseBtn", QStringLiteral("\u2715"), QStringLiteral("Close"));

    connect(min_btn, &QToolButton::clicked, this, &QWidget::showMinimized);
    connect(win_max_btn_, &QToolButton::clicked, this, &MainWindow::toggle_maximize);
    connect(close_btn, &QToolButton::clicked, this, &QWidget::close);

    menuBar()->setCornerWidget(win_controls, Qt::TopRightCorner);

    title_brand_ = new QWidget(menuBar());
    title_brand_->setObjectName(QStringLiteral("titleBrand"));
    title_brand_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    auto* brand_layout = new QHBoxLayout(title_brand_);
    brand_layout->setContentsMargins(0, 0, 0, 0);
    brand_layout->setSpacing(6);
    title_brand_icon_ = new QLabel(title_brand_);
    title_brand_icon_->setFixedSize(14, 14);
    title_brand_icon_->setPixmap(app_icon().pixmap(14, 14));
    auto* brand_label = new QLabel(QStringLiteral("Mouse"), title_brand_);
    brand_label->setObjectName(QStringLiteral("titleBrandLabel"));
    brand_layout->addWidget(title_brand_icon_);
    brand_layout->addWidget(brand_label);
    title_brand_->adjustSize();

    menuBar()->installEventFilter(this);
    update_window_controls();
    update_title_brand_geometry();
}

void MainWindow::update_title_brand_geometry() {
    if (title_brand_ == nullptr || menuBar() == nullptr) {
        return;
    }
    title_brand_->adjustSize();
    const int bw = title_brand_->sizeHint().width();
    const int bh = title_brand_->sizeHint().height();
    const int mw = menuBar()->width();
    const int mh = menuBar()->height();
    const int x = (mw - bw) / 2;
    const int y = (mh - bh) / 2;
    const int left_clear =
        (settings_menu_ != nullptr)
            ? menuBar()->actionGeometry(settings_menu_->menuAction()).right() + 12
            : 120;
    const QWidget* corner = menuBar()->cornerWidget(Qt::TopRightCorner);
    const int right_clear = (corner != nullptr) ? (mw - corner->width() - 12) : (mw - 120);
    const bool fits = (x >= left_clear) && (x + bw <= right_clear);
    title_brand_->setVisible(fits && !isFullScreen());
    if (fits) {
        title_brand_->move(x, y);
    }
}

void MainWindow::update_window_controls() {
    const bool full = isFullScreen();
    if (menuBar() != nullptr) {
        menuBar()->setVisible(!full);
    }
    if (win_max_btn_ != nullptr) {
        win_max_btn_->setText(isMaximized() ? QStringLiteral("\u2750") : QStringLiteral("\u25A1"));
        win_max_btn_->setToolTip(isMaximized() ? QStringLiteral("Restore")
                                               : QStringLiteral("Maximize"));
    }
    if (fullscreen_act_ != nullptr) {
        const QSignalBlocker blocker(fullscreen_act_);
        fullscreen_act_->setChecked(full);
    }
    update_title_brand_geometry();
}

void MainWindow::toggle_maximize() {
    const bool currently_maximized =
        isMaximized() ||
        (windowHandle() != nullptr &&
         windowHandle()->windowStates().testFlag(Qt::WindowMaximized));
    if (currently_maximized || isFullScreen()) {
        showNormal();
    } else {
        showMaximized();
    }
    update_window_controls();
}

void MainWindow::toggle_fullscreen() {
    setWindowState(windowState() ^ Qt::WindowFullScreen);
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event != nullptr && event->type() == QEvent::WindowStateChange) {
        update_window_controls();
    }
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
#ifdef Q_OS_WIN
    if (!win_frame_initialized_) {
        win_frame_initialized_ = true;
        apply_windows_frameless_style();
    }
#endif
    if (pending_initial_scroll_y_.has_value() && !initial_scroll_restore_scheduled_) {
        initial_scroll_restore_scheduled_ = true;
        QTimer::singleShot(0, this, [this]() {
            initial_scroll_restore_scheduled_ = false;
            if (!pending_initial_scroll_y_.has_value() || table_view_ == nullptr ||
                !table_view_->isVisible()) {
                return;
            }
            const int target_y = *pending_initial_scroll_y_;
            pending_initial_scroll_y_.reset();
            if (QScrollBar* vbar = table_view_->verticalScrollBar();
                vbar != nullptr && model_ != nullptr && model_->rowCount() > 0) {
                vbar->setValue(std::clamp(target_y, vbar->minimum(), vbar->maximum()));
            }
        });
    }
}

#ifdef Q_OS_WIN
void MainWindow::apply_windows_frameless_style() {
    auto* hwnd = reinterpret_cast<HWND>(winId());
    if (hwnd == nullptr) {
        return;
    }
    LONG_PTR style = ::GetWindowLongPtrW(hwnd, GWL_STYLE);
    style |= WS_THICKFRAME | WS_MAXIMIZEBOX | WS_MINIMIZEBOX | WS_SYSMENU | WS_CAPTION;
    ::SetWindowLongPtrW(hwnd, GWL_STYLE, style);
    const MARGINS margins{0, 0, 1, 0};
    ::DwmExtendFrameIntoClientArea(hwnd, &margins);
    ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
}

bool MainWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result) {
    if (eventType == "windows_generic_MSG" && message != nullptr && result != nullptr) {
        auto* msg = static_cast<MSG*>(message);
        if (msg->message == WM_NCCALCSIZE && msg->wParam == TRUE) {
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(msg->lParam);
            if (::IsZoomed(msg->hwnd) && !isFullScreen()) {
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                HMONITOR mon = ::MonitorFromWindow(msg->hwnd, MONITOR_DEFAULTTONEAREST);
                if (mon != nullptr && ::GetMonitorInfoW(mon, &mi)) {
                    params->rgrc[0] = mi.rcWork;
                }
            }
            *result = 0;
            return true;
        }
        if (msg->message == WM_GETMINMAXINFO) {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(msg->lParam);
            if (!isFullScreen()) {
                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                HMONITOR mon = ::MonitorFromWindow(msg->hwnd, MONITOR_DEFAULTTONEAREST);
                if (mon != nullptr && ::GetMonitorInfoW(mon, &mi)) {
                    mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
                    mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
                    mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
                    mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
                    *result = 0;
                    return true;
                }
            }
        }
        if (msg->message == WM_NCHITTEST && !isFullScreen()) {
            const int sx = GET_X_LPARAM(msg->lParam);
            const int sy = GET_Y_LPARAM(msg->lParam);
            RECT wr{};
            if (::GetWindowRect(msg->hwnd, &wr)) {
                const double dpr = devicePixelRatioF() > 0.0 ? devicePixelRatioF() : 1.0;
                const int border = std::max(5, static_cast<int>(std::lround(6.0 * dpr)));
                if (!::IsZoomed(msg->hwnd)) {
                    const bool left = sx >= wr.left && sx < wr.left + border;
                    const bool right = sx <= wr.right && sx > wr.right - border;
                    const bool top = sy >= wr.top && sy < wr.top + border;
                    const bool bottom = sy <= wr.bottom && sy > wr.bottom - border;
                    if (top && left) {
                        *result = HTTOPLEFT;
                        return true;
                    }
                    if (top && right) {
                        *result = HTTOPRIGHT;
                        return true;
                    }
                    if (bottom && left) {
                        *result = HTBOTTOMLEFT;
                        return true;
                    }
                    if (bottom && right) {
                        *result = HTBOTTOMRIGHT;
                        return true;
                    }
                    if (left) {
                        *result = HTLEFT;
                        return true;
                    }
                    if (right) {
                        *result = HTRIGHT;
                        return true;
                    }
                    if (top) {
                        *result = HTTOP;
                        return true;
                    }
                    if (bottom) {
                        *result = HTBOTTOM;
                        return true;
                    }
                }
                if (menuBar() != nullptr && menuBar()->isVisible()) {
                    const QPoint win_local(static_cast<int>(std::lround((sx - wr.left) / dpr)),
                                           static_cast<int>(std::lround((sy - wr.top) / dpr)));
                    const QPoint mb_local = menuBar()->mapFrom(this, win_local);
                    if (menuBar()->rect().contains(mb_local) &&
                        menuBar()->actionAt(mb_local) == nullptr) {
                        const QWidget* corner = menuBar()->cornerWidget(Qt::TopRightCorner);
                        const bool in_corner =
                            corner != nullptr && corner->isVisible() &&
                            corner->geometry().contains(mb_local);
                        if (!in_corner) {
                            *result = HTCAPTION;
                            return true;
                        }
                    }
                }
            }
        }
    }
    return QMainWindow::nativeEvent(eventType, message, result);
}
#endif

void MainWindow::mousePressEvent(QMouseEvent* event) {
    if (event != nullptr && event->button() == Qt::LeftButton && !isMaximized() &&
        !isFullScreen()) {
        constexpr int kBorder = 5;
        const QPoint pos = event->position().toPoint();
        Qt::Edges edges;
        if (pos.x() <= kBorder) edges |= Qt::LeftEdge;
        if (pos.x() >= width() - kBorder) edges |= Qt::RightEdge;
        if (pos.y() <= kBorder) edges |= Qt::TopEdge;
        if (pos.y() >= height() - kBorder) edges |= Qt::BottomEdge;
        if (edges != Qt::Edges{} && windowHandle() != nullptr) {
            windowHandle()->startSystemResize(edges);
            event->accept();
            return;
        }
    }
    QMainWindow::mousePressEvent(event);
}

void MainWindow::mouseMoveEvent(QMouseEvent* event) {
    if (event != nullptr && !isMaximized() && !isFullScreen()) {
        constexpr int kBorder = 5;
        const QPoint pos = event->position().toPoint();
        const bool left = pos.x() <= kBorder;
        const bool right = pos.x() >= width() - kBorder;
        const bool top = pos.y() <= kBorder;
        const bool bottom = pos.y() >= height() - kBorder;
        if ((left && top) || (right && bottom)) {
            setCursor(Qt::SizeFDiagCursor);
        } else if ((right && top) || (left && bottom)) {
            setCursor(Qt::SizeBDiagCursor);
        } else if (left || right) {
            setCursor(Qt::SizeHorCursor);
        } else if (top || bottom) {
            setCursor(Qt::SizeVerCursor);
        } else {
            unsetCursor();
        }
    } else {
        unsetCursor();
    }
    QMainWindow::mouseMoveEvent(event);
}

void MainWindow::setup_shortcuts() {
    auto* zoom_in = new QShortcut(QKeySequence::ZoomIn, this);
    connect(zoom_in, &QShortcut::activated, this, [this]() { adjust_zoom(1); });
    auto* zoom_in_eq = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Equal), this);
    connect(zoom_in_eq, &QShortcut::activated, this, [this]() { adjust_zoom(1); });
    auto* zoom_out = new QShortcut(QKeySequence::ZoomOut, this);
    connect(zoom_out, &QShortcut::activated, this, [this]() { adjust_zoom(-1); });
    auto* zoom_reset = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_0), this);
    connect(zoom_reset, &QShortcut::activated, this, &MainWindow::reset_zoom);
    auto* close_tab_shortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+W")), this);
    connect(close_tab_shortcut, &QShortcut::activated, this, &MainWindow::close_current_tab);
    auto* reload_theme = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+T")), this);
    connect(reload_theme, &QShortcut::activated, this, [this]() {
        if (qApp != nullptr) {
            ThemeManager::instance().reload(*qApp);
            statusBar()->showMessage(
                QStringLiteral("Reloaded theme: %1").arg(ThemeManager::instance().tokens().name),
                2000);
        }
    });

    auto* focus_search = new QShortcut(QKeySequence(QStringLiteral("Ctrl+F")), this);
    connect(focus_search, &QShortcut::activated, this, [this]() {
        if (workspace_tabs_->currentIndex() > 0) {
            if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
                pdf_tab->open_find_bar();
                return;
            }
        }
        workspace_tabs_->setCurrentIndex(0);
        search_edit_->setFocus();
        search_edit_->selectAll();
    });

    auto* toggle_ai_shortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+F")), this);
    connect(toggle_ai_shortcut, &QShortcut::activated, this, [this]() {
        workspace_tabs_->setCurrentIndex(0);
        if (!ai_search_mode_) {
            set_ai_search_mode(true, false);
            search_edit_->setFocus();
            search_edit_->selectAll();
        } else if (search_edit_->hasFocus()) {
            set_ai_search_mode(false, false);
        } else {
            search_edit_->setFocus();
            search_edit_->selectAll();
        }
    });

    auto* outline_shortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+B")), this);
    connect(outline_shortcut, &QShortcut::activated, this, [this]() {
        if (workspace_tabs_->currentIndex() > 0) {
            if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
                pdf_tab->toggle_outline();
            }
        }
    });

    auto* esc_shortcut = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(esc_shortcut, &QShortcut::activated, this, [this]() {
        if (workspace_tabs_->currentIndex() > 0) {
            if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
                if (pdf_tab->is_find_bar_visible()) {
                    pdf_tab->close_find_bar();
                } else if (pdf_tab->has_text_selection()) {
                    pdf_tab->clear_text_selection();
                }
            }
            return;
        }
        if (completer_popup_ != nullptr && completer_popup_->isVisible()) {
            completer_popup_->hide_popup();
            return;
        }
        if (filter_popover_ != nullptr && filter_popover_->isVisible()) {
            filter_popover_->close_popover();
            return;
        }
        if (relation_mode_ != RelationMode::None) {
            clear_relation_mode();
        }
    });

    auto* open_settings = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_Comma), this);
    connect(open_settings, &QShortcut::activated, this, [this]() {
        if (settings_menu_ != nullptr) {
            const QRect rect = menuBar()->actionGeometry(settings_menu_->menuAction());
            settings_menu_->popup(menuBar()->mapToGlobal(rect.bottomLeft()));
        }
    });

    auto* fullscreen_shortcut = new QShortcut(QKeySequence(Qt::Key_F11), this);
    connect(fullscreen_shortcut, &QShortcut::activated, this, &MainWindow::toggle_fullscreen);

    auto* nav_back_shortcut = new QShortcut(QKeySequence(Qt::ALT | Qt::Key_Left), this);
    connect(nav_back_shortcut, &QShortcut::activated, this, [this]() {
        if (workspace_tabs_->currentIndex() > 0) {
            if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
                pdf_tab->navigate_back();
                return;
            }
        }
        navigate_paper_back();
    });

    auto* nav_forward_shortcut = new QShortcut(QKeySequence(Qt::ALT | Qt::Key_Right), this);
    connect(nav_forward_shortcut, &QShortcut::activated, this, [this]() {
        if (workspace_tabs_->currentIndex() > 0 &&
            qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget()) != nullptr) {
            return;
        }
        navigate_paper_forward();
    });
}

void MainWindow::set_theme_id(const QString& theme_id) {
    const QString trimmed = theme_id.trimmed();
    settings_.theme_id = trimmed;
    if (trimmed.compare(QStringLiteral("auto"), Qt::CaseInsensitive) == 0 ||
        trimmed.compare(QStringLiteral("native"), Qt::CaseInsensitive) == 0) {
        settings_.theme = ThemeMode::System;
    } else if (trimmed.contains(QStringLiteral("light"), Qt::CaseInsensitive)) {
        settings_.theme = ThemeMode::Light;
    } else {
        settings_.theme = ThemeMode::Dark;
    }

    if (qApp != nullptr) {
        apply_mouse_theme(*qApp, settings_.theme, settings_.theme_id);
    }

    persist_settings();
    statusBar()->showMessage(
        QStringLiteral("Theme: %1").arg(ThemeManager::instance().tokens().name), 2000);
}

void MainWindow::refresh_theme_icons() {
    const ThemeTokens& t = ThemeManager::instance().tokens();
    if (title_brand_icon_ != nullptr) {
        title_brand_icon_->setPixmap(app_icon().pixmap(14, 14));
    }
    const QIcon win_icon = app_icon();
    setWindowIcon(win_icon);
    if (qApp != nullptr) {
        qApp->setWindowIcon(win_icon);
    }
    if (search_icon_action_ != nullptr) {
        search_icon_action_->setIcon(ai_search_mode_ ? icon(IconId::Sparkles, t.accent, 15)
                                                     : icon(IconId::Search, t.text_muted, 15));
    }
    if (ai_search_btn_ != nullptr) {
        ai_search_btn_->setIcon(
            icon(IconId::Sparkles, ai_search_mode_ ? t.accent : t.text_secondary, 13));
    }
    if (add_filter_btn_ != nullptr) {
        add_filter_btn_->setIcon(icon(IconId::Plus, t.text_secondary, 13));
    }
    if (chip_bar_ != nullptr) {
        chip_bar_->refresh_theme_icons();
    }
    if (filter_popover_ != nullptr) {
        filter_popover_->refresh_theme_icons();
    }
    if (unresolved_btn_ != nullptr) {
        const bool has_any = unresolved_btn_->isEnabled();
        unresolved_btn_->setIcon(
            icon(IconId::AlertTriangle, has_any ? t.status_warning : t.text_disabled, 14));
    }
    if (no_pdf_btn_ != nullptr) {
        no_pdf_btn_->setIcon(icon(IconId::FileText,
                                  no_pdf_btn_->isChecked() ? t.status_danger : t.status_warning,
                                  14));
    }
    if (unembedded_btn_ != nullptr) {
        const bool has_any = unembedded_btn_->isEnabled();
        unembedded_btn_->setIcon(
            icon(IconId::Sparkles, has_any ? t.accent : t.text_disabled, 14));
    }
    if (relation_clear_btn_ != nullptr) {
        relation_clear_btn_->setIcon(icon(IconId::Close, t.text_secondary, 13));
    }
    if (workspace_tabs_ != nullptr) {
        workspace_tabs_->setTabIcon(0, icon(IconId::Library, t.text_secondary, 14));
        workspace_tabs_->setTabIcon(1, icon(IconId::Map, t.text_secondary, 14));
        const int offset = workspace_tabs_->pdf_tab_offset();
        for (int i = offset; i < workspace_tabs_->count(); ++i) {
            auto* family = qobject_cast<FamilyTreeTab*>(workspace_tabs_->widget(i));
            workspace_tabs_->setTabIcon(
                i, icon(family != nullptr ? IconId::References : IconId::FileText, t.text_secondary,
                        14));
            if (family != nullptr) {
                family->apply_theme();
            }
            if (auto* close_btn = qobject_cast<QToolButton*>(
                    workspace_tabs_->tabButton(i, QTabBar::RightSide))) {
                close_btn->setIcon(icon(IconId::Close, t.text_muted, 13));
            }
        }
    }
    if (map_tab_ != nullptr) {
        map_tab_->apply_theme();
    }
}

void MainWindow::set_pdf_open_mode(PdfOpenMode mode) {
    settings_.pdf_open_mode = mode;
    persist_settings();
    statusBar()->showMessage(
        QStringLiteral("PDF double-click default: %1")
            .arg(mode == PdfOpenMode::InApp ? QStringLiteral("New Tab (In-App)")
                                            : QStringLiteral("External Viewer")),
        2500);
}

void MainWindow::set_pdf_color_mode(PdfColorMode mode, bool propagate_to_tabs) {
    settings_.pdf_color_mode = mode;
    if (propagate_to_tabs && workspace_tabs_ != nullptr) {
        for (int i = workspace_tabs_->pdf_tab_offset(); i < workspace_tabs_->count(); ++i) {
            if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(i))) {
                if (pdf_tab->color_mode() != mode) {
                    pdf_tab->set_color_mode(mode);
                }
            }
        }
    }
    schedule_layout_save();
    statusBar()->showMessage(
        QStringLiteral("PDF Tone: %1").arg(pdf_color_mode_to_string(mode)), 2000);
}

void MainWindow::set_zoom_level(int level, bool show_status) {
    const int clamped =
        std::clamp(level, AppSettings::kMinZoomLevel, AppSettings::kMaxZoomLevel);
    settings_.zoom_level = clamped;
    apply_zoom(show_status);
    persist_settings();
}

void MainWindow::adjust_zoom(int delta_steps) {
    if (workspace_tabs_ != nullptr && workspace_tabs_->currentIndex() > 0) {
        if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
            if (delta_steps > 0) {
                pdf_tab->zoom_in();
            } else if (delta_steps < 0) {
                pdf_tab->zoom_out();
            }
            return;
        }
    }
    set_zoom_level(settings_.zoom_level + delta_steps, true);
}

void MainWindow::reset_zoom() {
    if (workspace_tabs_ != nullptr && workspace_tabs_->currentIndex() > 0) {
        if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
            pdf_tab->reset_zoom();
            return;
        }
    }
    set_zoom_level(AppSettings::kFactoryZoomLevel, true);
}

void MainWindow::apply_zoom(bool show_status) {
    const double pt =
        std::clamp(base_font_pt_ + static_cast<double>(settings_.zoom_level), 6.0, 28.0);
    QFont zoomed = ThemeManager::instance().ui_font(pt);

    setFont(zoomed);
    menuBar()->setFont(zoomed);
    if (file_menu_ != nullptr) {
        file_menu_->setFont(zoomed);
    }
    if (library_menu_ != nullptr) {
        library_menu_->setFont(zoomed);
    }
    if (settings_menu_ != nullptr) {
        settings_menu_->setFont(zoomed);
    }
    if (workspace_tabs_ != nullptr) {
        workspace_tabs_->apply_ui_font(zoomed);
        if (map_tab_ != nullptr) {
            map_tab_->apply_ui_font(zoomed);
        }
        for (int i = workspace_tabs_->pdf_tab_offset(); i < workspace_tabs_->count(); ++i) {
            if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(i))) {
                pdf_tab->apply_ui_font(zoomed);
            } else if (auto* family = qobject_cast<FamilyTreeTab*>(workspace_tabs_->widget(i))) {
                family->apply_ui_font(zoomed);
            }
        }
    }
    search_edit_->setFont(zoomed);
    if (ai_search_btn_ != nullptr) {
        ai_search_btn_->setFont(zoomed);
    }
    if (add_filter_btn_ != nullptr) {
        add_filter_btn_->setFont(zoomed);
    }
    if (chip_bar_ != nullptr) {
        chip_bar_->apply_font(zoomed);
    }
    if (completer_popup_ != nullptr) {
        completer_popup_->apply_font(zoomed);
    }
    if (filter_popover_ != nullptr) {
        filter_popover_->apply_font(zoomed);
    }
    if (relation_mode_badge_ != nullptr) {
        QFont badge_font = zoomed;
        badge_font.setPointSizeF(std::max(7.5, pt - 1.5));
        badge_font.setBold(true);
        relation_mode_badge_->setFont(badge_font);
    }
    if (relation_label_ != nullptr) {
        relation_label_->setFont(zoomed);
    }
    if (relation_clear_btn_ != nullptr) {
        relation_clear_btn_->setFont(zoomed);
    }
    table_view_->setFont(zoomed);
    table_view_->horizontalHeader()->setFont(zoomed);
    statusBar()->setFont(zoomed);
    inspector_tabs_->setFont(zoomed);
    inspector_tabs_->tabBar()->setFont(zoomed);
    details_widget_->apply_font(zoomed);
    references_widget_->apply_font(zoomed);
    thumbnail_widget_->apply_font(zoomed);
    if (unresolved_btn_ != nullptr) {
        unresolved_btn_->setFont(zoomed);
    }
    if (unembedded_btn_ != nullptr) {
        unembedded_btn_->setFont(zoomed);
    }
    if (no_pdf_btn_ != nullptr) {
        no_pdf_btn_->setFont(zoomed);
    }

    const QFontMetrics fm(zoomed);
    const int ctrl_h = std::max(30, fm.height() + 14);
    search_edit_->setFixedHeight(ctrl_h);
    if (ai_search_btn_ != nullptr) {
        ai_search_btn_->setFixedHeight(ctrl_h);
    }
    if (add_filter_btn_ != nullptr) {
        add_filter_btn_->setFixedHeight(ctrl_h);
    }
    if (unresolved_btn_ != nullptr) {
        unresolved_btn_->setFixedHeight(ctrl_h);
    }
    if (unembedded_btn_ != nullptr) {
        unembedded_btn_->setFixedHeight(ctrl_h);
    }
    if (no_pdf_btn_ != nullptr) {
        no_pdf_btn_->setFixedHeight(ctrl_h);
    }
    const int min_row_h = ThemeManager::instance().tokens().table_row_height;
    table_view_->verticalHeader()->setDefaultSectionSize(std::max(min_row_h, fm.height() + 14));
    const int min_sim_w =
        std::max(104, fm.horizontalAdvance(QStringLiteral("100%")) + 62);
    if (table_view_->columnWidth(PaperTableModel::ColSimilarity) < min_sim_w) {
        table_view_->setColumnWidth(PaperTableModel::ColSimilarity, min_sim_w);
    }
    const int min_year_w = std::max(56, fm.horizontalAdvance(QStringLiteral("2025")) + 24);
    if (table_view_->columnWidth(PaperTableModel::ColYear) < min_year_w) {
        table_view_->setColumnWidth(PaperTableModel::ColYear, min_year_w);
    }
    const int min_added_w =
        std::max(120, fm.horizontalAdvance(QStringLiteral("2026-12-31 23:59")) + 24);
    if (table_view_->columnWidth(PaperTableModel::ColAdded) < min_added_w) {
        table_view_->setColumnWidth(PaperTableModel::ColAdded, min_added_w);
    }

    if (show_status) {
        statusBar()->showMessage(
            QStringLiteral("Zoom: %1 (%2 pt)")
                .arg(format_zoom_badge(settings_.zoom_level))
                .arg(pt, 0, 'f', 0),
            1500);
    }
}

namespace {

QScreen* find_target_screen(const WindowGeometry& wg) {
    const QList<QScreen*> screens = QGuiApplication::screens();
    if (!wg.screen_name.isEmpty()) {
        for (QScreen* scr : screens) {
            if (scr != nullptr && scr->name() == wg.screen_name) {
                return scr;
            }
        }
    }
    if (wg.x && wg.y && wg.width && wg.height) {
        const QRect saved(*wg.x, *wg.y, *wg.width, *wg.height);
        QScreen* best = nullptr;
        qint64 best_area = 0;
        for (QScreen* scr : screens) {
            if (scr == nullptr) {
                continue;
            }
            const QRect inter = scr->geometry().intersected(saved);
            if (!inter.isEmpty()) {
                const qint64 area =
                    static_cast<qint64>(inter.width()) * static_cast<qint64>(inter.height());
                if (area > best_area) {
                    best_area = area;
                    best = scr;
                }
            }
        }
        if (best != nullptr) {
            return best;
        }
    } else if (wg.x && wg.y) {
        if (QScreen* scr = QGuiApplication::screenAt(QPoint(*wg.x, *wg.y))) {
            return scr;
        }
    }
    return QGuiApplication::primaryScreen();
}

}  // namespace

void MainWindow::apply_target_screen() {
    QScreen* target = find_target_screen(settings_.window);
    if (target == nullptr) {
        return;
    }
    if (windowHandle() == nullptr) {
        create();
    }
    if (QWindow* wh = windowHandle()) {
        wh->setScreen(target);
    }
    if (settings_.window.width && settings_.window.height) {
        const QRect avail = target->availableGeometry();
        const int max_w = std::max(480, avail.width());
        const int max_h = std::max(320, avail.height());
        const int w = std::clamp(*settings_.window.width, 480, max_w);
        const int h = std::clamp(*settings_.window.height, 320, max_h);
        resize(w, h);
        if (settings_.window.x && settings_.window.y) {
            const int x =
                std::clamp(*settings_.window.x, avail.left(), std::max(avail.left(), avail.right() - w + 1));
            const int y =
                std::clamp(*settings_.window.y, avail.top(), std::max(avail.top(), avail.bottom() - h + 1));
            move(x, y);
        } else {
            move(avail.left() + (avail.width() - w) / 2, avail.top() + (avail.height() - h) / 2);
        }
    }
}

void MainWindow::restore_layout() {
    restoring_layout_ = true;

    int w = settings_.window.width.value_or(1280);
    int h = settings_.window.height.value_or(780);
    if (QScreen* target = find_target_screen(settings_.window)) {
        const QRect avail = target->availableGeometry();
        w = std::clamp(w, 480, std::max(480, avail.width()));
        h = std::clamp(h, 320, std::max(320, avail.height()));
        resize(w, h);
        if (settings_.window.x && settings_.window.y) {
            const int x = std::clamp(*settings_.window.x, avail.left(),
                                     std::max(avail.left(), avail.right() - w + 1));
            const int y = std::clamp(*settings_.window.y, avail.top(),
                                     std::max(avail.top(), avail.bottom() - h + 1));
            move(x, y);
        } else {
            move(avail.left() + (avail.width() - w) / 2, avail.top() + (avail.height() - h) / 2);
        }
    } else {
        resize(w, h);
        if (settings_.window.x && settings_.window.y) {
            move(*settings_.window.x, *settings_.window.y);
        }
    }

    if (settings_.column_widths.size() == kPersistentColumns.size()) {
        for (std::size_t i = 0; i < kPersistentColumns.size(); ++i) {
            table_view_->setColumnWidth(kPersistentColumns[i],
                                        std::max(32, settings_.column_widths[i]));
        }
    } else if (settings_.column_widths.size() == 4) {
        for (std::size_t i = 0; i < 4; ++i) {
            int col_w = std::max(32, settings_.column_widths[i]);
            // Previously Venue was the stretched last column, so reclaim space for Added.
            if (kPersistentColumns[i] == PaperTableModel::ColVenue) {
                col_w = std::min(col_w, 160);
            }
            table_view_->setColumnWidth(kPersistentColumns[i], col_w);
        }
    }

    if (library_dock_host_ != nullptr) {
        if (!settings_.library_dock_state.isEmpty()) {
            library_dock_host_->restoreState(settings_.library_dock_state);
        } else if (inspector_dock_ != nullptr && thumbnail_dock_ != nullptr &&
                   settings_.main_splitter.size() == 2 && settings_.right_splitter.size() == 2) {
            library_dock_host_->resizeDocks({inspector_dock_}, {settings_.main_splitter[1]},
                                            Qt::Horizontal);
            library_dock_host_->resizeDocks({inspector_dock_, thumbnail_dock_},
                                            {settings_.right_splitter[0], settings_.right_splitter[1]},
                                            Qt::Vertical);
        }
        library_dock_host_->setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);
        library_dock_host_->setCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);
    }
    if (map_tab_ != nullptr && !settings_.topic_map_dock_state.isEmpty()) {
        map_tab_->restore_dock_state(settings_.topic_map_dock_state);
    }
    if (map_tab_ != nullptr) {
        map_tab_->restore_view_state(settings_.topic_map_state);
    }

    const LibraryViewState& ls = settings_.library_state;
    if (search_edit_ != nullptr && !ls.search_query.isEmpty()) {
        const QSignalBlocker blocker(search_edit_);
        search_edit_->setText(ls.search_query);
        if (chip_bar_ != nullptr) {
            const ParsedQuery parsed =
                parse_search_query(ls.search_query.trimmed().toUtf8().toStdString());
            chip_bar_->set_state(parsed.chips, parsed.warnings);
        }
    }
    if (unresolved_btn_ != nullptr && ls.unresolved_filter) {
        const QSignalBlocker blocker(unresolved_btn_);
        unresolved_btn_->setChecked(true);
    }
    if (unembedded_btn_ != nullptr && ls.unembedded_filter) {
        const QSignalBlocker blocker(unembedded_btn_);
        unembedded_btn_->setChecked(true);
    }
    if (inspector_tabs_ != nullptr && ls.inspector_tab_index >= 0 &&
        ls.inspector_tab_index < inspector_tabs_->count()) {
        const QSignalBlocker blocker(inspector_tabs_);
        inspector_tabs_->setCurrentIndex(ls.inspector_tab_index);
    }
    if (QHeaderView* header = table_view_->horizontalHeader()) {
        const QSignalBlocker blocker(header);
        if (ls.sort_column.has_value() && *ls.sort_column > PaperTableModel::ColSimilarity &&
            *ls.sort_column < PaperTableModel::ColCount) {
            header->setSortIndicator(
                *ls.sort_column, ls.sort_ascending ? Qt::AscendingOrder : Qt::DescendingOrder);
            header->setSortIndicatorShown(true);
        } else if (!ls.search_query.trimmed().isEmpty()) {
            header->setSortIndicatorShown(false);
        }
    }
    pending_initial_scroll_y_ = ls.scroll_y;
}

void MainWindow::fit_columns_to_width(bool schedule_save) {
    if (table_view_ == nullptr || table_view_->viewport() == nullptr || model_ == nullptr) {
        return;
    }
    QHeaderView* header = table_view_->horizontalHeader();
    if (header == nullptr) {
        return;
    }

    const int avail = table_view_->viewport()->width();
    if (avail <= 0) {
        return;
    }
    last_table_viewport_width_ = avail;

    const QFontMetrics fm(table_view_->font());
    constexpr int kCellPad = 24;

    auto fixed_width_for = [&fm, header](int col) -> int {
        const QString hdr = header->model() != nullptr
                                ? header->model()->headerData(col, Qt::Horizontal).toString()
                                : QString{};
        const int hdr_w = hdr.isEmpty() ? 0 : (fm.horizontalAdvance(hdr) + kCellPad);
        switch (col) {
            case PaperTableModel::ColSimilarity:
                return std::max({104, fm.horizontalAdvance(QStringLiteral("100%")) + 62, hdr_w});
            case PaperTableModel::ColYear:
                return std::max(fm.horizontalAdvance(QStringLiteral("2025")) + kCellPad, hdr_w);
            case PaperTableModel::ColAdded: {
                // Exact finite set of strings emitted by format_added_time().
                const int max_added = std::max({
                    fm.horizontalAdvance(QStringLiteral("Last Wednesday")),
                    fm.horizontalAdvance(QStringLiteral("Today 23:59")),
                    fm.horizontalAdvance(QStringLiteral("Dec 25, 2026")),
                    fm.horizontalAdvance(QStringLiteral("4 weeks ago")),
                    fm.horizontalAdvance(QStringLiteral("Yesterday")),
                    fm.horizontalAdvance(QStringLiteral("Just now")),
                });
                return std::max(max_added + kCellPad, hdr_w);
            }
            default:
                return -1;
        }
    };

    auto is_fixed_col = [](int col) -> bool {
        return col == PaperTableModel::ColSimilarity || col == PaperTableModel::ColYear ||
               col == PaperTableModel::ColAdded;
    };

    // Fallback average character lengths when the library (or a column) is empty.
    auto fallback_avg_chars = [](int col) -> double {
        switch (col) {
            case PaperTableModel::ColAuthors:
                return 24.0;
            case PaperTableModel::ColTitle:
                return 58.0;
            case PaperTableModel::ColVenue:
                return 14.0;
            default:
                return 16.0;
        }
    };

    auto min_var_width = [](int col) -> int {
        switch (col) {
            case PaperTableModel::ColAuthors:
                return 80;
            case PaperTableModel::ColTitle:
                return 160;
            case PaperTableModel::ColVenue:
                return 64;
            default:
                return 48;
        }
    };

    std::vector<int> cols;
    std::vector<int> target;
    std::vector<int> fixed_indices;
    std::vector<int> var_indices;
    int title_var_pos = -1;

    for (int v = 0; v < header->count(); ++v) {
        const int col = header->logicalIndex(v);
        if (table_view_->isColumnHidden(col)) {
            continue;
        }
        const int idx = static_cast<int>(cols.size());
        cols.push_back(col);
        if (is_fixed_col(col)) {
            target.push_back(fixed_width_for(col));
            fixed_indices.push_back(idx);
        } else {
            target.push_back(min_var_width(col));
            if (col == PaperTableModel::ColTitle) {
                title_var_pos = static_cast<int>(var_indices.size());
            }
            var_indices.push_back(idx);
        }
    }

    if (cols.empty()) {
        return;
    }

    int fixed_sum = 0;
    for (int idx : fixed_indices) {
        fixed_sum += target[idx];
    }

    // Measure average character count for each visible variable column across the library
    // (capped to a fast sample so large libraries stay instantaneous).
    const int row_count = model_->rowCount();
    const int sample_n = std::min(row_count, 500);
    std::vector<double> weights(var_indices.size(), 0.0);
    if (!var_indices.empty()) {
        std::vector<double> sum_chars(var_indices.size(), 0.0);
        std::vector<int> non_empty(var_indices.size(), 0);
        for (int r = 0; r < sample_n; ++r) {
            const Paper* p = model_->paper_at(r);
            if (p == nullptr) {
                continue;
            }
            for (std::size_t j = 0; j < var_indices.size(); ++j) {
                const int col = cols[var_indices[j]];
                int len = 0;
                if (col == PaperTableModel::ColAuthors) {
                    len = p->authors.size();
                } else if (col == PaperTableModel::ColTitle) {
                    len = p->title.size();
                } else if (col == PaperTableModel::ColVenue) {
                    len = p->venue.size();
                }
                if (len > 0) {
                    sum_chars[j] += static_cast<double>(len);
                    ++non_empty[j];
                }
            }
        }
        for (std::size_t j = 0; j < var_indices.size(); ++j) {
            const int col = cols[var_indices[j]];
            const double avg = (non_empty[j] > 0) ? (sum_chars[j] / non_empty[j])
                                                  : fallback_avg_chars(col);
            // Clamp extreme outliers so one noisy column can't starve the others.
            weights[j] = std::clamp(avg, 6.0, 90.0);
        }
    }

    int min_var_sum = 0;
    for (int idx : var_indices) {
        min_var_sum += target[idx];
    }

    if (fixed_sum + min_var_sum >= avail) {
        // Very narrow viewport: scale everything down proportionally from its desired minimum
        // so there is still no horizontal scrollbar.
        const int total_base = std::max(1, fixed_sum + min_var_sum);
        const int floor_w = std::min(32, avail / static_cast<int>(cols.size()));
        int assigned = 0;
        for (std::size_t i = 0; i < cols.size(); ++i) {
            const int scaled = static_cast<int>(
                (static_cast<qint64>(target[i]) * avail) / total_base);
            target[i] = std::max(floor_w, scaled);
            assigned += target[i];
        }
        int diff = avail - assigned;
        const int rem_idx = (title_var_pos >= 0) ? var_indices[title_var_pos]
                                                 : static_cast<int>(cols.size()) - 1;
        target[rem_idx] = std::max(floor_w, target[rem_idx] + diff);
    } else if (!var_indices.empty()) {
        // Give fixed columns their exact width and distribute remaining width to variable columns
        // proportionally to their average character length.
        const int remaining = avail - fixed_sum;
        double weight_sum = 0.0;
        for (double w : weights) {
            weight_sum += w;
        }
        weight_sum = std::max(1.0, weight_sum);

        std::vector<int> mins(var_indices.size(), 0);
        std::vector<int> var_w(var_indices.size(), 0);
        int assigned = 0;
        for (std::size_t j = 0; j < var_indices.size(); ++j) {
            mins[j] = target[var_indices[j]];
            const int ideal = static_cast<int>(std::lround((weights[j] / weight_sum) * remaining));
            var_w[j] = std::max(mins[j], ideal);
            assigned += var_w[j];
        }

        // If min-clamping pushed total above remaining, trim from columns with slack.
        int diff = remaining - assigned;
        if (diff < 0) {
            int need_trim = -diff;
            while (need_trim > 0) {
                int total_slack = 0;
                for (std::size_t j = 0; j < var_indices.size(); ++j) {
                    total_slack += std::max(0, var_w[j] - mins[j]);
                }
                if (total_slack <= 0) {
                    break;
                }
                int trimmed = 0;
                for (std::size_t j = 0; j < var_indices.size() && need_trim > 0; ++j) {
                    const int slack = std::max(0, var_w[j] - mins[j]);
                    if (slack <= 0) {
                        continue;
                    }
                    const int cut = std::min(slack, std::max(1, (slack * need_trim) / total_slack));
                    var_w[j] -= cut;
                    trimmed += cut;
                    need_trim -= cut;
                }
                if (trimmed == 0) {
                    break;
                }
            }
        } else if (diff > 0) {
            const int rem_pos = (title_var_pos >= 0) ? title_var_pos
                                                     : static_cast<int>(var_indices.size()) - 1;
            var_w[rem_pos] += diff;
        }

        for (std::size_t j = 0; j < var_indices.size(); ++j) {
            target[var_indices[j]] = var_w[j];
        }
    }

    fitting_columns_ = true;
    const bool prev_stretch = header->stretchLastSection();
    header->setStretchLastSection(false);
    for (std::size_t i = 0; i < cols.size(); ++i) {
        table_view_->setColumnWidth(cols[i], target[i]);
    }
    header->setStretchLastSection(prev_stretch);
    fitting_columns_ = false;

    if (schedule_save) {
        schedule_layout_save();
    }
}

void MainWindow::show_header_context_menu(const QPoint& pos) {
    if (table_view_ == nullptr || table_view_->horizontalHeader() == nullptr) {
        return;
    }
    QHeaderView* header = table_view_->horizontalHeader();
    QMenu menu(this);
    QAction* fit_action = menu.addAction(QStringLiteral("Fit Columns to Width"));
    QAction* chosen = menu.exec(header->mapToGlobal(pos));
    if (chosen == fit_action) {
        fit_columns_to_width(true);
    }
}

void MainWindow::restore_open_tabs() {
    if (settings_.open_pdf_tabs.empty()) {
        return;
    }

    const int desired_active = settings_.active_tab_index;
    for (const SavedPdfTab& saved : settings_.open_pdf_tabs) {
        const QString resolved = expand_home_path(saved.file_path);
        if (resolved.isEmpty() || !QFileInfo::exists(resolved)) {
            continue;
        }
        create_or_focus_pdf_tab(saved.doc_id, saved.title, saved.file_path, false);
    }

    if (desired_active >= 0 && desired_active < workspace_tabs_->count()) {
        workspace_tabs_->setCurrentIndex(desired_active);
    }
}

void MainWindow::schedule_layout_save() {
    if (!restoring_layout_ && layout_save_timer_ != nullptr) {
        layout_save_timer_->start();
    }
}

void MainWindow::capture_layout_into_settings() {
    settings_.window.fullscreen = isFullScreen();
    settings_.window.maximized = isMaximized();
    if (QScreen* scr = screen() ? screen() : (windowHandle() ? windowHandle()->screen() : nullptr)) {
        settings_.window.screen_name = scr->name();
    }
    if (!isMaximized() && !isFullScreen()) {
        if (width() >= 480 && height() >= 320) {
            settings_.window.x = pos().x();
            settings_.window.y = pos().y();
            settings_.window.width = width();
            settings_.window.height = height();
        }
    } else {
        const QRect norm = normalGeometry();
        if (norm.isValid() && norm.width() >= 480 && norm.height() >= 320) {
            settings_.window.x = norm.x();
            settings_.window.y = norm.y();
            settings_.window.width = norm.width();
            settings_.window.height = norm.height();
        }
    }

    settings_.column_widths.clear();
    settings_.column_widths.reserve(kPersistentColumns.size());
    for (int col : kPersistentColumns) {
        settings_.column_widths.push_back(std::max(32, table_view_->columnWidth(col)));
    }

    if (library_dock_host_ != nullptr) {
        settings_.library_dock_state = library_dock_host_->saveState();
    }
    if (map_tab_ != nullptr) {
        settings_.topic_map_dock_state = map_tab_->save_dock_state();
        settings_.topic_map_state = map_tab_->save_view_state();
    }

    if (db_ && table_view_ != nullptr && model_ != nullptr) {
        LibraryViewState ls;
        if (const int cur = selected_row(); cur >= 0) {
            if (const Paper* p = model_->paper_at(cur); p != nullptr) {
                ls.selected_doc_id = p->id;
            }
        }
        if (QScrollBar* vbar = table_view_->verticalScrollBar()) {
            if (pending_initial_scroll_y_.has_value()) {
                ls.scroll_y = *pending_initial_scroll_y_;
            } else {
                ls.scroll_y = std::max(0, vbar->value());
            }
        }
        if (QScrollBar* hbar = table_view_->horizontalScrollBar()) {
            if (pending_initial_scroll_y_.has_value() &&
                settings_.library_state.scroll_x.has_value()) {
                ls.scroll_x = *settings_.library_state.scroll_x;
            } else {
                ls.scroll_x = std::max(0, hbar->value());
            }
        }
        if (inspector_tabs_ != nullptr) {
            ls.inspector_tab_index = std::max(0, inspector_tabs_->currentIndex());
        }
        if (QHeaderView* header = table_view_->horizontalHeader();
            header != nullptr && header->isSortIndicatorShown()) {
            const int col = header->sortIndicatorSection();
            if (col > PaperTableModel::ColSimilarity && col < PaperTableModel::ColCount) {
                ls.sort_column = col;
                ls.sort_ascending = (header->sortIndicatorOrder() == Qt::AscendingOrder);
            }
        }
        if (search_edit_ != nullptr) {
            ls.search_query = search_edit_->text();
        }
        if (unresolved_btn_ != nullptr) {
            ls.unresolved_filter = unresolved_btn_->isChecked();
        }
        if (unembedded_btn_ != nullptr) {
            ls.unembedded_filter = unembedded_btn_->isChecked();
        }
        settings_.library_state = std::move(ls);
    }

    settings_.open_pdf_tabs.clear();
    if (workspace_tabs_ != nullptr) {
        for (int i = workspace_tabs_->pdf_tab_offset(); i < workspace_tabs_->count(); ++i) {
            if (const auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(i))) {
                settings_.pdf_positions[pdf_tab->doc_id().toUtf8().toStdString()] =
                    pdf_tab->reading_state();
                settings_.open_pdf_tabs.push_back(SavedPdfTab{
                    pdf_tab->doc_id(),
                    pdf_tab->title(),
                    pdf_tab->file_path(),
                });
            }
        }
        // Family tree tabs are not restored, so leave them out of the saved position.
        int active = workspace_tabs_->currentIndex();
        if (qobject_cast<FamilyTreeTab*>(workspace_tabs_->currentWidget()) != nullptr) {
            active = 0;
        } else {
            for (int i = workspace_tabs_->pdf_tab_offset(); i < workspace_tabs_->currentIndex(); ++i) {
                if (qobject_cast<FamilyTreeTab*>(workspace_tabs_->widget(i)) != nullptr) {
                    --active;
                }
            }
        }
        settings_.active_tab_index = active;
    }
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
        for (const QUrl& url : event->mimeData()->urls()) {
            if (!url.isLocalFile()) {
                continue;
            }
            const QFileInfo fi(url.toLocalFile());
            const QString ext = fi.suffix().toLower();
            if (fi.isDir() || ext == QLatin1String("pdf") || ext == QLatin1String("djvu") ||
                ext == QLatin1String("djv")) {
                event->acceptProposedAction();
                return;
            }
        }
    }
    QMainWindow::dragEnterEvent(event);
}

void MainWindow::dropEvent(QDropEvent* event) {
    QStringList paths;
    if (event->mimeData() != nullptr && event->mimeData()->hasUrls()) {
        for (const QUrl& url : event->mimeData()->urls()) {
            if (!url.isLocalFile()) {
                continue;
            }
            const QString local = url.toLocalFile();
            const QFileInfo fi(local);
            const QString ext = fi.suffix().toLower();
            if (fi.isDir() || ext == QLatin1String("pdf") || ext == QLatin1String("djvu") ||
                ext == QLatin1String("djv")) {
                paths.push_back(local);
            }
        }
    }
    if (!paths.isEmpty()) {
        const bool shift_held = (event->modifiers() & Qt::ShiftModifier) != 0;
        if (shift_held) {
            bool opened_any = false;
            for (const QString& local : paths) {
                const QFileInfo fi(local);
                if (fi.isFile()) {
                    open_standalone_file(local, !opened_any);
                    opened_any = true;
                }
            }
            if (opened_any) {
                event->acceptProposedAction();
                return;
            }
        }
        if (import_activity_ != nullptr) {
            import_activity_->import_paths(paths, /*move_files=*/false);
            event->acceptProposedAction();
            return;
        }
    }
    QMainWindow::dropEvent(event);
}

void MainWindow::open_file_dialog() {
    const QStringList files = QFileDialog::getOpenFileNames(
        nullptr, QStringLiteral("Open File (Without Importing)"), QString(),
        QStringLiteral("Documents (*.pdf *.djvu *.djv);;All Files (*)"));
    for (int i = 0; i < files.size(); ++i) {
        open_standalone_file(files.at(i), /*switch_to_tab=*/(i == 0));
    }
}

void MainWindow::open_standalone_file(const QString& file_path, bool switch_to_tab) {
    const QString expanded = expand_home_path(file_path);
    const QFileInfo fi(expanded);
    if (!fi.exists() || !fi.isFile()) {
        statusBar()->showMessage(QStringLiteral("File not found: %1").arg(expanded), 5000);
        return;
    }
    const QString doc_id = PdfViewerTab::standalone_doc_id(expanded);
    const QString canonical =
        fi.canonicalFilePath().isEmpty() ? fi.absoluteFilePath() : fi.canonicalFilePath();
    const QString tab_title = fi.fileName().isEmpty() ? canonical : fi.fileName();
    create_or_focus_pdf_tab(doc_id, tab_title, canonical, switch_to_tab);
}

void MainWindow::import_pdfs_dialog() {
    const QStringList files = QFileDialog::getOpenFileNames(
        nullptr, QStringLiteral("Import File(s) (Copy to Library)"), QString(),
        QStringLiteral("Documents (*.pdf *.djvu *.djv);;All Files (*)"));
    if (!files.isEmpty() && import_activity_ != nullptr) {
        import_activity_->import_paths(files, /*move_files=*/false);
    }
}

void MainWindow::import_folder_dialog() {
    const QString dir = QFileDialog::getExistingDirectory(
        nullptr, QStringLiteral("Import Folder (Copy to Library)"));
    if (!dir.isEmpty() && import_activity_ != nullptr) {
        import_activity_->import_paths({dir}, /*move_files=*/false);
    }
}

void MainWindow::import_bibtex_dialog() {
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Import from BibTeX"));
    dialog.setMinimumSize(540, 230);
    dialog.resize(580, 245);

    auto* outer = new QVBoxLayout(&dialog);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);
    outer->addWidget(make_dialog_title_bar(&dialog, QStringLiteral("Import from BibTeX")));

    auto* layout = new QVBoxLayout();
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(14);
    outer->addLayout(layout, 1);

    auto* form = new QFormLayout();
    form->setHorizontalSpacing(12);
    form->setVerticalSpacing(12);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);

    auto* path_row = new QHBoxLayout();
    path_row->setSpacing(8);
    auto* path_edit = new QLineEdit(&dialog);
    path_edit->setPlaceholderText(QStringLiteral("Path to .bib file..."));
    path_edit->setMinimumHeight(30);
    const QString default_bib = QDir::home().filePath(QStringLiteral("Articles/library.bib"));
    if (QFileInfo::exists(default_bib)) {
        path_edit->setText(default_bib);
    }
    auto* browse_btn = new QPushButton(QStringLiteral("Browse..."), &dialog);
    browse_btn->setMinimumHeight(30);
    path_row->addWidget(path_edit, 1);
    path_row->addWidget(browse_btn);
    form->addRow(QStringLiteral("BibTeX file:"), path_row);

    auto* groups_check = new QCheckBox(QStringLiteral("Import groups as tags"), &dialog);
    groups_check->setMinimumHeight(24);
    form->addRow(QString(), groups_check);

    layout->addLayout(form);

    auto* note_label = new QLabel(
        QStringLiteral("Imports metadata-only entries (skipping entries with an existing local "
                       "PDF and entries already in your Mouse library)."),
        &dialog);
    note_label->setWordWrap(true);
    layout->addWidget(note_label);

    layout->addStretch(1);

    auto* buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    QPushButton* import_btn = buttons->button(QDialogButtonBox::Ok);
    import_btn->setText(QStringLiteral("Import"));
    import_btn->setEnabled(!path_edit->text().trimmed().isEmpty());
    layout->addWidget(buttons);

    QObject::connect(browse_btn, &QPushButton::clicked, &dialog, [&dialog, path_edit]() {
        const QString start_dir = path_edit->text().isEmpty()
                                      ? QDir::homePath()
                                      : QFileInfo(path_edit->text()).absolutePath();
        const QString chosen = QFileDialog::getOpenFileName(
            nullptr, QStringLiteral("Select BibTeX File"), start_dir,
            QStringLiteral("BibTeX Files (*.bib);;All Files (*)"));
        if (!chosen.isEmpty()) {
            path_edit->setText(chosen);
        }
    });
    QObject::connect(path_edit, &QLineEdit::textChanged, &dialog, [import_btn](const QString& t) {
        import_btn->setEnabled(!t.trimmed().isEmpty());
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() == QDialog::Accepted && import_activity_ != nullptr) {
        import_activity_->import_bibtex(path_edit->text().trimmed(), groups_check->isChecked());
    }
}

void MainWindow::add_by_identifier_dialog() {
    bool ok = false;
    const QString query = QInputDialog::getText(
        this, QStringLiteral("Add Document by DOI, arXiv, or ISBN"),
        QStringLiteral("Enter a DOI (10.1038/...), arXiv ID/URL (1706.03762), or ISBN:"),
        QLineEdit::Normal, QString(), &ok);
    if (ok && !query.trimmed().isEmpty() && import_activity_ != nullptr) {
        import_activity_->add_by_identifier(query.trimmed());
    }
}

void MainWindow::sync_inbox() {
    if (import_activity_ != nullptr) {
        import_activity_->sync_inbox();
    }
}

void MainWindow::attach_or_relocate_file_for_row(int row, bool relocate_mode) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr) {
        return;
    }
    const QString paper_id = paper->id;
    const QString paper_title = paper->title;
    const QString old_path = paper->file_path;

    const QString title = relocate_mode ? QStringLiteral("Relocate Missing File")
                                        : QStringLiteral("Attach PDF / DjVu");
    const QString chosen = QFileDialog::getOpenFileName(
        nullptr, title, QString(), QStringLiteral("Documents (*.pdf *.djvu *.djv);;All Files (*)"));
    if (chosen.isEmpty()) {
        return;
    }
    const auto res = Database::update_document_file_path(
        db_path_, paper_id.toUtf8().toStdString(), chosen.toStdString(), old_path.toStdString());
    if (!res) {
        QMessageBox::warning(this, title, QString::fromStdString(res.error()));
        return;
    }
    reload_database();
    statusBar()->showMessage(
        relocate_mode ? QStringLiteral("Relinked file for \"%1\"").arg(paper_title)
                      : QStringLiteral("Attached file to \"%1\"").arg(paper_title),
        3500);
}

QString MainWindow::rename_document_to_canonical(const QString& doc_id,
                                                 bool only_if_managed,
                                                 bool show_dialogs) {
    if (!db_ || doc_id.isEmpty()) {
        return {};
    }
    const auto details_res = db_->get_paper_details(doc_id.toUtf8().toStdString());
    if (!details_res || !details_res->has_value()) {
        return {};
    }
    const PaperDetails& details = **details_res;
    const QString current = expand_home_path(details.file_path);
    if (current.isEmpty() || !QFileInfo::exists(current)) {
        if (show_dialogs) {
            statusBar()->showMessage(QStringLiteral("No local file found to rename."), 3500);
        }
        return {};
    }

    const LibraryConfig cfg = load_library_config();
    if (only_if_managed && !is_path_inside_library_dir(current, cfg.library_dir)) {
        return {};
    }

    const QFileInfo fi(current);
    const QString ext = fi.suffix().toLower();
    const QString desired = format_canonical_filename(
        details.authors, details.has_et_al, details.year, details.title, cfg.filename_template, ext,
        fi.fileName());
    if (desired.isEmpty()) {
        if (show_dialogs) {
            statusBar()->showMessage(QStringLiteral("Metadata is too sparse to build a filename."),
                                     3500);
        }
        return {};
    }

    const QString dest = resolve_collision_safe_path(fi.absolutePath(), desired, current);
    if (QDir::cleanPath(dest) == QDir::cleanPath(current)) {
        if (show_dialogs) {
            statusBar()->showMessage(QStringLiteral("Filename already matches metadata."), 2500);
        }
        return {};
    }

    if (!QFile::rename(current, dest)) {
        if (show_dialogs) {
            QMessageBox::warning(this, QStringLiteral("Rename Failed"),
                                 QStringLiteral("Could not rename\n%1\nto\n%2").arg(current, dest));
        }
        return {};
    }

    const auto res = Database::update_document_file_path(
        db_path_, doc_id.toUtf8().toStdString(), dest.toStdString(),
        details.file_path.toStdString());
    if (!res) {
        QFile::rename(dest, current);  // rollback
        if (show_dialogs) {
            QMessageBox::warning(this, QStringLiteral("Database Update Failed"),
                                 QString::fromStdString(res.error()));
        }
        return {};
    }

    // Keep any open PDF viewer tab for this document pointed at the renamed path.
    if (workspace_tabs_ != nullptr) {
        for (int i = 0; i < workspace_tabs_->count(); ++i) {
            if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(i))) {
                if (pdf_tab->doc_id() == doc_id) {
                    pdf_tab->update_file_path(dest, details.title);
                }
            }
        }
    }

    return QFileInfo(dest).fileName();
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (layout_save_timer_ != nullptr) {
        layout_save_timer_->stop();
    }
    capture_layout_into_settings();
    persist_settings();
    QMainWindow::closeEvent(event);
}

void MainWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    if (completer_popup_ != nullptr && completer_popup_->isVisible()) {
        completer_popup_->reposition(search_edit_);
    }
    if (filter_popover_ != nullptr && filter_popover_->isVisible()) {
        filter_popover_->reposition(add_filter_btn_);
    }
    if (!restoring_layout_ && isVisible()) {
        schedule_layout_save();
    }
}

void MainWindow::moveEvent(QMoveEvent* event) {
    QMainWindow::moveEvent(event);
    if (!restoring_layout_ && isVisible()) {
        schedule_layout_save();
    }
}

void MainWindow::persist_settings() {
    if (!save_settings(settings_path_, settings_)) {
        statusBar()->showMessage(
            QStringLiteral("Failed to save settings to %1")
                .arg(QString::fromStdString(settings_path_.string())),
            3000);
    }
}

void MainWindow::clear_inspector() {
    details_widget_->clear();
    references_widget_->clear();
    inspector_tabs_->setTabText(1, QStringLiteral("References"));
    thumbnail_widget_->clear();
    last_inspected_key_.clear();
}

void MainWindow::update_inspector_for_row(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr || !db_) {
        clear_inspector();
        return;
    }

    const QString query_text = search_edit_->text().trimmed();
    const std::uint64_t ai_gen =
        ai_search_gen_ ? ai_search_gen_->load(std::memory_order_relaxed) : 0;
    const QString inspector_key =
        paper->id + QLatin1Char('\n') + paper->file_path + QLatin1Char('\n') + query_text +
        QLatin1Char('\n') + QString::number(static_cast<int>(relation_mode_)) + QLatin1Char('\n') +
        QString::number(ai_gen) + QLatin1Char('\n') + QString::number(ai_synthesis_rev_);
    if (last_inspected_key_ == inspector_key) {
        return;
    }
    last_inspected_key_ = inspector_key;

    const std::string id_utf8 = paper->id.toUtf8().toStdString();
    thumbnail_widget_->set_paper(paper->id, paper->file_path);
    thumbnail_widget_->set_files(paper->id, db_->get_paper_files(id_utf8));

    auto details_res = db_->get_paper_details(id_utf8);
    if (details_res && details_res->has_value()) {
        details_widget_->set_details(**details_res);
    } else {
        details_widget_->clear();
    }

    if (relation_mode_ == RelationMode::AiSearch) {
        const std::vector<AiChunkMatch> empty_chunks;
        const auto ch_it = ai_chunk_matches_.find(id_utf8);
        const auto reason_it = ai_paper_reasons_.find(id_utf8);
        const QString reason = (reason_it != ai_paper_reasons_.end()) ? reason_it->second : QString{};
        const auto snippets = Database::build_ai_chunk_snippets(
            ch_it != ai_chunk_matches_.end() ? ch_it->second : empty_chunks,
            ai_lexical_terms_, reason);
        details_widget_->set_snippets(snippets);
    } else if (relation_mode_ == RelationMode::None && !query_text.isEmpty()) {
        const auto snippets = db_->get_search_snippets(
            id_utf8, query_text.toUtf8().toStdString(), kDefaultLibrarySearchFields, 100);
        details_widget_->set_snippets(snippets);
    } else {
        details_widget_->set_snippets({});
    }

    auto refs_res = db_->get_paper_references(id_utf8);
    if (refs_res) {
        const auto count = refs_res->size();
        references_widget_->set_references(std::move(*refs_res));
        inspector_tabs_->setTabText(1, count > 0
                                           ? QStringLiteral("References (%1)").arg(count)
                                           : QStringLiteral("References"));
    } else {
        references_widget_->clear();
        inspector_tabs_->setTabText(1, QStringLiteral("References"));
    }
}

void MainWindow::show_similar_for_row(int row) {
    if (row >= 0) {
        show_similar_for_rows({row});
    }
}

void MainWindow::show_similar_for_rows(const std::vector<int>& rows) {
    if (!db_ || rows.empty()) {
        return;
    }

    std::vector<std::string> doc_ids;
    QString first_id;
    QString first_title;
    QString first_label;
    for (int row : rows) {
        if (const Paper* p = model_->paper_at(row)) {
            if (first_id.isEmpty()) {
                first_id = p->id;
                first_title = p->title;
                first_label = format_author_year_for_banner(*p);
            }
            doc_ids.push_back(p->id.toUtf8().toStdString());
        }
    }
    if (doc_ids.empty()) {
        return;
    }

    const auto t0 = std::chrono::steady_clock::now();
    auto res = db_->find_similar_multi(doc_ids);
    const auto t1 = std::chrono::steady_clock::now();
    if (!res) {
        statusBar()->showMessage(QString::fromStdString(res.error()), 4000);
        return;
    }

    const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const QString mode_tag = res->used_embeddings
                                 ? QStringLiteral("mean-centered embeddings")
                                 : QStringLiteral("lexical keyword match");

    QString banner;
    if (doc_ids.size() == 1) {
        banner = QStringLiteral("Similar to: %1 (%2)").arg(first_label, mode_tag);
    } else {
        const QString seed_note = res->used_embeddings
                                      ? QStringLiteral("%1/%2 embedded seeds, %3")
                                            .arg(res->used_seed_count)
                                            .arg(doc_ids.size())
                                            .arg(mode_tag)
                                      : mode_tag;
        banner = QStringLiteral("Similar to centroid of %1 documents (%2)")
                     .arg(doc_ids.size())
                     .arg(seed_note);
    }

    QString coverage;
    if (res->used_embeddings) {
        if (res->unembedded_count > 0) {
            coverage = QStringLiteral("%1 scored, %2 unembedded")
                           .arg(res->scored_count)
                           .arg(res->unembedded_count);
        } else {
            coverage = QStringLiteral("%1 scored").arg(res->scored_count);
        }
    } else {
        coverage = QStringLiteral("%1 lexical hits").arg(res->scored_count);
    }

    const QString status = QStringLiteral("%1 (%2)  |  %3 ms  |  %4")
                               .arg(mode_tag, coverage)
                               .arg(elapsed_ms, 0, 'f', 1)
                               .arg(QString::fromStdString(db_path_.string()));

    const QString mode_prop =
        res->used_embeddings ? QStringLiteral("ai") : QStringLiteral("lexical");
    const QString badge_text = res->used_embeddings ? QStringLiteral("AI EMBEDDINGS")
                                                    : QStringLiteral("LEXICAL FALLBACK");
    const QString metric_header =
        res->used_embeddings ? QStringLiteral("AI Sim") : QStringLiteral("Lexical");

    apply_relation_results(RelationMode::Similar, first_id, first_title, std::move(res->papers),
                           true, metric_header, mode_prop, badge_text, banner, status);
}

void MainWindow::show_references_for_row(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr || !db_) {
        return;
    }

    const QString anchor_id = paper->id;
    const QString anchor_title = paper->title;

    const auto t0 = std::chrono::steady_clock::now();
    auto res = db_->find_references_in_library(anchor_id.toUtf8().toStdString());
    const auto t1 = std::chrono::steady_clock::now();
    if (!res) {
        statusBar()->showMessage(QString::fromStdString(res.error()), 4000);
        return;
    }

    const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const QString banner =
        QStringLiteral("References in library (%1): %2")
            .arg(res->size())
            .arg(truncate_for_banner(anchor_title));
    const QString status = QStringLiteral("%1 references in library  |  %2 ms  |  %3")
                               .arg(res->size())
                               .arg(elapsed_ms, 0, 'f', 1)
                               .arg(QString::fromStdString(db_path_.string()));

    apply_relation_results(RelationMode::References, anchor_id, anchor_title, std::move(*res),
                           false, QStringLiteral("Sim"), QStringLiteral("citation"),
                           QStringLiteral("CITATIONS"), banner, status);
}

void MainWindow::show_cited_by_for_row(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr || !db_) {
        return;
    }

    const QString anchor_id = paper->id;
    const QString anchor_title = paper->title;

    const auto t0 = std::chrono::steady_clock::now();
    auto res = db_->find_cited_by_in_library(anchor_id.toUtf8().toStdString());
    const auto t1 = std::chrono::steady_clock::now();
    if (!res) {
        statusBar()->showMessage(QString::fromStdString(res.error()), 4000);
        return;
    }

    const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const QString banner =
        QStringLiteral("Cited by in library (%1): %2")
            .arg(res->size())
            .arg(truncate_for_banner(anchor_title));
    const QString status = QStringLiteral("%1 citing documents in library  |  %2 ms  |  %3")
                               .arg(res->size())
                               .arg(elapsed_ms, 0, 'f', 1)
                               .arg(QString::fromStdString(db_path_.string()));

    apply_relation_results(RelationMode::CitedBy, anchor_id, anchor_title, std::move(*res), false,
                           QStringLiteral("Sim"), QStringLiteral("citation"),
                           QStringLiteral("CITATIONS"), banner, status);
}

void MainWindow::show_bibliographic_coupling_for_row(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr || !db_) {
        return;
    }

    const QString anchor_id = paper->id;
    const QString anchor_title = paper->title;
    const QString anchor_label = format_author_year_for_banner(*paper);

    const auto t0 = std::chrono::steady_clock::now();
    auto res = db_->find_bibliographic_coupling(anchor_id.toUtf8().toStdString());
    const auto t1 = std::chrono::steady_clock::now();
    if (!res) {
        statusBar()->showMessage(QString::fromStdString(res.error()), 4000);
        return;
    }

    const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const QString banner =
        QStringLiteral("Shares references with (%1 documents): %2")
            .arg(res->size())
            .arg(anchor_label);
    const QString status = QStringLiteral("%1 documents sharing references  |  %2 ms  |  %3")
                               .arg(res->size())
                               .arg(elapsed_ms, 0, 'f', 1)
                               .arg(QString::fromStdString(db_path_.string()));

    apply_relation_results(RelationMode::BibliographicCoupling, anchor_id, anchor_title,
                           std::move(*res), true, QStringLiteral("Shared"),
                           QStringLiteral("citation"), QStringLiteral("CITATIONS"), banner, status);
}

void MainWindow::show_co_cited_for_row(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr || !db_) {
        return;
    }

    const QString anchor_id = paper->id;
    const QString anchor_title = paper->title;

    const auto t0 = std::chrono::steady_clock::now();
    auto res = db_->find_co_cited(anchor_id.toUtf8().toStdString());
    const auto t1 = std::chrono::steady_clock::now();
    if (!res) {
        statusBar()->showMessage(QString::fromStdString(res.error()), 4000);
        return;
    }

    const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    const QString banner =
        QStringLiteral("Co-cited in library (%1 documents): %2")
            .arg(res->size())
            .arg(truncate_for_banner(anchor_title));
    const QString status = QStringLiteral("%1 co-cited documents  |  %2 ms  |  %3")
                               .arg(res->size())
                               .arg(elapsed_ms, 0, 'f', 1)
                               .arg(QString::fromStdString(db_path_.string()));

    apply_relation_results(RelationMode::CoCited, anchor_id, anchor_title, std::move(*res), true,
                           QStringLiteral("Co-cited"), QStringLiteral("citation"),
                           QStringLiteral("CITATIONS"), banner, status);
}

void MainWindow::reset_relation_banner() {
    if (ai_search_gen_) {
        ai_search_gen_->fetch_add(1, std::memory_order_relaxed);
    }
    if (gemini_client_ != nullptr) {
        gemini_client_->cancel_all();
    }
    ai_chunk_matches_.clear();
    ai_paper_reasons_.clear();
    ai_lexical_terms_.clear();

    relation_mode_ = RelationMode::None;
    relation_anchor_id_.clear();
    relation_anchor_title_.clear();
    if (ai_answer_label_ != nullptr) {
        ai_answer_label_->clear();
        ai_answer_label_->hide();
    }
    if (relation_banner_ != nullptr) {
        relation_banner_->hide();
    }
    if (model_ != nullptr) {
        model_->set_metric_header(QStringLiteral("Sim"));
    }
    if (table_view_ != nullptr) {
        table_view_->setColumnHidden(PaperTableModel::ColSimilarity, true);
    }
}

void MainWindow::apply_relation_results(RelationMode mode,
                                        const QString& anchor_id,
                                        const QString& anchor_title,
                                        std::vector<Paper> papers,
                                        bool show_metric_col,
                                        const QString& metric_header,
                                        const QString& mode_prop,
                                        const QString& badge_text,
                                        const QString& banner_text,
                                        const QString& status_text) {
    if (search_gen_) {
        search_gen_->fetch_add(1, std::memory_order_relaxed);
    }
    focus_table_on_search_done_ = false;
    relation_mode_ = mode;
    relation_anchor_id_ = anchor_id;
    relation_anchor_title_ = anchor_title;

    relation_banner_->setProperty("mode", mode_prop);
    if (relation_mode_badge_ != nullptr) {
        relation_mode_badge_->setProperty("mode", mode_prop);
        relation_mode_badge_->setText(badge_text);
        repolish_widget(relation_mode_badge_);
    }
    relation_label_->setText(banner_text);
    repolish_widget(relation_banner_);
    relation_banner_->show();
    model_->set_metric_header(metric_header);
    table_view_->setColumnHidden(PaperTableModel::ColSimilarity, !show_metric_col);
    table_view_->horizontalHeader()->setSortIndicatorShown(false);

    const auto count = papers.size();
    model_->set_papers(std::move(papers));
    sync_library_filter_to_map();
    if (count > 0) {
        const QScopedValueRollback<bool> nav_guard(suppress_paper_nav_record_, true);
        table_view_->selectRow(0);
        update_inspector_for_row(0);
    } else {
        clear_inspector();
    }
    update_merge_action_state();

    statusBar()->showMessage(status_text);
}

void MainWindow::sync_library_filter_to_map() {
    if (map_tab_ == nullptr || model_ == nullptr) {
        return;
    }
    const QString query = (search_edit_ != nullptr) ? search_edit_->text().trimmed() : QString();
    const bool unresolved_only = (unresolved_btn_ != nullptr) && unresolved_btn_->isChecked();
    const bool unembedded_only = (unembedded_btn_ != nullptr) && unembedded_btn_->isChecked();
    const bool has_relation = (relation_mode_ != RelationMode::None);
    const bool active =
        !query.isEmpty() || unresolved_only || unembedded_only || has_relation || ai_search_mode_;
    if (!active) {
        map_tab_->set_library_filter(false, {}, {});
        return;
    }

    QSet<QString> ids;
    const int n = model_->rowCount();
    ids.reserve(n);
    for (int r = 0; r < n; ++r) {
        if (const Paper* p = model_->paper_at(r); p != nullptr && !p->id.isEmpty()) {
            ids.insert(p->id);
        }
    }

    QStringList parts;
    if (has_relation && relation_mode_badge_ != nullptr && !relation_mode_badge_->text().isEmpty()) {
        parts.push_back(relation_mode_badge_->text());
    }
    if (!query.isEmpty()) {
        parts.push_back(query);
    }
    if (unresolved_only) {
        parts.push_back(QStringLiteral("Needs Review"));
    }
    if (unembedded_only) {
        parts.push_back(QStringLiteral("Needs Embed"));
    }
    map_tab_->set_library_filter(true, ids, parts.join(QStringLiteral(" · ")));
}

void MainWindow::clear_relation_mode() {
    focus_table_on_search_done_ = false;
    reset_relation_banner();
    run_query();
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
    if (event != nullptr && watched != nullptr && watched->isWidgetType() &&
        (event->type() == QEvent::MouseMove || event->type() == QEvent::MouseButtonPress)) {
        auto* w = static_cast<QWidget*>(watched);
        QWidget* win = w->window();
        // Never hijack clicks/hovers on the frameless window control buttons (min/max/close).
        const QWidget* corner =
            (menuBar() != nullptr) ? menuBar()->cornerWidget(Qt::TopRightCorner) : nullptr;
        const bool on_window_controls =
            (corner != nullptr && (w == corner || corner->isAncestorOf(w)));
        // Only handle edge resize for MainWindow itself; frameless QDialogs manage their own
        // drag/resize via make_dialog_title_bar() in theme.cpp.
        if (win == this && !on_window_controls && !win->isMaximized() && !win->isFullScreen()) {
            const auto* mouse_ev = static_cast<const QMouseEvent*>(event);
            const QPoint win_pos = w->mapTo(win, mouse_ev->position().toPoint());
            constexpr int kBorder = 6;
            constexpr int kTopBorder = 3;
            Qt::Edges edges;
            if (win_pos.x() <= kBorder) edges |= Qt::LeftEdge;
            if (win_pos.x() >= win->width() - kBorder) edges |= Qt::RightEdge;
            if (win_pos.y() <= kTopBorder) edges |= Qt::TopEdge;
            if (win_pos.y() >= win->height() - kBorder) edges |= Qt::BottomEdge;

            if (event->type() == QEvent::MouseButtonPress) {
                if (mouse_ev->button() == Qt::LeftButton && edges != Qt::Edges{} &&
                    win->windowHandle() != nullptr) {
                    title_drag_pending_ = false;
                    win->windowHandle()->startSystemResize(edges);
                    return true;
                }
            } else if (!title_drag_pending_ && mouse_ev->buttons() == Qt::NoButton) {
                if (edges != Qt::Edges{}) {
                    const bool left = edges.testFlag(Qt::LeftEdge);
                    const bool right = edges.testFlag(Qt::RightEdge);
                    const bool top = edges.testFlag(Qt::TopEdge);
                    const bool bottom = edges.testFlag(Qt::BottomEdge);
                    Qt::CursorShape shape = Qt::SizeHorCursor;
                    if ((left && top) || (right && bottom)) {
                        shape = Qt::SizeFDiagCursor;
                    } else if ((right && top) || (left && bottom)) {
                        shape = Qt::SizeBDiagCursor;
                    } else if (left || right) {
                        shape = Qt::SizeHorCursor;
                    } else {
                        shape = Qt::SizeVerCursor;
                    }
                    if (last_resize_cursor_widget_ != nullptr &&
                        last_resize_cursor_widget_ != w) {
                        last_resize_cursor_widget_->unsetCursor();
                    }
                    w->setCursor(shape);
                    last_resize_cursor_widget_ = w;
                } else if (last_resize_cursor_widget_ != nullptr) {
                    last_resize_cursor_widget_->unsetCursor();
                    last_resize_cursor_widget_.clear();
                }
            }
        } else if (last_resize_cursor_widget_ != nullptr &&
                   event->type() == QEvent::MouseMove) {
            last_resize_cursor_widget_->unsetCursor();
            last_resize_cursor_widget_.clear();
        }
    }
    if (table_view_ != nullptr && watched == table_view_->viewport() &&
        event->type() == QEvent::Resize) {
        const int vw = table_view_->viewport()->width();
        if (!restoring_layout_ && !fitting_columns_ && vw > 0 &&
            vw != last_table_viewport_width_) {
            fit_columns_to_width(false);
        }
    }
    if (title_brand_ != nullptr && watched == menuBar()) {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show) {
            update_title_brand_geometry();
        } else if (event->type() == QEvent::MouseButtonPress) {
            const auto* mouse_ev = static_cast<const QMouseEvent*>(event);
            if (mouse_ev->button() == Qt::LeftButton) {
                if (menuBar()->actionAt(mouse_ev->position().toPoint()) == nullptr) {
                    title_drag_pending_ = true;
                    title_drag_press_pos_ = mouse_ev->globalPosition().toPoint();
                }
            }
        } else if (event->type() == QEvent::MouseMove) {
            const auto* mouse_ev = static_cast<const QMouseEvent*>(event);
            if (title_drag_pending_) {
                if ((mouse_ev->buttons() & Qt::LeftButton) == 0) {
                    title_drag_pending_ = false;
                } else if ((mouse_ev->globalPosition().toPoint() - title_drag_press_pos_)
                               .manhattanLength() >= QApplication::startDragDistance()) {
                    title_drag_pending_ = false;
                    if (windowHandle() != nullptr) {
                        windowHandle()->startSystemMove();
                        return true;
                    }
                }
            }
        } else if (event->type() == QEvent::MouseButtonRelease) {
            title_drag_pending_ = false;
        } else if (event->type() == QEvent::MouseButtonDblClick) {
            title_drag_pending_ = false;
            const auto* mouse_ev = static_cast<const QMouseEvent*>(event);
            if (mouse_ev->button() == Qt::LeftButton &&
                menuBar()->actionAt(mouse_ev->position().toPoint()) == nullptr) {
                toggle_maximize();
                return true;
            }
        }
    }
    if (event->type() == QEvent::MouseButtonPress && filter_popover_ != nullptr &&
        filter_popover_->isVisible()) {
        QWidget* w = qobject_cast<QWidget*>(watched);
        if (w != nullptr && w->window() == this->window() && w != filter_popover_ &&
            !filter_popover_->isAncestorOf(w) && w != add_filter_btn_ &&
            !add_filter_btn_->isAncestorOf(w)) {
            filter_popover_->close_popover();
        }
    }
    if (watched == search_edit_ && event->type() == QEvent::FocusOut) {
        if (completer_popup_ != nullptr && completer_popup_->isVisible()) {
            QTimer::singleShot(120, this, [this]() {
                if (completer_popup_ != nullptr && completer_popup_->isVisible() &&
                    search_edit_ != nullptr && !search_edit_->hasFocus() &&
                    !completer_popup_->underMouse()) {
                    completer_popup_->hide_popup();
                }
            });
        }
    }
    if (watched == search_edit_ && event->type() == QEvent::ShortcutOverride) {
        const auto* key_event = static_cast<const QKeyEvent*>(event);
        if (completer_popup_ != nullptr && completer_popup_->isVisible() &&
            (key_event->key() == Qt::Key_Tab || key_event->key() == Qt::Key_Escape)) {
            event->accept();
            return true;
        }
    }
    if (event->type() == QEvent::KeyPress) {
        const auto* key_event = static_cast<const QKeyEvent*>(event);
        if (watched == search_edit_) {
            if ((key_event->key() == Qt::Key_Return || key_event->key() == Qt::Key_Enter) &&
                (key_event->modifiers() & Qt::ShiftModifier)) {
                if (completer_popup_ != nullptr && completer_popup_->isVisible()) {
                    completer_popup_->hide_popup();
                }
                if (!search_edit_->text().trimmed().isEmpty()) {
                    search_timer_->stop();
                    if (!ai_search_mode_) {
                        set_ai_search_mode(true, false);
                    }
                    run_ai_search();
                    return true;
                }
            }
            if (completer_popup_ != nullptr && completer_popup_->isVisible() &&
                completer_popup_->handle_key_event(const_cast<QKeyEvent*>(key_event))) {
                return true;
            }
            if (key_event->key() == Qt::Key_Space &&
                (key_event->modifiers() & Qt::ControlModifier)) {
                trigger_autocomplete(true);
                return true;
            }
            if (key_event->key() == Qt::Key_Down && model_->rowCount() > 0) {
                if (!table_view_->currentIndex().isValid()) {
                    table_view_->selectRow(0);
                }
                table_view_->setFocus();
                return true;
            }
        } else if (watched == table_view_ &&
                   (key_event->key() == Qt::Key_Return || key_event->key() == Qt::Key_Enter)) {
            open_selected_paper();
            return true;
        } else if (watched == table_view_ && key_event->key() == Qt::Key_Delete &&
                   !key_event->isAutoRepeat()) {
            delete_selected_papers();
            return true;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::reload_database() {
    if (search_gen_) {
        search_gen_->fetch_add(1, std::memory_order_relaxed);
    }
    focus_table_on_search_done_ = false;
    preserve_selection_id_.clear();
    preserve_scroll_value_ = -1;
    if (restoring_layout_) {
        preserve_selection_id_ = settings_.library_state.selected_doc_id;
        preserve_scroll_value_ = settings_.library_state.scroll_y.value_or(-1);
    } else {
        if (const int cur = selected_row(); cur >= 0) {
            if (const Paper* p = model_->paper_at(cur); p != nullptr) {
                preserve_selection_id_ = p->id;
            }
        }
        if (table_view_ != nullptr && table_view_->verticalScrollBar() != nullptr) {
            preserve_scroll_value_ = table_view_->verticalScrollBar()->value();
        }
    }
    last_inspected_key_.clear();
    if (references_widget_ != nullptr) {
        references_widget_->set_database_path(db_path_);
    }

    auto opened = Database::open_readonly(db_path_);
    if (!opened) {
        db_.reset();
        search_facets_ = {};
        model_->set_papers({});
        clear_inspector();
        update_merge_action_state();
        statusBar()->showMessage(QString::fromStdString(opened.error()));
        return;
    }

    db_ = std::move(*opened);
    search_facets_ = db_->get_search_facets();
    if (filter_popover_ != nullptr) {
        filter_popover_->set_facets(search_facets_);
    }
    reset_relation_banner();
    refresh_unresolved_badge_count();
    if (import_activity_ != nullptr) {
        import_activity_->refresh_action_states();
    }
    update_chip_bar();
    run_query(true);
    if (map_tab_ != nullptr) {
        map_tab_->invalidate_and_reload_if_visible(db_path_);
    }
}

void MainWindow::refresh_unresolved_badge_count() {
    if (!db_ || unresolved_btn_ == nullptr) {
        return;
    }
    auto all_res = db_->list_all();
    if (!all_res) {
        return;
    }
    int unresolved_count = 0;
    int pending_count = 0;
    for (const Paper& p : *all_res) {
        if (p.enrichment_status == EnrichmentStatus::Unresolved) {
            ++unresolved_count;
        } else if (p.enrichment_status == EnrichmentStatus::Pending) {
            ++pending_count;
        }
    }
    const int total_review = unresolved_count + pending_count;
    const bool has_any = (total_review > 0);
    if (total_review > 0) {
        unresolved_btn_->setText(QStringLiteral("Needs Review (%1)").arg(total_review));
    } else {
        unresolved_btn_->setText(QStringLiteral("Needs Review"));
    }
    unresolved_btn_->setEnabled(has_any || unresolved_btn_->isChecked());
    const ThemeTokens& t = ThemeManager::instance().tokens();
    unresolved_btn_->setIcon(
        icon(IconId::AlertTriangle, has_any ? t.status_warning : t.text_disabled, 14));
    unresolved_btn_->setToolTip(
        QStringLiteral("Filter to documents needing review: %1 unresolved, %2 pending enrichment — press F5 to refresh")
            .arg(unresolved_count)
            .arg(pending_count));

    if (unembedded_btn_ != nullptr) {
        const int unembedded_count = db_->count_unembedded_documents();
        const bool has_unembedded = (unembedded_count > 0);
        if (has_unembedded) {
            unembedded_btn_->setText(QStringLiteral("Needs Embed (%1)").arg(unembedded_count));
        } else {
            unembedded_btn_->setText(QStringLiteral("Needs Embed"));
        }
        unembedded_btn_->setEnabled(has_unembedded || unembedded_btn_->isChecked());
        unembedded_btn_->setIcon(
            icon(IconId::Sparkles, has_unembedded ? t.accent : t.text_disabled, 14));
        unembedded_btn_->setToolTip(
            QStringLiteral("Filter to %1 document(s) without embeddings — press F5 to refresh")
                .arg(unembedded_count));
    }
}

void MainWindow::run_query(bool immediate_sync) {
    if (!db_) {
        return;
    }

    const QString query_text = search_edit_->text();
    std::string query_utf8 = query_text.toUtf8().toStdString();
    if (unembedded_btn_ != nullptr && unembedded_btn_->isChecked()) {
        if (!query_utf8.empty()) {
            query_utf8 = "(" + query_utf8 + ") is:unembedded";
        } else {
            query_utf8 = "is:unembedded";
        }
    }
    const std::uint64_t gen =
        search_gen_->fetch_add(1, std::memory_order_relaxed) + 1;

    if (immediate_sync || search_pool_ == nullptr) {
        focus_table_on_search_done_ = false;
        const auto t0 = std::chrono::steady_clock::now();
        auto res = db_->search(query_utf8, kDefaultLibrarySearchFields);
        const auto t1 = std::chrono::steady_clock::now();
        const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        on_search_finished(gen, query_text, elapsed_ms, std::move(res));
        return;
    }

    search_pool_->clear();
    QPointer<MainWindow> owner(this);
    auto* task = new AsyncLibrarySearchTask(
        owner, db_path_, db_->schema_caps(), search_gen_, gen, query_utf8,
        [owner](std::uint64_t done_gen,
                QString done_query,
                double elapsed_ms,
                std::expected<std::vector<Paper>, std::string> res) {
            if (!owner.isNull()) {
                owner->on_search_finished(
                    done_gen, done_query, elapsed_ms, std::move(res));
            }
        });
    search_pool_->start(task);
}

void MainWindow::on_search_finished(std::uint64_t gen,
                                    const QString& query_text,
                                    double elapsed_ms,
                                    std::expected<std::vector<Paper>, std::string> res) {
    if (!db_ || !search_gen_ || gen != search_gen_->load(std::memory_order_relaxed)) {
        return;
    }

    const bool should_focus_table = focus_table_on_search_done_;
    focus_table_on_search_done_ = false;

    if (!res) {
        statusBar()->showMessage(QString::fromStdString(res.error()));
        return;
    }

    db_->attach_enrichment_status(*res);

    const bool filter_unresolved = (unresolved_btn_ != nullptr && unresolved_btn_->isChecked());
    if (filter_unresolved) {
        std::erase_if(*res, [](const Paper& p) {
            return p.enrichment_status == EnrichmentStatus::Enriched;
        });
        std::ranges::stable_sort(*res, [](const Paper& a, const Paper& b) {
            const int rank_a = (a.enrichment_status == EnrichmentStatus::Unresolved) ? 0 : 1;
            const int rank_b = (b.enrichment_status == EnrichmentStatus::Unresolved) ? 0 : 1;
            return rank_a < rank_b;
        });
    }

    const auto count = res->size();
    const std::string query_utf8 = query_text.toUtf8().toStdString();
    const ParsedQuery parsed = parse_search_query(query_utf8);

    QHeaderView* header = table_view_->horizontalHeader();
    const int sort_col = (header != nullptr) ? header->sortIndicatorSection()
                                             : PaperTableModel::ColAdded;
    const Qt::SortOrder sort_order =
        (header != nullptr) ? header->sortIndicatorOrder() : Qt::DescendingOrder;
    const bool keep_manual_sort =
        (header != nullptr && header->isSortIndicatorShown()) &&
        (!parsed.root.has_value() || !preserve_selection_id_.isEmpty());

    model_->set_metric_header(QStringLiteral("Sim"));
    table_view_->setColumnHidden(PaperTableModel::ColSimilarity, true);
    model_->set_papers(std::move(*res));
    sync_library_filter_to_map();
    if (keep_manual_sort && sort_col >= 0 && sort_col < PaperTableModel::ColCount) {
        model_->sort(sort_col, sort_order);
    } else if (parsed.root.has_value() && header != nullptr) {
        // Preserve FTS5 BM25 ranking during active search; allow manual header sorting anytime.
        header->setSortIndicatorShown(false);
    } else if (header != nullptr && !filter_unresolved) {
        const QSignalBlocker blocker(header);
        const int restore_col =
            (sort_col > PaperTableModel::ColSimilarity && sort_col < PaperTableModel::ColCount)
                ? sort_col
                : PaperTableModel::ColAdded;
        const Qt::SortOrder restore_order =
            (restore_col == sort_col) ? sort_order : Qt::DescendingOrder;
        model_->sort(restore_col, restore_order);
        header->setSortIndicator(restore_col, restore_order);
        header->setSortIndicatorShown(true);
    }
    if (count > 0) {
        int target_row = 0;
        const bool restoring = !preserve_selection_id_.isEmpty();
        if (restoring) {
            const int found = model_->row_for_id(preserve_selection_id_);
            if (found >= 0) {
                target_row = found;
            }
            preserve_selection_id_.clear();
        }
        {
            const QScopedValueRollback<bool> nav_guard(suppress_paper_nav_record_, true);
            table_view_->selectRow(target_row);
        }
        update_inspector_for_row(target_row);
        if (preserve_scroll_value_ >= 0 && table_view_->verticalScrollBar() != nullptr) {
            QScrollBar* vbar = table_view_->verticalScrollBar();
            vbar->setValue(std::clamp(preserve_scroll_value_, vbar->minimum(), vbar->maximum()));
            preserve_scroll_value_ = -1;
        }
        if (should_focus_table && !restoring) {
            table_view_->setFocus();
        }
    } else {
        preserve_selection_id_.clear();
        preserve_scroll_value_ = -1;
        clear_inspector();
    }
    update_merge_action_state();

    const QString db_display = QString::fromStdString(db_path_.string());
    const QString filter_tag =
        filter_unresolved ? QStringLiteral(" [Unresolved filter]") : QString();
    if (!parsed.root.has_value()) {
        statusBar()->showMessage(QStringLiteral("%1 documents%2  |  %3 ms  |  %4")
                                     .arg(count)
                                     .arg(filter_tag)
                                     .arg(elapsed_ms, 0, 'f', 1)
                                     .arg(db_display));
    } else {
        QString filter_info;
        if (!parsed.chips.empty()) {
            filter_info.append(QStringLiteral(" [%1 %2]")
                                   .arg(parsed.chips.size())
                                   .arg(parsed.chips.size() == 1 ? QStringLiteral("filter")
                                                                 : QStringLiteral("filters")));
        }
        statusBar()->showMessage(QStringLiteral("%1 matches%2%3  |  %4 ms  |  %5")
                                     .arg(count)
                                     .arg(filter_info, filter_tag)
                                     .arg(elapsed_ms, 0, 'f', 1)
                                     .arg(db_display));
    }
}

int MainWindow::selected_row() const {
    const QModelIndex current = table_view_->currentIndex();
    return current.isValid() ? current.row() : -1;
}

std::vector<int> MainWindow::selected_rows() const {
    std::vector<int> rows;
    if (const auto* sel = table_view_->selectionModel()) {
        const QModelIndexList idxs = sel->selectedRows();
        rows.reserve(static_cast<std::size_t>(idxs.size()));
        for (const QModelIndex& idx : idxs) {
            if (idx.isValid()) {
                rows.push_back(idx.row());
            }
        }
    }
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    if (rows.empty()) {
        const int cur = selected_row();
        if (cur >= 0) {
            rows.push_back(cur);
        }
    }
    return rows;
}

void MainWindow::update_merge_action_state() {
    const std::size_t n = selected_rows().size();
    const bool has_db = db_.has_value();
    const bool merge_enabled = has_db && (n >= 2);
    const bool delete_enabled = has_db && (n >= 1);
    if (merge_menu_act_ != nullptr) {
        merge_menu_act_->setEnabled(merge_enabled);
    }
    if (delete_menu_act_ != nullptr) {
        delete_menu_act_->setEnabled(delete_enabled);
    }
}

void MainWindow::merge_selected_papers() {
    if (!db_) {
        return;
    }
    const std::vector<int> rows = selected_rows();
    if (rows.size() < 2) {
        statusBar()->showMessage(QStringLiteral("Select at least 2 documents to merge."), 3000);
        return;
    }

    std::vector<MergePapersDialog::Candidate> candidates;
    candidates.reserve(rows.size());
    for (int row : rows) {
        const Paper* paper = model_->paper_at(row);
        if (paper == nullptr) {
            continue;
        }
        const std::string id_utf8 = paper->id.toUtf8().toStdString();
        auto details_res = db_->get_paper_details(id_utf8);
        if (!details_res || !details_res->has_value()) {
            continue;
        }
        MergePapersDialog::Candidate cand;
        cand.details = std::move(**details_res);
        cand.files = db_->get_paper_files(id_utf8);
        candidates.push_back(std::move(cand));
    }

    if (candidates.size() < 2) {
        QMessageBox::warning(this, QStringLiteral("Merge Documents"),
                             QStringLiteral("Could not load details for at least 2 selected documents."));
        return;
    }

    MergePapersDialog dialog(std::move(candidates), this);
    if (dialog.exec() != QDialog::Accepted) {
        return;
    }

    const QString primary_id = dialog.primary_doc_id();
    const std::vector<std::string> secondary_ids = dialog.secondary_doc_ids();
    const std::vector<MergeFileSpec> files = dialog.final_files();

    const auto merge_res = Database::merge_documents(
        db_path_, primary_id.toUtf8().toStdString(), secondary_ids, files);
    if (!merge_res) {
        QMessageBox::warning(this, QStringLiteral("Merge Failed"),
                             QString::fromStdString(merge_res.error()));
        return;
    }

    if (workspace_tabs_ != nullptr) {
        std::unordered_set<std::string> sec_set(secondary_ids.begin(), secondary_ids.end());
        const int offset = workspace_tabs_->pdf_tab_offset();
        for (int i = workspace_tabs_->count() - 1; i >= offset; --i) {
            if (const auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(i))) {
                const std::string base_id =
                    pdf_tab->doc_id().section(QStringLiteral("::"), 0, 0).toUtf8().toStdString();
                if (sec_set.contains(base_id)) {
                    close_tab(i);
                }
            }
        }
    }

    last_inspected_key_.clear();
    reload_database();
    select_paper_by_id(primary_id);

    QString primary_title = primary_id;
    if (db_) {
        if (auto det = db_->get_paper_details(primary_id.toUtf8().toStdString());
            det && det->has_value()) {
            primary_title = (*det)->title;
        }
    }
    statusBar()->showMessage(
        QStringLiteral("Merged %1 documents into \"%2\"").arg(secondary_ids.size() + 1).arg(primary_title),
        5000);
}

void MainWindow::delete_selected_papers() {
    if (!db_) {
        return;
    }
    const std::vector<int> rows = selected_rows();
    if (rows.empty()) {
        statusBar()->showMessage(
            QStringLiteral("Select at least 1 document to remove from the database."), 3000);
        return;
    }

    const int first_row = rows.front();
    std::vector<std::string> doc_ids;
    std::vector<QString> titles;
    std::vector<QString> file_paths;
    std::unordered_set<std::string> seen_paths;
    doc_ids.reserve(rows.size());
    titles.reserve(rows.size());
    auto add_existing_path = [&](const QString& raw_path) {
        const QString resolved = expand_home_path(raw_path.trimmed());
        if (resolved.isEmpty()) {
            return;
        }
        const std::string key = resolved.toUtf8().toStdString();
        if (!seen_paths.insert(key).second) {
            return;
        }
        if (QFileInfo::exists(resolved)) {
            file_paths.push_back(resolved);
        }
    };
    for (int row : rows) {
        const Paper* paper = model_->paper_at(row);
        if (paper == nullptr || paper->id.isEmpty()) {
            continue;
        }
        const std::string id_utf8 = paper->id.toUtf8().toStdString();
        doc_ids.push_back(id_utf8);
        titles.push_back(paper->title.trimmed().isEmpty() ? paper->id : paper->title.trimmed());
        const std::vector<PaperFile> attached = db_->get_paper_files(id_utf8);
        if (!attached.empty()) {
            for (const PaperFile& pf : attached) {
                add_existing_path(pf.path);
            }
        } else {
            add_existing_path(paper->file_path);
        }
    }
    if (doc_ids.empty()) {
        return;
    }

    QMessageBox msg(this);
    msg.setIcon(QMessageBox::Warning);
    msg.setWindowTitle(QStringLiteral("Remove from Database"));
    if (doc_ids.size() == 1) {
        msg.setText(QStringLiteral("Remove \"%1\" from the Mouse database?").arg(titles.front()));
        msg.setInformativeText(QStringLiteral(
            "This removes its metadata, references, embeddings, and search index entry from the "
            "database.\n\nBy default, files on disk are kept."));
    } else {
        msg.setText(
            QStringLiteral("Remove %1 selected documents from the Mouse database?").arg(doc_ids.size()));
        QStringList preview;
        const std::size_t max_show = std::min<std::size_t>(titles.size(), 5);
        for (std::size_t i = 0; i < max_show; ++i) {
            preview.append(QStringLiteral("• %1").arg(titles[i]));
        }
        if (titles.size() > max_show) {
            preview.append(QStringLiteral("... and %1 more.").arg(titles.size() - max_show));
        }
        msg.setInformativeText(
            preview.join(QLatin1Char('\n')) +
            QStringLiteral("\n\nThis removes their metadata, references, embeddings, and search "
                           "index entries from the database.\nBy default, files on disk are kept."));
    }
    QPushButton* remove_btn =
        msg.addButton(QStringLiteral("Remove from Database"), QMessageBox::DestructiveRole);
    QPushButton* delete_file_btn = nullptr;
    if (!file_paths.empty()) {
        const QString del_label =
            (file_paths.size() == 1)
                ? QStringLiteral("Remove && Delete File")
                : QStringLiteral("Remove && Delete %1 Files").arg(file_paths.size());
        delete_file_btn = msg.addButton(del_label, QMessageBox::DestructiveRole);
    }
    QPushButton* cancel_btn = msg.addButton(QMessageBox::Cancel);
    msg.setDefaultButton(cancel_btn);
    msg.setEscapeButton(cancel_btn);
    msg.exec();
    QAbstractButton* clicked = msg.clickedButton();
    if (clicked != remove_btn && (delete_file_btn == nullptr || clicked != delete_file_btn)) {
        return;
    }
    const bool trash_files = (delete_file_btn != nullptr && clicked == delete_file_btn);

    const auto del_res = Database::delete_documents(db_path_, doc_ids);
    if (!del_res) {
        QMessageBox::warning(this, QStringLiteral("Remove Failed"),
                             QString::fromStdString(del_res.error()));
        return;
    }

    const std::unordered_set<std::string> del_set(doc_ids.begin(), doc_ids.end());
    if (workspace_tabs_ != nullptr) {
        const int offset = workspace_tabs_->pdf_tab_offset();
        for (int i = workspace_tabs_->count() - 1; i >= offset; --i) {
            if (const auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(i))) {
                const std::string base_id =
                    pdf_tab->doc_id().section(QStringLiteral("::"), 0, 0).toUtf8().toStdString();
                if (del_set.contains(base_id)) {
                    close_tab(i);
                }
            }
        }
    }

    int trashed_count = 0;
    QStringList trash_errors;
    if (trash_files) {
        for (const QString& path : file_paths) {
            if (!QFileInfo::exists(path)) {
                continue;
            }
            if (QFile::moveToTrash(path)) {
                ++trashed_count;
            } else {
                trash_errors.append(path);
            }
        }
        if (!trash_errors.isEmpty()) {
            QMessageBox::warning(
                this, QStringLiteral("Some Files Could Not Be Deleted"),
                QStringLiteral("The paper was removed from the database, but the following "
                               "file(s) could not be moved to Trash:\n\n%1")
                    .arg(trash_errors.join(QLatin1Char('\n'))));
        }
    }

    std::erase_if(settings_.pdf_positions, [&del_set](const auto& entry) {
        const std::string& key = entry.first;
        const std::size_t sep = key.find("::");
        const std::string base_id = (sep == std::string::npos) ? key : key.substr(0, sep);
        return del_set.contains(base_id);
    });
    schedule_layout_save();

    last_inspected_key_.clear();
    reload_database();

    if (model_->rowCount() > 0) {
        const int next_row = std::min(first_row, model_->rowCount() - 1);
        const QScopedValueRollback<bool> nav_guard(suppress_paper_nav_record_, true);
        table_view_->selectRow(next_row);
        update_inspector_for_row(next_row);
        update_merge_action_state();
    }

    const int deleted_rows = *del_res;
    QString status;
    if (deleted_rows == 0) {
        status = (doc_ids.size() == 1)
                     ? QStringLiteral("\"%1\" was already removed from database (refreshed list)")
                           .arg(titles.front())
                     : QStringLiteral("Selected documents were already removed from database (refreshed list)");
    } else if (deleted_rows == 1 && doc_ids.size() == 1) {
        status = QStringLiteral("Removed \"%1\" from database").arg(titles.front());
    } else {
        status = QStringLiteral("Removed %1 of %2 documents from database")
                     .arg(deleted_rows)
                     .arg(doc_ids.size());
    }
    if (trash_files) {
        if (trashed_count > 0) {
            status.append(
                trashed_count == 1
                    ? QStringLiteral(" and moved 1 file to Trash")
                    : QStringLiteral(" and moved %1 files to Trash").arg(trashed_count));
        } else if (trash_errors.isEmpty()) {
            status.append(QStringLiteral(" (no files moved — already missing)"));
        }
    }
    statusBar()->showMessage(status, 5000);
}

void MainWindow::open_selected_paper() {
    const std::vector<int> rows = selected_rows();
    for (int row : rows) {
        open_paper_row(row);
    }
}

void MainWindow::open_paper_row(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr) {
        return;
    }
    const QString resolved = expand_home_path(paper->file_path);
    if (resolved.isEmpty()) {
        if (!settings_.resolve_non_pdf_on_double_click) {
            statusBar()->showMessage(
                QStringLiteral("No PDF attached (opening non-PDF items on double-click is disabled)."),
                4000);
            return;
        }
        // Metadata-only entry: fall back to DOI -> arXiv -> ISBN in browser, matching References.
        QString doi;
        QString arxiv_id;
        QString isbn;
        if (db_) {
            if (auto details_res = db_->get_paper_details(paper->id.toUtf8().toStdString());
                details_res && details_res->has_value()) {
                const PaperDetails& d = **details_res;
                doi = d.doi.trimmed();
                arxiv_id = d.arxiv_id.trimmed();
                isbn = d.isbn.trimmed();
            }
        }
        UrlTemplateVars vars;
        vars.doi = doi;
        vars.arxiv = arxiv_id;
        vars.isbn = isbn;
        vars.title = paper->title;
        vars.authors = paper->authors;
        if (paper->year.has_value() && *paper->year > 0) {
            vars.year = QString::number(*paper->year);
        }
        QUrl url;
        QString label;
        if (!doi.isEmpty()) {
            url = QUrl(resolve_doi_url(doi, settings_.doi_resolver, vars));
            label = QStringLiteral("DOI");
        } else if (!arxiv_id.isEmpty()) {
            url = QUrl(QStringLiteral("https://arxiv.org/abs/") + arxiv_id);
            label = QStringLiteral("arXiv");
        } else if (!isbn.isEmpty()) {
            url = QUrl(resolve_isbn_url(isbn, settings_.isbn_resolver, vars));
            label = QStringLiteral("ISBN");
        } else if (!paper->title.trimmed().isEmpty()) {
            url = QUrl(resolve_search_url(vars, settings_.search_resolver));
            label = QStringLiteral("search");
        }
        if (url.isValid() && !label.isEmpty()) {
            QDesktopServices::openUrl(url);
            statusBar()->showMessage(
                QStringLiteral("No PDF attached — opening %1 in browser.").arg(label), 4000);
        } else {
            statusBar()->showMessage(
                QStringLiteral("No local file, identifier, or title available to open."), 4000);
        }
        return;
    }
    if (settings_.pdf_open_mode == PdfOpenMode::InApp) {
        open_paper_in_tab(row);
    } else {
        open_paper_external(row);
    }
}

PdfViewerTab* MainWindow::create_or_focus_pdf_tab(const QString& doc_id,
                                                  const QString& title,
                                                  const QString& file_path,
                                                  bool switch_to_tab) {
    const QString resolved = expand_home_path(file_path);
    if (resolved.isEmpty() || !QFileInfo::exists(resolved)) {
        statusBar()->showMessage(QStringLiteral("File not found: %1").arg(resolved), 5000);
        return nullptr;
    }

    for (int i = workspace_tabs_->pdf_tab_offset(); i < workspace_tabs_->count(); ++i) {
        if (auto* existing = qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(i))) {
            if (existing->doc_id() == doc_id) {
                if (switch_to_tab) {
                    QWidget* prev = workspace_tabs_->currentWidget();
                    if (prev != nullptr && prev != existing) {
                        pdf_tab_return_target_[existing] = prev;
                    }
                    workspace_tabs_->setCurrentIndex(i);
                }
                return existing;
            }
        }
    }

    PdfReadingState saved_state{
        1,
        settings_.pdf_zoom_mode,
        std::clamp(settings_.pdf_zoom_factor, 0.25, 4.0),
        settings_.pdf_content_centering,
        false,
        std::nullopt,
        std::nullopt,
    };
    bool auto_detect_columns = settings_.pdf_auto_detect_columns;
    if (const auto it = settings_.pdf_positions.find(doc_id.toUtf8().toStdString());
        it != settings_.pdf_positions.end()) {
        saved_state.page = it->second.page;
        saved_state.column_mode = it->second.column_mode;
        saved_state.scroll_y_frac = it->second.scroll_y_frac;
        saved_state.scroll_x_frac = it->second.scroll_x_frac;
        auto_detect_columns = false;
    }

    auto* tab = new PdfViewerTab(doc_id, title, file_path, saved_state, settings_.pdf_color_mode,
                                 settings_.pdf_outline_visible, auto_detect_columns, workspace_tabs_);
    tab->apply_ui_font(font());
    tab->set_doi_resolver(settings_.doi_resolver);
    connect(tab, &PdfViewerTab::open_external_requested, this, &MainWindow::open_path_external);
    connect(tab, &PdfViewerTab::status_message, this,
            [this](const QString& msg) { statusBar()->showMessage(msg, 4000); });
    connect(tab, &PdfViewerTab::reading_state_changed, this,
            [this](const QString& changed_id, PdfReadingState state) {
                settings_.pdf_positions[changed_id.toUtf8().toStdString()] = state;
                schedule_layout_save();
            });
    connect(tab, &PdfViewerTab::zoom_state_changed, this,
            [this](PdfZoomMode mode, double factor) {
                settings_.pdf_zoom_mode = mode;
                settings_.pdf_zoom_factor = std::clamp(factor, 0.25, 4.0);
                schedule_layout_save();
            });
    connect(tab, &PdfViewerTab::content_centering_changed, this, [this](bool enabled) {
        settings_.pdf_content_centering = enabled;
        schedule_layout_save();
    });
    connect(tab, &PdfViewerTab::color_mode_changed, this, [this](PdfColorMode mode) {
        set_pdf_color_mode(mode, true);
    });
    connect(tab, &PdfViewerTab::outline_visibility_changed, this, [this](bool visible) {
        settings_.pdf_outline_visible = visible;
        schedule_layout_save();
    });
    connect(tab, &PdfViewerTab::search_in_library_requested, this, [this](const QString& text) {
        const QString clean = text.simplified();
        if (clean.isEmpty()) {
            return;
        }
        workspace_tabs_->setCurrentIndex(0);
        focus_table_on_search_done_ = false;
        reset_relation_banner();
        search_timer_->stop();
        const std::string tok = format_filter_token("text", clean.toUtf8().toStdString());
        {
            const QSignalBlocker blocker(search_edit_);
            search_edit_->setText(QString::fromUtf8(tok.data(), static_cast<int>(tok.size())));
        }
        update_chip_bar();
        run_query();
    });

    const int tab_idx = workspace_tabs_->add_pdf_tab(
        tab, icon(IconId::FileText, ThemeManager::instance().tokens().text_secondary, 14),
        format_tab_title(title));
    workspace_tabs_->setTabToolTip(tab_idx, title);

    auto* close_btn = new QToolButton(workspace_tabs_->pdf_tab_bar());
    close_btn->setObjectName(QStringLiteral("tabCloseButton"));
    close_btn->setAutoRaise(true);
    close_btn->setFocusPolicy(Qt::NoFocus);
    close_btn->setFixedSize(24, 24);
    close_btn->setIconSize(QSize(13, 13));
    close_btn->setIcon(icon(IconId::Close, ThemeManager::instance().tokens().text_muted, 13));
    close_btn->setToolTip(QStringLiteral("Close tab (Ctrl+W)"));
    QPointer<QWidget> tab_ptr(tab);
    connect(close_btn, &QToolButton::clicked, this, [this, tab_ptr]() {
        if (workspace_tabs_ == nullptr || tab_ptr.isNull()) {
            return;
        }
        const int idx = workspace_tabs_->indexOf(tab_ptr);
        if (!workspace_tabs_->is_pinned_index(idx)) {
            close_tab(idx);
        }
    });
    workspace_tabs_->setTabButton(tab_idx, QTabBar::RightSide, close_btn);

    if (switch_to_tab) {
        QWidget* prev = workspace_tabs_->currentWidget();
        if (prev != nullptr && prev != tab) {
            pdf_tab_return_target_[tab] = prev;
        }
        workspace_tabs_->setCurrentIndex(tab_idx);
    }
    schedule_layout_save();
    return tab;
}

void MainWindow::open_paper_in_tab(int row,
                                   const QString& jump_search_term,
                                   int target_occurrence,
                                   const QString& context_hint) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr) {
        return;
    }
    if (PdfViewerTab* tab =
            create_or_focus_pdf_tab(paper->id, paper->title, paper->file_path, true)) {
        if (!jump_search_term.trimmed().isEmpty()) {
            tab->find_and_jump(jump_search_term, target_occurrence, context_hint);
        }
    }
}

void MainWindow::open_paper_by_id_in_tab(const QString& doc_id,
                                         const QString& jump_search_term,
                                         int target_occurrence,
                                         const QString& context_hint) {
    if (doc_id.isEmpty() || !db_) {
        return;
    }
    for (int i = workspace_tabs_->pdf_tab_offset(); i < workspace_tabs_->count(); ++i) {
        if (auto* existing = qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(i))) {
            if (existing->doc_id() == doc_id) {
                workspace_tabs_->setCurrentIndex(i);
                if (!jump_search_term.trimmed().isEmpty()) {
                    existing->find_and_jump(jump_search_term, target_occurrence, context_hint);
                }
                return;
            }
        }
    }

    auto details_res = db_->get_paper_details(doc_id.toUtf8().toStdString());
    if (!details_res || !details_res->has_value()) {
        statusBar()->showMessage(QStringLiteral("Document not found in library"), 3000);
        return;
    }
    const PaperDetails& d = **details_res;
    if (PdfViewerTab* tab = create_or_focus_pdf_tab(d.id, d.title, d.file_path, true)) {
        if (!jump_search_term.trimmed().isEmpty()) {
            tab->find_and_jump(jump_search_term, target_occurrence, context_hint);
        }
    }
}

void MainWindow::open_family_tree(const QString& doc_id) {
    if (doc_id.isEmpty()) {
        return;
    }
    for (int i = workspace_tabs_->pdf_tab_offset(); i < workspace_tabs_->count(); ++i) {
        auto* existing = qobject_cast<FamilyTreeTab*>(workspace_tabs_->widget(i));
        if (existing != nullptr && existing->root_id() == doc_id) {
            existing->reload();
            workspace_tabs_->setCurrentIndex(i);
            return;
        }
    }

    auto* tab = new FamilyTreeTab(db_path_, doc_id, workspace_tabs_);
    tab->apply_ui_font(font());
    tab->set_orientation(settings_.family_tree_orientation == FamilyTreeOrientation::Vertical
                             ? FamilyOrientation::Vertical
                             : FamilyOrientation::Horizontal);
    tab->set_label_choice(settings_.link_labels);
    // Queued, because Settings is a modal dialog and the tab is still handling an event.
    connect(tab, &FamilyTreeTab::label_settings_requested, this,
            [this](bool needs_key) {
                open_settings_page(needs_key ? SettingsPage::ApiKeys : SettingsPage::FamilyTree);
            },
            Qt::QueuedConnection);
    connect(tab, &FamilyTreeTab::paper_open_requested, this,
            [this](const QString& id) { open_paper_by_id_in_tab(id); });
    connect(tab, &FamilyTreeTab::paper_reveal_in_library_requested, this,
            &MainWindow::select_paper_by_id);
    connect(tab, &FamilyTreeTab::web_page_requested, this,
            [](const QUrl& url) { QDesktopServices::openUrl(url); });

    const ThemeTokens& t = ThemeManager::instance().tokens();
    const int index = workspace_tabs_->add_pdf_tab(
        tab, icon(IconId::References, t.text_secondary, 14), QStringLiteral("Family Tree"));
    connect(tab, &FamilyTreeTab::title_changed, this, [this, tab](const QString& title) {
        const int i = workspace_tabs_->indexOf(tab);
        if (i >= 0) {
            workspace_tabs_->pdf_tab_bar()->setTabText(i - workspace_tabs_->pdf_tab_offset(), title);
            workspace_tabs_->setTabToolTip(i, title);
        }
    });

    auto* close_btn = new QToolButton(workspace_tabs_->pdf_tab_bar());
    close_btn->setObjectName(QStringLiteral("tabCloseButton"));
    close_btn->setAutoRaise(true);
    close_btn->setFocusPolicy(Qt::NoFocus);
    close_btn->setFixedSize(24, 24);
    close_btn->setIconSize(QSize(13, 13));
    close_btn->setIcon(icon(IconId::Close, t.text_muted, 13));
    close_btn->setToolTip(QStringLiteral("Close tab (Ctrl+W)"));
    connect(close_btn, &QToolButton::clicked, tab, [this, tab]() {
        if (const int i = workspace_tabs_->indexOf(tab); i >= 0) {
            close_tab(i);
        }
    });
    workspace_tabs_->setTabButton(index, QTabBar::RightSide, close_btn);

    if (QWidget* previous = workspace_tabs_->currentWidget()) {
        pdf_tab_return_target_[tab] = previous;
    }
    workspace_tabs_->setCurrentIndex(index);
}

void MainWindow::open_paper_by_id_external(const QString& doc_id) {
    if (doc_id.isEmpty() || !db_) {
        return;
    }
    auto details_res = db_->get_paper_details(doc_id.toUtf8().toStdString());
    if (details_res && details_res->has_value()) {
        open_path_external((*details_res)->file_path);
    }
}

void MainWindow::select_paper_by_id(const QString& doc_id) {
    if (doc_id.isEmpty()) {
        return;
    }
    workspace_tabs_->setCurrentIndex(0);

    int row = model_->row_for_id(doc_id);
    if (row < 0) {
        focus_table_on_search_done_ = false;
        reset_relation_banner();

        if (!search_edit_->text().isEmpty()) {
            const QSignalBlocker blocker(search_edit_);
            search_edit_->clear();
            update_chip_bar();
        }
        run_query(true);
        row = model_->row_for_id(doc_id);
    }

    if (row >= 0) {
        record_paper_navigation(doc_id);
        const QScopedValueRollback<bool> nav_guard(suppress_paper_nav_record_, true);
        table_view_->selectRow(row);
        table_view_->scrollTo(model_->index(row, PaperTableModel::ColTitle),
                              QAbstractItemView::PositionAtCenter);
        update_inspector_for_row(row);
        table_view_->setFocus();
    } else {
        statusBar()->showMessage(QStringLiteral("Document not found in database"), 3000);
    }
}

void MainWindow::record_paper_navigation(const QString& doc_id) {
    if (suppress_paper_nav_record_ || doc_id.isEmpty()) {
        return;
    }
    if (paper_nav_index_ >= 0 &&
        paper_nav_index_ < static_cast<int>(paper_nav_history_.size()) &&
        paper_nav_history_[static_cast<std::size_t>(paper_nav_index_)] == doc_id) {
        return;
    }
    if (paper_nav_index_ + 1 < static_cast<int>(paper_nav_history_.size())) {
        paper_nav_history_.erase(paper_nav_history_.begin() + paper_nav_index_ + 1,
                                 paper_nav_history_.end());
    }
    paper_nav_history_.push_back(doc_id);
    constexpr std::size_t kMaxHistory = 100;
    if (paper_nav_history_.size() > kMaxHistory) {
        paper_nav_history_.erase(paper_nav_history_.begin());
    }
    paper_nav_index_ = static_cast<int>(paper_nav_history_.size()) - 1;
}

void MainWindow::navigate_paper_history(int delta) {
    if (delta == 0 || paper_nav_history_.empty() || paper_nav_index_ < 0) {
        return;
    }
    const int step = (delta < 0) ? -1 : 1;
    int candidate = paper_nav_index_ + step;
    while (candidate >= 0 && candidate < static_cast<int>(paper_nav_history_.size())) {
        const QString target_id = paper_nav_history_[static_cast<std::size_t>(candidate)];
        bool exists = (model_->row_for_id(target_id) >= 0);
        if (!exists && db_) {
            const auto details_res = db_->get_paper_details(target_id.toUtf8().toStdString());
            exists = details_res.has_value() && details_res->has_value();
        }
        if (exists) {
            paper_nav_index_ = candidate;
            const QScopedValueRollback<bool> nav_guard(suppress_paper_nav_record_, true);
            select_paper_by_id(target_id);
            return;
        }
        candidate += step;
    }
}

void MainWindow::navigate_paper_back() {
    navigate_paper_history(-1);
}

void MainWindow::navigate_paper_forward() {
    navigate_paper_history(1);
}

void MainWindow::open_paper_external(int row) {
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr) {
        return;
    }
    open_path_external(paper->file_path);
}

void MainWindow::open_path_external(const QString& raw_path) {
    const QString resolved = expand_home_path(raw_path);
    if (resolved.isEmpty()) {
        statusBar()->showMessage(QStringLiteral("No PDF attached to this entry yet."), 4000);
        return;
    }
    if (!QFileInfo::exists(resolved)) {
        statusBar()->showMessage(QStringLiteral("File not found: %1").arg(resolved), 5000);
        return;
    }

    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(resolved))) {
        statusBar()->showMessage(QStringLiteral("Failed to launch viewer for: %1").arg(resolved),
                                 5000);
    }
}

void MainWindow::close_current_tab() {
    if (workspace_tabs_ != nullptr &&
        !workspace_tabs_->is_pinned_index(workspace_tabs_->currentIndex())) {
        close_tab(workspace_tabs_->currentIndex());
    }
}

void MainWindow::close_tab(int index) {
    if (workspace_tabs_ == nullptr || workspace_tabs_->is_pinned_index(index) ||
        index >= workspace_tabs_->count()) {
        return;
    }
    QWidget* w = workspace_tabs_->widget(index);
    const bool was_current = (workspace_tabs_->currentIndex() == index);
    QPointer<QWidget> return_target;
    if (auto it = pdf_tab_return_target_.find(w); it != pdf_tab_return_target_.end()) {
        return_target = it.value();
        pdf_tab_return_target_.erase(it);
    }
    if (auto* pdf_tab = qobject_cast<PdfViewerTab*>(w)) {
        settings_.pdf_positions[pdf_tab->doc_id().toUtf8().toStdString()] =
            pdf_tab->reading_state();
        disconnect(pdf_tab, nullptr, this, nullptr);
    }
    workspace_tabs_->removeTab(index);
    if (was_current && !return_target.isNull() && return_target.data() != w) {
        const int return_idx = workspace_tabs_->indexOf(return_target.data());
        if (return_idx >= 0) {
            workspace_tabs_->setCurrentIndex(return_idx);
        }
    }
    if (w != nullptr) {
        w->deleteLater();
    }
    schedule_layout_save();
}

void MainWindow::copy_citation_for_row(int row, CitationFormat fmt) {
    if (!db_) {
        return;
    }
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr) {
        return;
    }
    auto details_res = db_->get_paper_details(paper->id.toUtf8().toStdString());
    if (!details_res || !details_res->has_value()) {
        return;
    }
    const QString formatted = format_citation(**details_res, fmt, settings_.doi_resolver);
    QApplication::clipboard()->setText(formatted);
    statusBar()->showMessage(
        QStringLiteral("Copied %1 citation").arg(citation_format_label(fmt)), 2500);
}

void MainWindow::copy_citation_for_current(CitationFormat fmt) {
    if (!db_) {
        return;
    }
    if (workspace_tabs_ != nullptr && workspace_tabs_->currentIndex() > 0) {
        if (const auto* pdf_tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->currentWidget())) {
            auto details_res = db_->get_paper_details(pdf_tab->doc_id().section(QStringLiteral("::"), 0, 0).toUtf8().toStdString());
            if (details_res && details_res->has_value()) {
                QApplication::clipboard()->setText(
                    format_citation(**details_res, fmt, settings_.doi_resolver));
                statusBar()->showMessage(
                    QStringLiteral("Copied %1 citation").arg(citation_format_label(fmt)), 2500);
                return;
            }
        }
    }

    if (const auto& cached = details_widget_->current_details()) {
        QApplication::clipboard()->setText(format_citation(*cached, fmt, settings_.doi_resolver));
        statusBar()->showMessage(
            QStringLiteral("Copied %1 citation").arg(citation_format_label(fmt)), 2500);
        return;
    }

    const int row = selected_row();
    if (row >= 0) {
        copy_citation_for_row(row, fmt);
    }
}

void MainWindow::filter_by_author(const QString& author_name) {
    const QString clean = author_name.trimmed();
    if (clean.isEmpty()) {
        return;
    }
    workspace_tabs_->setCurrentIndex(0);
    focus_table_on_search_done_ = false;
    reset_relation_banner();
    search_timer_->stop();

    const std::string tok = format_filter_token("author", clean.toUtf8().toStdString());
    {
        const QSignalBlocker blocker(search_edit_);
        search_edit_->setText(QString::fromUtf8(tok.data(), static_cast<int>(tok.size())));
    }
    update_chip_bar();
    run_query();
}

void MainWindow::filter_by_keyword(const QString& keyword) {
    const QString clean = keyword.trimmed();
    if (clean.isEmpty()) {
        return;
    }
    workspace_tabs_->setCurrentIndex(0);
    focus_table_on_search_done_ = false;
    reset_relation_banner();
    search_timer_->stop();

    const std::string tok = format_filter_token("keyword", clean.toUtf8().toStdString());
    {
        const QSignalBlocker blocker(search_edit_);
        search_edit_->setText(QString::fromUtf8(tok.data(), static_cast<int>(tok.size())));
    }
    update_chip_bar();
    run_query();
}

void MainWindow::filter_by_title(const QString& title) {
    const QString clean = title.trimmed();
    if (clean.isEmpty()) {
        return;
    }
    workspace_tabs_->setCurrentIndex(0);
    focus_table_on_search_done_ = false;
    reset_relation_banner();
    search_timer_->stop();

    const std::string tok = format_filter_token("title", clean.toUtf8().toStdString());
    {
        const QSignalBlocker blocker(search_edit_);
        search_edit_->setText(QString::fromUtf8(tok.data(), static_cast<int>(tok.size())));
    }
    update_chip_bar();
    run_query();
}

void MainWindow::update_chip_bar() {
    if (chip_bar_ == nullptr || search_edit_ == nullptr) {
        return;
    }
    const ParsedQuery parsed = parse_search_query(search_edit_->text().toUtf8().toStdString());
    chip_bar_->set_state(parsed.chips, parsed.warnings);
    if (no_pdf_btn_ != nullptr) {
        bool has_neg_pdf = false;
        auto check = [&](const QueryNode& n) {
            if (n.kind == QueryNode::Kind::Not && n.children.size() == 1 &&
                n.children.front().kind == QueryNode::Kind::Predicate &&
                n.children.front().predicate.kind == QualifierKind::Has &&
                n.children.front().predicate.value == "pdf") {
                has_neg_pdf = true;
            }
        };
        if (parsed.root.has_value()) {
            if (parsed.root->kind == QueryNode::Kind::And) {
                for (const QueryNode& c : parsed.root->children) {
                    check(c);
                }
            } else {
                check(*parsed.root);
            }
        }
        const QSignalBlocker blocker(no_pdf_btn_);
        no_pdf_btn_->setChecked(has_neg_pdf);
        const ThemeTokens& t = ThemeManager::instance().tokens();
        no_pdf_btn_->setIcon(
            icon(IconId::FileText, has_neg_pdf ? t.status_danger : t.status_warning, 14));
    }
}

void MainWindow::trigger_autocomplete(bool manual_trigger) {
    if (completer_popup_ == nullptr || search_edit_ == nullptr) {
        return;
    }
    const QString qtext = search_edit_->text();
    const int cursor_chars = search_edit_->cursorPosition();
    const std::string text_utf8 = qtext.toUtf8().toStdString();
    const std::size_t cursor_bytes =
        static_cast<std::size_t>(qtext.left(cursor_chars).toUtf8().size());

    active_completion_ctx_ = analyze_completion_context(text_utf8, cursor_bytes, manual_trigger);
    const auto suggestions = build_search_suggestions(active_completion_ctx_, search_facets_);
    if (suggestions.empty()) {
        completer_popup_->hide_popup();
    } else {
        completer_popup_->show_suggestions(
            search_edit_, suggestions, active_completion_ctx_.passive);
    }
}

void MainWindow::apply_completion_suggestion(const SearchCompleterPopup::Suggestion& item) {
    if (search_edit_ == nullptr) {
        return;
    }
    const QString qtext = search_edit_->text();
    const QByteArray utf8 = qtext.toUtf8();
    const int byte_len = static_cast<int>(utf8.size());
    const int b_start = std::clamp(static_cast<int>(active_completion_ctx_.replace_start), 0, byte_len);
    const int b_end = std::clamp(static_cast<int>(active_completion_ctx_.replace_end), b_start, byte_len);

    const int char_start = QString::fromUtf8(utf8.left(b_start)).size();
    const int char_end = QString::fromUtf8(utf8.left(b_end)).size();

    QString updated = qtext.left(char_start) + item.insert_text + qtext.mid(char_end);
    const int new_cursor = char_start + item.insert_text.size();

    {
        const QSignalBlocker blocker(search_edit_);
        search_edit_->setText(updated);
        search_edit_->setCursorPosition(new_cursor);
    }
    update_chip_bar();

    if (item.keep_open) {
        trigger_autocomplete(false);
    } else {
        if (completer_popup_ != nullptr) {
            completer_popup_->hide_popup();
        }
        search_timer_->stop();
        run_query();
    }
}

void MainWindow::on_remove_chip_requested(std::size_t span_start, std::size_t span_end) {
    if (search_edit_ == nullptr) {
        return;
    }
    const std::string next =
        remove_query_span(search_edit_->text().toUtf8().toStdString(), span_start, span_end);
    {
        const QSignalBlocker blocker(search_edit_);
        search_edit_->setText(QString::fromUtf8(next.data(), static_cast<int>(next.size())));
    }
    update_chip_bar();
    search_timer_->stop();
    refresh_active_search();
}

void MainWindow::on_edit_chip_requested(std::size_t span_start, std::size_t span_end) {
    if (search_edit_ == nullptr) {
        return;
    }
    const QString qtext = search_edit_->text();
    const QByteArray utf8 = qtext.toUtf8();
    const int byte_len = static_cast<int>(utf8.size());
    const int b_start = std::clamp(static_cast<int>(span_start), 0, byte_len);
    const int b_end = std::clamp(static_cast<int>(span_end), b_start, byte_len);
    const int char_start = QString::fromUtf8(utf8.left(b_start)).size();
    const int char_end = QString::fromUtf8(utf8.left(b_end)).size();

    search_edit_->setFocus();
    search_edit_->setSelection(char_start, char_end - char_start);
}

void MainWindow::on_clear_all_chips_requested() {
    if (search_edit_ == nullptr) {
        return;
    }
    std::string text = search_edit_->text().toUtf8().toStdString();
    const ParsedQuery parsed = parse_search_query(text);
    std::vector<FilterChip> chips = parsed.chips;
    std::ranges::sort(chips, [](const FilterChip& a, const FilterChip& b) {
        return a.span_start > b.span_start;
    });
    for (const FilterChip& chip : chips) {
        text = remove_query_span(text, chip.span_start, chip.span_end);
    }
    {
        const QSignalBlocker blocker(search_edit_);
        search_edit_->setText(QString::fromUtf8(text.data(), static_cast<int>(text.size())));
    }
    update_chip_bar();
    search_timer_->stop();
    refresh_active_search();
}

void MainWindow::set_ai_search_mode(bool enabled, bool run_if_non_empty) {
    ai_search_mode_ = enabled;
    if (ai_search_btn_ != nullptr) {
        const QSignalBlocker blocker(ai_search_btn_);
        ai_search_btn_->setChecked(enabled);
    }
    if (search_edit_ != nullptr) {
        search_edit_->setProperty("aiMode", enabled);
        search_edit_->setPlaceholderText(
            enabled ? ai_search_placeholder() : standard_search_placeholder());
        repolish_widget(search_edit_);
    }
    if (enabled && completer_popup_ != nullptr) {
        completer_popup_->hide_popup();
    }
    refresh_theme_icons();

    if (enabled && run_if_non_empty && search_edit_ != nullptr &&
        !search_edit_->text().trimmed().isEmpty()) {
        search_timer_->stop();
        run_ai_search();
    } else if (!enabled && relation_mode_ == RelationMode::AiSearch) {
        clear_relation_mode();
    }
}

void MainWindow::refresh_active_search() {
    if (!ai_search_mode_) {
        if (relation_mode_ != RelationMode::None) {
            reset_relation_banner();
        }
        run_query();
        return;
    }

    const QString raw_text = (search_edit_ != nullptr) ? search_edit_->text().trimmed() : QString{};
    if (raw_text.isEmpty()) {
        if (relation_mode_ == RelationMode::AiSearch) {
            clear_relation_mode();
        } else {
            run_query();
        }
        return;
    }

    const SplitAiInput split = split_explicit_filters_and_question(raw_text);
    if (split.clean_question.isEmpty()) {
        if (relation_mode_ == RelationMode::AiSearch) {
            reset_relation_banner();
        }
        run_query();
        return;
    }

    run_ai_search();
}

void MainWindow::show_ai_banner_message(const QString& mode_prop,
                                        const QString& badge_text,
                                        const QString& message,
                                        const QString& answer_html) {
    if (relation_banner_ == nullptr) {
        return;
    }
    relation_banner_->setProperty("mode", mode_prop);
    if (relation_mode_badge_ != nullptr) {
        relation_mode_badge_->setProperty("mode", mode_prop);
        relation_mode_badge_->setText(badge_text);
        repolish_widget(relation_mode_badge_);
    }
    if (relation_label_ != nullptr) {
        relation_label_->setText(message);
    }
    if (ai_answer_label_ != nullptr) {
        if (answer_html.isEmpty()) {
            ai_answer_label_->clear();
            ai_answer_label_->hide();
        } else {
            ai_answer_label_->setText(answer_html);
            ai_answer_label_->show();
        }
    }
    repolish_widget(relation_banner_);
    relation_banner_->show();
}

void MainWindow::run_ai_search() {
    if (!db_ || search_edit_ == nullptr || gemini_client_ == nullptr) {
        return;
    }

    const QString raw_input = search_edit_->text().trimmed();
    if (raw_input.isEmpty()) {
        if (relation_mode_ == RelationMode::AiSearch) {
            clear_relation_mode();
        } else {
            run_query();
        }
        return;
    }

    const SplitAiInput split = split_explicit_filters_and_question(raw_input);
    if (split.clean_question.isEmpty()) {
        if (relation_mode_ == RelationMode::AiSearch) {
            reset_relation_banner();
        }
        run_query(false);
        return;
    }

    const auto cred = GeminiClient::discover_llm_credential();
    if (!cred.has_value()) {
        if (ai_search_gen_) {
            ai_search_gen_->fetch_add(1, std::memory_order_relaxed);
        }
        gemini_client_->cancel_all();
        const ThemeTokens& tokens = ThemeManager::instance().tokens();
        show_ai_banner_message(
            QStringLiteral("lexical"), QStringLiteral("AI SETUP"),
            QStringLiteral("LLM API key not configured."),
            QStringLiteral("Set <code>OPENROUTER_API_KEY</code> or <code>GEMINI_API_KEY</code>, or save one securely in your OS keyring: "
                           "<a href=\"mouse-action:api-keys\" style=\"color:%1; font-weight:600; "
                           "text-decoration:underline;\">Configure API Key...</a>")
                .arg(tokens.link.name()));
        statusBar()->showMessage(
            QStringLiteral("AI Search requires an OpenRouter or Gemini API key (Settings -> API Keys...)"), 5000);
        return;
    }

    if (search_gen_) {
        search_gen_->fetch_add(1, std::memory_order_relaxed);
    }
    const std::uint64_t gen =
        ai_search_gen_->fetch_add(1, std::memory_order_relaxed) + 1;
    gemini_client_->cancel_all();
    ai_chunk_matches_.clear();
    ai_paper_reasons_.clear();
    ai_lexical_terms_.clear();

    const QString clean_question = split.clean_question;
    const std::string explicit_filters = split.explicit_filter_query;
    ai_search_provider_ = cred->provider;
    const LlmProvider provider = cred->provider;
    const QString key = cred->api_key;

    show_ai_banner_message(
        QStringLiteral("ai"), QStringLiteral("AI SEARCH"),
        QStringLiteral("Understanding question: \"%1\"...").arg(truncate_for_banner(clean_question)));
    statusBar()->showMessage(QStringLiteral("AI Search: analyzing question..."));

    QPointer<MainWindow> owner(this);
    gemini_client_->understand_query(
        provider, key, clean_question,
        [owner, gen, key, clean_question, explicit_filters](
            std::expected<AiQueryUnderstanding, QString> u_res) {
            if (owner.isNull() || !owner->ai_search_gen_ ||
                owner->ai_search_gen_->load(std::memory_order_relaxed) != gen) {
                return;
            }

            AiQueryUnderstanding understanding;
            if (u_res.has_value()) {
                understanding = std::move(*u_res);
            } else {
                understanding.semantic_query = clean_question;
                understanding.used_llm = false;
                for (const std::string& tok : extract_fallback_lexical_terms(clean_question)) {
                    understanding.lexical_terms.push_back(
                        QString::fromUtf8(tok.data(), static_cast<int>(tok.size())));
                }
            }

            owner->start_ai_embedding_stage(
                gen, key, clean_question, explicit_filters, understanding);
        });
}

void MainWindow::start_ai_embedding_stage(std::uint64_t gen,
                                          const QString& api_key,
                                          const QString& clean_question,
                                          const std::string& explicit_filter_query,
                                          const AiQueryUnderstanding& understanding) {
    if (!ai_search_gen_ || ai_search_gen_->load(std::memory_order_relaxed) != gen ||
        gemini_client_ == nullptr) {
        return;
    }

    std::vector<QString> desired_texts;
    desired_texts.push_back(understanding.semantic_query);
    if (clean_question.compare(understanding.semantic_query, Qt::CaseInsensitive) != 0) {
        desired_texts.push_back(clean_question);
    }

    std::vector<QString> missing_texts;
    std::vector<std::size_t> missing_indices;
    std::vector<std::vector<float>> vectors(desired_texts.size());

    for (std::size_t i = 0; i < desired_texts.size(); ++i) {
        const QString cache_key = desired_texts[i].trimmed().toLower();
        if (const auto cit = ai_embedding_cache_.constFind(cache_key);
            cit != ai_embedding_cache_.constEnd()) {
            vectors[i] = cit.value();
        } else {
            missing_texts.push_back(desired_texts[i]);
            missing_indices.push_back(i);
        }
    }

    if (missing_texts.empty()) {
        start_ai_hybrid_retrieval(gen, api_key, clean_question, explicit_filter_query,
                                    understanding, std::move(vectors));
        return;
    }

    show_ai_banner_message(
        QStringLiteral("ai"), QStringLiteral("AI SEARCH"),
        QStringLiteral("Embedding query (%1)...")
            .arg(truncate_for_banner(understanding.semantic_query)));
    statusBar()->showMessage(QStringLiteral("AI Search: computing query embedding..."));

    QPointer<MainWindow> owner(this);
    gemini_client_->embed_queries(
        ai_search_provider_, api_key, missing_texts,
        [owner, gen, api_key, clean_question, explicit_filter_query, understanding,
         desired_texts, missing_indices, cached_vectors = std::move(vectors)](
            std::expected<std::vector<std::vector<float>>, QString> emb_res) mutable {
            if (owner.isNull() || !owner->ai_search_gen_ ||
                owner->ai_search_gen_->load(std::memory_order_relaxed) != gen) {
                return;
            }
            if (!emb_res) {
                owner->show_ai_banner_message(QStringLiteral("lexical"), QStringLiteral("AI ERROR"),
                                              emb_res.error());
                owner->statusBar()->showMessage(emb_res.error(), 6000);
                return;
            }
            if (owner->ai_embedding_cache_.size() >= 64) {
                owner->ai_embedding_cache_.clear();
            }
            const auto& returned = *emb_res;
            for (std::size_t mi = 0; mi < missing_indices.size() && mi < returned.size(); ++mi) {
                const std::size_t slot = missing_indices[mi];
                cached_vectors[slot] = returned[mi];
                const QString cache_key = desired_texts[slot].trimmed().toLower();
                owner->ai_embedding_cache_.insert(cache_key, returned[mi]);
            }
            owner->start_ai_hybrid_retrieval(gen, api_key, clean_question, explicit_filter_query,
                                             understanding, std::move(cached_vectors));
        });
}

void MainWindow::start_ai_hybrid_retrieval(std::uint64_t gen,
                                           const QString& api_key,
                                           const QString& clean_question,
                                           const std::string& explicit_filter_query,
                                           const AiQueryUnderstanding& understanding,
                                           std::vector<std::vector<float>> query_embeddings) {
    if (!db_ || !ai_search_gen_ || ai_search_gen_->load(std::memory_order_relaxed) != gen) {
        return;
    }

    AiHybridQuery hq;
    hq.query_embeddings = std::move(query_embeddings);
    for (const QString& term : understanding.lexical_terms) {
        hq.lexical_terms.push_back(term.toUtf8().toStdString());
    }
    hq.explicit_filter_query = explicit_filter_query;
    hq.inferred_filter_query = build_inferred_filter_query(understanding.filters);
    hq.unresolved_only = (unresolved_btn_ != nullptr && unresolved_btn_->isChecked());

    ai_lexical_terms_ = hq.lexical_terms;

    show_ai_banner_message(
        QStringLiteral("ai"), QStringLiteral("AI SEARCH"),
        QStringLiteral("Searching %1...")
            .arg(truncate_for_banner(understanding.semantic_query)));
    statusBar()->showMessage(QStringLiteral("AI Search: ranking library chunks..."));

    if (search_pool_ == nullptr) {
        const auto t0 = std::chrono::steady_clock::now();
        auto res = db_->search_hybrid_ai(hq, 100);
        const auto t1 = std::chrono::steady_clock::now();
        const double elapsed_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        on_ai_hybrid_search_finished(
            gen, api_key, clean_question, understanding, elapsed_ms, std::move(res));
        return;
    }

    search_pool_->clear();
    QPointer<MainWindow> owner(this);
    auto* task = new AsyncAiHybridSearchTask(
        owner, db_path_, db_->schema_caps(), ai_search_gen_, gen, std::move(hq),
        [owner, api_key, clean_question, understanding](
            std::uint64_t done_gen,
            double elapsed_ms,
            std::expected<AiHybridSearchResult, std::string> res) {
            if (!owner.isNull()) {
                owner->on_ai_hybrid_search_finished(
                    done_gen, api_key, clean_question, understanding, elapsed_ms, std::move(res));
            }
        });
    search_pool_->start(task);
}

void MainWindow::on_ai_hybrid_search_finished(std::uint64_t gen,
                                              const QString& api_key,
                                              const QString& clean_question,
                                              const AiQueryUnderstanding& understanding,
                                              double elapsed_ms,
                                              std::expected<AiHybridSearchResult, std::string> res) {
    if (!db_ || !ai_search_gen_ ||
        ai_search_gen_->load(std::memory_order_relaxed) != gen) {
        return;
    }

    if (!res) {
        const QString err = QString::fromStdString(res.error());
        show_ai_banner_message(QStringLiteral("lexical"), QStringLiteral("AI ERROR"), err);
        statusBar()->showMessage(err, 5000);
        return;
    }

    ai_chunk_matches_ = std::move(res->top_chunks);
    ai_paper_reasons_.clear();
    ++ai_synthesis_rev_;

    const auto count = res->papers.size();
    QString interpreted = understanding.semantic_query;
    const std::string inferred_str = build_inferred_filter_query(understanding.filters);
    if (!inferred_str.empty()) {
        const QString iq =
            QString::fromUtf8(inferred_str.data(), static_cast<int>(inferred_str.size()));
        interpreted.append(res->relaxed_inferred_filters
                               ? QStringLiteral("  [broadened past %1]").arg(iq)
                               : QStringLiteral("  [%1]").arg(iq));
    }

    const QString banner =
        QStringLiteral("AI results (%1) — %2").arg(count).arg(truncate_for_banner(interpreted));
    const QString status =
        QStringLiteral("AI hybrid: %1 results (%2 embedded, %3 lexical hits)  |  %4 ms  |  %5")
            .arg(count)
            .arg(res->embedded_doc_count)
            .arg(res->lexical_hit_count)
            .arg(elapsed_ms, 0, 'f', 1)
            .arg(QString::fromStdString(db_path_.string()));

    if (search_gen_) {
        search_gen_->fetch_add(1, std::memory_order_relaxed);
    }
    focus_table_on_search_done_ = false;
    relation_mode_ = RelationMode::AiSearch;
    relation_anchor_id_.clear();
    relation_anchor_title_ = clean_question;

    show_ai_banner_message(QStringLiteral("ai"), QStringLiteral("AI SEARCH"), banner);
    model_->set_metric_header(QStringLiteral("AI Match"));
    table_view_->setColumnHidden(PaperTableModel::ColSimilarity, false);
    table_view_->horizontalHeader()->setSortIndicatorShown(false);

    model_->set_papers(std::move(res->papers));
    sync_library_filter_to_map();
    if (count > 0) {
        const QScopedValueRollback<bool> nav_guard(suppress_paper_nav_record_, true);
        table_view_->selectRow(0);
        update_inspector_for_row(0);
    } else {
        clear_inspector();
    }
    update_merge_action_state();
    statusBar()->showMessage(status);

    if (count > 0) {
        start_ai_synthesis_stage(gen, api_key, clean_question);
    }
}

void MainWindow::start_ai_synthesis_stage(std::uint64_t gen,
                                          const QString& api_key,
                                          const QString& clean_question) {
    if (!db_ || !ai_search_gen_ || ai_search_gen_->load(std::memory_order_relaxed) != gen ||
        gemini_client_ == nullptr || model_ == nullptr) {
        return;
    }

    const int n = std::min(model_->rowCount(), 8);
    if (n <= 0) {
        return;
    }

    std::vector<AiCandidateSummary> candidates;
    std::vector<SynthCandidateRef> candidate_refs;
    candidates.reserve(static_cast<std::size_t>(n));
    candidate_refs.reserve(static_cast<std::size_t>(n));

    for (int row = 0; row < n; ++row) {
        const Paper* p = model_->paper_at(row);
        if (p == nullptr) {
            continue;
        }
        const std::string pid_utf8 = p->id.toUtf8().toStdString();
        QString excerpt;
        if (const auto ch_it = ai_chunk_matches_.find(pid_utf8);
            ch_it != ai_chunk_matches_.end() && !ch_it->second.empty()) {
            excerpt = Database::extract_focused_excerpt(
                ch_it->second.front().chunk_text, ai_lexical_terms_, 1100);
        }
        if (excerpt.isEmpty()) {
            if (auto det = db_->get_paper_details(pid_utf8); det && det->has_value()) {
                excerpt = (*det)->abstract_text.simplified().left(1100);
            }
        }
        if (excerpt.isEmpty()) {
            excerpt = p->title;
        }

        candidates.push_back(AiCandidateSummary{
            p->id, p->title, p->authors, p->year, p->venue, excerpt,
            p->similarity.value_or(0.0),
        });
        candidate_refs.push_back(SynthCandidateRef{p->id, make_short_candidate_label(*p)});
    }

    if (candidates.empty()) {
        return;
    }

    if (ai_answer_label_ != nullptr) {
        ai_answer_label_->setText(
            QStringLiteral("<i>Summarizing top matches...</i>"));
        ai_answer_label_->show();
    }

    QPointer<MainWindow> owner(this);
    gemini_client_->synthesize_answer(
        ai_search_provider_, api_key, clean_question, candidates,
        [owner, gen, candidate_refs = std::move(candidate_refs)](
            std::expected<AiAnswerSynthesis, QString> synth_res) mutable {
            if (owner.isNull() || !owner->ai_search_gen_ ||
                owner->ai_search_gen_->load(std::memory_order_relaxed) != gen) {
                return;
            }
            if (!synth_res || synth_res->answer_text.trimmed().isEmpty()) {
                if (owner->ai_answer_label_ != nullptr) {
                    owner->ai_answer_label_->clear();
                    owner->ai_answer_label_->hide();
                }
                return;
            }

            owner->ai_paper_reasons_ = std::move(synth_res->reasons);
            ++owner->ai_synthesis_rev_;

            const ThemeTokens& tokens = ThemeManager::instance().tokens();
            const QString answer_html = format_synthesized_answer_html(
                synth_res->answer_text, candidate_refs, tokens.link);
            if (owner->ai_answer_label_ != nullptr) {
                owner->ai_answer_label_->setText(answer_html);
                owner->ai_answer_label_->show();
            }

            const int cur_row = owner->selected_row();
            if (cur_row >= 0) {
                owner->update_inspector_for_row(cur_row);
            }
        });
}

void MainWindow::toggle_filter_popover() {
    if (add_filter_btn_ == nullptr || search_edit_ == nullptr || filter_popover_ == nullptr) {
        return;
    }
    if (filter_popover_->isVisible()) {
        filter_popover_->close_popover();
        return;
    }
    if (completer_popup_ != nullptr && completer_popup_->isVisible()) {
        completer_popup_->hide_popup();
    }
    add_filter_btn_->setChecked(true);
    filter_popover_->open_for_query(
        add_filter_btn_, search_edit_->text().toUtf8().toStdString());
}

void MainWindow::set_doi_resolver(const QString& resolver) {
    const QString normalized = normalize_doi_resolver(resolver);
    settings_.doi_resolver = normalized;
    if (details_widget_ != nullptr) {
        details_widget_->set_doi_resolver(normalized);
    }
    if (references_widget_ != nullptr) {
        references_widget_->set_doi_resolver(normalized);
    }
    if (workspace_tabs_ != nullptr) {
        for (int i = workspace_tabs_->pdf_tab_offset(); i < workspace_tabs_->count(); ++i) {
            if (auto* tab = qobject_cast<PdfViewerTab*>(workspace_tabs_->widget(i))) {
                tab->set_doi_resolver(normalized);
            }
        }
    }
    persist_settings();
}

void MainWindow::set_isbn_resolver(const QString& resolver) {
    settings_.isbn_resolver = normalize_isbn_resolver(resolver);
    persist_settings();
}

void MainWindow::set_search_resolver(const QString& resolver) {
    settings_.search_resolver = normalize_search_resolver(resolver);
    persist_settings();
}

void MainWindow::set_resolve_non_pdf_on_double_click(bool enabled) {
    settings_.resolve_non_pdf_on_double_click = enabled;
    if (references_widget_ != nullptr) {
        references_widget_->set_resolve_non_pdf_on_double_click(enabled);
    }
    persist_settings();
}

void MainWindow::set_pdf_auto_detect_columns(bool enabled) {
    settings_.pdf_auto_detect_columns = enabled;
    persist_settings();
}

void MainWindow::open_settings_dialog() {
    open_settings_page(SettingsPage::Library);
}

void MainWindow::set_link_labels(const LinkLabelChoice& choice) {
    settings_.link_labels = choice;
    for (int i = workspace_tabs_->pdf_tab_offset(); i < workspace_tabs_->count(); ++i) {
        if (auto* tab = qobject_cast<FamilyTreeTab*>(workspace_tabs_->widget(i))) {
            tab->set_label_choice(choice);
        }
    }
    persist_settings();
}

void MainWindow::open_settings_page(SettingsPage page) {
    const QString prev_theme_id = settings_.theme_id;
    const int prev_zoom_level = settings_.zoom_level;
    const PdfOpenMode prev_pdf_open_mode = settings_.pdf_open_mode;
    const PdfColorMode prev_pdf_color_mode = settings_.pdf_color_mode;
    const bool prev_pdf_auto_detect_columns = settings_.pdf_auto_detect_columns;
    const QString prev_doi_resolver = settings_.doi_resolver;
    const QString prev_isbn_resolver = settings_.isbn_resolver;
    const QString prev_search_resolver = settings_.search_resolver;
    const bool prev_resolve_non_pdf_on_double_click = settings_.resolve_non_pdf_on_double_click;

    SettingsDialog dialog(settings_, this);
    dialog.show_page(page);
    dialog.apply_ui_font(font());
    connect(&dialog, &SettingsDialog::theme_id_selected, this, &MainWindow::set_theme_id);
    connect(&dialog, &SettingsDialog::reload_themes_requested, this, [this]() {
        if (qApp != nullptr) {
            ThemeManager::instance().reload(*qApp);
            statusBar()->showMessage(
                QStringLiteral("Reloaded theme: %1").arg(ThemeManager::instance().tokens().name),
                2000);
        }
    });
    connect(&dialog, &SettingsDialog::zoom_level_changed, this, [this, &dialog](int val) {
        set_zoom_level(val, true);
        dialog.apply_ui_font(font());
    });
    connect(&dialog, &SettingsDialog::pdf_open_mode_changed, this, &MainWindow::set_pdf_open_mode);
    connect(&dialog, &SettingsDialog::pdf_color_mode_changed, this,
            [this](PdfColorMode mode) { set_pdf_color_mode(mode, true); });
    connect(&dialog, &SettingsDialog::pdf_auto_detect_columns_changed, this,
            &MainWindow::set_pdf_auto_detect_columns);
    connect(&dialog, &SettingsDialog::doi_resolver_changed, this, &MainWindow::set_doi_resolver);
    connect(&dialog, &SettingsDialog::isbn_resolver_changed, this, &MainWindow::set_isbn_resolver);
    connect(&dialog, &SettingsDialog::search_resolver_changed, this,
            &MainWindow::set_search_resolver);
    connect(&dialog, &SettingsDialog::resolve_non_pdf_on_double_click_changed, this,
            &MainWindow::set_resolve_non_pdf_on_double_click);
    if (dialog.exec() == QDialog::Accepted) {
        if (dialog.reset_to_factory_requested()) {
            AppSettings fresh;
            fresh.onboarding_completed = settings_.onboarding_completed;
            settings_ = std::move(fresh);
            pending_initial_scroll_y_.reset();
            set_theme_id(settings_.theme_id);
            set_zoom_level(settings_.zoom_level, false);
            set_pdf_open_mode(settings_.pdf_open_mode);
            set_pdf_color_mode(settings_.pdf_color_mode, false);
            set_pdf_auto_detect_columns(settings_.pdf_auto_detect_columns);
            set_doi_resolver(settings_.doi_resolver);
            set_isbn_resolver(settings_.isbn_resolver);
            set_search_resolver(settings_.search_resolver);
            set_link_labels(settings_.link_labels);
            set_resolve_non_pdf_on_double_click(settings_.resolve_non_pdf_on_double_click);
            if (search_edit_ != nullptr) {
                search_edit_->clear();
            }
            if (unresolved_btn_ != nullptr) {
                unresolved_btn_->setChecked(false);
            }
            if (unembedded_btn_ != nullptr) {
                unembedded_btn_->setChecked(false);
            }
            if (inspector_tabs_ != nullptr) {
                inspector_tabs_->setCurrentIndex(0);
            }
            if (table_view_ != nullptr) {
                if (QHeaderView* header = table_view_->horizontalHeader()) {
                    header->setSortIndicator(PaperTableModel::ColAdded, Qt::DescendingOrder);
                    header->setSortIndicatorShown(true);
                }
                if (QScrollBar* vbar = table_view_->verticalScrollBar()) {
                    vbar->setValue(0);
                }
                if (QScrollBar* hbar = table_view_->horizontalScrollBar()) {
                    hbar->setValue(0);
                }
            }
            if (map_tab_ != nullptr) {
                map_tab_->restore_view_state({});
            }
            if (layout_save_timer_ != nullptr) {
                layout_save_timer_->stop();
            }
            persist_settings();
            statusBar()->showMessage(QStringLiteral("Reset settings to factory defaults."), 3000);
            return;
        }
        set_doi_resolver(dialog.doi_resolver());
        set_isbn_resolver(dialog.isbn_resolver());
        set_search_resolver(dialog.search_resolver());
        settings_.family_tree_orientation = dialog.family_tree_orientation();
        set_link_labels(dialog.link_labels());
        set_resolve_non_pdf_on_double_click(dialog.resolve_non_pdf_on_double_click());
        set_pdf_auto_detect_columns(dialog.pdf_auto_detect_columns());
        if (import_activity_ != nullptr) {
            import_activity_->reload_inbox_watcher();
            import_activity_->refresh_action_states();
        }
        statusBar()->showMessage(QStringLiteral("Saved settings."), 3000);
    } else {
        if (settings_.theme_id != prev_theme_id) {
            set_theme_id(prev_theme_id);
        }
        if (settings_.zoom_level != prev_zoom_level) {
            set_zoom_level(prev_zoom_level, false);
        }
        if (settings_.pdf_open_mode != prev_pdf_open_mode) {
            set_pdf_open_mode(prev_pdf_open_mode);
        }
        if (settings_.pdf_color_mode != prev_pdf_color_mode) {
            set_pdf_color_mode(prev_pdf_color_mode, false);
        }
        if (settings_.pdf_auto_detect_columns != prev_pdf_auto_detect_columns) {
            set_pdf_auto_detect_columns(prev_pdf_auto_detect_columns);
        }
        if (settings_.doi_resolver != prev_doi_resolver) {
            set_doi_resolver(prev_doi_resolver);
        }
        if (settings_.isbn_resolver != prev_isbn_resolver) {
            set_isbn_resolver(prev_isbn_resolver);
        }
        if (settings_.search_resolver != prev_search_resolver) {
            set_search_resolver(prev_search_resolver);
        }
        if (settings_.resolve_non_pdf_on_double_click != prev_resolve_non_pdf_on_double_click) {
            set_resolve_non_pdf_on_double_click(prev_resolve_non_pdf_on_double_click);
        }
    }
}

void MainWindow::open_onboarding_dialog() {
    OnboardingDialog dlg(this);
    const int result = dlg.exec();
    settings_.onboarding_completed = true;
    persist_settings();
    if (result == QDialog::Accepted) {
        if (import_activity_ != nullptr) {
            import_activity_->reload_inbox_watcher();
            import_activity_->refresh_action_states();
        }
        statusBar()->showMessage(QStringLiteral("Setup complete."), 3000);
    }
}

void MainWindow::open_api_keys_dialog() {
    ApiKeysDialog dlg(this);
    if (dlg.exec() == QDialog::Accepted) {
        if (import_activity_ != nullptr) {
            import_activity_->refresh_action_states();
        }
        statusBar()->showMessage(QStringLiteral("Saved Gemini API key"), 3000);
        if (ai_search_mode_ && search_edit_ != nullptr &&
            !search_edit_->text().trimmed().isEmpty()) {
            run_ai_search();
        } else if (relation_mode_ == RelationMode::None && relation_banner_ != nullptr &&
                   relation_banner_->isVisible()) {
            reset_relation_banner();
        }
    }
}

void MainWindow::show_context_menu(const QPoint& pos) {
    const QModelIndex idx = table_view_->indexAt(pos);
    if (!idx.isValid()) {
        return;
    }

    const std::vector<int> rows = selected_rows();
    if (rows.size() >= 2) {
        std::vector<std::string> unresolved_ids;
        for (int r : rows) {
            if (const Paper* p = model_->paper_at(r);
                p != nullptr && p->enrichment_status != EnrichmentStatus::Enriched) {
                unresolved_ids.push_back(p->id.toUtf8().toStdString());
            }
        }
        QMenu multi_menu(this);
        QAction* multi_sim_act = multi_menu.addAction(
            QStringLiteral("Find Similar to Selected (%1 documents)").arg(rows.size()));
        QAction* multi_merge_act = multi_menu.addAction(
            QStringLiteral("Merge Selected Documents (%1)...").arg(rows.size()));
        QAction* multi_resolve_act = nullptr;
        if (!unresolved_ids.empty()) {
            multi_resolve_act = multi_menu.addAction(
                QStringLiteral("Mark Selected as Resolved (%1)").arg(unresolved_ids.size()));
        }
        multi_menu.addSeparator();
        QAction* multi_del_act = multi_menu.addAction(
            QStringLiteral("Remove Selected from Database (%1)...").arg(rows.size()));
        QAction* chosen = multi_menu.exec(table_view_->viewport()->mapToGlobal(pos));
        if (chosen == multi_sim_act) {
            show_similar_for_rows(rows);
        } else if (chosen == multi_merge_act) {
            merge_selected_papers();
        } else if (multi_resolve_act != nullptr && chosen == multi_resolve_act) {
            mark_documents_resolved(unresolved_ids);
        } else if (chosen == multi_del_act) {
            delete_selected_papers();
        }
        return;
    }

    const int row = idx.row();
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr) {
        return;
    }
    // Snapshot fields by value before menu.exec() spins a nested event loop,
    // during which background reloads can replace model_'s underlying vector.
    const QString paper_id = paper->id;
    const QString paper_title = paper->title;
    const QString paper_file_path = paper->file_path;
    QString paper_arxiv_id;
    const EnrichmentStatus paper_enrichment = paper->enrichment_status;

    int refs_count = 0;
    int cited_by_count = 0;
    int total_refs_count = 0;
    bool has_embedding = false;
    if (db_) {
        auto details_res = db_->get_paper_details(paper_id.toUtf8().toStdString());
        if (details_res && details_res->has_value()) {
            refs_count = (*details_res)->in_library_references_count;
            cited_by_count = (*details_res)->in_library_cited_by_count;
            total_refs_count = (*details_res)->total_references_count;
            has_embedding = (*details_res)->has_embedding;
            if (paper_arxiv_id.isEmpty()) {
                paper_arxiv_id = (*details_res)->arxiv_id.trimmed();
            }
        }
    }

    const QString resolved_path = expand_home_path(paper_file_path).trimmed();
    const bool has_path = !resolved_path.isEmpty();
    const bool file_exists = has_path && QFileInfo::exists(resolved_path);

    QMenu menu(this);
    QAction* open_ext_action = menu.addAction(QStringLiteral("Open in External Viewer"));
    open_ext_action->setEnabled(file_exists);
    QAction* show_map_action = menu.addAction(QStringLiteral("Show on Topic Map"));
    show_map_action->setEnabled(map_tab_ != nullptr);
    QAction* family_action = menu.addAction(QStringLiteral("Family Tree"));
    menu.addSeparator();

    QMenu* related_menu = menu.addMenu(QStringLiteral("Find Related"));
    const QString similar_label = has_embedding
                                      ? QStringLiteral("Similar Documents (AI)")
                                      : QStringLiteral("Similar Documents (Lexical)");
    QAction* similar_action = related_menu->addAction(similar_label);
    QAction* coupling_action = related_menu->addAction(QStringLiteral("Shares References With"));
    coupling_action->setEnabled(total_refs_count > 0 || refs_count > 0);
    QAction* cocited_action = related_menu->addAction(QStringLiteral("Co-Cited With"));
    cocited_action->setEnabled(cited_by_count > 0);
    related_menu->addSeparator();
    QAction* refs_action =
        related_menu->addAction(QStringLiteral("References in Library (%1)").arg(refs_count));
    refs_action->setEnabled(refs_count > 0);
    QAction* cited_by_action =
        related_menu->addAction(QStringLiteral("Cited By in Library (%1)").arg(cited_by_count));
    cited_by_action->setEnabled(cited_by_count > 0);

    QMenu* copy_menu = menu.addMenu(QStringLiteral("Copy"));
    QAction* cite_bib_action = copy_menu->addAction(QStringLiteral("BibTeX (Ctrl+Shift+C)"));
    QAction* cite_apa_action = copy_menu->addAction(QStringLiteral("APA"));
    QAction* cite_ieee_action = copy_menu->addAction(QStringLiteral("IEEE"));
    copy_menu->addSeparator();
    QAction* copy_title_action = copy_menu->addAction(QStringLiteral("Title"));
    QAction* copy_path_action = copy_menu->addAction(QStringLiteral("File Path"));
    copy_path_action->setEnabled(has_path);

    QAction* attach_action = nullptr;
    QAction* relocate_action = nullptr;
    QAction* download_arxiv_action = nullptr;
    const bool show_arxiv_dl =
        !file_exists && !paper_arxiv_id.isEmpty() && import_activity_ != nullptr;
    if (!has_path || !file_exists || show_arxiv_dl) {
        menu.addSeparator();
    }
    if (!has_path) {
        attach_action = menu.addAction(QStringLiteral("Attach PDF..."));
    } else if (!file_exists) {
        relocate_action = menu.addAction(QStringLiteral("Relocate File..."));
    }
    if (show_arxiv_dl) {
        download_arxiv_action = menu.addAction(QStringLiteral("Download arXiv PDF && .tex"));
    }

    QAction* enrich_doc_action = nullptr;
    QAction* embed_doc_action = nullptr;
    QAction* mark_resolved_action = nullptr;
    if (import_activity_ != nullptr || paper_enrichment != EnrichmentStatus::Enriched) {
        menu.addSeparator();
    }
    if (import_activity_ != nullptr) {
        enrich_doc_action = menu.addAction(paper_enrichment == EnrichmentStatus::Enriched
                                               ? QStringLiteral("Re-Enrich Metadata")
                                               : QStringLiteral("Enrich Metadata"));
        embed_doc_action = menu.addAction(has_embedding ? QStringLiteral("Re-Embed Document")
                                                        : QStringLiteral("Embed Document"));
        if (!import_activity_->has_embedding_key()) {
            embed_doc_action->setEnabled(false);
            embed_doc_action->setToolTip(
                QStringLiteral("Add a Gemini or OpenRouter API key in Settings to embed documents"));
        }
    }
    if (paper_enrichment != EnrichmentStatus::Enriched) {
        mark_resolved_action = menu.addAction(QStringLiteral("Mark as Resolved"));
    }
    menu.addSeparator();
    QAction* delete_action = menu.addAction(QStringLiteral("Remove from Database..."));

    QAction* chosen = menu.exec(table_view_->viewport()->mapToGlobal(pos));
    if (chosen == open_ext_action) {
        open_paper_external(row);
    } else if (chosen == show_map_action) {
        show_on_topic_map(paper_id);
    } else if (attach_action != nullptr && chosen == attach_action) {
        attach_or_relocate_file_for_row(row, false);
    } else if (relocate_action != nullptr && chosen == relocate_action) {
        attach_or_relocate_file_for_row(row, true);
    } else if (download_arxiv_action != nullptr && chosen == download_arxiv_action) {
        if (import_activity_ != nullptr) {
            import_activity_->fetch_arxiv_document(paper_id, false);
        }
    } else if (chosen == cite_bib_action) {
        copy_citation_for_row(row, CitationFormat::BibTeX);
    } else if (chosen == cite_apa_action) {
        copy_citation_for_row(row, CitationFormat::Apa);
    } else if (chosen == cite_ieee_action) {
        copy_citation_for_row(row, CitationFormat::Ieee);
    } else if (chosen == copy_path_action) {
        QApplication::clipboard()->setText(expand_home_path(paper_file_path));
        statusBar()->showMessage(QStringLiteral("Copied file path"), 2000);
    } else if (chosen == copy_title_action) {
        QApplication::clipboard()->setText(paper_title);
        statusBar()->showMessage(QStringLiteral("Copied title"), 2000);
    } else if (chosen == similar_action) {
        show_similar_for_row(row);
    } else if (chosen == coupling_action) {
        show_bibliographic_coupling_for_row(row);
    } else if (chosen == cocited_action) {
        show_co_cited_for_row(row);
    } else if (chosen == refs_action) {
        show_references_for_row(row);
    } else if (chosen == cited_by_action) {
        show_cited_by_for_row(row);
    } else if (chosen == family_action) {
        open_family_tree(paper_id);
    } else if (enrich_doc_action != nullptr && chosen == enrich_doc_action) {
        if (import_activity_ != nullptr) {
            import_activity_->enrich_document(paper_id, true);
        }
    } else if (embed_doc_action != nullptr && chosen == embed_doc_action) {
        if (import_activity_ != nullptr) {
            import_activity_->embed_document(paper_id, has_embedding);
        }
    } else if (mark_resolved_action != nullptr && chosen == mark_resolved_action) {
        mark_documents_resolved({paper_id.toUtf8().toStdString()}, paper_id);
    } else if (chosen == delete_action) {
        delete_selected_papers();
    }
}

void MainWindow::show_on_topic_map(const QString& doc_id) {
    if (map_tab_ == nullptr || doc_id.isEmpty()) {
        return;
    }
    const int map_idx = workspace_tabs_->indexOf(map_tab_);
    if (map_idx >= 0) {
        workspace_tabs_->setCurrentIndex(map_idx);
    }
    map_tab_->select_doc_id(doc_id);
}

void MainWindow::mark_documents_resolved(const std::vector<std::string>& doc_ids,
                                         const QString& focus_doc_id) {
    if (doc_ids.empty()) {
        return;
    }
    const auto res = Database::mark_documents_resolved(db_path_, doc_ids);
    if (!res) {
        statusBar()->showMessage(
            QStringLiteral("Failed to mark as resolved: %1")
                .arg(QString::fromStdString(res.error())),
            5000);
        return;
    }
    last_inspected_key_.clear();
    reload_database();
    if (!focus_doc_id.isEmpty()) {
        select_paper_by_id(focus_doc_id);
    }
    const int count = *res;
    statusBar()->showMessage(
        count == 1 ? QStringLiteral("Marked document as resolved")
                   : QStringLiteral("Marked %1 documents as resolved").arg(count),
        3000);
}

void MainWindow::edit_doi_for_row(int row, const QString& candidate_doi, bool auto_fetch) {
    edit_metadata_lookup_for_row(
        row, DoiCrossRefDialog::LookupMode::Doi, candidate_doi, auto_fetch);
}

void MainWindow::edit_metadata_lookup_for_row(int row,
                                              DoiCrossRefDialog::LookupMode mode,
                                              const QString& candidate_id,
                                              bool auto_fetch) {
    if (!db_ || row < 0) {
        return;
    }
    const Paper* paper = model_->paper_at(row);
    if (paper == nullptr) {
        return;
    }
    const QString doc_id = paper->id;
    auto details_res = db_->get_paper_details(doc_id.toUtf8().toStdString());
    if (!details_res || !details_res->has_value()) {
        statusBar()->showMessage(QStringLiteral("Failed to load document details."), 3000);
        return;
    }

    DoiCrossRefDialog dlg(db_path_, **details_res, candidate_id, auto_fetch, this, mode);
    if (mode == DoiCrossRefDialog::LookupMode::Arxiv) {
        connect(&dlg, &DoiCrossRefDialog::fetching_changed, details_widget_,
                &PaperDetailsWidget::set_arxiv_fetching);
    } else if (mode == DoiCrossRefDialog::LookupMode::Isbn) {
        connect(&dlg, &DoiCrossRefDialog::fetching_changed, details_widget_,
                &PaperDetailsWidget::set_isbn_fetching);
    } else {
        connect(&dlg, &DoiCrossRefDialog::fetching_changed, details_widget_,
                &PaperDetailsWidget::set_doi_fetching);
    }
    const int res = dlg.exec();
    details_widget_->set_doi_fetching(false);
    details_widget_->set_arxiv_fetching(false);
    details_widget_->set_isbn_fetching(false);
    if (res != QDialog::Accepted) {
        return;
    }

    QString renamed_to;
    if (dlg.outcome() == DoiCrossRefDialog::Outcome::AppliedMetadata) {
        renamed_to = rename_document_to_canonical(
            doc_id, /*only_if_managed=*/true, /*show_dialogs=*/false);
    }
    last_inspected_key_.clear();
    reload_database();
    select_paper_by_id(doc_id);
    if (dlg.outcome() == DoiCrossRefDialog::Outcome::AppliedMetadata) {
        const QString source = dlg.applied_source_name().isEmpty()
                                   ? QStringLiteral("CrossRef")
                                   : dlg.applied_source_name();
        if (!renamed_to.isEmpty()) {
            statusBar()->showMessage(
                QStringLiteral("Updated metadata from %1 & renamed to %2").arg(source, renamed_to),
                4500);
        } else {
            statusBar()->showMessage(QStringLiteral("Updated metadata from %1").arg(source), 4000);
        }
    } else if (dlg.outcome() == DoiCrossRefDialog::Outcome::SavedDoiOnly) {
        statusBar()->showMessage(QStringLiteral("Saved DOI"), 3000);
    } else if (dlg.outcome() == DoiCrossRefDialog::Outcome::SavedArxivOnly) {
        statusBar()->showMessage(QStringLiteral("Saved arXiv ID"), 3000);
    } else if (dlg.outcome() == DoiCrossRefDialog::Outcome::SavedIsbnOnly) {
        statusBar()->showMessage(QStringLiteral("Saved ISBN"), 3000);
    }
}

}  // namespace mouse
