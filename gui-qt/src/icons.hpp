#pragma once

#include <QColor>
#include <QIcon>

namespace mouse {

enum class IconId {
    Search = 0,
    AlertTriangle,
    CircleDot,
    Library,
    FileText,
    BookOpen,
    FolderOpen,
    Copy,
    Quote,
    Sparkles,
    References,
    CitedBy,
    SharedRefs,
    Lock,
    Unlock,
    Refresh,
    Sidebar,
    ChevronLeft,
    ChevronRight,
    Minus,
    Plus,
    FitWidth,
    FitContent,
    Columns,
    Tone,
    ExternalLink,
    Close,
    Palette,
    Hourglass,
    Trash,
    Map,
};

/// Renders and caches crisp 2x HiDPI geometric stroke icons.
[[nodiscard]] QIcon icon(IconId id, const QColor& color, int size_px = 16);

/// Returns the multi-resolution Precision Aegean application icon for dark or light themes.
[[nodiscard]] QIcon app_icon(bool dark_theme);

/// Returns the multi-resolution Precision Aegean application icon matching the active theme.
[[nodiscard]] QIcon app_icon();

/// Clears the cached icon map (invoked automatically on theme change).
void clear_icon_cache();

}  // namespace mouse
