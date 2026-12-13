// SheepSSL: the HTML simplifier for classic browsers (#47, M1 slice 2).
//
// Netscape Navigator 4.77 and IE 5 reach modern sites through the bridge but
// cannot use most of what arrives: script-built pages, HTML5 sectioning tags,
// <picture>/srcset-only images, lazy-load placeholders, inline SVG and UTF-8
// text (mojibake). simplify_html() rewrites one HTML document into markup
// those browsers render: it keeps the real content and fixes the markup. It
// runs in the bridge as the html_simplify body transform (sheepssl_simplify.h,
// slice 3) when NS_SHEEPSSL_SIMPLIFY is on.
//
// The parser is a small hand-written tolerant tokenizer following the WHATWG
// HTML tokenizer (HTML Living Standard section 13.2.5) for the states it
// implements, with no tree: every rule is token-local or uses a bounded
// counter, like css_escape_body. libxml2 was rejected (maintainer decision
// on #47, 2026-12-11): macOS ships a pre-HTML5 2.9.13 that re-parents
// unknown HTML5 elements, Linux CI ships another version, and it would be
// one more parser of hostile input in-process. Scripting is treated as
// disabled, so <noscript> content is parsed as markup and kept.
//
// Everything here is pure (no TLS, no I/O, no mutable globals: safe to call
// from one thread per connection) so the offline unit test and its mutants
// cover it.
//
// Rules (each unit-tested in sheepssl_html_test.cpp):
//   1. strip: <script> and <template> with their contents (script data and
//      its escaped/double-escaped states honoured, so "</script" inside a
//      JS string or a <!-- --> block ends or does not end the element exactly
//      as a browser would); <noscript> tags (their contents kept); <link rel=
//      preload|modulepreload|prefetch|preconnect|dns-prefetch|prerender|
//      manifest>; <meta http-equiv=Content-Security-Policy[-Report-Only]>;
//      attributes integrity, crossorigin, nonce, loading, decoding,
//      fetchpriority and every on* handler; custom elements (a '-' in the
//      tag name) unwrap to their children; comments (an exact copy of the
//      banner's marker comment is kept, so output is stable on a second
//      pass); the fallback content of <iframe>, <noembed> and <noframes>
//      (Navigator 4 has no iframe and would render it as live markup), and
//      any <iframe> inside <noscript>. rel/http-equiv/type values are matched
//      with their ASCII character references decoded ("pre&#108;oad"); only
//      references of at most 10 bytes with strict digits count, so the
//      search stays linear. An unclosed <noscript> ends at </body>.
//      <meta http-equiv=refresh> is KEPT: it worked in 2001.
//
//   Stripping is BEST EFFORT, NOT A SANDBOX. It exists so pages render, not to
//   contain the site. Still delivered: javascript: URLs (including entity-
//   obfuscated ones), IE 5 CSS expression() and behavior, Navigator 4 JSSS
//   (<style type="text/javascript">), <object>/<embed>/<applet>, and a meta
//   refresh to a javascript: URL. The same origin delivers all of these when
//   simplification is Off, so this is no worse than Off. <noscript> content,
//   including a meta refresh in it, becomes live by design.
//   2. HTML5 -> HTML 4: header nav main article section aside footer figure
//      figcaption hgroup details dialog search -> div; summary -> div+b;
//      mark -> b; time data bdi output -> span. <picture> emits one <img>
//      from the first <source> whose type or URLs are JPEG/PNG/GIF, else the
//      <img> itself; srcset (and data-srcset) picks the widest classic
//      candidate no wider than opts.max_image_width (else the narrowest),
//      with src as the 1x candidate when srcset has no width descriptors;
//      data-src/data-lazy-src/data-original replace an empty or data: src;
//      an <img> left with no classic or unknown-format URL (SVG, WebP, AVIF,
//      data:, a "/svg/" renderer path) becomes its alt text, unless
//      opts.images_convertible (below) lets it keep a WebP/AVIF candidate;
//      <video>/<audio> become a link to their
//      first source; inline <svg> becomes its <title> text (else its
//      aria-label, else nothing) and <math> is dropped; self-closing "/>"
//      is dropped because every kept tag is re-serialized. A DOCTYPE becomes
//      HTML 4.01 Transitional without a system identifier, which keeps
//      IE 5 (Mac) in the quirks mode period pages expect.
//   5. charset: the output is 7-bit ASCII. U+00A0-U+00FF become HTML 4 named
//      entities (&eacute;; U+00AD is dropped), punctuation and Latin
//      Extended-A get ASCII fallbacks (quotes, dashes, ellipsis, bullet,
//      spaces, arrows, a-with-macron -> a, ...), zero-width characters,
//      combining marks and emoji modifiers are dropped, and any other run of
//      code points becomes one "[?]". Character references already in the
//      page get the same treatment when they name a code point above U+00FF
//      or in 0x80-0x9F (windows-1252, as the WHATWG table says), and &apos;
//      (not HTML 4) becomes &#39;. A bare '&' that does not start a complete
//      "&...;" reference becomes &amp; (so text joined by a dropped tag
//      cannot form a new reference on a second pass). NUL is dropped from
//      text and becomes "[?]" (U+FFFD) in attribute values. <style> content
//      is CSS-escaped with css_escape_body (sheepssl_css.h), because entities
//      mean nothing there. <title>/<textarea> (RCDATA) content is kept with
//      '<' and '>' written as &lt; &gt;, which RCDATA decodes, so even a
//      browser that does not know RCDATA sees no tag in it.
//      out_content_type is "text/html; charset=iso-8859-1" and every
//      <meta charset> / <meta http-equiv=Content-Type> is rewritten to say so.
//      URL-bearing attributes (href, src, action, background, longdesc,
//      usemap, and chosen image candidate URLs; #80) use a separate URL writer
//      that percent-encodes non-ASCII code points (and non-ASCII character
//      references) as UTF-8 %XX bytes across both path and query (matching
//      banner()'s original_url so origin HTTPS servers receive UTF-8 IRIs and
//      a second pass is idempotent), while leaving existing %XX escapes
//      untouched; text and non-URL attributes keep entities/ASCII fallbacks.
//   Banner: right after the first <body> start tag (or, without one, before
//      the first body content, or at the end), a one-line HTML 3.2 bar
//      "Simplified by SheepStation &middot; View original", the link only when
//      opts.original_url is non-empty, after a marker comment. Only
//      opts.banner turns it off (the caller knows whether a body is its own
//      output); nothing in the page can suppress it. A frameset page gets no
//      banner.
//
//   Unknown named references (&alpha;, &foo;) are left as written; an old
//   browser that lacks the name shows the text literally.
//
// Deliberate bounds (each unit-tested):
//   - input at most kHtmlBodyMax bytes and output at most kHtmlOutMax bytes;
//     otherwise false, and the caller relays the original body. The output
//     cap is checked as bytes are written, so the buffer never grows more
//     than a few bytes past it (SimplifyStats::out_peak);
//   - linear time: every scan moves forward (one search per comment end,
//     raw-text end and script end), and at most kHtmlAttrMax attributes per
//     tag are kept, which bounds the duplicate check. A 4 MiB adversarial
//     page (comments, attributes, '<' runs, a huge srcset) is timed in the
//     test;
//   - only UTF-8 or the windows-1252 family (also iso-8859-1, latin1 and
//     us-ascii labels), chosen as: BOM; else the transport label; else a
//     <meta> in the first 1024 bytes; else UTF-8 when the bytes are valid
//     UTF-8, windows-1252 otherwise. A UTF-16 BOM or any other label is
//     refused (false), never guessed;
//   - nested <template>, <svg>/<math> and <video>/<audio> are counted up to
//     kHtmlNestMax; deeper nesting is "a state the tokenizer cannot follow"
//     and returns false. Ordinary elements are not tracked at all, so deep
//     <div> nesting costs nothing;
//   - foreign content (<svg>/<math>) follows only CDATA sections,
//     self-closing tags, the integration points foreignObject/desc/title and
//     the HTML breakout start tags (WHATWG 13.2.6.5), so an unclosed <svg>
//     cannot swallow the page; inside an integration point, HTML <script>,
//     <style>, <title>... switch the tokenizer as in HTML, so their content
//     cannot end the SVG early; everything inside is dropped anyway;
//   - an unclosed <picture> ends after its <img> or at the first tag that is
//     not <source>/<img>;
//   - a reference without ';' is not decoded (its '&' becomes &amp;), and
//     <xmp>/<plaintext> content is encoded like text without reference
//     handling (both browsers show it literally);
//   - an RCDATA or RAWTEXT element still open at EOF is closed in the
//     output, so the banner appended at the end cannot land inside it;
//   - <style> and ASCII style= without & use css_reduce (sheepssl_css.h).
//     <pre> and <textarea> whitespace is kept exactly.
#pragma once
#include <cstddef>
#include <string>

