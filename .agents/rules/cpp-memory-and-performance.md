# C++ / Qt6 Memory Management, Lifetime Safety & Performance Guidelines

Mandatory engineering rules for `gui-qt/` (C++23 / Qt6) to prevent use-after-free bugs, data races, leaks, `nullptr`-check bloat, UI jank, and unbounded memory growth.

---

## 1. Ownership & Pointer Discipline (No `nullptr` Soup)

- **Always wrap C-library handles in RAII**: Never manage raw `fz_context*`, `fz_display_list*`, `fz_stext_page*`, `fz_outline*`, `fz_link*`, `ddjvu_page_t*`, `ddjvu_format_t*`, `miniexp_t`, `sqlite3*`, `sqlite3_stmt*`, `CFTypeRef`, or `PCREDENTIALW` with manual release calls across exit paths. Use `std::unique_ptr` with a custom deleter or a tiny non-copyable scope guard.
- **Encode nullability in the type system**:
  - **Always-present Qt child widgets** constructed unconditionally in the constructor and never destroyed early must NOT accumulate defensive `if (foo_ != nullptr)` checks across every method.
  - **Always-present non-widget `QObject`s** (e.g., `QTimer`) should be direct value members (`QTimer debounce_timer_{this};`) where practical rather than heap-allocated raw pointers.
  - **Genuinely optional, transient, or cross-widget non-owning `QObject*`s** (`QProcess*`, `QNetworkReply*`, reparented widgets like `status_pill_`, cached `QAbstractItemModel*`) MUST be stored as `QPointer<T>`.
- **Delete dead pointers immediately**: When refactoring UI (e.g., moving menu actions into a dialog), remove obsolete member pointers and their guards in the same commit. Never leave permanently-null `T* x_ = nullptr;` fields behind.
- **No raw pointers to ephemeral storage**: Never return raw pointers into `static thread_local` scratch buffers or internal `std::vector`s across public/private boundaries where callers might hold them across mutations or event loops. Return `std::optional<T>` or `T` by value.
- **Polymorphic base classes** (`DocumentBackend`, etc.): Explicitly `= delete` copy and move operations (C++ Core Guidelines C.67).

---

## 2. Lifetime Safety Across Event Loops, Signals & Threads

- **Snapshot data by value before any nested event loop**: Any call to `QMenu::exec()`, `QDialog::exec()`, `QMessageBox::*`, or `QFileDialog::*` pumps the event loop—background inbox watchers, timers, or async search completions can mutate models or close tabs while the modal is open.
  - Copy needed fields (`paper->id`, `paper->title`, `PaperReference`, etc.) by value *before* calling `exec()` or `reload_database()`.
  - Never rely on raw row/tab indices remaining valid across `exec()`; capture `QPointer<T>` or stable IDs (`doc_id`) instead.
  - Guard `this` and target widgets with `QPointer` whenever accessing members after a nested modal call.
  - Prefer non-blocking heap dialogs (`WA_DeleteOnClose` + `open()`) for asynchronously triggered notifications (e.g., update checks), and never stack a modal on top of an already-active `QApplication::activeModalWidget()`.
- **Never use `QPointer` as a cross-thread keep-alive**: Checking `if (!guard)` on a worker thread and then calling `QMetaObject::invokeMethod(guard.data(), ...)` is a TOCTOU use-after-free. Always post via `QCoreApplication::instance()` and inspect `guard` on the GUI thread:
  ```cpp
  if (auto* app = QCoreApplication::instance()) {
      QMetaObject::invokeMethod(
          app,
          [guard, result = std::move(result)]() mutable {
              if (guard) { /* safe on GUI thread */ }
          },
          Qt::QueuedConnection);
  }
  ```
- **Always pass `this` as the `QObject::connect` context** whenever a lambda captures `[this]` or a reference to a member of `this` (`[this, &tab]`). Passing a child widget (`page`) instead of `this` allows signals during destruction to invoke the lambda after member destructors have run.
- **`QProcess` & `QNetworkReply` lifecycle**:
  - Always `disconnect(this)` before calling `abort()` or `deleteLater()`.
  - For `QProcess`, only treat `QProcess::FailedToStart` as terminal in `errorOccurred` (Qt emits both `errorOccurred` and `finished` on crashes). Capture `QPointer<QProcess>` in slots and ignore stale processes.
  - Terminate/kill any running child `QProcess` in the owning widget's destructor.
  - Capture the `QNetworkReply*` directly in `finished` lambdas so `deleteLater()` is never skipped on generation mismatch, and abort active fetches in `QDialog::done()` as well as `~Dialog()`.
