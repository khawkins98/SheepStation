// Offline unit test for the #47 slice 3 bridge wiring of the HTML simplifier
// (sheepssl_simplify.cpp): the NS_SHEEPSSL_SIMPLIFY switch and witness, the
// "View original" marker, the request-side Accept-Encoding policy, the
// html_simplify transform through a real ResponseStream, the independence of
// the CSS and HTML switches, and the Off-mode positive control (a stream
// built for "CSS on, simplifier off" relays exactly what the pre-slice
// CSS-only stream did). No TLS library, no network.
//
// Built and run by sheepssl-unit-test.sh, also against its mutants of
// sheepssl_simplify.cpp.
#include "sheepssl_css.h"
#include "sheepssl_html.h"
#include "sheepssl_http.h"
#include "sheepssl_image.h"
#include "sheepssl_simplify.h"

#include <cstdio>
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

struct Run {
    std::string out;
    std::vector<std::string> events;
};

static Run respond(ResponseStream &rs, const std::string &bytes, bool eof = false)
{
    Run r;
    rs.feed(bytes.data(), bytes.size(), r.out, r.events);
    if (eof) rs.finish(r.out, r.events);
    return r;
}

static bool has(const std::string &s, const std::string &needle) { return s.find(needle) != std::string::npos; }

static bool has_event_prefix(const std::vector<std::string> &ev, const std::string &prefix)
{
    for (auto &e : ev)
        if (e.compare(0, prefix.size(), prefix) == 0) return true;
    return false;
}

static std::string head_of(const std::string &resp) { return resp.substr(0, resp.find("\r\n\r\n") + 4); }

