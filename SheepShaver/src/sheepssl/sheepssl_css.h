// SheepSSL: the CSS escape workaround for Navigator 4.77 (#3756).
//
// Navigator 4.77 quits (its own bug: identical on the JIT, the interpreter
// and QEMU mac99) when a stylesheet holds a byte 0x80-0x9F followed by a
// substantial amount of CSS (~29 KB). Modern sites hit it through UTF-8
// non-Latin text, e.g. Japanese font-family names, whose continuation bytes
// fall in that range. The bridge already decrypts HTTPS for the guest, so for
// text/css responses only it rewrites every non-ASCII code point as a CSS
// escape, which a CSS parser reads as the same code point (approved by Ken
// 2026-12-04). The result is pure ASCII, so no byte 0x80-0x9F reaches the
// browser.
//
// Everything here is pure (no TLS, no I/O) so the offline unit test and its
// mutants cover it; sheepssl_bridge.cpp only feeds bytes in and writes the
// output out.
//
// Deliberate bounds (each unit-tested):
//   - only HTTPS the bridge answers itself (plain HTTP, the CA route and the
//     modern-TLS relay never pass through here);
//   - only a 200 response to a non-HEAD request, with exactly one
//     Content-Type whose media type is text/css, no Content-Encoding other
//     than identity, no Content-Range and no obs-fold header line;
//   - only a body of at most kCssBodyMax bytes whose output is at most
//     kCssOutMax bytes, in UTF-8 or windows-1252 (the WHATWG family that also
//     covers iso-8859-1 and us-ascii labels);
//   - the escape alone relays ASCII bodies without a BOM byte-for-byte.
//     With page simplification on, css_reduce may still change them.
//   - any framing the parser cannot follow exactly switches the connection to
//     raw passthrough for good, so a parser gap degrades to today's relay,
//     never to a corrupted stream.
// The framing and the generic holding rules (encoding, range, obs-fold, the
// size cap's enforcement) live in sheepssl_http.{h,cpp} since #47; this file
// keeps the CSS policy: which responses, the caps' values, and the rewrite.
#pragma once
#include "sheepssl_http.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace sheepssl {

// NS_SHEEPSSL_CSS_ESCAPE: 0/off/false/no disables the rewrite (and the
// request-side Accept-Encoding removal); anything else, including unset,
// leaves it on. On by default in every SheepSSL build.
bool css_escape_enabled(const char *env);
// The witness printed once at runtime_start, e.g. "css_escape=on source=default".
std::string format_css_escape_witness(const char *env);

// Why 2 MiB: the largest stylesheet measured in #3756 (apple.com's
// ac-localnav.built.css) is 81 KB, and a whole sheet must be held before its
// new Content-Length is known. 2 MiB leaves 25x headroom while bounding one
// connection's buffers (raw + decoded + output) to ~8 MiB; with kMaxConns
// (32) live connections that stays far below the emulator's own footprint.
// A larger sheet is relayed unchanged (and logged).
constexpr size_t kCssBodyMax = 2u << 20;
// An escape is at most 8 bytes for a code point of 1-4 input bytes, so a
// hostile all-non-ASCII body could grow up to 8x; the output is capped at 2x
// the body cap and an over-cap result is relayed unchanged instead.
constexpr size_t kCssOutMax = 4u << 20;

// Reduce a sheet or an inline declaration list after charset escaping.
// Use distinct buffers. Only a true result supplies output. Unchanged,
// structurally ambiguous, non-ASCII and over-cap input return false.
bool css_reduce(const std::string &ascii, bool declarations_only, std::string &out);

enum class CssCharset { utf8, windows1252, unsupported };

// WHATWG "get an encoding" restricted to the two supported families: a UTF-8
// label, or a windows-1252 label (which WHATWG also uses for iso-8859-1,
// latin1, us-ascii, ...). Any other label, known or not, is unsupported:
// the bridge does not guess, it passes the sheet through.
CssCharset css_charset_from_label(const std::string &label);

// How the body was decoded, following CSS Syntax Level 3 section 3.2
// ("The input byte stream"): a BOM wins; else the Content-Type charset
// parameter; else an @charset rule written exactly as `@charset "label";` at
// byte 0; else (no referring document is known to the bridge) the UTF-8
// default. declared is false only in that last case.
struct CssDecode {
    CssCharset charset = CssCharset::utf8;
    bool declared = false;
    bool bom = false; // a UTF-8 BOM opens the body (it is dropped, as a decoder would)
    std::string why;  // set when charset == unsupported
};
CssDecode css_decode_choice(const std::string &content_type, const std::string &body);

struct CssEscapeStats {
    size_t escaped = 0;  // non-ASCII code points written as escapes
    size_t replaced = 0; // invalid UTF-8 sequences written as \00FFFD
};

// Rewrites body as pure-ASCII CSS with the same meaning. Returns true with out
// set when the body changed; false when it is passed through unchanged, with
// why "" (already pure ASCII), "charset" (unsupported encoding),
// "undeclared-not-utf8" (no declared encoding and the bytes are not valid
// UTF-8: the referring page's legacy encoding is unknown here, so the bridge
// does not guess) or "output-too-large".
//
// The escape rules (CSS Syntax Level 3, section 4.3.7 "Consume an escaped code
// point", and 4.3.8 "Check if two code points are a valid escape"):
//   - each non-ASCII code point becomes `\` + exactly 6 hex digits. Six digits
//     end the escape on their own, so a following hex digit stays literal;
//   - 4.3.7 also consumes ONE whitespace after the hex digits, so when the
//     next input character is whitespace (space, tab, LF, CR, FF), one extra
//     space is written for the escape to consume, keeping the original;
//   - escapes mean the same in identifiers (4.3.11), strings (4.3.5) and
//     unquoted url() (4.3.6). Comments are not tokenised (4.3.2), so an escape
//     there only changes text that has no meaning;
//   - a backslash that already escapes a non-ASCII code point (`\é`, a valid
//     escape per 4.3.8 meaning é) is replaced together with it, not doubled,
//     which would turn it into an escaped backslash. Backslashes pair left to
//     right (`\\` is one escaped backslash); inside a comment the pairing has
//     no meaning, and `*/` always ends a comment on a `/`, so the pairing state
//     outside comments is always right;
//   - with a declared UTF-8 encoding, each invalid sequence (WHATWG maximal
//     subpart) becomes \00FFFD, which is what a conforming decoder yields;
//   - a UTF-8 BOM is dropped, as the decoder drops it (an escaped U+FEFF would
//     add a character to the first token).
bool css_escape_body(const std::string &body, const std::string &content_type, std::string &out,
                     CssEscapeStats &stats, std::string &why);

// The request side: a head whose path (before any query) ends in ".css",
// case-insensitive, loses every Accept-Encoding line, so the server sends
// identity bytes the rewrite can read. Navigator 4.77 offers gzip on every
// request; with it, a compressed sheet would pass through unrewritten.
// Only .css paths are touched, so every other request is forwarded exactly
// as the guest wrote it; a sheet served from another path may arrive
// compressed and is then relayed unchanged (one log line).
std::string css_request_head(const std::string &head, bool &stripped);

// The #3756 escape as the first ResponseStream body transform
// (sheepssl_http.h): it owns a 200 response with exactly one Content-Type
// whose media type is text/css, holds at most kCssBodyMax bytes, rewrites the
// body with css_escape_body() (event detail "escaped=N replaced=N") and sends
// every request head through css_request_head(). One shared stateless instance.
const BodyTransform &css_escape_transform();

} // namespace sheepssl
