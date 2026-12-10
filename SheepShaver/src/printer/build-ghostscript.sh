#!/bin/sh
# Builds a self-contained, minimal macOS arm64 Ghostscript (`gs`) helper for
# SheepStation's on-demand PDF converter (Issue #34).
#
#   sh build-ghostscript.sh <download-dir> <build-dir> <out-dir>
#
# Produces:
#   <out-dir>/sheepstation-gs-<ver>-macos-arm64.tar.gz   (bin/gs, LICENSE, COPYING, MANIFEST.json)
#   <out-dir>/sheepstation-gs-<ver>-macos-arm64.tar.gz.sha256
#   <out-dir>/ghostscript-<ver>.tar.xz                   (upstream AGPLv3 source offer)
#
# Design constraints:
# - Compiles ONLY the `pdfwrite` driver + compiled-in ROMFS resources/fonts
#   (--enable-compile-inits), avoiding X11, CUPS, GTK, D-Bus, and raster drivers.
# - Links zero Homebrew dylibs (verified with `otool -L`), so the single `bin/gs`
#   executable is relocatable under ~/Library/Application Support/SheepStation/tools/ghostscript/.
# - Ghostscript is AGPL-3.0-only; it is NEVER linked into SheepShaver or bundled
#   into SheepStation.app by default. It is distributed only as an optional
#   on-demand helper download alongside its upstream source tarball and LICENSE.
set -eu

GS_VER=10.08.0
GS_TAG=gs10080
GS_URL="https://github.com/ArtifexSoftware/ghostpdl-downloads/releases/download/${GS_TAG}/ghostscript-${GS_VER}.tar.xz"
GS_SHA512="8006e2a32d03759a905b9548bdd83d4563173041006750e17e428b9eea24ad519aa4452ceecd7c073d3c420a68bf1b07ccc9e0533b1a05935f6b39ea8d9ce875"

if [ "${1:-}" = "--version" ]; then
    echo "$GS_VER"
    exit 0
fi

if [ "$#" -ne 3 ]; then
    echo "usage: $0 <download-dir> <build-dir> <out-dir>" >&2
    exit 2
fi

if [ "$(uname -s)" != "Darwin" ] || [ "$(uname -m)" != "arm64" ]; then
    echo "ERROR: $0 must run natively on Apple Silicon macOS (Darwin arm64); got $(uname -s) $(uname -m)" >&2
    exit 1
fi

DL=$1
BUILD=$2
OUT=$3
mkdir -p "$DL" "$BUILD" "$OUT"
DL=$(cd "$DL" && pwd)
BUILD=$(cd "$BUILD" && pwd)
OUT=$(cd "$OUT" && pwd)
JOBS=$(sysctl -n hw.ncpu 2>/dev/null || echo 4)

TARBALL="$DL/ghostscript-${GS_VER}.tar.xz"
if [ ! -f "$TARBALL" ]; then
    curl --fail --silent --show-error --location --proto =https --tlsv1.2 \
        -o "${TARBALL}.part" "$GS_URL"
    mv "${TARBALL}.part" "$TARBALL"
fi

if ! echo "${GS_SHA512}  ${TARBALL}" | shasum -a 512 -c -; then
    rm -f "$TARBALL"
    echo "ERROR: SHA-512 verification failed for ghostscript-${GS_VER}.tar.xz" >&2
    exit 1
fi
SOURCE_SHA256=$(shasum -a 256 "$TARBALL" | awk '{print $1}')

SRC="$BUILD/ghostscript-${GS_VER}"
rm -rf "$SRC"
tar -xf "$TARBALL" -C "$BUILD"

# Confine build strictly to Apple SDK + bundled third-party libs inside the Ghostscript
# tarball (zero /opt/homebrew headers or dylibs).
export PKG_CONFIG_LIBDIR=/nonexistent
export PKG_CONFIG_PATH=
export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-13.0}"
export CFLAGS="-O2 -arch arm64 -mmacosx-version-min=${MACOSX_DEPLOYMENT_TARGET}"
export LDFLAGS="-arch arm64 -mmacosx-version-min=${MACOSX_DEPLOYMENT_TARGET}"

(
    cd "$SRC"
    ./configure \
        --disable-cups \
        --disable-gtk \
        --disable-dbus \
        --disable-fontconfig \
        --without-x \
        --without-libidn \
        --without-libpaper \
        --without-system-libtiff \
        --without-tesseract \
        --with-libiconv=no \
        --with-drivers=pdfwrite \
        --enable-compile-inits \
        --prefix="$BUILD/prefix"
    make -j"$JOBS"
)

