// Offline unit test for SheepSSL's pure parts (#3725 step 2): the slirp
// hand-off decision (port, alias, off switch), the run-time switch and its
// witness, the state directory, the plain-HTTP CA route, and the DNS map that
// slirp's DNS hooks feed. No TLS library, no network, no assets.
//
// Build and run, with the mutation controls:
//   make -C SheepShaver sheepssl-unit-test
// (sheepssl-unit-test.sh builds this file against the real sources, then
// against deliberately broken copies and requires each of those to FAIL.)
#include "sheepssl.h"
#include "sheepssl_dnsmap.h"
#include "sheepssl_guide.h"
#include "sheepssl_policy.h"

#include <arpa/inet.h>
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

static uint32_t ip(const char *s)
{
    in_addr a{};
    inet_pton(AF_INET, s, &a);
    return a.s_addr;
}

static const uint32_t kSpecial = ip("10.0.2.0");
static const unsigned kAlias = 2; // slirp CTL_ALIAS

static int route(int enabled, const char *dst, unsigned port)
{
    return sheepssl_route_decide(enabled, ip(dst), htons(uint16_t(port)), kSpecial, kAlias);
}

static void test_route()
{
    // The intercept: any real address, port 443, only when on.
    CHECK(route(1, "93.184.215.14", 443) == SHEEPSSL_ROUTE_TLS);
    CHECK(route(1, "104.154.89.105", 443) == SHEEPSSL_ROUTE_TLS);
    // Off switch: nothing is taken, whatever the destination.
    CHECK(route(0, "93.184.215.14", 443) == SHEEPSSL_ROUTE_NONE);
    CHECK(route(0, "10.0.2.2", SHEEPSSL_CA_PORT) == SHEEPSSL_ROUTE_NONE);
    // Other ports pass through untouched (plain HTTP must be unaffected).
    CHECK(route(1, "93.184.215.14", 80) == SHEEPSSL_ROUTE_NONE);
    CHECK(route(1, "93.184.215.14", 8443) == SHEEPSSL_ROUTE_NONE);
    CHECK(route(1, "93.184.215.14", SHEEPSSL_CA_PORT) == SHEEPSSL_ROUTE_NONE);
    // Decision #4: SheepSSL intentionally intercepts all non-alias port-443
    // destinations, including LAN / RFC 1918 and link-local addresses.
    CHECK(route(1, "192.168.1.1", 443) == SHEEPSSL_ROUTE_TLS);
    CHECK(route(1, "192.168.1.1", 80) == SHEEPSSL_ROUTE_NONE);
    CHECK(route(1, "10.0.0.1", 443) == SHEEPSSL_ROUTE_TLS);
    CHECK(route(1, "172.16.0.1", 443) == SHEEPSSL_ROUTE_TLS);
    CHECK(route(1, "169.254.1.1", 443) == SHEEPSSL_ROUTE_TLS);
    // slirp aliases are never TLS-intercepted: 10.0.2.x (other than DNS .3
    // and CA port 4430 on .2) reaches host 127.0.0.1 loopback directly.
    CHECK(route(1, "10.0.2.1", 443) == SHEEPSSL_ROUTE_NONE);
    CHECK(route(1, "10.0.2.2", 443) == SHEEPSSL_ROUTE_NONE);
    CHECK(route(1, "10.0.2.3", 443) == SHEEPSSL_ROUTE_NONE);
    CHECK(route(1, "10.0.2.15", 443) == SHEEPSSL_ROUTE_NONE);
    CHECK(route(1, "10.0.2.99", 443) == SHEEPSSL_ROUTE_NONE);
    // The CA page: exactly the host alias and the CA port.
    CHECK(route(1, "10.0.2.2", SHEEPSSL_CA_PORT) == SHEEPSSL_ROUTE_CA);
    CHECK(route(1, "10.0.2.3", SHEEPSSL_CA_PORT) == SHEEPSSL_ROUTE_NONE);
    CHECK(route(1, "10.0.2.99", SHEEPSSL_CA_PORT) == SHEEPSSL_ROUTE_NONE);
    CHECK(route(1, "10.0.2.2", 80) == SHEEPSSL_ROUTE_NONE);
    // A neighbouring /24 is not the alias net.
    CHECK(route(1, "10.0.3.2", 443) == SHEEPSSL_ROUTE_TLS);
    CHECK(route(1, "10.0.3.2", SHEEPSSL_CA_PORT) == SHEEPSSL_ROUTE_NONE);
}

// decide_switch(built, pref, env, product_default, network_on, backend)
static SwitchDecision sw(const char *pref, const char *env, bool def, const char *backend = "slirp",
                         bool built = true, bool net = true)
{
    return decide_switch(built, pref, env, def, net, backend);
}

static void test_switch()
{
    // Spellings: tri-state, with the branch-era booleans as aliases.
    CHECK(parse_choice(nullptr) == Choice::unset && parse_choice("") == Choice::unset);
    CHECK(parse_choice("on") == Choice::on && parse_choice("TRUE") == Choice::on && parse_choice("1") == Choice::on);
    CHECK(parse_choice("off") == Choice::off && parse_choice("false") == Choice::off && parse_choice("0") == Choice::off);
    CHECK(parse_choice("Auto") == Choice::auto_ && parse_choice("maybe") == Choice::invalid);

    // Unset or auto pref: the build's product default decides, both ways.
    SwitchDecision d = sw(nullptr, nullptr, false);
    CHECK(!d.on && d.reason == "default-off(auto)" && d.source == "default(auto)");
    d = sw(nullptr, nullptr, true);
    CHECK(d.on && d.reason == "default(auto)" && d.source == "default(auto)");
    d = sw("auto", nullptr, true);
    CHECK(d.on && d.source == "default(auto)");
    d = sw("auto", nullptr, false);
    CHECK(!d.on && d.reason == "default-off(auto)");
    // An explicit pref beats the default, in both directions: the user's Off
    // survives a default-on build, and On works in a default-off build.
    d = sw("off", nullptr, true);
    CHECK(!d.on && d.reason == "pref-off" && d.source == "pref");
    d = sw("false", nullptr, true);
    CHECK(!d.on && d.reason == "pref-off");
    d = sw("on", nullptr, false);
    CHECK(d.on && d.reason == "pref" && d.source == "pref");
    d = sw("true", nullptr, false);
    CHECK(d.on && d.reason == "pref");
    // NS_SHEEPSSL beats the pref; env auto means the product default.
    d = sw("off", "1", false);
    CHECK(d.on && d.reason == "env" && d.source == "env");
    d = sw("on", "off", true);
    CHECK(!d.on && d.reason == "env-off" && d.source == "env");
    d = sw("on", "auto", false);
    CHECK(!d.on && d.reason == "default-off(auto)");
    d = sw("off", "auto", true);
    CHECK(d.on && d.source == "default(auto)");
    // Unrecognised values are refused and ignored as if unset.
    d = sw("on", "maybe", false);
    CHECK(d.on && d.env_refused && d.reason == "pref");
    d = sw("perhaps", nullptr, false);
    CHECK(!d.on && d.pref_refused && d.reason == "default-off(auto)");
    // Only slirp: VDE and host-call Ethernet never pass through tcp_fconnect.
    d = sw("on", nullptr, false, "vde");
    CHECK(!d.on && d.reason == "backend-not-slirp");
    d = sw(nullptr, nullptr, true, "host");
    CHECK(!d.on && d.reason == "backend-not-slirp");
    d = sw("on", nullptr, false, "off", true, false);
    CHECK(!d.on && d.reason == "network-off");
    // Not built: never on (the emulator does not even call this then).
    d = sw("on", nullptr, false, "slirp", false);
    CHECK(!d.on && d.reason == "not-built" && d.requested);
    CHECK(format_witness(sw("on", nullptr, false), "slirp") ==
          "state=on reason=pref source=pref backend=slirp");
    CHECK(format_witness(sw(nullptr, nullptr, false), "slirp") ==
          "state=off reason=default-off(auto) source=default(auto) backend=slirp");
    CHECK(format_witness(sw("x", "y", false, "vde"), "vde") ==
          "state=off reason=default-off(auto) source=default(auto) backend=vde env=refused pref=refused");
}

