// SheepSSL: pure decisions with no TLS library and no I/O, so they build and
// run in the offline unit test (sheepssl_test.cpp) on any host, with or
// without --with-sheepssl. The runtime (sheepssl_bridge.cpp) and the slirp
// hooks call exactly these functions; they hold no state of their own.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sheepssl {

// The `sheepssl` pref and NS_SHEEPSSL are tri-state: on, off, or auto (the
// build's product default). The pref is a string so that "the user chose
// Off" and "nobody chose" stay distinct in saved prefs files: an unset pref
// is never written back, so flipping the product default later (#3757)
// cannot be blocked by Offs that were only ever defaults.
enum class Choice { unset, on, off, auto_, invalid };

// on: 1/on/true/yes; off: 0/off/false/no; auto: auto; nullptr or "": unset;
// anything else: invalid. Case-insensitive. true/false stay accepted because
// the spike and branch-era prefs wrote them.
Choice parse_choice(const char *v);

// Whether this emulator session runs the bridge, and why. One witness line in
// boot.log prints these fields (format_witness).
struct SwitchDecision {
    bool on = false;
    // on: "env" | "pref" | "default(auto)". off: "env-off" | "pref-off" |
    // "default-off(auto)" | "network-off" | "not-built" | "backend-not-slirp".
    std::string reason;
    // Which input decided on/off: "env" | "pref" | "default(auto)".
    std::string source = "default(auto)";
    // NS_SHEEPSSL (env_refused) or the pref (pref_refused) held a value that
    // is none of the accepted spellings; it is ignored as if unset.
    bool env_refused = false;
    bool pref_refused = false;
    bool requested = false; // resolved to on before the build/backend checks
};

// built: compiled --with-sheepssl. pref: the `sheepssl` string pref or
// nullptr. env: NS_SHEEPSSL or nullptr. product_default: what auto means in
// this build (SHEEPSSL_PRODUCT_DEFAULT_ON; false in builds without SheepSSL).
// network_on: Ethernet is in use at all. backend: EtherBackendName()
// ("slirp", "vde", "host", "off").
//
// Resolution order (unit-tested, with mutants): a valid NS_SHEEPSSL wins
// (auto there means the product default, ignoring the pref); else a valid
// pref (auto likewise); else the product default. Only then do the network,
// build and backend checks apply.
//
// Deliberate bound: only "slirp" can be on. The bridge works by replacing
// slirp's outbound connect(); VDE and host-call Ethernet never pass through
// it, so turning it "on" there would print a witness for nothing.
SwitchDecision decide_switch(bool built, const char *pref, const char *env, bool product_default,
                             bool network_on, const char *backend);

std::string format_witness(const SwitchDecision &d, const char *backend);

// Per-host state directory for the CA, the shared leaf key and the lock file.
// env_dir: NS_SHEEPSSL_DIR (tests and diagnostics; empty or nullptr means
// unset). home: the account's home from getpwuid(), NOT $HOME, because
// SheepStation launches each Mac with HOME set to that Mac's bundle, and the
// CA belongs to the host so that every Mac on it trusts one CA.
// Returns "" when neither is usable.
std::string state_dir_for(const char *env_dir, const char *home);

// The plain-HTTP CA route (http://10.0.2.2:4430/). head: the request head as
// received (at least the request line). served is set to "ca-der", "index",
// "not-found" or "bad-method". GET and HEAD only; HEAD omits the body.
std::string ca_http_response(const std::string &head, const std::string &ca_der,
                             std::string &served);

// Compute canonical browser fingerprints from a DER-encoded X.509 certificate:
// sha1_tbs = uppercase colon-separated SHA-1 of TBSCertificate (IE5 "Fingerprint"),
// md5_der  = uppercase colon-separated MD5 of full DER certificate (Navigator).
// Returns false cleanly without out-of-bounds reads on empty/truncated/malformed DER.
bool ca_fingerprints(const std::string &ca_der, std::string &sha1_tbs, std::string &md5_der);

// A request line (or other guest-supplied text) made safe for one log line:
// printable ASCII only, '"' and '\\' escaped, at most max bytes plus "...".
std::string log_safe(const std::string &s, size_t max = 200);

// ------------------------------------------------------------ ClientHello scope
//
// Which guest TLS connections the bridge answers itself. #3719 scopes SheepSSL
// to clients that cannot reach modern sites on their own: SSL 3.0, TLS 1.0 and
// TLS 1.1 without SNI. A guest program with its own modern TLS and trust store
// (Classilla, Crypto Ancienne tools) offers TLS 1.2+ or sends SNI, and worked
// through plain slirp before SheepSSL; answering it locally would hand it a
// leaf from a CA it never installed. Those hellos are relayed, unread, to the
// original address.
struct HelloInfo {
    bool parsed = false;      // a complete ClientHello was read from the first record
    bool sslv2_format = false;
    unsigned legacy_version = 0;
    unsigned max_supported = 0; // highest supported_versions entry (0: extension absent)
    bool has_sni = false;
    unsigned session_id_len = 0;
    std::vector<unsigned> suites; // v3 suite ids; SSLv2 specs as 0x01xxxxxx (kind<<16|id)
};

