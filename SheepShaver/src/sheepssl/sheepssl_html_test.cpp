// Offline unit test for the SheepSSL HTML simplifier (#47, M1 slice 2):
// sheepssl_html.cpp's rules, charset choice, caps, banner, the fixture corpus
// under fixtures/html/, idempotence and a mutation/truncation fuzz loop. No
// TLS library, no network.
//
// Built and run by sheepssl-unit-test.sh (make -C SheepShaver
// sheepssl-unit-test) with the fixture directory as argv[1]; the script also
// builds it against deliberately broken copies of sheepssl_html.cpp and
// requires each of those to FAIL.
#include "sheepssl_html.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace sheepssl;

static int g_fail = 0;
static const char *g_ctx = "";
#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            fprintf(stderr, "FAIL %s:%d [%s]: %s\n", __FILE__, __LINE__, g_ctx, #cond);   \
            ++g_fail;                                                                     \
        }                                                                                 \
    } while (0)

static const char kBannerStart[] = "<!-- sheepstation-simplified -->";
static const char kBannerEnd[] = "</table>\n";

static bool has(const std::string &s, const std::string &needle) { return s.find(needle) != std::string::npos; }

static size_t count(const std::string &s, const std::string &needle)
{
    size_t n = 0;
    for (size_t p = s.find(needle); p != std::string::npos; p = s.find(needle, p + 1)) ++n;
    return n;
}

static std::string lower(std::string s)
{
    for (auto &c : s)
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    return s;
}

static std::string simp(const std::string &body, const std::string &label = "", bool *ok = nullptr,
                        std::string *why = nullptr, const std::string &url = "", SimplifyStats *stats = nullptr,
                        std::string *ct = nullptr, bool banner = true)
{
    SimplifyOptions o;
    o.original_url = url;
    o.banner = banner;
    std::string out, type, w;
    SimplifyStats st;
    const bool r = simplify_html(body, label, o, out, type, w, st);
    if (ok) *ok = r;
    if (why) *why = w;
    if (stats) *stats = st;
    if (ct) *ct = type;
    return r ? out : std::string("<<NOT SIMPLIFIED: ") + w + ">>";
}

// The output without the banner (exactly one expected), for exact comparisons.
static std::string nb(const std::string &body, const std::string &label = "")
{
    std::string o = simp(body, label);
    const size_t a = o.find(kBannerStart);
    if (a == std::string::npos) return o + "<<NO BANNER>>";
    const size_t b = o.find(kBannerEnd, a);
    if (b == std::string::npos) return o + "<<BROKEN BANNER>>";
    o.erase(a, b + sizeof kBannerEnd - 1 - a);
    return o;
}

static bool pure_ascii(const std::string &s)
{
    for (unsigned char c : s)
        if (c >= 0x80 || c == 0) return false;
    return true;
}

// ---- an independent reader of the output's tags (test side)

struct OutTag {
    std::string name; // lowercase, "/x" for end tags
    std::string text; // the whole tag
};

static std::vector<OutTag> tags_of(const std::string &s)
{
    std::vector<OutTag> v;
    for (size_t p = s.find('<'); p != std::string::npos; p = s.find('<', p + 1)) {
        size_t q = p + 1;
        bool end = false;
        if (q < s.size() && s[q] == '/') { end = true; ++q; }
        const size_t ns = q;
        while (q < s.size() && (isalnum(static_cast<unsigned char>(s[q])) || s[q] == '-' || s[q] == ':')) ++q;
        if (q == ns) continue;
        const size_t e = s.find('>', q);
        OutTag t;
        t.name = (end ? "/" : "") + lower(s.substr(ns, q - ns));
        t.text = s.substr(p, (e == std::string::npos ? s.size() : e + 1) - p);
        v.push_back(t);
    }
    return v;
}

static std::string attr_of(const std::string &tag, const char *name)
{
    const std::string key = std::string(" ") + name + "=\"";
    const size_t p = tag.find(key);
    if (p == std::string::npos) return "<none>";
    const size_t e = tag.find('"', p + key.size());
    return tag.substr(p + key.size(), e - p - key.size());
}

static bool classic_or_unknown(const std::string &url)
{
    std::string u = lower(url.substr(0, url.find_first_of("?#")));
    if (u.empty() || u.compare(0, 5, "data:") == 0) return false;
    for (const char *bad : {".webp", ".avif", ".svg", ".heic"})
        if (u.size() >= strlen(bad) && u.compare(u.size() - strlen(bad), strlen(bad), bad) == 0) return false;
    return !has(lower(url), "fm=webp");
}

// The invariants every simplified page must satisfy.
static void check_invariants(const std::string &out)
{
    CHECK(pure_ascii(out));
    CHECK(count(out, "Simplified by SheepStation") == 1);
    CHECK(count(out, kBannerStart) == 1);
    CHECK(count(out, "<!--") == 1); // only the marker: comments are dropped
    CHECK(!has(out, "/>"));
    static const char *const kGone[] = {"script", "template", "noscript", "header", "nav", "main", "article",
                                        "section", "aside", "footer", "figure", "figcaption", "hgroup",
                                        "details", "summary", "mark", "time", "picture", "source", "svg",
                                        "math", "video", "audio", nullptr};
    for (const OutTag &t : tags_of(out)) {
        const std::string n = t.name[0] == '/' ? t.name.substr(1) : t.name;
        for (const char *const *g = kGone; *g; ++g)
            if (n == *g) { fprintf(stderr, "  tag left: %s\n", t.text.c_str()); CHECK(n != *g); }
        CHECK(n.find('-') == std::string::npos); // custom elements unwrapped
        const std::string lt = lower(t.text);
        for (const char *a : {" integrity", " crossorigin", " nonce", " loading=", " decoding=", " fetchpriority",
                              " srcset", " data-src", " onload", " onclick", " onsubmit", " onmouseover"})
            if (has(lt, a)) { fprintf(stderr, "  attr left: %s\n", t.text.c_str()); CHECK(!has(lt, a)); }
        if (n == "img" && t.name[0] != '/') {
            const std::string src = attr_of(t.text, "src");
            if (!classic_or_unknown(src)) fprintf(stderr, "  bad img: %s\n", t.text.c_str());
            CHECK(classic_or_unknown(src));
        }
        if (n == "link") {
            for (const char *r : {"preload", "prefetch", "preconnect", "manifest"}) CHECK(!has(lt, r));
        }
        if (n == "meta") CHECK(!has(lt, "content-security-policy"));
    }
}

