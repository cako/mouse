#include "crash_logger.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QString>
#include <QtGlobal>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#else
#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace mouse {

namespace {

constexpr std::uintmax_t kMaxLogBytes = 2U * 1024U * 1024U;  // 2 MiB
constexpr int kMaxBacktraceFrames = 64;

std::mutex g_log_mutex;
std::filesystem::path g_log_path;
std::atomic<int> g_log_fd{-1};
std::atomic_flag g_in_fatal_signal = ATOMIC_FLAG_INIT;
bool g_handlers_installed = false;
std::atomic<QtMessageHandler> g_prev_qt_handler{nullptr};
std::atomic<std::terminate_handler> g_prev_terminate{nullptr};

#ifdef _WIN32
void write_raw_fd(int fd, const char* data, std::size_t len) noexcept {
    if (fd < 0 || data == nullptr || len == 0) {
        return;
    }
    while (len > 0) {
        const unsigned int chunk = static_cast<unsigned int>(std::min<std::size_t>(len, 1U << 20));
        const int n = ::_write(fd, data, chunk);
        if (n <= 0) {
            break;
        }
        data += static_cast<std::size_t>(n);
        len -= static_cast<std::size_t>(n);
    }
}
#else
void write_raw_fd(int fd, const char* data, std::size_t len) noexcept {
    if (fd < 0 || data == nullptr || len == 0) {
        return;
    }
    while (len > 0) {
        const ssize_t n = ::write(fd, data, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        data += static_cast<std::size_t>(n);
        len -= static_cast<std::size_t>(n);
    }
}
#endif

void write_cstr_fd(int fd, const char* s) noexcept {
    if (s != nullptr) {
        write_raw_fd(fd, s, std::strlen(s));
    }
}

const char* signal_name(int sig) noexcept {
    switch (sig) {
        case SIGSEGV:
            return "SIGSEGV (segmentation fault)";
        case SIGABRT:
            return "SIGABRT (abort)";
        case SIGFPE:
            return "SIGFPE (floating-point exception)";
        case SIGILL:
            return "SIGILL (illegal instruction)";
#ifdef SIGBUS
        case SIGBUS:
            return "SIGBUS (bus error)";
#endif
        default:
            return "UNKNOWN_SIGNAL";
    }
}

void dump_backtrace_fd(int fd) noexcept {
#ifndef _WIN32
    std::array<void*, kMaxBacktraceFrames> frames{};
    const int count = ::backtrace(frames.data(), static_cast<int>(frames.size()));
    if (count > 0) {
        write_cstr_fd(fd, "Backtrace:\n");
        ::backtrace_symbols_fd(frames.data(), count, fd);
    }
#else
    (void)fd;
#endif
}

void fatal_signal_handler(int sig) noexcept {
    if (!g_in_fatal_signal.test_and_set(std::memory_order_acq_rel)) {
        const int fd = g_log_fd.load(std::memory_order_relaxed);
        if (fd >= 0) {
            write_cstr_fd(fd, "\n[FATAL] Caught signal: ");
            write_cstr_fd(fd, signal_name(sig));
            write_cstr_fd(fd, "\n");
            dump_backtrace_fd(fd);
        }
    }
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

#ifdef _WIN32
LONG WINAPI windows_exception_handler(EXCEPTION_POINTERS* info) noexcept {
    const int fd = g_log_fd.load(std::memory_order_relaxed);
    if (fd >= 0) {
        write_cstr_fd(fd, "\n[FATAL] Unhandled Windows exception\n");
        if (info != nullptr && info->ExceptionRecord != nullptr) {
            char buf[96]{};
            const DWORD code = info->ExceptionRecord->ExceptionCode;
            const int n = std::snprintf(buf, sizeof(buf), "ExceptionCode=0x%08lX\n",
                                        static_cast<unsigned long>(code));
            if (n > 0) {
                write_raw_fd(fd, buf, static_cast<std::size_t>(n));
            }
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

void terminate_handler() noexcept {
    const int fd = g_log_fd.load(std::memory_order_relaxed);
    if (fd >= 0) {
        write_cstr_fd(fd, "\n[FATAL] std::terminate called");
        if (const std::exception_ptr ep = std::current_exception()) {
            try {
                std::rethrow_exception(ep);
            } catch (const std::exception& ex) {
                write_cstr_fd(fd, ": ");
                write_cstr_fd(fd, ex.what());
            } catch (...) {
                write_cstr_fd(fd, ": unknown non-std exception");
            }
        }
        write_cstr_fd(fd, "\n");
        dump_backtrace_fd(fd);
    }
    if (const auto prev = g_prev_terminate.load(std::memory_order_acquire); prev != nullptr) {
        prev();
    }
    std::abort();
}

void write_log_line_locked(const char* level, const char* message) {
    const int fd = g_log_fd.load(std::memory_order_relaxed);
    if (fd < 0) {
        return;
    }
    const QByteArray ts = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toUtf8();
    write_raw_fd(fd, ts.constData(), static_cast<std::size_t>(ts.size()));
    write_cstr_fd(fd, " [");
    write_cstr_fd(fd, level != nullptr ? level : "INFO");
    write_cstr_fd(fd, "] ");
    if (message != nullptr) {
        write_cstr_fd(fd, message);
    }
    write_cstr_fd(fd, "\n");
}

void qt_message_handler(QtMsgType type, const QMessageLogContext& context, const QString& msg) {
    const char* level = nullptr;
    switch (type) {
        case QtWarningMsg:
            level = "WARN";
            break;
        case QtCriticalMsg:
            level = "ERROR";
            break;
        case QtFatalMsg:
            level = "FATAL";
            break;
        case QtDebugMsg:
        case QtInfoMsg:
            break;
    }

    if (level != nullptr) {
        QByteArray utf8 = msg.toUtf8();
        if (context.file != nullptr && context.line > 0) {
            const QByteArray loc =
                QStringLiteral(" (%1:%2)").arg(QString::fromUtf8(context.file)).arg(context.line).toUtf8();
            utf8.append(loc);
        }
        std::lock_guard<std::mutex> lock(g_log_mutex);
        write_log_line_locked(level, utf8.constData());
        if (type == QtFatalMsg) {
            const int fd = g_log_fd.load(std::memory_order_relaxed);
            if (fd >= 0) {
                dump_backtrace_fd(fd);
            }
        }
    }

    if (const auto prev = g_prev_qt_handler.load(std::memory_order_acquire); prev != nullptr) {
        prev(type, context, msg);
    } else if (level != nullptr) {
        const QByteArray utf8 = msg.toUtf8();
        std::fprintf(stderr, "%s\n", utf8.constData());
        std::fflush(stderr);
    }
}

void rotate_if_needed(const std::filesystem::path& path) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec || sz < kMaxLogBytes) {
        return;
    }
    std::filesystem::path backup = path;
    backup += ".1";
    std::filesystem::remove(backup, ec);
    ec.clear();
    std::filesystem::rename(path, backup, ec);
}

int open_log_fd(const std::filesystem::path& path) {
#ifdef _WIN32
    return ::_wopen(path.c_str(), _O_WRONLY | _O_CREAT | _O_APPEND | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
    return ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
#endif
}

#ifndef _WIN32
constexpr std::size_t kAltStackBytes = 64U * 1024U;
std::array<char, kAltStackBytes> g_alt_stack_mem{};

void install_posix_signal(int sig) noexcept {
    struct sigaction sa{};
    sa.sa_handler = fatal_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_ONSTACK;
    (void)::sigaction(sig, &sa, nullptr);
}
#endif

}  // namespace

std::filesystem::path default_crash_log_path() {
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return std::filesystem::path(home) / ".mouse" / "logs" / "mouse-qt.log";
    }
#ifdef _WIN32
    if (const char* profile = std::getenv("USERPROFILE"); profile != nullptr && *profile != '\0') {
        return std::filesystem::path(profile) / ".mouse" / "logs" / "mouse-qt.log";
    }
#endif
    return std::filesystem::path("./logs/mouse-qt.log");
}

std::filesystem::path install_crash_logger(const std::filesystem::path& log_path) {
    std::lock_guard<std::mutex> lock(g_log_mutex);

    const std::filesystem::path target = log_path.empty() ? default_crash_log_path() : log_path;
    std::error_code ec;
    if (target.has_parent_path()) {
        std::filesystem::create_directories(target.parent_path(), ec);
        if (ec) {
            return {};
        }
    }

    rotate_if_needed(target);
    const int new_fd = open_log_fd(target);
    if (new_fd < 0) {
        return {};
    }

    const int old_fd = g_log_fd.exchange(new_fd, std::memory_order_acq_rel);
    if (old_fd >= 0) {
#ifdef _WIN32
        (void)::_close(old_fd);
#else
        (void)::close(old_fd);
#endif
    }
    g_log_path = target;

    const std::string header = std::string("mouse-qt session start (version ") + MOUSE_VERSION +
                               ", pid " + std::to_string(
#ifdef _WIN32
                                              static_cast<unsigned long>(::GetCurrentProcessId())
#else
                                              static_cast<long>(::getpid())
#endif
                                                  ) +
                               ")";
    write_log_line_locked("INFO", header.c_str());

    if (!g_handlers_installed) {
#ifndef _WIN32
        // Warm up glibc's libgcc_s dlopen outside signal context so ::backtrace()
        // is safe to call from fatal_signal_handler.
        std::array<void*, 4> warmup{};
        (void)::backtrace(warmup.data(), static_cast<int>(warmup.size()));
#endif
        g_prev_qt_handler.store(qInstallMessageHandler(qt_message_handler),
                                std::memory_order_release);
        g_prev_terminate.store(std::set_terminate(terminate_handler),
                               std::memory_order_release);
        g_handlers_installed = true;
    }

#ifdef _WIN32
    std::signal(SIGSEGV, fatal_signal_handler);
    std::signal(SIGABRT, fatal_signal_handler);
    std::signal(SIGFPE, fatal_signal_handler);
    std::signal(SIGILL, fatal_signal_handler);
    ::SetUnhandledExceptionFilter(windows_exception_handler);
#else
    stack_t alt{};
    alt.ss_sp = g_alt_stack_mem.data();
    alt.ss_size = g_alt_stack_mem.size();
    alt.ss_flags = 0;
    (void)::sigaltstack(&alt, nullptr);

    install_posix_signal(SIGSEGV);
    install_posix_signal(SIGABRT);
    install_posix_signal(SIGFPE);
    install_posix_signal(SIGILL);
#ifdef SIGBUS
    install_posix_signal(SIGBUS);
#endif
#endif

    return g_log_path;
}

std::filesystem::path active_crash_log_path() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    return g_log_path;
}

void log_crash_message(const char* level, const char* message) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    write_log_line_locked(level, message);
}

}  // namespace mouse
