// Offline unit test for the SheepSSL CSS escape workaround (#3756):
// sheepssl_css.cpp's escape transform, charset choice, request-side
// Accept-Encoding rule, and the response re-framing it gets as the CSS body
// transform of sheepssl_http.cpp's ResponseStream. No TLS library, no network.
//
// Built and run by sheepssl-unit-test.sh (make -C SheepShaver
// sheepssl-unit-test), which also builds it against deliberately broken
// copies of sheepssl_css.cpp and sheepssl_http.cpp and requires each of those
// to FAIL.
#include "sheepssl_css.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace sheepssl;

static int g_fail = 0;
#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) {                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            ++g_fail;                                                           \
        }                                                                       \
    } while (0)

static bool pure_ascii(const std::string &s)
{
    for (unsigned char c : s)
        if (c >= 0x80) return false;
    return true;
}

static std::string esc(const std::string &body, const std::string &ct = "text/css", bool *changed = nullptr,
                       std::string *why = nullptr, CssEscapeStats *st = nullptr)
{
    std::string out, w;
    CssEscapeStats s;
    const bool c = css_escape_body(body, ct, out, s, w);
    if (changed) *changed = c;
    if (why) *why = w;
    if (st) *st = s;
    return c ? out : body;
}

// ---------------------------------------------------------- reference reader
//
// A reader for what the escape transform must preserve: the code-point
// sequence a CSS tokenizer sees once escapes are consumed (CSS Syntax 3,
// 4.3.7), with the input decoded as UTF-8. Comments are not special-cased, so
// inputs for the property test contain none (escapes there carry no meaning).

static void utf8_put(std::vector<uint32_t> &o, const std::string &s)
{
    for (size_t i = 0; i < s.size();) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        uint32_t cp;
        int n;
        if (b < 0x80) { cp = b; n = 1; }
        else if (b < 0xE0) { cp = b & 0x1F; n = 2; }
        else if (b < 0xF0) { cp = b & 0x0F; n = 3; }
        else { cp = b & 0x07; n = 4; }
        for (int k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + size_t(k)]) & 0x3F);
        o.push_back(cp);
        i += size_t(n);
    }
}

