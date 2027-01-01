#!/usr/bin/env bash
# Release compatibility is a policy, not the SDK version on the build Mac.
set -euo pipefail
app_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# Fail fast: the release tag and GPL source offer are checked before the minutes-long engine
# build, not after it (#3646). Same arguments as the final packaging step below.
python3 "$app_root/tools/package-release.py" --preflight "$@"
export MACOSX_DEPLOYMENT_TARGET=26.2

# Guest Tools (#3757, #3769): the disc SheepStation inserts into a running Mac. Built before the
# engine, so a missing Docker or hfsutils fails in seconds. Its helper programs are PowerPC Retro68
# builds. Users never need Docker: the release builds them here in the pinned Retro68 image
# (make guest-tools-launcher; Docker must be running), or takes a cached directory from
# NS_GUEST_TOOLS_LAUNCHER_DIR. Single-file NS_GUEST_TOOLS_LAUNCHER is rejected because a release
# bundle requires every helper artifact in the manifest.
# Programs built in SheepStation-Apps come from the bundle pinned by guest-apps.lock.json
# (tools/core/guest_apps.py). A cached launcher directory carries its own copy of that bundle;
# make-guest-tools-disc.py refuses it when it is damaged or older than the lock.
# hfsutils (Brewfile) then writes the disc template the app ships. The app writes each host's
# host-generated files into it at run time (package-release.py checks the placeholders).
cd "$app_root/../SheepShaver"
guest_tools_launcher_dir="${NS_GUEST_TOOLS_LAUNCHER_DIR:-}"
guest_tools_launcher="${NS_GUEST_TOOLS_LAUNCHER:-}"
if [[ -n "$guest_tools_launcher_dir" ]]; then
  echo "Guest Tools: using cached launcher directory $guest_tools_launcher_dir"
  python3 tools/core/make-guest-tools-disc.py --release-bundle --artifact-dir "$guest_tools_launcher_dir"
elif [[ -n "$guest_tools_launcher" ]]; then
  echo "NS_GUEST_TOOLS_LAUNCHER only names a single Install Certificate binary" \
    "($guest_tools_launcher), but the Guest Tools release bundle requires all helper artifacts." \
    "Pass the cached launcher directory in NS_GUEST_TOOLS_LAUNCHER_DIR instead." >&2
  exit 1
else
  make guest-tools-launcher
  python3 tools/core/make-guest-tools-disc.py --release-bundle --artifact-dir "$PWD/build/guest-tools/launcher"
fi
guest_tools_bundle="$PWD/build/guest-tools/bundle"

# SheepStation OS 9.3 Beta 1 Upgrade Disc: release-pinned SHA-256 bundle staged into
# Contents/Resources/upgrade-disc/ (zero P-256 keys, Guest Tools v14 lock untouched).
upgrade_disc_bundle="${NS_UPGRADE_DISC_DIR:-$app_root/build/upgrade-disc}"
if [[ -n "${NS_UPGRADE_DISC_DIR:-}" ]]; then
  echo "Upgrade Disc: using pre-staged directory $upgrade_disc_bundle"
else
  if [[ -n "${NS_OS93_GUEST_INSTALLER:-}" ]]; then
    python3 "$app_root/tools/build-upgrade-disc.py" --out-dir "$upgrade_disc_bundle" --guest-installer "$NS_OS93_GUEST_INSTALLER"
  else
    python3 "$app_root/tools/build-upgrade-disc.py" --out-dir "$upgrade_disc_bundle"
  fi
fi

