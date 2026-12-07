// SheepSSL CSS escape workaround (#3756). See sheepssl_css.h for the bounds.
#include "sheepssl_css.h"
#include "sheepssl_policy.h"

#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace sheepssl {
namespace {

std::string lower_c(std::string s)
{
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s)
{
    const size_t a = s.find_first_not_of(" \t\r\n\f");
    if (a == std::string::npos) return {};
    const size_t b = s.find_last_not_of(" \t\r\n\f");
    return s.substr(a, b - a + 1);
}

// Every header line of a head, after the start line, without its line ending.
std::vector<std::string> header_lines(const std::string &head)
{
    std::vector<std::string> out;
    size_t pos = head.find('\n');
    pos = pos == std::string::npos ? head.size() : pos + 1;
    while (pos < head.size()) {
        size_t eol = head.find('\n', pos);
        if (eol == std::string::npos) eol = head.size();
        std::string line = head.substr(pos, eol - pos);
        pos = eol + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) out.push_back(line);
    }
    return out;
}

std::string field_name(const std::string &line)
{
    const size_t colon = line.find(':');
    return colon == std::string::npos ? std::string() : lower_c(trim(line.substr(0, colon)));
}

std::vector<std::string> values_of(const std::string &head, const char *name)
{
    std::vector<std::string> v;
    for (auto &line : header_lines(head))
        if (field_name(line) == name) v.push_back(trim(line.substr(line.find(':') + 1)));
    return v;
}

