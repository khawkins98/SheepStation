// Offline unit test for SheepSSL's HTTP response framing (#47):
// sheepssl_http.cpp's header helpers and the BodyTransform contract of
// ResponseStream (first owner wins, each owner's own cap, header replacement,
// the request-head hook). The framing itself is exercised through the CSS
// transform in sheepssl_css_test.cpp. No TLS library, no network.
//
// Built and run by sheepssl-unit-test.sh (make -C SheepShaver
// sheepssl-unit-test), also against its mutants of sheepssl_http.cpp.
#include "sheepssl_css.h"
#include "sheepssl_http.h"

#include <cctype>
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

// A second transform for a different content type: upper-cases text/plain
// 200 bodies of at most 64 bytes and relabels them, so the tests can tell
// which transform (if any) handled each response. A request whose target
// ends in "?original" is marked and then left alone (the per-request
// opt-out the HTML slice needs); a few magic bodies exercise the refusals.
class UpperTransform : public BodyTransform {
public:
    explicit UpperTransform(bool greedy = false) : greedy_(greedy) {}
    const char *name() const override { return "upper"; }
    std::string request_head(const std::string &head, Request &req) const override
    {
        const std::string tail = "?original";
        if (req.target.size() >= tail.size() && req.target.compare(req.target.size() - tail.size(), tail.size(), tail) == 0)
            req.flags.push_back("original");
        // Marks the head so the test can see the chain order.
        const size_t eol = head.find("\r\n");
        return eol == std::string::npos ? head : head.substr(0, eol + 2) + "X-Upper: 1\r\n" + head.substr(eol + 2);
    }
    bool wants(const Request &req, int status, const std::string &head) const override
    {
        if (req.has_flag("original")) return false;
        if (greedy_) return true;
        const std::vector<std::string> ct = values_of(head, "content-type");
        return status == 200 && ct.size() == 1 && media_type(ct.front()) == "text/plain";
    }
    size_t body_max() const override { return 64; }
    size_t out_max() const override { return 64; }
    bool apply(const Request &req, const std::string &body, const std::string &content_type, BodyRewrite &rw,
               std::string &why) const override
    {
        if (body == "decline") { why = "declined"; return false; }
        rw.body = body;
        for (auto &c : rw.body) c = char(std::toupper(static_cast<unsigned char>(c)));
        if (body == "grow") rw.body = std::string(65, 'G'); // past out_max
        rw.set_headers.push_back({"Content-Type", "text/plain; charset=x-upper; was=" + media_type(content_type)});
        rw.set_headers.push_back({" x-upper ", "done"});      // trimmed, matched case-insensitively
        rw.set_headers.push_back({"Content-Length", "1"});     // ignored: the stream owns framing
        rw.set_headers.push_back({"Transfer-Encoding", "x"}); // ignored too
        rw.set_headers.push_back({"X-Original-URL", req.url.empty() ? "-" : req.url});
        rw.drop_headers.push_back("ETag");
        rw.drop_headers.push_back(" last-modified ");
        rw.drop_headers.push_back("Content-Length"); // framing: ignored (the stream writes it)
        if (body == "crlf") rw.set_headers.push_back({"X-A", "1\r\nX-Evil: 1"});
        if (body == "lf") rw.set_headers.push_back({"X-A\n", "1"});
        if (body == "nul") rw.set_headers.push_back({"X-A", std::string("1\0", 2)});
        if (body == "colon") rw.set_headers.push_back({"X-A: b", "1"});
        if (body == "empty") rw.set_headers.push_back({" ", "1"});
        rw.detail = "upper=1";
        return true;
    }

private:
    bool greedy_;
};

struct Run {
    std::string out;
    std::vector<std::string> events;
};

static Run respond(ResponseStream &rs, const std::string &bytes, size_t step = 0, bool eof = false)
{
    Run run;
    if (!step) step = bytes.size() ? bytes.size() : 1;
    for (size_t i = 0; i < bytes.size(); i += step)
        rs.feed(bytes.data() + i, std::min(step, bytes.size() - i), run.out, run.events);
    if (eof) rs.finish(run.out, run.events);
    return run;
}