# SheepSSL (#3757): release engines ship the HTTPS bridge, linked statically against the pinned,
# patched GnuTLS stack (SheepShaver/src/sheepssl/build-gnutls.sh). The development cache
# (`--with-sheepssl` with no PREFIX) is built with the host's default target, e.g. minos 27.0 on
# a macOS 27 build Mac; linking it would put newer-OS code into a 26.2 engine with only a linker
# warning. So the release links its own prefix, keyed by deployment target, built with
# MACOSX_DEPLOYMENT_TARGET exported above, and package-release.py checks every archive member's
# minos (and the pinned stamp) before configure. The tarballs are shared with the dev cache: each
# is checked against its SHA-256 pin on every build.
sheepssl_root="${SHEEPSSL_DEPS_ROOT:-$HOME/Library/Caches/SheepStation/sheepssl-deps}"
sheepssl_prefix="$sheepssl_root/release-macos-$MACOSX_DEPLOYMENT_TARGET/gnutls-3.8.14-p1"
sheepssl_build="$sheepssl_root/release-macos-$MACOSX_DEPLOYMENT_TARGET/build"
sheepssl_script="$app_root/../SheepShaver/src/sheepssl/build-gnutls.sh"
if ! python3 "$app_root/tools/package-release.py" --check-sheepssl-deps "$sheepssl_prefix"; then
  echo "building the SheepSSL GnuTLS stack for macOS $MACOSX_DEPLOYMENT_TARGET into $sheepssl_prefix"
  # Signatures are a second check beside the binding SHA-256 pins. build-gnutls.sh verifies them
  # only when both keyrings are given and gpgv exists; say which one this build got.
  signatures=checksum-only
  if [[ -n "${GNU_KEYRING:-}" && -n "${GNUTLS_KEYRING:-}" ]]; then
    command -v gpgv >/dev/null || { echo "GNU_KEYRING/GNUTLS_KEYRING set but no gpgv" >&2; exit 1; }
    signatures=gpg-verified
  else
    echo "NOTE: GNU_KEYRING and GNUTLS_KEYRING are not both set: SheepSSL tarballs are checked" \
      "by SHA-256 only, not by signature (see SheepStation/DEVELOPMENT.md)." >&2
  fi
  rm -rf "$sheepssl_prefix" "$sheepssl_build"
  # A clean environment for the dependency build: no Homebrew paths, no inherited CC/CFLAGS.
  env -u CC -u CXX -u CFLAGS -u CXXFLAGS -u CPPFLAGS -u LDFLAGS \
    MACOSX_DEPLOYMENT_TARGET="$MACOSX_DEPLOYMENT_TARGET" \
    sh "$sheepssl_script" "$sheepssl_root/dl" "$sheepssl_build" "$sheepssl_prefix"
  echo "deployment-target=$MACOSX_DEPLOYMENT_TARGET signatures=$signatures built=$(date -u +%Y-%m-%dT%H:%M:%SZ)" \
    >"$sheepssl_prefix/share/sheepssl-release.stamp"
  python3 "$app_root/tools/package-release.py" --check-sheepssl-deps "$sheepssl_prefix"
fi

cd "$app_root/../SheepShaver/src/Unix"
NO_CONFIGURE=1 ./autogen.sh
# Makefile.in prepends SHEEPSSL_CPPFLAGS ahead of CPPFLAGS only for obj/sheepssl_*.o, so
# Homebrew's GnuTLS headers in /opt/homebrew/include cannot shadow the pinned 3.8.14 prefix
# (#3758), and sheepssl_gnutls.h static_asserts the version. The post-build check below proves
# which headers were used.
./configure --enable-sdl-video --enable-sdl-audio --enable-jit \
  --without-gtk --without-x --without-esd --with-vdeplug \
  --with-sheepssl="$sheepssl_prefix" \
  CPPFLAGS="-I/opt/homebrew/include -DNS_ENABLE_DIAGNOSTICS=0" LDFLAGS=-L/opt/homebrew/lib \
  CC="$PWD/../../tools/core/ns-ccache gcc" CXX="$PWD/../../tools/core/ns-ccache g++"
# Autoconf does not track an environment-only deployment target in object ages.
# Drop previous objects so a host-SDK build cannot survive inside the release.
make clean
make -C ../.. build-ss
# The compiler's own dependency records (-MMD) name every header each SheepSSL object read.
if grep -lE '/opt/homebrew/(include|opt|Cellar)/[^ ]*(gnutls|nettle|gmp|libtasn1)' obj/sheepssl_*.d; then
  echo "SheepSSL objects above read Homebrew GnuTLS-stack headers, not $sheepssl_prefix" >&2
  exit 1
fi
grep -qF "$sheepssl_prefix/include/gnutls/gnutls.h" obj/sheepssl_bridge.d ||
  { echo "obj/sheepssl_bridge.d does not name $sheepssl_prefix/include/gnutls/gnutls.h" >&2; exit 1; }
# Engine-side VNC is retired (#3740, #3815): fail fast before staging/tauri build if
# libvncserver or OpenSSL (libssl / libcrypto) entered SheepShaver's dynamic link closure.
otool_deps="$(otool -L ./SheepShaver)"
if printf '%s\n' "$otool_deps" | grep -iE 'libvncserver|libssl|libcrypto' >&2; then
  echo "SheepShaver release build must link zero libvncserver, libssl, or libcrypto (#3740)" >&2
  exit 1
fi

cd "$app_root"
exec python3 tools/package-release.py --sheepssl-prefix "$sheepssl_prefix" \
  --sheepssl-sources "$sheepssl_root/dl" --guest-tools-bundle "$guest_tools_bundle" \
  --upgrade-disc-bundle "$upgrade_disc_bundle" "$@"
