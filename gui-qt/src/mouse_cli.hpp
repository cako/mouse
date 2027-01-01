#pragma once

#include <QString>

class QProcess;

namespace mouse {

/// Path of the `mouse` command: the installed one, else one built beside the app.
/// Returns plain "mouse" if there is neither.
[[nodiscard]] QString resolve_mouse_cli();

/// On Windows, prevents a spawned console subprocess (such as `mouse.exe`) from
/// opening or flashing a terminal window. No-op on other platforms.
void configure_hidden_console(QProcess* process);

}  // namespace mouse
