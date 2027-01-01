#pragma once

#include "family_labeller.hpp"
#include "family_tree.hpp"
#include "settings.hpp"

#include <QFont>
#include <QHash>
#include <QPair>
#include <QPainterPath>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QWidget>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QAction;
class QContextMenuEvent;
class QEvent;
class QFrame;
class QLabel;
class QMouseEvent;
class QPaintEvent;
class QResizeEvent;
class QSplitter;
class QThreadPool;
class QToolButton;
class QWheelEvent;

namespace mouse {

class FamilyLookup;

/// What the family tree tab shows around its paper.
enum class FamilyShow : std::uint8_t {
    Both,
    Ancestors,
    Descendants,
};

/// Axis along which generations flow from earlier to later papers.
enum class FamilyOrientation : std::uint8_t {
    Horizontal,  ///< Ancestors on the left, descendants on the right.
    Vertical,    ///< Ancestors above, descendants below.
};

/// Paints the visible part of a family tree: paper cards, labelled arrows and round buttons.
class FamilyTreeCanvas final : public QWidget {
    Q_OBJECT

public:
    enum class ButtonKind : std::uint8_t {
        Open,
        Close,
        More,
        Search,  ///< The online search at the end of the descendants.
    };
    /// What the end of the descendants says about searching online. Empty texts are not drawn.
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
    void set_orientation(FamilyOrientation orientation);
    [[nodiscard]] FamilyOrientation orientation() const noexcept { return orientation_; }
    [[nodiscard]] double zoom() const noexcept { return zoom_; }
    [[nodiscard]] QPointF pan() const noexcept { return pan_; }
    void center_on_root();
    void fit_to_view();
    void ensure_generation_visible(int generation);
    void set_message(const QString& message);
    void set_selected_paper(const QString& id);
    void set_selected_link(const QString& earlier, const QString& later);
    void set_selected_links(const std::vector<QPair<QString, QString>>& links);
    /// Marks the arrow whose label a model is writing now. Empty IDs mark none.
    void set_writing(const QString& earlier, const QString& later);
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
    [[nodiscard]] QString search_text() const;

signals:
    void paper_clicked(const QString& id);
    void paper_double_clicked(const QString& id);
    void link_clicked(const QString& earlier, const QString& later, bool toggle);
    void background_clicked();
    void card_context_menu_requested(const QString& id, const QPoint& global_pos);
    void link_context_menu_requested(const QString& earlier, const QString& later,
                                     const QPoint& global_pos);
    void open_requested(const QString& id, mouse::FamilyDirection direction);
    void close_requested(const QString& id, mouse::FamilyDirection direction);
    void more_requested(const QString& id, mouse::FamilyDirection direction);
    void search_requested();

protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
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
    [[nodiscard]] QPointF world_to_screen(const QPointF& p) const noexcept;
    [[nodiscard]] QPointF screen_to_world(const QPointF& p) const noexcept;
    [[nodiscard]] QRectF world_to_screen(const QRectF& r) const noexcept;
    [[nodiscard]] QRectF world_button_rect(const QString& id,
                                           ButtonKind kind,
                                           FamilyDirection direction) const;
    [[nodiscard]] const Card* find_card(const QString& id) const;
    [[nodiscard]] int card_at(const QPointF& pos) const;
    [[nodiscard]] int button_at(const QPointF& pos) const;
    [[nodiscard]] int arrow_at(const QPointF& pos) const;

    std::shared_ptr<const FamilyGraph> graph_;
    std::vector<Side> sides_;
    FamilyOrientation orientation_ = FamilyOrientation::Horizontal;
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
    QRectF bounds_;
    double zoom_ = 1.0;
    QPointF pan_;
    bool has_camera_ = false;
    QSize last_size_;

    QString selected_paper_;
    std::vector<QPair<QString, QString>> selected_links_;
    QString writing_earlier_;
    QString writing_later_;
    int hovered_arrow_ = -1;
    bool pressed_ = false;
    bool panning_ = false;
    QPointF press_pos_;
    QPointF last_mouse_pos_;
};

/// Closable workspace tab showing the ancestors and descendants of one paper.
class FamilyTreeTab final : public QWidget {
    Q_OBJECT

public:
    FamilyTreeTab(std::filesystem::path db_path, const QString& doc_id, QWidget* parent = nullptr);
    ~FamilyTreeTab() override;

    [[nodiscard]] const QString& root_id() const noexcept { return state_.root; }
    [[nodiscard]] FamilyShow showing() const noexcept { return state_.show; }
    [[nodiscard]] FamilyOrientation orientation() const noexcept { return orientation_; }

    void show_paper(const QString& doc_id, FamilyShow show);
    void set_orientation(FamilyOrientation orientation);
    void go_back();
    /// Reads the library, the labels and the saved lookups again, keeping the current paper.
    void reload();

    void apply_theme();
    void apply_ui_font(const QFont& font);

    [[nodiscard]] FamilyTreeCanvas* canvas() const noexcept { return canvas_; }
    [[nodiscard]] FamilyLookup* lookup() const noexcept { return lookup_; }
    /// The model to ask when the user wants connections labelled.
    void set_label_choice(const LinkLabelChoice& choice);
    /// Replaces the mouse command, both for finding text to label from and for labelling.
    void set_label_command_for_test(const QString& program, const QStringList& arguments);
    [[nodiscard]] bool is_loaded() const noexcept { return graph_ != nullptr; }

signals:
    void paper_open_requested(const QString& doc_id);
    void paper_reveal_in_library_requested(const QString& doc_id);
    void outside_paper_resolve_requested(const FamilyPaper& paper);
    void web_page_requested(const QUrl& url);
    void title_changed(const QString& title);
    /// Labelling needs a model to be chosen first, or an API key for the chosen one.
    void label_settings_requested(bool needs_key);

private:
    using LinkId = QPair<QString, QString>;  ///< The earlier and the later paper.

