// SheepSSL: the HTML simplifier as a bridge body transform (#47, M1 slice 3).
//
// sheepssl_html.{h,cpp} is the pure rewrite (simplify_html); this file is
// what the bridge needs around it: the switch (the `sheepssl_simplify` pref,
// NS_SHEEPSSL_SIMPLIFY, the product default) and its witness, the
// per-request "View original" opt-out, the request-side Accept-Encoding
// policy, the ResponseStream transform, and the one function that decides
// which transforms a bridged connection runs. Everything here is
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
//     and "Expires: <1970>", loses ETag, Last-Modified, Content-MD5, Digest
//     and Content-Location, and keeps every Cache-Control directive the site
//     sent with no-cache added (see kHtmlDropHeaders and
//     simplified_cache_control for why);
//   - the simplifier is NOT a safety filter. Any site can link to its own
//     pages with the View original marker (below) and so be relayed
//     unsimplified, scripts included; and simplify_html strips best effort
//     (sheepssl_html.h). Nothing may rely on it to remove scripts or other
//     content for protection;
//   - Off (`sheepssl_simplify off` or NS_SHEEPSSL_SIMPLIFY=0; Automatic is
//     on since slice 4) registers nothing: the bridge's bytes
//     are exactly what they were before the simplifier existed, including
//     the opt-out marker, which is then forwarded to the site unstripped.
#pragma once
#include "sheepssl_http.h"

#include <string>
#include <vector>

namespace sheepssl {

// Whether the bridge runs the simplifier, and why (#47 slice 4). Inputs are
// resolved in the order decide_switch() uses for SheepSSL itself
// (sheepssl_policy.h):
//   env: NS_SHEEPSSL_SIMPLIFY. A valid on/off wins; "auto" means the product
//     default and ignores the pref (so a diagnostic can force the default).
//   pref: the per-Mac `sheepssl_simplify` string pref (on/off/auto; unset is
//     auto). Like `sheepssl` it has NO registered default (prefs_items.cpp),
//     so a saved prefs file records on/off only when someone chose it.
//   product_default: SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON (sheepssl.h).
// Spellings are parse_choice()'s. An unrecognised value in either input is
// ignored as if unset and flagged (env_refused / pref_refused).
// The decision matters only while the bridge itself is on: with SheepSSL off
// nothing is bridged and no html_simplify witness is printed.
struct SimplifyDecision {
    bool on = false;
    // Which input decided: "env" (on/off), "pref" (on/off), "default(auto)"
    // (NS_SHEEPSSL_SIMPLIFY=auto forced the default, whatever the pref
    // says), or "default" (nothing chosen: unset, or the pref says auto).
    std::string source = "default";
    bool env_refused = false;
    bool pref_refused = false;
};
SimplifyDecision decide_html_simplify(const char *pref, const char *env, bool product_default);
// The witness printed once at runtime_start, e.g. "html_simplify=on
// source=default", with " env=refused" / " pref=refused" appended when an
// input held a value that is none of the accepted spellings.
std::string format_html_simplify_witness(const SimplifyDecision &d);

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
//
// The marker is SITE-CONTROLLABLE: a page can link to itself (or the site can
// redirect) with "?sheepstation-original=1" and get its original bytes to the
// guest. That is acceptable only because the simplifier exists so pages
// render, never as protection: see the bounds at the top of this file.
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
extern const char *const kHtmlDropHeaders[5];
// Expires is SET to this past date (replacing the original's): an explicit
// freshness date of the original would let an HTTP/1.0-minded cache, which
// Navigator 4 is, serve the simplified copy until then, and a past date makes
// it stale at once even where Cache-Control (HTTP/1.1) is ignored.
constexpr const char kHtmlExpires[] = "Thu, 01 Jan 1970 00:00:00 GMT";

// The Cache-Control of a simplified page, from the response head as
// received: every directive the site sent is kept (the first of each name;
// so no-store and private on a bank or webmail page still reach the browser
// and keep decrypted pages out of its disk cache), no-cache is added when
// absent (the copy must be refetched before reuse: it has no validators), and
// no-store is added when a Pragma line asked for it. "no-cache" alone, not
// "no-store", is added on purpose: the hope is that Back/Forward and POST
// result pages keep working, which "no-store" may turn into "Data Missing".
// That benefit is UNMEASURED: IE over HTTPS historically treats no-cache
// like no-store anyway.
std::string simplified_cache_control(const std::string &received_head);

// The simplifier as a ResponseStream body transform, named "html_simplify".
// Event detail: "scripts= renamed= images= images_to_alt= entities=
// fallbacks= unknown= link=0|1". One shared stateless instance.
const BodyTransform &html_simplify_transform();

// The transforms one bridged connection runs, in priority order: the CSS
// escape (css_on) with reduction when both switches are on, then the
// HTML simplifier (html_on), then the
// WebP/AVIF converter (when html_on and images_convertible(); see
// sheepssl_image.h). The two switches are independent; the bridge bypasses
// the stream entirely when the result is empty, so both off is exactly the
// pre-#3756 relay.
std::vector<const BodyTransform *> bridge_transforms(bool css_on, bool html_on);

} // namespace sheepssl
