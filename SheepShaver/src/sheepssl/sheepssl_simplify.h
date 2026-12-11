// SheepSSL: the HTML simplifier as a bridge body transform (#47, M1 slice 3).
//
// sheepssl_html.{h,cpp} is the pure rewrite (simplify_html); this file is
// what the bridge needs around it: the NS_SHEEPSSL_SIMPLIFY switch and its
// witness, the per-request "View original" opt-out, the request-side
// Accept-Encoding policy, the ResponseStream transform, and the one function
// that decides which transforms a bridged connection runs. Everything here is
// pure (no TLS, no I/O) so the offline unit test and its mutants cover it.
//
// Deliberate bounds (each unit-tested in sheepssl_simplify_test.cpp):
//   - the transform owns only a 200 response to a non-HEAD request without
//     the opt-out mark, with exactly one Content-Type whose media type is
//     text/html. The stream itself (sheepssl_http.h) still refuses to hold a
//     compressed, ranged, obs-folded or oversized body and relays it as is;
//   - it holds at most kHtmlBodyMax bytes and sends at most kHtmlOutMax
//     (sheepssl_html.h); simplify_html declining (charset, nesting, caps)
//     relays the response exactly as received, with one "skipped" event;
//   - a rewritten response says "Content-Type: text/html; charset=iso-8859-1"
//     and loses ETag, Last-Modified, Content-MD5, Digest, Content-Location
//     and Expires, and its Cache-Control becomes "no-cache" (see
//     kHtmlDropHeaders for why);
//   - Off (the default in this slice) registers nothing: the bridge's bytes
//     are exactly what they were before the simplifier existed, including
//     the opt-out marker, which is then forwarded to the site unstripped.
#pragma once
#include "sheepssl_http.h"

#include <string>
#include <vector>

namespace sheepssl {

// NS_SHEEPSSL_SIMPLIFY: 1/on/true/yes turns the simplifier on. Anything else,
// including unset, "auto" and an unrecognised value, leaves it off: slice 3
// ships it default-off; slice 4 adds the per-Mac pref and flips the default.
bool html_simplify_enabled(const char *env);
// The witness printed once at runtime_start, e.g. "html_simplify=off
// source=default". source is "env" for a recognised value, "env-invalid" for
// one that is not (ignored, so the default holds), "default" when unset.
std::string format_html_simplify_witness(const char *env);

// The "View original" opt-out. The banner's link is the page's own URL with
// this query component appended as the LAST one ("?" + marker, or "&" +
// marker when a query exists). The HTML transform's request hook removes it
// again before the head goes upstream, so the site never sees it, and marks
// the request; a marked request's response is relayed unsimplified.
//
// Why a trailing query component: it is the one place a 2001 browser carries
// a per-URL mark through a plain link on every site (no cookies, no Referer
// dependence, no second host name the bridge would have to certify), and
// removing exactly the suffix we appended restores the target byte for byte,
// whatever the rest of the query holds (empty values, repeated '&', the
// marker text elsewhere). It cannot redirect anywhere: the link is built
// from the bridge-verified upstream origin (Request::url) and the mark only
// selects "do not rewrite" for that same URL.
constexpr const char kOriginalMarker[] = "sheepstation-original=1";
// The flag the request hook sets on a marked request (Request::flags).
constexpr const char kOriginalFlag[] = "original";

// url + "?"/"&" + kOriginalMarker; "" for an empty url. A fragment is never
// part of Request::url (browsers do not send one), so none is handled.
std::string original_view_url(const std::string &url);
// Removes a trailing "?marker" or "&marker" from a request-target's query.
// Returns true (target changed) only for that exact suffix; the marker
// anywhere else is the site's own text and is left alone.
bool strip_original_marker(std::string &target);

// The request side when the simplifier is on: the request-target loses a
// trailing opt-out marker (original=true), and every Accept-Encoding line is
// dropped (ae_stripped=true), so HTML arrives in identity encoding. The rest
// of the head is forwarded byte for byte. Unlike css_request_head this
// touches every request, not only .css paths: an HTML page's path says
// nothing about its type. A server that compresses anyway is still relayed
// unchanged by the stream's "compressed" skip.
std::string html_request_head(const std::string &head, bool &original, bool &ae_stripped);

// Response headers a simplified page must not carry.
//   ETag, Last-Modified: validators of the ORIGINAL bytes. A browser holding
//     the simplified copy would revalidate with them and get 304 Not Modified
//     after the user switches the simplifier off, keeping the simplified page
//     on screen; without validators it must refetch.
//   Content-MD5, Digest: checksums of the original bytes; wrong now.
//   Content-Location: names the representation (the original); a cache may
//     key the rewritten body under it.
//   Expires: an explicit freshness date for the original; with Cache-Control
//     no-cache below (an HTTP/1.1 field Navigator 4 / IE 5 may ignore), an
//     HTTP/1.0-minded cache could still serve the simplified copy until then.
// Cache-Control is replaced by "no-cache" (not "no-store"): the copy must be
// revalidated, i.e. refetched since it has no validators, before reuse, but
// it may still be kept for Back/Forward and for a POST result page, which
// "no-store" would turn into "Data Missing" in these browsers.
extern const char *const kHtmlDropHeaders[6];
constexpr const char kHtmlCacheControl[] = "no-cache";

// The simplifier as a ResponseStream body transform, named "html_simplify".
// Event detail: "scripts= renamed= images= images_to_alt= entities=
// fallbacks= unknown= link=0|1". One shared stateless instance.
const BodyTransform &html_simplify_transform();

// The transforms one bridged connection runs, in priority order: the CSS
// escape first (when css_on), then the simplifier (when html_on). The two
// switches are independent; the bridge bypasses the stream entirely when the
// result is empty, so both off is exactly the pre-#3756 relay.
std::vector<const BodyTransform *> bridge_transforms(bool css_on, bool html_on);

} // namespace sheepssl