GS_BIN="$SRC/bin/gs"
if [ ! -x "$GS_BIN" ]; then
    echo "ERROR: built gs binary not found at $GS_BIN" >&2
    exit 1
fi
strip -x "$GS_BIN"

# Enforce single-arch arm64 output (reject x86_64/Rosetta misbuilds).
ARCHS=$(lipo -archs "$GS_BIN")
if [ "$ARCHS" != "arm64" ]; then
    echo "ERROR: expected arm64 binary, got lipo -archs='$ARCHS'" >&2
    exit 1
fi

# Strict allowlist: every linked library must live under /usr/lib/ or /System/Library/
# (rejects Homebrew, MacPorts, Nix, /usr/local, @rpath, @loader_path, etc.).
echo "=== otool -L $GS_BIN ==="
otool -L "$GS_BIN"
BAD_LIBS=$(otool -L "$GS_BIN" | tail -n +2 | awk '{print $1}' | grep -Ev '^(/usr/lib/|/System/Library/)' || true)
if [ -n "$BAD_LIBS" ]; then
    echo "ERROR: gs links against non-system libraries:" >&2
    echo "$BAD_LIBS" >&2
    exit 1
fi

# Self-test compiled-in resources and pdfwrite under -P- -dSAFER.
TEST_DIR="$BUILD/selftest"
rm -rf "$TEST_DIR" && mkdir -p "$TEST_DIR"
cat > "$TEST_DIR/in.ps" <<'EOF'
%!PS-Adobe-3.0
/Helvetica findfont 14 scalefont setfont
72 720 moveto
(SheepStation minimal gs self-test) show
showpage
%%EOF
EOF
(cd "$TEST_DIR" && "$GS_BIN" -P- -dSAFER -dBATCH -dNOPAUSE -dQUIET -sDEVICE=pdfwrite -sOutputFile=out.pdf -f ./in.ps)
if ! head -c 5 "$TEST_DIR/out.pdf" | grep -q '%PDF-'; then
    echo "ERROR: self-test did not produce a valid PDF" >&2
    exit 1
fi

STAGE="$BUILD/stage"
rm -rf "$STAGE"
mkdir -p "$STAGE/bin"
cp "$GS_BIN" "$STAGE/bin/gs"
chmod 0755 "$STAGE/bin/gs"
cp "$SRC/LICENSE" "$STAGE/LICENSE"
# Include the full AGPL-3.0 text (COPYING in Artifex tarballs; LICENSE is a 41-line notice).
if [ -f "$SRC/COPYING" ]; then
    cp "$SRC/COPYING" "$STAGE/COPYING"
elif [ -f "$SRC/doc/COPYING" ]; then
    cp "$SRC/doc/COPYING" "$STAGE/COPYING"
else
    echo "ERROR: full AGPL-3.0 COPYING file not found in $SRC" >&2
    exit 1
fi
BIN_SHA256=$(shasum -a 256 "$STAGE/bin/gs" | awk '{print $1}')

cat > "$STAGE/MANIFEST.json" <<EOF
{
  "version": "${GS_VER}",
  "license": "AGPL-3.0-only",
  "arch": "aarch64-macos",
  "deployment_target": "${MACOSX_DEPLOYMENT_TARGET}",
  "binary": "bin/gs",
  "binary_sha256": "${BIN_SHA256}",
  "upstream_source_url": "${GS_URL}",
  "upstream_source_sha256": "${SOURCE_SHA256}",
  "upstream_source_sha512": "${GS_SHA512}"
}
EOF

ARCHIVE_NAME="sheepstation-gs-${GS_VER}-macos-arm64.tar.gz"
ARCHIVE_PATH="$OUT/$ARCHIVE_NAME"
COPYFILE_DISABLE=1 tar --no-mac-metadata --no-xattrs -czf "$ARCHIVE_PATH" -C "$STAGE" bin/gs LICENSE COPYING MANIFEST.json
ARCHIVE_SHA256=$(shasum -a 256 "$ARCHIVE_PATH" | awk '{print $1}')
echo "${ARCHIVE_SHA256}  ${ARCHIVE_NAME}" > "${ARCHIVE_PATH}.sha256"
cp "$TARBALL" "$OUT/ghostscript-${GS_VER}.tar.xz"

echo "Built: $ARCHIVE_PATH ($(wc -c < "$ARCHIVE_PATH" | tr -d ' ') bytes)"
echo "SHA-256: $ARCHIVE_SHA256"
