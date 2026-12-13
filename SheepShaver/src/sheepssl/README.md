# SheepSSL: HTTPS for classic browsers (emulator module)

SheepSSL lets the guest's 2001-era browsers open real `https://` URLs. Stock Netscape Navigator
4.77 and IE5 speak only SSL 3.0 and send no SNI. When SheepSSL is on, slirp hands every guest TCP
connection to port 443 to this bridge. The bridge answers the legacy handshake with a certificate
issued by a per-host local CA. It then fetches the real site through Network.framework, verified by
macOS system trust, and relays plain HTTP between the two. Design, guest measurements and limits are
in [`docs/dev/SHEEPSSL-BRIDGE-SPIKE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/dev/SHEEPSSL-BRIDGE-SPIKE.md). Run-time
controls and log lines are in
[DIAGNOSTICS](../../docs/DIAGNOSTICS.md#sheepssl-https-bridge-sheepssl-ns_sheepssl-3725). Tracking:
[#3719](https://github.com/khawkins98/NewSheep/issues/3719) and
[#3725](https://github.com/khawkins98/NewSheep/issues/3725).

| File | Role |
|---|---|
| `sheepssl.h` | C interface for slirp: the hand-off decision, `sheepssl_attach()` and DNS observation. |
| `sheepssl_policy.*` | Pure decisions: the hand-off route, the on/off switch and its witness, the state directory, the CA page, the ClientHello scope, request parsing with the `Host` rules, request logging and the upstream receive buffer. These are always compiled and unit-tested. |
| `sheepssl_guide.h` | The guided "Install the SheepStation certificate" page at `/`, ordered by the visitor's `User-Agent`. Header-only and pure; compiled into the policy unit. |
| `sheepssl_bridge.cpp` | Runtime: socketpair hand-off, one worker thread per connection, legacy GnuTLS server, per-request `Host` check, relay, CA page, and Restart/quit lifecycle. |
| `sheepssl_runtime.h` | Lifecycle calls made by `ether_unix.cpp`. |
| `sheepssl_pki.*` | Local CA and leaf issuance (SHA-1/RSA-2048, PrintableString/T61String names, a CN shell expression, one shared leaf key). |
| `sheepssl_http.*` | HTTP/1.x response framing for bridged connections ([#47](https://github.com/khawkins98/SheepStation/issues/47)): follows each response (status, 1xx, HEAD/204/304, Content-Length, chunked, close-delimited), offers whole bodies to an ordered list of body transforms, and re-frames a rewritten body; also the shared header helpers (pure, unit-tested with `sheepssl_http_test.cpp` and through the CSS transform). |
| `sheepssl_css.*` | The [#3756](https://github.com/khawkins98/NewSheep/issues/3756) workaround: escapes non-ASCII in bridged `text/css` responses as CSS escapes. It is the first body transform of `sheepssl_http.*`'s response stream (pure, unit-tested with `sheepssl_css_test.cpp`). |
| `sheepssl_html.*` | The [#47](https://github.com/khawkins98/SheepStation/issues/47) HTML simplifier: a pure function that rewrites one HTML document for Navigator 4.77 and IE 5 (unit-tested with `sheepssl_html_test.cpp` and `fixtures/html/`). |
| `sheepssl_simplify.*` | The simplifier as the bridge's second body transform: its switch (`sheepssl_simplify` pref, `NS_SHEEPSSL_SIMPLIFY`, product default) and witness, the View original marker, the request-side `Accept-Encoding` policy and the cache headers of a simplified page (pure, unit-tested with `sheepssl_simplify_test.cpp`). |
| `sheepssl_dnsmap.*` | A bounded map from destination address to the names recently resolved to it, fed from slirp's DNS replies. |
| `sheepssl_gnutls.h` | The only way the bridge includes GnuTLS, with a `static_assert` that the headers are the pinned release. |
| `sheepssl_upstream.*` | Network.framework client with a system-trust verify block, backpressure and abort. |
| `build-gnutls.sh`, `gnutls-sslv2-hello-resume.patch` | Builds the pinned static GnuTLS stack and applies the resumption patch. |
| `sheepssl_test.cpp`, `sheepssl-unit-test.sh` | Offline unit test with mutation controls (`make -C SheepShaver sheepssl-unit-test`). |

The earlier standalone research bridge (`tools/experimental/sheepssl-bridge/` in the private archive) also built from these sources.

## Building

SheepSSL is enabled by default on macOS builds with slirp (pass `--without-sheepssl` to omit it,
or `--with-sheepssl=PREFIX` to use a custom GnuTLS prefix), and only builds on macOS:

```sh
cd SheepShaver/src/Unix
./configure <your usual flags>                          # enables SheepSSL by default on macOS
# or: ./configure <your usual flags> --with-sheepssl=PREFIX
# or: ./configure <your usual flags> --without-sheepssl
```

With no `PREFIX`, configure uses `~/Library/Caches/SheepStation/sheepssl-deps/gnutls-3.8.14-p1`
(override the root with `SHEEPSSL_DEPS_ROOT`). If that prefix has no stamp, configure builds it
once with `build-gnutls.sh`, logging to `config-sheepssl-deps.log`. That build needs network access
to ftp.gnu.org and gnupg.org and takes a few minutes. It builds gmp 6.3.0, nettle 4.0, libtasn1
4.21.0 and GnuTLS 3.8.14 (`--enable-ssl3-support`, plus the resumption patch) from source. Each
tarball is pinned by SHA-256, and Homebrew is never used. **That automatic build verifies
checksums only.** Signatures are checked only when `GNU_KEYRING` and `GNUTLS_KEYRING` name the
keyrings (and `gpgv` is installed). A cached tarball that fails its checksum is deleted, so the next
run downloads it again instead of failing on the same file. To check signatures as well, build the
prefix yourself first with the GNU and GnuTLS keyrings:

```sh
GNU_KEYRING=gnu-keyring.gpg GNUTLS_KEYRING=gnutls-release-keyring.gpg \
  sh SheepShaver/src/sheepssl/build-gnutls.sh DL BUILD ~/Library/Caches/SheepStation/sheepssl-deps/gnutls-3.8.14-p1
```

Configure links a prefix only if its `share/sheepssl-deps.stamp` matches
`sh build-gnutls.sh --expected-stamp`, which records the four versions and the patch's SHA-256.
The bridge units are compiled with the prefix's `include/` ahead of your own `CPPFLAGS`, so
Homebrew's GnuTLS headers (from `-I/opt/homebrew/include`) are never used with the pinned library,
and `sheepssl_gnutls.h` fails the build if the headers it sees are not GnuTLS 3.8.14.
Archives are linked by path, so no Homebrew dylib can take their place. Afterwards, `otool -L` on
`SheepShaver` should list no GnuTLS, gmp or nettle dylib, and `nm` should find no OpenSSL symbol
from these units.

**Licence.** GnuTLS and libtasn1 are taken under LGPL-2.1-or-later, and GMP and Nettle under their
GPL-2.0-or-later options. A `--with-sheepssl` emulator therefore stays GPL-2.0-or-later. Nothing
here links OpenSSL ([#3740](https://github.com/khawkins98/NewSheep/issues/3740)).

## Using it

1. Use Internet (NAT) (`ether slirp`) and set `sheepssl on` (or `NS_SHEEPSSL=1`). `boot.log`
   shows `[SHEEPSSL] state=on ...`.
2. In each guest browser, type `10.0.2.2:4430` in the address field. The page "Install the
   SheepStation certificate" puts that browser's steps first. Its link
   (`http://10.0.2.2:4430/sheepssl-ca.crt`) opens the browser's own dialog for accepting a
   certificate authority: in Navigator, tick *Accept this Certificate Authority for Certifying
   network sites*; IE5 asks for a certificate password three times, and empty works. Do this once
   per browser. Why a page rather than an installer that writes the browsers' stores:
   [Guest Tools CA install](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/dev/SHEEPSSL-BRIDGE-SPIKE.md#guest-tools-ca-install-3719-step-3).
   Or use the Guest Tools disc: `make -C SheepShaver guest-tools-launcher` (Docker, pinned
   Retro68) then `make -C SheepShaver guest-tools-disc` build it from this host's CA. Insert it
   into a running Mac and double-click "Install Certificate", which finds the browser and opens
   the same dialog ([the Guest Tools disc](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/dev/SHEEPSSL-BRIDGE-SPIKE.md#the-guest-tools-disc)).
3. Type `https://` URLs as usual.

The CA is created on first use in `~/Library/Application Support/SheepStation/sheepssl/` (mode
0700; keys 0600). It is per host, so every Mac on the host uses the same CA. It never leaves the
host and is never in the repository. While SheepSSL is on, the bridge answers guest connections to
`10.0.2.2:4430`, which hides any host service on `127.0.0.1:4430` from the guest.

**Scope.** The bridge answers only legacy clients: SSLv2-format hellos, and SSL 3.0 to TLS 1.1
hellos with no SNI. A guest program with its own modern TLS (TLS 1.2 or later, or SNI), such as
Classilla, is relayed unread to the real site, as if SheepSSL were off.

**Port-443 interception and `10.0.2.x` loopback policy.** By design, when SheepSSL is on it
intercepts **all** non-alias port-443 destinations, including LAN / RFC 1918 and link-local
addresses (for example `192.168.1.1:443`). Because the bridge verifies upstream certificates against
macOS system trust with no click-through bypass, LAN devices using self-signed or private-CA
certificates are rejected unless macOS trusts their certificate or SheepSSL is turned off for that
Mac. Conversely, slirp's `10.0.2.x` virtual addresses are never TLS-intercepted: every `10.0.2.x`
address other than `10.0.2.3` (DNS) and `10.0.2.2:4430` (the SheepSSL CA page, and `10.0.2.2:515`
when the PDF printer is active) connects directly to host loopback `127.0.0.1`, exposing host
loopback services to the guest. (Policy and exposure review informed by Benjamin Herrenschmidt's
Snow commits ``twvd/snow`` `85608d80e9` and `40068aa037`, design reference only.)

**Logs.** `boot.log` names each decrypted request by method, site and first path segment only
(`GET example.com /account/...`): no further path, no query and no headers.
`NS_SHEEPSSL_LOG_URLS=1` logs full URLs and the CA page's User-Agent for local diagnosis.

**Stylesheets.** Navigator 4.77 quits on a stylesheet that holds a byte 0x80-0x9F followed by
enough CSS ([#3756](https://github.com/khawkins98/NewSheep/issues/3756)), which modern UTF-8 sites trigger. The bridge therefore rewrites every
non-ASCII character of an HTTPS `text/css` response as a CSS escape (`\0030D2`), which means the
same to a CSS parser, and drops `Accept-Encoding` from `.css` requests so the sheet arrives
uncompressed. Other content types and plain HTTP are untouched. `NS_SHEEPSSL_CSS_ESCAPE=0` turns
it off; bounds and log lines are in DIAGNOSTICS.md.

**CSS reduction ([#47 M2](https://github.com/khawkins98/SheepStation/issues/47)).**
With page simplification on, SheepSSL filters escaped HTTPS stylesheets, including
ASCII sheets, and embedded `<style>` blocks. It also filters `style` attributes whose HTML-encoded
form contains no `&`, since character references can hide delimiters. Disabling the CSS escape
disables external sheet processing. Embedded styles follow the page setting alone.

`css_reduce` copies selected declarations verbatim, keeping common fonts, colours,
backgrounds, borders and box dimensions. It drops at-rules (including imports and
media queries), nested rules, flex/grid layout, custom properties, animations and
functions such as `calc()` and `var()`. It leaves selectors alone and does not
reconstruct layouts or validate every value. Unbalanced quotes or brackets and
excessive nesting cancel reduction for that input. External sheets that change
through reduction get the same cache protections as simplified HTML. **View original**
applies to the marked response only. Separately fetched stylesheets still follow the
Mac's setting.

**HTML simplifier (on by default).** `sheepssl_html.cpp` holds
[#47](https://github.com/khawkins98/SheepStation/issues/47)'s rewrite: `simplify_html()` turns a modern page into
markup a 2001 browser can render. It removes scripts and templates, keeps `<noscript>` content,
turns HTML5 sectioning tags into `div`/`span`, picks one JPEG/PNG/GIF from `<picture>`/`srcset`
and lazy-load attributes, and replaces inline SVG and `<video>` with text or a link. The output is
pure ASCII: Latin-1 becomes named entities, except the fifteen Latin-1 characters Mac OS Roman has
no glyph for (the browsers would draw them as `?`), which become ASCII (`½` -> `1/2`, `²` -> `^2`,
`×` -> `x`, `þ` -> `th`, ...; the table is `latin1_fallback()`), and typographic punctuation becomes ASCII. URL-bearing attributes (`href`, `src`, `action`, `background`,
`longdesc`, `usemap`, and chosen image candidate URLs) use a dedicated writer (`#80`) that
percent-encodes non-ASCII characters (including non-ASCII character references) as UTF-8 `%XX` bytes
across both the path and the query string (origin HTTPS servers expect UTF-8 IRIs, matching the
banner's `View original` URL writer, and keeping the simplified page 7-bit ASCII and idempotent)
while preserving existing `%XX` escapes untouched; page text and non-URL attributes keep entity and
ASCII fallback encoding. It also adds a one-line "Simplified by SheepStation" banner. A page over 4 MiB, in
an unsupported charset or nested beyond the tokenizer's counters is left for the caller to relay
unchanged. `sheepssl_simplify.cpp` registers it as the bridge's second body transform, after the
CSS escape and independent of it. It runs unless the per-Mac `sheepssl_simplify` pref (Mac
Settings, **Simplify modern web pages**) or `NS_SHEEPSSL_SIMPLIFY` says off; see **Prefs** below.
While on, every HTTPS request loses `Accept-Encoding` so pages arrive uncompressed. A simplified
page drops the original's validators (`ETag`, `Last-Modified`, ...), gets a past `Expires`, and
keeps every `Cache-Control` directive the site sent (`no-store`, `private`, ...) with an
unqualified `no-cache` added (a field-qualified `no-cache="..."` does not count). The banner's **View original** link is
the same URL with `sheepstation-original=1` appended as the last query component; the bridge
strips exactly that suffix before forwarding (the site never sees it) and relays that one page
unsimplified. **The simplifier is not a safety filter.** Any site can link to its own pages with
that marker and so reach the browser unsimplified, scripts included, and script stripping is best
effort anyway: nothing may rely on it for protection. All bridged connections share one 64 MiB
budget for bodies held for rewriting; past it a response is relayed unchanged and logged. The rules and their deliberate bounds are listed in `sheepssl_html.h` and
`sheepssl_simplify.h`; log lines are in DIAGNOSTICS.md. The fixtures under
`fixtures/html/` are synthetic: their text was written for this repository, and the
Wikipedia-shaped one copies only the markup structure.

**WebP/AVIF images (with the simplifier).** `sheepssl_image.cpp` is a third body transform,
registered by `bridge_transforms()` only when the simplifier is on and ImageIO decodes both WebP
and AVIF (every supported macOS). It converts `image/webp` and `image/avif` responses to JPEG, or
PNG when the picture has real transparency (matted onto white in its colour channels, since
Navigator 4.77 ignores PNG alpha), at most 800 px wide and 2,000,000 pixels, frame 0 of
an animated WebP (an animated AVIF, which ImageIO types `public.avis`, is relayed unchanged;
unit-tested); an image ImageIO decodes to nothing visible (an AVIF whose `ispe` lies) is relayed
too; the simplifier then keeps a WebP/AVIF-only `<img>` instead of its alt text
(`SimplifyOptions::images_convertible`). Decoding untrusted images is attack surface, so before
ImageIO sees a pixel the body must be a complete WebP/AVIF container, ImageIO's sniffed type must
be the declared one (it decodes ~60 formats by content), and the header's size must pass the
caps; decodes share a 128 MiB memory gate. Any refusal relays the original exactly as received.
HEIC and JPEG XL are deliberately not converted. Bounds and reasons are in `sheepssl_image.h`;
`fixtures/image/` holds synthetic test images made by `make_image_fixtures.py` (flat colours, no
photographs). The ImageIO tests and their mutants run on macOS only; Linux builds the pure parts.

**Prefs.** `sheepssl` is `on`, `off` or `auto` (`true`/`false` also work). Unset means `auto`:
the build's product default, `SHEEPSSL_PRODUCT_DEFAULT_ON` in `sheepssl.h`, which is `1` (on by
default in `--with-sheepssl` builds since `#3757`). The pref has no registered default, so saved
prefs files keep it only when someone set it. Builds without SheepSSL ignore it and print no
`[SHEEPSSL]` line.

`sheepssl_simplify` (#47) has the same shape: `on`, `off` or `auto`, unset meaning `auto`, no
registered default. `auto` is `SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON` in `sheepssl.h`, `1`. A valid
`NS_SHEEPSSL_SIMPLIFY` outranks the pref (`NS_SHEEPSSL_SIMPLIFY=auto` forces the product default);
an unrecognised value in either is ignored and flagged. It matters only while the bridge runs.
`ether_unix.cpp` decides once per start (`decide_html_simplify()`) and hands the decision to
`runtime_start`, which prints `[SHEEPSSL] html_simplify=on|off source=default|default(auto)|pref|env` (`default(auto)`: the env said auto). The
engine advertises the pref with `NewSheep-Engine-Capability/sheepssl-simplify/1` and its default
with `NewSheep-Engine-SheepSSL-Simplify-Auto/on|off` (`user_strings_unix.cpp`), which SheepStation
reads to grey or describe the setting.

**What the padlock means.** The guest's padlock describes the connection to SheepStation, not to
the site. macOS checks the site, and when that check fails the guest gets an error page, with no
byte from the site.