namespace sheepssl {

// Why 4 MiB in: an HTML document must be held whole before its new length is
// known. HTTP Archive puts the median HTML document near 30 KB and long
// Wikipedia articles and big news pages at 1-2 MB uncompressed; 4 MiB covers
// those with headroom while bounding one connection to ~8 MiB (input +
// output). A larger page is relayed unchanged.
constexpr size_t kHtmlBodyMax = 4u << 20;
// Why 4 MiB out: simplification usually shrinks a page (scripts dominate
// modern HTML), but entities grow windows-1252 text up to 8x ("\xE9" ->
// "&eacute;"). The output is capped at the input cap; a page that would grow
// past it is relayed unchanged rather than holding up to 32 MiB.
constexpr size_t kHtmlOutMax = 4u << 20;
// Nesting depth for the few counted contexts (template, svg/math,
// video/audio). Real pages nest these 1-3 deep; 256 only stops hostile input.
constexpr int kHtmlNestMax = 256;
// Navigator 4.77 and IE 5 ran at 640x480-1024x768; 800 px is the widest image
// that fits a period window without horizontal scrolling.
constexpr unsigned kHtmlImageWidthMax = 800;

// Attributes kept per tag; later ones are parsed and dropped. Real tags carry
// well under 50; the cap bounds the duplicate-attribute scan (first wins) at
// kHtmlAttrMax compares per attribute instead of quadratic growth.
constexpr size_t kHtmlAttrMax = 256;

struct SimplifyOptions {
    // The URL the banner's "View original" link points at (the bridge passes
    // original_view_url(), sheepssl_simplify.h); empty omits the link.
    std::string original_url;
    unsigned max_image_width = kHtmlImageWidthMax;
    // Insert the banner. Whether a page was already simplified is known only
    // to the caller (the bridge never re-simplifies its own output);
    // nothing in the page can suppress the banner.
    bool banner = true;
    // The bridge converts WebP and AVIF responses to JPEG/PNG (#47 slice 5,
    // sheepssl_image.h), so an <img> left with no classic or unknown-format
    // candidate keeps a WebP/AVIF one (html_pick_convertible: the img's
    // srcset when it has width descriptors, else its src, else its srcset,
    // else a <picture> <source> typed image/webp or image/avif) instead of
    // becoming its alt text. A classic or unknown candidate still wins
    // whenever one exists, so with this on an image is never worse than
    // with it off. SVG and data: are never kept (no rasteriser). Only the
    // caller knows whether conversion runs: the bridge sets this exactly
    // when it registers the image transform (bridge_transforms).
    bool images_convertible = false;
};

struct SimplifyStats {
    size_t scripts = 0;          // <script>/<template> elements removed
    size_t renamed = 0;          // HTML5 tags rewritten to HTML 4
    size_t images = 0;           // <img>/<picture> whose source changed
    size_t images_to_alt = 0;    // images replaced by their alt text
    size_t entities = 0;         // U+00A0-U+00FF written as named entities
    size_t ascii_fallbacks = 0;  // code points written as an ASCII fallback
    size_t unknown = 0;          // code points written as (part of) "[?]"
    size_t out_peak = 0;         // largest the output buffer grew (also on failure)
};

enum class HtmlCharset { utf8, windows1252, unsupported };

// WHATWG "get an encoding" restricted to the two supported families (the
// same label sets as css_charset_from_label; kept local so this module links
// without the CSS response framing).
HtmlCharset html_charset_from_label(const std::string &label);

// The charset simplify_html decodes body with (see the bounds above); sets
// why ("utf-16-bom", "charset", "meta-charset") when unsupported, and bom
// when a UTF-8 BOM opens the body.
HtmlCharset html_decode_choice(const std::string &body, const std::string &charset_label, bool &bom,
                               std::string &why);

// Image URL format by extension (or an fm=/format= query): 2 classic
// (jpg/jpeg/jpe/jfif/png/gif), 1 unknown (no recognisable extension; may be
// fine), 0 unusable by a 2001 browser (svg, webp, avif, heic, jxl, data:...).
int html_image_rank(const std::string &url);

// The srcset candidate simplify_html would use: the best-ranked one (classic
// over unknown, never rank 0); among those, the widest w-descriptor no wider
// than max_width, else the narrowest; x-descriptors prefer 1x, then the
// smallest. Returns "" when no candidate is usable; rank_out gets its rank.
std::string html_pick_srcset(const std::string &srcset, unsigned max_width, int *rank_out = nullptr);

// A WebP or AVIF URL the bridge's image transform can convert: a .webp or
// .avif extension, or an fm=/format=/f= webp|avif query (html_image_rank's
// own spellings). Never data:. The format is only a hint: the transform
// decides by the response's Content-Type and bytes.
bool html_image_convertible(const std::string &url);

// The srcset candidate to keep when only convertible ones exist (see
// SimplifyOptions::images_convertible): among the candidates for which
// html_image_convertible() holds (with any_format, for a <source> whose type
// already says image/webp or image/avif, also those html_image_rank() does
// not rule out), the widest w-descriptor no wider than max_width, else the
// narrowest, as html_pick_srcset. "" when none.
std::string html_pick_convertible(const std::string &srcset, unsigned max_width, bool any_format = false);

// Simplifies body. Returns true with out and out_content_type set; false with
// why set ("too-large", "output-too-large", "utf-16-bom", "charset",
// "meta-charset", "nesting", "style:<css why>") when the caller must relay the
// original body unchanged. charset_label is the Content-Type charset
// parameter ("" when absent).
bool simplify_html(const std::string &body, const std::string &charset_label, const SimplifyOptions &opts,
                   std::string &out, std::string &out_content_type, std::string &why);
bool simplify_html(const std::string &body, const std::string &charset_label, const SimplifyOptions &opts,
                   std::string &out, std::string &out_content_type, std::string &why, SimplifyStats &stats);

} // namespace sheepssl
