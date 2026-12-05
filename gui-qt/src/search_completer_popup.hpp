#pragma once

#include "database.hpp"
#include "search_query.hpp"

#include <QFrame>
#include <QString>
#include <vector>

class QKeyEvent;
class QListWidget;
class QListWidgetItem;

namespace mouse {

/// Non-focus-stealing autocomplete popup for search qualifier keys and facet values.
class SearchCompleterPopup final : public QFrame {
    Q_OBJECT

public:
    struct Suggestion {
        QString label;
        QString detail;
        QString insert_text;
        bool keep_open = false;
    };

    explicit SearchCompleterPopup(QWidget* parent = nullptr);

    void show_suggestions(QWidget* anchor,
                          const std::vector<Suggestion>& items,
                          bool passive_mode = false);
    void reposition(QWidget* anchor);
    void hide_popup();
    [[nodiscard]] bool handle_key_event(QKeyEvent* event);
    void apply_font(const QFont& font);

    [[nodiscard]] int suggestion_count() const;
    [[nodiscard]] int current_row() const;

signals:
    void suggestion_chosen(const mouse::SearchCompleterPopup::Suggestion& item);

private:
    void activate_item(QListWidgetItem* item);

    QListWidget* list_ = nullptr;
    std::vector<Suggestion> items_;
    bool passive_mode_ = false;
};

/// Generates ranked autocomplete suggestions for the given completion context and DB facets.
[[nodiscard]] std::vector<SearchCompleterPopup::Suggestion> build_search_suggestions(
    const CompletionContext& ctx,
    const SearchFacets& facets);

}  // namespace mouse
