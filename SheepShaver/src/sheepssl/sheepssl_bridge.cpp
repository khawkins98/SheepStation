// SheepSSL: the in-emulator legacy-TLS bridge (#3725 step 2).
//
// slirp's tcp_fconnect() hands each guest TCP connection to port 443 (and to
// the CA port on the host alias) to sheepssl_attach(), which returns one end
// of an AF_UNIX socketpair for slirp to use as the connection's host socket.
// A bridge thread owns the other end. For TLS it: classifies the first byte
// (TLS record, SSLv2-format hello, or not TLS, which is relayed plainly to
// the original address); answers the legacy handshake with a leaf naming
// every host the guest recently resolved to that address; reads each HTTP
// request head; opens a modern TLS connection to the Host header's name
// through Network.framework with macOS system trust; and relays only after
// that verification succeeds. A trust failure is answered with a local error
// page and no upstream byte.
//
// Ported from the measured standalone prototype
// (tools/experimental/sheepssl-bridge/sheepssl_bridge.cpp, GnuTLS run of
// #3725). Every guest-measured condition is kept: SSL 3.0 with the
// SSLv2-format hello, RC4-MD5 and 3DES, session resumption (GnuTLS patched by
// build-gnutls.sh), PrintableString/T61String names, the multi-name CN shell
// expression, SHA-1/RSA-2048 with one shared leaf key, the error page as the
// only trust-failure policy, 300 s handshake and stall limits, and the Host
// check on every request of a kept-alive connection. The `[SHEEPSSL] conn=N`
// log lines keep the prototype's format.
//
// Threads: slirp's thread only creates the socketpair and starts a detached
// worker; nothing here blocks it. Workers hold a shared_ptr to the Core, so a
// worker that outlives runtime_stop()'s bounded wait never touches freed
// state. Bounds: kMaxConns live connections (slirp connects directly beyond
// that), Upstream::kHighWater buffered upstream bytes per connection, 64 KiB
// request heads, kLeafCacheMax leaves, SessionDb::kMax sessions, the DnsMap
// caps, and kLogBudget budgeted log lines per guest generation.
#include "sheepssl.h"
#include "sheepssl_css.h"
#include "sheepssl_simplify.h"
#include "sheepssl_dnsmap.h"
#include "sheepssl_pki.h"
#include "sheepssl_policy.h"
#include "sheepssl_runtime.h"
#include "sheepssl_upstream.h"

#include "sheepssl_gnutls.h"