- **Drain thread pools on exit**: Never leak raw `new QThreadPool()` singletons. Parent shared pools to `QCoreApplication::instance()` (stored in a `static QPointer<QThreadPool>`) and connect `QCoreApplication::aboutToQuit` to `clear(); waitForDone();`.

---

## 3. C-Library FFI Safety (MuPDF, DjVuLibre, SQLite, OS APIs)

- **MuPDF (`fz_context`)**: Never execute MuPDF operations (`fz_try`, `fz_load_page`, `fz_drop_*`, `fz_keep_*`) on a shared `base_ctx_` after `open()` completes—`fz_context` embeds non-thread-safe error/warning state. Keep `base_ctx_` read-only as a clone template and clone a per-call `FzContextPtr` (`fz_clone_context`).
- **No C++ exceptions across `fz_try` (`setjmp`/`longjmp`) or C callbacks**: Keep C++ container/string allocations outside `fz_try` blocks, and wrap every C callback (`fz_search_callback_fn`, etc.) in `try { ... } catch (...)`.
- **SQLite**: Use `sqlite3_close_v2` in RAII deleters. Always evaluate `sqlite3_column_blob()` / `sqlite3_column_text()` in a separate statement *before* calling `sqlite3_column_bytes()` (C++ argument evaluation order is unspecified).
- **Signal handlers (`crash_logger.cpp`)**: Only call async-signal-safe functions; warm up glibc `::backtrace()` during startup, guard re-entry with `std::atomic_flag`, never set `SA_NODEFER`, and retry `EINTR` on POSIX `write()`.

---

## 4. Latency & UI Responsiveness

- **Keep the GUI thread under ~8–16 ms per frame**: Never run blocking filesystem walks, full-library SQLite scans, PDF/DjVu rendering, or synchronous HTTP calls on the main thread. Offload heavy work to worker thread pools or `QProcess`.
- **Coalesce bursty events**: Debounce typing/search queries, splitter/resize geometry changes, and `QFileSystemWatcher` bursts. Use monotonic generation/epoch counters to discard stale async results immediately.
- **Keep `paint()` / `sizeHint()` allocation-free**: Never construct temporary `QObject`s, `QStyledItemDelegate`s, `QFont`s, or `QFontMetrics` per cell in `paint()`. Cache font metrics and bounded elided-text lookup tables per delegate.
- **Set explicit network timeouts and re-entrancy guards**: Always call `QNetworkRequest::setTransferTimeout(...)` and prevent overlapping multi-step async workflows (e.g., concurrent self-updates or fetches).

---

## 5. Memory Footprint & Cache Discipline

- **Every cache must have a hard bound and eviction policy**:
  - `QPixmap` / `QImage` caches MUST enforce a strict byte or page-count cap (e.g., `kMaxCacheBytes` for `page_cache_`, `kMaxFallbackCachePages` for `fallback_cache_`, `kMaxPreviewPageCache` for link previews) and evict entries furthest from the current viewport first.
  - Delegate text/elide caches must cap entry counts.
- **Separate `doc_epoch_` from `render_epoch_`**: Tag async render callbacks with both document epoch and zoom/render epoch so an in-flight render from a previous document can never poison the new document's cache.
- **Hide before `deleteLater()`**: When rebuilding dynamic widget lists/chips, call `w->hide()` before `w->deleteLater()` (without detaching `setParent(nullptr)`, so parent destruction still cleans up if the event loop doesn't spin).
- **Verify with sanitizers**: Whenever changing C++ ownership, threading, or C-FFI code, build and run tests with ASan + UBSan:
  ```bash
  cmake -S gui-qt -B gui-qt/build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DMOUSE_ENABLE_SANITIZERS=ON
  cmake --build gui-qt/build-asan -j
  ctest --test-dir gui-qt/build-asan --output-on-failure
  ```
