#include "sheepssl_upstream.h"
#include "sheepssl_policy.h"

#include <CommonCrypto/CommonDigest.h>
#include <Network/Network.h>
#include <Security/Security.h>
#include <algorithm>
#include <arpa/inet.h>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <fcntl.h>
#include <mutex>
#include <unistd.h>

namespace sheepssl {

// C++14 reference-taking std::min and duration constructors need definitions.
#if __cplusplus < 201703L
constexpr size_t Upstream::kTxHighWater;
constexpr int Upstream::kTxBackpressureTimeoutMs;
#endif

struct UpstreamState {
    std::mutex mutex;
    std::condition_variable cv;
    nw_connection_t conn = nullptr;
    enum { idle, ready, failed } phase = idle;
    bool closed = false;
    size_t tx_inflight_bytes = 0;
    std::string error;
    RxBuffer buf; // received bytes, EOF, and the kHighWater pause (unit-tested rule)
    int pipe_fd[2] = {-1, -1};
    void wake() { char c = 1; (void)!write(pipe_fd[1], &c, 1); }
    ~UpstreamState()
    {
        if (conn) nw_release(conn);
        if (pipe_fd[0] >= 0) ::close(pipe_fd[0]);
        if (pipe_fd[1] >= 0) ::close(pipe_fd[1]);
    }
};

namespace {

// TEST ONLY anchors (NS_SHEEPSSL_TEST_ANCHORS). Set once at runtime_start,
// read by verify blocks on the upstream queue; never freed while the process
// runs, so a block never sees a released array.
std::mutex g_anchor_mutex;
CFArrayRef g_test_anchors = nullptr;

// A retained anchor array for this upstream name, or nullptr: nullptr for
// every name outside test_anchor_scope() and whenever no anchors are loaded.
CFArrayRef test_anchors_for(const std::string &server_name)
{
    if (!test_anchor_scope(server_name)) return nullptr;
    std::lock_guard<std::mutex> g(g_anchor_mutex);
    if (g_test_anchors) CFRetain(g_test_anchors);
    return g_test_anchors;
}

bool has_test_anchors()
{
    std::lock_guard<std::mutex> g(g_anchor_mutex);
    return g_test_anchors != nullptr;
}

// Use the address selected by Network.framework, not a second DNS lookup.
// The test exception is for loopback only, never unspecified or slirp aliases.
bool remote_allowed(const sockaddr *addr, bool fixture)
{
    if (!addr) return false;
    in_addr v4{};
    if (addr->sa_family == AF_INET) {
        v4 = reinterpret_cast<const sockaddr_in *>(addr)->sin_addr;
    } else if (addr->sa_family == AF_INET6) {
        const auto &v6 = reinterpret_cast<const sockaddr_in6 *>(addr)->sin6_addr;
        if (IN6_IS_ADDR_UNSPECIFIED(&v6)) return false;
        if (IN6_IS_ADDR_LOOPBACK(&v6)) return fixture;
        if (!IN6_IS_ADDR_V4MAPPED(&v6) && !IN6_IS_ADDR_V4COMPAT(&v6)) return true;
        std::memcpy(&v4, v6.s6_addr + 12, sizeof(v4));
    } else {
        return false;
    }
    if (fixture && (ntohl(v4.s_addr) >> 24) == 127u) return true;
    char ip[INET_ADDRSTRLEN];
    return inet_ntop(AF_INET, &v4, ip, sizeof(ip)) && upstream_host_allowed(ip, false);
}

bool peer_allowed(nw_connection_t conn, bool fixture)
{
    nw_path_t path = nw_connection_copy_current_path(conn);
    if (!path) return false;
    nw_endpoint_t peer = nw_path_copy_effective_remote_endpoint(path);
    nw_release(path);
    if (!peer) return false;
    const bool allowed = remote_allowed(nw_endpoint_get_address(peer), fixture);
    nw_release(peer);
    return allowed;
}

dispatch_queue_t queue()
{
    static dispatch_queue_t q = dispatch_queue_create("org.sheepstation.sheepssl-upstream",
                                                      DISPATCH_QUEUE_SERIAL);
    return q;
}

std::string trust_reason(CFIndex code)
{
    switch (code) {
    case errSecCertificateExpired:
    case errSSLCertExpired: return "trust:expired";
    case errSecHostNameMismatch:
    case errSSLHostNameMismatch: return "trust:wrong-name";
    default: return "trust:rejected(" + std::to_string(long(code)) + ")";
    }
}

void receive(const std::shared_ptr<UpstreamState> &st)
{
    std::weak_ptr<UpstreamState> weak = st;
    nw_connection_receive(st->conn, 1, 65536,
        ^(dispatch_data_t content, nw_content_context_t, bool complete, nw_error_t error) {
            auto s = weak.lock();
            if (!s) return;
            bool again = false;
            {
                std::lock_guard<std::mutex> g(s->mutex);
                if (content) {
                    dispatch_data_apply(content, ^bool(dispatch_data_t, size_t, const void *buf, size_t len) {
                        s->buf.on_receive(static_cast<const char *>(buf), len, false, SIZE_MAX);
                        return true;
                    });
                }
                if (error && s->error.empty())
                    s->error = "io:" + std::to_string(nw_error_get_error_code(error));
                if (error) s->cv.notify_all();
                again = s->buf.on_receive(nullptr, 0, error || complete, Upstream::kHighWater);
            }
            s->wake();
            if (again) receive(s);
        });
}

} // namespace

Upstream::Upstream() : st_(std::make_shared<UpstreamState>())
{
    if (pipe(st_->pipe_fd) == 0) {
        for (int fd : st_->pipe_fd) {
            fcntl(fd, F_SETFL, O_NONBLOCK);
            fcntl(fd, F_SETFD, FD_CLOEXEC); // never inherited by a helper the emulator spawns
        }
    }
}

Upstream::~Upstream() { close(); }

int Upstream::wake_fd() const { return st_->pipe_fd[0]; }

std::string Upstream::error() const
{
    std::lock_guard<std::mutex> g(st_->mutex);
    return st_->error;
}

bool Upstream::connect(const std::string &host, const std::string &port, int timeout_ms)
{
    // One canonical name for everything below: the endpoint, SNI, the trust
    // policy and the test-anchor scope all use it, some through c_str(). A
    // name with a NUL or any non-LDH byte would make those disagree, so it is
    // refused before any of them sees it (#3749 re-review).
    if (!host_name_ok(host) || host[0] == '[') {
        std::lock_guard<std::mutex> g(st_->mutex);
        st_->error = "io:bad-host";
        st_->phase = UpstreamState::failed;
        return false;
    }
    if (!upstream_host_allowed(host, has_test_anchors())) {
        std::lock_guard<std::mutex> g(st_->mutex);
        st_->error = "io:bad-host";
        st_->phase = UpstreamState::failed;
        return false;
    }
    std::weak_ptr<UpstreamState> weak = st_;
    const std::string server_name = host;
    nw_parameters_t params = nw_parameters_create_secure_tcp(^(nw_protocol_options_t options) {
        sec_protocol_options_t tls = nw_tls_copy_sec_protocol_options(options);
        sec_protocol_options_set_tls_server_name(tls, server_name.c_str());
        sec_protocol_options_add_tls_application_protocol(tls, "http/1.1");        // The trust decision is macOS system trust with the hostname the guest
        // asked for. The legacy side never sees the real chain; this block is
        // the only certificate check that matters for the user's security.
        sec_protocol_options_set_verify_block(tls,
            ^(sec_protocol_metadata_t, sec_trust_t offered, sec_protocol_verify_complete_t complete) {
                SecTrustRef trust = sec_trust_copy_ref(offered);
                CFStringRef name = CFStringCreateWithCString(nullptr, server_name.c_str(), kCFStringEncodingASCII);
                SecPolicyRef policy = name ? SecPolicyCreateSSL(true, name) : nullptr;
                CFErrorRef err = nullptr;
                bool ok = trust && policy && SecTrustSetPolicies(trust, policy) == errSecSuccess;
                // TEST ONLY: a .localhost name with NS_SHEEPSSL_TEST_ANCHORS
                // loaded is verified against those anchors ONLY, on this one
                // SecTrust object; nothing persists and no other name is
                // affected. Failing to set them fails the verification.
                if (ok) {
                    if (CFArrayRef anchors = test_anchors_for(server_name)) {
                        ok = SecTrustSetAnchorCertificates(trust, anchors) == errSecSuccess &&
                             SecTrustSetAnchorCertificatesOnly(trust, true) == errSecSuccess;
                        CFRelease(anchors);
                    }
                }
                ok = ok && SecTrustEvaluateWithError(trust, &err);
                if (!ok) {
                    if (auto s = weak.lock()) {
                        std::lock_guard<std::mutex> g(s->mutex);
                        if (s->error.empty())
                            s->error = trust_reason(err ? CFErrorGetCode(err) : errSecNotTrusted);
                    }
                }
                if (err) CFRelease(err);
                if (policy) CFRelease(policy);
                if (name) CFRelease(name);
                if (trust) CFRelease(trust);
                complete(ok);
            }, queue());
        sec_release(tls);
    }, NW_PARAMETERS_DEFAULT_CONFIGURATION);
    // Exclude the host loopback route before dialing. The effective peer
    // check below also covers addresses routed over other interfaces, but
    // only after TLS establishment and before any application data.
    const bool fixture = test_anchor_scope(host) && has_test_anchors();
    if (!fixture) nw_parameters_prohibit_interface_type(params, nw_interface_type_loopback);
    nw_endpoint_t ep = nw_endpoint_create_host(host.c_str(), port.c_str());
    nw_connection_t conn = nw_connection_create(ep, params);
    nw_release(ep);
    nw_release(params);
    {
        // Published under the lock so abort() on another thread either sees
        // the connection (and cancels it) or ran first (and is seen here).
        std::lock_guard<std::mutex> g(st_->mutex);
        if (!conn) { st_->error = "io:create"; return false; }
        if (st_->phase == UpstreamState::failed) { // aborted already: never start it
            nw_release(conn);
            return false;
        }
        st_->conn = conn;
    }
    nw_connection_set_state_changed_handler(st_->conn, ^(nw_connection_state_t state, nw_error_t error) {
        auto s = weak.lock();
        if (!s) return;
        std::lock_guard<std::mutex> g(s->mutex);
        if (state == nw_connection_state_ready && s->phase == UpstreamState::idle) {
            if (peer_allowed(s->conn, fixture)) {
                s->phase = UpstreamState::ready;
            } else {
                s->error = "io:bad-host";
                s->phase = UpstreamState::failed;
                s->buf.eof = true;
                nw_connection_cancel(s->conn);
            }
        } else if (state == nw_connection_state_failed ||
                   (state == nw_connection_state_waiting && error)) {
            if (s->error.empty())
                s->error = "io:" + std::to_string(error ? nw_error_get_error_code(error) : -1);
            s->phase = UpstreamState::failed;
            s->buf.eof = true;
        } else if (state == nw_connection_state_cancelled) {
            s->buf.eof = true;
            s->closed = true;
            if (s->phase == UpstreamState::idle) {
                if (s->error.empty()) s->error = "io:cancelled";
                s->phase = UpstreamState::failed;
            }
        }
        s->cv.notify_all();
        s->wake();
    });
    nw_connection_set_queue(st_->conn, queue());
    nw_connection_start(st_->conn);

    std::unique_lock<std::mutex> lk(st_->mutex);
    const bool settled = st_->cv.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                                          [&] { return st_->phase != UpstreamState::idle; });
    if (!settled) { st_->error = "io:timeout"; lk.unlock(); close(); return false; }
    if (st_->phase != UpstreamState::ready) return false;
    lk.unlock();
    receive(st_);
    return true;
}

