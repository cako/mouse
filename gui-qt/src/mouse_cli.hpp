#pragma once

#include <QString>

namespace mouse {

/// Path of the `mouse` command: the installed one, else one built beside the app.
/// Returns plain "mouse" if there is neither.
[[nodiscard]] QString resolve_mouse_cli();

}  // namespace mouse
