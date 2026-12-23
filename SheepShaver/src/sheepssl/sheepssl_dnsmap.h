// SheepSSL: destination-IP -> hostname map learned from DNS replies.
//
// The 2001 browsers send no SNI, so when the guest opens TCP/443 to an address
// the only hint of the intended site is which names the guest recently
// resolved to that address. slirp relays every guest DNS reply (sorecvfrom()
// for CTL_DNS, and resolve_dns_request() for host_domain names), so it can
// feed each reply here before handing it to the guest.
//
// Bounded (#3725 step 2): the map lives for the whole emulator session and is
// fed by guest traffic, so it holds at most kMaxAddresses addresses and
// kMaxNamesPerAddress names each. The least recently refreshed entry goes
// first; losing one costs a name-mismatch warning, never a trust bypass.
#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace sheepssl {

class DnsMap {
public:
    using Clock = std::chrono::steady_clock;
    // Window a name stays eligible after its last reply. Deliberately not the
    // record TTL: classic resolvers and browsers cache past TTL, and a too-short
    // window only costs a name-mismatch warning, never a trust bypass (the host
    // re-verifies the Host header name upstream).
    explicit DnsMap(std::chrono::seconds window = std::chrono::seconds(1800)) : window_(window) {}
    // Parses one DNS response (UDP payload). Records the question name against
    // every A record in the answer section, following CNAME chains. Returns
    // the number of (ip, name) pairs recorded; malformed input records nothing.
    int observe_reply(const uint8_t *msg, size_t len, Clock::time_point now = Clock::now());
    // Names recently resolved to ipv4 (network byte order), most recent first.
    std::vector<std::string> names_for(uint32_t ipv4, Clock::time_point now = Clock::now()) const;
    std::vector<uint32_t> addresses() const;
    size_t size() const { return map_.size(); }
    void clear() { map_.clear(); }

    static constexpr size_t kMaxAddresses = 1024;
    static constexpr size_t kMaxNamesPerAddress = 16;

private:
    void record(uint32_t ip, const std::string &name, Clock::time_point now);
    std::chrono::seconds window_;
    std::map<uint32_t, std::map<std::string, Clock::time_point>> map_;
};

} // namespace sheepssl
