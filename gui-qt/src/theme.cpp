#include "theme.hpp"

#include <QApplication>
#include <QColor>
#include <QPalette>
#include <QStyle>
#include <QStyleFactory>

namespace mouse {

namespace {

struct NativeThemeSnapshot {
    bool initialized = false;
    QString style_name;
    QPalette palette;
};

NativeThemeSnapshot& native_snapshot() {
    static NativeThemeSnapshot snap;
    return snap;
}

void apply_dark_theme(QApplication& app) {
    if (QStyle* fusion = QStyleFactory::create(QStringLiteral("Fusion"))) {
        app.setStyle(fusion);
    }

    const QColor kCanvas(0x15, 0x14, 0x12);
    const QColor kSurface(0x1B, 0x19, 0x17);
    const QColor kAltSurface(0x20, 0x1E, 0x1B);
    const QColor kWell(0x12, 0x11, 0x0F);
    const QColor kButtonBg(0x24, 0x21, 0x1D);
    const QColor kTextPrimary(0xE6, 0xDF, 0xD3);
    const QColor kTextMuted(0x9B, 0x92, 0x84);
    const QColor kTextDisabled(0x66, 0x5F, 0x55);
    const QColor kSelectionBg(0x3A, 0x26, 0x1E);
    const QColor kSelectionFg(0xF4, 0xEC, 0xE2);
    const QColor kLink(0xDE, 0x85, 0x5B);
    const QColor kLinkVisited(0xB8, 0x6E, 0x4D);
    const QColor kTooltipBg(0x24, 0x21, 0x1D);
    const QColor kBorder(0x2D, 0x2A, 0x26);

    QPalette palette;
    palette.setColor(QPalette::Window, kCanvas);
    palette.setColor(QPalette::WindowText, kTextPrimary);
    palette.setColor(QPalette::Base, kSurface);
    palette.setColor(QPalette::AlternateBase, kAltSurface);
    palette.setColor(QPalette::ToolTipBase, kTooltipBg);
    palette.setColor(QPalette::ToolTipText, kTextPrimary);
    palette.setColor(QPalette::Text, kTextPrimary);
    palette.setColor(QPalette::PlaceholderText, kTextMuted);
    palette.setColor(QPalette::Button, kButtonBg);
    palette.setColor(QPalette::ButtonText, kTextPrimary);
    palette.setColor(QPalette::BrightText, kSelectionFg);
    palette.setColor(QPalette::Link, kLink);
    palette.setColor(QPalette::LinkVisited, kLinkVisited);
    palette.setColor(QPalette::Highlight, kSelectionBg);
    palette.setColor(QPalette::HighlightedText, kSelectionFg);
    palette.setColor(QPalette::Mid, kBorder);
    palette.setColor(QPalette::Dark, kWell);

    palette.setColor(QPalette::Disabled, QPalette::WindowText, kTextDisabled);
    palette.setColor(QPalette::Disabled, QPalette::Text, kTextDisabled);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, kTextDisabled);
    palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor(0x2A, 0x26, 0x22));
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, kTextDisabled);
    app.setPalette(palette);

    // Note: intentionally omit font-size rules so Ctrl++ / Ctrl+- zoom scaling works cleanly.
    app.setStyleSheet(QStringLiteral(R"qss(
        QMainWindow, QWidget {
            background-color: #151412;
            color: #E6DFD3;
        }

        QStatusBar {
            background-color: #151412;
            color: #9B9284;
            border-top: 1px solid #2D2A26;
        }

        QLineEdit, QSpinBox {
            background-color: #12110F;
            color: #E6DFD3;
            border: 1px solid #2D2A26;
            border-radius: 5px;
            padding: 4px 8px;
            selection-background-color: #C86D44;
            selection-color: #12110F;
        }
        QLineEdit:hover, QSpinBox:hover {
            border-color: #474038;
        }
        QLineEdit:focus, QSpinBox:focus {
            border-color: #C86D44;
        }

        QToolButton#scopeButton {
            background-color: #1B1917;
            color: #9B9284;
            border: 1px solid #2D2A26;
            border-radius: 5px;
            padding: 4px 10px;
        }
        QToolButton#scopeButton:hover {
            background-color: #25221E;
            color: #E6DFD3;
            border-color: #474038;
        }
        QToolButton#scopeButton:checked {
            background-color: #3A261E;
            color: #F4ECE2;
            border: 1px solid #C86D44;
            font-weight: 600;
        }
        QToolButton#scopeButton::menu-indicator {
            image: none;
            width: 0px;
        }
        QToolButton#unresolvedButton {
            background-color: #1B1917;
            color: #9B9284;
            border: 1px solid #2D2A26;
            border-radius: 5px;
            padding: 4px 10px;
        }
        QToolButton#unresolvedButton:hover {
            background-color: #25221E;
            color: #E6DFD3;
            border-color: #474038;
        }
        QToolButton#unresolvedButton:checked {
            background-color: #3B2A14;
            color: #F5B041;
            border: 1px solid #D97706;
            font-weight: 600;
        }

        QTableView {
            background-color: #1B1917;
            alternate-background-color: #201E1B;
            color: #E6DFD3;
            border: 1px solid #2D2A26;
            border-radius: 5px;
            selection-background-color: #3A261E;
            selection-color: #F4ECE2;
            outline: none;
        }
        QTableView::item {
            padding: 2px 6px;
            border: none;
        }
        QTableView::item:hover {
            background-color: #26231F;
        }
        QTableView::item:selected {
            background-color: #3A261E;
            color: #F4ECE2;
        }

        QHeaderView {
            background-color: #181614;
        }
        QHeaderView::section {
            background-color: #181614;
            color: #9B9284;
            font-weight: 600;
            border: none;
            border-bottom: 1px solid #2D2A26;
            border-right: 1px solid #24211D;
            padding: 5px 8px;
        }
        QHeaderView::section:hover {
            background-color: #221F1B;
            color: #E6DFD3;
        }

        QSplitter::handle {
            background-color: #151412;
        }
        QSplitter::handle:horizontal {
            width: 5px;
        }
        QSplitter::handle:vertical {
            height: 5px;
        }
        QSplitter::handle:hover {
            background-color: #C86D44;
        }

        QTabWidget::pane {
            background-color: #1B1917;
            border: 1px solid #2D2A26;
            border-radius: 5px;
            top: -1px;
        }
        QTabBar::tab {
            background-color: #151412;
            color: #9B9284;
            border: 1px solid transparent;
            padding: 5px 14px;
            margin-right: 2px;
        }
        QTabBar::tab:hover {
            color: #E6DFD3;
        }
        QTabBar::tab:selected {
            background-color: #1B1917;
            color: #F4ECE2;
            border: 1px solid #2D2A26;
            border-bottom: 2px solid #C86D44;
            border-top-left-radius: 5px;
            border-top-right-radius: 5px;
            font-weight: 600;
        }

        QScrollArea, QWidget#detailsScrollContent {
            background-color: #1B1917;
            border: none;
        }
        QWidget#detailsBody {
            background-color: #1B1917;
        }

        QLabel#docTypeLabel {
            background-color: transparent;
            color: #8FA68E;
            font-weight: 700;
            letter-spacing: 0.6px;
        }
        QLabel#detailsUnresolvedBadge {
            background-color: #3B2A14;
            color: #F5B041;
            border: 1px solid #B4690E;
            border-radius: 4px;
            padding: 1px 7px;
            font-weight: 600;
        }
        QLabel#detailsPendingBadge {
            background-color: #24221F;
            color: #9B9284;
            border: 1px solid #3A3631;
            border-radius: 4px;
            padding: 1px 7px;
        }
        QLabel#detailsTitleLabel,
        QLabel#detailsValueLabel,
        QLabel#detailsAbstractText,
        QLabel#detailsEmptyLabel {
            background-color: transparent;
            color: #E6DFD3;
        }
        QLabel#detailsMetaLabel {
            background-color: transparent;
            color: #9B9284;
        }
        QLabel#detailsAbstractHeading {
            background-color: transparent;
            color: #C86D44;
            font-weight: 600;
        }
        QLabel#detailsSnippetLabel {
            background-color: #201E1B;
            color: #E6DFD3;
            border: 1px solid #2D2A26;
            border-radius: 4px;
            padding: 5px 8px;
        }

        QTreeView, QTreeWidget {
            background-color: #1B1917;
            alternate-background-color: #201E1B;
            color: #E6DFD3;
            border: 1px solid #2D2A26;
            border-radius: 5px;
            selection-background-color: #3A261E;
            selection-color: #F4ECE2;
            outline: none;
        }
        QTreeView::item, QTreeWidget::item {
            padding: 3px 6px;
        }
        QTreeView::item:hover, QTreeWidget::item:hover {
            background-color: #26231F;
        }
        QTreeView::item:selected, QTreeWidget::item:selected {
            background-color: #3A261E;
            color: #F4ECE2;
        }

        QPushButton#detailsActionButton {
            background-color: #24211D;
            color: #E6DFD3;
            border: 1px solid #38332D;
            border-radius: 4px;
            padding: 4px 10px;
        }
        QPushButton#detailsActionButton:hover {
            background-color: #302B26;
            border-color: #C86D44;
        }
        QPushButton#detailsActionButton:pressed {
            background-color: #3A261E;
            color: #F4ECE2;
        }
        QPushButton#detailsActionButton:disabled {
            background-color: #191715;
            color: #5C564D;
            border-color: #25221E;
        }
        QToolButton#detailsIconButton {
            background-color: #24211D;
            color: #E6DFD3;
            border: 1px solid #38332D;
            border-radius: 4px;
            padding: 2px;
        }
        QToolButton#detailsIconButton:hover {
            background-color: #302B26;
            border-color: #C86D44;
        }
        QToolButton#detailsIconButton:checked {
            background-color: #3B2A14;
            color: #F5B041;
            border: 1px solid #D97706;
        }
        QToolButton#detailsIconButton:disabled {
            background-color: #191715;
            color: #5C564D;
            border-color: #25221E;
        }

        QFrame#pdfThumbnailFrame {
            background-color: #12110F;
            border: 1px solid #2D2A26;
            border-radius: 5px;
        }
        QFrame#relationBanner {
            background-color: #231D19;
            border: 1px solid #474038;
            border-left: 3px solid #C86D44;
            border-radius: 5px;
        }
        QLabel#relationBannerLabel {
            background-color: transparent;
            color: #F4ECE2;
        }
        QLabel#pdfThumbnailImage {
            background-color: transparent;
            color: #8C8376;
        }
        QLabel#pdfThumbnailCaption {
            background-color: transparent;
            color: #8C8376;
        }

        QMenuBar {
            background-color: #151412;
            color: #9B9284;
            border-bottom: 1px solid #2D2A26;
            padding: 2px 4px;
        }
        QMenuBar::item {
            background: transparent;
            color: #9B9284;
            padding: 3px 10px;
            border-radius: 4px;
        }
        QMenuBar::item:selected {
            background-color: #25221E;
            color: #E6DFD3;
        }
        QMenuBar::item:pressed {
            background-color: #3A261E;
            color: #F4ECE2;
        }

        QMenu {
            background-color: #1E1C19;
            color: #E6DFD3;
            border: 1px solid #35302B;
            padding: 4px;
        }
        QMenu::item {
            padding: 5px 18px;
            border-radius: 3px;
        }
        QMenu::item:selected {
            background-color: #3A261E;
            color: #F4ECE2;
        }
        QMenu::separator {
            height: 1px;
            background: #2D2A26;
            margin: 4px 6px;
        }
        QWidget#settingsZoomRow {
            background-color: transparent;
        }

        QScrollBar:vertical {
            background: transparent;
            width: 10px;
            margin: 2px;
        }
        QScrollBar::handle:vertical {
            background: #34302B;
            min-height: 24px;
            border-radius: 4px;
        }
        QScrollBar::handle:vertical:hover {
            background: #4D463E;
        }
        QScrollBar:horizontal {
            background: transparent;
            height: 10px;
            margin: 2px;
        }
        QScrollBar::handle:horizontal {
            background: #34302B;
            min-width: 24px;
            border-radius: 4px;
        }
        QScrollBar::handle:horizontal:hover {
            background: #4D463E;
        }
        QScrollBar::add-line,
        QScrollBar::sub-line,
        QScrollBar::add-page,
        QScrollBar::sub-page {
            background: none;
            width: 0px;
            height: 0px;
        }

        QToolTip {
            background-color: #24211D;
            color: #E6DFD3;
            border: 1px solid #474038;
            padding: 4px 6px;
        }
    )qss"));
}

