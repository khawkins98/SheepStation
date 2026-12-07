#include "sheepssl_dnsmap.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace sheepssl {
namespace {

// Reads a possibly-compressed name at off. Bounds every pointer jump so a
// hostile reply cannot loop or read outside the message.
bool read_name(const uint8_t *m, size_t len, size_t &off, std::string &out)
{
    out.clear();
    size_t pos = off;
    bool jumped = false;
    int hops = 0;
    while (true) {
        if (pos >= len) return false;
        uint8_t l = m[pos];
        if ((l & 0xc0) == 0xc0) {
            if (pos + 1 >= len || ++hops > 16) return false;
            size_t target = ((l & 0x3f) << 8) | m[pos + 1];
            if (!jumped) off = pos + 2;
            jumped = true;
            pos = target;
            continue;
        }
        if (l & 0xc0) return false;
        if (l == 0) {
            if (!jumped) off = pos + 1;
            break;
        }
        if (pos + 1 + l > len || out.size() + l > 253) return false;
        if (!out.empty()) out += '.';
        for (size_t i = 0; i < l; ++i) out += char(std::tolower(m[pos + 1 + i]));
        pos += 1 + l;
    }
    return true;
}

uint16_t u16(const uint8_t *p) { return uint16_t(p[0] << 8 | p[1]); }

// A name recorded here becomes part of a certificate: the leaf CN (inside the
// Navigator shell expression, where * | ( ) , are syntax), a SAN entry, and
// the leaf-cache key, which joins names with ','. Only LDH names (letters,
// digits, '-', '.') are recorded, so no reply can smuggle syntax or a NUL
// into any of them. read_name() has already lower-cased the name.
bool ldh_name(const std::string &n)
{
    if (n.empty()) return false;
    for (char c : n)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.')) return false;
    return true;
}

} // namespace

int DnsMap::observe_reply(const uint8_t *m, size_t len, Clock::time_point now)
{
    if (len < 12) return 0;
    const uint16_t flags = u16(m + 2);
    if (!(flags & 0x8000) || (flags & 0x000f) != 0) return 0; // not a NOERROR response
    const uint16_t qd = u16(m + 4), an = u16(m + 6);
    if (qd != 1) return 0;
    size_t off = 12;
    std::string qname;
    if (!read_name(m, len, off, qname) || off + 4 > len || !ldh_name(qname)) return 0;
    off += 4;
    // Collect the answer section, then resolve the CNAME chain from qname.
    std::map<std::string, std::string> cname;
    std::vector<std::pair<std::string, uint32_t>> a;
    for (unsigned i = 0; i < an; ++i) {
        std::string owner;
        if (!read_name(m, len, off, owner) || off + 10 > len) return 0;
        const uint16_t type = u16(m + off), cls = u16(m + off + 2), rdlen = u16(m + off + 8);
        off += 10;
        if (off + rdlen > len) return 0;
        if (cls == 1 && type == 5) {
            size_t r = off;
            std::string target;
            if (read_name(m, len, r, target)) cname[owner] = target;
        } else if (cls == 1 && type == 1 && rdlen == 4) {
            uint32_t ip;
            std::memcpy(&ip, m + off, 4);
            a.emplace_back(owner, ip);
        }
        off += rdlen;
    }
    std::vector<std::string> chain{qname};
    for (int i = 0; i < 16 && cname.count(chain.back()); ++i) chain.push_back(cname[chain.back()]);
    int recorded = 0;
    for (const auto &rec : a) {
        const std::string &owner = rec.first;
        const uint32_t ip = rec.second;
        if (std::find(chain.begin(), chain.end(), owner) == chain.end()) continue;
        // Only the question name: it is what the browser typed and will check.
        // CNAME targets (CDN edge names) never appear in the guest's URL.
        record(ip, qname, now);
        ++recorded;
    }
    return recorded;
}

void DnsMap::record(uint32_t ip, const std::string &name, Clock::time_point now)
{
    auto newest = [](const std::map<std::string, Clock::time_point> &names) {
        Clock::time_point t{};
        for (const auto &kv : names) t = std::max(t, kv.second);
        return t;
    };
    if (!map_.count(ip) && map_.size() >= kMaxAddresses) {
        // Evict the address whose newest name is oldest. Linear, but bounded
        // by kMaxAddresses and only on a miss when full.
        auto victim = map_.begin();
        for (auto it = map_.begin(); it != map_.end(); ++it)
            if (newest(it->second) < newest(victim->second)) victim = it;
        map_.erase(victim);
    }
    auto &names = map_[ip];
    names[name] = now;
    while (names.size() > kMaxNamesPerAddress) {
        auto oldest = names.begin();
        for (auto it = names.begin(); it != names.end(); ++it)
            if (it->second < oldest->second) oldest = it;
        names.erase(oldest);
    }
}

std::vector<std::string> DnsMap::names_for(uint32_t ip, Clock::time_point now) const
{
    std::vector<std::pair<Clock::time_point, std::string>> v;
    auto it = map_.find(ip);
    if (it != map_.end())
        for (const auto &kv : it->second)
            if (now - kv.second <= window_) v.emplace_back(kv.second, kv.first);
    std::sort(v.begin(), v.end(), [](auto &x, auto &y) { return x.first > y.first; });
    std::vector<std::string> out;
    for (auto &p : v) out.push_back(p.second);
    return out;
}

std::vector<uint32_t> DnsMap::addresses() const
{
    std::vector<uint32_t> out;
    for (const auto &kv : map_) out.push_back(kv.first);
    return out;
}

} // namespace sheepssl
