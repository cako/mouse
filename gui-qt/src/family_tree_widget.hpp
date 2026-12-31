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

/// Paints the visible part of a family tree: paper cards, labelled arrows and round buttons.
class FamilyTreeCanvas final : public QWidget {
    Q_OBJECT

public:
    enum class ButtonKind : std::uint8_t {
        Open,
        Close,
        More,
    };

    explicit FamilyTreeCanvas(QWidget* parent = nullptr);

    void set_content(std::shared_ptr<const FamilyGraph> graph,
                     FamilyTree tree,
                     FamilyTreeView::Visible visible,
                     const QString& empty_message);
    void set_message(const QString& message);
    void set_selected_paper(const QString& id);
    void set_selected_link(const QString& earlier, const QString& later);
    void apply_ui_font(const QFont& font);

    /// Card rectangle of a visible paper in widget coordinates (null if it is not on screen).
    [[nodiscard]] QRectF card_rect(const QString& id) const;
    [[nodiscard]] QRectF button_rect(const QString& id, ButtonKind kind) const;
    /// Text drawn on the arrow between two visible papers, e.g. "not labelled yet".
    [[nodiscard]] QString arrow_text(const QString& earlier, const QString& later) const;
    [[nodiscard]] QPointF arrow_point(const QString& earlier, const QString& later) const;
    [[nodiscard]] QRectF generation_rect(int generation) const;

signals:
    void paper_clicked(const QString& id);
    void link_clicked(const QString& earlier, const QString& later);
    void open_requested(const QString& id);
    void close_requested(const QString& id);
    void more_requested(const QString& id);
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
    void rebuild_layout();
    void rebuild_arrows();
    void update_offset();
    [[nodiscard]] const Card* find_card(const QString& id) const;
    [[nodiscard]] int card_at(const QPointF& pos) const;
    [[nodiscard]] int button_at(const QPointF& pos) const;
    [[nodiscard]] int arrow_at(const QPointF& pos) const;

    std::shared_ptr<const FamilyGraph> graph_;
    FamilyTree tree_;
    FamilyTreeView::Visible visible_;
    QString message_;
    QString empty_message_;

    QFont title_font_;
    QFont byline_font_;
    QFont small_font_;
    QFont small_italic_font_;
    QFont button_font_;

    std::vector<Card> cards_;
    std::vector<Button> buttons_;
    std::vector<Arrow> arrows_;
    QRectF empty_message_rect_;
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

/// Closable workspace tab showing the ancestors or descendants of one paper.
class FamilyTreeTab final : public QWidget {
    Q_OBJECT

public:
    FamilyTreeTab(std::filesystem::path db_path, const QString& doc_id, QWidget* parent = nullptr);
    ~FamilyTreeTab() override;

    [[nodiscard]] const QString& root_id() const noexcept { return state_.root; }
    [[nodiscard]] FamilyDirection direction() const noexcept { return state_.direction; }

    void show_paper(const QString& doc_id, FamilyDirection direction);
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
        FamilyDirection direction = FamilyDirection::Descendants;
        FamilyTreeView view;
    };
    struct Loaded;

    void setup_ui();
    void apply_loaded(Loaded loaded);
    void rebuild_tree(bool keep_view);
    void refresh_canvas();
    void refresh_controls();
    void scroll_to_generation(int generation);
    void navigate_to(const QString& id, FamilyDirection direction);
    void select_paper(const QString& id);
    void select_link(const QString& earlier, const QString& later);
    void show_paper_panel();
    void show_abstract(const QString& text);
    void read_stored_abstract(const FamilyPaper& paper);
    void show_link_panel();
    void look_outside();
    [[nodiscard]] QString paper_name(const QString& id) const;
    [[nodiscard]] QString summary_text() const;
    /// The saved lookup for the current paper and direction, or null.
    [[nodiscard]] const FamilyOutsideRecord* current_lookup() const;

    std::filesystem::path db_path_;
    std::shared_ptr<const FamilyGraph> graph_;
    std::vector<FamilyOutsideRecord> lookups_;
    FamilyTree tree_;
    State state_;
    std::vector<State> history_;
    bool show_outside_ = false;
    bool view_is_stale_ = false;
    QString warning_;

    QString selected_paper_;
    QString selected_earlier_;
    QString selected_later_;

    std::shared_ptr<std::atomic<std::uint64_t>> load_generation_;
    QThreadPool* worker_pool_ = nullptr;
    FamilyLookup* lookup_ = nullptr;

    QToolButton* back_btn_ = nullptr;
    QToolButton* ancestors_btn_ = nullptr;
    QToolButton* descendants_btn_ = nullptr;
    QToolButton* outside_btn_ = nullptr;
    QToolButton* look_btn_ = nullptr;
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