bool Upstream::send(const std::string &bytes)
{
    if (bytes.empty()) return true;
    size_t offset = 0;
    while (offset < bytes.size()) {
        const size_t chunk = std::min(bytes.size() - offset, kTxHighWater);
        nw_connection_t conn = nullptr;
        {
            std::unique_lock<std::mutex> lk(st_->mutex);
            // A completion can both release window space and report failure.
            // Check the error before reserving any of that space.
            const auto stopped = [&] {
                return st_->closed || st_->phase != UpstreamState::ready ||
                       !st_->error.empty() || !st_->conn;
            };
            const bool ready = st_->cv.wait_for(
                lk, std::chrono::milliseconds(kTxBackpressureTimeoutMs), [&] {
                    return stopped() ||
                           st_->tx_inflight_bytes + chunk <= kTxHighWater;
                });
            if (!ready || stopped()) {
                if (!ready && st_->error.empty())
                    st_->error = "io:tx-timeout";
                return false;
            }
            st_->tx_inflight_bytes += chunk;
            conn = st_->conn;
        }
        dispatch_data_t data = dispatch_data_create(bytes.data() + offset, chunk, queue(),
                                                    DISPATCH_DATA_DESTRUCTOR_DEFAULT);
        std::weak_ptr<UpstreamState> weak = st_;
        nw_connection_send(conn, data, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, false,
            ^(nw_error_t error) {
                auto s = weak.lock();
                if (!s) return;
                {
                    std::lock_guard<std::mutex> g(s->mutex);
                    if (s->tx_inflight_bytes >= chunk)
                        s->tx_inflight_bytes -= chunk;
                    else
                        s->tx_inflight_bytes = 0;
                    if (error) {
                        if (s->error.empty())
                            s->error = "io:" + std::to_string(nw_error_get_error_code(error));
                        s->phase = UpstreamState::failed;
                        s->buf.eof = true;
                        s->wake();
                    }
                }
                s->cv.notify_all();
            });
        dispatch_release(data);
        offset += chunk;
    }
    return true;
}

