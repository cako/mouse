#pragma once

#include "settings.hpp"

class QApplication;

namespace mouse {

/// Captures the native system Qt style and palette once before applying custom themes.
void init_theme_system(QApplication& app);

/// Applies Dark, Light, or native System appearance to the application.
void apply_mouse_theme(QApplication& app, ThemeMode mode);

}  // namespace mouse
