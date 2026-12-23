// SheepSSL: modern upstream TLS through Network.framework with macOS
// system trust. Derived from the #3721 host client (navigator_host_tls.cpp on
// khawkins98/navigator-https-3719): same verify-block shape, same rule that no
// application byte is sent or published before the peer has been verified.
#pragma once
#include <cstddef>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace sheepssl {

struct UpstreamState;

class Upstream {
public:
    Upstream();
    ~Upstream();
    // Blocks until the connection is ready (trust verified) or failed.
    // On failure, error() names the reason, e.g. "trust:expired".
    bool connect(const std::string &host, const std::string &port, int timeout_ms);
    bool send(const std::string &bytes);
    // Readable end of a pipe that becomes readable when data or EOF arrive.
    int wake_fd() const;
    // Moves buffered upstream bytes into out. Returns false once EOF or an
    // error has been reached, possibly together with the last bytes in out:
    // write out first, then stop (RxBuffer::drain explains why).
    bool drain(std::string &out);
    std::string error() const;
    void close();
    // Thread-safe: fails a pending connect() at once ("io:aborted") and
    // cancels the connection. The emulator calls it from another thread on
    // guest Restart and quit, so no bridge thread waits out a 15 s connect.
    void abort();

    // Upstream bytes buffered before the receive loop pauses until drain()
    // empties them: a large download to a slow guest must not grow without
    // limit while the guest-side TLS writes wait on slirp.
    static constexpr size_t kHighWater = 256 * 1024;
    // Bounded in-flight TX window for nw_connection_send() backpressure.
    static constexpr size_t kTxHighWater = 4u << 20;
    static constexpr int kTxBackpressureTimeoutMs = 30000;

    // TEST ONLY (NS_SHEEPSSL_TEST_ANCHORS, #3757 lane): installs DER
    // certificates as the only trust anchors for upstream names in
    // test_anchor_scope() (*.localhost). Called once at runtime_start. Returns
    // "" with first_sha256_hex set, or a refusal reason, in which case no
    // anchor is installed and every name keeps plain system trust.
    static std::string set_test_anchors(const std::vector<std::string> &ders, std::string &first_sha256_hex);

private:
    std::shared_ptr<UpstreamState> st_;
};

} // namespace sheepssl
