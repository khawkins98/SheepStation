#!/bin/sh
# Builds the static GnuTLS stack the SheepSSL bridge links against, into a
# scratch prefix: gmp, nettle, libtasn1 and GnuTLS, all from upstream source.
# Never touches Homebrew or system libraries.
#
#   sh build-gnutls.sh <download-dir> <build-dir> <install-prefix>
#
# The emulator's `configure --with-sheepssl` runs this when its prefix has no
# matching stamp (share/sheepssl-deps.stamp, written last below), and refuses
# a prefix whose stamp names other versions or another patch. The
# standalone research bridge (tools/experimental/sheepssl-bridge) uses the
# same prefix.
#
# Why GnuTLS (maintainer decision 2026-12-03, #3725): it is LGPL-2.1-or-later,
# so the bridge stays GPLv2-compatible. Its dependencies are too: gmp is
# LGPL-3.0-or-later OR GPL-2.0-or-later, nettle is GPL-2.0-or-later OR
# LGPL-3.0-or-later, and libtasn1 is LGPL-2.1-or-later. A GPLv2+ program takes
# the GPLv2+ option of each.
#
# Why a source build: GnuTLS has compiled SSL 3.0 out by default since 3.6.3.
# Homebrew's gnutls lists no VERS-SSL3.0, and both 2001 browsers the bridge
# serves (Navigator 4.77, IE5) speak SSL 3.0 only. --enable-ssl3-support turns
# it back on; SSLv2-format ClientHello parsing is still on by default
# (--disable-ssl2-support would remove it, and both browsers need it).
#
# Static everywhere, and pkg-config confined to the prefix, so the bridge
# binary links no Homebrew dylib (check with otool -L).
#
# Every tarball is pinned by SHA-256 (the same values as Homebrew's formulae on
# 2026-12-03). If gpg is present and a keyring is given, signatures are checked
# too: GNU_KEYRING (https://ftp.gnu.org/gnu/gnu-keyring.gpg) for gmp, nettle
# and libtasn1; GNUTLS_KEYRING (https://gnutls.org/gnutls-release-keyring.gpg)
# for GnuTLS. The checksum is the binding pin; the signature is a second check.
set -eu
GMP_VER=6.3.0
GMP_SHA256=a3c2b80201b89e68616f4ad30bc66aee4927c3ce50e33929ca819d5c43538898
NETTLE_VER=4.0
NETTLE_SHA256=3addbc00da01846b232fb3bc453538ea5468da43033f21bb345cb1e9073f5094
TASN1_VER=4.21.0
TASN1_SHA256=1d8a444a223cc5464240777346e125de51d8e6abf0b8bac742ac84609167dc87
GNUTLS_VER=3.8.14
GNUTLS_SHA256=7e2d258071f5db9620aa7ff34259331d004f7beafa3eb18560cfaf60acfbf02a

HERE=$(cd "$(dirname "$0")" && pwd)
PATCH_SHA256=$(shasum -a 256 "$HERE/gnutls-sslv2-hello-resume.patch" | cut -d' ' -f1)
STAMP="sheepssl-deps gmp=$GMP_VER nettle=$NETTLE_VER libtasn1=$TASN1_VER gnutls=$GNUTLS_VER patch=$PATCH_SHA256"
# `sh build-gnutls.sh --expected-stamp` prints the stamp line a matching
# prefix must carry, for configure to compare without building.
if [ "${1:-}" = "--expected-stamp" ]; then echo "$STAMP"; exit 0; fi

DL=$1 BUILD=$2 PREFIX=$3
mkdir -p "$DL" "$BUILD" "$PREFIX"
DL=$(cd "$DL" && pwd) BUILD=$(cd "$BUILD" && pwd) PREFIX=$(cd "$PREFIX" && pwd)
JOBS=$(sysctl -n hw.ncpu 2>/dev/null || echo 4)

fetch() { # url sha256
    f=$(basename "$1")
    # Downloaded under a temporary name, so an interrupted transfer never
    # looks like a cached tarball.
    if [ ! -f "$DL/$f" ]; then
        curl -fsSL -o "$DL/$f.part" "$1" && mv "$DL/$f.part" "$DL/$f"
    fi
    # A cached tarball that fails its checksum is deleted, so the next run
    # downloads it again instead of failing on the same bad file forever.
    if ! echo "$2  $DL/$f" | shasum -a 256 -c -; then
        rm -f "$DL/$f" "$DL/$f.sig"
        echo "checksum FAILED for $f (deleted; run again to download it afresh)" >&2
        exit 1
    fi
    if [ -n "${3:-}" ] && command -v gpgv >/dev/null 2>&1; then
        [ -f "$DL/$f.sig" ] || curl -fsSL -o "$DL/$f.sig" "$1.sig"
        # gpgv needs a binary keyring; the GnuTLS one is ASCII-armoured.
        kr="$BUILD/$(basename "$3").kbx"
        if head -c 5 "$3" | grep -q -- '-----'; then gpg --dearmor <"$3" >"$kr"; else cp "$3" "$kr"; fi
        gpgv --keyring "$kr" "$DL/$f.sig" "$DL/$f" 2>&1 | grep -E 'Good signature' ||
            { echo "signature check FAILED for $f" >&2; exit 1; }
    fi
}