static bool has_event(const Run &r, const std::string &e)
{
    for (auto &x : r.events)
        if (x == e) return true;
    return false;
}

static const std::string kGet = "GET /x HTTP/1.1\r\nHost: a.localhost\r\n\r\n";
static const std::string kJp = "#a{font-family:\"\xE3\x83\x92\"}";
static const std::string kJpOut = "#a{font-family:\"\\0030D2\"}";
static const std::string kCss = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 21\r\n\r\n" + kJp;
static const std::string kCssOut = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 25\r\n\r\n" + kJpOut;
static const std::string kPlain = "HTTP/1.1 200 OK\r\nX-A: 1\r\ncontent-type: Text/Plain\r\nETag: \"v1\"\r\nX-B: 2\r\n"
                                  "Last-Modified: Mon, 01 Jan 2001 00:00:00 GMT\r\n"
                                  "Transfer-Encoding: chunked\r\nTrailer: X-T\r\n\r\n3\r\nabc\r\n0\r\nX-T: 1\r\n\r\n";
static const std::string kPlainOut = "HTTP/1.1 200 OK\r\nX-A: 1\r\nContent-Type: text/plain; charset=x-upper; was=text/plain\r\n"
                                     "X-B: 2\r\nx-upper: done\r\nX-Original-URL: https://a.localhost/x\r\n"
                                     "Content-Length: 3\r\n\r\nABC";
static const std::string kHtml = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: 3\r\n\r\nabc";

static void test_header_helpers()
{
    const std::string h = "HTTP/1.1 200 OK\r\nA: 1\r\nContent-Type : text/CSS ; Charset=\"UTF-8\"\nb:  x y \r\na:2\r\n\r\n";
    const std::vector<std::string> lines = header_lines(h);
    CHECK(lines.size() == 4 && lines[0] == "A: 1" && lines[2] == "b:  x y " && lines[3] == "a:2");
    CHECK(field_name("Content-Type : x") == "content-type");
    CHECK(field_name("no colon").empty());
    const std::vector<std::string> a = values_of(h, "a");
    CHECK(a.size() == 2 && a[0] == "1" && a[1] == "2");
    CHECK(values_of(h, "b").front() == "x y");
    const std::string ct = values_of(h, "content-type").front();
    CHECK(media_type(ct) == "text/css");
    CHECK(charset_param(ct) == "UTF-8");
    CHECK(charset_param("text/css; foo=bar; charset=latin1") == "latin1");
    CHECK(charset_param("text/css").empty());
    CHECK(media_type("TEXT/HTML") == "text/html");
}

// The #47 extension point: a second transform claims its own type while the
// CSS escape's output and events are exactly what it is alone.
static void test_second_transform()
{
    const UpperTransform upper;
    const std::string all = kCss + kPlain + kHtml + kCss;
    for (size_t step : {size_t(0), size_t(1), size_t(4)}) {
        ResponseStream rs({&css_escape_transform(), &upper}, "a.localhost");
        for (int k = 0; k < 4; ++k) rs.on_request(kGet);
        Run r = respond(rs, all, step);
        CHECK(r.out == kCssOut + kPlainOut + kHtml + kCssOut);
        CHECK(r.events.size() == 3);
        CHECK(has_event(r, "css_escape=rewritten framing=length bytes_in=21 bytes_out=25 escaped=1 replaced=0"));
        CHECK(has_event(r, "upper=rewritten framing=chunked bytes_in=3 bytes_out=3 upper=1"));
        // The same bytes through the CSS escape alone: text/plain untouched,
        // CSS byte-identical to the two-transform run.
        ResponseStream css_only({&css_escape_transform()});
        for (int k = 0; k < 4; ++k) css_only.on_request(kGet);
        Run c = respond(css_only, all, step);
        CHECK(c.out == kCssOut + kPlain + kHtml + kCssOut);
        CHECK(c.events.size() == 2);
    }
    // First owner wins: a transform that wants everything, listed first,
    // takes the sheet too (and the CSS escape is never asked).
    const UpperTransform greedy(true);
    ResponseStream g({&greedy, &css_escape_transform()});
    g.on_request(kGet);
    Run r = respond(g, kCss);
    CHECK(r.out.find("Content-Type: text/plain; charset=x-upper; was=text/css\r\n") != std::string::npos);
    CHECK(r.events.size() == 1 && r.events[0].compare(0, 16, "upper=rewritten ") == 0);
    // Listed after the CSS escape, it gets everything else but not the sheet.
    ResponseStream g2({&css_escape_transform(), &greedy});
    g2.on_request(kGet);
    g2.on_request(kGet);
    r = respond(g2, kCss + kHtml);
    CHECK(r.out.compare(0, kCssOut.size(), kCssOut) == 0);
    CHECK(r.out.find("was=text/html") != std::string::npos);
}

