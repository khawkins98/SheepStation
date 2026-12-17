#include "sheepssl_policy.h"
#include "sheepssl.h"
#include "sheepssl_guide.h"

#include <cctype>
#include <cstdio>
#include <cstring>

#include <arpa/inet.h>

extern "C" int sheepssl_route_decide(int enabled, uint32_t faddr, uint16_t fport,
                                     uint32_t special_addr, unsigned alias_lastbyte)
{
    if (!enabled) return SHEEPSSL_ROUTE_NONE;
    const bool alias = (faddr & htonl(0xffffff00u)) == special_addr;
    if (alias) {
        // slirp's own addresses (10.0.2.x) are never TLS-intercepted: 10.0.2.2
        // is the host's loopback, and a guest reaching a host service on
        // 10.0.2.2:443 expects that service. Only the one CA port is taken.
        if ((ntohl(faddr) & 0xffu) == alias_lastbyte && fport == htons(SHEEPSSL_CA_PORT))
            return SHEEPSSL_ROUTE_CA;
        return SHEEPSSL_ROUTE_NONE;
    }
    if (fport == htons(SHEEPSSL_TLS_PORT)) return SHEEPSSL_ROUTE_TLS;
    return SHEEPSSL_ROUTE_NONE;
}

namespace sheepssl {

namespace {

std::string lower(const char *s)
{
    std::string out;
    for (; s && *s; ++s) out += char(std::tolower(static_cast<unsigned char>(*s)));
    return out;
}

} // namespace

Choice parse_choice(const char *v)
{
    if (!v || !*v) return Choice::unset;
    const std::string s = lower(v);
    if (s == "1" || s == "on" || s == "true" || s == "yes") return Choice::on;
    if (s == "0" || s == "off" || s == "false" || s == "no") return Choice::off;
    if (s == "auto") return Choice::auto_;
    return Choice::invalid;
}

SwitchDecision decide_switch(bool built, const char *pref, const char *env, bool product_default,
                             bool network_on, const char *backend)
{
    SwitchDecision d;
    const Choice e = parse_choice(env), p = parse_choice(pref);
    d.env_refused = e == Choice::invalid;
    d.pref_refused = p == Choice::invalid;
    bool requested;
    if (e == Choice::on || e == Choice::off) {
        requested = e == Choice::on;
        d.source = "env";
    } else if (e == Choice::auto_) {
        requested = product_default;
        d.source = "default(auto)";
    } else if (p == Choice::on || p == Choice::off) {
        requested = p == Choice::on;
        d.source = "pref";
    } else {
        requested = product_default;
        d.source = "default(auto)";
    }
    d.requested = requested;
    if (!network_on) d.reason = "network-off";
    else if (!requested)
        d.reason = d.source == "env" ? "env-off" : d.source == "pref" ? "pref-off" : "default-off(auto)";
    else if (!built) d.reason = "not-built";
    else if (!backend || std::strcmp(backend, "slirp") != 0) d.reason = "backend-not-slirp";
    else {
        d.on = true;
        d.reason = d.source;
    }
    return d;
}

std::string format_witness(const SwitchDecision &d, const char *backend)
{
    std::string s = std::string("state=") + (d.on ? "on" : "off") + " reason=" + d.reason +
                    " source=" + d.source + " backend=" + (backend ? backend : "none");
    if (d.env_refused) s += " env=refused";
    if (d.pref_refused) s += " pref=refused";
    return s;
}

std::string state_dir_for(const char *env_dir, const char *home)
{
    if (env_dir && *env_dir) return env_dir;
    if (!home || !*home || home[0] != '/') return {};
    std::string h = home;
    while (h.size() > 1 && h.back() == '/') h.pop_back();
    return h + "/Library/Application Support/SheepStation/sheepssl";
}

std::string log_safe(const std::string &s, size_t max)
{
    std::string out;
    for (unsigned char c : s) {
        if (out.size() >= max) { out += "..."; break; }
        if (c == '"' || c == '\\') { out += '\\'; out += char(c); }
        else if (c >= 0x20 && c < 0x7f) out += char(c);
        else out += '?';
    }
    return out;
}

// ---------------------------------------------------------------- ClientHello

namespace {

unsigned be16(const unsigned char *p) { return unsigned(p[0]) << 8 | p[1]; }

// RFC 8701 GREASE values (0x0a0a, 0x1a1a, ... 0xfafa) say nothing about what
// the client supports.
bool is_grease(unsigned v) { return (v & 0x0f0f) == 0x0a0a && (v >> 8) == (v & 0xff); }

} // namespace

size_t hello_record_need(const unsigned char *d, size_t len)
{
    if (len < 1) return 2;
    if (d[0] & 0x80) return len < 2 ? 2 : 2 + (size_t((d[0] & 0x7f)) << 8 | d[1]);
    if (d[0] != 0x16) return 0;
    return len < 5 ? 5 : 5 + be16(d + 3);
}

HelloInfo parse_client_hello(const unsigned char *d, size_t len)
{
    HelloInfo h;
    const size_t need = hello_record_need(d, len);
    if (need == 0 || len < need) return h;
    if (d[0] & 0x80) {
        // SSLv2-format (compatibility) hello: no extensions, so never SNI.
        if (need < 11 || d[2] != 1) return h;
        h.sslv2_format = true;
        h.legacy_version = be16(d + 3);
        const size_t spec_len = be16(d + 5);
        h.session_id_len = be16(d + 7);
        if (11 + spec_len > need) return h;
        for (size_t i = 0; i + 3 <= spec_len; i += 3) {
            const unsigned char *s = d + 11 + i;
            h.suites.push_back(s[0] ? (0x01000000u | unsigned(s[0]) << 16 | be16(s + 1)) : be16(s + 1));
        }
        h.parsed = true;
        return h;
    }
    // TLS record carrying a handshake: type 1 (ClientHello) whose whole body
    // is inside this record.
    const unsigned char *hs = d + 5;
    const size_t rec = need - 5;
    if (rec < 4 || hs[0] != 1) return h;
    const size_t hl = size_t(hs[1]) << 16 | size_t(hs[2]) << 8 | hs[3];
    if (4 + hl > rec) return h; // split across records: not a 2001 browser
    const unsigned char *b = hs + 4;
    size_t off = 0;
    if (hl < 2 + 32 + 1) return h;
    h.legacy_version = be16(b);
    off = 2 + 32;
    h.session_id_len = b[off];
    off += 1 + b[off];
    if (off + 2 > hl) return h;
    const size_t cl = be16(b + off);
    off += 2;
    if (off + cl > hl) return h;
    for (size_t i = 0; i + 2 <= cl; i += 2) h.suites.push_back(be16(b + off + i));
    off += cl;
    if (off + 1 > hl) return h;
    off += 1 + b[off]; // compression methods
    if (off > hl) return h;
    if (off + 2 <= hl) {
        const size_t el = be16(b + off);
        off += 2;
        if (off + el > hl) return h;
        const size_t end = off + el;
        while (off + 4 <= end) {
            const unsigned type = be16(b + off), l = be16(b + off + 2);
            off += 4;
            if (off + l > end) return h;
            if (type == 0) h.has_sni = true;
            if (type == 43 && l >= 1) {
                const size_t n = b[off];
                for (size_t i = 0; i + 2 <= n && 1 + i + 2 <= l; i += 2) {
                    const unsigned v = be16(b + off + 1 + i);
                    if (!is_grease(v) && v > h.max_supported) h.max_supported = v;
                }
            }
            off += l;
        }
    }
    h.parsed = true;
    return h;
}

bool hello_wants_bridge(const HelloInfo &h)
{
    if (!h.parsed) return false;
    // An SSLv2-format hello carries the client's highest version in its
    // version field; a TLS 1.2 client may still send one for compatibility.
    if (h.sslv2_format) return h.legacy_version < 0x0303;
    return h.legacy_version < 0x0303 && h.max_supported < 0x0303 && !h.has_sni;
}

// ---------------------------------------------------------------- HTTP requests

namespace {

std::string lower_s(std::string s)
{
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Every value of the headers called name, in order.
std::vector<std::string> header_values(const std::string &head, const char *name)
{
    std::vector<std::string> out;
    const std::string want = lower_s(name) + ":";
    size_t pos = head.find('\n'); // skip the request line
    pos = pos == std::string::npos ? head.size() : pos + 1;
    while (pos < head.size()) {
        size_t eol = head.find('\n', pos);
        if (eol == std::string::npos) eol = head.size();
        const std::string line = head.substr(pos, eol - pos);
        pos = eol + 1;
        if (lower_s(line.substr(0, want.size())) != want) continue;
        std::string v = line.substr(want.size());
        v.erase(0, v.find_first_not_of(" \t"));
        const size_t last = v.find_last_not_of(" \t\r");
        v.erase(last == std::string::npos ? 0 : last + 1);
        out.push_back(v);
    }
    return out;
}

} // namespace

std::string header_value(const std::string &head, const char *name)
{
    const std::vector<std::string> v = header_values(head, name);
    return v.empty() ? std::string() : v.front();
}

bool host_name_ok(const std::string &host)
{
    if (host.empty() || host.size() > 255) return false;
    if (host[0] == '[') {
        if (host.size() < 3 || host.back() != ']') return false;
        for (size_t i = 1; i + 1 < host.size(); ++i) {
            const char c = host[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == ':' || c == '.')) return false;
        }
        return true;
    }
    for (char c : host)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.')) return false;
    return true;
}

bool upstream_host_allowed(const std::string &host, bool test_anchors_loaded)
{
    if (!host_name_ok(host) || host[0] == '[') return false;
    std::string h = lower_s(host);
    while (!h.empty() && h.back() == '.') h.pop_back();
    if (h.empty() || h == "localhost" || h == ".localhost") return false;
    static const std::string kDotLocalhost = ".localhost";
    if (h.size() > kDotLocalhost.size() &&
        h.compare(h.size() - kDotLocalhost.size(), kDotLocalhost.size(), kDotLocalhost) == 0) {
        return test_anchors_loaded && test_anchor_scope(host);
    }
    struct in_addr addr{};
    if (inet_aton(h.c_str(), &addr) != 0) {
        const uint32_t ip = ntohl(addr.s_addr);
        if ((ip >> 24) == 127u) return false;                  // 127.0.0.0/8 loopback
        if ((ip >> 24) == 0u) return false;                    // 0.0.0.0/8 unspecified
        if ((ip & 0xffffff00u) == 0x0a000200u) return false;   // 10.0.2.0/24 slirp alias range
    }
    return true;
}

HostField parse_host(const std::string &head, std::string &host)
{
    host.clear();
    const std::vector<std::string> v = header_values(head, "host");
    if (v.empty()) return HostField::absent;
    if (v.size() != 1) return HostField::invalid; // two Host headers: ambiguous
    std::string h = lower_s(v.front());
    std::string port;
    if (!h.empty() && h[0] == '[') {
        const size_t close = h.find(']');
        if (close == std::string::npos) return HostField::invalid;
        const std::string rest = h.substr(close + 1);
        if (!rest.empty()) {
            if (rest[0] != ':') return HostField::invalid;
            port = rest.substr(1);
        }
        h.erase(close + 1);
    } else {
        const size_t colon = h.find(':');
        if (colon != std::string::npos) {
            port = h.substr(colon + 1);
            h.erase(colon);
        }
    }
    for (char c : port)
        if (c < '0' || c > '9') return HostField::invalid;
    if (!host_name_ok(h)) return HostField::invalid;
    host = h;
    return HostField::valid;
}

std::string host_of(const std::string &head)
{
    std::string host;
    return parse_host(head, host) == HostField::valid ? host : std::string();
}

std::string choose_upstream_host(const std::string &head, const std::vector<std::string> &dns_names)
{
    std::string host;
    switch (parse_host(head, host)) {
    case HostField::valid: return host;
    case HostField::invalid: return {};
    case HostField::absent: break;
    }
    if (dns_names.size() == 1 && host_name_ok(lower_s(dns_names.front()))) return lower_s(dns_names.front());
    return {};
}

bool parse_content_length(const std::string &head, unsigned long long &value)
{
    value = 0;
    const std::vector<std::string> v = header_values(head, "content-length");
    if (v.empty()) return true;
    if (v.size() != 1) return false;
    const std::string &s = v.front();
    if (s.empty() || s.size() > 15) return false; // below 2^53, so no overflow
    for (char c : s)
        if (c < '0' || c > '9') return false;
    for (char c : s) value = value * 10 + unsigned(c - '0');
    if (value > kMaxContentLength) return false;
    return true;
}

bool RequestStream::feed(const char *data, size_t len, std::vector<Item> &out, std::string &why)
{
    size_t i = 0;
    while (i < len) {
        if (body_left_ > 0) {
            const size_t take = size_t(body_left_ < len - i ? body_left_ : len - i);
            out.push_back({false, std::string(data + i, take)});
            body_left_ -= take;
            i += take;
            continue;
        }
        head_.push_back(data[i++]);
        if (head_.size() > 65536) { why = "head-too-large"; return false; }
        if (head_.size() < 4 || head_.compare(head_.size() - 4, 4, "\r\n\r\n") != 0) continue;
        if (head_.compare(0, 2, "\r\n") == 0) {
            head_.erase(0, head_.find_first_not_of("\r\n")); // stray CRLF (RFC 7230 3.5)
            if (head_.empty()) continue;
        }
        if (lower_s(header_value(head_, "transfer-encoding")).find("chunked") != std::string::npos) {
            why = "chunked-request-body";
            return false;
        }
        if (!parse_content_length(head_, body_left_) || body_left_ > kMaxRequestBodyBytes) {
            why = "bad-content-length";
            return false;
        }
        out.push_back({true, head_});
        head_.clear();
    }
    return true;
}

bool request_host_allowed(const std::string &first_host, const std::string &head)
{
    std::string host;
    if (parse_host(head, host) == HostField::invalid) return false;
    return host == first_host;
}

std::string log_path_prefix(const std::string &target)
{
    std::string path = target.substr(0, target.find_first_of("?#"));
    // Absolute form (a proxy-style request): keep only the path.
    const size_t scheme = path.find("://");
    if (scheme != std::string::npos && path.find('/') > scheme) {
        const size_t slash = path.find('/', scheme + 3);
        path = slash == std::string::npos ? "/" : path.substr(slash);
    }
    if (path.empty() || path == "*") return path.empty() ? "/" : "*";
    size_t i = path[0] == '/' ? 1 : 0;
    size_t end = path.size();
    bool cut_param = false;
    for (size_t k = i; k < path.size(); ++k) {
        if (path[k] == '/') { end = k; break; }
        // Matrix parameters and key=value segments carry session ids
        // (/x;jsessionid=...): cut there too, marked with "...".
        if (path[k] == ';' || path[k] == '=') { end = k; cut_param = true; break; }
        if (path[k] == '%' && k + 2 < path.size() && path[k + 1] == '2' &&
            (path[k + 2] == 'F' || path[k + 2] == 'f')) {
            end = k;
            break;
        }
    }
    std::string seg = path.substr(i, end - i);
    const bool more = end < path.size();
    std::string out = "/";
    if (seg.size() > kLogSegmentMax) out += seg.substr(0, kLogSegmentMax) + "...";
    else out += seg;
    if (cut_param) out += "...";
    else if (more) out += "/...";
    return out;
}

std::string request_log_fields(const std::string &head, bool full)
{
    const std::string line = head.substr(0, head.find("\r\n"));
    if (full) return "request_line=\"" + log_safe(line) + "\"";
    const size_t sp1 = line.find(' ');
    const std::string method = line.substr(0, sp1);
    std::string target;
    if (sp1 != std::string::npos) {
        const size_t sp2 = line.find(' ', sp1 + 1);
        target = line.substr(sp1 + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp1 - 1);
    }
    const std::string site = host_of(head);
    return "request=\"" + log_safe(method, 16) + " " + (site.empty() ? "-" : log_safe(site, 100)) + " " +
           log_safe(log_path_prefix(target), kLogSegmentMax + 16) + "\"";
}

// ---------------------------------------------------------------- test trust anchors

bool test_anchor_scope(const std::string &host)
{
    std::string h = lower_s(host);
    if (!host_name_ok(h)) return false;
    if (!h.empty() && h.back() == '.') h.pop_back();
    static const std::string kSuffix = ".localhost";
    if (h.size() <= kSuffix.size()) return false;
    if (h.compare(h.size() - kSuffix.size(), kSuffix.size(), kSuffix) != 0) return false;
    // Every label before the suffix must be non-empty.
    const std::string front = h.substr(0, h.size() - kSuffix.size());
    if (front.empty() || front.front() == '.' || front.back() == '.' ||
        front.find("..") != std::string::npos)
        return false;
    return true;
}

namespace {

int b64val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool b64decode(const std::string &in, std::string &out)
{
    out.clear();
    unsigned acc = 0;
    int bits = 0, pad = 0;
    for (char c : in) {
        if (c == ' ' || c == '\r' || c == '\n' || c == '\t') continue;
        if (c == '=') { ++pad; continue; }
        if (pad) return false; // data after padding
        const int v = b64val(c);
        if (v < 0) return false;
        acc = (acc << 6) | unsigned(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(char((acc >> bits) & 0xff));
        }
    }
    return pad <= 2 && !out.empty();
}

} // namespace

std::vector<std::string> pem_certificates(const std::string &pem, std::string &why)
{
    std::vector<std::string> out;
    why.clear();
    if (pem.empty()) { why = "empty"; return out; }
    static const std::string kBegin = "-----BEGIN CERTIFICATE-----";
    static const std::string kEnd = "-----END CERTIFICATE-----";
    size_t pos = 0;
    while (true) {
        const size_t b = pem.find(kBegin, pos);
        if (b == std::string::npos) break;
        const size_t e = pem.find(kEnd, b + kBegin.size());
        if (e == std::string::npos) { why = "unterminated"; out.clear(); return out; }
        std::string der;
        if (!b64decode(pem.substr(b + kBegin.size(), e - b - kBegin.size()), der)) {
            why = "bad-base64";
            out.clear();
            return out;
        }
        if (out.size() >= kMaxTestAnchors) { why = "too-many"; out.clear(); return out; }
        out.push_back(der);
        pos = e + kEnd.size();
    }
    if (out.empty()) why = "no-certificate";
    return out;
}

std::string format_test_anchors_loaded(size_t count, const std::string &first_sha256_hex)
{
    return "test_anchors=loaded count=" + std::to_string(count) + " scope=.localhost sha256=" +
           log_safe(first_sha256_hex, 64) + " (TEST ONLY: NS_SHEEPSSL_TEST_ANCHORS)";
}

std::string format_test_anchors_refused(const std::string &reason)
{
    return "test_anchors=refused reason=" + log_safe(reason, 80) +
           " (no anchors in use; .localhost names get plain system trust)";
}

uint32_t test_loopback_remap_addr(bool anchors_loaded, const std::string &qname, uint32_t addr_be)
{
    // Why: bound strictly to NS_SHEEPSSL_TEST_ANCHORS + *.localhost + 127.0.0.1
    // so non-test traffic and external IPs are never rewritten; assumes slirp's
    // guest alias range (10.0.2.x) never collides with 192.0.2.80.
    if (!anchors_loaded) return addr_be;
    if (!test_anchor_scope(qname)) return addr_be;
    if (addr_be != htonl(0x7f000001u)) return addr_be;
    return htonl(kTestLoopbackRemapHostOrder);
}

// ---------------------------------------------------------------- upstream receive

bool RxBuffer::on_receive(const char *data, size_t len, bool complete_or_error, size_t high_water)
{
    if (data && len) rx.append(data, len);
    if (complete_or_error) {
        eof = true;
        return false;
    }
    if (rx.size() >= high_water) {
        paused = true;
        return false;
    }
    return true;
}

void RxBuffer::drain(std::string &out, bool &live, bool &resume)
{
    out.swap(rx);
    rx.clear();
    resume = false;
    if (paused && !eof) {
        paused = false;
        resume = true;
    }
    live = !eof;
}

bool should_retry_upstream_error(const std::string &error)
{
    if (error.compare(0, 3, "io:") != 0) return false;
    if (error == "io:aborted" || error == "io:cancelled" || error == "io:timeout") return false;
    if (error == "io:bad-host") return false;
    return true;
}

std::string ca_http_response(const std::string &head, const std::string &ca_der,
                             std::string &served)
{
    const std::string line = head.substr(0, head.find("\r\n"));
    const size_t sp1 = line.find(' ');
    const std::string method = line.substr(0, sp1);
    std::string path;
    if (sp1 != std::string::npos) {
        const size_t sp2 = line.find(' ', sp1 + 1);
        path = line.substr(sp1 + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp1 - 1);
    }
    // Absolute form (a browser with a proxy configured): keep only the path.
    if (path.compare(0, 7, "http://") == 0) {
        const size_t slash = path.find('/', 7);
        path = slash == std::string::npos ? "/" : path.substr(slash);
    }
    const size_t q = path.find('?');
    if (q != std::string::npos) path.erase(q);
    const bool head_only = method == "HEAD";
    // HTTP/1.0 and Connection: close: one request per connection keeps the
    // bridge's CA server a single read and a single write.
    auto reply = [&](const char *status, const char *type, const std::string &body) {
        std::string r = std::string("HTTP/1.0 ") + status + "\r\nContent-Type: " + type +
                        "\r\nContent-Length: " + std::to_string(body.size()) +
                        "\r\nPragma: no-cache\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
        return head_only ? r : r + body;
    };
    if (method != "GET" && !head_only) {
        served = "bad-method";
        return reply("405 Method Not Allowed", "text/html",
                     "<HTML><BODY><P>Only GET is supported here.</P></BODY></HTML>\r\n");
    }
    if (path == SHEEPSSL_CA_PATH) {
        served = "ca-der";
        // The type both browsers act on (VERIFIED, #3725 step 1): Navigator
        // runs its New Certificate Authority assistant, IE5 its accept-CA
        // dialog. DER, not PEM: Navigator 4 reads DER here.
        return reply("200 OK", "application/x-x509-ca-cert", ca_der);
    }
    if (path == "/" || path == "/index.html") {
        served = "index";
        // The guided install page (sheepssl_guide.h), tailored to the User-Agent.
        return reply("200 OK", "text/html", guide_page(head));
    }
    served = "not-found";
    return reply("404 Not Found", "text/html",
                 "<HTML><BODY><P>Not found. The certificate is at <A HREF=\"" SHEEPSSL_CA_PATH
                 "\">" SHEEPSSL_CA_PATH "</A>.</P></BODY></HTML>\r\n");
}

} // namespace sheepssl