// data: the first bytes the client sent (peeked, not consumed). Only the first
// record is read: a 2001 browser's hello fits one record. A hello split across
// records, or malformed, is returned with parsed=false.
HelloInfo parse_client_hello(const unsigned char *data, size_t len);

// True only for hellos the bridge answers: parsed, and either SSLv2 format, or
// legacy_version below TLS 1.2 with no supported_versions entry at or above
// TLS 1.2 and no SNI. Everything else (including an unparsed hello) is relayed
// plainly, which is exactly what the guest got before SheepSSL existed.
bool hello_wants_bridge(const HelloInfo &h);

// Bytes of the first record needed before parse_client_hello can decide
// (header included), or 0 when the first bytes are not a TLS/SSLv2 record.
size_t hello_record_need(const unsigned char *data, size_t len);

// ------------------------------------------------------------ HTTP requests
//
// The security invariant of the bridge: the upstream identity is the Host the
// guest asked for, every request on a connection must name the same Host, and
// request bodies are delimited exactly, so a second head can never hide inside
// a body or a body be read as a head.

// Value of the first header called name (case-insensitive), trimmed; "" if absent.
std::string header_value(const std::string &head, const char *name);

// The one canonical form a host name must have before it is used for an
// upstream connection, SNI, the trust policy or the test-anchor scope: non-
// empty, lower-case letters, digits, '-' and '.' only (LDH), or a bracketed
// IP literal of hex digits, ':' and '.'. In particular no NUL: the upstream
// side hands names to C APIs as c_str(), so "www.bank.com\0x.localhost" would
// be checked as one name and connected as another (#3749 re-review).
bool host_name_ok(const std::string &host);

// Same syntactic check, plus target policy: reject localhost, .localhost
// (unless NS_SHEEPSSL_TEST_ANCHORS is loaded for test_anchor_scope),
// 127.0.0.0/8, 0.0.0.0/8, 10.0.2.0/24, and bracketed IP literals.
bool upstream_host_allowed(const std::string &host, bool test_anchors_loaded);

enum class HostField { absent, valid, invalid };

// The Host header of a request head: absent; valid, with host set to the
// lower-cased name without its port (an IPv6 literal keeps its brackets:
// "[2001:db8::1]:443" -> "[2001:db8::1]"); or invalid. Invalid means the name
// fails host_name_ok() after lower-casing (NUL, CR, any space inside, '%',
// '@', '_', ...), or the port is not all digits. Surrounding spaces and tabs
// are optional whitespace (RFC 7230 3.2.4) and are trimmed before the check.
HostField parse_host(const std::string &head, std::string &host);

// The valid Host of a head, or "" when it is absent or invalid.
std::string host_of(const std::string &head);

// The name the upstream connection verifies, from the FIRST request head.
// A valid Host always wins. An invalid Host gives "" (the error page): it never
// falls back to DNS. With no Host header at all, a DNS name is used only when
// exactly one name was resolved to the destination: on a shared CDN address
// several sites map to one IP, and guessing among them could send one site's
// cookies to another. "" means: answer with the error page.
std::string choose_upstream_host(const std::string &head, const std::vector<std::string> &dns_names);

// Splits the guest's byte stream into request heads and body bytes, so the
// Host of EVERY request on a kept-alive connection is checked. Bodies are
// delimited by Content-Length; a chunked body, a non-numeric, oversized or
// repeated Content-Length, or a head over 64 KiB ends the connection
// (why says which), because the parser could not find the next head.
class RequestStream {
public:
    struct Item { bool is_head; std::string bytes; };
    bool feed(const char *data, size_t len, std::vector<Item> &out, std::string &why);

private:
    std::string head_;
    unsigned long long body_left_ = 0;
};

// Content-Length of a head: true with value set when absent (0) or one plain
// decimal number <= kMaxContentLength; false for anything else ("-1", "1,1",
// "0x10", two Content-Length lines, 20 digits, > 2 GiB).
constexpr unsigned long long kMaxContentLength = 2ULL << 30;
constexpr unsigned long long kMaxRequestBodyBytes = 64ULL << 20;
bool parse_content_length(const std::string &head, unsigned long long &value);

// Per-request Host rule on a kept-alive connection: a later head is forwarded
// only when it names the first head's host. An invalid Host is never allowed.
bool request_host_allowed(const std::string &first_host, const std::string &head);

// The log fields for one request head (decided 2026-12-04). By default only
// the method, the site (Host, "-" if none) and the FIRST path segment:
// `request="GET example.com /account/..."`, with "/" for the root. No later
// segment, no query (not even its length or a hash) and no header: paths
// carry secrets too (/reset/<token>). With full (NS_SHEEPSSL_LOG_URLS=1) the
// whole request line, as the spike logged it; the caller adds the User-Agent.
std::string request_log_fields(const std::string &head, bool full);

