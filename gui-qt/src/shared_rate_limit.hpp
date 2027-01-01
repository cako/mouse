#pragma once

#include <QString>
#include <chrono>
#include <functional>

class QObject;

namespace mouse {

/// Least time between two requests to OpenAlex, as in mouse-core.
inline constexpr std::chrono::milliseconds kOpenAlexSpacing{120};

/// Calls `then` on the GUI thread once `provider` may be asked again, counting the requests of
/// every Mouse process: it takes turns through the lock files that the mouse command uses
/// (`~/.mouse/locks/<provider>.lock`). Does not call it if `context` is gone by then.
void after_shared_rate_limit(const QString& provider, std::chrono::milliseconds spacing,
                             QObject* context, std::function<void()> then);

/// Waits for a turn on the calling thread. Without a usable lock file it returns at once.
void wait_for_shared_rate_limit(const QString& provider, std::chrono::milliseconds spacing);

}  // namespace mouse