static std::string response(const std::string &extra_headers, const std::string &body, int status = 200)
{
    return "HTTP/1.1 " + std::to_string(status) + " X\r\n" + extra_headers +
           "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

static const std::string kPage = "<!DOCTYPE html><html><head><title>T</title><script>alert(1)</script></head>"
                                 "<body><section>Caf\xC3\xA9 &middot; ok</section></body></html>";
static const std::string kHtmlHeaders = "Content-Type: text/html; charset=utf-8\r\n"
                                        "ETag: \"v1\"\r\nLast-Modified: Mon, 01 Jan 2001 00:00:00 GMT\r\n"
                                        "Content-MD5: AAAA\r\nDigest: sha-256=AAAA\r\nContent-Location: /p.html\r\n"
                                        "Expires: Thu, 01 Jan 2037 00:00:00 GMT\r\nCache-Control: max-age=600\r\n"
                                        "X-Keep: 1\r\n";

// ---------------------------------------------------------- switch

static void test_switch()
{
    // decide_html_simplify(pref, env, product_default); w() is its witness.
    auto w = [](const char *pref, const char *env, bool def) {
        return format_html_simplify_witness(decide_html_simplify(pref, env, def));
    };
    // Nothing chosen: the product default, both ways.
    CHECK(w(nullptr, nullptr, true) == "html_simplify=on source=default");
    CHECK(w(nullptr, nullptr, false) == "html_simplify=off source=default");
    CHECK(w("", "", true) == "html_simplify=on source=default");
    CHECK(w("auto", nullptr, true) == "html_simplify=on source=default");
    CHECK(w("AUTO", nullptr, false) == "html_simplify=off source=default");
    // The per-Mac pref, every accepted spelling.
    for (const char *on : {"on", "1", "true", "YES"}) {
        CHECK(w(on, nullptr, false) == "html_simplify=on source=pref");
        CHECK(w(on, "auto", false) == "html_simplify=off source=default(auto)"); // env auto ignores the pref
    }
    for (const char *off : {"off", "0", "false", "No"}) {
        CHECK(w(off, nullptr, true) == "html_simplify=off source=pref");
        CHECK(w(off, "", true) == "html_simplify=off source=pref"); // empty env is unset
    }
    // The env outranks the pref in both directions.
    CHECK(w("off", "1", false) == "html_simplify=on source=env");
    CHECK(w("on", "0", true) == "html_simplify=off source=env");
    CHECK(w(nullptr, "off", true) == "html_simplify=off source=env");
    CHECK(w(nullptr, "auto", true) == "html_simplify=on source=default(auto)");
    CHECK(w("off", "AUTO", true) == "html_simplify=on source=default(auto)"); // visible over a pref Off
    // Unrecognised values are ignored as unset and flagged, never guessed.
    CHECK(w("bogus", nullptr, true) == "html_simplify=on source=default pref=refused");
    CHECK(w("bogus", nullptr, false) == "html_simplify=off source=default pref=refused");
    CHECK(w("off", "bogus", true) == "html_simplify=off source=pref env=refused");
    CHECK(w("x", "y", true) == "html_simplify=on source=default env=refused pref=refused");
    const SimplifyDecision d = decide_html_simplify("on", nullptr, false);
    CHECK(d.on && d.source == "pref" && !d.env_refused && !d.pref_refused);
}

// ---------------------------------------------------------- marker

static void test_marker()
{
    CHECK(original_view_url("") == "");
    CHECK(original_view_url("https://a.localhost/x") == "https://a.localhost/x?sheepstation-original=1");
    CHECK(original_view_url("https://a.localhost/x?q=1") == "https://a.localhost/x?q=1&sheepstation-original=1");
    // strip() is the exact inverse of the append, for every query shape.
    const char *const targets[] = {"/",          "/x",       "/x?",          "/x?a=1",       "/x?a=1&",
                                   "/x?a&&b",    "/x?a=1&b", "/x?=&",        "https://h/x",  "https://h/x?q=1",
                                   "/x?sheepstation-original=1&a=1"};
    for (const char *t : targets) {
        std::string v = original_view_url(std::string("https://h") + (t[0] == '/' ? t : t + 9));
        std::string target = v.substr(9); // drop "https://h": origin-form
        CHECK(strip_original_marker(target));
        CHECK(target == std::string(t[0] == '/' ? t : t + 9));
        std::string abs = v;
        CHECK(strip_original_marker(abs));
        CHECK(abs == std::string("https://h") + (t[0] == '/' ? t : t + 9));
    }
    // Only the exact trailing component counts.
    const char *const kept[] = {"/x",
                                "/x?a=1",
                                "/x?sheepstation-original=1&a=1",
                                "/x?zsheepstation-original=1",
                                "/x?a=1&zsheepstation-original=1",
                                "/x?a=1&sheepstation-original=10",
                                "/sheepstation-original=1",
                                "/x?a=1&sheepstation-original=1#f"};
    for (const char *t : kept) {
        std::string s = t;
        CHECK(!strip_original_marker(s));
        CHECK(s == t);
    }
}

// ---------------------------------------------------------- cache policy

static std::string cc_of(const std::string &lines)
{
    return simplified_cache_control("HTTP/1.1 200 OK\r\n" + lines + "\r\n");
}

static void test_cache_control()
{
    CHECK(cc_of("") == "no-cache");
    CHECK(cc_of("Cache-Control: max-age=600\r\n") == "no-cache, max-age=600");
    // Privacy: no-store and private survive (bank / webmail pages).
    CHECK(cc_of("Cache-Control: no-store, private\r\n") == "no-cache, no-store, private");
    CHECK(cc_of("Cache-Control: private\r\ncache-control: no-store ,private,,\r\n") == "no-cache, private, no-store");
    CHECK(cc_of("Cache-Control: No-Cache, private\r\n") == "No-Cache, private");
    // #47 slice 3 review: a field-qualified no-cache restricts only the named
    // fields, so plain no-cache is still added in front of it, also when the
    // site's own later plain no-cache was dropped as a duplicate name.
    CHECK(cc_of("Cache-Control: no-cache=\"Set-Cookie\"\r\n") == "no-cache, no-cache=\"Set-Cookie\"");
    CHECK(cc_of("Cache-Control: no-cache=\"Set-Cookie\", no-cache\r\n") == "no-cache, no-cache=\"Set-Cookie\"");
    CHECK(cc_of("Cache-Control: no-cache, no-cache=\"Set-Cookie\"\r\n") == "no-cache");
    CHECK(cc_of("Cache-Control:  no-cache , max-age=0\r\n") == "no-cache, max-age=0");
    // A Pragma no-store (nonstandard, but sites send it) becomes a real one.
    CHECK(cc_of("Pragma: no-store\r\n") == "no-cache, no-store");
    CHECK(cc_of("Pragma: no-cache\r\n") == "no-cache");
    CHECK(cc_of("Pragma: no-store\r\nCache-Control: no-store\r\n") == "no-cache, no-store");
    // Through the stream: one Cache-Control line, Pragma kept as sent.
    ResponseStream rs(bridge_transforms(false, true), "ok.localhost", 443);
    rs.request("GET /bank HTTP/1.0\r\n\r\n");
    const Run r = respond(rs, response("Content-Type: text/html\r\nCache-Control: no-store\r\nPragma: no-cache\r\n"
                                       "Cache-Control: private\r\n", "<body>x</body>"));
    const std::string h = head_of(r.out);
    CHECK(has(h, "\r\nCache-Control: no-cache, no-store, private\r\n"));
    CHECK(h.find("Cache-Control:") == h.rfind("Cache-Control:"));
    CHECK(has(h, "\r\nPragma: no-cache\r\n"));
}

// ---------------------------------------------------------- request side

static void test_request_head()
{
    bool orig = true, ae = true;
    const std::string plain = "GET /index.html HTTP/1.0\r\nHost: a.localhost\r\nAccept: */*\r\n\r\n";
    CHECK(html_request_head(plain, orig, ae) == plain && !orig && !ae);
    // Every Accept-Encoding line, any path, any case, goes.
    CHECK(html_request_head("GET /index.html HTTP/1.0\r\nAccept-Encoding: gzip\r\nHost: a\r\n"
                            "accept-encoding : deflate\r\n\r\n", orig, ae) ==
          "GET /index.html HTTP/1.0\r\nHost: a\r\n\r\n" && ae && !orig);
    // The marker goes from the request line only; the rest is untouched.
    CHECK(html_request_head("GET /p?a=1&sheepstation-original=1 HTTP/1.0\r\nReferer: /q?sheepstation-original=1\r\n\r\n",
                            orig, ae) == "GET /p?a=1 HTTP/1.0\r\nReferer: /q?sheepstation-original=1\r\n\r\n" &&
          orig && !ae);
    CHECK(html_request_head("GET https://a.localhost/p?sheepstation-original=1 HTTP/1.1\r\nAccept-Encoding: gzip\r\n\r\n",
                            orig, ae) == "GET https://a.localhost/p HTTP/1.1\r\n\r\n" && orig && ae);
    const std::string mid = "GET /p?sheepstation-original=1&a=1 HTTP/1.0\r\n\r\n";
    CHECK(html_request_head(mid, orig, ae) == mid && !orig);
    // An obs-fold continuation goes with its dropped Accept-Encoding line,
    // and only with it.
    CHECK(html_request_head("GET / HTTP/1.0\r\nAccept-Encoding: gzip,\r\n deflate\r\nX-A: 1\r\n \tfold\r\n\r\n", orig,
                            ae) == "GET / HTTP/1.0\r\nX-A: 1\r\n \tfold\r\n\r\n" && ae);
    // No line ending: forwarded as is.
    CHECK(html_request_head("GET /p?sheepstation-original=1", orig, ae) == "GET /p?sheepstation-original=1" && !orig);
}

// ---------------------------------------------------------- the transform

static void test_transform()
{
    // Rewritten: new type, cache policy, validators gone, banner with the opt-out link.
    {
        ResponseStream rs(bridge_transforms(true, true), "ok.localhost", 443);
        std::vector<std::string> rev;
        const std::string sent = rs.request("GET /p?a=1 HTTP/1.0\r\nHost: ok.localhost\r\nAccept-Encoding: gzip\r\n\r\n",
                                            &rev);
        CHECK(sent == "GET /p?a=1 HTTP/1.0\r\nHost: ok.localhost\r\n\r\n");
        CHECK(rev.empty());
        const Run r = respond(rs, response(kHtmlHeaders, kPage));
        const std::string h = head_of(r.out);
        CHECK(has(h, "\r\nContent-Type: text/html; charset=iso-8859-1\r\n"));
        CHECK(has(h, "\r\nCache-Control: no-cache, max-age=600\r\n"));
        CHECK(has(h, "\r\nExpires: Thu, 01 Jan 1970 00:00:00 GMT\r\n") && !has(h, "2037"));
        for (const char *d : {"ETag", "Last-Modified", "Content-MD5", "Digest", "Content-Location"})
            CHECK(!has(h, std::string("\r\n") + d + ":"));
        CHECK(has(h, "\r\nX-Keep: 1\r\n"));
        const std::string body = r.out.substr(h.size());
        CHECK(has(h, "Content-Length: " + std::to_string(body.size()) + "\r\n"));
        CHECK(!has(body, "<script") && !has(body, "alert"));
        CHECK(has(body, "Caf&eacute; &middot; ok"));
        CHECK(has(body, "Simplified by SheepStation"));
        CHECK(has(body, "<a href=\"https://ok.localhost/p?a=1&amp;sheepstation-original=1\">View original</a>"));
        CHECK(r.events.size() == 1 && has_event_prefix(r.events, "html_simplify=rewritten framing=length"));
        CHECK(r.events.size() == 1 && has(r.events[0], " scripts=1 ") && has(r.events[0], " link=1"));
    }
    // The opt-out: marker removed before upstream, flagged, response relayed byte for byte.
    {
        ResponseStream rs(bridge_transforms(true, true), "ok.localhost", 443);
        std::vector<std::string> rev;
        const std::string sent =
            rs.request("GET /p?a=1&sheepstation-original=1 HTTP/1.0\r\nAccept-Encoding: gzip\r\n\r\n", &rev);
        CHECK(sent == "GET /p?a=1 HTTP/1.0\r\n\r\n");
        CHECK(rev.size() == 1 && rev[0] == "html_simplify=original");
        const std::string resp = response(kHtmlHeaders, kPage);
        const Run r = respond(rs, resp);
        CHECK(r.out == resp && r.events.empty());
        // The flag is per request: the next page on the same connection is simplified.
        rs.request("GET /p HTTP/1.0\r\n\r\n");
        CHECK(has_event_prefix(respond(rs, resp).events, "html_simplify=rewritten"));
    }
    // A hostile path: the banner link stays one attribute.
    {
        ResponseStream rs(bridge_transforms(false, true), "ok.localhost", 443);
        rs.request("GET /a\"b<c>'d HTTP/1.0\r\n\r\n");
        const Run r = respond(rs, response("Content-Type: text/html\r\n", "<body>x</body>"));
        CHECK(has(r.out, "href=\"https://ok.localhost/a&quot;b&lt;c&gt;'d?sheepstation-original=1\""));
    }
    // No origin (invalid upstream name): simplified, banner without a link.
    {
        ResponseStream rs(bridge_transforms(false, true), "bad host", 443);
        rs.request("GET /p HTTP/1.0\r\n\r\n");
        const Run r = respond(rs, response("Content-Type: text/html\r\n", "<body>x</body>"));
        CHECK(has(r.out, "Simplified by SheepStation") && !has(r.out, "View original"));
        CHECK(r.events.size() == 1 && has(r.events[0], " link=0"));
    }
    // Not owned: HEAD, non-200, other types, two Content-Types. Relayed exactly.
    struct Case {
        const char *req;
        std::string resp;
    };
    const Case untouched[] = {
        {"HEAD /p HTTP/1.0\r\n\r\n", "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 14\r\n\r\n"},
        {"GET /p HTTP/1.0\r\n\r\n", response("Content-Type: text/html\r\n", kPage, 404)},
        {"GET /p HTTP/1.0\r\n\r\n", response("Content-Type: text/plain\r\n", kPage)},
        {"GET /p HTTP/1.0\r\n\r\n", response("Content-Type: application/xhtml+xml\r\n", kPage)},
        {"GET /p HTTP/1.0\r\n\r\n", response("Content-Type: text/html\r\nContent-Type: text/html\r\n", kPage)},
        {"GET /p HTTP/1.0\r\n\r\n", response("", kPage)},
    };
    for (auto &c : untouched) {
        ResponseStream rs(bridge_transforms(true, true), "ok.localhost", 443);
        rs.request(c.req);
        const Run r = respond(rs, c.resp);
        CHECK(r.out == c.resp && r.events.empty());
    }
    // Owned but not rewritable: relayed exactly, one skip event.
    struct Skip {
        std::string resp;
        const char *event;
    };
    const Skip skips[] = {
        {response("Content-Type: text/html\r\nContent-Encoding: gzip\r\n", "\x1f\x8b"),
         "html_simplify=skipped reason=compressed"},
        {response("Content-Type: text/html; charset=shift_jis\r\n", kPage), "html_simplify=skipped reason=charset"},
        {"HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " + std::to_string(kHtmlBodyMax + 1) +
             "\r\n\r\n",
         "html_simplify=skipped reason=too-large"},
    };
    for (auto &c : skips) {
        ResponseStream rs(bridge_transforms(true, true), "ok.localhost", 443);
        rs.request("GET /p HTTP/1.0\r\n\r\n");
        const Run r = respond(rs, c.resp);
        CHECK(r.out == c.resp);
        CHECK(r.events.size() == 1 && has_event_prefix(r.events, c.event));
    }
    // A body exactly at the cap is held and simplified (the cap is the
    // simplifier's own). Mostly script, so the output fits kHtmlOutMax.
    {
        ResponseStream rs(bridge_transforms(false, true), "ok.localhost", 443);
        rs.request("GET /p HTTP/1.0\r\n\r\n");
        const std::string big = "<body><script>" + std::string(kHtmlBodyMax - 23, 'a') + "</script>";
        CHECK(big.size() == kHtmlBodyMax);
        const Run r = respond(rs, response("Content-Type: text/html\r\n", big));
        CHECK(has_event_prefix(r.events, "html_simplify=rewritten"));
    }
    // wants() itself refuses a HEAD (the stream never offers a bodiless
    // response, so this guards the transform if it is ever used elsewhere).
    {
        Request head_req, get_req;
        head_req.method = "HEAD";
        get_req.method = "GET";
        const std::string h = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n";
        CHECK(!html_simplify_transform().wants(head_req, 200, h));
        CHECK(html_simplify_transform().wants(get_req, 200, h));
        get_req.flags.push_back(kOriginalFlag);
        CHECK(!html_simplify_transform().wants(get_req, 200, h));
    }
    CHECK(html_simplify_transform().body_max() == kHtmlBodyMax);
    CHECK(html_simplify_transform().out_max() == kHtmlOutMax);
    CHECK(std::strcmp(html_simplify_transform().name(), "html_simplify") == 0);
}

// ---------------------------------------------------------- switches are independent

static void test_sheet_reduction()
{
    const std::string headers = "Content-Type: text/css\r\nETag: v1\r\nLast-Modified: yesterday\r\n"
                                "Cache-Control: private, no-store\r\n";
    const std::string sheet = response(headers, "p{display:grid;color:red}");
    auto fetch = [](bool css, bool simplify, const std::string &wire, const std::string &path = "/theme") {
        ResponseStream rs(bridge_transforms(css, simplify), "ok.localhost", 443);
        rs.request("GET " + path + " HTTP/1.1\r\n\r\n");
        return respond(rs, wire);
    };
    CHECK(fetch(true, false, sheet).out == sheet);
    CHECK(fetch(false, true, sheet).out == sheet);
    CHECK(fetch(true, true, sheet, "/theme?sheepstation-original=1").out == sheet);
    const Run r = fetch(true, true, sheet);
    const std::string h = head_of(r.out);
    CHECK(r.out.substr(h.size()) == "p{color:red}");
    CHECK(has(h, "Content-Length: 12\r\n"));
    CHECK(has(h, "Cache-Control: no-cache, private, no-store\r\n"));
    CHECK(has(h, "Expires: ") && !has(h, "ETag:") && !has(h, "Last-Modified:"));
    CHECK(r.events.size() == 1 && has(r.events.front(), "reduced=1"));

    const std::string mixed = response(headers, "p{display:flex;font-family:'\xC3\xA9'}");
    CHECK(has(fetch(true, true, mixed).out, "p{font-family:'\\0000E9'}"));
    const std::string malformed = response(headers, "p{display:flex;font-family:'\xC3\xA9'");
    CHECK(fetch(true, true, malformed).out == fetch(true, false, malformed).out);
    CHECK(has(fetch(true, true, malformed).out, "\\0000E9"));
    for (const auto &wire : {response(headers, "p{color:red}"), response(headers, "p{display:flex"),
                             response("Content-Type: text/css; charset=utf-16\r\n", "p{display:flex}"),
                             response(headers + "Content-Encoding: gzip\r\n", "p{display:flex}")})
        CHECK(fetch(true, true, wire).out == wire);
}

static void test_independence()
{
    CHECK(bridge_transforms(false, false).empty());
    {
        const auto t = bridge_transforms(true, false);
        CHECK(t.size() == 1 && t[0] == &css_escape_transform());
    }
    {
        // The WebP/AVIF converter (#47 slice 5) rides on the simplifier's
        // switch, last, wherever ImageIO decodes both formats.
        const auto t = bridge_transforms(false, true);
        const size_t img = images_convertible() ? 1 : 0;
        CHECK(t.size() == 1 + img && t[0] == &html_simplify_transform());
        CHECK(!img || t.back() == &image_convert_transform());
    }
    {
        const auto t = bridge_transforms(true, true);
        const size_t img = images_convertible() ? 1 : 0;
        CHECK(t.size() == 2 + img && t[0] != &css_escape_transform() && t[1] == &html_simplify_transform());
        CHECK(!img || t.back() == &image_convert_transform());
    }
    const std::string css = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 21\r\n\r\n"
                            "#a{font-family:\"\xE3\x83\x92\"}";
    const std::string html = response("Content-Type: text/html\r\n", kPage);
    // HTML only: a sheet passes untouched; pages are simplified; every request loses Accept-Encoding.
    {
        ResponseStream rs(bridge_transforms(false, true), "ok.localhost", 443);
        CHECK(rs.request("GET /s.css HTTP/1.0\r\nAccept-Encoding: gzip\r\n\r\n") == "GET /s.css HTTP/1.0\r\n\r\n");
        CHECK(respond(rs, css).out == css);
        rs.request("GET /p HTTP/1.0\r\n\r\n");
        CHECK(has_event_prefix(respond(rs, html).events, "html_simplify=rewritten"));
    }
    // CSS only: pages untouched, non-.css heads (marker included) forwarded as written.
    {
        ResponseStream rs(bridge_transforms(true, false), "ok.localhost", 443);
        const std::string h = "GET /p?sheepstation-original=1 HTTP/1.0\r\nAccept-Encoding: gzip\r\n\r\n";
        std::vector<std::string> rev;
        CHECK(rs.request(h, &rev) == h && rev.empty());
        CHECK(respond(rs, html).out == html);
        rs.request("GET /s.css HTTP/1.0\r\n\r\n");
        CHECK(has_event_prefix(respond(rs, css).events, "css_escape=rewritten"));
    }
    // Both on: each response goes to its own transform.
    {
        ResponseStream rs(bridge_transforms(true, true), "ok.localhost", 443);
        rs.request("GET /s.css HTTP/1.0\r\n\r\n");
        rs.request("GET /p HTTP/1.0\r\n\r\n");
        const Run r = respond(rs, css + html);
        CHECK(r.events.size() == 2 && has_event_prefix(r.events, "css_escape=rewritten") &&
              has_event_prefix(r.events, "html_simplify=rewritten"));
    }
}

// ---------------------------------------------------------- Off-mode positive control

// With the simplifier off, the bridge's stream must behave exactly as the
// pre-slice-3 one ({&css_escape_transform()}): same upstream heads, same
// guest bytes, same events, for a corpus that includes pages, sheets, the
// opt-out marker, chunked and close-delimited bodies, HEAD and 304.
static void test_off_control()
{
    const char *const heads[] = {
        "GET /p?sheepstation-original=1 HTTP/1.1\r\nHost: ok.localhost\r\nAccept-Encoding: gzip\r\n\r\n",
        "GET /s.css HTTP/1.1\r\nHost: ok.localhost\r\nAccept-Encoding: gzip\r\n\r\n",
        "HEAD /p HTTP/1.1\r\nHost: ok.localhost\r\n\r\n",
        "GET /c HTTP/1.1\r\nHost: ok.localhost\r\n\r\n",
        "GET /n HTTP/1.1\r\nHost: ok.localhost\r\n\r\n",
        "GET /z HTTP/1.1\r\nHost: ok.localhost\r\nAccept-Encoding: gzip\r\n\r\n",
    };
    const std::string css_body = "#a{font-family:\"\xE3\x83\x92\"}";
    const std::string chunked_page = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nTransfer-Encoding: chunked\r\n\r\n" +
                                     std::string("5\r\n<body\r\n3\r\n>x<\r\n0\r\n\r\n");
    const std::string bytes = response(kHtmlHeaders, kPage) +
                              response("Content-Type: text/css\r\nETag: \"c\"\r\n", css_body) +
                              "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 99\r\n\r\n" +
                              chunked_page + "HTTP/1.1 304 Not Modified\r\nETag: \"v1\"\r\n\r\n" +
                              "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\n\r\n<body>close" + kPage;
    for (size_t step : {size_t(1), size_t(7), bytes.size()}) {
        ResponseStream before({&css_escape_transform()}, "ok.localhost", 443);
        ResponseStream after(bridge_transforms(true, false), "ok.localhost", 443);
        for (const char *h : heads) {
            std::vector<std::string> ea;
            CHECK(before.request(h) == after.request(h, &ea));
            CHECK(ea.empty());
        }
        Run a, b;
        for (size_t i = 0; i < bytes.size(); i += step) {
            const size_t n = std::min(step, bytes.size() - i);
            before.feed(bytes.data() + i, n, b.out, b.events);
            after.feed(bytes.data() + i, n, a.out, a.events);
        }
        before.finish(b.out, b.events);
        after.finish(a.out, a.events);
        CHECK(a.out == b.out);
        CHECK(a.events == b.events);
        // And the CSS-only stream really did rewrite the sheet (the control is live).
        CHECK(has_event_prefix(a.events, "css_escape=rewritten"));
        // ... and left every page byte-identical to what the site sent.
        CHECK(has(a.out, kPage) && has(a.out, "<body>close"));
    }
    // Both switches off: the bridge bypasses the stream; an empty stream is
    // also a byte-for-byte relay.
    ResponseStream none(bridge_transforms(false, false), "ok.localhost", 443);
    for (const char *h : heads) CHECK(none.request(h) == h);
    Run r;
    none.feed(bytes.data(), bytes.size(), r.out, r.events);
    none.finish(r.out, r.events);
    CHECK(r.out == bytes && r.events.empty());
}

int main()
{
    test_switch();
    test_marker();
    test_request_head();
    test_cache_control();
    test_transform();
    test_sheet_reduction();
    test_independence();
    test_off_control();
    if (g_fail) {
        fprintf(stderr, "sheepssl_simplify_test: %d check(s) FAILED\n", g_fail);
        return 1;
    }
    printf("sheepssl_simplify_test: PASS\n");
    return 0;
}
