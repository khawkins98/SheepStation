// SheepSSL: the one way the bridge includes GnuTLS, with a compile-time pin.
//
// The bridge links the static, patched GnuTLS stack that build-gnutls.sh
// builds (GNUTLS_VER there). Its headers must be that same release: a build
// with CPPFLAGS=-I/opt/homebrew/include once compiled the bridge against
// Homebrew's GnuTLS 3.8.13 headers while linking the pinned 3.8.14 library
// (#3758), an ABI/version mismatch that can miscompile silently. Makefile.in
// now puts the prefix's include directory first for sheepssl_*.o; this
// assert turns any remaining mismatch into a build error instead.
// sheepssl-unit-test.sh checks that SHEEPSSL_GNUTLS_PINNED matches
// build-gnutls.sh and that no bridge unit includes <gnutls/...> directly.
#pragma once
#include <gnutls/gnutls.h>
#include <gnutls/x509.h>

#define SHEEPSSL_GNUTLS_PINNED 0x03080e /* 3.8.14, build-gnutls.sh GNUTLS_VER */

static_assert(GNUTLS_VERSION_NUMBER == SHEEPSSL_GNUTLS_PINNED,
              "SheepSSL is compiling against GnuTLS headers that are not the pinned release "
              "(3.8.14) it links; put the sheepssl-deps prefix's include directory first");