bool is_css_ws(unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// WHATWG windows-1252 for 0x80-0x9F (0xA0-0xFF map to the same code point).
const uint16_t kCp1252[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

struct Cp {
    uint32_t cp;
    size_t next; // index of the first byte not consumed
    bool invalid;
};

// One step of the WHATWG UTF-8 decoder (Encoding Standard 4.1.1 "UTF-8
// decoder"): an invalid sequence yields U+FFFD and consumes its maximal
// subpart only, so the offending byte is read again as the next sequence.
Cp next_utf8(const std::string &s, size_t i)
{
    const unsigned char b = static_cast<unsigned char>(s[i]);
    if (b < 0x80) return {b, i + 1, false};
    int need;
    uint32_t cp;
    unsigned lo = 0x80, hi = 0xBF;
    if (b >= 0xC2 && b <= 0xDF) { need = 1; cp = b & 0x1F; }
    else if (b >= 0xE0 && b <= 0xEF) {
        need = 2; cp = b & 0x0F;
        if (b == 0xE0) lo = 0xA0; // no overlong forms
        if (b == 0xED) hi = 0x9F; // no surrogates
    } else if (b >= 0xF0 && b <= 0xF4) {
        need = 3; cp = b & 0x07;
        if (b == 0xF0) lo = 0x90;
        if (b == 0xF4) hi = 0x8F; // nothing above U+10FFFF
    } else {
        return {0xFFFD, i + 1, true};
    }
    size_t j = i + 1;
    for (int k = 0; k < need; ++k, ++j) {
        if (j >= s.size()) return {0xFFFD, j, true};
        const unsigned char c = static_cast<unsigned char>(s[j]);
        if (c < lo || c > hi) return {0xFFFD, j, true};
        lo = 0x80;
        hi = 0xBF;
        cp = (cp << 6) | (c & 0x3F);
    }
    return {cp, j, false};
}

// The charset parameter of a Content-Type value, unquoted; "" if none.
std::string charset_param(const std::string &ct)
{
    size_t pos = ct.find(';');
    while (pos != std::string::npos) {
        const size_t next = ct.find(';', pos + 1);
        const std::string p = ct.substr(pos + 1, next == std::string::npos ? std::string::npos : next - pos - 1);
        const size_t eq = p.find('=');
        if (eq != std::string::npos && lower_c(trim(p.substr(0, eq))) == "charset") {
            std::string v = trim(p.substr(eq + 1));
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') v = v.substr(1, v.size() - 2);
            return v;
        }
        pos = next;
    }
    return {};
}

std::string media_type(const std::string &ct) { return lower_c(trim(ct.substr(0, ct.find(';')))); }

std::string fmt(const char *f, ...) __attribute__((format(printf, 1, 2)));
std::string fmt(const char *f, ...)
{
    char b[256];
    va_list ap;
    va_start(ap, f);
    vsnprintf(b, sizeof b, f, ap);
    va_end(ap);
    return b;
}

} // namespace

bool css_escape_enabled(const char *env)
{
    if (!env) return true;
    const Choice c = parse_choice(env);
    return c != Choice::off;
}

std::string format_css_escape_witness(const char *env)
{
    const bool set = env && *env;
    return std::string("css_escape=") + (css_escape_enabled(env) ? "on" : "off") +
           (set ? " source=env" : " source=default");
}

CssCharset css_charset_from_label(const std::string &label)
{
    const std::string l = lower_c(trim(label));
    static const char *const kUtf8[] = {"utf-8", "utf8", "unicode-1-1-utf-8", "unicode11utf8",
                                        "unicode20utf8", "x-unicode20utf8"};
    static const char *const k1252[] = {"windows-1252", "ansi_x3.4-1968", "ascii", "cp1252", "cp819",
                                        "csisolatin1", "ibm819", "iso-8859-1", "iso-ir-100", "iso8859-1",
                                        "iso88591", "iso_8859-1", "iso_8859-1:1987", "l1", "latin1",
                                        "us-ascii", "x-cp1252"};
    for (const char *k : kUtf8)
        if (l == k) return CssCharset::utf8;
    for (const char *k : k1252)
        if (l == k) return CssCharset::windows1252;
    return CssCharset::unsupported;
}

CssDecode css_decode_choice(const std::string &content_type, const std::string &body)
{
    CssDecode d;
    // 1. BOM (Encoding Standard "decode": the BOM overrides everything).
    if (body.size() >= 3 && body.compare(0, 3, "\xEF\xBB\xBF") == 0) {
        d.charset = CssCharset::utf8;
        d.declared = d.bom = true;
        return d;
    }
    if (body.size() >= 2 && (body.compare(0, 2, "\xFE\xFF") == 0 || body.compare(0, 2, "\xFF\xFE") == 0)) {
        d.charset = CssCharset::unsupported;
        d.why = "utf-16-bom";
        return d;
    }
    // 2. The protocol's charset.
    const std::string cs = charset_param(content_type);
    if (!cs.empty()) {
        d.charset = css_charset_from_label(cs);
        d.declared = true;
        if (d.charset == CssCharset::unsupported) d.why = "content-type-charset";
        return d;
    }
    // 3. @charset, only in its exact byte form at the very start (CSS Syntax 3.2).
    static const char kAt[] = "@charset \"";
    if (body.compare(0, sizeof kAt - 1, kAt) == 0) {
        const size_t q = body.find('"', sizeof kAt - 1);
        if (q != std::string::npos && q < 1024 && q + 1 < body.size() && body[q + 1] == ';') {
            const std::string label = lower_c(trim(body.substr(sizeof kAt - 1, q - (sizeof kAt - 1))));
            d.declared = true;
            // "If the return value was utf-16be or utf-16le, return utf-8."
            d.charset = (label == "utf-16be" || label == "utf-16le" || label == "utf-16") ? CssCharset::utf8
                                                                                           : css_charset_from_label(label);
            if (d.charset == CssCharset::unsupported) d.why = "at-charset";
            return d;
        }
    }
    // 4. The referring document's encoding is unknown to the bridge; 5. UTF-8.
    d.charset = CssCharset::utf8;
    d.declared = false;
    return d;
}

bool css_escape_body(const std::string &body, const std::string &content_type, std::string &out,
                     CssEscapeStats &stats, std::string &why)
{
    stats = CssEscapeStats();
    why.clear();
    out.clear();
    const CssDecode d = css_decode_choice(content_type, body);
    if (d.charset == CssCharset::unsupported) {
        why = "charset";
        return false;
    }
    size_t i = d.bom ? 3 : 0;
    bool high = false;
    for (size_t k = i; k < body.size() && !high; ++k) high = static_cast<unsigned char>(body[k]) >= 0x80;
    if (!high && !d.bom) return false; // already pure ASCII: relayed byte-for-byte
    out.reserve(body.size() + 64);
    bool pending_bs = false; // the previous byte was a backslash that starts an escape
    while (i < body.size()) {
        const unsigned char b = static_cast<unsigned char>(body[i]);
        if (b < 0x80) {
            if (pending_bs) {
                out += '\\';
                out += char(b); // the escaped character, whatever it is (`\\` is one pair)
                pending_bs = false;
            } else if (b == '\\') {
                pending_bs = true;
            } else {
                out += char(b);
            }
            ++i;
            continue;
        }
        uint32_t cp;
        size_t next;
        if (d.charset == CssCharset::utf8) {
            const Cp c = next_utf8(body, i);
            if (c.invalid && !d.declared) {
                why = "undeclared-not-utf8";
                out.clear();
                return false;
            }
            cp = c.cp;
            next = c.next;
            if (c.invalid) ++stats.replaced;
            else ++stats.escaped;
        } else {
            cp = b >= 0xA0 ? b : kCp1252[b - 0x80];
            next = i + 1;
            ++stats.escaped;
        }
        // A pending backslash escaped this code point (`\é` is é): the escape
        // below replaces both, so the backslash is dropped, not doubled.
        pending_bs = false;
        char esc[16];
        snprintf(esc, sizeof esc, "\\%06X", unsigned(cp));
        out += esc;
        // 4.3.7 consumes one whitespace after the hex digits; give it one.
        if (next < body.size() && is_css_ws(static_cast<unsigned char>(body[next]))) out += ' ';
        i = next;
        if (out.size() > kCssOutMax) {
            why = "output-too-large";
            out.clear();
            return false;
        }
    }
    if (pending_bs) out += '\\';
    return true;
}

std::string css_request_head(const std::string &head, bool &stripped)
{
    stripped = false;
    const size_t eol = head.find('\n');
    const std::string line = head.substr(0, eol);
    const size_t sp1 = line.find(' ');
    if (sp1 == std::string::npos) return head;
    const size_t sp2 = line.find(' ', sp1 + 1);
    std::string target = line.substr(sp1 + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp1 - 1);
    // Absolute form (http://host/path): keep only the path.
    const size_t scheme = target.find("://");
    if (scheme != std::string::npos) {
        const size_t slash = target.find('/', scheme + 3);
        target = slash == std::string::npos ? "/" : target.substr(slash);
    }
    std::string path = lower_c(target.substr(0, target.find_first_of("?#")));
    if (path.size() < 4 || path.compare(path.size() - 4, 4, ".css") != 0) return head;
    if (eol == std::string::npos) return head;
    std::string out = head.substr(0, eol + 1);
    size_t pos = eol + 1;
    while (pos < head.size()) {
        size_t e = head.find('\n', pos);
        e = e == std::string::npos ? head.size() : e + 1;
        const std::string l = head.substr(pos, e - pos);
        pos = e;
        if (field_name(l) == "accept-encoding") {
            stripped = true;
            continue;
        }
        out += l;
    }
    return out;
}

// ------------------------------------------------------------ response stream

void CssResponseStream::on_request(const std::string &head)
{
    const std::string method = head.substr(0, head.find(' '));
    pending_.push_back(method == "HEAD");
    // More unanswered requests than any 2001 browser pipelines: the matching of
    // responses to requests can no longer be trusted, so stop interpreting.
    if (pending_.size() > kPendingMax) lost_ = true;
}

void CssResponseStream::give_up(std::string &out)
{
    if (css_) {
        out += held_head_;
        out += raw_;
    }
    out += head_;
    head_.clear();
    held_head_.clear();
    raw_.clear();
    body_.clear();
    css_ = false;
    state_ = State::passthrough;
}

void CssResponseStream::raw_bytes(const char *d, size_t n, std::string &out)
{
    if (css_) raw_.append(d, n);
    else out.append(d, n);
}

void CssResponseStream::abandon_css(std::string &out, std::vector<std::string> &events, const char *reason)
{
    if (!css_) return;
    events.push_back(fmt("css_escape=skipped reason=%s framing=%s", reason, framing_.c_str()));
    out += held_head_;
    out += raw_;
    held_head_.clear();
    raw_.clear();
    body_.clear();
    css_ = false;
}

void CssResponseStream::start_response(std::string &out, std::vector<std::string> &events)
{
    // Status line: "HTTP/1.x SSS ...".
    const bool shape = head_.size() >= 12 && head_.compare(0, 7, "HTTP/1.") == 0 && head_[8] == ' ' &&
                       std::isdigit(static_cast<unsigned char>(head_[9])) &&
                       std::isdigit(static_cast<unsigned char>(head_[10])) &&
                       std::isdigit(static_cast<unsigned char>(head_[11]));
    if (!shape) return give_up(out);
    const int status = (head_[9] - '0') * 100 + (head_[10] - '0') * 10 + (head_[11] - '0');
    if (status >= 100 && status < 200) {
        // 101 hands the connection to another protocol; other 1xx are interim
        // and the final response to the same request follows.
        out += head_;
        head_.clear();
        if (status == 101) state_ = State::passthrough;
        return;
    }
    if (pending_.empty()) return give_up(out); // a response nobody asked for
    const bool was_head = pending_.front();
    pending_.pop_front();

    const std::vector<std::string> te = values_of(head_, "transfer-encoding");
    const bool has_cl = !values_of(head_, "content-length").empty();
    const bool no_body = was_head || status == 204 || status == 304;
    if (no_body) {
        out += head_;
        head_.clear();
        return;
    }
    left_ = 0;
    if (!te.empty()) {
        // RFC 7230 3.3.3: both is a smuggling shape; and only a final
        // "chunked" coding has framing this parser can follow.
        if (has_cl) return give_up(out);
        const std::string last = lower_c(te.back());
        const size_t comma = last.rfind(',');
        if (trim(comma == std::string::npos ? last : last.substr(comma + 1)) != "chunked") return give_up(out);
        framing_ = "chunked";
    } else if (has_cl) {
        if (!parse_content_length(head_, left_)) return give_up(out);
        framing_ = "length";
    } else {
        framing_ = "close";
    }

    // Is this a sheet the rewrite may touch?
    css_ = false;
    const std::vector<std::string> ct = values_of(head_, "content-type");
    if (status == 200 && ct.size() == 1 && media_type(ct.front()) == "text/css") {
        const char *skip = nullptr;
        bool folded = false;
        for (size_t p = head_.find('\n'); p != std::string::npos && p + 1 < head_.size(); p = head_.find('\n', p + 1))
            folded |= head_[p + 1] == ' ' || head_[p + 1] == '\t';
        bool coded = false;
        for (auto &v : values_of(head_, "content-encoding")) coded |= lower_c(v) != "identity";
        if (folded) skip = "header-form";
        else if (coded) skip = "compressed";
        else if (te.size() > 1 || (!te.empty() && lower_c(te.front()) != "chunked")) skip = "transfer-coding";
        else if (!values_of(head_, "content-range").empty()) skip = "range";
        else if (framing_ == "length" && left_ > kCssBodyMax) skip = "too-large";
        if (skip) {
            events.push_back(fmt("css_escape=skipped reason=%s framing=%s", skip, framing_.c_str()));
        } else {
            css_ = true;
            content_type_ = ct.front();
            held_head_ = head_;
        }
    }
    if (!css_) out += head_;
    head_.clear();
    if (framing_ == "chunked") state_ = State::chunk_size;
    else if (framing_ == "close") state_ = State::body_close;
    else if (left_ == 0) end_response(out, events);
    else state_ = State::body_length;
}

void CssResponseStream::end_response(std::string &out, std::vector<std::string> &events)
{
    if (css_) {
        const std::string &b = framing_ == "chunked" ? body_ : raw_;
        std::string esc, why;
        CssEscapeStats st;
        if (css_escape_body(b, content_type_, esc, st, why)) {
            // The head as received, minus every framing field, plus the new
            // length. Header lines are kept in order (no obs-fold: checked).
            std::string h = held_head_.substr(0, held_head_.find('\n'));
            if (!h.empty() && h.back() == '\r') h.pop_back();
            h += "\r\n";
            for (auto &line : header_lines(held_head_)) {
                const std::string n = field_name(line);
                if (n == "content-length" || n == "transfer-encoding" || n == "trailer") continue;
                h += line + "\r\n";
            }
            h += "Content-Length: " + std::to_string(esc.size()) + "\r\n\r\n";
            out += h;
            out += esc;
            events.push_back(fmt("css_escape=rewritten framing=%s bytes_in=%zu bytes_out=%zu escaped=%zu replaced=%zu",
                                 framing_.c_str(), b.size(), esc.size(), st.escaped, st.replaced));
        } else {
            out += held_head_;
            out += raw_;
            if (!why.empty())
                events.push_back(fmt("css_escape=skipped reason=%s framing=%s bytes=%zu", why.c_str(),
                                     framing_.c_str(), b.size()));
        }
        held_head_.clear();
        raw_.clear();
        body_.clear();
        css_ = false;
    }
    state_ = State::head;
    left_ = 0;
    line_.clear();
}

void CssResponseStream::feed(const char *d, size_t len, std::string &out, std::vector<std::string> &events)
{
    if (lost_ && state_ != State::passthrough) give_up(out);
    size_t i = 0;
    while (i < len) {
        switch (state_) {
        case State::passthrough:
            out.append(d + i, len - i);
            return;
        case State::head: {
            const char c = d[i++];
            if (head_.empty() && (c == '\r' || c == '\n')) { // stray CRLF between messages
                out += c;
                break;
            }
            head_ += c;
            static const char kHttp[] = "HTTP/";
            const size_t n = head_.size() < 5 ? head_.size() : 5;
            if (head_.compare(0, n, kHttp, n) != 0 || head_.size() > kHeadMax) {
                give_up(out); // not an HTTP/1.x response (or an absurd head): relay raw
                break;
            }
            const size_t h = head_.size();
            if ((h >= 4 && head_.compare(h - 4, 4, "\r\n\r\n") == 0) || (h >= 2 && head_.compare(h - 2, 2, "\n\n") == 0))
                start_response(out, events);
            break;
        }
        case State::body_length: {
            const size_t take = size_t(left_ < len - i ? left_ : len - i);
            raw_bytes(d + i, take, out);
            left_ -= take;
            i += take;
            if (css_ && raw_.size() > kCssBodyMax) abandon_css(out, events, "too-large");
            if (left_ == 0) end_response(out, events);
            break;
        }
        case State::body_close:
            raw_bytes(d + i, len - i, out);
            i = len;
            if (css_ && raw_.size() > kCssBodyMax) abandon_css(out, events, "too-large");
            break;
        case State::chunk_size:
        case State::chunk_crlf:
        case State::chunk_trailer: {
            const char c = d[i++];
            raw_bytes(&c, 1, out);
            line_ += c;
            if (line_.size() > kLineMax) { give_up(out); break; }
            if (c != '\n') break;
            std::string l = line_;
            line_.clear();
            if (l.size() >= 2 && l[l.size() - 2] == '\r') l.erase(l.size() - 2);
            else l.erase(l.size() - 1);
            if (state_ == State::chunk_crlf) {
                if (!l.empty()) { give_up(out); break; }
                state_ = State::chunk_size;
            } else if (state_ == State::chunk_trailer) {
                if (l.empty()) end_response(out, events); // else one trailer field, dropped on rewrite
            } else {
                // chunk-size [ chunk-ext ]: hex digits, then optional ";..." or whitespace.
                const std::string hex = trim(l.substr(0, l.find(';')));
                if (hex.empty() || hex.size() > 12) { give_up(out); break; }
                unsigned long long v = 0;
                bool ok = true;
                for (char h : hex) {
                    const int x = std::isdigit(static_cast<unsigned char>(h)) ? h - '0'
                                  : (h >= 'a' && h <= 'f') ? h - 'a' + 10
                                  : (h >= 'A' && h <= 'F') ? h - 'A' + 10 : -1;
                    if (x < 0) { ok = false; break; }
                    v = v * 16 + unsigned(x);
                }
                if (!ok) { give_up(out); break; }
                left_ = v;
                state_ = v == 0 ? State::chunk_trailer : State::chunk_data;
            }
            break;
        }
        case State::chunk_data: {
            const size_t take = size_t(left_ < len - i ? left_ : len - i);
            raw_bytes(d + i, take, out);
            if (css_) body_.append(d + i, take);
            left_ -= take;
            i += take;
            // Chunk framing adds bytes to raw_: tiny chunks with long
            // extensions must not let it grow unbounded either.
            if (css_ && (body_.size() > kCssBodyMax || raw_.size() > 2 * kCssBodyMax))
                abandon_css(out, events, "too-large");
            if (left_ == 0) state_ = State::chunk_crlf;
            break;
        }
        }
    }
}

void CssResponseStream::finish(std::string &out, std::vector<std::string> &events)
{
    if (state_ == State::body_close) {
        end_response(out, events); // EOF is this body's end
        return;
    }
    // EOF inside a length or chunked body, or a partial head: whatever was
    // held goes out exactly as received.
    abandon_css(out, events, "incomplete");
    out += head_;
    head_.clear();
    state_ = State::passthrough;
}

} // namespace sheepssl