    /// Labelling in progress. Answers come in the order of `links`.
    struct LabelJob {
        std::vector<LinkId> links;
        LinkLabelChoice choice;
        std::size_t done = 0;
        int labelled = 0;
        int unclear = 0;
        int cut_off = 0;
        int unusable = 0;
        int without_text = 0;
    };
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
    void select_link(const QString& earlier, const QString& later, bool toggle = false);
    void select_all_links();
    void clear_selection();
    void show_card_menu(const QString& id, const QPoint& global_pos);
    void show_link_menu(const QString& earlier, const QString& later, const QPoint& global_pos);
    void show_paper_panel(bool open_bar = true);
    void show_abstract(const QString& text);
    void read_stored_abstract(const FamilyPaper& paper);
    void show_link_panel();
    void refresh_link_actions();
    void show_details_bar();
    void hide_details_bar();
    void setup_labelling(QFrame* toolbar);
    /// Reads the abstracts the papers still need and then calls `then` with the links.
    void prepare_links(const std::vector<LinkId>& links,
                       std::function<void(const std::vector<FamilyLinkEnds>&)> then);
    void find_links_with_text();
    void start_labelling(std::vector<LinkId> links);
    void stop_labelling(const QString& message);
    void take_answer(const FamilyLabelAnswer& answer);
    void mark_writing();
    void delete_label(const LinkId& id);
    /// Swaps in a copy of the graph changed by `change`; the canvas shares the old one.
    void change_graph(const std::function<void(FamilyGraph&)>& change);
    void refresh_label_button();
    [[nodiscard]] bool has_hand_label(const LinkId& id) const;
    [[nodiscard]] std::vector<LinkId> links_to_label() const;
    [[nodiscard]] std::vector<LinkId> links_to_relabel() const;
    [[nodiscard]] std::vector<LinkId> selected_links_to_label() const;
    [[nodiscard]] QString label_result_text(const LabelJob& job) const;
    void search_online();
    [[nodiscard]] FamilyTreeCanvas::Search search_state() const;
    void set_search_error(const QString& message);
    [[nodiscard]] QString paper_name(const QString& id) const;
    [[nodiscard]] QString summary_text() const;
    /// The saved search for papers citing the current one, or null.
    [[nodiscard]] const FamilyOutsideRecord* saved_lookup() const;

    std::filesystem::path db_path_;
    std::shared_ptr<const FamilyGraph> graph_;
    std::vector<FamilyOutsideRecord> lookups_;
    FamilyPair trees_;
    State state_;
    FamilyOrientation orientation_ = FamilyOrientation::Horizontal;
    std::vector<State> history_;
    QString search_error_;
    QString search_error_root_;
    QString warning_;

    QString selected_paper_;
    QString selected_earlier_;
    QString selected_later_;
    std::vector<LinkId> selected_links_;

    std::shared_ptr<std::atomic<std::uint64_t>> load_generation_;
    QThreadPool* worker_pool_ = nullptr;
    FamilyLookup* lookup_ = nullptr;

    FamilyLabeller* text_finder_ = nullptr;
    FamilyLabeller* labeller_ = nullptr;
    LinkLabelChoice label_choice_;
    std::vector<LinkId> shown_links_;  ///< The arrows on screen that carry labels.
    QHash<LinkId, bool> has_text_;     ///< Whether there is text to label a link from.
    std::vector<LinkId> finding_;      ///< Links `text_finder_` is looking at.
    QString find_error_;
    std::optional<LabelJob> job_;
    std::uint64_t job_id_ = 0;
    std::uint64_t labels_version_ = 0;  ///< Counts saved changes, to notice an outdated reload.
    QString label_note_;

    QToolButton* back_btn_ = nullptr;
    QToolButton* both_btn_ = nullptr;
    QToolButton* ancestors_btn_ = nullptr;
    QToolButton* descendants_btn_ = nullptr;
    QToolButton* horizontal_btn_ = nullptr;
    QToolButton* vertical_btn_ = nullptr;
    QToolButton* fit_btn_ = nullptr;
    QToolButton* label_btn_ = nullptr;
    QToolButton* label_menu_btn_ = nullptr;
    QToolButton* label_link_btn_ = nullptr;
    QToolButton* delete_label_btn_ = nullptr;
    QToolButton* legend_btn_ = nullptr;
    QAction* relabel_action_ = nullptr;
    QLabel* status_label_ = nullptr;
    QSplitter* splitter_ = nullptr;
    FamilyTreeCanvas* canvas_ = nullptr;

    QFrame* details_bar_ = nullptr;
    int last_details_height_ = 160;
    QLabel* panel_kind_ = nullptr;
    QLabel* panel_title_ = nullptr;
    QLabel* panel_meta_ = nullptr;
    QLabel* panel_body_ = nullptr;
    QLabel* panel_note_ = nullptr;
    QToolButton* details_close_btn_ = nullptr;
};

/// "Operto 2000", or the start of the title when Mouse knows no author.
[[nodiscard]] QString family_byline(const FamilyPaper& paper);

}  // namespace mouse
