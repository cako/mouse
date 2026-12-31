#pragma once

#include "family_tree.hpp"

#include <QFont>
#include <QPainterPath>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

class QEvent;
class QFrame;
class QLabel;
class QMouseEvent;
class QPaintEvent;
class QPushButton;
class QResizeEvent;
class QScrollArea;
class QSplitter;
class QThreadPool;
class QToolButton;

namespace mouse {

class FamilyLookup;

/// What the family tree tab shows around its paper.
enum class FamilyShow : std::uint8_t {
    Both,
    Ancestors,
    Descendants,
};

/// Paints the visible part of a family tree: paper cards, labelled arrows and round buttons.
class FamilyTreeCanvas final : public QWidget {
    Q_OBJECT

public:
    enum class ButtonKind : std::uint8_t {
        Open,
        Close,
        More,
        Search,  ///< The online search at the end of a side's list.
    };
    /// What the end of a side's list says about searching online. Empty texts are not drawn.
    struct Search {
        QString status;
        QString action;
        QString tooltip;
    };

    /// One direction of the tree. Two sides share the root card between them.
    struct Side {
        FamilyDirection direction = FamilyDirection::Descendants;
        FamilyTreeView::Visible visible;
        QString empty_message;  ///< Shown on this side if the root has no branches there.
        Search search;
    };

    explicit FamilyTreeCanvas(QWidget* parent = nullptr);

    void set_content(std::shared_ptr<const FamilyGraph> graph, std::vector<Side> sides,
                     const QString& root_note = {});
    void set_message(const QString& message);
    void set_selected_paper(const QString& id);
    void set_selected_link(const QString& earlier, const QString& later);
    void apply_ui_font(const QFont& font);

    /// Card rectangle of a visible paper in widget coordinates (null if it is not on screen).
    [[nodiscard]] QRectF card_rect(const QString& id) const;
    [[nodiscard]] QRectF button_rect(const QString& id,
                                     ButtonKind kind,
                                     FamilyDirection direction) const;
    /// Text drawn on the arrow between two visible papers, e.g. "not labelled yet".
    [[nodiscard]] QString arrow_text(const QString& earlier, const QString& later) const;
    [[nodiscard]] QPointF arrow_point(const QString& earlier, const QString& later) const;
    /// Cards of one generation: 0 is the root, ancestors count down and descendants up.
    [[nodiscard]] QRectF generation_rect(int generation) const;
    /// Every note on the canvas: empty sides, what "+n" holds, results of a search.
    [[nodiscard]] QStringList note_texts() const;
    [[nodiscard]] QString search_text(FamilyDirection direction) const;

signals:
    void paper_clicked(const QString& id);
    void link_clicked(const QString& earlier, const QString& later);
    void open_requested(const QString& id, mouse::FamilyDirection direction);
    void close_requested(const QString& id, mouse::FamilyDirection direction);
    void more_requested(const QString& id, mouse::FamilyDirection direction);
    void search_requested(mouse::FamilyDirection direction);
    void pan_requested(const QPoint& delta);

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    struct Card {
        QString id;
        QRectF rect;
        QString byline;
        QStringList title_lines;
        QString full_title;
        int generation = 0;
        bool outside = false;
        bool is_root = false;
    };
    struct Button {
        QString id;
        QRectF rect;
        QString text;
        QString tooltip;
        ButtonKind kind = ButtonKind::Open;
        FamilyDirection direction = FamilyDirection::Descendants;
    };
    struct Note {
        QRectF rect;
        QString text;
        Qt::Alignment alignment = Qt::AlignLeft | Qt::AlignVCenter;
        bool small = false;
    };
    /// Sizes in pixels. Two sides are drawn tighter so that both fit a normal window.
    struct Metrics {
        double em = 0.0;
        double card_width = 0.0;
        double column_gap = 0.0;
        double bend = 0.0;
        int label_lines = 2;
    };
    struct Arrow {
        QString earlier;
        QString later;
        QPainterPath path;
        QPainterPath hit_area;
        QPainterPath head;
        QStringList text_lines;
        QString text;
        QRectF text_rect;
        bool main = true;
        bool inferred = false;
        bool labelled = false;
        bool abstract_only = false;
    };

    void rebuild_fonts();
    [[nodiscard]] Metrics metrics() const;
    void rebuild_layout();
    void layout_side(const Side& side);
    void layout_search(const Side& side, double x, double y);
    /// Adds a small centred note as wide as a card and returns the y below it.
    double add_small_note(const QString& text, double x, double y);
    void add_arrows(const Side& side);
    void update_offset();
    [[nodiscard]] const Card* find_card(const QString& id) const;
    [[nodiscard]] int card_at(const QPointF& pos) const;
    [[nodiscard]] int button_at(const QPointF& pos) const;
    [[nodiscard]] int arrow_at(const QPointF& pos) const;

    std::shared_ptr<const FamilyGraph> graph_;
    std::vector<Side> sides_;
    QString message_;
    QString root_note_;

    QFont title_font_;
    QFont byline_font_;
    QFont small_font_;
    QFont small_italic_font_;
    QFont button_font_;

    std::vector<Card> cards_;
    std::vector<Button> buttons_;
    std::vector<Arrow> arrows_;
    std::vector<Note> notes_;
    QPointF offset_;