static void test_state_dir()
{
    CHECK(state_dir_for(nullptr, "/Users/a") == "/Users/a/Library/Application Support/SheepStation/sheepssl");
    CHECK(state_dir_for("", "/Users/a/") == "/Users/a/Library/Application Support/SheepStation/sheepssl");
    CHECK(state_dir_for("/tmp/x", "/Users/a") == "/tmp/x");
    CHECK(state_dir_for(nullptr, nullptr).empty());
    CHECK(state_dir_for(nullptr, "relative").empty());
}

static std::string body_of(const std::string &r)
{
    const size_t p = r.find("\r\n\r\n");
    return p == std::string::npos ? std::string() : r.substr(p + 4);
}

static void test_ca_route()
{
    const std::string der("\x30\x82\x01\x0a\x00\x01binary", 12);
    std::string served;
    std::string r = ca_http_response("GET /sheepssl-ca.crt HTTP/1.0\r\nHost: 10.0.2.2:4430\r\n\r\n", der, served);
    CHECK(served == "ca-der");
    CHECK(r.compare(0, 15, "HTTP/1.0 200 OK") == 0);
    CHECK(r.find("\r\nContent-Type: application/x-x509-ca-cert\r\n") != std::string::npos);
    CHECK(r.find("\r\nContent-Length: 12\r\n") != std::string::npos);
    CHECK(body_of(r) == der);
    r = ca_http_response("HEAD /sheepssl-ca.crt HTTP/1.0\r\n\r\n", der, served);
    CHECK(served == "ca-der" && body_of(r).empty() && r.find("Content-Length: 12") != std::string::npos);
    r = ca_http_response("GET http://10.0.2.2:4430/sheepssl-ca.crt?x=1 HTTP/1.0\r\n\r\n", der, served);
    CHECK(served == "ca-der" && body_of(r) == der);
    r = ca_http_response("GET / HTTP/1.1\r\n\r\n", der, served);
    CHECK(served == "index" && r.find("text/html") != std::string::npos &&
          r.find("HREF=\"/sheepssl-ca.crt\"") != std::string::npos);
    r = ca_http_response("GET /ca HTTP/1.0\r\n\r\n", der, served);
    CHECK(served == "not-found" && r.compare(0, 12, "HTTP/1.0 404") == 0 && body_of(r) != der);
    r = ca_http_response("POST /sheepssl-ca.crt HTTP/1.0\r\n\r\n", der, served);
    CHECK(served == "bad-method" && r.compare(0, 12, "HTTP/1.0 405") == 0 && body_of(r) != der);
    r = ca_http_response("", der, served);
    CHECK(served == "bad-method");
}