unpack() { # tarball -> source dir under $BUILD
    rm -rf "$BUILD/src-$1" && mkdir -p "$BUILD/src-$1"
    tar xf "$DL/$1" -C "$BUILD/src-$1" --strip-components 1
}

# Only the prefix: no /opt/homebrew header, library or .pc file may leak in.
export PKG_CONFIG_LIBDIR="$PREFIX/lib/pkgconfig" PKG_CONFIG_PATH=
export CPPFLAGS="-I$PREFIX/include" LDFLAGS="-L$PREFIX/lib"
export CFLAGS="${CFLAGS:--O2}"

fetch "https://ftp.gnu.org/gnu/gmp/gmp-$GMP_VER.tar.xz" $GMP_SHA256 "${GNU_KEYRING:-}"
fetch "https://ftp.gnu.org/gnu/nettle/nettle-$NETTLE_VER.tar.gz" $NETTLE_SHA256 "${GNU_KEYRING:-}"
fetch "https://ftp.gnu.org/gnu/libtasn1/libtasn1-$TASN1_VER.tar.gz" $TASN1_SHA256 "${GNU_KEYRING:-}"
fetch "https://www.gnupg.org/ftp/gcrypt/gnutls/v3.8/gnutls-$GNUTLS_VER.tar.xz" $GNUTLS_SHA256 "${GNUTLS_KEYRING:-}"

unpack "gmp-$GMP_VER.tar.xz"
(cd "$BUILD/src-gmp-$GMP_VER.tar.xz" &&
    ./configure --prefix="$PREFIX" --disable-shared --enable-static --with-pic &&
    make -j"$JOBS" && make install)

unpack "nettle-$NETTLE_VER.tar.gz"
(cd "$BUILD/src-nettle-$NETTLE_VER.tar.gz" &&
    ./configure --prefix="$PREFIX" --libdir="$PREFIX/lib" --disable-shared --enable-static \
        --disable-documentation --disable-openssl &&
    make -j"$JOBS" && make install)

unpack "libtasn1-$TASN1_VER.tar.gz"
(cd "$BUILD/src-libtasn1-$TASN1_VER.tar.gz" &&
    ./configure --prefix="$PREFIX" --disable-shared --enable-static --disable-doc &&
    make -j"$JOBS" && make install)

unpack "gnutls-$GNUTLS_VER.tar.xz"
# GnuTLS 3.8.14 never caches a session whose handshake began with an
# SSLv2-format hello: that path skips setting the auth types, so
# _gnutls_session_pack fails (GNUTLS_E_INTERNAL_ERROR, session_pack.c:145)
# and the store callback is never called. Both browsers send that hello on
# first contact, so without this patch their next connection to the same
# host and port does a full RSA handshake (measured on Navigator 4.77,
# #3725 GnuTLS rerun). The patch sets the two fields as the SSL3/TLS path
# does (handshake.c, read_client_hello).
(cd "$BUILD/src-gnutls-$GNUTLS_VER.tar.xz" && patch -p1 <"$HERE/gnutls-sslv2-hello-resume.patch")
# p11-kit, idn, compression, TPM and NLS off: the bridge needs none of them,
# and each would pull a Homebrew dylib in. The tools (gnutls-cli, gnutls-serv,
# certtool) stay: spike-tests.sh uses gnutls-cli as its SSL 3.0 client.
(cd "$BUILD/src-gnutls-$GNUTLS_VER.tar.xz" &&
    ./configure --prefix="$PREFIX" --disable-shared --enable-static \
        --enable-ssl3-support --without-p11-kit --with-included-unistring --without-idn \
        --disable-doc --disable-tests --disable-nls --without-zlib --without-brotli \
        --without-zstd --without-tpm --without-tpm2 --without-libintl-prefix \
        --disable-guile --disable-libdane --disable-full-test-suite | tee configure.out &&
    grep -E 'SSL3.0 support|SSL2.0 client hello' configure.out &&
    make -j"$JOBS" && make install)

"$PREFIX/bin/gnutls-cli" --version | head -1
# The suites both browsers need must be present in the built library.
"$PREFIX/bin/gnutls-cli" --list \
    --priority 'NONE:+VERS-SSL3.0:+ARCFOUR-128:+3DES-CBC:+RSA:+MD5:+SHA1:+COMP-NULL' |
    grep -E 'TLS_RSA_(ARCFOUR_128_MD5|3DES_EDE_CBC_SHA1)'

# Written last, so only a complete, checked build has one. configure compares
# the whole line, so a prefix built from other versions or an unpatched
# GnuTLS is never linked.
mkdir -p "$PREFIX/share"
echo "$STAMP" >"$PREFIX/share/sheepssl-deps.stamp"
cat "$PREFIX/share/sheepssl-deps.stamp"