    QString selected_paper_;
    QString selected_earlier_;
    QString selected_later_;
    int hovered_arrow_ = -1;
    bool pressed_ = false;
    bool panning_ = false;
    QPointF press_pos_;
    QPoint last_global_pos_;
};

/// Closable workspace tab showing the ancestors and descendants of one paper.
class FamilyTreeTab final : public QWidget {
    Q_OBJECT

public:
    FamilyTreeTab(std::filesystem::path db_path, const QString& doc_id, QWidget* parent = nullptr);
    ~FamilyTreeTab() override;

    [[nodiscard]] const QString& root_id() const noexcept { return state_.root; }
    [[nodiscard]] FamilyShow showing() const noexcept { return state_.show; }

    void show_paper(const QString& doc_id, FamilyShow show);
    void go_back();
    /// Reads the library, the labels and the saved lookups again, keeping the current paper.
    void reload();

    void apply_theme();
    void apply_ui_font(const QFont& font);

    [[nodiscard]] FamilyTreeCanvas* canvas() const noexcept { return canvas_; }
    [[nodiscard]] FamilyLookup* lookup() const noexcept { return lookup_; }
    [[nodiscard]] bool is_loaded() const noexcept { return graph_ != nullptr; }

signals:
    void paper_open_requested(const QString& doc_id);
    void paper_reveal_in_library_requested(const QString& doc_id);
    void web_page_requested(const QUrl& url);
    void title_changed(const QString& title);

private:
    struct State {
        QString root;
        FamilyShow show = FamilyShow::Both;
        FamilyTreeView ancestors;
        FamilyTreeView descendants;

        [[nodiscard]] FamilyTreeView& view(FamilyDirection direction) noexcept {
            return direction == FamilyDirection::Ancestors ? ancestors : descendants;
        }
    };
    struct Loaded;

    void setup_ui();
    void apply_loaded(Loaded loaded);
    void rebuild_tree(bool keep_view);
    void refresh_canvas();
    void refresh_controls();
    void scroll_to_generation(int generation);
    void center_on_root();
    void navigate_to(const QString& id, FamilyShow show);
    [[nodiscard]] bool shows(FamilyDirection direction) const noexcept;
    [[nodiscard]] const FamilyTree& tree(FamilyDirection direction) const noexcept;
    [[nodiscard]] QString empty_message(const std::vector<FamilyDirection>& sides) const;
    void select_paper(const QString& id);
    void select_link(const QString& earlier, const QString& later);
    void show_paper_panel();
    void show_abstract(const QString& text);
    void read_stored_abstract(const FamilyPaper& paper);
    void show_link_panel();
    void search_online(FamilyDirection direction);
    /// References of the current paper that Mouse knows by little more than a title.
    [[nodiscard]] std::vector<FamilyPaper> unknown_references() const;
    [[nodiscard]] FamilyTreeCanvas::Search search_state(FamilyDirection direction) const;
    void set_search_error(FamilyDirection direction, const QString& message);
    [[nodiscard]] QString paper_name(const QString& id) const;
    [[nodiscard]] QString summary_text() const;
    /// The saved lookup for the current paper in `direction`, or null.
    [[nodiscard]] const FamilyOutsideRecord* saved_lookup(FamilyDirection direction) const;

    std::filesystem::path db_path_;
    std::shared_ptr<const FamilyGraph> graph_;
    std::vector<FamilyOutsideRecord> lookups_;
    FamilyPair trees_;
    State state_;
    std::vector<State> history_;
    FamilyDirection searching_for_ = FamilyDirection::Descendants;
    QString search_progress_;
    QString search_error_;
    QString search_error_root_;
    FamilyDirection search_error_side_ = FamilyDirection::Descendants;
    QString warning_;

    QString selected_paper_;
    QString selected_earlier_;
    QString selected_later_;

    std::shared_ptr<std::atomic<std::uint64_t>> load_generation_;
    QThreadPool* worker_pool_ = nullptr;
    FamilyLookup* lookup_ = nullptr;

    QToolButton* back_btn_ = nullptr;
    QToolButton* both_btn_ = nullptr;
    QToolButton* ancestors_btn_ = nullptr;
    QToolButton* descendants_btn_ = nullptr;
    QLabel* status_label_ = nullptr;
    QSplitter* splitter_ = nullptr;
    QScrollArea* scroll_ = nullptr;
    FamilyTreeCanvas* canvas_ = nullptr;

    QLabel* panel_kind_ = nullptr;
    QLabel* panel_title_ = nullptr;
    QLabel* panel_meta_ = nullptr;
    QLabel* panel_body_ = nullptr;
    QLabel* panel_note_ = nullptr;
    QPushButton* see_ancestors_btn_ = nullptr;
    QPushButton* see_descendants_btn_ = nullptr;
    QPushButton* open_btn_ = nullptr;
    QPushButton* reveal_btn_ = nullptr;
    QPushButton* web_btn_ = nullptr;
    QLabel* legend_ = nullptr;
};

/// "Operto 2000", or the start of the title when Mouse knows no author.
[[nodiscard]] QString family_byline(const FamilyPaper& paper);

}  // namespace mouse