// The guided install page (sheepssl_guide.h): both browsers' steps are always
// there, the visitor's own come first, and the page stays something
// Navigator 4.77 and IE5 render (plain ASCII, no script, style or image).
static void test_guide_page()
{
    const std::string der("\x30\x82\x01\x0a", 4);
    std::string served;
    const char *nav = "GET / HTTP/1.0\r\nUser-Agent: Mozilla/4.77 (Macintosh; U; PPC)\r\n\r\n";
    const char *ie = "GET / HTTP/1.1\r\nHost: 10.0.2.2:4430\r\n"
                     "User-Agent: Mozilla/4.0 (compatible; MSIE 5.0; Mac_PowerPC)\r\n\r\n";
    CHECK(guide_browser_from_head(nav) == GuideBrowser::Navigator);
    CHECK(guide_browser_from_head(ie) == GuideBrowser::Explorer);
    CHECK(guide_browser_from_head("GET / HTTP/1.0\r\nuser-agent: MOZILLA/4.0 (COMPATIBLE; MSIE 5.0)\r\n\r\n") ==
          GuideBrowser::Explorer);
    CHECK(guide_browser_from_head("GET / HTTP/1.0\r\nUser-Agent: curl/8\r\n\r\n") == GuideBrowser::Unknown);
    CHECK(guide_browser_from_head("GET / HTTP/1.0\r\n\r\n") == GuideBrowser::Unknown);
    // A User-Agent-like string in another header must not decide.
    CHECK(guide_browser_from_head("GET / HTTP/1.0\r\nX-Note: user-agent: MSIE\r\n\r\n") == GuideBrowser::Unknown);

    for (const char *h : {nav, ie, "GET /index.html HTTP/1.0\r\n\r\n"}) {
        const std::string r = ca_http_response(h, der, served);
        const std::string b = body_of(r);
        CHECK(served == "index" && r.compare(0, 15, "HTTP/1.0 200 OK") == 0);
        CHECK(r.find("\r\nContent-Type: text/html\r\n") != std::string::npos);
        CHECK(r.find("\r\nContent-Length: " + std::to_string(b.size()) + "\r\n") != std::string::npos);
        // One install link per browser section, both to the CA route.
        size_t links = 0;
        for (size_t p = b.find("HREF=\"" SHEEPSSL_CA_PATH "\""); p != std::string::npos;
             p = b.find("HREF=\"" SHEEPSSL_CA_PATH "\"", p + 1))
            ++links;
        CHECK(links == 2);
        CHECK(b.find("<H2>Netscape Navigator</H2>") != std::string::npos);
        CHECK(b.find("<H2>Internet Explorer</H2>") != std::string::npos);
        CHECK(b.find("Accept this Certificate Authority for Certifying network sites") != std::string::npos);
        CHECK(b.find("certificate password") != std::string::npos);
        CHECK(b.find("Remove the certificate") != std::string::npos);
        CHECK(b.find("not to the site itself") != std::string::npos);
        bool ascii = true;
        for (unsigned char c : b) ascii = ascii && (c == '\r' || c == '\n' || (c >= 0x20 && c < 0x7f));
        CHECK(ascii);
        for (const char *tag : {"<SCRIPT", "<STYLE", "<IMG", "<script", "<style", "<img"})
            CHECK(b.find(tag) == std::string::npos);
    }
    const std::string bn = body_of(ca_http_response(nav, der, served));
    const std::string bi = body_of(ca_http_response(ie, der, served));
    const std::string bu = body_of(ca_http_response("GET / HTTP/1.0\r\n\r\n", der, served));
    CHECK(bn.find("<H2>Netscape Navigator</H2>") < bn.find("<H2>Internet Explorer</H2>"));
    CHECK(bi.find("<H2>Internet Explorer</H2>") < bi.find("<H2>Netscape Navigator</H2>"));
    CHECK(bu.find("<H2>Netscape Navigator</H2>") < bu.find("<H2>Internet Explorer</H2>"));
    CHECK(bn.find("You are using <B>Netscape Navigator</B>") != std::string::npos);
    CHECK(bi.find("You are using <B>Internet Explorer</B>") != std::string::npos);
    CHECK(bu.find("You are using") == std::string::npos);
    // HEAD keeps the body's length and omits the body.
    const std::string hr = ca_http_response("HEAD / HTTP/1.0\r\n\r\n", der, served);
    CHECK(served == "index" && body_of(hr).empty() &&
          hr.find("\r\nContent-Length: " + std::to_string(bu.size()) + "\r\n") != std::string::npos);

    // Valid DER certificate: canonical SHA-1 (TBSCertificate) + MD5 (full DER) fingerprints
    // rendered in plain ASCII HTML 3.2 without scripts, styles, images, or em dashes.
    std::string tbs;
    tbs.push_back('\x30');
    tbs.push_back('\x82');
    tbs.push_back('\x01');
    tbs.push_back('\x2c');
    for (int i = 0; i < 256; ++i) tbs.push_back(static_cast<char>(i));
    tbs.append(44, '\x00');
    std::string body = tbs + std::string("\x30\x03\x02\x01\x00", 5);
    std::string fake_ca;
    fake_ca.push_back('\x30');
    fake_ca.push_back('\x82');
    fake_ca.push_back(static_cast<char>((body.size() >> 8) & 0xffu));
    fake_ca.push_back(static_cast<char>(body.size() & 0xffu));
    fake_ca += body;

    std::string sha1_tbs, md5_der;
    CHECK(ca_fingerprints(fake_ca, sha1_tbs, md5_der));
    CHECK(sha1_tbs == "0E:83:BC:B7:4A:2A:8C:16:CB:63:08:3F:43:F5:1A:49:EF:82:BB:F1");
    CHECK(md5_der == "AA:18:45:53:07:0F:53:7F:DA:B4:DC:DC:43:C2:86:09");

    // Short-form DER certificate (< 128 bytes)
    const std::string tbs2("\x30\x05\x02\x01\x01\x02\x00", 7);
    const std::string body2 = tbs2 + std::string("\x30\x03\x02\x01\x00", 5);
    std::string ca2 = std::string("\x30", 1) + std::string(1, static_cast<char>(body2.size())) + body2;
    CHECK(ca_fingerprints(ca2, sha1_tbs, md5_der));
    CHECK(sha1_tbs == "A5:D4:0A:A2:4E:34:B6:7F:CD:72:47:B8:AC:E9:AD:9C:71:B4:B1:6E");
    CHECK(md5_der == "52:5A:4F:7F:CC:40:ED:C4:99:8D:F4:36:DF:DF:6C:A2");

    // Rendered page includes both fingerprints in plain ASCII HTML 3.2.
    const std::string fp_resp = ca_http_response(nav, fake_ca, served);
    const std::string fp_body = body_of(fp_resp);
    CHECK(served == "index");
    CHECK(fp_body.find("Internet Explorer (Fingerprint): <TT>0E:83:BC:B7:4A:2A:8C:16:CB:63:08:3F:43:F5:1A:49:EF:82:BB:F1</TT>") != std::string::npos);
    CHECK(fp_body.find("Netscape (More Info, Certificate Fingerprint): <TT>AA:18:45:53:07:0F:53:7F:DA:B4:DC:DC:43:C2:86:09</TT>") != std::string::npos);
    bool fp_ascii = true;
    for (unsigned char c : fp_body) fp_ascii = fp_ascii && (c == '\r' || c == '\n' || (c >= 0x20 && c < 0x7f));
    CHECK(fp_ascii);
    for (const char *tag : {"<SCRIPT", "<STYLE", "<IMG", "<script", "<style", "<img"})
        CHECK(fp_body.find(tag) == std::string::npos);

    // Negative DER bounds: empty, synthetic short, truncated outer/inner, trailing byte, indefinite, non-canonical length.
    CHECK(!ca_fingerprints("", sha1_tbs, md5_der) && sha1_tbs.empty() && md5_der.empty());
    CHECK(!ca_fingerprints(der, sha1_tbs, md5_der));
    CHECK(!ca_fingerprints(fake_ca.substr(0, fake_ca.size() - 1), sha1_tbs, md5_der));
    CHECK(!ca_fingerprints(fake_ca + '\x00', sha1_tbs, md5_der));
    CHECK(!ca_fingerprints(std::string("\x30\x80\x30\x00\x00\x00", 6), sha1_tbs, md5_der)); // indefinite
    CHECK(!ca_fingerprints(std::string("\x30\x81\x04\x30\x02\x05\x00", 7), sha1_tbs, md5_der)); // non-canonical length (<128)
    CHECK(!ca_fingerprints(std::string("\x30\x82\x00\x04\x30\x02\x05\x00", 8), sha1_tbs, md5_der)); // leading zero in length
    CHECK(!ca_fingerprints(std::string("\x31\x04\x30\x02\x05\x00", 6), sha1_tbs, md5_der)); // non-SEQUENCE outer
    CHECK(!ca_fingerprints(std::string("\x30\x04\x04\x02\x00\x00", 6), sha1_tbs, md5_der)); // non-SEQUENCE TBS
    CHECK(!ca_fingerprints(std::string("\x30\x04\x30\x10\x00\x00", 6), sha1_tbs, md5_der)); // inner TBS overflows outer
    CHECK(!ca_fingerprints(std::string("\x30\x02\x30\x00", 4), sha1_tbs, md5_der)); // empty TBS
}