static void test_owner_cap_and_decline()
{
    const UpperTransform upper;
    // Over the owner's own cap (64), whatever the CSS cap: streamed, one event.
    const std::string body(65, 'a');
    const std::string big = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 65\r\n\r\n" + body;
    ResponseStream rs({&css_escape_transform(), &upper});
    rs.on_request(kGet);
    Run r = respond(rs, big);
    CHECK(r.out == big);
    CHECK(has_event(r, "upper=skipped reason=too-large framing=length"));
    // Close-delimited past the cap: released as it stands.
    const std::string cd = "HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\n\r\n" + body;
    ResponseStream rc({&upper});
    rc.on_request(kGet);
    r = respond(rc, cd, 0, true);
    CHECK(r.out == cd);
    CHECK(has_event(r, "upper=skipped reason=too-large framing=close"));
    // A declined body goes out exactly as received, with the owner's reason.
    const std::string dec = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 7\r\n\r\ndecline";
    ResponseStream rd({&upper});
    rd.on_request(kGet);
    r = respond(rd, dec);
    CHECK(r.out == dec);
    CHECK(has_event(r, "upper=skipped reason=declined framing=length bytes=7"));
    // Generic holding rules apply to every owner, named by it.
    const std::string gz = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Encoding: gzip\r\nContent-Length: 3\r\n\r\nabc";
    ResponseStream rg({&upper});
    rg.on_request(kGet);
    r = respond(rg, gz);
    CHECK(r.out == gz);
    CHECK(has_event(r, "upper=skipped reason=compressed framing=length"));
}

static void test_request_hook()
{
    const UpperTransform upper;
    // The chain runs in order; the CSS escape strips Accept-Encoding on .css.
    const std::string req = "GET /s.css HTTP/1.1\r\nHost: a\r\nAccept-Encoding: gzip\r\n\r\n";
    ResponseStream rs({&css_escape_transform(), &upper});
    CHECK(rs.request(req) == "GET /s.css HTTP/1.1\r\nX-Upper: 1\r\nHost: a\r\n\r\n");
    ResponseStream css_only({&css_escape_transform()});
    bool stripped = false;
    CHECK(css_only.request(req) == css_request_head(req, stripped) && stripped);
    const std::string html = "GET /i.html HTTP/1.1\r\nAccept-Encoding: gzip\r\n\r\n";
    CHECK(css_only.request(html) == html);
    // request() records the head: a HEAD response has no body to wait for.
    ResponseStream rh({&css_escape_transform()});
    rh.request("HEAD /s.css HTTP/1.1\r\n\r\n");
    rh.request(kGet);
    const std::string head_resp = "HTTP/1.1 200 OK\r\nContent-Type: text/css\r\nContent-Length: 99\r\n\r\n";
    Run r = respond(rh, head_resp + kCss);
    CHECK(r.out == head_resp + kCssOut);
    // No transforms: a plain framing follower, byte-for-byte.
    ResponseStream none({});
    none.request(kGet);
    r = respond(none, kCss);
    CHECK(r.out == kCss && r.events.empty());
}