static std::string read_file(const std::string &p)
{
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// ---------------------------------------------------------------- tests

static void test_charset()
{
    g_ctx = "charset";
    CHECK(html_charset_from_label("UTF-8") == HtmlCharset::utf8);
    CHECK(html_charset_from_label(" utf8 ") == HtmlCharset::utf8);
    CHECK(html_charset_from_label("ISO-8859-1") == HtmlCharset::windows1252);
    CHECK(html_charset_from_label("us-ascii") == HtmlCharset::windows1252);
    CHECK(html_charset_from_label("latin1") == HtmlCharset::windows1252);
    CHECK(html_charset_from_label("shift_jis") == HtmlCharset::unsupported);
    CHECK(html_charset_from_label("utf-16") == HtmlCharset::unsupported);

    bool bom;
    std::string why;
    CHECK(html_decode_choice("\xEF\xBB\xBFx", "", bom, why) == HtmlCharset::utf8 && bom);
    why.clear();
    CHECK(html_decode_choice("\xFF\xFEx\0", "utf-8", bom, why) == HtmlCharset::unsupported && why == "utf-16-bom");
    why.clear();
    CHECK(html_decode_choice("<meta charset=utf-8>\xE9", "windows-1252", bom, why) == HtmlCharset::windows1252);
    CHECK(html_decode_choice("<meta charset=\"windows-1252\">ok", "", bom, why) == HtmlCharset::windows1252);
    CHECK(html_decode_choice("<META HTTP-EQUIV=\"Content-Type\" CONTENT=\"text/html; charset=ISO-8859-1\">", "", bom,
                             why) == HtmlCharset::windows1252);
    CHECK(html_decode_choice("<meta charset=utf-16>x", "", bom, why) == HtmlCharset::utf8);
    CHECK(html_decode_choice("<!-- <meta charset=shift_jis> --><p>x", "", bom, why) == HtmlCharset::utf8);
    why.clear();
    CHECK(html_decode_choice("<meta charset=shift_jis>x", "", bom, why) == HtmlCharset::unsupported &&
          why == "meta-charset");
    CHECK(html_decode_choice("caf\xC3\xA9", "", bom, why) == HtmlCharset::utf8);       // valid UTF-8: sniffed
    CHECK(html_decode_choice("caf\xE9", "", bom, why) == HtmlCharset::windows1252);     // invalid: legacy
    CHECK(html_decode_choice("caf\xEF\xBF\xBD", "", bom, why) == HtmlCharset::utf8);   // a literal U+FFFD is valid

    bool ok;
    simp("<p>x", "shift_jis", &ok, &why);
    CHECK(!ok && why == "charset");
    simp("\xFE\xFF\0<\0p", "", &ok, &why);
    CHECK(!ok && why == "utf-16-bom");
    std::string ct;
    simp("<p>x", "", &ok, &why, "", nullptr, &ct);
    CHECK(ok && ct == "text/html; charset=iso-8859-1");

    CHECK(nb("<p>caf\xE9", "windows-1252") == "<p>caf&eacute;");
    CHECK(nb("<p>caf\xE9", "utf-8") == "<p>caf[?]");               // declared UTF-8: invalid -> U+FFFD
    CHECK(nb("<p>\x93q\x94 \x80 \x96 \x85", "windows-1252") == "<p>\"q\" EUR - ...");
    CHECK(nb("<p>caf\xC3\xA9 \xC2\xA0", "") == "<p>caf&eacute; &nbsp;");
    CHECK(nb("\xEF\xBB\xBF<p>hi") == "<p>hi"); // BOM dropped
    CHECK(nb("\xEF\xBB\xBF<p>caf\xC3\xA9", "windows-1252") == "<p>caf&eacute;"); // the BOM beats the label
    CHECK(nb("<p>a\xC2\xAD" "b\xC2\x85") == "<p>ab"); // soft hyphen and C1 control dropped
}

static void test_chars()
{
    g_ctx = "chars";
    CHECK(nb("<p>\xE2\x80\x9Cq\xE2\x80\x9D \xE2\x80\x98s\xE2\x80\x99") == "<p>\"q\" 's'");
    CHECK(nb("<p>a\xE2\x80\x94" "b\xE2\x80\x93" "c\xE2\x80\xA6") == "<p>a--b-c...");
    CHECK(nb("<p>\xE2\x80\xA2 x\xE2\x80\x89y\xE2\x80\x8Bz") == "<p>* x yz");
    CHECK(nb("<p>Dvo\xC5\x99\xC3\xA1k \xC5\x81\xC5\x93") == "<p>Dvor&aacute;k Loe");
    CHECK(nb("<p>\xE2\x86\x90 \xE2\x86\x92") == "<p>&lt;- -&gt;");
    // a run of unmappable code points is one [?]; zero-width joiners and
    // emoji modifiers do not split a run
    CHECK(nb("<p>\xE7\x95\x91\xE3\x81\xAE \xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x8C\xBE \xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD!") ==
          "<p>[?] [?] [?]!");
    // references already in the page
    CHECK(nb("<p>it&rsquo;s &ldquo;x&rdquo; &mdash; &hellip;") == "<p>it's \"x\" -- ...");
    CHECK(nb("<p>&#8220;y&#8221; &#x2019; &#151; &#128512; &#0;") == "<p>\"y\" ' -- [?] [?]");
    CHECK(nb("<p>&apos;a&apos;") == "<p>&#39;a&#39;");
    CHECK(nb("<p>&copy; &eacute; &#233; &#xE9; &#60; &foo;") == "<p>&copy; &eacute; &eacute; &eacute; &#60; &foo;");
    CHECK(nb("<p>AT&T &amp; a&b=1 &#82 &") == "<p>AT&amp;T &amp; a&amp;b=1 &amp;#82 &amp;");
    CHECK(nb("<p>cafe&#769;") == "<p>cafe");
    // #47 slice 4: Latin-1 characters MacRoman has no glyph for (Python's
    // mac_roman codec, the Mac OS 8.5+ table) are ASCII, never an entity the
    // browser would draw as '?'. Every spelling (UTF-8, windows-1252 byte,
    // numeric and named reference) takes the one path.
    {
        // code point -> expected text; every other U+00A1-U+00FF (not U+00AD)
        // must stay a named entity
        static const struct { uint32_t cp; const char *ascii; } kNoGlyph[] = {
            {0xA4, "(currency)"}, {0xA6, "|"},  {0xB2, "^2"}, {0xB3, "^3"}, {0xB9, "^1"},
            {0xBC, "1/4"},        {0xBD, "1/2"}, {0xBE, "3/4"}, {0xD0, "D"},  {0xD7, "x"},
            {0xDD, "Y"},          {0xDE, "Th"},  {0xF0, "d"},   {0xFD, "y"},  {0xFE, "th"}};
        for (uint32_t cp = 0xA0; cp <= 0xFF; ++cp) {
            if (cp == 0xAD) continue;
            const std::string ref = "<p>[&#" + std::to_string(cp) + ";]";
            std::string want;
            for (const auto &e : kNoGlyph)
                if (e.cp == cp) want = std::string("<p>[") + e.ascii + "]";
            const std::string got = nb(ref);
            if (want.empty()) {
                CHECK(got.compare(0, 5, "<p>[&") == 0 && got.back() == ']' && got[got.size() - 2] == ';');
            } else {
                CHECK(got == want);
                const std::string b(1, char(cp)); // windows-1252 byte
                CHECK(nb("<p>[" + b + "]", "windows-1252") == want);
            }
        }
    }
    CHECK(nb("<p>\xC2\xBD \xC2\xB2 \xC3\x97 \xC3\xBE") == "<p>1/2 ^2 x th");
    CHECK(nb("<p>&frac12; &sup2; &times; &thorn; &THORN; &ETH; &eth; &Yacute; &brvbar; &curren;") ==
          "<p>1/2 ^2 x th Th D d Y | (currency)");
    // A fraction after a digit gets a space; elsewhere it does not.
    CHECK(nb("<p>3\xC2\xBD cups, 2&frac14;, 1&#190;, x\xC2\xBD, (\xC2\xBD)") ==
          "<p>3 1/2 cups, 2 1/4, 1 3/4, x1/2, (1/2)");
    CHECK(nb("<p>m\xC2\xB2") == "<p>m^2");
    CHECK(nb("<p title=\"\xC2\xBD price\">x") == "<p title=\"1/2 price\">x");
    // Glyphs MacRoman has keep their entity (named refs stay as written).
    CHECK(nb("<p>\xC2\xAC \xC2\xB0 &not; &deg; &frac13;") == "<p>&not; &deg; &not; &deg; &frac13;");
    {
        SimplifyStats st;
        simp("<p>\xC2\xBD\xC3\xA9", "", nullptr, nullptr, "", &st);
        CHECK(st.ascii_fallbacks == 1 && st.entities == 1);
    }
    // attribute values: same encoding, quotes and angle brackets escaped
    CHECK(nb("<p title='\"\xC3\xA9<\xE2\x80\x99'>x") == "<p title=\"&quot;&eacute;&lt;'\">x");
    CHECK(nb("<a href=\"/a?b=1&c=2&amp;d=3\">x</a>") == "<a href=\"/a?b=1&amp;c=2&amp;d=3\">x</a>");
    CHECK(nb(std::string("<p>a\0b", 6)) == "<p>ab"); // NUL dropped in text
    static const char kNulCsp[] = "<meta http-equiv=\"Content-Se\0curity-Policy\" content=x>";
    CHECK(nb(std::string(kNulCsp, sizeof kNulCsp - 1)) ==
          "<meta http-equiv=\"Content-Se[?]curity-Policy\" content=\"x\">"); // U+FFFD in a value
}

// #80: URL-bearing attributes percent-encode non-ASCII as UTF-8 bytes (both
// path and query) and preserve %XX, leaving text and non-URL attributes alone.
static void test_url_attrs()
{
    g_ctx = "url-attrs";
    // Positive controls across all URL-bearing attributes: href, src, action,
    // background, longdesc, usemap, and image candidate URLs.
    CHECK(nb("<a href=\"/caf\xC3\xA9/\xC2\xBD?q=\xE2\x82\xAC&x=1&amp;y=\xE6\x97\xA5#s-\xF0\x9F\x98\x80\">x</a>") ==
          "<a href=\"/caf%C3%A9/%C2%BD?q=%E2%82%AC&amp;x=1&amp;y=%E6%97%A5#s-%F0%9F%98%80\">x</a>");
    CHECK(nb("<form action=\"/rechercher/\xC3\xA9?q=\xC2\xBD\"><input type=image src=\"/btn/\xC3\xBC.png\"></form>") ==
          "<form action=\"/rechercher/%C3%A9?q=%C2%BD\"><input type=\"image\" src=\"/btn/%C3%BC.png\"></form>");
    CHECK(nb("<body background=\"/bg/\xC3\xA9.png\">ok</body>") ==
          "<body background=\"/bg/%C3%A9.png\">ok</body>");
    CHECK(nb("<img src=\"/\xC2\xBD.png\" alt=\"\xC2\xBD price\" longdesc=\"/\xC3\xA9.html\" usemap=\"#m-\xC3\xB1\">") ==
          "<img src=\"/%C2%BD.png\" alt=\"1/2 price\" longdesc=\"/%C3%A9.html\" usemap=\"#m-%C3%B1\">");
    CHECK(nb("<iframe src=\"/f/\xC3\xA9.html\" longdesc=\"/d/\xC3\xA8.html\">fallback</iframe>") ==
          "<iframe src=\"/f/%C3%A9.html\" longdesc=\"/d/%C3%A8.html\"></iframe>");
    // Image candidate URLs (srcset, data-src, <picture>/<source>, <video>/<audio>)
    CHECK(nb("<img src=x.jpg srcset=\"/\xC3\xA9-400.jpg 400w, /\xC3\xA9-1600.jpg 1600w\" alt=P>") ==
          "<img src=\"/%C3%A9-400.jpg\" alt=\"P\">");
    CHECK(nb("<img src=\"\" data-src=\"/lazy/\xC2\xBD.png\">") == "<img src=\"/lazy/%C2%BD.png\">");
    CHECK(nb("<picture><source type=\"image/png\" srcset=\"/pic/\xC3\xA9.png 400w\"><img src=\"/fb.jpg\"></picture>") ==
          "<img src=\"/pic/%C3%A9.png\">");
    CHECK(nb("<video src=\"/vid/\xC3\xA9.mp4\">no</video><audio src=\"/aud/\xC2\xBD.mp3\">no</audio>") ==
          "<a href=\"/vid/%C3%A9.mp4\">[Video]</a><a href=\"/aud/%C2%BD.mp3\">[Audio]</a>");
    // windows-1252 source bytes in path and query also become UTF-8 %XX.
    CHECK(nb("<a href=\"/caf\xE9/\xBD?q=\x80\" title=\"\xBD \x80\">caf\xE9 \xBD</a>", "windows-1252") ==
          "<a href=\"/caf%C3%A9/%C2%BD?q=%E2%82%AC\" title=\"1/2 EUR\">caf&eacute; 1/2</a>");
    // Non-ASCII character references inside URL attributes also become UTF-8 %XX.
    CHECK(nb("<a href=\"/caf&eacute;/&#189;/&frac12;/&#x20AC;/&#128512;\">x</a>") ==
          "<a href=\"/caf%C3%A9/%C2%BD/%C2%BD/%E2%82%AC/%F0%9F%98%80\">x</a>");
    // Already-encoded %XX is preserved untouched (not double-encoded).
    CHECK(nb("<a href=\"/caf%C3%A9/\xC3\xA9%20%2f?a=1&b=2\">x</a>") ==
          "<a href=\"/caf%C3%A9/%C3%A9%20%2f?a=1&amp;b=2\">x</a>");
    // Negative controls: text and non-URL attributes keep entity/ASCII fallbacks;
    // URL encoding does not increment entity/fallback/unknown stats.
    {
        SimplifyStats st;
        const std::string out = simp("<a href=\"/\xC3\xA9/\xC2\xBD/\xE6\x97\xA5\" title=\"\xC2\xBD\" data-x=\"\xC3\xA9\">\xC2\xBD</a>",
                                     "", nullptr, nullptr, "", &st);
        CHECK(has(out, "href=\"/%C3%A9/%C2%BD/%E6%97%A5\""));
        CHECK(has(out, "title=\"1/2\""));
        CHECK(has(out, "data-x=\"&eacute;\""));
        CHECK(has(out, ">1/2</a>"));
        CHECK(st.entities == 1 && st.ascii_fallbacks == 2 && st.unknown == 0);
    }
    // Idempotent double-simplification: simplify(simplify(doc)) == simplify(doc).
    const struct { const char *html; const char *cs; } idemp[] = {
        {"<body background=\"/bg/\xC3\xA9.png\"><a href=\"/caf\xC3\xA9/\xC2\xBD?q=\xE2\x82\xAC&a=1&amp;b=2\" title=\"\xC2\xBD\">\xC3\xA9 \xC2\xBD \xE6\x97\xA5</a>"
         "<form action=\"/\xC3\xBC?x=\xC2\xBD\"><img src=\"/\xC3\xA9.jpg\" longdesc=\"/\xC2\xBD.html\" usemap=\"#u-\xC3\xA9\" alt=\"\xC2\xBD\"></form></body>",
         "utf-8"},
        {"<a href=\"/caf\xE9/\xBD?q=\x80&k=%20%C3%A9\" title=\"\xE9 \xBD\">x</a>", "windows-1252"},
        {"<picture><source srcset=\"/\xC3\xA9-400.png 400w\"><img src=\"/a.jpg\"></picture>"
         "<video src=\"/v-\xC3\xA9.mp4\">no</video>", "utf-8"},
    };
    for (const auto &c : idemp) {
        const std::string once = simp(c.html, c.cs, nullptr, nullptr, "http://o/p?k=\xC3\xA9");
        const std::string twice = simp(once, "iso-8859-1", nullptr, nullptr, "http://o/p?k=\xC3\xA9", nullptr, nullptr, false);
        CHECK(twice == once);
    }
    // Output cap holds per byte inside URL percent-encoding too (windows-1252 0x80 -> 9x %E2%82%AC).
    {
        bool ok = true;
        std::string why;
        SimplifyStats st;
        simp("<a href='" + std::string(kHtmlOutMax / 9 + 1024, '\x80') + "'>x</a>", "windows-1252",
             &ok, &why, "", &st);
        CHECK(!ok && why == "output-too-large" && st.out_peak <= kHtmlOutMax + 64);
    }
}

static void test_strip()
{
    g_ctx = "strip";
    CHECK(nb("<p>a<script>x()</script>b") == "<p>ab");
    CHECK(nb("<p>a<SCRIPT type=module>if (a<b) x()</SCRIPT >b") == "<p>ab");
    CHECK(nb("<p>a<script>var s='</scripty>'; t='</script-x>';</script>b") == "<p>ab");
    // escaped and double-escaped script data (WHATWG 13.2.5.20-13.2.5.31)
    CHECK(nb("<p>a<script><!-- <script> x </script> y --></script>b") == "<p>ab");
    CHECK(nb("<p>a<script><!-- x </script>b") == "<p>ab"); // escaped: an end tag still ends it
    CHECK(nb("<p>a<script><!--></script>b") == "<p>ab");
    CHECK(nb("<p>a<script>never closed") == "<p>a");
    CHECK(nb("<p>a<template><p>T</p><template>u</template><script>v</script></template>b") == "<p>ab");
    CHECK(nb("<p>a<noscript><b>n</b></noscript>b") == "<p>a<b>n</b>b");
    CHECK(nb("<head><link rel=preload href=a><link rel=\"stylesheet\" href=b>"
             "<link rel=\"Prefetch\" href=c><link rel=\"icon preconnect\" href=d><link rel=modulepreload href=e>"
             "<link rel=manifest href=f><link rel=dns-prefetch href=g><link rel=preloaded href=h></head>") ==
          "<head><link rel=\"stylesheet\" href=\"b\"><link rel=\"preloaded\" href=\"h\"></head>");
    CHECK(nb("<head><meta http-equiv=\"Content-Security-Policy\" content=\"x\">"
             "<meta http-equiv=content-security-policy-report-only content=y>"
             "<meta http-equiv=\"refresh\" content=\"5; url=/next\"><meta name=x content=y></head>") ==
          "<head><meta http-equiv=\"refresh\" content=\"5; url=/next\"><meta name=\"x\" content=\"y\"></head>");
    CHECK(nb("<p onclick=\"x()\" ONLOAD=y integrity=a crossorigin nonce=n loading=lazy decoding=async "
             "fetchpriority=high open id=k>x") == "<p open id=\"k\">x");
    CHECK(nb("<p>a<my-widget x=1>in<b>b</b></my-widget>c") == "<p>ain<b>b</b>c");
    CHECK(nb("<p>a<!-- c -->b<!---->c<!-->d<!--->e<!-- x --!>f") == "<p>abcdef");
    CHECK(nb("<p>a<!-- unterminated") == "<p>a");
    // CDATA outside foreign content is a bogus comment ending at the first '>'
    CHECK(nb("<p>a<?php x ?>b<![CDATA[c]]>d</ 3>e</>f") == "<p>abdef");
}

static void test_html5()
{
    g_ctx = "html5";
    CHECK(nb("<header class=h><nav>n</nav></header><main><article><section>s</section><aside>a</aside>"
             "</article></main><footer>f</footer>") ==
          "<div class=\"h\"><div>n</div></div><div><div><div>s</div><div>a</div></div></div><div>f</div>");
    CHECK(nb("<figure><figcaption>c</figcaption></figure><hgroup>h</hgroup><dialog>d</dialog><search>q</search>") ==
          "<div><div>c</div></div><div>h</div><div>d</div><div>q</div>");
    CHECK(nb("<details open><summary>S</summary>body</details>") == "<div open><div><b>S</b></div>body</div>");
    CHECK(nb("<p><mark>m</mark> <time datetime=x>t</time> <data value=1>d</data>") ==
          "<p><b>m</b> <span datetime=\"x\">t</span> <span value=\"1\">d</span>");
    CHECK(nb("<p>a<br/>b<br />c<hr/><img src=a.png/>") == "<p>a<br>b<br>c<hr><img src=\"a.png/\">");
    CHECK(nb("<!DOCTYPE html><p>x") ==
          "<!DOCTYPE HTML PUBLIC \"-//W3C//DTD HTML 4.01 Transitional//EN\"><p>x");
}

static void test_images()
{
    g_ctx = "images";
    CHECK(html_image_rank("/a/b.JPG") == 2);
    CHECK(html_image_rank("/a/b.png?x=1") == 2);
    CHECK(html_image_rank("/a/b.gif#f") == 2);
    CHECK(html_image_rank("/a/b.webp") == 0);
    CHECK(html_image_rank("/a/b.svg") == 0);
    CHECK(html_image_rank("/a/b.avif") == 0);
    CHECK(html_image_rank("data:image/png;base64,AAAA") == 0);
    CHECK(html_image_rank("/img?id=1&fm=webp") == 0);
    CHECK(html_image_rank("/img?id=1&format=jpg") == 2);
    CHECK(html_image_rank("/img/1234") == 1);
    CHECK(html_image_rank("/v1.2/photo") == 1);
    CHECK(html_image_rank("") == 0);

    int r = -1;
    CHECK(html_pick_srcset("a-320.jpg 320w, a-640.jpg 640w, a-1280.jpg 1280w", 800, &r) == "a-640.jpg" && r == 2);
    CHECK(html_pick_srcset("a-1200.jpg 1200w, a-2400.jpg 2400w", 800) == "a-1200.jpg");
    CHECK(html_pick_srcset("a.jpg 1x, a2.jpg 2x", 800) == "a.jpg");
    CHECK(html_pick_srcset("a2.jpg 2x, a15.jpg 1.5x", 800) == "a15.jpg");
    CHECK(html_pick_srcset("a.webp 400w, b.avif 800w", 800, &r).empty() && r == 0);
    CHECK(html_pick_srcset("a.webp 400w, b 500w, c.png 900w", 800) == "c.png"); // classic beats unknown
    CHECK(html_pick_srcset("x.jpg", 800) == "x.jpg");
    CHECK(html_pick_srcset("x.jpg, y.png 2x", 800) == "x.jpg");
    CHECK(html_pick_srcset("x.jpg,y.png 2x", 800) == "x.jpg,y.png"); // WHATWG: one URL (no comma at its end)
    CHECK(html_image_rank("https://w.example/api/rest_v1/media/math/render/svg/3f1e") == 0);
    CHECK(html_pick_srcset("", 800).empty());

    CHECK(nb("<img src=a.jpg alt=A width=10>") == "<img src=\"a.jpg\" alt=\"A\" width=\"10\">");
    CHECK(nb("<img src=a-200.jpg srcset=\"a-400.jpg 400w, a-800.jpg 800w, a-2000.jpg 2000w\" sizes=100vw alt=A>") ==
          "<img src=\"a-800.jpg\" alt=\"A\">");
    CHECK(nb("<img src=\"data:image/gif;base64,R0\" data-src=\"/lazy.jpg\" alt=L>") ==
          "<img src=\"/lazy.jpg\" alt=\"L\">");
    CHECK(nb("<img src=\"\" data-lazy-src=\"/l2.png\">") == "<img src=\"/l2.png\">");
    CHECK(nb("<img data-original=\"/l3.gif\">") == "<img src=\"/l3.gif\">");
    CHECK(nb("<img src=\"/real.jpg\" data-src=\"/lazy.jpg\">") == "<img src=\"/real.jpg\">");
    CHECK(nb("<img src=\"data:x\" data-srcset=\"/g-300.png 300w, /g-900.png 900w\" alt=G>") ==
          "<img src=\"/g-300.png\" alt=\"G\">");
    CHECK(nb("<p><img src=logo.svg alt=\"Our <logo>\">!") == "<p>Our &lt;logo&gt;!");
    CHECK(nb("<p><img src=x.webp alt=\"\">!") == "<p>!");
    CHECK(nb("<p><img src=x.webp>!") == "<p>!");
    CHECK(nb("<img src=x.JPG srcset=\"x2.webp 2x\">") == "<img src=\"x.JPG\">");
    // picture: the first source offering a classic format wins
    CHECK(nb("<picture><source type=image/avif srcset=a.avif><source type=image/webp srcset=a.webp>"
             "<source srcset=\"a-480.jpg 480w, a-760.jpg 760w, a-1600.jpg 1600w\"><img src=a-320.jpg alt=P></picture>") ==
          "<img src=\"a-760.jpg\" alt=\"P\">");
    CHECK(nb("<picture><source type=image/webp srcset=\"b.webp\"><source type=\"image/jpeg\" srcset=\"/cdn/b?id=1\">"
             "<img src=b.webp alt=B></picture>") == "<img src=\"/cdn/b?id=1\" alt=\"B\">");
    CHECK(nb("<picture><source srcset=c.webp><img src=c.jpg alt=C></picture>") == "<img src=\"c.jpg\" alt=\"C\">");
    // a source of unknown URL format counts only when its type says classic
    CHECK(nb("<picture><source type=image/webp srcset=\"/cdn/w?id=1\"><img src=c.jpg></picture>") ==
          "<img src=\"c.jpg\">");
    CHECK(nb("<picture><source srcset=\"/cdn/u?id=2\"><img src=d.jpg></picture>") == "<img src=\"d.jpg\">");
    CHECK(nb("<picture><source srcset=d.webp><img src=d.webp alt=D></picture>") == "D");
    CHECK(nb("<p><source srcset=e.jpg><img src=f.jpg>") == "<p><img src=\"f.jpg\">"); // stray source dropped
    // video/audio -> a link to the first source; fallback content dropped
    CHECK(nb("<video poster=p.jpg><source src=\"/v.mp4\"><source src=v.webm>no video</video>") ==
          "<a href=\"/v.mp4\">[Video]</a>");
    CHECK(nb("<audio src=\"/a.mp3\" controls>fallback</audio>") == "<a href=\"/a.mp3\">[Audio]</a>");
    CHECK(nb("<video>nothing</video>x") == "x");
    CHECK(nb("<p>a<video src=v.mp4>never closed") == "<p>a<a href=\"v.mp4\">[Video]</a>");
}

// #47 slice 5: with SimplifyOptions::images_convertible (the bridge converts
// WebP/AVIF responses), a WebP/AVIF-only <img> keeps a URL instead of
// becoming its alt text; classic and unknown candidates still win.
static std::string nbc(const std::string &body, bool convertible = true)
{
    SimplifyOptions o;
    o.banner = false;
    o.images_convertible = convertible;
    std::string out, type, why;
    if (!simplify_html(body, "", o, out, type, why)) return "<<NOT SIMPLIFIED: " + why + ">>";
    return out;
}

static void test_convertible_images()
{
    g_ctx = "convertible-images";
    CHECK(html_image_convertible("/a/b.webp"));
    CHECK(html_image_convertible("/a/B.AVIF?x=1"));
    CHECK(html_image_convertible("/img?id=1&fm=webp"));
    CHECK(html_image_convertible("/img.php?format=avif"));
    CHECK(html_image_convertible("/i?f=webp"));
    CHECK(html_image_convertible("/i?w=300&FM=WEBP&q=80"));    // any position, any case
    CHECK(html_image_convertible("/i?w=300&format=avif#x"));
    CHECK(!html_image_convertible("/i?ref=webpage"));           // whole parameters only
    CHECK(!html_image_convertible("/i?xf=webp"));
    CHECK(!html_image_convertible("/i?fm=webpx"));
    CHECK(!html_image_convertible("/i#fm=webp"));               // a fragment is not a query
    CHECK(!html_image_convertible("/i?a=1#&fm=webp"));
    CHECK(html_image_convertible("/i?id=1&amp;fm=webp"));      // undecoded attribute value
    CHECK(!html_image_convertible("/a/b.svg"));
    CHECK(!html_image_convertible("/a/b.svg?fm=webp")); // the extension says SVG
    CHECK(!html_image_convertible("/a/b.jpg?fm=webp"));
    CHECK(!html_image_convertible("/a/b.heic"));
    CHECK(!html_image_convertible("/a/b.jxl"));
    CHECK(!html_image_convertible("/media/math/render/svg/3f1e?fm=webp"));
    CHECK(!html_image_convertible("data:image/webp;base64,UklGRg=="));
    CHECK(!html_image_convertible("/img/1234"));
    CHECK(!html_image_convertible(""));
    CHECK(html_pick_convertible("a-400.webp 400w, a-800.webp 800w, a-1600.webp 1600w", 800) == "a-800.webp");
    CHECK(html_pick_convertible("a-1600.webp 1600w, a-1200.avif 1200w", 800) == "a-1200.avif"); // narrowest
    CHECK(html_pick_convertible("a.svg 400w, b.webp 900w", 800) == "b.webp");
    CHECK(html_pick_convertible("a.webp 2x, b.webp 1x", 800) == "b.webp");
    CHECK(html_pick_convertible("a.svg, data:x", 800).empty());
    CHECK(html_pick_convertible("/cdn/x?id=1 400w", 800).empty());
    CHECK(html_pick_convertible("/cdn/x?id=1 400w", 800, true) == "/cdn/x?id=1");
    CHECK(html_pick_convertible("a.svg 400w", 800, true).empty());

    // Off (the default, and every pre-slice-5 caller): unchanged.
    CHECK(nbc("<p><img src=x.webp alt=X>!", false) == "<p>X!");
    // On: a WebP/AVIF-only image keeps its URL and attributes.
    CHECK(nbc("<p><img src=x.webp alt=X>!") == "<p><img src=\"x.webp\" alt=\"X\">!");
    CHECK(nbc("<img src=\"/p/hero.AVIF\" width=10>") == "<img src=\"/p/hero.AVIF\" width=\"10\">");
    CHECK(nbc("<img src=\"/i?id=1&amp;fm=webp\">") == "<img src=\"/i?id=1&amp;fm=webp\">");
    // srcset with widths: the width rule picks among the convertible ones.
    CHECK(nbc("<img src=s.webp srcset=\"a-400.webp 400w, a-800.webp 800w, a-2000.webp 2000w\" alt=A>") ==
          "<img src=\"a-800.webp\" alt=\"A\">");
    // srcset without widths: src is the 1x candidate.
    CHECK(nbc("<img src=s.webp srcset=\"s2.webp 2x\">") == "<img src=\"s.webp\">");
    CHECK(nbc("<img src=\"data:image/gif;base64,R0\" srcset=\"s2.webp 2x\">") == "<img src=\"s2.webp\">");
    // lazy-load sources are restored first, as without the option.
    CHECK(nbc("<img src=\"data:x\" data-src=\"/lazy.webp\" alt=L>") == "<img src=\"/lazy.webp\" alt=\"L\">");
    // classic and unknown candidates still win.
    CHECK(nbc("<img src=x.jpg srcset=\"x2.webp 2x\">") == "<img src=\"x.jpg\">");
    CHECK(nbc("<img src=x.webp srcset=\"/cdn/x?id=1 400w\">") == "<img src=\"/cdn/x?id=1\">");
    CHECK(nbc("<picture><source type=image/webp srcset=a.webp><img src=a.jpg alt=P></picture>") ==
          "<img src=\"a.jpg\" alt=\"P\">");
    // picture: the img's own WebP first, then a WebP/AVIF-typed or untyped source.
    CHECK(nbc("<picture><source type=image/avif srcset=a.avif><img src=a.webp alt=P></picture>") ==
          "<img src=\"a.webp\" alt=\"P\">");
    CHECK(nbc("<picture><source type=image/avif srcset=\"/cdn/a?id=2\"><img src=\"data:x\" alt=P></picture>") ==
          "<img src=\"/cdn/a?id=2\" alt=\"P\">");
    CHECK(nbc("<picture><source type=image/svg+xml srcset=\"/cdn/a?id=3\"><source srcset=b.webp>"
              "<img src=\"data:x\" alt=P></picture>") == "<img src=\"b.webp\" alt=\"P\">");
    // a <source> typed as anything but WebP/AVIF is not taken for one
    CHECK(nbc("<picture><source type=image/svg+xml srcset=s.webp><img src=\"data:x\" alt=P></picture>") == "P");
    // SVG and data: are still never kept.
    CHECK(nbc("<p><img src=logo.svg alt=Logo>!") == "<p>Logo!");
    CHECK(nbc("<p><img src=\"data:image/webp;base64,UklGRg==\" alt=D>!") == "<p>D!");
    CHECK(nbc("<p><img src=\"/media/math/render/svg/3f1e\" alt=M>!") == "<p>M!");
    SimplifyStats st;
    SimplifyOptions o;
    o.images_convertible = true;
    std::string out, type, why;
    CHECK(simplify_html("<img src=a.webp><img src=b.svg alt=B>", "", o, out, type, why, st));
    CHECK(st.images_to_alt == 1);
    // Stable on a second pass, like every other rule.
    for (const char *in : {"<picture><source type=image/avif srcset=\"/cdn/a?id=2\"><img src=\"data:x\" alt=P></picture>",
                           "<img src=s.webp srcset=\"a-400.webp 400w, a-800.webp 800w\" alt=\"&eacute;\">"}) {
        const std::string once = nbc(in);
        CHECK(nbc(once) == once);
    }
}

static void test_svg()
{
    g_ctx = "svg";
    CHECK(nb("<a><svg><title>Home</title><path d=x /></svg></a>") == "<a>Home</a>");
    CHECK(nb("<a><svg aria-label=\"Search\"><path/></svg></a>") == "<a>Search</a>");
    CHECK(nb("<a><svg aria-label=\"L\"><title>T</title></svg></a>") == "<a>T</a>");
    CHECK(nb("<a><svg aria-hidden=true><rect/></svg>Menu</a>") == "<a>Menu</a>");
    CHECK(nb("<p><svg><style>p{}</style><script>a</script><text>T</text><![CDATA[ </svg> ]]></svg>x") == "<p>x");
    CHECK(nb("<p><svg><foreignObject><div>D</div></foreignObject></svg>x") == "<p>x");
    CHECK(nb("<p><svg><title>O</title><svg><title>I</title></svg></svg>x") == "<p>Ox");
    CHECK(nb("<p><svg/>x") == "<p>x");
    CHECK(nb("<p>u<svg><path/><p>breakout") == "<p>u<p>breakout");
    CHECK(nb("<p>u<svg><font color=red>f</font>") == "<p>u<font color=\"red\">f</font>");
    CHECK(nb("<p>u<svg><font>f</font></svg>x") == "<p>ux");
    CHECK(nb("<p><math><mi>x</mi></math>y") == "<p>y");
    CHECK(nb("<p><svg><title>A &amp; B &lt;</title></svg>") == "<p>A &amp; B &lt;");
}

static void test_raw_text()
{
    g_ctx = "rawtext";
    // RCDATA: content kept, '<' and '>' written as references (decoded there)
    CHECK(nb("<title>a <b> \xC3\xA9</title>") == "<title>a &lt;b&gt; &eacute;</title>");
    CHECK(nb("<textarea>x</div><script>y</script>\n  z</textarea>") ==
          "<textarea>x&lt;/div&gt;&lt;script&gt;y&lt;/script&gt;\n  z</textarea>");
    CHECK(nb("<pre>  a\n\tb &lt; \xE2\x80\x94</pre>") == "<pre>  a\n\tb &lt; --</pre>");
    CHECK(nb("<xmp><b>&amp;</b></xmp>") == "<xmp><b>&amp;</b></xmp>");
    CHECK(nb("<style>p{display:grid;color:red}</style>") == "<style>p{color:red}</style>");
    CHECK(nb("<p style='display:flex;color:red'>x") == "<p style=\"color:red\">x");
    CHECK(nb("<img src=a.png style='display:grid;width:20px'>") ==
          "<img src=\"a.png\" style=\"width:20px\">");
    CHECK(nb("<p style='display:flex;font-family:&quot;A;B&quot;'>") ==
          "<p style=\"display:flex;font-family:&quot;A;B&quot;\">");
    // Two landing-page mutations reached by GCC's argument order in
    // test_fuzz. Exercise both regardless of the compiler's evaluation order.
    for (const std::string value : {"90deg\x80 #fff, #eef", "90deg, #fff, #\x80" "eef"}) {
        const std::string page = "<p style='background: linear-gradient(" + value + ")'>x";
        CHECK(nb(page, "utf-8") == "<p style=\"\">x");
    }
    // Embedded sheets use CSS escapes for non-ASCII text.
    CHECK(nb("<style>.a::after{content:\"\xE2\x86\x92\"}</style>") == "<style>.a::after{content:\"\\002192\"}</style>");
    CHECK(nb("<style>.a::after{content:\"\x93\"}</style>", "windows-1252") ==
          "<style>.a::after{content:\"\\00201C\"}</style>");
    CHECK(nb("<style>p{color:red}</style>") == "<style>p{color:red}</style>");
    CHECK(nb("<style>p{}</styles></style>x") == "<style>p{}</styles></style>x");
    CHECK(nb("<p>a<plaintext><b>\xC3\xA9") == "<p>a<plaintext><b>&eacute;");
    // unterminated at EOF: closed, so the banner written after it stays outside
    const std::string open_title = simp("<title>abc");
    CHECK(open_title.compare(0, 18, "<title>abc</title>") == 0 && has(open_title, kBannerStart));
    CHECK(nb("<p>x<textarea>t") == "<p>x<textarea>t</textarea>");
    CHECK(nb("<p>x<style>p{}") == "<p>x<style>p{}</style>");
}

static void test_banner()
{
    g_ctx = "banner";
    const std::string b = simp("<html><body class=x><p>hi</p></body></html>", "", nullptr, nullptr,
                               "http://example.org/a?b=1&c=\"2\" \xC3\xA9");
    CHECK(b.find("<body class=\"x\">" + std::string(kBannerStart)) != std::string::npos);
    CHECK(has(b, "Simplified by SheepStation &middot; <a href=\"http://example.org/a?b=1&amp;c=&quot;2&quot;%20%C3%A9\">"
                 "View original</a>"));
    CHECK(has(b, "<table width=\"100%\""));
    CHECK(count(b, "Simplified by SheepStation") == 1);
    const std::string nolink = simp("<body><p>hi");
    CHECK(has(nolink, "Simplified by SheepStation</font>"));
    CHECK(!has(nolink, "View original"));
    // no <body>: before the first body content, after head-only content
    const std::string nobody = simp("<html><head><title>t</title><meta name=a content=b></head><p>x");
    CHECK(nobody.find(kBannerStart) == nobody.find("<p>x") - (nobody.find("<p>x") - nobody.find(kBannerStart)));
    CHECK(nobody.find(kBannerStart) > nobody.find("</head>"));
    CHECK(nobody.find(kBannerStart) < nobody.find("<p>x"));
    const std::string textfirst = simp("<title>t</title>hello");
    CHECK(textfirst.find(kBannerStart) > textfirst.find("</title>"));
    CHECK(textfirst.find(kBannerStart) < textfirst.find("hello"));
    const std::string empty = simp("");
    CHECK(empty.find(kBannerStart) == 0);
    // a frameset page has nowhere to show it
    CHECK(!has(simp("<html><frameset cols=\"50%,50%\"><frame src=a></frameset></html>"), "Simplified by"));
    // only opts.banner turns it off; the page cannot (review finding 6): not a
    // marker inside a script string, not a real marker comment
    CHECK(!has(simp("<body><p>x", "", nullptr, nullptr, "http://o/", nullptr, nullptr, false), "Simplified by"));
    const std::string scripted =
        simp("<script>var m='<!-- sheepstation-simplified -->'</script><body><p>x", "", nullptr, nullptr, "http://o/");
    CHECK(count(scripted, "Simplified by") == 1 && has(scripted, "View original"));
    const std::string commented = simp("<body><!-- sheepstation-simplified --><p>x", "", nullptr, nullptr, "http://o/");
    CHECK(count(commented, "Simplified by") == 1 && has(commented, "View original"));
    // a second pass with the banner off reproduces the first pass exactly
    const std::string once = simp("<body><p>x", "", nullptr, nullptr, "http://o/");
    CHECK(simp(once, "iso-8859-1", nullptr, nullptr, "http://o/", nullptr, nullptr, false) == once);
    // only the first <body> gets it
    CHECK(count(simp("<body><body><p>x"), "Simplified by") == 1);
}

static void test_caps()
{
    g_ctx = "caps";
    bool ok;
    std::string why;
    simp(std::string(kHtmlBodyMax + 1, 'a'), "", &ok, &why);
    CHECK(!ok && why == "too-large");
    simp(std::string(kHtmlBodyMax - 4096, 'a'), "", &ok, &why); // room left for the banner
    CHECK(ok);
    // 8x growth: 0xE9 -> "&eacute;"
    simp(std::string(kHtmlOutMax / 8 + 1024, '\xE9'), "windows-1252", &ok, &why);
    CHECK(!ok && why == "output-too-large");
    simp(std::string(kHtmlOutMax / 8 - 1024, '\xE9'), "windows-1252", &ok, &why);
    CHECK(ok);
    // counted nesting
    std::string t;
    for (int k = 0; k < kHtmlNestMax; ++k) t += "<template>";
    simp(t, "", &ok, &why);
    CHECK(ok);
    simp(t + "<template>", "", &ok, &why);
    CHECK(!ok && why == "nesting");
    std::string v;
    for (int k = 0; k <= kHtmlNestMax; ++k) v += "<svg>";
    simp(v, "", &ok, &why);
    CHECK(!ok && why == "nesting");
    std::string m;
    for (int k = 0; k <= kHtmlNestMax; ++k) m += "<video>";
    simp(m, "", &ok, &why);
    CHECK(!ok && why == "nesting");
    // ordinary nesting is not tracked at all
    std::string d;
    for (int k = 0; k < 100000; ++k) d += "<div>";
    const std::string od = simp(d, "", &ok, &why);
    CHECK(ok && count(od, "<div>") == 100000);
}

static void test_malformed()
{
    g_ctx = "malformed";
    CHECK(nb("<p>1 < 2 and a > b <") == "<p>1 &lt; 2 and a > b &lt;");
    CHECK(nb("<p>x</") == "<p>x&lt;/");
    CHECK(nb("<p>x<a href=\"never") == "<p>x");             // EOF in a tag: discarded
    CHECK(nb("<p>x<a href=y") == "<p>x");
    CHECK(nb("<a href=a href=b HREF=c>x</a>") == "<a href=\"a\">x</a>"); // duplicates: first wins
    CHECK(nb("<p =odd x\"y=1 a<b=2 c=d<e>x") == "<p c=\"d&lt;e\">x");    // unusable attribute names dropped
    // '<' before a non-ASCII letter is text; "</" before one opens a bogus comment
    CHECK(nb("<p>a<\xC3\x9C>b</\xC3\x9C>c") == "<p>a&lt;&Uuml;>bc");
    CHECK(nb("<p>a<x\xC3\xA9-y>b</x\xC3\xA9-y>c<x\xC3\xA9>d") == "<p>abcd"); // unusable tag names unwrap
    CHECK(nb("<P CLASS=Up>x</P>") == "<p class=\"Up\">x</p>");
    CHECK(nb("<p/x=1>y") == "<p x=\"1\">y");
    CHECK(nb("<p a = \"1\" b= '2' c =3>y") == "<p a=\"1\" b=\"2\" c=\"3\">y");
    std::string huge = "<p title=\"" + std::string(1u << 20, 'h') + "\">big</p>";
    CHECK(nb(huge) == huge);
    std::string withnul("<p>a\0<b>\0b</b>\0", 15);
    CHECK(nb(withnul) == "<p>a<b>b</b>");
}

// ---- fixtures

struct Fixture {
    const char *file;
    const char *label;                     // Content-Type charset ("" = none)
    std::vector<const char *> present;     // text that must survive (ASCII)
    std::vector<const char *> absent;      // text that must be gone
};

static void test_fixtures(const std::string &dir)
{
    const std::vector<Fixture> fx = {
        {"js-app-shell.html", "",
         {"<title>Lantern Tasks</title>", "This app needs JavaScript", "<a href=\"/lists/groceries\">Groceries (12 open)</a>",
          "Loading your lists", "<link rel=\"stylesheet\" href=\"/assets/app-91c2.css\">", "<link rel=\"icon\"",
          "Footer: version 4.2", "<body><!-- sheepstation-simplified -->", "<html lang=\"en\" class=\"no-js\">"},
         {"TEMPLATE-ROW", "nested", "bad()", "__BOOT__", "start()", "schema.org", "app-root", "lt-spinner",
          "modulepreload", "r4nd0m"}},
        {"news-article.html", "utf-8",
         {"<meta http-equiv=\"refresh\" content=\"900\">", "<img src=\"/img/ferry-760.jpg\" alt=\"The morning ferry",
          "width=\"760\" height=\"428\">", "<div>The 07:15 sailing", "five to two on Tuesday evening",
          "<img src=\"/img/icons/clock.png\" class=\"inline-icon\" alt=\"clock\">", "<img src=\"/img/pier-map.gif\"",
          "<img src=\"/img/committee.jpeg\"", "<img src=\"/img/chart-800.png\" alt=\"Bar chart of responses\">",
          "<a href=\"/media/vote-highlights.mp4\">[Video]</a>", "<a href=\"/media/interview.mp3\">[Audio]</a>",
          "<span datetime=\"2026-11-03T09:00:00Z\">3 November 2026</span>", "&copy; 2026", "Ada Pennick &middot;",
          "<div class=\"site-header\">", "<div aria-label=\"Sections\">"},
         {"avif", "webp", "Content-Security-Policy", "does not support the video", "interview with the harbour",
          "dataLayer", "track.example", "ads.example", "data:image"}},
        {"blog-utf8.html", "",
         {"<title>Notes from the allotment -- week 41</title>", "\"We'll get the beans in before the frost,\" said Maren...",
          "caf&eacute;: soup EUR3.50, bread &pound;1.20, a cr&ecirc;pe &yen;400 (don't ask)",
          "Dvor&aacute;k, Jan&aacute;cek and Lukasz's favourite, G&oacute;recki", "Decomposed accent test: cafe and",
          "Emoji corner: [?] sprouted, [?] approved, [?] the gardener, [?] weather.",
          "A phrase in Japanese: [?] (vegetables", "it's \"fine\" -- really... \"yes\" ' -- &#39;quoted&#39; &copy; &eacute; "
                                                   "&unknownentity; [?] AT&amp;T &amp; co.",
          "a&nbsp;b, thin space here,  narrow no-break here, zerowidthjoins.",
          "* one * two &middot; three - range 3-5 -- aside 1/2 1/4 3/4 (TM) &lt;- -&gt; &lt;= &gt;=",
          "<b>runner beans</b>", "<div open><div><b>Watering schedule</b></div>",
          "<pre class=\"code\">if (x &lt; 10) {\n    plant(\"leek\");   // spacing kept\n}\n</pre>",
          "Plant garlic -- before December\nsecond line</textarea>",
          "<meta http-equiv=\"Content-Type\" content=\"text/html; charset=iso-8859-1\">"},
         {"charset=\"utf-8\"", "&rsquo;", "&mdash;", "&#8220;", "&apos;"}},
        {"landing-flexgrid.html", "",
         {"content: \"\\002192\";", "\"\\0030D2\\0030E9", "Notes that sync everywhere",
          "Screenshot of the Quillwork editor",
          "<h3>Offline first</h3>", "Lock icon<h3>Encrypted</h3>", "New<h3>Shared folders</h3>",
          "<div class=\"pricing\" hidden>", "<a class=\"cta\" href=\"/signup\">Start free</a>"},
         {"display: flex", "display: grid", "--accent", "linear-gradient", "hero.webp", "qw-badge", "import(", "prefetch", "M12 2L2"}},
        {"wiki-article.html", "",
         {"<b>Brindlemoor Lighthouse</b> is a disused lighthouse",
          "src=\"//upload.example.org/thumb/a/ab/Brindlemoor_light.jpg/250px-Brindlemoor_light.jpg\"",
          "src=\"//upload.example.org/thumb/f/f0/Flag_of_Westhaven.svg/23px-Flag_of_Westhaven.svg.png\"",
          "18 nmi (range diagram)", "51&deg;12'N 4&deg;08'W", "24&nbsp;m (79&nbsp;ft)",
          "<a href=\"#cite_note-survey-1\"><span class=\"cite-bracket\">&#91;</span>1",
          "<ol class=\"references\">", "<cite class=\"citation book cs1\">", "&quot;Causeways and keepers&quot;",
          "<b>12</b> (3): 7-19.", "<h2 id=\"mw-toc-heading\">Contents</h2>", "<span class=\"toctext\">Optics</span>",
          "Lighthouses of Westhaven", "<a href=\"/wiki/Saltmarsh_Light\">Saltmarsh</a>",
          "{\\displaystyle f=700\\,{\\text{mm}}}</span>, with a flash",
          "href=\"/w/index.php?title=Brindlemoor_Lighthouse&amp;action=edit&amp;section=1\"",
          "<div class=\"vector-header mw-header\">", "<div id=\"content\" class=\"mw-body\" role=\"main\">",
          "<div id=\"footer\" class=\"mw-footer\" role=\"contentinfo\">", "<meta property=\"mw:PageProp/toc\">"},
         {"RLQ", "RLCONF", "Range_diagram.svg", "<mi>", "application/x-tex", "375px-", "mw:File/Frameless\" decoding"}},
        {"gallery-webp.html", "",
         {"<img src=\"/g/anemone.jpg\" alt=\"Green anemone\">", "<img src=\"/g/crab-700.jpg\" alt=\"Shore crab\">",
          "Kelp forest<div>Kelp (only WebP", "<div>Ochre starfish</div>", "<div>Tidepool Society logo</div>",
          "<div></div>", "<img src=\"/g/urchin-640.jpg\" alt=\"Purple urchin\">",
          "<img src=\"/g/wide-1200.jpg\" alt=\"Panorama of the bay\">",
          "<img src=\"/g/goby-300.png\" alt=\"Rock goby\" class=\"lazyload\">", "<div>Blenny (CDN WebP)</div>",
          "<img src=\"/cdn/image?id=89&amp;w=600\" alt=\"Prawn (CDN, unknown format)\">",
          "<img src=\"/g/shrimp.JPG\" alt=\"Cleaner shrimp\">", "All photographs taken"},
         {".webp", ".avif", ".svg", "data:"}},
        {"inline-svg.html", "",
         {"<a href=\"/home\">Home</a>", "<a href=\"/search\">Search</a>", "<a href=\"/menu\">Menu</a>",
          "<li>After CDATA icon</li>", "<li>After foreignObject</li>", "<li>Outer nested</li>",
          "<li>Self-closing svg</li>", "<p>Unclosed icon: <p>Breakout paragraph survives.</p>",
          "<p>Math:  end of math.</p>"},
         {"SVG-TEXT-HIDDEN", "FOREIGN-DIV-HIDDEN", "in svg", "fake", "Inner", "A description", "fill: red", "M0 8"}},
        {"forms-cp1252.html", "",
         {"<title>Parish newsletter sign-up</title>", "<p>\"Join the list\" - it is free -- and we post twice a month...</p>",
          "<form action=\"/subscribe\" method=\"post\" novalidate>", "<legend>Your details</legend>",
          "<input type=\"text\" id=\"n\" name=\"name\" value=\"Ren&eacute; Dupont\" required autocomplete=\"name\" "
          "placeholder=\"Full name\"><br>",
          "<input type=\"email\" id=\"e\" name=\"email\" placeholder=\"you@example.org\" required><br>",
          "<input type=\"search\" name=\"q\" value=\"caf&eacute; &quot;opening&quot;\">",
          "<option value=\"b\" selected>B&ocirc;rdeaux-on-Sea</option>",
          "<textarea name=\"msg\" rows=\"4\" cols=\"40\">Notes - keep this &lt;b&gt;literal&lt;/b&gt;\nsecond line</textarea>",
          "<input type=\"checkbox\" name=\"ok\" checked> I agree", "<button type=\"submit\">Subscribe</button>",
          "<input type=\"submit\" value=\"Send &reg;\">", "Price: &pound;5 per year.",
          "<body bgcolor=\"#FFFFFF\"><!-- sheepstation-simplified -->",
          "<meta http-equiv=\"Content-Type\" content=\"text/html; charset=iso-8859-1\">"},
         {"windows-1252", "check(this)", "track()", "init()"}},
        {"hostile.html", "",
         {"<title>Hostile &lt;b&gt;title&lt;/b&gt; text</title>", "<p>AFTER-SCRIPTS", "unclosed spans <b>bold <i>italic",
          "<p>Lone &lt; less-than and 1 &lt; 2 and a > b.", "Empty end tag  and bogus  and  and  processing.",
          "<a href=\"unquoted&quot;quote\" title=\"single &quot;dq&quot;\">link</a>",
          "<div title=\"a&lt;b\">attrs</div>", "Comments:      after comments.", "CDATA in HTML:  after cdata.",
          "Template with script:  after template.", "<textarea>&lt;/div&gt;&lt;script&gt;not-a-script&lt;/script&gt;</textarea>",
          "Non-ASCII tag name: &lt;&Uuml;>umlaut and custom.", "<xmp><b>xmp keeps tags</b></xmp>",
          "<p>Unterminated attribute at the end: "},
         {"inner()", "still script", "also script", "SCRIPT-not-end", "evil()", "TPL-HIDDEN", "never-closed", "x()",
          "<?php"}},
    };
    for (const Fixture &f : fx) {
        g_ctx = f.file;
        const std::string body = read_file(dir + "/" + f.file);
        CHECK(!body.empty());
        CHECK(body.size() <= 50 * 1024);
        bool ok = false;
        std::string why;
        SimplifyStats st;
        const std::string out = simp(body, f.label, &ok, &why, "http://10.0.2.2/orig?u=1", &st);
        CHECK(ok);
        if (!ok) { fprintf(stderr, "  why=%s\n", why.c_str()); continue; }
        check_invariants(out);
        for (const char *p : f.present)
            if (!has(out, p)) { fprintf(stderr, "  missing: %s\n", p); CHECK(has(out, p)); }
        for (const char *a : f.absent)
            if (has(out, a)) { fprintf(stderr, "  present: %s\n", a); CHECK(!has(out, a)); }
        // idempotence: the output (ASCII, labelled iso-8859-1, banner off as
        // the caller would set it for its own output) simplifies to itself
        std::string why2;
        bool ok2 = false;
        const std::string again =
            simp(out, "iso-8859-1", &ok2, &why2, "http://10.0.2.2/orig?u=1", nullptr, nullptr, false);
        CHECK(ok2 && again == out);
        if (getenv("SHEEPSSL_HTML_DUMP")) fprintf(stderr, "==== %s\n%s\n", f.file, out.c_str());
    }
}

// Truncations and byte mutations of every fixture: never a crash, never past
// the output cap, always ASCII, and stable under a second pass.
static void test_fuzz(const std::string &dir)
{
    g_ctx = "fuzz";
    static const char *const kFiles[] = {"js-app-shell.html", "news-article.html", "blog-utf8.html",
                                         "landing-flexgrid.html", "wiki-article.html", "gallery-webp.html",
                                         "inline-svg.html", "forms-cp1252.html", "hostile.html", nullptr};
    static const char kBytes[] = "<>/!-\"'=&;#x \n\0\x80\xC3\xE2\xF0\xFF[]?a";
    uint32_t seed = 0x5EED47u;
    auto rnd = [&seed]() { seed = seed * 1103515245u + 12345u; return (seed >> 8) & 0xFFFFFF; };
    size_t runs = 0, simplified = 0, unstable = 0;
    for (const char *const *f = kFiles; *f; ++f) {
        const std::string body = read_file(dir + "/" + *f);
        std::vector<std::string> inputs;
        const size_t step = body.size() / 150 + 1;
        for (size_t cut = 0; cut <= body.size(); cut += step) inputs.push_back(body.substr(0, cut));
        for (int k = 0; k < 200; ++k) {
            std::string m = body;
            const int edits = 1 + int(rnd() % 6);
            for (int e = 0; e < edits && !m.empty(); ++e) {
                const size_t at = rnd() % m.size();
                switch (rnd() % 4) {
                case 0: m[at] = kBytes[rnd() % (sizeof kBytes - 1)]; break;
                case 1: m.insert(at, 1, kBytes[rnd() % (sizeof kBytes - 1)]); break;
                case 2: m.erase(at, 1 + rnd() % 16); break;
                default: m.insert(at, m.substr(rnd() % m.size(), rnd() % 64)); break;
                }
            }
            inputs.push_back(m);
        }
        for (const std::string &in : inputs) {
            ++runs;
            SimplifyOptions o;
            o.original_url = "http://o/";
            std::string out, ct, why;
            if (!simplify_html(in, "", o, out, ct, why)) continue;
            ++simplified;
            CHECK(out.size() <= kHtmlOutMax);
            CHECK(pure_ascii(out));
            CHECK(count(out, "Simplified by SheepStation") <= 1);
            std::string out2, why2;
            SimplifyOptions o2 = o;
            o2.banner = false;
            const bool stable = simplify_html(out, "iso-8859-1", o2, out2, ct, why2) && out2 == out;
            if (!stable) ++unstable;
            if (!stable || !pure_ascii(out)) {
                fprintf(stderr, "  fuzz failure on a mutant of %s\n", *f);
                // SHEEPSSL_HTML_FUZZ_DUMP=path keeps the last failing input for debugging.
                if (const char *dump = getenv("SHEEPSSL_HTML_FUZZ_DUMP")) {
                    if (FILE *df = fopen(dump, "wb")) {
                        if (fwrite(in.data(), 1, in.size(), df) != in.size()) {}
                        fclose(df);
                    }
                }
            }
        }
    }
    CHECK(unstable == 0);
    CHECK(simplified > runs / 2); // the loop really exercised the simplifier
    printf("sheepssl_html_test: fuzz %zu inputs, %zu simplified, %zu unstable\n", runs, simplified, unstable);
}

// ---- PR #60 red-team findings: one functional regression check each (the
// timing ones are in test_performance)

static void test_review()
{
    g_ctx = "review";
    bool ok;
    std::string why;
    SimplifyStats st;
    // 2: at most kHtmlAttrMax attributes per tag are kept (first wins)
    std::string many = "<p";
    for (int k = 0; k < 300; ++k) many += " a" + std::to_string(k);
    many += ">x";
    const std::string om = nb(many);
    CHECK(count(om, " a") == kHtmlAttrMax);
    CHECK(has(om, " a255>") && !has(om, " a256"));
    CHECK(nb("<p id=1 ID=2 id=3>x") == "<p id=\"1\">x");
    // 4: the output cap holds while writing: 4 MiB of '"' (6x as &quot;) in one
    // attribute fails without the buffer growing past the cap
    simp("<a title='" + std::string(kHtmlOutMax - 64, '"') + "'>x</a>", "", &ok, &why, "", &st);
    CHECK(!ok && why == "output-too-large");
    CHECK(st.out_peak > 0 && st.out_peak <= kHtmlOutMax + 64);
    std::string attrs = "<p";
    for (int k = 0; k < 200; ++k) attrs += " t" + std::to_string(k) + "='" + std::string(8192, '<') + "'";
    simp(attrs + ">", "", &ok, &why, "", &st); // many attributes, each 4x as &lt;
    CHECK(!ok && why == "output-too-large" && st.out_peak <= kHtmlOutMax + 64);
    simp(std::string(kHtmlOutMax / 8 + 1024, '\xE9'), "windows-1252", &ok, &why, "", &st);
    CHECK(!ok && st.out_peak <= kHtmlOutMax + 64);
    // 5: iframe/noembed/noframes fallback content is dropped (Navigator 4
    // renders iframe fallback as live markup); iframes in <noscript> go entirely
    CHECK(nb("<iframe src=a.html><script>alert(1)</script><b>x</b></iframe>y") == "<iframe src=\"a.html\"></iframe>y");
    CHECK(nb("<p><iframe src=a.html>never closed") == "<p><iframe src=\"a.html\"></iframe>");
    CHECK(nb("<noembed><b>n</b></noembed><noframes><script>z</script>f</noframes>y") ==
          "<noembed></noembed><noframes></noframes>y");
    CHECK(nb("<noscript><iframe src=\"https://gtm.example/ns.html\" height=0></iframe><p>n</p></noscript>"
             "<iframe src=b.html></iframe>") == "<p>n</p><iframe src=\"b.html\"></iframe>");
    // 7: inside an integration point, <script> is script data, so "</svg>" in a
    // string does not end the SVG early
    CHECK(nb("<p><svg><foreignObject><script>x=\"</svg><b onclick=1>leak</b>\"</script></foreignObject></svg>after") ==
          "<p>after");
    CHECK(nb("<p><svg><desc><style></svg><i>s</i></style></desc></svg>after") == "<p>after");
    // 8: an unclosed <picture> ends with its <img>; later whitespace survives
    CHECK(nb("<picture><source srcset=a.jpg><img src=b.jpg><p><b>x</b> <i>y</i>") ==
          "<img src=\"a.jpg\"><p><b>x</b> <i>y</i>");
    CHECK(nb("<picture><source srcset=a.jpg><p>t</p> <b>u</b> <img src=c.jpg>") ==
          "<p>t</p> <b>u</b> <img src=\"c.jpg\">"); // a non-source tag ends it too
    CHECK(nb("<b><i><picture><img src=b.jpg></i> </b>") == "<b><i><img src=\"b.jpg\"></i> </b>"); // so does its img
    // re-review: references in rule values are at most 10 bytes and strictly
    // numeric ("&#+108;", "&# 108;", "&#x0x6c;" are not references)
    CHECK(nb("<link rel=\"pre&#0000108;oad\" href=x>") == "");
    CHECK(nb("<link rel=\"pre&#00000000108;oad\" href=x>") ==
          "<link rel=\"pre&#00000000108;oad\" href=\"x\">"); // longer than the bound: not decoded
    CHECK(nb("<link rel=\"pre&#+108;oad\" href=x><link rel=\"pre&# 108;oad\" href=y>"
             "<link rel=\"pre&#x0x6c;oad\" href=z>") ==
          "<link rel=\"pre&amp;#+108;oad\" href=\"x\"><link rel=\"pre&amp;# 108;oad\" href=\"y\">"
          "<link rel=\"pre&amp;#x0x6c;oad\" href=\"z\">"); // not references, so their '&' is escaped
    // an unclosed <noscript> stops at </body>
    CHECK(nb("<body><noscript><p>n</body><iframe src=a.html></iframe>") ==
          "<body><p>n</body><iframe src=\"a.html\"></iframe>");
    // nit: rule matching sees through ASCII character references
    CHECK(nb("<head><link rel=\"pre&#108;oad\" href=x><meta http-equiv=\"Content-&#83;ecurity-Policy\" content=y>"
             "<link rel=\"style&#x73;heet\" href=s></head>") == "<head><link rel=\"style&#x73;heet\" href=\"s\"></head>");
}

static double seconds_for(const std::string &in, bool *ok, std::string *why, SimplifyStats *st)
{
    const auto t0 = std::chrono::steady_clock::now();
    simp(in, "", ok, why, "http://o/", st);
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

// 1-2: linear time. Before the fix, 20,000 comments took 4.6 s and 32,000
// attributes 0.5 s (both quadratic: a 4 MiB page would take hours or minutes).
// The bound is loose because this test is compiled without optimisation and
// CI hosts are shared; linear code takes a fraction of it.
static const double kLinearBoundSeconds = 10.0;

static std::string repeat(const std::string &unit, size_t bytes)
{
    std::string s;
    s.reserve(bytes + unit.size());
    while (s.size() < bytes) s += unit;
    return s;
}

static std::string comments_page(size_t bytes) { return "<p>" + repeat("<!--x-->", bytes - 8); }

static std::string srcset_page(size_t bytes)
{
    std::string s;
    for (int k = 1; s.size() < bytes - 64; ++k) s += "/i-" + std::to_string(k) + ".jpg " + std::to_string(k) + "w, ";
    return "<img alt=x srcset=\"" + s + "\">";
}

static std::string attributes_page(size_t bytes)
{
    std::string s = "<p";
    for (size_t k = 0; s.size() + 16 < bytes; ++k) s += " a" + std::to_string(k);
    return s + ">x";
}

static void test_performance()
{
    g_ctx = "performance";
    const size_t big = kHtmlBodyMax - 8192;
    struct Case {
        const char *name;
        std::string body;
    } cases[] = {
        {"comments", comments_page(big)},
        {"attributes", attributes_page(big)},
        {"unclosed-comment", "<p>" + std::string(big, '-')},
        {"lt-run", std::string(big, '<')},
        {"end-tag-run", repeat("</a", big)},
        {"srcset", srcset_page(big)},
        // re-review: the reference decoder for rule values (rel, http-equiv)
        // searched for ';' to the end of the value for every '&' (242 s)
        {"link-rel-amps", "<link rel=\"" + std::string(big - 16, '&') + "\">"},
        {"meta-http-equiv-amps", "<meta http-equiv=\"" + std::string(big - 24, '&') + ";\">"},
    };
    for (Case &c : cases) {
        bool ok = false;
        std::string why;
        SimplifyStats st;
        const double t = seconds_for(c.body, &ok, &why, &st);
        printf("sheepssl_html_test: %s %zu bytes in %.3f s (%s)\n", c.name, c.body.size(), t,
               ok ? "simplified" : why.c_str());
        CHECK(t < kLinearBoundSeconds);
        CHECK(st.out_peak <= kHtmlOutMax + 64);
    }
}

// Large generated adversarial inputs (the fixture fuzz only mutates small
// pages): many comments, many attributes, long values, '<' runs, a huge
// srcset, unclosed constructs; each must finish, stay ASCII and in the cap.
static void test_adversarial_fuzz()
{
    g_ctx = "adversarial";
    const size_t big = kHtmlBodyMax - 8192;
    std::vector<std::string> in;
    in.push_back(comments_page(big / 2) + attributes_page(big / 2));
    in.push_back(srcset_page(big));
    in.push_back("<a href='" + std::string(big - 32, '&') + "'>x</a>");
    in.push_back("<p title=\"" + std::string(big / 2, 'v') + "\" " + std::string(big / 2, '=') + ">");
    in.push_back(repeat("<svg><foreignObject><script>", big));
    in.push_back(repeat("<!--<script>--!><picture><source srcset=a.webp>", big));
    in.push_back(repeat("<noscript><iframe>&#8217;\xE2\x80\x94", big));
    in.push_back(repeat("<template><p a=1 a=2 a=3>", big));
    in.push_back("<p>" + std::string(big, '\xF0'));
    for (const std::string &b : in) {
        bool ok = false;
        std::string why;
        SimplifyStats st;
        const double t = seconds_for(b, &ok, &why, &st);
        CHECK(t < kLinearBoundSeconds);
        CHECK(st.out_peak <= kHtmlOutMax + 64);
        if (ok) {
            SimplifyOptions o;
            std::string out, ct, w;
            simplify_html(b, "", o, out, ct, w);
            CHECK(pure_ascii(out) && out.size() <= kHtmlOutMax);
        }
    }
    printf("sheepssl_html_test: adversarial %zu large inputs\n", in.size());
}

int main(int argc, char **argv)
{
    const std::string dir = argc > 1 ? argv[1] : "fixtures/html";
    test_charset();
    test_chars();
    test_url_attrs();
    test_strip();
    test_html5();
    test_images();
    test_convertible_images();
    test_svg();
    test_raw_text();
    test_banner();
    test_caps();
    test_malformed();
    test_review();
    test_fixtures(dir);
    // The slow tests run only when everything above passed, so a mutant that
    // makes the simplifier quadratic fails on its functional checks in
    // seconds instead of running the 4 MiB inputs for minutes.
    if (g_fail) {
        fprintf(stderr, "sheepssl_html_test: %d check(s) failed (performance and fuzz tests skipped)\n", g_fail);
        return 1;
    }
    test_performance();
    test_fuzz(dir);
    test_adversarial_fuzz();
    if (g_fail) {
        fprintf(stderr, "sheepssl_html_test: %d check(s) failed\n", g_fail);
        return 1;
    }
    printf("sheepssl_html_test: PASS\n");
    return 0;
}
