#!/usr/bin/env bash
# Stage SheepShaver + SheepStation into an AppDir and optionally produce an AppImage.
#
# Design inspiration: dolphin-emu/dolphin Flatpak/AppImage staging and
# SegHaxx/macemu-flatpak (GPL-2.0-or-later). Original script for SheepStation.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
UNIX_DIR="$REPO_ROOT/SheepShaver/src/Unix"
TAURI_DIR="$REPO_ROOT/SheepStation"
OUT_DIR="${OUT_DIR:-$REPO_ROOT/dist-appimage}"
APPDIR="$OUT_DIR/SheepStation.AppDir"
STAGE_ONLY=0

for arg in "$@"; do
  case "$arg" in
    --stage-only)
      STAGE_ONLY=1
      ;;
    -h|--help)
      cat <<'USAGE'
Usage: build-appimage.sh [--stage-only]

Builds SheepShaver (--enable-sdl-video --enable-sdl-audio --enable-jit) and the
SheepStation Tauri bundle, stages them into dist-appimage/SheepStation.AppDir,
and invokes appimagetool (or linuxdeploy) unless --stage-only is passed.
USAGE
      exit 0
      ;;
    *)
      echo "Unknown option: $arg" >&2
      exit 2
      ;;
  esac
done

if [[ "$(uname -s)" != "Linux" ]]; then
  echo "build-appimage.sh: must be run on Linux (found $(uname -s))." >&2
  exit 1
fi

require_cmd() {
  local cmd="$1"
  if ! command -v "$cmd" >/dev/null 2>&1; then
    echo "build-appimage.sh: missing required tool '$cmd'." >&2
    exit 1
  fi
}

for tool in autoreconf make pkg-config cargo pnpm install; do
  require_cmd "$tool"
done

if ! pkg-config --exists sdl3; then
  echo "build-appimage.sh: SDL3 development package (sdl3.pc) not found via pkg-config." >&2
  exit 1
fi

JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

echo "==> Building SheepShaver engine"
(
  cd "$UNIX_DIR"
  if [[ ! -x configure ]]; then
    NO_CONFIGURE=1 ./autogen.sh
  fi
  ./configure \
    --enable-sdl-video \
    --enable-sdl-audio \
    --enable-jit \
    --with-sdl3 \
    --with-vdeplug \
    --without-vnc \
    --without-gtk \
    --without-x \
    --without-esd \
    --without-sheepssl
  make -j"$JOBS"
)

echo "==> Building SheepStation frontend and Tauri binary"
(
  cd "$TAURI_DIR"
  pnpm install --frozen-lockfile
  pnpm vite:build
  cargo build --release --manifest-path src-tauri/Cargo.toml
)

echo "==> Staging AppDir at $APPDIR"
rm -rf "$APPDIR"
RES_DIR="$APPDIR/usr/Resources"
mkdir -p \
  "$APPDIR/usr/bin" \
  "$APPDIR/usr/share/applications" \
  "$APPDIR/usr/share/metainfo" \
  "$APPDIR/usr/share/icons/hicolor/128x128/apps" \
  "$APPDIR/usr/share/icons/hicolor/32x32/apps" \
  "$RES_DIR/docs" \
  "$RES_DIR/ether-ndrv"

install -m755 "$UNIX_DIR/SheepShaver" "$APPDIR/usr/bin/SheepShaver"
install -m755 "$TAURI_DIR/src-tauri/target/release/silicon-sheep" "$APPDIR/usr/bin/SheepStation"

# Stage all Tauri bundle.resources beside $APPDIR/usr/bin/SheepStation so
# ../Resources/{docs/FAQ.md,ether-ndrv/ethernet-pci.pef} resolves at runtime.
install -m644 "$REPO_ROOT/docs/FAQ.md" "$RES_DIR/docs/FAQ.md"
install -m644 "$REPO_ROOT/SheepShaver/tools/ether-ndrv/ethernet-pci.pef" "$RES_DIR/ether-ndrv/ethernet-pci.pef"
install -m644 "$SCRIPT_DIR/io.github.khawkins98.SheepStation.desktop" \
  "$APPDIR/usr/share/applications/io.github.khawkins98.SheepStation.desktop"
install -m644 "$SCRIPT_DIR/io.github.khawkins98.SheepStation.desktop" \
  "$APPDIR/io.github.khawkins98.SheepStation.desktop"
install -m644 "$SCRIPT_DIR/io.github.khawkins98.SheepStation.metainfo.xml" \
  "$APPDIR/usr/share/metainfo/io.github.khawkins98.SheepStation.metainfo.xml"
install -m644 "$TAURI_DIR/src-tauri/icons/128x128.png" \
  "$APPDIR/usr/share/icons/hicolor/128x128/apps/io.github.khawkins98.SheepStation.png"
install -m644 "$TAURI_DIR/src-tauri/icons/128x128.png" \
  "$APPDIR/io.github.khawkins98.SheepStation.png"
install -m644 "$TAURI_DIR/src-tauri/icons/32x32.png" \
  "$APPDIR/usr/share/icons/hicolor/32x32/apps/io.github.khawkins98.SheepStation.png"

cat > "$APPDIR/AppRun" <<'APPRUN'
#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export PATH="$HERE/usr/bin:$PATH"
exec "$HERE/usr/bin/SheepStation" "$@"
APPRUN
chmod 755 "$APPDIR/AppRun"

if [[ "$STAGE_ONLY" -eq 1 ]]; then
  echo "Staged AppDir cleanly at $APPDIR (--stage-only)."
  exit 0
fi

if command -v linuxdeploy >/dev/null 2>&1; then
  ARCH="$(uname -m)" linuxdeploy --appdir "$APPDIR" --output appimage
elif command -v appimagetool >/dev/null 2>&1; then
  ARCH="$(uname -m)" appimagetool "$APPDIR" "$OUT_DIR/SheepStation-$(uname -m).AppImage"
else
  echo "build-appimage.sh: neither linuxdeploy nor appimagetool found in PATH." >&2
  exit 1
fi
