#pragma once

#include "search_query.hpp"

#include <QFrame>
#include <QWidget>
#include <cstddef>
#include <string>
#include <vector>

class QHBoxLayout;
class QFont;

namespace mouse {

/// Compact horizontal bar displaying removable/editable filter chips and non-fatal query warnings.
class SearchChipBar final : public QWidget {
    Q_OBJECT

public:
    explicit SearchChipBar(QWidget* parent = nullptr);

    void set_state(const std::vector<FilterChip>& chips,
                   const std::vector<std::string>& warnings);
    void apply_font(const QFont& font);
    void refresh_theme_icons();

signals:
    void remove_chip_requested(std::size_t span_start, std::size_t span_end);
    void edit_chip_requested(std::size_t span_start, std::size_t span_end);
    void clear_all_chips_requested();

private:
    void rebuild();

    QHBoxLayout* layout_ = nullptr;
    std::vector<FilterChip> chips_;
    std::vector<std::string> warnings_;
    QFont chip_font_;
};

}  // namespace mouse