// A set field replaces the FIRST line of that name in place; later lines of
// the same name are dropped, so the guest never sees two Content-Types.
static void test_set_header_duplicates()
{
    const UpperTransform greedy(true);
    const std::string dup = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-B: 2\r\ncontent-type: text/html\r\n"
                            "X-Upper: a\r\nX-UPPER: b\r\nContent-Length: 3\r\n\r\nabc";
    ResponseStream rs({&greedy}, "a.localhost");
    rs.on_request(kGet);
    Run r = respond(rs, dup);
    CHECK(r.out == "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=x-upper; was=text/plain\r\nX-B: 2\r\n"
                   "x-upper: done\r\nX-Original-URL: https://a.localhost/x\r\nContent-Length: 3\r\n\r\nABC");
}

// The request record: method, target, absolute URL, and per-request flags.
static void test_request_context()
{
    // What the transform sees, through the URL it writes into the head.
    // The url is always https:// + the host the bridge verified (the stream's
    // upstream host) + the target's path: never the guest's Host field, never
    // an absolute-form target's scheme or authority.
    struct Case {
        const char *upstream; // the bridge-verified host passed to the stream
        unsigned port;
        const char *head;
        const char *url;
    };
    const Case cases[] = {
        {"real.example", 443, "GET /p?q=1 HTTP/1.1\r\nHost: real.example\r\n\r\n", "https://real.example/p?q=1"},
        {"real.example", 8443, "GET /p HTTP/1.1\r\nHost: real.example:8443\r\n\r\n", "https://real.example:8443/p"},
        // A query holding "://" is still origin-form: no open redirect into the link.
        {"real.example", 443, "GET /redirect?u=https://evil.example/ HTTP/1.1\r\nHost: real.example\r\n\r\n",
         "https://real.example/redirect?u=https://evil.example/"},
        // Absolute form: its scheme and authority are discarded.
        {"real.example", 443, "GET http://evil.example/x?y HTTP/1.0\r\nHost: real.example\r\n\r\n",
         "https://real.example/x?y"},
        {"real.example", 443, "GET https://evil.example HTTP/1.0\r\n\r\n", "https://real.example/"},
        {"real.example", 443, "GET https://evil.example?q HTTP/1.0\r\n\r\n", "https://real.example/?q"},
        // Host absent (the bridge chose the name from DNS): the url still has it.
        {"real.example", 443, "GET /p HTTP/1.0\r\n\r\n", "https://real.example/p"},
        // The guest's Host field is never used, hostile or not.
        {"real.example", 443, "GET /p HTTP/1.1\r\nHost: a b\"<x>\r\n\r\n", "https://real.example/p"},
        {"real.example", 443, "GET /p HTTP/1.1\r\nHost: other.example\r\n\r\n", "https://real.example/p"},
        {"[2001:db8::1]", 443, "GET /p HTTP/1.1\r\n\r\n", "https://[2001:db8::1]/p"},
        // No usable origin, or no nameable path: no url.
        {"", 443, "GET /p HTTP/1.1\r\nHost: a\r\n\r\n", "-"},
        {"a b\"<x>", 443, "GET /p HTTP/1.1\r\nHost: a\r\n\r\n", "-"},  // fails host_name_ok
        {"Real.Example", 443, "GET /p HTTP/1.1\r\n\r\n", "-"},        // not canonical
        {"real.example", 0, "GET /p HTTP/1.1\r\n\r\n", "-"},
        {"real.example", 443, "GET * HTTP/1.1\r\n\r\n", "-"},
        {"real.example", 443, "GET x?u=https://evil.example/p HTTP/1.1\r\n\r\n", "-"}, // "?" before "://"
        {"real.example", 443, "GET ://evil.example/p HTTP/1.1\r\n\r\n", "-"},
    };
    const UpperTransform upper;
    const std::string plain = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 1\r\n\r\nz";
    for (const Case &c : cases) {
        ResponseStream rs({&upper}, c.upstream, c.port);
        rs.on_request(c.head);
        Run r = respond(rs, plain);
        const std::string want = std::string("X-Original-URL: ") + c.url + "\r\n";
        CHECK(r.out.find(want) != std::string::npos);
        CHECK(r.out.find("evil") == std::string::npos || std::string(c.url).find("evil") != std::string::npos);
        CHECK(r.out.find('<') == std::string::npos && r.out.find('"') == std::string::npos);
        if (r.out.find(want) == std::string::npos) fprintf(stderr, "  case: %s\n", c.head);
    }
    // A flag set by request_head() reaches wants(): the opt-out request's
    // response is untouched, the next one is rewritten.
    ResponseStream rs({&css_escape_transform(), &upper}, "a");
    // With an events vector, each flag a hook adds is reported once, named
    // by the transform that added it; an unflagged request reports nothing.
    std::vector<std::string> fe;
    rs.request("GET /p?original HTTP/1.1\r\nHost: a\r\n\r\n", &fe);
    CHECK(fe.size() == 1 && fe[0] == "upper=original");
    fe.clear();
    rs.request("GET /p HTTP/1.1\r\nHost: a\r\n\r\n", &fe);
    CHECK(fe.empty());
    Run r = respond(rs, plain + plain);
    CHECK(r.out.compare(0, plain.size(), plain) == 0);
    CHECK(r.out.find("X-Original-URL: https://a/p\r\n", plain.size()) != std::string::npos);
    CHECK(r.events.size() == 1);
    // A HEAD is still recognised from the record.
    ResponseStream rh({&upper});
    rh.request("HEAD /p HTTP/1.1\r\nHost: a\r\n\r\n");
    rh.request("GET /p HTTP/1.1\r\nHost: a\r\n\r\n");
    const std::string head_resp = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 1\r\n\r\n";
    r = respond(rh, head_resp + plain);
    CHECK(r.out.compare(0, head_resp.size(), head_resp) == 0);
    CHECK(r.out.find("\r\n\r\nZ") != std::string::npos);
}