bool Upstream::drain(std::string &out)
{
    char buf[64];
    while (read(st_->pipe_fd[0], buf, sizeof buf) > 0) {}
    bool resume = false;
    bool live;
    {
        std::lock_guard<std::mutex> g(st_->mutex);
        st_->buf.drain(out, live, resume);
    }
    if (resume) receive(st_);
    return live;
}

void Upstream::abort()
{
    nw_connection_t conn = nullptr;
    {
        std::lock_guard<std::mutex> g(st_->mutex);
        if (st_->error.empty()) st_->error = "io:aborted";
        st_->closed = true;
        if (st_->phase == UpstreamState::idle) st_->phase = UpstreamState::failed;
        st_->buf.eof = true;
        conn = st_->conn;
        st_->cv.notify_all();
    }
    st_->wake();
    if (conn) nw_connection_cancel(conn);
}

std::string Upstream::set_test_anchors(const std::vector<std::string> &ders, std::string &first_sha256_hex)
{
    if (ders.empty()) return "no-certificate";
    CFMutableArrayRef arr = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
    if (!arr) return "alloc";
    for (const auto &der : ders) {
        CFDataRef data = CFDataCreate(nullptr, reinterpret_cast<const UInt8 *>(der.data()), CFIndex(der.size()));
        SecCertificateRef cert = data ? SecCertificateCreateWithData(nullptr, data) : nullptr;
        if (data) CFRelease(data);
        if (!cert) {
            CFRelease(arr);
            return "not-a-certificate";
        }
        CFArrayAppendValue(arr, cert);
        CFRelease(cert);
    }
    unsigned char md[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(ders[0].data(), CC_LONG(ders[0].size()), md);
    first_sha256_hex.clear();
    static const char hex[] = "0123456789abcdef";
    for (unsigned char b : md) {
        first_sha256_hex += hex[b >> 4];
        first_sha256_hex += hex[b & 15];
    }
    std::lock_guard<std::mutex> g(g_anchor_mutex);
    if (g_test_anchors) CFRelease(g_test_anchors); // only reached by a second runtime_start
    g_test_anchors = arr;
    return {};
}

void Upstream::close()
{
    nw_connection_t conn = nullptr;
    {
        std::lock_guard<std::mutex> g(st_->mutex);
        st_->closed = true;
        conn = st_->conn;
        st_->cv.notify_all();
    }
    if (conn) nw_connection_cancel(conn);
}

} // namespace sheepssl
