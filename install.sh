#!/usr/bin/env sh
# Mouse (Mouseion) Linux installer
# Usage: curl -fsSL https://raw.githubusercontent.com/cako/mouse/main/install.sh | sh
set -eu

REPO="${MOUSE_REPO:-cako/mouse}"
INSTALL_DIR="${MOUSE_INSTALL_DIR:-$HOME/.local}"
BIN_DIR="$INSTALL_DIR/bin"
APP_DIR="$HOME/.local/share/applications"
ICON_DIR="$HOME/.local/share/icons/hicolor/scalable/apps"

need_cmd() {
    if ! command -v "$1" >/dev/null 2>&1; then
        echo "Error: required command '$1' not found." >&2
        exit 1
    fi
}

need_cmd curl
need_cmd tar
need_cmd sha256sum

ARCH="$(uname -m)"
case "$ARCH" in
    x86_64|amd64) ARCH="x86_64" ;;
    *)
        echo "Error: unsupported architecture '$ARCH' (only x86_64 is currently packaged)." >&2
        exit 1
        ;;
esac

if [ "$(uname -s)" != "Linux" ]; then
    echo "Error: this installer is for Linux only." >&2
    exit 1
fi

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

echo "Fetching latest Mouse release from $REPO..."
LATEST_JSON="$(curl -fsSL "https://api.github.com/repos/$REPO/releases/latest")"
TAG="$(printf '%s' "$LATEST_JSON" | sed -n 's/.*"tag_name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' | head -n1)"
if [ -z "$TAG" ]; then
    echo "Error: could not determine latest release tag from GitHub." >&2
    exit 1
fi

VERSION="${TAG#v}"
ARCHIVE="mouse-${VERSION}-linux-${ARCH}.tar.gz"
BASE_URL="https://github.com/$REPO/releases/download/$TAG"

echo "Downloading $ARCHIVE..."
curl -fsSL -o "$TMPDIR/$ARCHIVE" "$BASE_URL/$ARCHIVE"
curl -fsSL -o "$TMPDIR/SHA256SUMS.txt" "$BASE_URL/SHA256SUMS.txt"

echo "Verifying SHA-256 checksum..."
(cd "$TMPDIR" && grep " $ARCHIVE\$" SHA256SUMS.txt | sha256sum -c -)

echo "Installing to $INSTALL_DIR..."
tar -C "$TMPDIR" -xzf "$TMPDIR/$ARCHIVE"
PKG_DIR="$TMPDIR/mouse-${VERSION}-linux-${ARCH}"

mkdir -p "$BIN_DIR" "$APP_DIR" "$ICON_DIR"
cp -f "$PKG_DIR/bin/mouse" "$BIN_DIR/mouse"
cp -f "$PKG_DIR/bin/mouse-mcp" "$BIN_DIR/mouse-mcp"
if [ -f "$PKG_DIR/usr/bin/mouse-qt" ]; then
    cp -f "$PKG_DIR/usr/bin/mouse-qt" "$BIN_DIR/mouse-qt"
elif [ -f "$PKG_DIR/bin/mouse-qt" ]; then
    cp -f "$PKG_DIR/bin/mouse-qt" "$BIN_DIR/mouse-qt"
fi
chmod +x "$BIN_DIR/mouse" "$BIN_DIR/mouse-mcp" "$BIN_DIR/mouse-qt"

if [ -f "$PKG_DIR/usr/share/icons/hicolor/scalable/apps/mouseion.svg" ]; then
    cp -f "$PKG_DIR/usr/share/icons/hicolor/scalable/apps/mouseion.svg" "$ICON_DIR/mouseion.svg"
fi
if [ -f "$PKG_DIR/usr/share/applications/mouse.desktop" ]; then
    sed "s|Exec=.*|Exec=$BIN_DIR/mouse-qt %F|" \
        "$PKG_DIR/usr/share/applications/mouse.desktop" > "$APP_DIR/mouse.desktop"
    command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database "$APP_DIR" || true
fi

echo ""
echo "Mouse $TAG installed successfully to $BIN_DIR!"
case ":$PATH:" in
    *":$BIN_DIR:"*) ;;
    *)
        echo "Note: add $BIN_DIR to your PATH to run 'mouse' and 'mouse-qt' from anywhere:"
        echo "  export PATH=\"$BIN_DIR:\$PATH\""
        ;;
esac

MISSING_APT=""
command -v pdftoppm >/dev/null 2>&1 || MISSING_APT="$MISSING_APT poppler-utils"
command -v tesseract >/dev/null 2>&1 || MISSING_APT="$MISSING_APT tesseract-ocr"
command -v ddjvu >/dev/null 2>&1 || MISSING_APT="$MISSING_APT djvulibre-bin"
if [ -n "$MISSING_APT" ]; then
    echo ""
    echo "Optional tools missing (for local OCR, scanned PDFs, and DjVu text):"
    echo "  Debian/Ubuntu: sudo apt install$MISSING_APT"
    echo "  (Or install the equivalents via your distro package manager.)"
fi