// Header injection and the output cap: the response goes out as received.
static void test_refusals()
{
    const UpperTransform upper;
    const struct {
        const char *body;
        const char *reason;
    } cases[] = {{"crlf", "bad-header"}, {"lf", "bad-header"},   {"nul", "bad-header"},
                 {"colon", "bad-header"}, {"empty", "bad-header"}, {"grow", "output-too-large"}};
    for (auto &c : cases) {
        const std::string b = c.body;
        const std::string resp = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nETag: \"v\"\r\nContent-Length: " +
                                 std::to_string(b.size()) + "\r\n\r\n" + b;
        ResponseStream rs({&upper});
        rs.on_request(kGet);
        Run r = respond(rs, resp);
        CHECK(r.out == resp);
        CHECK(has_event(r, std::string("upper=skipped reason=") + c.reason + " framing=length bytes=" +
                               std::to_string(b.size())));
    }
}

// Once the stream stops interpreting, it stops recording requests: a long
// kept-alive connection must not grow the queue for its whole life.
static void test_pending_bounded()
{
    const UpperTransform upper;
    ResponseStream rs({&css_escape_transform(), &upper}, "a.localhost");
    size_t recorded = 0;
    for (size_t k = 0; k < 10 * ResponseStream::kPendingMax; ++k) recorded += rs.on_request(kGet);
    CHECK(recorded == ResponseStream::kPendingMax + 1); // the one that tips it over is still counted
    // request() still returns the bytes to send (rewritten by the hooks).
    CHECK(rs.request(kGet) == "GET /x HTTP/1.1\r\nX-Upper: 1\r\nHost: a.localhost\r\n\r\n");
    // Lost: everything from here is relayed raw.
    Run r = respond(rs, kCss);
    CHECK(r.out == kCss && rs.passthrough());
    // Passthrough (not HTTP/1.x): nothing more is recorded either.
    ResponseStream p({&css_escape_transform()});
    CHECK(p.on_request(kGet));
    r = respond(p, "<html>");
    CHECK(p.passthrough() && r.out == "<html>");
    CHECK(!p.on_request(kGet));
    CHECK(p.request(kGet) == kGet);
    // 101 Switching Protocols hands the connection over: same.
    ResponseStream u({});
    CHECK(u.on_request(kGet));
    respond(u, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: x\r\n\r\n");
    CHECK(u.passthrough() && !u.on_request(kGet));
}

// The process-wide hold budget (#47 review): an exhausted budget relays the
// response as received with one "budget" event, and every way a stream stops
// holding (ended, abandoned, passthrough, lost, destroyed) gives its bytes back.
static void test_hold_budget()
{
    UpperTransform upper;
    const std::string req = "GET /p HTTP/1.1\r\nHost: a\r\n\r\n";
    const std::string body20 = "abcdefghijklmnopqrst";
    const std::string resp20 = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: 20\r\n\r\n" + body20;
    // HoldBudget itself.
    {
        HoldBudget b(10);
        CHECK(b.take(6) && b.used() == 6);
        CHECK(!b.take(5) && b.used() == 6);
        CHECK(b.take(4) && b.used() == 10);
        CHECK(!b.take(1));
        b.give(10);
        CHECK(b.used() == 0 && !b.take(11) && b.max() == 10);
    }
    // Exhausted: relayed exactly, one event, nothing left charged.
    {
        HoldBudget b(10);
        ResponseStream rs({&upper}, "a", 443, &b);
        rs.request(req);
        Run r = respond(rs, resp20, 3);
        CHECK(r.out == resp20);
        CHECK(r.events.size() == 1 && r.events[0] == "upper=skipped reason=budget framing=length");
        CHECK(b.used() == 0);
    }
    // Within budget: charged while held, released when the response ends.
    {
        HoldBudget b(100);
        ResponseStream rs({&upper}, "a", 443, &b);
        rs.request(req);
        const size_t head = resp20.size() - body20.size();
        Run r = respond(rs, resp20.substr(0, head + 5));
        CHECK(r.out.empty() && b.used() == 5);
        rs.feed(resp20.data() + head + 5, body20.size() - 5, r.out, r.events);
        CHECK(r.out.find("ABCDEFGHIJKLMNOPQRST") != std::string::npos && b.used() == 0);
    }
    // Chunked: both the raw bytes (31 here) and the de-chunked copy (20) are
    // charged, so 40 is too little although either alone would fit.
    {
        const std::string chunked = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nTransfer-Encoding: chunked\r\n\r\n"
                                    "14\r\n" + body20 + "\r\n0\r\n\r\n";
        HoldBudget tight(40), roomy(51);
        ResponseStream a({&upper}, "a", 443, &tight), b({&upper}, "a", 443, &roomy);
        a.request(req);
        b.request(req);
        Run ra = respond(a, chunked), rb = respond(b, chunked);
        CHECK(ra.out == chunked && ra.events.size() == 1 && ra.events[0].find("reason=budget") != std::string::npos);
        CHECK(rb.events.size() == 1 && rb.events[0].compare(0, 15, "upper=rewritten") == 0);
        CHECK(tight.used() == 0 && roomy.used() == 0);
    }
    // Shared by two streams: the second cannot hold while the first does.
    {
        HoldBudget b(25);
        ResponseStream s1({&upper}, "a", 443, &b), s2({&upper}, "a", 443, &b);
        s1.request(req);
        s2.request(req);
        const size_t head = resp20.size() - body20.size();
        Run r1 = respond(s1, resp20.substr(0, head + 15));
        CHECK(b.used() == 15);
        Run r2 = respond(s2, resp20);
        CHECK(r2.out == resp20 && r2.events.size() == 1 && r2.events[0].find("reason=budget") != std::string::npos);
        CHECK(b.used() == 15);
        s1.feed(resp20.data() + head + 15, 5, r1.out, r1.events);
        CHECK(b.used() == 0 && r1.events.size() == 1 && r1.events[0].compare(0, 15, "upper=rewritten") == 0);
    }
    // Abandoned (over the owner's cap, and incomplete at EOF): released.
    {
        HoldBudget b(1000);
        ResponseStream rs({&upper}, "a", 443, &b);
        rs.request(req);
        rs.request(req);
        Run r = respond(rs, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nTransfer-Encoding: chunked\r\n\r\n"
                            "46\r\n" + std::string(70, 'x') + "\r\n0\r\n\r\n");
        CHECK(b.used() == 0);
        r = respond(rs, resp20.substr(0, resp20.size() - 4));
        CHECK(b.used() == 16);
        rs.finish(r.out, r.events);
        CHECK(b.used() == 0);
    }
    // Passthrough (a broken chunk-size line) while holding: released.
    {
        HoldBudget b(1000);
        ResponseStream rs({&upper}, "a", 443, &b);
        rs.request(req);
        Run r = respond(rs, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n");
        CHECK(b.used() > 0);
        rs.feed("zz\r\n", 4, r.out, r.events);
        CHECK(rs.passthrough() && b.used() == 0);
    }
    // Lost (too many unanswered requests) while holding: released.
    {
        HoldBudget b(1000);
        ResponseStream rs({&upper}, "a", 443, &b);
        rs.request(req);
        Run r = respond(rs, resp20.substr(0, resp20.size() - 4));
        CHECK(b.used() == 16);
        for (size_t k = 0; k <= ResponseStream::kPendingMax; ++k) rs.on_request(req);
        rs.feed("q", 1, r.out, r.events);
        CHECK(rs.passthrough() && b.used() == 0);
    }
    // Destroyed while holding: released.
    {
        HoldBudget b(1000);
        {
            ResponseStream rs({&upper}, "a", 443, &b);
            rs.request(req);
            respond(rs, resp20.substr(0, resp20.size() - 4));
            CHECK(b.used() == 16);
        }
        CHECK(b.used() == 0);
    }
}

// finish_head() sees the head exactly as received, after apply(), and what it
// sets is still checked for forged lines.
class HeadEcho : public UpperTransform {
public:
    void finish_head(const std::string &received_head, BodyRewrite &rw) const override
    {
        const std::vector<std::string> v = values_of(received_head, "x-in");
        rw.set_headers.push_back({"X-Out", v.empty() ? "-" : v.front()});
    }
};

static void test_finish_head()
{
    HeadEcho echo;
    ResponseStream rs({&echo}, "a");
    rs.request("GET /p HTTP/1.1\r\nHost: a\r\n\r\n");
    Run r = respond(rs, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-In: seen\r\nContent-Length: 1\r\n\r\nz");
    CHECK(r.out.find("\r\nX-Out: seen\r\n") != std::string::npos && r.out.find("\r\n\r\nZ") != std::string::npos);
    rs.request("GET /p HTTP/1.1\r\nHost: a\r\n\r\n");
    const std::string bad = "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nX-In: a\rb\r\nContent-Length: 1\r\n\r\nz";
    r = respond(rs, bad);
    CHECK(r.out == bad);
}

int main()
{
    test_finish_head();
    test_hold_budget();
    test_pending_bounded();
    test_header_helpers();
    test_second_transform();
    test_owner_cap_and_decline();
    test_request_hook();
    test_set_header_duplicates();
    test_request_context();
    test_refusals();
    if (g_fail) {
        fprintf(stderr, "sheepssl_http_test: %d check(s) FAILED\n", g_fail);
        return 1;
    }
    printf("sheepssl_http_test: all checks passed\n");
    return 0;
}
