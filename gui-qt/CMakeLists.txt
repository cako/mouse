cmake_minimum_required(VERSION 3.24)
project(mouse-qt VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(MOUSE_ENABLE_SANITIZERS "Enable ASan/UBSan in debug builds" OFF)

find_package(Qt6 REQUIRED COMPONENTS Core Widgets)
find_package(Qt6 QUIET COMPONENTS Pdf PdfWidgets)
find_package(SQLite3 REQUIRED)

function(mouse_configure_warnings target_name)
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
endfunction()

add_library(mouse_qt_core STATIC
    src/paper.hpp
    src/database.hpp
    src/database.cpp
    src/settings.hpp
    src/settings.cpp
)
target_include_directories(mouse_qt_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(mouse_qt_core PUBLIC Qt6::Core SQLite::SQLite3)
mouse_configure_warnings(mouse_qt_core)

add_executable(mouse-qt
    src/main.cpp
    src/main_window.hpp
    src/main_window.cpp
    src/paper_details_widget.hpp
    src/paper_details_widget.cpp
    src/paper_table_model.hpp
    src/paper_table_model.cpp
    src/pdf_thumbnail_widget.hpp
    src/pdf_thumbnail_widget.cpp
    src/pdf_viewer_tab.hpp
    src/pdf_viewer_tab.cpp
    src/theme.hpp
    src/theme.cpp
)
target_link_libraries(mouse-qt PRIVATE mouse_qt_core Qt6::Widgets)
if(Qt6Pdf_FOUND AND Qt6PdfWidgets_FOUND)
    target_link_libraries(mouse-qt PRIVATE Qt6::Pdf Qt6::PdfWidgets)
    target_compile_definitions(mouse-qt PRIVATE MOUSE_HAS_QT_PDF=1)
    message(STATUS "Mouse Qt: building with native Qt6::PdfWidgets (QPdfView)")
else()
    message(STATUS "Mouse Qt: Qt6PdfWidgets not found; using pdftoppm page-viewer fallback (install qt6-pdf-dev for native QPdfView)")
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