// The logged form of a request target: "/" plus its first segment, then
// "/..." if anything more of the path followed. The query is dropped. A
// percent-encoded slash (%2F) ends the segment like '/', so a token cannot
// hide behind it. A first segment longer than kLogSegmentMax keeps only that
// many bytes, then "...". An absolute-form target (http://host/a/b) is reduced
// to its path first. ASCII "..." keeps the line printable.
std::string log_path_prefix(const std::string &target);

// Real first segments are short words ("account", "wp-content", "api-www",
// "global-elements" at 15); a longer one is far more likely an identifier or
// token, and 16 bytes keep the word while leaving most of any token out.
constexpr size_t kLogSegmentMax = 16;

// ------------------------------------------------------------ test trust anchors
//
// TEST ONLY (#3757 qualification lane, approved 2026-12-04).
// NS_SHEEPSSL_TEST_ANCHORS=<PEM file> lets a local fixture serving
// <name>.localhost be verified against a throwaway CA, so the lane's expired,
// wrong-name and positive arms run without the public internet. The anchors
// apply to ONE SecTrust evaluation at a time, with "anchors only" set, and only
// when the upstream name is in scope. No keychain or trust setting is ever
// touched. Every other name keeps plain macOS system trust, env or not.

// In scope: the name ends in the label "localhost" with at least one label
// before it ("a.localhost", "x.y.localhost"), compared case-insensitively,
// after removing ONE trailing dot, and the whole name passes host_name_ok()
// (so no NUL or other byte can make the checked name differ from the one the
// connection uses). Not "localhost" itself, not "xlocalhost", not
// "localhost.evil.com", not an empty label (".localhost", "a..localhost").
// What keeps a test anchor from vouching for a real site is this scoping plus
// "anchors only": a name outside *.localhost never sees the anchors, and a
// name inside it trusts nothing else. RFC 6761 asks resolvers to send
// .localhost to loopback, but that is advice, not something verified for the
// macOS resolver, so nothing here relies on it.
bool test_anchor_scope(const std::string &host);

// TEST ONLY (NS_SHEEPSSL_TEST_ANCHORS): Open Transport treats 127.0.0.1
// locally ("connection refused") without sending a SYN through slirp
// (observed on live-nav-on6 and ie5-on-2). Under active test anchors, remap
// 127.0.0.1 A-record answers for *.localhost names to 192.0.2.80 (RFC 5737
// TEST-NET-1, non-alias) so OT routes through slirp to the bridge while the
// host Upstream::connect() still resolves *.localhost to loopback.
constexpr uint32_t kTestLoopbackRemapHostOrder = 0xc0000250u;
uint32_t test_loopback_remap_addr(bool anchors_loaded, const std::string &qname, uint32_t addr_be);

// Splits a PEM file into DER certificates. Returns them, or an empty vector
// with why set: "empty", "no-certificate" (no BEGIN CERTIFICATE block),
// "unterminated" (BEGIN without END) or "bad-base64". Other PEM blocks (keys)
// are ignored. At most kMaxTestAnchors certificates ("too-many" beyond).
std::vector<std::string> pem_certificates(const std::string &pem, std::string &why);
constexpr size_t kMaxTestAnchors = 16;

// The witness lines (printed once at runtime_start, never budgeted).
std::string format_test_anchors_loaded(size_t count, const std::string &first_sha256_hex);
std::string format_test_anchors_refused(const std::string &reason);

// ------------------------------------------------------------ upstream receive

// Upstream bytes waiting for the relay. The Network.framework callback appends
// and marks EOF; the relay drains. Kept pure so the EOF rule is unit-tested
// (sheepssl_upstream.cpp holds one under its mutex).
struct RxBuffer {
    std::string rx;
    bool eof = false;
    bool paused = false;
    // One receive callback. Returns true when the receive loop should be
    // re-armed (no EOF, below high_water).
    bool on_receive(const char *data, size_t len, bool complete_or_error, size_t high_water);
    // Moves buffered bytes into out. live is false once EOF has been seen,
    // even if this call returned the last bytes: the final data and EOF often
    // arrive in ONE callback, and the wake pipe will not fire again, so a
    // caller that waited for a later "empty and EOF" drain hung until its
    // stall limit. The caller writes out first, then stops when !live.
    // resume is set when a paused receive loop must be re-armed.
    void drain(std::string &out, bool &live, bool &resume);
};

// Whether a failed Upstream::connect() attempt should be retried (#3775).
// Only transient transport errors ("io:...") retry; trust verdicts
// ("trust:..."), empty/non-"io:" errors, guest-driven cancel/abort,
// connect timeouts (already waited kUpstreamConnectMs), and "io:bad-host"
// (deterministic local refusal before nw_connection_create, e.g. IPv6
// literals that slirp IPv4 NAT cannot reach) must break on the first attempt.
bool should_retry_upstream_error(const std::string &error);

} // namespace sheepssl
