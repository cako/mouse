cmake_minimum_required(VERSION 3.24)
# Single source of truth for version: read [workspace.package].version from ../Cargo.toml
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../Cargo.toml" _mouse_ver_line
     REGEX "^version = \"[0-9]+\\.[0-9]+\\.[0-9]+\"$" LIMIT_COUNT 1)
if(_mouse_ver_line MATCHES "\"([0-9]+\\.[0-9]+\\.[0-9]+)\"")
    set(MOUSE_APP_VERSION "${CMAKE_MATCH_1}")
else()
    set(MOUSE_APP_VERSION "0.0.0")
endif()
project(mouse-qt VERSION ${MOUSE_APP_VERSION} LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(MOUSE_ENABLE_SANITIZERS "Enable ASan/UBSan in debug builds" OFF)

find_package(Threads REQUIRED)
find_package(Qt6 REQUIRED COMPONENTS Core Widgets Network)
find_package(Qt6 QUIET COMPONENTS Pdf PdfWidgets)
if(UNIX AND NOT APPLE)
    find_package(Qt6 QUIET COMPONENTS DBus)
endif()
find_package(SQLite3 REQUIRED)
find_package(unofficial-libmupdf CONFIG QUIET)
set(MOUSE_FOUND_MUPDF FALSE)
if(unofficial-libmupdf_FOUND)
    set(MOUSE_FOUND_MUPDF TRUE)
    set(MOUSE_MUPDF_TARGET unofficial::libmupdf::libmupdf)
else()
    find_path(MUPDF_INCLUDE_DIR NAMES mupdf/fitz.h)
    find_library(MUPDF_LIBRARY NAMES mupdf libmupdf)
    if(MUPDF_INCLUDE_DIR AND MUPDF_LIBRARY)
        set(MOUSE_FOUND_MUPDF TRUE)
        set(MOUSE_MUPDF_TARGET ${MUPDF_LIBRARY})
    endif()
endif()
find_path(DJVU_INCLUDE_DIR NAMES libdjvu/ddjvuapi.h)
find_library(DJVU_LIBRARY NAMES djvulibre)

function(mouse_configure_warnings target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /W4)
    else()
        target_compile_options(${target_name} PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
        )
        if(MOUSE_ENABLE_SANITIZERS)
            target_compile_options(${target_name} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${target_name} PRIVATE -fsanitize=address,undefined)
        endif()
    endif()
endfunction()

add_library(mouse_qt_core STATIC
    src/paper.hpp
    src/citation.hpp
    src/citation.cpp
    src/crash_logger.hpp
    src/crash_logger.cpp
    src/crossref.hpp
    src/crossref.cpp
    src/database.hpp
    src/database.cpp
    src/family_labeller.hpp
    src/family_labeller.cpp
    src/family_lookup.hpp
    src/family_lookup.cpp
    src/family_tree.hpp
    src/family_tree.cpp
    src/gemini_client.hpp
    src/gemini_client.cpp
    src/mouse_cli.hpp
    src/mouse_cli.cpp
    src/search_query.hpp
    src/search_query.cpp
    src/secret_store.hpp
    src/secret_store.cpp
    src/settings.hpp
    src/settings.cpp
    src/shared_rate_limit.hpp
    src/shared_rate_limit.cpp
    src/topic_map.hpp
    src/topic_map.cpp
    src/update_checker.hpp
    src/update_checker.cpp
)
target_compile_definitions(mouse_qt_core PUBLIC MOUSE_VERSION="${PROJECT_VERSION}")
target_include_directories(mouse_qt_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(mouse_qt_core PUBLIC Qt6::Core Qt6::Network SQLite::SQLite3)
if(UNIX AND NOT APPLE AND Qt6DBus_FOUND)
    target_link_libraries(mouse_qt_core PUBLIC Qt6::DBus)
    target_compile_definitions(mouse_qt_core PRIVATE MOUSE_HAS_QT_DBUS=1)
    message(STATUS "Mouse Qt: SecretStore using FreeDesktop Secret Service via Qt6::DBus")
elseif(APPLE)
    target_link_libraries(mouse_qt_core PUBLIC "-framework Security" "-framework CoreFoundation")
    message(STATUS "Mouse Qt: SecretStore using macOS Keychain (Security.framework)")
elseif(WIN32)
    target_link_libraries(mouse_qt_core PUBLIC Advapi32)
    message(STATUS "Mouse Qt: SecretStore using Windows Credential Manager")
endif()
mouse_configure_warnings(mouse_qt_core)

add_library(mouse_qt_style STATIC
    src/icons.hpp
    src/icons.cpp
    src/theme.hpp
    src/theme.cpp
    resources.qrc
)
target_link_libraries(mouse_qt_style PUBLIC mouse_qt_core Qt6::Widgets)
mouse_configure_warnings(mouse_qt_style)

add_executable(mouse-qt
    src/main.cpp
    src/api_keys_dialog.hpp
    src/api_keys_dialog.cpp
    src/onboarding_dialog.hpp
    src/onboarding_dialog.cpp
    src/doi_crossref_dialog.hpp
    src/doi_crossref_dialog.cpp
    src/family_tree_widget.hpp
    src/family_tree_widget.cpp
    src/model_picker.hpp
    src/model_picker.cpp
    src/link_label_settings.hpp
    src/link_label_settings.cpp
    src/import_activity_widget.hpp
    src/import_activity_widget.cpp
    src/main_window.hpp
    src/main_window.cpp
    src/settings_dialog.hpp
    src/settings_dialog.cpp
    src/merge_papers_dialog.hpp
    src/merge_papers_dialog.cpp
    src/djvu_document.hpp
    src/djvu_document.cpp
    src/document_backend.hpp
    src/document_backend.cpp
    src/mupdf_document.hpp
    src/mupdf_document.cpp
    src/mupdf_pdf_view.hpp
    src/mupdf_pdf_view.cpp
    src/paper_details_widget.hpp
    src/paper_details_widget.cpp
    src/paper_references_widget.hpp
    src/paper_references_widget.cpp
    src/paper_table_model.hpp
    src/paper_table_model.cpp
    src/pdf_thumbnail_widget.hpp
    src/pdf_thumbnail_widget.cpp
    src/pdf_viewer_tab.hpp
    src/pdf_viewer_tab.cpp
    src/search_chip_bar.hpp
    src/search_chip_bar.cpp
    src/search_completer_popup.hpp
    src/search_completer_popup.cpp
    src/search_filter_popover.hpp
    src/search_filter_popover.cpp
    src/selectable_pdf_view.hpp
    src/selectable_pdf_view.cpp
    src/topic_map_widget.hpp
    src/topic_map_widget.cpp
    src/url_opener.hpp
    src/url_opener.cpp
    src/workspace_tab_widget.hpp
    src/workspace_tab_widget.cpp
)
if(WIN32)
    target_sources(mouse-qt PRIVATE resources/mouse.rc)
    target_link_libraries(mouse-qt PRIVATE user32 dwmapi)
    set_target_properties(mouse-qt PROPERTIES WIN32_EXECUTABLE TRUE)
    target_link_options(mouse-qt PRIVATE $<$<CXX_COMPILER_ID:MSVC>:/ENTRY:mainCRTStartup>)
endif()
target_link_libraries(mouse-qt PRIVATE mouse_qt_style Qt6::Network)
if(MOUSE_FOUND_MUPDF)
    if(NOT unofficial-libmupdf_FOUND)
        target_include_directories(mouse-qt SYSTEM PRIVATE ${MUPDF_INCLUDE_DIR})
    endif()
    target_link_libraries(mouse-qt PRIVATE ${MOUSE_MUPDF_TARGET} Threads::Threads)
    target_compile_definitions(mouse-qt PRIVATE MOUSE_HAS_MUPDF=1)
    if(Qt6Pdf_FOUND)
        target_link_libraries(mouse-qt PRIVATE Qt6::Pdf)
        target_compile_definitions(mouse-qt PRIVATE MOUSE_HAS_QT_PDF_FALLBACK=1)
    endif()
    message(STATUS "Mouse Qt: building with MuPDF (${MOUSE_MUPDF_TARGET})")
elseif(Qt6Pdf_FOUND AND Qt6PdfWidgets_FOUND)
    target_link_libraries(mouse-qt PRIVATE Qt6::Pdf Qt6::PdfWidgets)
    target_compile_definitions(mouse-qt PRIVATE MOUSE_HAS_QT_PDF=1)
    message(STATUS "Mouse Qt: building with native Qt6::PdfWidgets (QPdfView)")
else()
    message(STATUS "Mouse Qt: MuPDF and Qt6PdfWidgets not found; using pdftoppm page-viewer fallback")
endif()
if(DJVU_INCLUDE_DIR AND DJVU_LIBRARY)
    target_include_directories(mouse-qt SYSTEM PRIVATE ${DJVU_INCLUDE_DIR})
    target_link_libraries(mouse-qt PRIVATE ${DJVU_LIBRARY} Threads::Threads)
    target_compile_definitions(mouse-qt PRIVATE MOUSE_HAS_DJVU=1)
    message(STATUS "Mouse Qt: DjVu support enabled (${DJVU_LIBRARY})")
endif()
mouse_configure_warnings(mouse-qt)

enable_testing()
add_executable(mouse_qt_tests
    tests/database_test.cpp
)
target_link_libraries(mouse_qt_tests PRIVATE mouse_qt_core)
mouse_configure_warnings(mouse_qt_tests)
add_test(NAME database_test COMMAND mouse_qt_tests)

add_executable(mouse_qt_settings_tests
    tests/settings_test.cpp
)
target_link_libraries(mouse_qt_settings_tests PRIVATE mouse_qt_core)
mouse_configure_warnings(mouse_qt_settings_tests)
add_test(NAME settings_test COMMAND mouse_qt_settings_tests)

add_executable(mouse_qt_citation_tests
    tests/citation_test.cpp
)
target_link_libraries(mouse_qt_citation_tests PRIVATE mouse_qt_core)
mouse_configure_warnings(mouse_qt_citation_tests)
add_test(NAME citation_test COMMAND mouse_qt_citation_tests)

add_executable(mouse_qt_crossref_tests
    tests/crossref_test.cpp
)
target_link_libraries(mouse_qt_crossref_tests PRIVATE mouse_qt_core)
mouse_configure_warnings(mouse_qt_crossref_tests)
add_test(NAME crossref_test COMMAND mouse_qt_crossref_tests)

add_executable(mouse_qt_topic_map_tests
    tests/topic_map_test.cpp
)
target_link_libraries(mouse_qt_topic_map_tests PRIVATE mouse_qt_core)
mouse_configure_warnings(mouse_qt_topic_map_tests)
add_test(NAME topic_map_test COMMAND mouse_qt_topic_map_tests)

add_executable(mouse_qt_family_tree_tests
    tests/family_tree_test.cpp
    src/family_tree_widget.hpp
    src/family_tree_widget.cpp
)
target_link_libraries(mouse_qt_family_tree_tests PRIVATE mouse_qt_style)
mouse_configure_warnings(mouse_qt_family_tree_tests)
add_test(NAME family_tree_test COMMAND mouse_qt_family_tree_tests)
set_tests_properties(family_tree_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(mouse_qt_gemini_tests
    tests/gemini_client_test.cpp
)
target_link_libraries(mouse_qt_gemini_tests PRIVATE mouse_qt_core)
mouse_configure_warnings(mouse_qt_gemini_tests)
add_test(NAME gemini_client_test COMMAND mouse_qt_gemini_tests)

add_executable(mouse_qt_secret_store_tests
    tests/secret_store_test.cpp
)
target_link_libraries(mouse_qt_secret_store_tests PRIVATE mouse_qt_core)
mouse_configure_warnings(mouse_qt_secret_store_tests)
add_test(NAME secret_store_test COMMAND mouse_qt_secret_store_tests)

add_executable(mouse_qt_theme_tests
    tests/theme_test.cpp
)
target_link_libraries(mouse_qt_theme_tests PRIVATE mouse_qt_style)
mouse_configure_warnings(mouse_qt_theme_tests)
add_test(NAME theme_test COMMAND mouse_qt_theme_tests)
set_tests_properties(theme_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(mouse_qt_ui_tests
    tests/ui_test.cpp
    src/api_keys_dialog.hpp
    src/api_keys_dialog.cpp
    src/model_picker.hpp
    src/model_picker.cpp
    src/link_label_settings.hpp
    src/link_label_settings.cpp
    src/onboarding_dialog.hpp
    src/onboarding_dialog.cpp
    src/paper_details_widget.hpp
    src/paper_details_widget.cpp
    src/paper_references_widget.hpp
    src/paper_references_widget.cpp
    src/paper_table_model.hpp
    src/paper_table_model.cpp
    src/search_chip_bar.hpp
    src/search_chip_bar.cpp
    src/search_completer_popup.hpp
    src/search_completer_popup.cpp
    src/search_filter_popover.hpp
    src/search_filter_popover.cpp
    src/topic_map_widget.hpp
    src/topic_map_widget.cpp
    src/workspace_tab_widget.hpp
    src/workspace_tab_widget.cpp
)
target_link_libraries(mouse_qt_ui_tests PRIVATE mouse_qt_style Qt6::Network)
mouse_configure_warnings(mouse_qt_ui_tests)
add_test(NAME ui_test COMMAND mouse_qt_ui_tests)
set_tests_properties(ui_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

if(MOUSE_FOUND_MUPDF OR (DJVU_INCLUDE_DIR AND DJVU_LIBRARY) OR (Qt6Pdf_FOUND AND Qt6PdfWidgets_FOUND))
    add_executable(mouse_qt_pdf_viewer_tests
        tests/pdf_viewer_test.cpp
        src/djvu_document.hpp
        src/djvu_document.cpp
        src/document_backend.hpp
        src/document_backend.cpp
        src/mupdf_document.hpp
        src/mupdf_document.cpp
        src/mupdf_pdf_view.hpp
        src/mupdf_pdf_view.cpp
        src/pdf_viewer_tab.hpp
        src/pdf_viewer_tab.cpp
        src/selectable_pdf_view.hpp
        src/selectable_pdf_view.cpp
    )
    target_link_libraries(mouse_qt_pdf_viewer_tests PRIVATE mouse_qt_style)
    if(MOUSE_FOUND_MUPDF)
        if(NOT unofficial-libmupdf_FOUND)
            target_include_directories(mouse_qt_pdf_viewer_tests SYSTEM PRIVATE ${MUPDF_INCLUDE_DIR})
        endif()
        target_link_libraries(mouse_qt_pdf_viewer_tests PRIVATE ${MOUSE_MUPDF_TARGET} Threads::Threads)
        target_compile_definitions(mouse_qt_pdf_viewer_tests PRIVATE MOUSE_HAS_MUPDF=1)
        if(Qt6Pdf_FOUND)
            target_link_libraries(mouse_qt_pdf_viewer_tests PRIVATE Qt6::Pdf)
            target_compile_definitions(mouse_qt_pdf_viewer_tests PRIVATE MOUSE_HAS_QT_PDF_FALLBACK=1)
        endif()
    elseif(Qt6Pdf_FOUND AND Qt6PdfWidgets_FOUND AND NOT (DJVU_INCLUDE_DIR AND DJVU_LIBRARY))
        target_link_libraries(mouse_qt_pdf_viewer_tests PRIVATE Qt6::Pdf Qt6::PdfWidgets)
        target_compile_definitions(mouse_qt_pdf_viewer_tests PRIVATE MOUSE_HAS_QT_PDF=1)
    endif()
    if(DJVU_INCLUDE_DIR AND DJVU_LIBRARY)
        target_include_directories(mouse_qt_pdf_viewer_tests SYSTEM PRIVATE ${DJVU_INCLUDE_DIR})
        target_link_libraries(mouse_qt_pdf_viewer_tests PRIVATE ${DJVU_LIBRARY} Threads::Threads)
        target_compile_definitions(mouse_qt_pdf_viewer_tests PRIVATE MOUSE_HAS_DJVU=1)
    endif()
    mouse_configure_warnings(mouse_qt_pdf_viewer_tests)
    add_test(NAME pdf_viewer_test COMMAND mouse_qt_pdf_viewer_tests)
    set_tests_properties(pdf_viewer_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

include(GNUInstallDirs)
set(MOUSE_DESKTOP_EXEC "${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}/mouse-qt")
configure_file(packaging/mouse.desktop.in "${CMAKE_CURRENT_BINARY_DIR}/mouse.desktop" @ONLY)

install(TARGETS mouse-qt RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
if(UNIX AND NOT APPLE)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/mouse.desktop"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/applications")
    foreach(_sz 16 24 32 48 64 128 256)
        install(FILES "resources/icons/dark/mouse-icon-${_sz}.png"
                DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${_sz}x${_sz}/apps"
                RENAME "mouseion.png")
        install(FILES "resources/icons/light/mouse-icon-${_sz}.png"
                DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/${_sz}x${_sz}/apps"
                RENAME "mouseion-light.png")
    endforeach()
    install(FILES "resources/icons/mouse-icon-dark.svg"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps"
            RENAME "mouseion.svg")
    install(FILES "resources/icons/mouse-icon-light.svg"
            DESTINATION "${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps"
            RENAME "mouseion-light.svg")
endif()