void apply_light_theme(QApplication& app) {
    if (QStyle* fusion = QStyleFactory::create(QStringLiteral("Fusion"))) {
        app.setStyle(fusion);
    }

    const QColor kCanvas(0xF5, 0xF6, 0xF8);
    const QColor kSurface(0xFF, 0xFF, 0xFF);
    const QColor kAltSurface(0xF8, 0xF9, 0xFA);
    const QColor kWell(0xEE, 0xF0, 0xF3);
    const QColor kButtonBg(0xFF, 0xFF, 0xFF);
    const QColor kTextPrimary(0x1F, 0x1F, 0x1F);
    const QColor kTextMuted(0x5F, 0x63, 0x68);
    const QColor kTextDisabled(0x9A, 0xA0, 0xA6);
    const QColor kSelectionBg(0xE8, 0xF0, 0xFE);
    const QColor kSelectionFg(0x17, 0x4E, 0xA6);
    const QColor kLink(0x1A, 0x73, 0xE8);
    const QColor kLinkVisited(0x17, 0x4E, 0xA6);
    const QColor kTooltipBg(0xFF, 0xFF, 0xFF);
    const QColor kBorder(0xDA, 0xDC, 0xE0);

    QPalette palette;
    palette.setColor(QPalette::Window, kCanvas);
    palette.setColor(QPalette::WindowText, kTextPrimary);
    palette.setColor(QPalette::Base, kSurface);
    palette.setColor(QPalette::AlternateBase, kAltSurface);
    palette.setColor(QPalette::ToolTipBase, kTooltipBg);
    palette.setColor(QPalette::ToolTipText, kTextPrimary);
    palette.setColor(QPalette::Text, kTextPrimary);
    palette.setColor(QPalette::PlaceholderText, kTextMuted);
    palette.setColor(QPalette::Button, kButtonBg);
    palette.setColor(QPalette::ButtonText, kTextPrimary);
    palette.setColor(QPalette::BrightText, kSelectionFg);
    palette.setColor(QPalette::Link, kLink);
    palette.setColor(QPalette::LinkVisited, kLinkVisited);
    palette.setColor(QPalette::Highlight, kSelectionBg);
    palette.setColor(QPalette::HighlightedText, kSelectionFg);
    palette.setColor(QPalette::Mid, kBorder);
    palette.setColor(QPalette::Dark, kWell);

    palette.setColor(QPalette::Disabled, QPalette::WindowText, kTextDisabled);
    palette.setColor(QPalette::Disabled, QPalette::Text, kTextDisabled);
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, kTextDisabled);
    palette.setColor(QPalette::Disabled, QPalette::Highlight, QColor(0xE8, 0xEA, 0xED));
    palette.setColor(QPalette::Disabled, QPalette::HighlightedText, kTextDisabled);
    app.setPalette(palette);

    // Note: intentionally omit font-size rules so Ctrl++ / Ctrl+- zoom scaling works cleanly.
    app.setStyleSheet(QStringLiteral(R"qss(
        QMainWindow, QWidget {
            background-color: #F5F6F8;
            color: #1F1F1F;
        }

        QStatusBar {
            background-color: #F5F6F8;
            color: #5F6368;
            border-top: 1px solid #DADCE0;
        }

        QLineEdit, QSpinBox {
            background-color: #FFFFFF;
            color: #1F1F1F;
            border: 1px solid #DADCE0;
            border-radius: 8px;
            padding: 4px 10px;
            selection-background-color: #1A73E8;
            selection-color: #FFFFFF;
        }
        QLineEdit:hover, QSpinBox:hover {
            border-color: #BDC1C6;
        }
        QLineEdit:focus, QSpinBox:focus {
            border-color: #1A73E8;
        }

        QToolButton#scopeButton {
            background-color: #FFFFFF;
            color: #5F6368;
            border: 1px solid #DADCE0;
            border-radius: 8px;
            padding: 4px 12px;
        }
        QToolButton#scopeButton:hover {
            background-color: #F1F3F4;
            color: #1F1F1F;
            border-color: #BDC1C6;
        }
        QToolButton#scopeButton:checked {
            background-color: #E8F0FE;
            color: #174EA6;
            border: 1px solid #1A73E8;
            font-weight: 600;
        }
        QToolButton#scopeButton::menu-indicator {
            image: none;
            width: 0px;
        }
        QToolButton#unresolvedButton {
            background-color: #FFFFFF;
            color: #5F6368;
            border: 1px solid #DADCE0;
            border-radius: 8px;
            padding: 4px 12px;
        }
        QToolButton#unresolvedButton:hover {
            background-color: #F1F3F4;
            color: #1F1F1F;
            border-color: #BDC1C6;
        }
        QToolButton#unresolvedButton:checked {
            background-color: #FEF3C7;
            color: #B45309;
            border: 1px solid #D97706;
            font-weight: 600;
        }

        QTableView {
            background-color: #FFFFFF;
            alternate-background-color: #F8F9FA;
            color: #1F1F1F;
            border: 1px solid #DADCE0;
            border-radius: 8px;
            selection-background-color: #E8F0FE;
            selection-color: #174EA6;
            outline: none;
        }
        QTableView::item {
            padding: 2px 6px;
            border: none;
        }
        QTableView::item:hover {
            background-color: #F1F3F4;
        }
        QTableView::item:selected {
            background-color: #E8F0FE;
            color: #174EA6;
        }

        QHeaderView {
            background-color: #F8F9FA;
        }
        QHeaderView::section {
            background-color: #F8F9FA;
            color: #5F6368;
            font-weight: 600;
            border: none;
            border-bottom: 1px solid #DADCE0;
            border-right: 1px solid #E8EAED;
            padding: 6px 8px;
        }
        QHeaderView::section:hover {
            background-color: #F1F3F4;
            color: #1F1F1F;
        }

        QSplitter::handle {
            background-color: #F5F6F8;
        }
        QSplitter::handle:horizontal {
            width: 5px;
        }
        QSplitter::handle:vertical {
            height: 5px;
        }
        QSplitter::handle:hover {
            background-color: #1A73E8;
        }

        QTabWidget::pane {
            background-color: #FFFFFF;
            border: 1px solid #DADCE0;
            border-radius: 8px;
            top: -1px;
        }
        QTabBar::tab {
            background-color: #F5F6F8;
            color: #5F6368;
            border: 1px solid transparent;
            padding: 5px 14px;
            margin-right: 2px;
        }
        QTabBar::tab:hover {
            color: #1F1F1F;
        }
        QTabBar::tab:selected {
            background-color: #FFFFFF;
            color: #174EA6;
            border: 1px solid #DADCE0;
            border-bottom: 2px solid #1A73E8;
            border-top-left-radius: 8px;
            border-top-right-radius: 8px;
            font-weight: 600;
        }

        QScrollArea, QWidget#detailsScrollContent {
            background-color: #FFFFFF;
            border: none;
        }
        QWidget#detailsBody {
            background-color: #FFFFFF;
        }

        QLabel#docTypeLabel {
            background-color: transparent;
            color: #137333;
            font-weight: 700;
            letter-spacing: 0.6px;
        }
        QLabel#detailsUnresolvedBadge {
            background-color: #FEF3C7;
            color: #B45309;
            border: 1px solid #F59E0B;
            border-radius: 6px;
            padding: 1px 8px;
            font-weight: 600;
        }
        QLabel#detailsPendingBadge {
            background-color: #F1F3F4;
            color: #5F6368;
            border: 1px solid #DADCE0;
            border-radius: 6px;
            padding: 1px 8px;
        }
        QLabel#detailsTitleLabel,
        QLabel#detailsValueLabel,
        QLabel#detailsAbstractText,
        QLabel#detailsEmptyLabel {
            background-color: transparent;
            color: #1F1F1F;
        }
        QLabel#detailsMetaLabel {
            background-color: transparent;
            color: #5F6368;
        }
        QLabel#detailsAbstractHeading {
            background-color: transparent;
            color: #1A73E8;
            font-weight: 600;
        }
        QLabel#detailsSnippetLabel {
            background-color: #F8F9FA;
            color: #1F1F1F;
            border: 1px solid #DADCE0;
            border-radius: 6px;
            padding: 6px 8px;
        }

        QTreeView, QTreeWidget {
            background-color: #FFFFFF;
            alternate-background-color: #F8F9FA;
            color: #1F1F1F;
            border: 1px solid #DADCE0;
            border-radius: 8px;
            selection-background-color: #E8F0FE;
            selection-color: #174EA6;
            outline: none;
        }
        QTreeView::item, QTreeWidget::item {
            padding: 3px 6px;
        }
        QTreeView::item:hover, QTreeWidget::item:hover {
            background-color: #F1F3F4;
        }
        QTreeView::item:selected, QTreeWidget::item:selected {
            background-color: #E8F0FE;
            color: #174EA6;
        }

        QPushButton#detailsActionButton {
            background-color: #FFFFFF;
            color: #1F1F1F;
            border: 1px solid #DADCE0;
            border-radius: 6px;
            padding: 4px 12px;
        }
        QPushButton#detailsActionButton:hover {
            background-color: #F1F3F4;
            border-color: #1A73E8;
        }
        QPushButton#detailsActionButton:pressed {
            background-color: #D2E3FC;
            color: #174EA6;
        }
        QPushButton#detailsActionButton:disabled {
            background-color: #F8F9FA;
            color: #9AA0A6;
            border-color: #E8EAED;
        }
        QToolButton#detailsIconButton {
            background-color: #FFFFFF;
            color: #1F1F1F;
            border: 1px solid #DADCE0;
            border-radius: 5px;
            padding: 2px;
        }
        QToolButton#detailsIconButton:hover {
            background-color: #F1F3F4;
            border-color: #1A73E8;
        }
        QToolButton#detailsIconButton:checked {
            background-color: #FEF3C7;
            color: #B45309;
            border: 1px solid #D97706;
        }
        QToolButton#detailsIconButton:disabled {
            background-color: #F8F9FA;
            color: #9AA0A6;
            border-color: #E8EAED;
        }

        QFrame#pdfThumbnailFrame {
            background-color: #EEF0F3;
            border: 1px solid #DADCE0;
            border-radius: 8px;
        }
        QFrame#relationBanner {
            background-color: #E8F0FE;
            border: 1px solid #D2E3FC;
            border-left: 3px solid #1A73E8;
            border-radius: 8px;
        }
        QLabel#relationBannerLabel {
            background-color: transparent;
            color: #174EA6;
        }
        QLabel#pdfThumbnailImage {
            background-color: transparent;
            color: #5F6368;
        }
        QLabel#pdfThumbnailCaption {
            background-color: transparent;
            color: #5F6368;
        }

        QMenuBar {
            background-color: #F5F6F8;
            color: #5F6368;
            border-bottom: 1px solid #DADCE0;
            padding: 2px 4px;
        }
        QMenuBar::item {
            background: transparent;
            color: #5F6368;
            padding: 3px 10px;
            border-radius: 6px;
        }
        QMenuBar::item:selected {
            background-color: #F1F3F4;
            color: #1F1F1F;
        }
        QMenuBar::item:pressed {
            background-color: #E8F0FE;
            color: #174EA6;
        }

        QMenu {
            background-color: #FFFFFF;
            color: #1F1F1F;
            border: 1px solid #DADCE0;
            border-radius: 6px;
            padding: 4px;
        }
        QMenu::item {
            padding: 5px 18px;
            border-radius: 4px;
        }
        QMenu::item:selected {
            background-color: #E8F0FE;
            color: #174EA6;
        }
        QMenu::separator {
            height: 1px;
            background: #DADCE0;
            margin: 4px 6px;
        }
        QWidget#settingsZoomRow {
            background-color: transparent;
        }

        QScrollBar:vertical {
            background: transparent;
            width: 10px;
            margin: 2px;
        }
        QScrollBar::handle:vertical {
            background: #C4C7CC;
            min-height: 24px;
            border-radius: 4px;
        }
        QScrollBar::handle:vertical:hover {
            background: #9AA0A6;
        }
        QScrollBar:horizontal {
            background: transparent;
            height: 10px;
            margin: 2px;
        }
        QScrollBar::handle:horizontal {
            background: #C4C7CC;
            min-width: 24px;
            border-radius: 4px;
        }
        QScrollBar::handle:horizontal:hover {
            background: #9AA0A6;
        }
        QScrollBar::add-line,
        QScrollBar::sub-line,
        QScrollBar::add-page,
        QScrollBar::sub-page {
            background: none;
            width: 0px;
            height: 0px;
        }

        QToolTip {
            background-color: #FFFFFF;
            color: #1F1F1F;
            border: 1px solid #BDC1C6;
            padding: 4px 6px;
        }
    )qss"));
}

void apply_system_theme(QApplication& app) {
    app.setStyleSheet(QString());
    const auto& snap = native_snapshot();
    if (snap.initialized) {
        if (!snap.style_name.isEmpty()) {
            if (QStyle* native_style = QStyleFactory::create(snap.style_name)) {
                app.setStyle(native_style);
            }
        }
        app.setPalette(snap.palette);
    }
}

}  // namespace

void init_theme_system(QApplication& app) {
    auto& snap = native_snapshot();
    if (snap.initialized) {
        return;
    }
    snap.initialized = true;
    if (QStyle* s = app.style()) {
        snap.style_name = s->objectName();
    }
    snap.palette = app.palette();
}

void apply_mouse_theme(QApplication& app, ThemeMode mode) {
    init_theme_system(app);
    switch (mode) {
        case ThemeMode::Dark:
            apply_dark_theme(app);
            break;
        case ThemeMode::Light:
            apply_light_theme(app);
            break;
        case ThemeMode::System:
            apply_system_theme(app);
            break;
    }
}

}  // namespace mouse
