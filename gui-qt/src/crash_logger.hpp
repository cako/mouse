#pragma once

#include <filesystem>

namespace mouse {

/// Returns the default log file path (`~/.mouse/logs/mouse-qt.log`).
[[nodiscard]] std::filesystem::path default_crash_log_path();

/// Installs Qt warning/critical/fatal logging, std::terminate handler, and fatal
/// signal handlers (POSIX) / unhandled exception filter (Windows).
/// Safe to call once at startup. Returns the resolved log file path (empty on failure).
std::filesystem::path install_crash_logger(const std::filesystem::path& log_path = {});

/// Returns the currently active crash log path, or empty if not installed.
[[nodiscard]] std::filesystem::path active_crash_log_path();

/// Writes a timestamped message line to the active crash log (thread-safe).
void log_crash_message(const char* level, const char* message);

}  // namespace mouse