#include <arpa/inet.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <map>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <poll.h>
#include <set>
#include <string>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace sheepssl {
namespace {

// Both browsers offer only SSL 3.0, with RC4-128-MD5 and 3DES-EDE-CBC-SHA
// among their suites (#3725). TLS 1.0-1.2 and AES/ECDHE stay enabled for
// later browsers. %COMPAT relaxes record-layer strictness for old peers. The
// client's suite order wins, so both browsers get RC4-MD5, their first choice.
const char kPriority[] =
    "NONE:+VERS-TLS1.2:+VERS-TLS1.1:+VERS-TLS1.0:+VERS-SSL3.0:+RSA:+ECDHE-RSA:"
    "+AES-128-GCM:+AES-128-CBC:+AES-256-CBC:+ARCFOUR-128:+3DES-CBC:+AEAD:+SHA1:+MD5:+SHA256:"
    "+COMP-NULL:+SIGN-ALL:+GROUP-ALL:%COMPAT";

// Handshake and request stalls wait minutes, not seconds: IE5 asks for its
// certificate password, and Navigator raises Certificate Name Check, while
// the handshake is paused. A 15 s limit turned late answers into IE5's
// "Security failure" (#3725 step 1); 40 s and 66 s answers completed at 300 s.
constexpr int kHandshakeIdleMs = 300 * 1000;
constexpr int kStallMs = 300 * 1000;
// A TLS client speaks first, at once. If nothing arrives in this long the
// protocol is not TLS (a server-speaks-first service on 443), so it is
// relayed plainly instead of waiting out the handshake limit.
constexpr int kFirstByteMs = 10 * 1000;
constexpr int kUpstreamConnectMs = 15 * 1000;
// Upstream connection attempts per request for a transport failure; the retry
// loop in serve_tls records the measurement behind 3.
constexpr unsigned kUpstreamAttempts = 3;
// Browsers open a handful of connections per page; 32 leaves headroom while
// capping threads and buffers. Over the cap, slirp connects directly, which
// is today's (failing) HTTPS behaviour, not a hang.
constexpr size_t kMaxConns = 32;
constexpr size_t kLeafCacheMax = 128;
constexpr int kSocketBuf = 256 * 1024; // AF_UNIX defaults to 8 KiB on macOS
constexpr unsigned kLogBudget = 4000;
std::atomic<bool> g_test_anchors_loaded{false};
constexpr int kStopWaitMs = 3000;

// ---------------------------------------------------------------- logging

// Never destroyed: a worker still logging during process exit must not find
// a destructed mutex.
std::mutex &log_mutex()
{
    static std::mutex *m = new std::mutex;
    return *m;
}
std::atomic<unsigned> g_log_used{0};

// NS_SHEEPSSL_LOG_URLS=1: log decrypted request lines in full (path and
// query) and the CA page's User-Agent. Off by default: boot.log is shared in
// bug reports, and a query string can carry search terms or session tokens.
bool log_full_urls()
{
    static const bool on = [] {
        const char *v = getenv("NS_SHEEPSSL_LOG_URLS");
        return v && (!strcmp(v, "1") || !strcmp(v, "on") || !strcmp(v, "true") || !strcmp(v, "yes"));
    }();
    return on;
}
std::atomic<bool> g_log_capped{false};

// #47 review: one cap on the response bytes all connections hold for
// rewriting at once (kHoldBudgetMax in sheepssl_http.h says why 64 MiB).
HoldBudget g_hold_budget(kHoldBudgetMax);

// NS_SHEEPSSL_CSS_ESCAPE=0 turns off the #3756 CSS escape workaround (on by
// default): text/css responses are then relayed exactly as the site sent them.
bool css_escape_on()
{
    static const bool on = css_escape_enabled(getenv("NS_SHEEPSSL_CSS_ESCAPE"));
    return on;
}

// The #47 HTML simplifier: text/html responses are rewritten into markup
// Navigator 4.77 and IE 5 render, with a "View original" banner. Decided once
// per runtime_start from the `sheepssl_simplify` pref, NS_SHEEPSSL_SIMPLIFY
// and the product default (decide_html_simplify, read in ether_unix.cpp), so
// the switch and its witness always agree. Same-PID Restart keeps it, like
// the bridge switch. Independent of the CSS escape: either, both or neither
// may run.
std::atomic<bool> g_html_simplify{false};
bool html_simplify_on() { return g_html_simplify.load(); }

void vlog(bool budgeted, const char *fmt, va_list ap)
{
    if (budgeted) {
        if (g_log_used.fetch_add(1) >= kLogBudget) {
            if (!g_log_capped.exchange(true)) {
                std::lock_guard<std::mutex> g(log_mutex());
                fprintf(stderr, "[SHEEPSSL] log_budget_exhausted lines=%u further per-connection "
                                "lines suppressed until the next guest generation\n", kLogBudget);
            }
            return;
        }
    }
    std::lock_guard<std::mutex> g(log_mutex());
    fputs("[SHEEPSSL] ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
}

// Per-connection lines: budgeted.
void LOG(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void LOG(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vlog(true, fmt, ap);
    va_end(ap);
}

// Lifecycle lines (witness, PKI, restart, stop): always printed.
void LOG_ALWAYS(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void LOG_ALWAYS(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vlog(false, fmt, ap);
    va_end(ap);
}

// ---------------------------------------------------------------- helpers

std::string lower(std::string s)
{
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string dotted(uint32_t addr_be)
{
    char b[INET_ADDRSTRLEN] = "?";
    in_addr a{};
    a.s_addr = addr_be;
    inet_ntop(AF_INET, &a, b, sizeof b);
    return b;
}

bool wait_fd(int fd, short events, int ms)
{
    pollfd p{fd, events, 0};
    int r;
    do r = poll(&p, 1, ms); while (r < 0 && errno == EINTR);
    return r > 0;
}

bool send_all(int fd, const char *data, size_t len, int idle_ms)
{
    while (len) {
        const ssize_t n = send(fd, data, len, 0);
        if (n > 0) { data += n; len -= size_t(n); continue; }
        if (n < 0 && (errno == EAGAIN || errno == EINTR) && wait_fd(fd, POLLOUT, idle_ms)) continue;
        return false;
    }
    return true;
}

std::string html_escape(const std::string &s)
{
    std::string o;
    for (char c : s) {
        if (c == '<') o += "&lt;";
        else if (c == '>') o += "&gt;";
        else if (c == '&') o += "&amp;";
        else if (c == '"') o += "&quot;";
        else o += c;
    }
    return o;
}

// Suite names as OpenSSL printed them in the step-1 logs, so the client_hello
// and local_handshake lines stay comparable across builds.
const char *suite_name(unsigned id)
{
    switch (id) {
    case 0x0004: return "RC4-MD5";
    case 0x0005: return "RC4-SHA";
    case 0x000a: return "DES-CBC3-SHA";
    case 0x002f: return "AES128-SHA";
    case 0x0035: return "AES256-SHA";
    case 0x003c: return "AES128-SHA256";
    case 0x009c: return "AES128-GCM-SHA256";
    case 0xc013: return "ECDHE-RSA-AES128-SHA";
    case 0xc014: return "ECDHE-RSA-AES256-SHA";
    case 0xc02f: return "ECDHE-RSA-AES128-GCM-SHA256";
    case 0x00ff: return "TLS_EMPTY_RENEGOTIATION_INFO_SCSV";
    default: return nullptr;
    }
}

std::string hex_id(unsigned id)
{
    char b[8];
    snprintf(b, sizeof b, "%04x", id);
    return b;
}

const char *version_name(gnutls_session_t s)
{
    switch (gnutls_protocol_get_version(s)) {
    case GNUTLS_SSL3: return "SSLv3";
    case GNUTLS_TLS1_0: return "TLSv1";
    case GNUTLS_TLS1_1: return "TLSv1.1";
    case GNUTLS_TLS1_2: return "TLSv1.2";
    case GNUTLS_TLS1_3: return "TLSv1.3";
    default: return "unknown";
    }
}

std::string cipher_name(gnutls_session_t s)
{
    const gnutls_kx_algorithm_t kx = gnutls_kx_get(s);
    const gnutls_cipher_algorithm_t c = gnutls_cipher_get(s);
    const gnutls_mac_algorithm_t m = gnutls_mac_get(s);
    if (kx == GNUTLS_KX_RSA && c == GNUTLS_CIPHER_ARCFOUR_128 && m == GNUTLS_MAC_MD5) return "RC4-MD5";
    if (kx == GNUTLS_KX_RSA && c == GNUTLS_CIPHER_ARCFOUR_128 && m == GNUTLS_MAC_SHA1) return "RC4-SHA";
    if (kx == GNUTLS_KX_RSA && c == GNUTLS_CIPHER_3DES_CBC && m == GNUTLS_MAC_SHA1) return "DES-CBC3-SHA";
    if (kx == GNUTLS_KX_RSA && c == GNUTLS_CIPHER_AES_128_CBC && m == GNUTLS_MAC_SHA1) return "AES128-SHA";
    if (kx == GNUTLS_KX_RSA && c == GNUTLS_CIPHER_AES_256_CBC && m == GNUTLS_MAC_SHA1) return "AES256-SHA";
    const char *n = gnutls_cipher_suite_get_name(kx, c, m);
    return n ? n : "unknown";
}

// Session-ID cache. SSL 3.0 has no tickets, so this store is the only way to
// spare the emulated guest an RSA operation per repeat connection; both
// browsers resumed every repeat connection once GnuTLS was patched (#3725).
struct SessionDb {
    std::mutex m;
    std::map<std::string, std::string> data;
    std::deque<std::string> order;
    static constexpr size_t kMax = 1024;

    void clear()
    {
        std::lock_guard<std::mutex> g(m);
        data.clear();
        order.clear();
    }
    static int store(void *ptr, gnutls_datum_t key, gnutls_datum_t value)
    {
        auto *db = static_cast<SessionDb *>(ptr);
        size_t n;
        {
            std::lock_guard<std::mutex> g(db->m);
            std::string k(reinterpret_cast<char *>(key.data), key.size);
            if (!db->data.count(k)) db->order.push_back(k);
            db->data[k].assign(reinterpret_cast<char *>(value.data), value.size);
            while (db->order.size() > kMax) {
                db->data.erase(db->order.front());
                db->order.pop_front();
            }
            n = db->data.size();
        }
        LOG("session_cache store id_len=%u entries=%zu", key.size, n);
        return 0;
    }
    static gnutls_datum_t retrieve(void *ptr, gnutls_datum_t key)
    {
        auto *db = static_cast<SessionDb *>(ptr);
        gnutls_datum_t out{nullptr, 0};
        bool hit;
        {
            std::lock_guard<std::mutex> g(db->m);
            auto it = db->data.find(std::string(reinterpret_cast<char *>(key.data), key.size));
            hit = it != db->data.end();
            if (hit) {
                out.data = static_cast<unsigned char *>(gnutls_malloc(it->second.size()));
                if (out.data) {
                    memcpy(out.data, it->second.data(), it->second.size());
                    out.size = unsigned(it->second.size());
                }
            }
        }
        LOG("session_cache lookup id_len=%u hit=%d", key.size, hit ? 1 : 0);
        return out;
    }
    static int remove(void *ptr, gnutls_datum_t key)
    {
        auto *db = static_cast<SessionDb *>(ptr);
        std::lock_guard<std::mutex> g(db->m);
        db->data.erase(std::string(reinterpret_cast<char *>(key.data), key.size));
        return 0;
    }
};

// A leaf credential, shared by every session that uses it; freed when the
// cache has dropped it and the last session using it has ended.
struct Cred {
    gnutls_certificate_credentials_t cred = nullptr;
    ~Cred() { if (cred) gnutls_certificate_free_credentials(cred); }
};

// ---------------------------------------------------------------- state

struct Conn {
    unsigned id = 0;
    int fd = -1;            // bridge end of the socketpair
    int route = SHEEPSSL_ROUTE_NONE;
    uint32_t faddr = 0;     // network order
    uint16_t fport = 0;     // network order
    std::vector<std::string> names;

    std::mutex m;
    bool cancelled = false;
    Upstream *up = nullptr; // set while a worker owns one
    int plain_fd = -1;      // plain-relay socket while open

    bool is_cancelled()
    {
        std::lock_guard<std::mutex> g(m);
        return cancelled;
    }
    // Any thread. shutdown() wakes every poll() on the socket, so a worker
    // blocked in a handshake, a request read or the relay ends at once.
    // fd < 0 means the worker has already closed it (and the number may be
    // reused), so nothing is shut down.
    void cancel()
    {
        std::lock_guard<std::mutex> g(m);
        cancelled = true;
        if (fd < 0) return;
        shutdown(fd, SHUT_RDWR);
        if (up) up->abort();
        if (plain_fd >= 0) shutdown(plain_fd, SHUT_RDWR);
    }
};

struct Core {
    std::string state_dir;
    std::unique_ptr<Pki> pki;
    gnutls_priority_t prio = nullptr;
    SessionDb sessions;

    std::mutex leaf_mutex;
    std::map<std::string, std::shared_ptr<Cred>> leaves;
    std::deque<std::string> leaf_order;

    std::mutex m; // live
    std::condition_variable cv;
    std::set<std::shared_ptr<Conn>> live;

    ~Core()
    {
        if (prio) gnutls_priority_deinit(prio);
    }
};

std::mutex g_core_mutex;
std::shared_ptr<Core> g_core;          // non-null exactly while SheepSSL is on
std::atomic<bool> g_enabled{false};
std::atomic<unsigned> g_conn_seq{0};
std::atomic<unsigned> g_generation{1};

// Written on the slirp thread (DNS replies) and read there (attach); the lock
// covers runtime_restart() clearing it from the emulator thread.
std::mutex g_dns_mutex;
DnsMap g_dns;

std::shared_ptr<Core> core_ref()
{
    std::lock_guard<std::mutex> g(g_core_mutex);
    return g_core;
}

std::shared_ptr<Cred> leaf_for(Core &core, const std::vector<std::string> &names, double &issue_ms)
{
    std::string key;
    for (auto &n : names) key += n + ",";
    std::lock_guard<std::mutex> g(core.leaf_mutex);
    issue_ms = 0;
    auto hit = core.leaves.find(key);
    if (hit != core.leaves.end()) return hit->second;
    const auto t0 = std::chrono::steady_clock::now();
    gnutls_x509_crt_t leaf = core.pki->issue_leaf(names);
    issue_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (!leaf) return nullptr;
    auto c = std::make_shared<Cred>();
    gnutls_certificate_allocate_credentials(&c->cred);
    // The leaf alone: both browsers hold the CA from their own store.
    const int rc = gnutls_certificate_set_x509_key(c->cred, &leaf, 1, core.pki->leaf_key());
    gnutls_x509_crt_deinit(leaf);
    if (rc < 0) return nullptr;
    core.leaves[key] = c;
    core.leaf_order.push_back(key);
    while (core.leaf_order.size() > kLeafCacheMax) {
        core.leaves.erase(core.leaf_order.front());
        core.leaf_order.pop_front();
    }
    return c;
}

// ---------------------------------------------------------------- TLS helpers

bool wait_tls(gnutls_session_t s, int fd, int ms)
{
    return wait_fd(fd, gnutls_record_get_direction(s) ? POLLOUT : POLLIN, ms);
}

bool tls_write_all(gnutls_session_t s, int fd, const char *data, size_t len, int idle_ms)
{
    while (len) {
        const ssize_t n = gnutls_record_send(s, data, std::min<size_t>(len, 16384));
        if (n > 0) { data += n; len -= size_t(n); continue; }
        if ((n == GNUTLS_E_AGAIN || n == GNUTLS_E_INTERRUPTED) && wait_tls(s, fd, idle_ms)) continue;
        return false;
    }
    return true;
}

ssize_t tls_read(gnutls_session_t s, char *buf, size_t len)
{
    ssize_t n;
    do n = gnutls_record_recv(s, buf, len); while (n == GNUTLS_E_INTERRUPTED);
    return n;
}

// A short, bounded close_notify, so a cached session stays resumable and a
// peer that has gone cannot hold the thread. The fd is closed by the worker.
void tls_bye(gnutls_session_t s, int fd)
{
    for (int i = 0; i < 4; ++i) {
        const int r = gnutls_bye(s, GNUTLS_SHUT_WR);
        if (r != GNUTLS_E_AGAIN && r != GNUTLS_E_INTERRUPTED) break;
        if (!wait_tls(s, fd, 1000)) break;
    }
}

std::string error_page(const std::string &host, const std::string &reason)
{
    // HTTP/1.0 plus explicit no-cache headers: Navigator 4 and IE5 predate
    // most cache-control semantics, and the page must never be cached in
    // place of the real site. Both browsers render it (#3725, VERIFIED);
    // a reset instead left the previous page up under the new URL.
    // The wording follows the reason: "trust:..." is macOS refusing the
    // site; anything else ("io:...", "no-host") is a connection that never
    // opened, which must not read as a certificate verdict.
    const bool trust = reason.compare(0, 6, "trust:") == 0;
    std::string body =
        std::string(trust ? "<HTML><HEAD><TITLE>SheepStation: connection not trusted</TITLE></HEAD><BODY>"
                            "<H1>This site could not be verified</H1>"
                            "<P>macOS did not trust the secure connection to <B>"
                          : "<HTML><HEAD><TITLE>SheepStation: site not reached</TITLE></HEAD><BODY>"
                            "<H1>This site could not be reached</H1>"
                            "<P>SheepStation could not open a secure connection to <B>") +
        html_escape(host) + "</B> (" + html_escape(reason) + ").</P>"
        "<P>No request was sent to the site.</P>"
        "</BODY></HTML>\r\n";
    return "HTTP/1.0 502 Bad Gateway\r\nContent-Type: text/html\r\nPragma: no-cache\r\n"
           "Cache-Control: no-store\r\nExpires: 0\r\nConnection: close\r\nContent-Length: " +
           std::to_string(body.size()) + "\r\n\r\n" + body;
}

// Peeks the first record (nothing is consumed), logs what the client offered,
// and returns the parse. hello_wants_bridge() then decides whether the bridge
// answers it or relays it untouched (#3719 scope: legacy clients only).
HelloInfo peek_client_hello(Conn &c)
{
    std::vector<unsigned char> b(16384 + 5);
    ssize_t have = 0;
    size_t need = 2;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
    while (true) {
        have = recv(c.fd, b.data(), b.size(), MSG_PEEK);
        if (have <= 0) break;
        need = hello_record_need(b.data(), size_t(have));
        if (need == 0 || size_t(have) >= need || need > b.size()) break;
        if (std::chrono::steady_clock::now() > deadline || c.is_cancelled()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const HelloInfo h = have > 0 ? parse_client_hello(b.data(), size_t(have)) : HelloInfo{};
    const char *scope = hello_wants_bridge(h) ? "bridge" : "relay";
    if (!h.parsed) {
        LOG("conn=%u client_hello unparsed have=%zd need=%zu scope=%s", c.id, have, need, scope);
        return h;
    }
    std::string list;
    for (unsigned id : h.suites) {
        std::string one;
        if (id & 0xff000000u) {
            char hex[12];
            snprintf(hex, sizeof hex, "v2:%06x", id & 0xffffffu);
            one = hex;
        } else {
            const char *n = suite_name(id);
            one = n ? n : hex_id(id);
        }
        list += (list.empty() ? "" : ",") + one;
    }
    LOG("conn=%u client_hello legacy_version=0x%04x sslv2_format=%d ciphers=%s session_id_len=%u "
        "sni=%d supported_max=0x%04x scope=%s",
        c.id, h.legacy_version, h.sslv2_format ? 1 : 0, log_safe(list, 400).c_str(), h.session_id_len,
        h.has_sni ? 1 : 0, h.max_supported, scope);
    return h;
}

// ---------------------------------------------------------------- workers

// Connections the bridge does not answer: non-TLS bytes on 443, silence, or
// a modern TLS client (why says which). Connects to the original destination
// and splices, so the guest sees exactly what slirp alone would have given it.
// Half-close is passed through: EOF from one side becomes shutdown(SHUT_WR)
// on the other, and the relay runs until both directions have finished, so a
// client that half-closes after its request still receives the reply.
void serve_plain_relay(Conn &c, const char *why, unsigned char first)
{
    const uint32_t faddr_host = ntohl(c.faddr);
    if ((faddr_host >> 24) == 127u || (faddr_host >> 24) == 0u ||
        (faddr_host & 0xffffff00u) == 0x0a000200u) {
        LOG("conn=%u outcome=plain-relay-refused why=%s dst=%s:%u", c.id, why,
            dotted(c.faddr).c_str(), unsigned(ntohs(c.fport)));
        return;
    }
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) { LOG("conn=%u outcome=plain-relay-failed why=%s detail=socket", c.id, why); return; }
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    fcntl(s, F_SETFD, FD_CLOEXEC);
    fcntl(s, F_SETFL, O_NONBLOCK);
    {
        std::lock_guard<std::mutex> g(c.m);
        if (c.cancelled) { close(s); return; }
        c.plain_fd = s;
    }
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = c.faddr;
    sa.sin_port = c.fport;
    bool ok = connect(s, reinterpret_cast<sockaddr *>(&sa), sizeof sa) == 0;
    if (!ok && errno == EINPROGRESS && wait_fd(s, POLLOUT, kUpstreamConnectMs)) {
        int err = 0;
        socklen_t len = sizeof err;
        ok = getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0;
    }
    size_t up = 0, down = 0;
    std::string end = "eof";
    if (ok) {
        char buf[65536];
        const int fds[2] = {c.fd, s};
        bool open_in[2] = {true, true}; // direction i (0: guest->site, 1: site->guest) still reading
        while ((open_in[0] || open_in[1]) && !c.is_cancelled()) {
            pollfd p[2] = {{open_in[0] ? fds[0] : -1, POLLIN, 0}, {open_in[1] ? fds[1] : -1, POLLIN, 0}};
            int r;
            do r = poll(p, 2, kStallMs); while (r < 0 && errno == EINTR);
            if (r <= 0) { end = "stall"; break; }
            bool failed = false;
            for (int i = 0; i < 2 && !failed; ++i) {
                if (!open_in[i] || !(p[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
                const int from = fds[i], to = fds[1 - i];
                const ssize_t n = recv(from, buf, sizeof buf, 0);
                if (n < 0 && (errno == EAGAIN || errno == EINTR)) continue;
                if (n < 0) { end = "error"; failed = true; break; }
                if (n == 0) {
                    open_in[i] = false;
                    shutdown(to, SHUT_WR);
                    continue;
                }
                if (!send_all(to, buf, size_t(n), kStallMs)) { end = "error"; failed = true; break; }
                (i == 0 ? up : down) += size_t(n);
            }
            if (failed) break;
        }
        if (c.is_cancelled()) end = "cancelled";
    }
    {
        std::lock_guard<std::mutex> g(c.m);
        c.plain_fd = -1;
    }
    close(s);
    LOG("conn=%u outcome=%s why=%s first_byte=0x%02x dst=%s:%u bytes_to_upstream=%zu bytes_to_guest=%zu end=%s",
        c.id, ok ? "plain-relay" : "plain-relay-failed", why, first, dotted(c.faddr).c_str(),
        unsigned(ntohs(c.fport)), up, down, ok ? end.c_str() : "connect");
}

void serve_tls(Core &core, Conn &c)
{
    // 1. Classify without consuming: 0x16 = TLS/SSL3 handshake record, high
    //    bit = SSLv2-format (compatibility) ClientHello; else not TLS.
    unsigned char first = 0;
    ssize_t peeked = -1;
    if (wait_fd(c.fd, POLLIN, kFirstByteMs)) {
        do peeked = recv(c.fd, &first, 1, MSG_PEEK); while (peeked < 0 && errno == EINTR);
    }
    if (c.is_cancelled()) return;
    // The guest closed before sending a byte: Navigator does this for every
    // pending connection when the user presses Stop (7 in run b1). There is
    // nothing to relay, so no connection to the site is opened.
    if (peeked == 0) {
        LOG("conn=%u outcome=closed-before-hello", c.id);
        return;
    }
    const bool got = peeked == 1;
    if (!got || (first != 0x16 && !(first & 0x80))) {
        serve_plain_relay(c, got ? "not-tls" : "silent", first);
        return;
    }
    const auto hs_t0 = std::chrono::steady_clock::now();
    if (!hello_wants_bridge(peek_client_hello(c))) {
        if (c.is_cancelled()) return;
        serve_plain_relay(c, "modern-tls", first);
        return;
    }

    // 2. A leaf for every name the guest recently resolved to this address
    //    (no SNI from these clients). With none (an IP-literal URL, or DNS
    //    cached before SheepSSL was on), the dotted address: the guest then
    //    warns, and the Host rule below still decides what is fetched.
    std::vector<std::string> names = c.names;
    if (names.empty()) names.push_back(dotted(c.faddr));
    double issue_ms = 0;
    std::shared_ptr<Cred> cred = leaf_for(core, names, issue_ms);
    LOG("conn=%u leaf_names=%zu issue_ms=%.2f", c.id, names.size(), issue_ms);
    if (!cred) {
        LOG("conn=%u outcome=leaf-failed detail=%s", c.id, core.pki->last_error().c_str());
        return;
    }

    gnutls_session_t s = nullptr;
    if (gnutls_init(&s, GNUTLS_SERVER | GNUTLS_NONBLOCK | GNUTLS_NO_TICKETS) < 0) return;
    gnutls_priority_set(s, core.prio);
    gnutls_credentials_set(s, GNUTLS_CRD_CERTIFICATE, cred->cred);
    gnutls_certificate_server_set_request(s, GNUTLS_CERT_IGNORE);
    gnutls_db_set_ptr(s, &core.sessions);
    gnutls_db_set_store_function(s, SessionDb::store);
    gnutls_db_set_retrieve_function(s, SessionDb::retrieve);
    gnutls_db_set_remove_function(s, SessionDb::remove);
    gnutls_handshake_set_timeout(s, 0); // governed by kHandshakeIdleMs below
    fcntl(c.fd, F_SETFL, O_NONBLOCK);
    gnutls_transport_set_int(s, c.fd);
    struct SessionGuard {
        gnutls_session_t s;
        ~SessionGuard() { gnutls_deinit(s); }
    } guard{s};

    int r;
    while ((r = gnutls_handshake(s)) < 0) {
        if ((r == GNUTLS_E_AGAIN || r == GNUTLS_E_INTERRUPTED) && wait_tls(s, c.fd, kHandshakeIdleMs) &&
            !c.is_cancelled())
            continue;
        if (r == GNUTLS_E_AGAIN) {
            LOG("conn=%u outcome=local-handshake-failed ssl_error=%s detail=idle %d s", c.id,
                c.is_cancelled() ? "cancelled" : "timeout", kHandshakeIdleMs / 1000);
        } else {
            if (gnutls_error_is_fatal(r)) gnutls_alert_send_appropriate(s, r);
            LOG("conn=%u outcome=local-handshake-failed ssl_error=%d detail=%s", c.id, r,
                gnutls_strerror(r));
        }
        return;
    }
    const std::string cipher = cipher_name(s);
    LOG("conn=%u local_handshake=ok version=%s cipher=%s resumed=%d handshake_ms=%.0f", c.id,
        version_name(s), cipher.c_str(), gnutls_session_is_resumed(s) ? 1 : 0,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - hs_t0).count());

    // 3. First request head. The Host header is the authoritative upstream
    //    identity: the host verifies THAT name, whatever the leaf said.
    RequestStream rs;
    std::vector<RequestStream::Item> items;
    std::string why;
    std::vector<char> buf(16384);
    auto has_head = [&]() {
        for (auto &it : items) if (it.is_head) return true;
        return false;
    };
    while (!has_head()) {
        const ssize_t n = tls_read(s, buf.data(), buf.size());
        if (n > 0) {
            if (!rs.feed(buf.data(), size_t(n), items, why)) break;
            continue;
        }
        if (n == GNUTLS_E_AGAIN && wait_fd(c.fd, POLLIN, kStallMs) && !c.is_cancelled()) continue;
        break;
    }
    if (!has_head()) {
        LOG("conn=%u outcome=no-request%s%s", c.id, why.empty() ? "" : " detail=", why.c_str());
        tls_bye(s, c.fd);
        return;
    }
    // Items before the first head can only be empty; the first item is a head.
    const std::string first_head = items.front().bytes;
    std::string guest_host;
    const HostField host_field = parse_host(first_head, guest_host);
    // Valid Host: that name. Invalid Host (NUL, control characters, '%', '@'
    // ...): the error page, never a DNS fallback. No Host header: a DNS name
    // only when it is the ONLY one for this address (a shared CDN address
    // must not pick one site for another).
    const std::string host = choose_upstream_host(first_head, c.names);
    bool in_leaf = false;
    for (auto &n : names) in_leaf |= (lower(n) == host);
    unsigned seq = 1;
    const bool full_urls = log_full_urls();
    LOG("conn=%u %s host=%s host_in_leaf=%d request_seq=%u%s", c.id,
        request_log_fields(first_head, full_urls).c_str(), host.empty() ? "-" : log_safe(host, 100).c_str(),
        in_leaf, seq,
        host_field == HostField::absent ? " host_from=dns" : host_field == HostField::invalid ? " host_field=invalid" : "");
    if (host.empty() || !upstream_host_allowed(host, g_test_anchors_loaded.load())) {
        const bool bad = !host.empty() || host_field == HostField::invalid;
        const std::string page = bad ? error_page(host.empty() ? "(invalid host name)" : host, "bad-host")
                                     : error_page("(no host name)", "no-host");
        tls_write_all(s, c.fd, page.data(), page.size(), kStallMs);
        LOG("conn=%u upstream=failed host=%s reason=%s connect_ms=0 policy=page upstream_bytes_to_guest=0",
            c.id, host.empty() ? "-" : log_safe(host, 100).c_str(), bad ? "bad-host" : "no-host");
        tls_bye(s, c.fd);
        return;
    }

    // 4. Upstream: Network.framework + macOS trust. Nothing is sent upstream
    //    and nothing from upstream reaches the guest unless this succeeds.
    std::unique_ptr<Upstream> upp;
    struct UpGuard {
        Conn &c;
        std::unique_ptr<Upstream> &up;
        ~UpGuard()
        {
            if (up) up->close();
            std::lock_guard<std::mutex> g(c.m);
            c.up = nullptr;
        }
    } up_guard{c, upp};
    const auto t0 = std::chrono::steady_clock::now();
    bool ok = false;
    unsigned attempts = 0;
    while (true) {
        ++attempts;
        std::unique_ptr<Upstream> fresh(new Upstream);
        {
            // Hand the Conn the new attempt before the old one is closed, so
            // cancel() never reaches a destroyed Upstream.
            std::lock_guard<std::mutex> g(c.m);
            if (c.cancelled) break;
            c.up = fresh.get();
            if (upp) upp->close();
            upp.swap(fresh);
        }
        ok = upp->connect(host, std::to_string(ntohs(c.fport)), kUpstreamConnectMs);
        if (ok || attempts >= kUpstreamAttempts) break;
        // Retries, with identical parameters (a fresh nw_parameters each
        // time), for a transport failure only. Cause (#3749): macOS 26+ offers
        // an X25519MLKEM768 key share, so its ClientHello is 1,530 bytes and
        // spans two TCP segments; badssl.com's server drops such hellos
        // (io:-9816) on 13 of 30 attempts, while a 186-320 byte hello always
        // succeeds, and OpenSSL shows the same split. example.com,
        // www.debian.org and www.apple.com accepted 30 of 30. Failures are
        // independent and fast (median ~0.5 s), so 3 attempts cut a request's
        // failure rate there from ~43% to ~8% and cost nothing elsewhere.
        // Nothing is sent upstream before ready, so a retry cannot repeat a
        // request. A trust failure, bad-host refusal, cancel/abort, or timeout
        // is never retried, and no retry lowers the protocol version (decided
        // 12-04: investigate, do not cap at TLS 1.2).
        const std::string e = upp->error();
        if (!should_retry_upstream_error(e)) break;
        LOG("conn=%u upstream=retry host=%s reason=%s", c.id, log_safe(host, 100).c_str(), e.c_str());
    }
    if (!upp) return; // cancelled before the first attempt
    Upstream &up = *upp;
    const double up_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (!ok) {
        LOG("conn=%u upstream=failed host=%s reason=%s connect_ms=%.0f policy=page upstream_bytes_to_guest=0",
            c.id, log_safe(host, 100).c_str(), up.error().c_str(), up_ms);
        const std::string page = error_page(host, up.error());
        tls_write_all(s, c.fd, page.data(), page.size(), kStallMs);
        tls_bye(s, c.fd);
        return;
    }
    LOG("conn=%u upstream=verified host=%s connect_ms=%.0f", c.id, log_safe(host, 100).c_str(), up_ms);

    // Every head after the first must name the same Host as the first; a
    // different one ends the connection before any of its bytes leave the
    // Mac, so the browser reconnects and that site gets its own verification.
    size_t to_up = 0, to_guest = 0;
    std::string end_reason;
    // #3756: Navigator 4.77 quits on stylesheets holding bytes 0x80-0x9F, so
    // text/css bodies are rewritten as pure-ASCII CSS escapes; #47: text/html
    // bodies are simplified for 2001 browsers when NS_SHEEPSSL_SIMPLIFY is on.
    // The stream follows every response's framing on this connection and
    // offers each body to its transforms; anything it cannot follow exactly
    // is relayed raw from then on (sheepssl_http.h, sheepssl_css.h and
    // sheepssl_simplify.h have the bounds). With no transform at all the
    // stream is bypassed: heads and bytes go through exactly as received.
    const bool css_on = css_escape_on(), html_on = html_simplify_on();
    // host/port are what the upstream connected to and verified (step 4);
    // they, not the guest's Host field, make each request's url (and so the
    // simplified page's "View original" link).
    ResponseStream stream(bridge_transforms(css_on, html_on), host, ntohs(c.fport), &g_hold_budget);
    const bool stream_on = css_on || html_on;
    // Each head goes upstream through here: the transforms may rewrite it (a
    // .css request, or every request while the simplifier is on, loses its
    // Accept-Encoding so bodies arrive rewritable; a "View original" mark is
    // removed and remembered), and the response stream learns the request
    // order and which ones were HEAD.
    auto send_head = [&](const std::string &head) -> bool {
        std::vector<std::string> events;
        const std::string sent = stream_on ? stream.request(head, &events) : head;
        for (auto &e : events) LOG("conn=%u %s", c.id, e.c_str());
        if (!up.send(sent)) {
            end_reason = "tx-failed";
            return false;
        }
        to_up += sent.size();
        return true;
    };
    auto forward = [&](const RequestStream::Item &it, bool is_first) -> bool {
        if (!it.is_head) {
            if (!up.send(it.bytes)) {
                end_reason = "tx-failed";
                return false;
            }
            to_up += it.bytes.size();
            return true;
        }
        if (!is_first) {
            ++seq;
            const std::string h = host_of(it.bytes);
            LOG("conn=%u %s host=%s host_in_leaf=%d request_seq=%u", c.id,
                request_log_fields(it.bytes, full_urls).c_str(), h.empty() ? "-" : log_safe(h, 100).c_str(),
                int(h == guest_host && in_leaf), seq);
            if (!request_host_allowed(guest_host, it.bytes)) {
                LOG("conn=%u outcome=host-changed first_host=%s request_host=%s request_seq=%u bytes_to_upstream=0",
                    c.id, log_safe(guest_host, 100).c_str(), h.empty() ? "-" : log_safe(h, 100).c_str(), seq);
                end_reason = "host-changed";
                return false;
            }
        }
        return send_head(it.bytes);
    };
    bool live = true;
    for (size_t i = 0; i < items.size() && live; ++i) live = forward(items[i], i == 0);

    // 5. Relay until either side closes or stalls.
    std::string status;
    while (live && !c.is_cancelled()) {
        pollfd p[2] = {{c.fd, POLLIN, 0}, {up.wake_fd(), POLLIN, 0}};
        const bool pending = gnutls_record_check_pending(s) > 0;
        if (!pending) {
            int pr;
            do pr = poll(p, 2, kStallMs); while (pr < 0 && errno == EINTR);
            if (pr <= 0) { end_reason = "stall"; break; }
        }
        if (pending || (p[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            const ssize_t n = tls_read(s, buf.data(), buf.size());
            if (n > 0) {
                std::vector<RequestStream::Item> more;
                if (!rs.feed(buf.data(), size_t(n), more, why)) {
                    LOG("conn=%u outcome=request-refused detail=%s", c.id, why.c_str());
                    end_reason = why;
                    break;
                }
                for (auto &it : more) if (!(live = forward(it, false))) break;
                if (!live) break;
            } else if (n != GNUTLS_E_AGAIN) {
                // 2001 browsers do not half-close; guest EOF ends the exchange,
                // and a cancelled page load stops costing bandwidth at once.
                break;
            }
        }
        if (p[1].revents & POLLIN) {
            std::string data;
            const bool more = up.drain(data);
            if (status.empty() && !data.empty()) status = data.substr(0, data.find("\r\n"));
            if (stream_on) {
                std::string out;
                std::vector<std::string> events;
                stream.feed(data.data(), data.size(), out, events);
                if (!more) stream.finish(out, events); // completes a close-delimited body
                for (auto &e : events) LOG("conn=%u %s", c.id, e.c_str());
                data.swap(out);
            }
            if (!data.empty()) {
                if (!tls_write_all(s, c.fd, data.data(), data.size(), kStallMs)) break;
                to_guest += data.size();
            }
            if (!more) break;
        }
    }
    if (c.is_cancelled() && end_reason.empty()) end_reason = "cancelled";
    LOG("conn=%u outcome=relayed status=\"%s\" bytes_to_upstream=%zu bytes_to_guest=%zu requests=%u%s%s",
        c.id, log_safe(status).c_str(), to_up, to_guest, seq, end_reason.empty() ? "" : " end=",
        end_reason.c_str());
    tls_bye(s, c.fd);
}

// The plain-HTTP CA route (http://10.0.2.2:4430/): one request, one reply.
void serve_ca(Core &core, Conn &c)
{
    std::string head;
    char b[4096];
    while (head.find("\r\n\r\n") == std::string::npos && head.size() < 8192) {
        if (!wait_fd(c.fd, POLLIN, 15000) || c.is_cancelled()) break;
        const ssize_t n = recv(c.fd, b, sizeof b, 0);
        if (n <= 0) break;
        head.append(b, size_t(n));
    }
    if (head.empty()) {
        LOG("conn=%u outcome=no-bytes route=ca", c.id);
        return;
    }
    std::string served;
    const std::string resp = ca_http_response(head, core.pki->ca_der(), served);
    // The User-Agent is logged only with NS_SHEEPSSL_LOG_URLS=1 (it
    // fingerprints the guest); the default line names the path only.
    if (log_full_urls())
        LOG("conn=%u plain_%s user_agent=\"%s\" served=%s bytes=%zu", c.id,
            request_log_fields(head, true).c_str(), log_safe(header_value(head, "user-agent")).c_str(),
            served.c_str(), resp.size());
    else
        LOG("conn=%u plain_%s served=%s bytes=%zu", c.id, request_log_fields(head, false).c_str(),
            served.c_str(), resp.size());
    send_all(c.fd, resp.data(), resp.size(), 15000);
}

void worker(std::shared_ptr<Core> core, std::shared_ptr<Conn> c)
{
    if (c->route == SHEEPSSL_ROUTE_CA) serve_ca(*core, *c);
    else serve_tls(*core, *c);
    {
        // Hold the Conn's lock so a concurrent cancel() never shuts down a
        // closed (and possibly reused) descriptor number.
        std::lock_guard<std::mutex> g(c->m);
        c->cancelled = true;
        close(c->fd);
        c->fd = -1;
    }
    std::lock_guard<std::mutex> g(core->m);
    core->live.erase(c);
    core->cv.notify_all();
}

// Cancels every live connection and waits up to wait_ms for their workers.
size_t close_all(Core &core, int wait_ms, double &waited_ms)
{
    const auto t0 = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lk(core.m);
    const size_t n = core.live.size();
    for (auto &c : core.live) c->cancel();
    core.cv.wait_for(lk, std::chrono::milliseconds(wait_ms), [&] { return core.live.empty(); });
    waited_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return n;
}

// mkdir -p, with the final component private to the user (the CA key lives
// there). An existing final directory is used only if it is a real directory
// (not a symlink), owned by this uid, with no group or other permission bits:
// otherwise another account could read the CA key or plant its own CA, which
// every guest browser that installed ours would then trust. why names the
// refusal for the witness line.
//
// Deliberate limit: only the final component is checked. Its parents are
// created 0755 if missing but never inspected, so a state directory under a
// parent another account can write (NS_SHEEPSSL_DIR=/tmp/x, say) could still
// be renamed away and replaced between runs. The default location is inside
// the user's own Library; NS_SHEEPSSL_DIR is a test and diagnostic knob and
// must name a directory whose parents the user alone controls.
bool make_state_dir(const std::string &dir, std::string &why)
{
    for (size_t pos = 1; pos <= dir.size(); ++pos) {
        if (pos != dir.size() && dir[pos] != '/') continue;
        const std::string part = dir.substr(0, pos);
        if (mkdir(part.c_str(), pos == dir.size() ? 0700 : 0755) != 0 && errno != EEXIST) {
            why = "mkdir";
            return false;
        }
    }
    struct stat st{};
    if (lstat(dir.c_str(), &st) != 0) { why = "lstat"; return false; }
    if (!S_ISDIR(st.st_mode)) { why = "not-a-directory"; return false; }
    if (st.st_uid != getuid()) { why = "not-owner"; return false; }
    if (st.st_mode & 077) { why = "mode-not-0700"; return false; }
    return true;
}

std::once_flag g_gnutls_once;
int g_gnutls_init_rc = 0;

} // namespace

void runtime_start(const SwitchDecision &d, const SimplifyDecision &simplify, const char *backend,
                   const std::string &state_dir)
{
    g_test_anchors_loaded.store(false);
    g_html_simplify.store(simplify.on);
    if (!d.on) {
        LOG_ALWAYS("%s", format_witness(d, backend).c_str());
        return;
    }
    auto fail = [&](const std::string &detail) {
        SwitchDecision off = d;
        off.on = false;
        off.reason = "init-failed";
        LOG_ALWAYS("%s detail=%s", format_witness(off, backend).c_str(), log_safe(detail).c_str());
    };
    std::call_once(g_gnutls_once, [] { g_gnutls_init_rc = gnutls_global_init(); });
    if (g_gnutls_init_rc < 0) return fail("gnutls_global_init");
    if (state_dir.empty()) return fail("no-state-dir");
    std::string dir_why;
    if (!make_state_dir(state_dir, dir_why)) return fail("state-dir:" + dir_why + ":" + state_dir);

    auto core = std::make_shared<Core>();
    core->state_dir = state_dir;
    PkiOptions opt;
    opt.state_dir = state_dir;
    core->pki = std::make_unique<Pki>(opt);
    // Two emulators starting together on one host must not each create a CA.
    const std::string lock_path = state_dir + "/.lock";
    const int lock_fd = open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lock_fd >= 0) flock(lock_fd, LOCK_EX);
    const auto t0 = std::chrono::steady_clock::now();
    const bool pki_ok = core->pki->load_or_create();
    const double pki_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    if (lock_fd >= 0) { flock(lock_fd, LOCK_UN); close(lock_fd); }
    if (!pki_ok) return fail("pki:" + core->pki->last_error());
    const char *err_pos = nullptr;
    if (gnutls_priority_init(&core->prio, kPriority, &err_pos) < 0) return fail("priority");
    LOG_ALWAYS("pki_ready ms=%.0f ca=%s tls=gnutls-%s", pki_ms, core->pki->ca_pem_path().c_str(),
               gnutls_check_version(nullptr));
    // TEST ONLY (#3757 qualification lane): extra trust anchors for
    // *.localhost upstream names. Any failure is refused and logged, and the
    // bridge then runs with NO anchors: it never fails open.
    if (const char *anchors = getenv("NS_SHEEPSSL_TEST_ANCHORS")) {
        if (*anchors) {
            std::string why, sha;
            std::string pem;
            if (FILE *f = fopen(anchors, "rb")) {
                char b[4096];
                size_t n;
                while ((n = fread(b, 1, sizeof b, f)) > 0 && pem.size() < (1u << 20)) pem.append(b, n);
                fclose(f);
                if (pem.empty()) why = "empty";
            } else {
                why = "unreadable";
            }
            std::vector<std::string> ders;
            if (why.empty()) ders = pem_certificates(pem, why);
            if (why.empty()) why = Upstream::set_test_anchors(ders, sha);
            if (why.empty()) {
                g_test_anchors_loaded.store(true);
                LOG_ALWAYS("%s", format_test_anchors_loaded(ders.size(), sha).c_str());
            } else {
                LOG_ALWAYS("%s", format_test_anchors_refused(why).c_str());
            }
        }
    }
    {
        std::lock_guard<std::mutex> g(g_core_mutex);
        g_core = core;
    }
    g_log_used = 0;
    g_log_capped = false;
    g_enabled = true;
    LOG_ALWAYS("%s", format_css_escape_witness(getenv("NS_SHEEPSSL_CSS_ESCAPE")).c_str());
    LOG_ALWAYS("%s", format_html_simplify_witness(simplify).c_str());
    LOG_ALWAYS("%s ca_url=http://10.0.2.2:%d%s max_conns=%zu handshake_idle_s=%d stall_s=%d",
               format_witness(d, backend).c_str(), SHEEPSSL_CA_PORT, SHEEPSSL_CA_PATH, kMaxConns,
               kHandshakeIdleMs / 1000, kStallMs / 1000);
}

void runtime_restart()
{
    auto core = core_ref();
    if (!core) return;
    double waited = 0;
    const size_t closed = close_all(*core, kStopWaitMs, waited);
    size_t forgotten;
    {
        std::lock_guard<std::mutex> g(g_dns_mutex);
        forgotten = g_dns.size();
        g_dns.clear();
    }
    core->sessions.clear();
    const unsigned gen = ++g_generation;
    g_log_used = 0;
    g_log_capped = false;
    size_t left;
    {
        std::lock_guard<std::mutex> g(core->m);
        left = core->live.size();
    }
    LOG_ALWAYS("restart generation=%u closed=%zu still_live=%zu waited_ms=%.0f dns_addresses_forgotten=%zu",
               gen, closed, left, waited, forgotten);
}

void runtime_stop()
{
    g_enabled = false;
    g_test_anchors_loaded.store(false);
    std::shared_ptr<Core> core;
    {
        std::lock_guard<std::mutex> g(g_core_mutex);
        core.swap(g_core);
    }
    if (!core) return;
    double waited = 0;
    const size_t closed = close_all(*core, kStopWaitMs, waited);
    size_t left;
    {
        std::lock_guard<std::mutex> g(core->m);
        left = core->live.size();
    }
    {
        std::lock_guard<std::mutex> g(g_dns_mutex);
        g_dns.clear();
    }
    LOG_ALWAYS("stop closed=%zu still_live=%zu waited_ms=%.0f", closed, left, waited);
}

} // namespace sheepssl

using namespace sheepssl;

extern "C" int sheepssl_route(uint32_t faddr, uint16_t fport, uint32_t special_addr,
                              unsigned alias_lastbyte)
{
    return sheepssl_route_decide(g_enabled.load(), faddr, fport, special_addr, alias_lastbyte);
}

extern "C" int sheepssl_attach(int route, uint32_t faddr, uint16_t fport)
{
    if (route == SHEEPSSL_ROUTE_NONE || !g_enabled.load()) return -1;
    auto core = core_ref();
    if (!core) return -1;
    size_t live;
    {
        std::lock_guard<std::mutex> g(core->m);
        live = core->live.size();
    }
    if (live >= kMaxConns) {
        LOG("attach refused reason=cap live=%zu dst=%s:%u (slirp connects directly)", live,
            dotted(faddr).c_str(), unsigned(ntohs(fport)));
        return -1;
    }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        LOG("attach refused reason=socketpair errno=%d", errno);
        return -1;
    }
    // SO_NOSIGPIPE on both ends: a peer that has gone turns a write into
    // EPIPE, never a process-wide signal, so the bridge changes no signal
    // disposition of the emulator's.
    const int one = 1;
    for (int fd : sv) {
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &kSocketBuf, sizeof kSocketBuf);
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &kSocketBuf, sizeof kSocketBuf);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    auto c = std::make_shared<Conn>();
    c->id = ++g_conn_seq;
    c->fd = sv[1];
    c->route = route;
    c->faddr = faddr;
    c->fport = fport;
    if (route == SHEEPSSL_ROUTE_TLS) {
        std::lock_guard<std::mutex> g(g_dns_mutex);
        c->names = g_dns.names_for(faddr);
    }
    std::string joined;
    for (auto &n : c->names) joined += (joined.empty() ? "" : ",") + n;
    {
        std::lock_guard<std::mutex> g(core->m);
        core->live.insert(c);
    }
    try {
        std::thread(worker, core, c).detach();
    } catch (...) {
        {
            std::lock_guard<std::mutex> g(core->m);
            core->live.erase(c);
        }
        close(sv[0]);
        close(sv[1]);
        LOG("attach refused reason=thread");
        return -1;
    }
    LOG("conn=%u attach route=%s dst=%s:%u names=%s live=%zu", c->id,
        route == SHEEPSSL_ROUTE_CA ? "ca" : "tls", dotted(faddr).c_str(), unsigned(ntohs(fport)),
        joined.empty() ? "-" : log_safe(joined).c_str(), live + 1);
    return sv[0];
}

extern "C" void sheepssl_dns_observe(const uint8_t *msg, size_t len)
{
    if (!g_enabled.load() || !msg) return;
    std::lock_guard<std::mutex> g(g_dns_mutex);
    g_dns.observe_reply(msg, len);
}

extern "C" uint32_t sheepssl_test_dns_addr(const char *qname, uint32_t addr_be)
{
    if (!g_enabled.load() || !g_test_anchors_loaded.load() || !qname) return addr_be;
    return test_loopback_remap_addr(true, qname, addr_be);
}