static void test_log_safe()
{
    CHECK(log_safe("GET / HTTP/1.0") == "GET / HTTP/1.0");
    CHECK(log_safe("a\"b\\c\x01") == "a\\\"b\\\\c?");
    CHECK(log_safe(std::string(300, 'x'), 10) == std::string(10, 'x') + "...");
}

// ---------------------------------------------------------------- DNS map

struct Dns {
    std::vector<uint8_t> b;
    void u16(unsigned v) { b.push_back(uint8_t(v >> 8)); b.push_back(uint8_t(v)); }
    void u32(uint32_t v) { u16(v >> 16); u16(v & 0xffff); }
    void name(const char *n)
    {
        while (*n) {
            const char *dot = strchr(n, '.');
            const size_t l = dot ? size_t(dot - n) : strlen(n);
            b.push_back(uint8_t(l));
            b.insert(b.end(), n, n + l);
            n += l + (dot ? 1 : 0);
        }
        b.push_back(0);
    }
    // Header for a NOERROR response (or rcode), one question, an answers.
    Dns(const char *qname, unsigned an, unsigned rcode = 0)
    {
        u16(0x1234);
        u16(0x8180 | rcode);
        u16(1);
        u16(an);
        u16(0);
        u16(0);
        name(qname);
        u16(1);
        u16(1);
    }
    void a(const char *owner, const char *addr)
    {
        name(owner);
        u16(1); u16(1); u32(60); u16(4);
        const uint32_t v = ip(addr);
        const uint8_t *p = reinterpret_cast<const uint8_t *>(&v);
        b.insert(b.end(), p, p + 4);
    }
    // Owner compressed to the question name at offset 12.
    void a_ptr(const char *addr)
    {
        u16(0xc00c);
        u16(1); u16(1); u32(60); u16(4);
        const uint32_t v = ip(addr);
        const uint8_t *p = reinterpret_cast<const uint8_t *>(&v);
        b.insert(b.end(), p, p + 4);
    }
    void cname(const char *owner, const char *target)
    {
        name(owner);
        u16(5); u16(1); u32(60);
        Dns t("x", 0);
        t.b.clear();
        t.name(target);
        u16(unsigned(t.b.size()));
        b.insert(b.end(), t.b.begin(), t.b.end());
    }
};

static void test_dnsmap()
{
    using C = DnsMap::Clock;
    const C::time_point t0 = C::now();
    DnsMap m;
    // The forwarded-reply shape (sorecvfrom): compressed owner.
    Dns r1("example.com", 1);
    r1.a_ptr("93.184.215.14");
    CHECK(m.observe_reply(r1.b.data(), r1.b.size(), t0) == 1);
    // The host_domain shape (resolve_dns_request): owner written out.
    Dns r2("www.example.com", 1);
    r2.a("www.example.com", "93.184.215.14");
    CHECK(m.observe_reply(r2.b.data(), r2.b.size(), t0 + std::chrono::seconds(1)) == 1);
    std::vector<std::string> n = m.names_for(ip("93.184.215.14"), t0 + std::chrono::seconds(2));
    CHECK(n.size() == 2 && n[0] == "www.example.com" && n[1] == "example.com"); // newest first
    // CNAME chain: the question name is recorded, never the CDN edge name.
    Dns r3("expired.badssl.com", 2);
    r3.cname("expired.badssl.com", "edge.cdn.example");
    r3.a("edge.cdn.example", "104.154.89.105");
    CHECK(m.observe_reply(r3.b.data(), r3.b.size(), t0) == 1);
    n = m.names_for(ip("104.154.89.105"), t0);
    CHECK(n.size() == 1 && n[0] == "expired.badssl.com");
    // An A record off the chain is not attributed to the question.
    Dns r4("a.test", 1);
    r4.a("unrelated.test", "1.2.3.4");
    CHECK(m.observe_reply(r4.b.data(), r4.b.size(), t0) == 0);
    CHECK(m.names_for(ip("1.2.3.4"), t0).empty());
    // NXDOMAIN, queries and truncated replies record nothing.
    Dns nx("gone.test", 0, 3);
    CHECK(m.observe_reply(nx.b.data(), nx.b.size(), t0) == 0);
    Dns q("q.test", 1);
    q.a_ptr("5.6.7.8");
    q.b[2] &= 0x7f; // QR bit clear: a query
    CHECK(m.observe_reply(q.b.data(), q.b.size(), t0) == 0);
    Dns tr("t.test", 1);
    tr.a_ptr("5.6.7.9");
    CHECK(m.observe_reply(tr.b.data(), tr.b.size() - 3, t0) == 0);
    // A pointer loop is refused, not followed forever.
    std::vector<uint8_t> loop = {0x12, 0x34, 0x81, 0x80, 0, 1, 0, 1, 0, 0, 0, 0, 0xc0, 0x0c};
    CHECK(m.observe_reply(loop.data(), loop.size(), t0) == 0);
    // The window: a name older than it is no longer offered.
    DnsMap w(std::chrono::seconds(10));
    w.observe_reply(r1.b.data(), r1.b.size(), t0);
    CHECK(w.names_for(ip("93.184.215.14"), t0 + std::chrono::seconds(5)).size() == 1);
    CHECK(w.names_for(ip("93.184.215.14"), t0 + std::chrono::seconds(11)).empty());
    // Bounds: addresses and names per address are capped, newest kept.
    DnsMap b;
    for (unsigned i = 0; i < DnsMap::kMaxAddresses + 100; ++i) {
        char a[32];
        snprintf(a, sizeof a, "11.%u.%u.1", i / 256, i % 256);
        Dns r("cap.test", 1);
        r.a_ptr(a);
        b.observe_reply(r.b.data(), r.b.size(), t0 + std::chrono::milliseconds(i));
    }
    CHECK(b.size() == DnsMap::kMaxAddresses);
    CHECK(b.names_for(ip("11.0.0.1"), t0 + std::chrono::seconds(2)).empty()); // oldest evicted
    CHECK(b.names_for(ip("11.4.99.1"), t0 + std::chrono::seconds(2)).size() == 1); // newest kept
    DnsMap per;
    for (unsigned i = 0; i < DnsMap::kMaxNamesPerAddress + 4; ++i) {
        char nm[32];
        snprintf(nm, sizeof nm, "n%u.test", i);
        Dns r(nm, 1);
        r.a_ptr("9.9.9.9");
        per.observe_reply(r.b.data(), r.b.size(), t0 + std::chrono::milliseconds(i));
    }
    n = per.names_for(ip("9.9.9.9"), t0 + std::chrono::seconds(1));
    CHECK(n.size() == DnsMap::kMaxNamesPerAddress);
    CHECK(!n.empty() && n[0] == "n19.test");
    per.clear();
    CHECK(per.size() == 0);
}