static bool is_hex(uint32_t c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static bool is_ws(uint32_t c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f'; }

// Each element: a code point and whether it came from an escape (an escaped
// quote or backslash is data, not syntax, so the flag must match too).
static std::vector<std::pair<uint32_t, bool>> read_css(const std::string &text)
{
    std::vector<uint32_t> in;
    utf8_put(in, text);
    std::vector<std::pair<uint32_t, bool>> out;
    for (size_t i = 0; i < in.size();) {
        if (in[i] != '\\' || i + 1 >= in.size() || in[i + 1] == '\n') {
            out.push_back({in[i], false});
            ++i;
            continue;
        }
        ++i;
        if (is_hex(in[i])) {
            uint32_t v = 0;
            int n = 0;
            while (n < 6 && i < in.size() && is_hex(in[i])) {
                const uint32_t c = in[i];
                v = v * 16 + (c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
                ++i;
                ++n;
            }
            if (i < in.size() && is_ws(in[i])) ++i;
            if (v == 0 || (v >= 0xD800 && v <= 0xDFFF) || v > 0x10FFFF) v = 0xFFFD;
            // An escaped non-ASCII code point means the same as the bare one
            // (both are name/string characters); only ASCII syntax differs.
            out.push_back({v, v < 0x80});
        } else {
            out.push_back({in[i], in[i] < 0x80});
            ++i;
        }
    }
    return out;
}

static bool same_meaning(const std::string &in_utf8)
{
    bool changed = false;
    const std::string out = esc(in_utf8, "text/css", &changed);
    if (!pure_ascii(out)) return false;
    return read_css(out) == read_css(in_utf8);
}

// ---------------------------------------------------------- escape transform

static void test_escape_utf8()
{
    // #3756's trigger family: Japanese font names (continuation bytes 0x80-0x9F).
    bool changed = false;
    CssEscapeStats st;
    const std::string jp = "#a{font-family:\"\xE3\x83\x92\xE3\x83\xA9\xE3\x82\xAE\xE3\x83\x8E\xE8\xA7\x92"
                           "\xE3\x82\xB4 Pro W3\",\"\xE3\x83\xA1\xE3\x82\xA4\xE3\x83\xAA\xE3\x82\xAA\"}";
    const std::string out = esc(jp, "text/css", &changed, nullptr, &st);
    CHECK(changed);
    CHECK(pure_ascii(out));
    // "ゴ" is followed by a space: one extra space is written for 4.3.7 to consume.
    CHECK(out == "#a{font-family:\"\\0030D2\\0030E9\\0030AE\\0030CE\\0089D2\\0030B4  Pro W3\","
                 "\"\\0030E1\\0030A4\\0030EA\\0030AA\"}");
    CHECK(st.escaped == 10 && st.replaced == 0);
    // #3756 t7: one katakana (E3 83 92).
    CHECK(esc("#a{font-family:\"\xE3\x83\x92\"}") == "#a{font-family:\"\\0030D2\"}");
    // 2- and 4-byte forms; fullwidth (ＭＳ) and an astral code point.
    CHECK(esc("a{content:\"\xC3\xA9\"}") == "a{content:\"\\0000E9\"}");
    CHECK(esc("a{content:\"\xF0\x9F\x98\x80\"}") == "a{content:\"\\01F600\"}");
    CHECK(esc("\"\xEF\xBC\xAD\xEF\xBC\xB3 \xEF\xBC\xB0\"") == "\"\\00FF2D\\00FF33  \\00FF30\"");
    // The fixed 6-digit width ends the escape before a following hex digit.
    CHECK(esc("\xC3\xA9" "1") == "\\0000E91");
    CHECK(esc("\xC3\xA9" "a") == "\\0000E9a");
    // Whitespace after an escape: each kind is kept by the extra space.
    CHECK(esc("\xC3\xA9\tx") == "\\0000E9 \tx");
    CHECK(esc("\xC3\xA9\nx") == "\\0000E9 \nx");
    CHECK(esc("\xC3\xA9\r\nx") == "\\0000E9 \r\nx");
    CHECK(esc("\xC3\xA9\fx") == "\\0000E9 \fx");
    CHECK(esc("x\xC3\xA9") == "x\\0000E9"); // at the end, nothing to consume
}

static void test_escape_c1_and_invalid()
{
    std::string why;
    bool changed = true;
    // A lone invalid byte with no declared encoding: the referring page's
    // legacy encoding is unknown, so the bridge does not guess.
    const std::string u2 = "#a{font-family:\"\x83\"}";
    CHECK(esc(u2, "text/css", &changed, &why) == u2);
    CHECK(!changed && why == "undeclared-not-utf8");
    // Declared UTF-8: each invalid sequence becomes U+FFFD (maximal subpart).
    CssEscapeStats st;
    CHECK(esc(u2, "text/css; charset=utf-8", &changed, &why, &st) == "#a{font-family:\"\\00FFFD\"}");
    CHECK(changed && st.replaced == 1);
    CHECK(esc("\xE3\x83x", "text/css;charset=UTF-8") == "\\00FFFDx");   // truncated 3-byte: one U+FFFD
    CHECK(esc("\xE3\x83", "text/css;charset=utf-8") == "\\00FFFD");     // truncated at end of body
    CHECK(esc("\xC0\xAF", "text/css;charset=utf-8") == "\\00FFFD\\00FFFD"); // overlong lead: two
    CHECK(esc("\xE0\x80\x80", "text/css;charset=utf-8") == "\\00FFFD\\00FFFD\\00FFFD");
    CHECK(esc("\xED\xA0\x80", "text/css;charset=utf-8") == "\\00FFFD\\00FFFD\\00FFFD"); // surrogate
    CHECK(esc("\xF4\x90\x80\x80", "text/css;charset=utf-8") == "\\00FFFD\\00FFFD\\00FFFD\\00FFFD");
    CHECK(esc("\xFF ", "text/css;charset=utf-8") == "\\00FFFD  ");
    // The C1 range itself: UTF-8 U+0083 and windows-1252 0x80-0x9F.
    CHECK(esc("\"\xC2\x83\"") == "\"\\000083\"");
    CHECK(esc("\"\x83\"", "text/css; charset=windows-1252") == "\"\\000192\"");
    CHECK(esc("\"\x92\"", "text/css; charset=iso-8859-1") == "\"\\002019\""); // WHATWG: latin1 = windows-1252
    CHECK(esc("\"\x80\x81\x9F\"", "text/css; charset=\"us-ascii\"") == "\"\\0020AC\\000081\\000178\"");
    CHECK(esc("\"\xE9\"", "text/css;charset=latin1") == "\"\\0000E9\"");
    std::string all;
    for (int b = 0x80; b <= 0xFF; ++b) all += char(b);
    CHECK(pure_ascii(esc(all, "text/css; charset=windows-1252")));
    CHECK(pure_ascii(esc(all, "text/css; charset=utf-8")));
}

static void test_escape_contexts()
{
    // Strings, comments, identifiers, url().
    CHECK(esc("/* \xC3\xA9 */a{}") == "/* \\0000E9  */a{}");
    CHECK(esc("a{content:'\xC3\xA9'}") == "a{content:'\\0000E9'}");
    CHECK(esc(".\xC3\xA9x{}") == ".\\0000E9x{}");
    CHECK(esc("a{background:url(\xC3\xA9.png)}") == "a{background:url(\\0000E9.png)}");
    // A backslash already escaping the code point is replaced with it, not doubled.
    CHECK(esc("a{content:\"\\\xC3\xA9\"}") == "a{content:\"\\0000E9\"}");
    // An escaped backslash before it stays an escaped backslash.
    CHECK(esc("a{content:\"\\\\\xC3\xA9\"}") == "a{content:\"\\\\\\0000E9\"}");
    CHECK(esc("\\\\\\\xC3\xA9") == "\\\\\\0000E9");
    // Already-escaped input is left alone; ASCII bodies are byte-for-byte.
    bool changed = true;
    std::string why = "x";
    const std::string pre = "a{font-family:\"\\30D2\\30E9 Pro\"}\n@charset \"x\";";
    CHECK(esc(pre, "text/css", &changed, &why) == pre && !changed && why.empty());
    // A hex escape in the input next to a non-ASCII one.
    CHECK(esc("\\41\xC3\xA9") == "\\41\\0000E9");
    CHECK(esc("\\41 \xC3\xA9") == "\\41 \\0000E9");
    // Trailing lone backslash survives.
    CHECK(esc("\xC3\xA9\\") == "\\0000E9\\");
}

static void test_escape_meaning_property()
{
    const char *const pieces[] = {"a", "1", "F", " ", "\n", "\t", "\\", "\"", "'", "{", "}", ":",
                                  "\xC3\xA9", "\xE3\x83\x92", "\xF0\x9F\x98\x80", "\xC2\x83", "\xEF\xBC\xAD"};
    const size_t np = sizeof pieces / sizeof pieces[0];
    unsigned seed = 3756;
    int checked = 0;
    for (int trial = 0; trial < 4000; ++trial) {
        std::string s;
        const int len = 1 + int((seed = seed * 1103515245u + 12345u) >> 16) % 24;
        for (int k = 0; k < len; ++k) s += pieces[((seed = seed * 1103515245u + 12345u) >> 16) % np];
        if (!same_meaning(s)) {
            if (checked < 1000) fprintf(stderr, "  meaning changed for trial %d\n", trial);
            CHECK(!"escape changed what a CSS tokenizer reads");
            break;
        }
        ++checked;
    }
    CHECK(checked == 4000);
}

static void test_charset_choice()
{
    std::string why;
    bool changed = false;
    // BOM: dropped (an escaped U+FEFF would add a character to the first token).
    CHECK(esc("\xEF\xBB\xBF" "a{}", "text/css", &changed) == "a{}" && changed);
    CHECK(esc("\xEF\xBB\xBF" "a{x:\"\xC3\xA9\"}", "text/css; charset=windows-1252") == "a{x:\"\\0000E9\"}");
    // UTF-16 BOMs are not supported: passed through.
    const std::string u16 = std::string("\xFF\xFE" "a\0", 4);
    CHECK(esc(u16, "text/css", &changed, &why) == u16 && !changed && why == "charset");
    // Content-Type beats @charset.
    CHECK(esc("@charset \"utf-8\";\"\x92\"", "text/css; charset=windows-1252") == "@charset \"utf-8\";\"\\002019\"");
    // @charset alone, exact byte form at byte 0; the rule itself is kept.
    CHECK(esc("@charset \"windows-1252\";\"\x92\"") == "@charset \"windows-1252\";\"\\002019\"");
    CHECK(esc("@charset \"utf-16le\";\"\xC3\xA9\"") == "@charset \"utf-16le\";\"\\0000E9\""); // 3.2: utf-16 -> utf-8
    // Declared UTF-8 by @charset: invalid bytes become U+FFFD.
    CHECK(esc("@charset \"utf-8\";\"\x83\"") == "@charset \"utf-8\";\"\\00FFFD\"");
    // Not the exact form: no declaration (single quotes, leading space).
    const std::string sq = "@charset 'windows-1252';\"\x92\"";
    CHECK(esc(sq, "text/css", &changed, &why) == sq && why == "undeclared-not-utf8");
    // Unsupported labels pass through unchanged (Shift_JIS also holds 0x80-0x9F).
    const std::string sj = "@charset \"shift_jis\";\"\x83\x6E\"";
    CHECK(esc(sj, "text/css", &changed, &why) == sj && !changed && why == "charset");
    CHECK(esc("\"\xC3\xA9\"", "text/css; charset=euc-jp", &changed, &why) == "\"\xC3\xA9\"" && why == "charset");
    CHECK(css_charset_from_label(" UTF8 ") == CssCharset::utf8);
    CHECK(css_charset_from_label("latin1") == CssCharset::windows1252);
    CHECK(css_charset_from_label("koi8-r") == CssCharset::unsupported);
    CHECK(!css_decode_choice("text/css", "a{}").declared);
    CHECK(css_decode_choice("text/css;charset=utf-8", "a{}").declared);
}

static void test_switch()
{
    CHECK(css_escape_enabled(nullptr));
    CHECK(css_escape_enabled(""));
    CHECK(css_escape_enabled("1"));
    CHECK(css_escape_enabled("bogus"));
    CHECK(!css_escape_enabled("0"));
    CHECK(!css_escape_enabled("off"));
    CHECK(!css_escape_enabled("NO"));
    CHECK(format_css_escape_witness(nullptr) == "css_escape=on source=default");
    CHECK(format_css_escape_witness("0") == "css_escape=off source=env");
}

// ---------------------------------------------------------- request side

static void test_request_head()
{
    bool s = false;
    const std::string css = "GET /ac/x.built.css HTTP/1.0\r\nHost: a.localhost\r\nAccept-Encoding: gzip\r\n"
                            "Accept: */*\r\n\r\n";
    CHECK(css_request_head(css, s) == "GET /ac/x.built.css HTTP/1.0\r\nHost: a.localhost\r\nAccept: */*\r\n\r\n" && s);
    CHECK(css_request_head("GET /S.CSS?v=1 HTTP/1.0\r\naccept-encoding : gzip\r\n\r\n", s) ==
          "GET /S.CSS?v=1 HTTP/1.0\r\n\r\n" && s);
    CHECK(css_request_head("GET https://a.localhost/x.css HTTP/1.0\r\nAccept-Encoding: gzip\r\n\r\n", s) ==
          "GET https://a.localhost/x.css HTTP/1.0\r\n\r\n" && s);
    const std::string html = "GET /index.html HTTP/1.0\r\nAccept-Encoding: gzip\r\n\r\n";
    CHECK(css_request_head(html, s) == html && !s);
    const std::string q = "GET /x?file=a.css HTTP/1.0\r\nAccept-Encoding: gzip\r\n\r\n";
    CHECK(css_request_head(q, s) == q && !s);
    const std::string none = "GET /x.css HTTP/1.0\r\nHost: a\r\n\r\n";
    CHECK(css_request_head(none, s) == none && !s);
}

// ---------------------------------------------------------- response stream

struct Run {
    std::string out;
    std::vector<std::string> events;
};

// Feeds the response bytes in pieces of `step` (0: all at once).
static Run respond(const std::vector<std::string> &requests, const std::string &bytes, size_t step = 0,
                   bool eof = true)
{
    ResponseStream rs({&css_escape_transform()});
    for (auto &r : requests) rs.on_request(r);
    Run run;
    if (!step) step = bytes.size() ? bytes.size() : 1;
    for (size_t i = 0; i < bytes.size(); i += step)
        rs.feed(bytes.data() + i, std::min(step, bytes.size() - i), run.out, run.events);
    if (eof) rs.finish(run.out, run.events);
    return run;
}

static const std::string kGet = "GET /s.css HTTP/1.0\r\nHost: a.localhost\r\n\r\n";
static const std::string kHead = "HEAD /s.css HTTP/1.0\r\nHost: a.localhost\r\n\r\n";
static const std::string kJp = "#a{font-family:\"\xE3\x83\x92\"}";
static const std::string kJpOut = "#a{font-family:\"\\0030D2\"}";

static bool has_event(const Run &r, const char *prefix)
{
    for (auto &e : r.events)
        if (e.compare(0, strlen(prefix), prefix) == 0) return true;
    return false;
}

static void test_reframe()
{
    // Content-Length: rewritten, new length, other headers kept in order.
    const std::string cl = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: " +
                           std::to_string(kJp.size()) + "\r\nCache-Control: max-age=60\r\n\r\n" + kJp;
    const std::string cl_out = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nCache-Control: max-age=60\r\n"
                               "Content-Length: " + std::to_string(kJpOut.size()) + "\r\n\r\n" + kJpOut;
    for (size_t step : {size_t(0), size_t(1), size_t(7)}) {
        Run r = respond({kGet}, cl, step, false); // complete without EOF: kept-alive
        CHECK(r.out == cl_out);
        CHECK(has_event(r, "css_escape=rewritten framing=length bytes_in=21 bytes_out=25 escaped=1 replaced=0"));
    }
    // Chunked: de-chunked, rewritten, re-framed with Content-Length; trailers dropped.
    const std::string ch = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Type: text/css; charset=utf-8\r\n"
                           "Trailer: X-T\r\n\r\n"
                           "5;ext=1\r\n#a{fo\r\n" + [] {
                               char b[8];
                               snprintf(b, sizeof b, "%zx", kJp.size() - 5);
                               return std::string(b);
                           }() + "\r\n" + kJp.substr(5) + "\r\n0\r\nX-T: 1\r\n\r\n";
    const std::string ch_out = "HTTP/1.1 200 OK\r\nContent-Type: text/css; charset=utf-8\r\nContent-Length: " +
                               std::to_string(kJpOut.size()) + "\r\n\r\n" + kJpOut;
    for (size_t step : {size_t(0), size_t(1), size_t(3)}) {
        Run r = respond({kGet}, ch, step, false);
        CHECK(r.out == ch_out);
        CHECK(has_event(r, "css_escape=rewritten framing=chunked"));
    }
    // Close-delimited: completed at EOF, given a Content-Length.
    const std::string cd = "HTTP/1.0 200 OK\r\nContent-Type: TEXT/CSS\r\n\r\n" + kJp;
    Run r = respond({kGet}, cd);
    CHECK(r.out == "HTTP/1.0 200 OK\r\nContent-Type: TEXT/CSS\r\nContent-Length: " +
                       std::to_string(kJpOut.size()) + "\r\n\r\n" + kJpOut);
    CHECK(has_event(r, "css_escape=rewritten framing=close"));
    // Not finished: nothing of a close-delimited sheet is released yet.
    r = respond({kGet}, cd, 0, false);
    CHECK(r.out.empty());
}

static void test_keepalive_sequence()
{
    // HTML (UTF-8, untouched), then a 304, then a CSS rewrite, then a HEAD
    // response with a length but no body, then ASCII CSS: one connection.
    const std::string html_fixed = "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: 9\r\n\r\n"
                                   "<b>\xC3\xA9</b>";
    const std::string n304 = "HTTP/1.1 304 Not Modified\r\nContent-Type: text/css\r\nContent-Length: 99\r\n\r\n";
    const std::string css = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: " +
                            std::to_string(kJp.size()) + "\r\n\r\n" + kJp;
    const std::string css_out = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: " +
                                std::to_string(kJpOut.size()) + "\r\n\r\n" + kJpOut;
    const std::string head = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 500\r\n\r\n";
    const std::string ascii = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Type: text/css\r\n\r\n"
                              "4\r\na{} \r\n0\r\n\r\n";
    const std::string all = html_fixed + n304 + css + head + ascii;
    const std::vector<std::string> reqs = {"GET / HTTP/1.1\r\n\r\n", kGet, kGet, kHead, kGet};
    for (size_t step : {size_t(0), size_t(1), size_t(5)}) {
        Run r = respond(reqs, all, step, false);
        CHECK(r.out == html_fixed + n304 + css_out + head + ascii);
        int rewrites = 0;
        for (auto &e : r.events) rewrites += e.compare(0, 21, "css_escape=rewritten ") == 0;
        CHECK(rewrites == 1);
    }
    // Interim 100 Continue does not use up the request; stray CRLF is relayed.
    const std::string cont = "HTTP/1.1 100 Continue\r\n\r\n\r\n" + css;
    Run r = respond({kGet}, cont, 1, false);
    CHECK(r.out == "HTTP/1.1 100 Continue\r\n\r\n\r\n" + css_out);
}

static void test_passthrough()
{
    // Each of these must reach the guest byte-for-byte.
    std::vector<std::pair<std::string, const char *>> cases = {
        // non-CSS types, even with the trigger bytes
        {"HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 21\r\n\r\n" + kJp, nullptr},
        {"HTTP/1.1 200 OK\r\nContent-Type: text/cssx\r\nContent-Length: 21\r\n\r\n" + kJp, nullptr},
        {"HTTP/1.1 200 OK\r\nContent-Type: application/javascript\r\n\r\n" + kJp, nullptr},
        // compressed CSS: never rewritten, one event
        {"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Encoding: gzip\r\nContent-Length: 21\r\n\r\n" + kJp,
         "css_escape=skipped reason=compressed"},
        {"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nTransfer-Encoding: gzip, chunked\r\n\r\n15\r\n" + kJp +
             "\r\n0\r\n\r\n",
         "css_escape=skipped reason=transfer-coding"},
        // not a full 200
        {"HTTP/1.1 206 Partial Content\r\nContent-Type: text/css\r\nContent-Length: 21\r\n\r\n" + kJp, nullptr},
        {"HTTP/1.1 404 Not Found\r\nContent-Type: text/css\r\nContent-Length: 21\r\n\r\n" + kJp, nullptr},
        {"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Range: bytes 0-21/22\r\nContent-Length: 21\r\n\r\n" + kJp,
         "css_escape=skipped reason=range"},
        // two Content-Types; obs-fold
        {"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Type: text/css\r\nContent-Length: 21\r\n\r\n" + kJp,
         nullptr},
        {"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nX-A: 1\r\n  2\r\nContent-Length: 21\r\n\r\n" + kJp,
         "css_escape=skipped reason=header-form"},
        // framing the parser will not follow: raw passthrough for good
        {"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 21\r\nTransfer-Encoding: chunked\r\n\r\n" + kJp,
         nullptr},
        {"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 2x\r\n\r\n" + kJp, nullptr},
        {"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 31\r\nTransfer-Encoding: chunked\r\n\r\n15\r\n" +
             kJp + "\r\n0\r\n\r\n",
         nullptr},
        {"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n" + kJp, nullptr},
        {"<html>" + kJp, nullptr},  // HTTP/0.9-style
        {"HTTP/2 200\r\n\r\n" + kJp, nullptr},
        // undeclared, not UTF-8 (#3756 u2): passed through, logged
        {"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 19\r\n\r\n#a{font-family:\"\x83\"}",
         "css_escape=skipped reason=undeclared-not-utf8"},
        // truncated by EOF
        {"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 999\r\n\r\n" + kJp,
         "css_escape=skipped reason=incomplete"},
    };
    for (auto &c : cases) {
        for (size_t step : {size_t(0), size_t(1)}) {
            Run r = respond({kGet, kGet}, c.first + c.first, step);
            CHECK(r.out == c.first + c.first);
            if (c.second) CHECK(has_event(r, c.second));
            if (r.out != c.first + c.first) fprintf(stderr, "  case: %.60s\n", c.first.c_str());
        }
    }
    // A response with no request outstanding is relayed raw.
    const std::string css = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 21\r\n\r\n" + kJp;
    Run r = respond({}, css);
    CHECK(r.out == css);
    // So is everything once too many requests are pending.
    std::vector<std::string> many(ResponseStream::kPendingMax + 1, kGet);
    r = respond(many, css);
    CHECK(r.out == css);
}

static void test_size_cap()
{
    // Content-Length above the cap: relayed as it streams, never held.
    const std::string big(kCssBodyMax + 1, 'a');
    const std::string body = kJp + big;
    const std::string cl = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: " +
                           std::to_string(body.size()) + "\r\n\r\n" + body;
    Run r = respond({kGet}, cl.substr(0, 200), 0, false);
    CHECK(r.out == cl.substr(0, 200)); // streaming, not held
    CHECK(has_event(r, "css_escape=skipped reason=too-large framing=length"));
    r = respond({kGet}, cl, 65536);
    CHECK(r.out == cl);
    // Exactly at the cap: still rewritten.
    const std::string at = kJp + std::string(kCssBodyMax - kJp.size(), 'a');
    const std::string at_cl = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: " +
                              std::to_string(at.size()) + "\r\n\r\n" + at;
    r = respond({kGet}, at_cl, 65536, false);
    CHECK(has_event(r, "css_escape=rewritten framing=length"));
    CHECK(pure_ascii(r.out));
    // Chunked and close-delimited bodies that pass the cap: released raw.
    std::string ch = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nTransfer-Encoding: chunked\r\n\r\n";
    char hex[16];
    snprintf(hex, sizeof hex, "%zx", body.size());
    ch += std::string(hex) + "\r\n" + body + "\r\n0\r\n\r\n";
    r = respond({kGet}, ch, 65536, false);
    CHECK(r.out == ch);
    CHECK(has_event(r, "css_escape=skipped reason=too-large framing=chunked"));
    const std::string cd = "HTTP/1.0 200 OK\r\nContent-Type: text/css\r\n\r\n" + body;
    r = respond({kGet}, cd, 65536);
    CHECK(r.out == cd);
    CHECK(has_event(r, "css_escape=skipped reason=too-large framing=close"));
    // The output cap: a body that would grow past kCssOutMax is relayed unchanged.
    std::string grow;
    while (grow.size() + 2 <= kCssBodyMax) grow += "\xC3\xA9";
    std::string out, why;
    CssEscapeStats st;
    CHECK(!css_escape_body(grow, "text/css", out, st, why) && why == "output-too-large");
}

static void test_reduction()
{
    auto check = [](const std::string &in, const std::string &expected, bool attr = false) {
        std::string out, again;
        CHECK(css_reduce(in, attr, out) == (expected != in));
        if (expected != in) CHECK(out == expected);
        CHECK(!css_reduce(expected, attr, again));
    };
    const std::string classic =
        "/*page*/ .a, #b:hover{COLOR:#3355ff;background:url('a;}.png') no-repeat #123;"
        "font:italic 10pt/1.5 'A;B';width:75%;border:1px solid rgb(1,2,3);"
        "margin:-.2em auto;padding:1px 2px;Display: BLOCK ! important;}"
        ".q::after{content:\"\\002192\";font-family:\"A\\\";{}\",sans-serif}p{}";
    check(classic, classic);
    check("p{font-family:\\0030D2,Arial;font-family:var(--font)}", "p{font-family:\\0030D2,Arial;}");
    check("@charset \"utf-8\";@import url(a.css);@media screen{p{display:block}"
          "@supports(display:grid){.grid{color:red}}}" + classic +
          "@keyframes t{0%{color:blue}100%{color:green}}", classic);
    check(":root{--accent:#abc}.g{display:grid;grid-template-columns:repeat(2,1fr)}"
          ".x{DISPLAY:InLiNe-FlEx!important;align-items:center;gap:1em;flex:1;animation:x;transform:none}", "");
    check("p{display:grid;color:red;width:80%;width:CALC(100% - 1em);color:var(--red);"
          "background:linear-gradient(red, blue);height:5vh;font-size:1rem;border-radius:4px;"
          "color:#abcd;color:#11223344;@media screen{color:green}&:hover{color:pink}margin:0}",
          "p{color:red;width:80%;margin:0}");
    check("display: flex; padding: 1ex; width:min(3em,4vw); color:blue", " padding: 1ex; color:blue", true);
    check("a{color:blue;/*;{}*/display:/**/grid;content:'var(;})';width:expression(1)}",
          "a{color:blue;content:'var(;})';}");
    check("a\\{b[data-x=';{}']{background:url(data:image/png;base64,abc);--foo:\"}\";display:none}",
          "a\\{b[data-x=';{}']{background:url(data:image/png;base64,abc);display:none}");
    check("a{--x:{}{}color:red;color:blue;--y:{}display:none}", "a{color:blue;}");
    // A block in a property value cannot expose the tail of that value
    // as a new declaration, even when the name uses an escaped hyphen.
    for (const char *ambiguous : {"p{\\2d -x:{}color:red;background:green}",
                                  "p{unknown:{}color:red;background:green}",
                                  "p{--x:url(/a/*);color:red}q{background:url(/b*/);display:none}",
                                  "@media screen{p{background:url(/a/*)}}q{background:url(/b*/);display:none}"})
        check(ambiguous, ambiguous);
    check("p{background:url('a/*');display:flex}", "p{background:url('a/*');}");
    // An uncertain boundary anywhere invalidates even a completed edit.
    for (const char *tail : {"p{", "}", "a{content:'bad}", "x/*", "@media{p{}", "a{color:rgb(1,2;}",
                             "a{content:\"x\ny\"}", "a{color:red}\\", "a[){color:red}", "a{color:\xff}"}) {
        const std::string bad = std::string("p{display:grid}") + tail;
        check(bad, bad);
    }
    const std::string nul = std::string("display:grid;") + '\0';
    check(nul, nul, true);
    const std::string deep = "@media" + std::string(65, '{') + std::string(65, '}');
    check(deep, deep);
    const std::string huge = std::string(kCssOutMax, ' ') + "p{display:grid}";
    check(huge, huge);
}

int main()
{
    test_reduction();
    test_escape_utf8();
    test_escape_c1_and_invalid();
    test_escape_contexts();
    test_escape_meaning_property();
    test_charset_choice();
    test_switch();
    test_request_head();
    test_reframe();
    test_keepalive_sequence();
    test_passthrough();
    test_size_cap();
    if (g_fail) {
        fprintf(stderr, "sheepssl_css_test: %d check(s) FAILED\n", g_fail);
        return 1;
    }
    printf("sheepssl_css_test: all checks passed\n");
    return 0;
}