static void test_dns_ldh()
{
    const auto t0 = DnsMap::Clock::now();
    DnsMap m;
    // Names that would be syntax in the CN shell expression, the SAN or the
    // leaf-cache key are never recorded.
    const char *bad[] = {"a*b.test", "a|b.test", "a(b.test", "a,b.test", "a_b.test"};
    for (const char *n : bad) {
        Dns r(n, 1);
        r.a_ptr("7.7.7.7");
        CHECK(m.observe_reply(r.b.data(), r.b.size(), t0) == 0);
    }
    Dns nul("x.test", 1);
    nul.a_ptr("7.7.7.7");
    nul.b[13] = 0; // "x" -> NUL inside the first label
    CHECK(m.observe_reply(nul.b.data(), nul.b.size(), t0) == 0);
    CHECK(m.names_for(ip("7.7.7.7"), t0).empty());
    Dns ok("Ok-1.Example.test", 1);
    ok.a_ptr("7.7.7.8");
    CHECK(m.observe_reply(ok.b.data(), ok.b.size(), t0) == 1);
    CHECK(m.names_for(ip("7.7.7.8"), t0) == std::vector<std::string>{"ok-1.example.test"});
}

// ---------------------------------------------------------------- ClientHello scope

// SSLv2-format hello as Navigator 4.77 sends it (#3725): version 0x0300.
static std::vector<unsigned char> v2_hello(unsigned version)
{
    const unsigned char specs[] = {0x01, 0x00, 0x80, 0x00, 0x00, 0x04, 0x00, 0x00, 0x0a};
    std::vector<unsigned char> body = {0x01, uint8_t(version >> 8), uint8_t(version), 0x00, sizeof specs,
                                       0x00, 0x00, 0x00, 0x10};
    body.insert(body.end(), specs, specs + sizeof specs);
    for (int i = 0; i < 16; ++i) body.push_back(uint8_t(i));
    std::vector<unsigned char> out = {uint8_t(0x80 | (body.size() >> 8)), uint8_t(body.size())};
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

struct Ext { unsigned type; std::vector<unsigned char> body; };

static std::vector<unsigned char> v3_hello(unsigned version, const std::vector<Ext> &exts, bool ext_block = true)
{
    std::vector<unsigned char> b = {uint8_t(version >> 8), uint8_t(version)};
    b.insert(b.end(), 32, 0x11);   // random
    b.push_back(0);                // session id
    b.insert(b.end(), {0x00, 0x04, 0x00, 0x04, 0x00, 0x0a}); // RC4-MD5, 3DES
    b.insert(b.end(), {0x01, 0x00}); // null compression
    if (ext_block) {
        std::vector<unsigned char> e;
        for (auto &x : exts) {
            e.insert(e.end(), {uint8_t(x.type >> 8), uint8_t(x.type), uint8_t(x.body.size() >> 8),
                               uint8_t(x.body.size())});
            e.insert(e.end(), x.body.begin(), x.body.end());
        }
        b.insert(b.end(), {uint8_t(e.size() >> 8), uint8_t(e.size())});
        b.insert(b.end(), e.begin(), e.end());
    }
    std::vector<unsigned char> hs = {0x01, 0x00, uint8_t(b.size() >> 8), uint8_t(b.size())};
    hs.insert(hs.end(), b.begin(), b.end());
    std::vector<unsigned char> rec = {0x16, 0x03, 0x01, uint8_t(hs.size() >> 8), uint8_t(hs.size())};
    rec.insert(rec.end(), hs.begin(), hs.end());
    return rec;
}

static bool bridged(const std::vector<unsigned char> &h)
{
    return hello_wants_bridge(parse_client_hello(h.data(), h.size()));
}

static void test_hello_scope()
{
    const Ext sni{0, {0x00, 0x0a, 0x00, 0x00, 0x07, 'a', '.', 't', 'e', 's', 't', '!'}};
    const Ext sv13{43, {0x04, 0x03, 0x04, 0x03, 0x03}};
    const Ext sv_grease_only{43, {0x02, 0x7a, 0x7a}};
    // Navigator 4.77 and IE5: bridged.
    std::vector<unsigned char> nav = v2_hello(0x0300);
    HelloInfo h = parse_client_hello(nav.data(), nav.size());
    CHECK(h.parsed && h.sslv2_format && h.legacy_version == 0x0300 && h.suites.size() == 3);
    CHECK(!h.suites.empty() && h.suites[0] == 0x01010080u && h.suites[1] == 0x0004);
    CHECK(bridged(nav));
    // An SSLv2-format hello from a TLS 1.2 client keeps its own TLS.
    CHECK(!bridged(v2_hello(0x0303)));
    CHECK(bridged(v2_hello(0x0301)));
    CHECK(hello_record_need(nav.data(), 1) == 2 && hello_record_need(nav.data(), nav.size()) == nav.size());
    CHECK(bridged(v3_hello(0x0300, {}, false))); // SSL 3.0, no extension block at all
    CHECK(bridged(v3_hello(0x0301, {})));        // TLS 1.0, no SNI
    CHECK(bridged(v3_hello(0x0302, {sv_grease_only}))); // GREASE says nothing
    // Modern clients keep their own TLS: relayed.
    CHECK(!bridged(v3_hello(0x0303, {})));                  // TLS 1.2
    CHECK(!bridged(v3_hello(0x0303, {sv13})));              // TLS 1.3
    CHECK(!bridged(v3_hello(0x0301, {sv13})));              // 1.0 record version, 1.3 offered
    CHECK(!bridged(v3_hello(0x0301, {sni})));               // SNI
    h = parse_client_hello(v3_hello(0x0301, {sv13, sni}).data(), v3_hello(0x0301, {sv13, sni}).size());
    CHECK(h.parsed && h.has_sni && h.max_supported == 0x0304);
    // Unparsed: relayed, as before SheepSSL.
    std::vector<unsigned char> cut = v3_hello(0x0300, {});
    cut.resize(cut.size() - 3);
    CHECK(!parse_client_hello(cut.data(), cut.size()).parsed && !bridged(cut));
    std::vector<unsigned char> split = v3_hello(0x0300, {});
    split[4] = uint8_t(split[4] - 3); // record shorter than the handshake message
    split.resize(split.size() - 3);
    CHECK(!bridged(split));
    const unsigned char http[] = "GET / HTTP/1.0\r\n\r\n";
    CHECK(hello_record_need(http, sizeof http - 1) == 0);
    CHECK(!bridged(std::vector<unsigned char>(http, http + sizeof http - 1)));
}

// ---------------------------------------------------------------- HTTP requests

static void test_requests()
{
    const std::string h1 = "GET /a?x=1 HTTP/1.1\r\nHOST: Example.COM:443\r\nUser-Agent: t\r\n\r\n";
    CHECK(header_value(h1, "host") == "Example.COM:443");
    CHECK(header_value(h1, "user-agent") == "t");
    CHECK(header_value(h1, "cookie").empty());
    CHECK(host_of(h1) == "example.com");
    CHECK(host_of("GET / HTTP/1.1\r\nHost: [2001:DB8::1]:8443\r\n\r\n") == "[2001:db8::1]");
    CHECK(host_of("GET / HTTP/1.1\r\nHost: [2001:db8::1]\r\n\r\n") == "[2001:db8::1]");
    CHECK(host_of("GET / HTTP/1.0\r\n\r\n").empty());
    // The request line is never a header, whatever it contains.
    CHECK(host_of("GET /host:evil.test HTTP/1.0\r\nHost: a.test\r\n\r\n") == "a.test");

    // Upstream identity: Host wins; without it, only an unambiguous DNS name.
    const std::string withA = "GET / HTTP/1.0\r\nHost: a.test\r\n\r\n";
    const std::string noHost = "GET / HTTP/1.0\r\n\r\n";
    CHECK(choose_upstream_host(withA, {"b.test"}) == "a.test");
    CHECK(choose_upstream_host(noHost, {"b.test"}) == "b.test");
    CHECK(choose_upstream_host(noHost, {"b.test", "a.test"}).empty()); // shared CDN address
    CHECK(choose_upstream_host(noHost, {}).empty());

    // Host validation (#3749 re-review): one canonical LDH name or nothing.
    // An invalid Host never falls back to the DNS name.
    auto head = [](const std::string &v) { return "GET / HTTP/1.0\r\nHost: " + v + "\r\n\r\n"; };
    std::string h;
    const std::string nul = std::string("www.bank.com") + '\0' + "x.localhost";
    CHECK(parse_host(head(nul), h) == HostField::invalid && h.empty());
    CHECK(choose_upstream_host(head(nul), {"www.bank.com"}).empty());
    CHECK(!test_anchor_scope(nul));
    const char *badHosts[] = {"a\rb.test", "a b.test", "a%00.localhost", "a.test%2f", "user@a.test", "a_b.test",
                         "a.test:44x", "[2001:db8::1", "[2001:db8::1]x", "[zz::1]", "", "a.test\t.x"};
    for (const char *b : badHosts) {
        CHECK(parse_host(head(b), h) == HostField::invalid);
        CHECK(choose_upstream_host(head(b), {"b.test"}).empty());
    }
    // LF splits the header line, so the remainder is not part of the Host.
    CHECK(parse_host("GET / HTTP/1.0\r\nHost: a.test\nx.localhost\r\n\r\n", h) == HostField::valid && h == "a.test");
    // Optional whitespace around the value is trimmed (RFC 7230 3.2.4).
    CHECK(parse_host(head(" a.test "), h) == HostField::valid && h == "a.test");
    CHECK(parse_host(head("A.Test:443"), h) == HostField::valid && h == "a.test");
    CHECK(parse_host(head("a.test:"), h) == HostField::valid && h == "a.test");
    CHECK(parse_host(head("[2001:DB8::1]:443"), h) == HostField::valid && h == "[2001:db8::1]");
    CHECK(parse_host(noHost, h) == HostField::absent);
    CHECK(parse_host("GET / HTTP/1.0\r\nHost: a.test\r\nHost: b.test\r\n\r\n", h) == HostField::invalid);
    CHECK(host_name_ok("a-1.b.test") && host_name_ok("[::1]") && !host_name_ok("A.test") && !host_name_ok(nul));
    CHECK(!request_host_allowed("", head("a_b.test")));
    CHECK(!request_host_allowed("a.test", head(std::string("a.test") + '\0')));

    // Content-Length.
    unsigned long long v = 99;
    CHECK(parse_content_length("POST / HTTP/1.0\r\n\r\n", v) && v == 0);
    CHECK(parse_content_length("POST / HTTP/1.0\r\nContent-Length: 12\r\n\r\n", v) && v == 12);
    CHECK(!parse_content_length("POST / HTTP/1.0\r\nContent-Length: -1\r\n\r\n", v));
    CHECK(!parse_content_length("POST / HTTP/1.0\r\nContent-Length: 0x10\r\n\r\n", v));
    CHECK(!parse_content_length("POST / HTTP/1.0\r\nContent-Length: 1,1\r\n\r\n", v));
    CHECK(!parse_content_length("POST / HTTP/1.0\r\nContent-Length:\r\n\r\n", v));
    CHECK(!parse_content_length("POST / HTTP/1.0\r\nContent-Length: 18446744073709551615\r\n\r\n", v));
    CHECK(!parse_content_length("POST / HTTP/1.0\r\nContent-Length: 999999999999999\r\n\r\n", v));
    CHECK(!parse_content_length("POST / HTTP/1.0\r\nContent-Length: 2147483649\r\n\r\n", v));
    CHECK(parse_content_length("POST / HTTP/1.0\r\nContent-Length: 2147483648\r\n\r\n", v) && v == (2ULL << 30));
    CHECK(!parse_content_length("POST / HTTP/1.0\r\nContent-Length: 3\r\nContent-Length: 3\r\n\r\n", v));

    // Upstream target host policy: reject localhost, .localhost (without test anchors),
    // 127.0.0.0/8, 0.0.0.0, and 10.0.2.0/24.
    CHECK(upstream_host_allowed("example.com", false));
    CHECK(upstream_host_allowed("example.com", true));
    CHECK(!upstream_host_allowed("localhost", false));
    CHECK(!upstream_host_allowed("localhost", true));
    CHECK(!upstream_host_allowed("localhost.", true));
    CHECK(!upstream_host_allowed("localhost..", true));
    CHECK(!upstream_host_allowed(".localhost", true));
    CHECK(!upstream_host_allowed("a.localhost", false));
    CHECK(upstream_host_allowed("a.localhost", true));
    CHECK(!upstream_host_allowed("a.localhost..", true));
    CHECK(!upstream_host_allowed("ok-1.sheepssl.localhost", false));
    CHECK(upstream_host_allowed("ok-1.sheepssl.localhost", true));
    CHECK(!upstream_host_allowed("127.0.0.1", false));
    CHECK(!upstream_host_allowed("127.0.0.1", true));
    CHECK(!upstream_host_allowed("127.255.0.1", true));
    CHECK(!upstream_host_allowed("127.1", false));
    CHECK(!upstream_host_allowed("0.0.0.0", false));
    CHECK(!upstream_host_allowed("0.0.0.0", true));
    CHECK(!upstream_host_allowed("10.0.2.1", false));
    CHECK(!upstream_host_allowed("10.0.2.2", true));
    CHECK(!upstream_host_allowed("10.0.2.254", true));
    CHECK(!upstream_host_allowed("[::1]", false));

    // The stream: a body is never read as a head, a head never hides in a body.
    RequestStream rs;
    std::vector<RequestStream::Item> items;
    std::string why;
    const std::string post = "POST /f HTTP/1.1\r\nHost: a.test\r\nContent-Length: 39\r\n\r\n"
                             "GET / HTTP/1.1\r\nHost: evil.test\r\n\r\nxyz!"
                             "GET /n HTTP/1.1\r\nHost: b.test\r\n\r\n";
    CHECK(rs.feed(post.data(), post.size(), items, why));
    CHECK(items.size() == 3);
    if (items.size() == 3) {
        CHECK(items[0].is_head && host_of(items[0].bytes) == "a.test");
        CHECK(!items[1].is_head && items[1].bytes.size() == 39);
        CHECK(items[2].is_head && host_of(items[2].bytes) == "b.test");
    }
    // Fed one byte at a time, the split is the same.
    RequestStream rs1;
    std::vector<RequestStream::Item> one;
    for (char ch : post) CHECK(rs1.feed(&ch, 1, one, why));
    size_t heads = 0, body = 0;
    for (auto &it : one) (it.is_head ? heads : body) += it.is_head ? 1 : it.bytes.size();
    CHECK(heads == 2 && body == 39);
    RequestStream bad;
    const std::string neg = "POST / HTTP/1.0\r\nHost: a.test\r\nContent-Length: -1\r\n\r\n";
    items.clear();
    CHECK(!bad.feed(neg.data(), neg.size(), items, why) && why == "bad-content-length");
    RequestStream ch;
    const std::string chunked = "POST / HTTP/1.1\r\nHost: a.test\r\nTransfer-Encoding: chunked\r\n\r\n";
    CHECK(!ch.feed(chunked.data(), chunked.size(), items, why) && why == "chunked-request-body");
    RequestStream big;
    const std::string huge(70000, 'x');
    CHECK(!big.feed(huge.data(), huge.size(), items, why) && why == "head-too-large");
    RequestStream huge_body;
    const std::string big_post = "POST / HTTP/1.0\r\nHost: a.test\r\nContent-Length: 67108865\r\n\r\n";
    CHECK(!huge_body.feed(big_post.data(), big_post.size(), items, why) && why == "bad-content-length");

    // Host rule on a kept-alive connection.
    CHECK(request_host_allowed("a.test", "GET /2 HTTP/1.1\r\nHost: A.test:443\r\n\r\n"));
    CHECK(!request_host_allowed("a.test", "GET /2 HTTP/1.1\r\nHost: b.test\r\n\r\n"));
    CHECK(!request_host_allowed("a.test", "GET /2 HTTP/1.1\r\n\r\n"));
    CHECK(!request_host_allowed("", "GET /2 HTTP/1.1\r\nHost: b.test\r\n\r\n"));

    // Logging (decided 2026-12-04): method, site and the first path segment
    // only by default; the full line only with NS_SHEEPSSL_LOG_URLS=1.
    const std::string q = "GET /search?q=secret&sid=42 HTTP/1.0\r\nHost: A.test:443\r\nCookie: c=1\r\n\r\n";
    const std::string def = request_log_fields(q, false);
    CHECK(def == "request=\"GET a.test /search\"");
    CHECK(def.find("secret") == std::string::npos && def.find("query") == std::string::npos &&
          def.find("c=1") == std::string::npos);
    CHECK(request_log_fields("GET /reset/0123456789abcdef HTTP/1.0\r\nHost: a.test\r\n\r\n", false) ==
          "request=\"GET a.test /reset/...\"");
    CHECK(request_log_fields("GET / HTTP/1.0\r\n\r\n", false) == "request=\"GET - /\"");
    CHECK(request_log_fields(q, true) == "request_line=\"GET /search?q=secret&sid=42 HTTP/1.0\"");
    // Truncation edge cases.
    CHECK(log_path_prefix("/") == "/");
    CHECK(log_path_prefix("") == "/");
    CHECK(log_path_prefix("/?q=1") == "/");
    CHECK(log_path_prefix("/a") == "/a");
    CHECK(log_path_prefix("/a?tok=1") == "/a");
    CHECK(log_path_prefix("/a/b") == "/a/...");
    CHECK(log_path_prefix("/a/") == "/a/...");
    CHECK(log_path_prefix("//") == "//...");
    CHECK(log_path_prefix("//token") == "//...");
    CHECK(log_path_prefix("/reset%2Ftoken") == "/reset/...");
    CHECK(log_path_prefix("/reset%2ftoken") == "/reset/...");
    CHECK(log_path_prefix("/a%2") == "/a%2");
    CHECK(log_path_prefix(std::string("/") + std::string(40, 'x')) == "/" + std::string(kLogSegmentMax, 'x') + "...");
    CHECK(log_path_prefix(std::string("/") + std::string(kLogSegmentMax, 'y')) == "/" + std::string(kLogSegmentMax, 'y'));
    CHECK(log_path_prefix(std::string("/") + std::string(40, 'x') + "/b") ==
          "/" + std::string(kLogSegmentMax, 'x') + ".../...");
    CHECK(log_path_prefix("http://a.test/acct/1?x") == "/acct/...");
    CHECK(log_path_prefix("http://a.test") == "/");
    CHECK(log_path_prefix("*") == "*");
    CHECK(log_path_prefix("/x;jsessionid=ABC123") == "/x...");
    CHECK(log_path_prefix("/login=secret") == "/login...");
    CHECK(log_path_prefix("/a;b/c") == "/a...");
}

static void test_test_anchors()
{
    // Scope: exact ".localhost" label match, case-insensitive, one trailing dot.
    CHECK(test_anchor_scope("a.localhost"));
    CHECK(test_anchor_scope("ok-1.sheepssl.localhost"));
    CHECK(test_anchor_scope("A.LocalHost"));
    CHECK(test_anchor_scope("x.localhost."));
    CHECK(!test_anchor_scope("localhost"));
    CHECK(!test_anchor_scope("localhost."));
    CHECK(!test_anchor_scope(".localhost"));
    CHECK(!test_anchor_scope("xlocalhost"));
    CHECK(!test_anchor_scope("a.xlocalhost"));
    CHECK(!test_anchor_scope("localhost.evil.com"));
    CHECK(!test_anchor_scope("a.localhost.evil.com"));
    CHECK(!test_anchor_scope("a..localhost"));
    CHECK(!test_anchor_scope("a..b.localhost"));
    CHECK(!test_anchor_scope("x.localhost.."));
    CHECK(!test_anchor_scope("example.com"));
    CHECK(!test_anchor_scope(""));

    // PEM splitting and refusals.
    std::string why;
    const std::string one = "-----BEGIN CERTIFICATE-----\nTWFu\n-----END CERTIFICATE-----\n";
    std::vector<std::string> d = pem_certificates(one, why);
    CHECK(why.empty() && d.size() == 1 && !d.empty() && d[0] == "Man");
    d = pem_certificates("-----BEGIN RSA PRIVATE KEY-----\nTWFu\n-----END RSA PRIVATE KEY-----\n" + one + one, why);
    CHECK(why.empty() && d.size() == 2);
    d = pem_certificates("", why);
    CHECK(d.empty() && why == "empty");
    d = pem_certificates("hello", why);
    CHECK(d.empty() && why == "no-certificate");
    d = pem_certificates("-----BEGIN CERTIFICATE-----\nTWFu\n", why);
    CHECK(d.empty() && why == "unterminated");
    d = pem_certificates("-----BEGIN CERTIFICATE-----\nTW!u\n-----END CERTIFICATE-----\n", why);
    CHECK(d.empty() && why == "bad-base64");
    d = pem_certificates(one + "-----BEGIN CERTIFICATE-----\n-----END CERTIFICATE-----\n", why);
    CHECK(d.empty() && why == "bad-base64"); // an empty block refuses the whole file
    std::string many;
    for (size_t i = 0; i <= kMaxTestAnchors; ++i) many += one;
    d = pem_certificates(many, why);
    CHECK(d.empty() && why == "too-many");
    CHECK(format_test_anchors_loaded(2, "ab12") ==
          "test_anchors=loaded count=2 scope=.localhost sha256=ab12 (TEST ONLY: NS_SHEEPSSL_TEST_ANCHORS)");
    CHECK(format_test_anchors_refused("unreadable").compare(0, 40, "test_anchors=refused reason=unreadable (") == 0);

    const uint32_t lo = htonl(0x7f000001u);
    const uint32_t remap = htonl(kTestLoopbackRemapHostOrder);
    const uint32_t ext = htonl(0x5db8d822u);
    CHECK(test_loopback_remap_addr(true, "ok-1.sheepssl.localhost", lo) == remap);
    CHECK(test_loopback_remap_addr(true, "localhost", lo) == lo);
    CHECK(test_loopback_remap_addr(false, "ok-1.sheepssl.localhost", lo) == lo);
    CHECK(test_loopback_remap_addr(true, "example.com", lo) == lo);
    CHECK(test_loopback_remap_addr(true, "ok-1.sheepssl.localhost", ext) == ext);
    CHECK(test_loopback_remap_addr(true, "ok-1.sheepssl.localhost", remap) == remap);
}

static void test_rx_buffer()
{
    const size_t hw = 8;
    // Final bytes and EOF in ONE callback: the drain returns the bytes AND
    // reports not-live, because no further wake-up will come.
    RxBuffer a;
    CHECK(!a.on_receive("tail", 4, true, hw));
    std::string out;
    bool live = true, resume = true;
    a.drain(out, live, resume);
    CHECK(out == "tail" && !live && !resume);
    // Data without EOF: live, loop re-armed.
    RxBuffer b;
    CHECK(b.on_receive("abc", 3, false, hw));
    b.drain(out, live, resume);
    CHECK(out == "abc" && live && !resume);
    // EOF alone.
    RxBuffer c;
    CHECK(!c.on_receive(nullptr, 0, true, hw));
    c.drain(out, live, resume);
    CHECK(out.empty() && !live);
    // High water pauses the loop; the drain resumes it.
    RxBuffer d;
    CHECK(!d.on_receive("0123456789", 10, false, hw));
    CHECK(d.paused);
    d.drain(out, live, resume);
    CHECK(out.size() == 10 && live && resume && !d.paused);
}

static void test_upstream_retry()
{
    // Transient transport errors retry; deterministic local refusals
    // (bad-host), guest cancel/abort, timeouts, and trust/non-io errors do not.
    CHECK(should_retry_upstream_error("io:-9816"));
    CHECK(should_retry_upstream_error("io:54"));
    CHECK(should_retry_upstream_error("io:-1"));
    CHECK(should_retry_upstream_error("io:create"));
    CHECK(!should_retry_upstream_error("io:bad-host"));
    CHECK(!should_retry_upstream_error("io:aborted"));
    CHECK(!should_retry_upstream_error("io:cancelled"));
    CHECK(!should_retry_upstream_error("io:timeout"));
    CHECK(!should_retry_upstream_error(""));
    CHECK(!should_retry_upstream_error("io"));
    CHECK(!should_retry_upstream_error("trust:expired"));
    CHECK(!should_retry_upstream_error("trust:wrong-name"));
    CHECK(!should_retry_upstream_error("trust:rejected(-9812)"));
    CHECK(!should_retry_upstream_error("bad-host"));
}

int main()
{
    test_route();
    test_switch();
    test_state_dir();
    test_ca_route();
    test_guide_page();
    test_log_safe();
    test_dnsmap();
    test_dns_ldh();
    test_hello_scope();
    test_requests();
    test_rx_buffer();
    test_test_anchors();
    test_upstream_retry();
    if (g_fail) {
        fprintf(stderr, "sheepssl_test: %d check(s) FAILED\n", g_fail);
        return 1;
    }
    printf("sheepssl_test: PASS\n");
    return 0;
}
