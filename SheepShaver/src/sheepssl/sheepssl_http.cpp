// SheepSSL HTTP/1.x response framing (#47). See sheepssl_http.h for the bounds.
#include "sheepssl_http.h"
#include "sheepssl_policy.h"

#include <cctype>
#include <cstdarg>
#include <cstdio>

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

bool is_framing_field(const std::string &n)
{
    return n == "content-length" || n == "transfer-encoding" || n == "trailer";
}

// The lower-cased, trimmed form a transform-supplied name is matched by,
// the same normalisation field_name() applies to the head's own lines.
std::string norm_name(const std::string &n) { return lower_c(trim(n)); }

// A transform-supplied header part that could end or split a header line.
bool forges_line(const std::string &s) { return s.find_first_of(std::string("\r\n\0", 3)) != std::string::npos; }

bool set_headers_safe(const BodyRewrite &rw)
{
    for (auto &h : rw.set_headers) {
        const std::string n = trim(h.first);
        if (n.empty() || n.find(':') != std::string::npos || forges_line(h.first) || forges_line(h.second))
            return false;
    }
    return true;
}

// The path-and-query of a request-target, or "" when it has none we can
// name: origin-form "/..." as is; absolute-form only when the target BEGINS
// with "scheme://" (letters only before it), so "/r?u=https://evil/" is
// origin-form, as in log_path_prefix(). An absolute-form authority is
// discarded, never used.
std::string target_path(const std::string &t)
{
    if (!t.empty() && t[0] == '/') return t;
    const size_t s = t.find("://");
    if (s == std::string::npos || s == 0) return {};
    for (size_t k = 0; k < s; ++k)
        if (!std::isalpha(static_cast<unsigned char>(t[k]))) return {};
    const size_t slash = t.find_first_of("/?#", s + 3);
    if (slash == std::string::npos) return "/";
    return t[slash] == '/' ? t.substr(slash) : "/" + t.substr(slash);
}

} // namespace

bool Request::has_flag(const char *f) const
{
    for (auto &x : flags)
        if (x == f) return true;
    return false;
}

// ------------------------------------------------------------ header helpers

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

// ------------------------------------------------------------ hold budget

bool HoldBudget::take(size_t n)
{
    size_t cur = used_.load();
    do {
        if (n > max_ || cur > max_ - n) return false;
    } while (!used_.compare_exchange_weak(cur, cur + n));
    return true;
}

void HoldBudget::give(size_t n) { used_.fetch_sub(n); }

// ------------------------------------------------------------ response stream

ResponseStream::ResponseStream(std::vector<const BodyTransform *> transforms, const std::string &upstream_host,
                               unsigned upstream_port, HoldBudget *budget)
    : transforms_(std::move(transforms)), budget_(budget)
{
    // The bridge only ever fetches over https, from the name it verified;
    // host_name_ok() (LDH or a bracketed IP literal) also keeps quotes,
    // spaces and angle brackets out of every url.
    if (host_name_ok(upstream_host) && upstream_port > 0 && upstream_port < 65536)
        origin_ = "https://" + upstream_host + (upstream_port == 443 ? "" : ":" + std::to_string(upstream_port));
}

ResponseStream::~ResponseStream() { release(); }

bool ResponseStream::charge(size_t n)
{
    if (!budget_ || !n) return true;
    if (!budget_->take(n)) return false;
    charged_ += n;
    return true;
}

void ResponseStream::release()
{
    if (budget_ && charged_) budget_->give(charged_);
    charged_ = 0;
    over_budget_ = false;
}

void ResponseStream::check_budget(std::string &out, std::vector<std::string> &events)
{
    if (held_ && over_budget_) abandon_held(out, events, "budget");
}

Request ResponseStream::parse_request(const std::string &head) const
{
    Request r;
    const std::string line = head.substr(0, head.find_first_of("\r\n"));
    const size_t sp1 = line.find(' ');
    r.method = line.substr(0, sp1);
    if (sp1 == std::string::npos) return r;
    const size_t sp2 = line.find(' ', sp1 + 1);
    r.target = line.substr(sp1 + 1, sp2 == std::string::npos ? std::string::npos : sp2 - sp1 - 1);
    const std::string path = target_path(r.target);
    if (!origin_.empty() && !path.empty()) r.url = origin_ + path;
    return r;
}

std::string ResponseStream::request(const std::string &head, std::vector<std::string> *events)
{
    std::string sent = head;
    std::vector<std::string> flags;
    for (const BodyTransform *t : transforms_) {
        Request r = parse_request(sent);
        r.flags = flags;
        sent = t->request_head(sent, r);
        if (events)
            for (size_t k = flags.size(); k < r.flags.size(); ++k)
                events->push_back(fmt("%s=%s", t->name(), r.flags[k].c_str()));
        flags = r.flags;
    }
    if (on_request(sent)) pending_.back().flags = flags;
    return sent;
}

bool ResponseStream::on_request(const std::string &head)
{
    // Not interpreting any more: nothing will ever pop the queue, so stop
    // filling it (and free it) instead of growing it for the connection's life.
    if (lost_ || state_ == State::passthrough) {
        pending_.clear();
        return false;
    }
    pending_.push_back(parse_request(head));
    // More unanswered requests than any 2001 browser pipelines: the matching of
    // responses to requests can no longer be trusted, so stop interpreting.
    if (pending_.size() > kPendingMax) lost_ = true;
    return true;
}

void ResponseStream::give_up(std::string &out)
{
    if (held_) {
        out += held_head_;
        out += raw_;
    }
    out += head_;
    head_.clear();
    held_head_.clear();
    raw_.clear();
    body_.clear();
    held_ = nullptr;
    release(); // passthrough: nothing is held from now on
    state_ = State::passthrough;
}

void ResponseStream::raw_bytes(const char *d, size_t n, std::string &out)
{
    if (held_) {
        raw_.append(d, n);
        if (!charge(n)) over_budget_ = true;
    } else {
        out.append(d, n);
    }
}

void ResponseStream::abandon_held(std::string &out, std::vector<std::string> &events, const char *reason)
{
    if (!held_) return;
    events.push_back(fmt("%s=skipped reason=%s framing=%s", held_->name(), reason, framing_.c_str()));
    out += held_head_;
    out += raw_;
    held_head_.clear();
    raw_.clear();
    body_.clear();
    held_ = nullptr;
    release(); // abandoned: relayed as it stood
}

void ResponseStream::start_response(std::string &out, std::vector<std::string> &events)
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
    req_ = pending_.front();
    pending_.pop_front();
    const bool was_head = req_.head();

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

    // Does a transform own this response, and can its body be rewritten?
    held_ = nullptr;
    const BodyTransform *owner = nullptr;
    for (const BodyTransform *t : transforms_)
        if (t->wants(req_, status, head_)) { owner = t; break; }
    if (owner) {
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
        else if (framing_ == "length" && left_ > owner->body_max()) skip = "too-large";
        if (skip) {
            events.push_back(fmt("%s=skipped reason=%s framing=%s", owner->name(), skip, framing_.c_str()));
        } else {
            held_ = owner;
            const std::vector<std::string> ct = values_of(head_, "content-type");
            content_type_ = ct.empty() ? std::string() : ct.front();
            held_head_ = head_;
        }
    }
    if (!held_) out += head_;
    head_.clear();
    if (framing_ == "chunked") state_ = State::chunk_size;
    else if (framing_ == "close") state_ = State::body_close;
    else if (left_ == 0) end_response(out, events);
    else state_ = State::body_length;
}

void ResponseStream::end_response(std::string &out, std::vector<std::string> &events)
{
    if (held_) {
        const std::string &b = framing_ == "chunked" ? body_ : raw_;
        BodyRewrite rw;
        std::string why;
        bool ok = held_->apply(req_, b, content_type_, rw, why);
        if (ok) held_->finish_head(held_head_, rw);
        if (ok && rw.body.size() > held_->out_max()) {
            ok = false;
            why = "output-too-large";
        }
        if (ok && !set_headers_safe(rw)) {
            ok = false;
            why = "bad-header";
        }
        if (ok) {
            // The head as received, minus every framing field and every field
            // the transform drops, plus the new length. Header lines are kept
            // in order (no obs-fold: checked); a field the transform sets
            // replaces the first line of that name, and later lines of that
            // name are dropped.
            std::string h = held_head_.substr(0, held_head_.find('\n'));
            if (!h.empty() && h.back() == '\r') h.pop_back();
            h += "\r\n";
            std::vector<bool> used(rw.set_headers.size(), false);
            for (auto &line : header_lines(held_head_)) {
                const std::string n = field_name(line);
                if (is_framing_field(n)) continue;
                bool dropped = false;
                for (auto &d : rw.drop_headers) dropped |= norm_name(d) == n;
                if (dropped) continue;
                bool replaced = false;
                for (size_t k = 0; k < rw.set_headers.size(); ++k) {
                    if (norm_name(rw.set_headers[k].first) != n) continue;
                    if (!used[k]) h += trim(rw.set_headers[k].first) + ": " + rw.set_headers[k].second + "\r\n";
                    used[k] = replaced = true;
                    break;
                }
                if (!replaced) h += line + "\r\n";
            }
            for (size_t k = 0; k < rw.set_headers.size(); ++k)
                if (!used[k] && !is_framing_field(norm_name(rw.set_headers[k].first)))
                    h += trim(rw.set_headers[k].first) + ": " + rw.set_headers[k].second + "\r\n";
            h += "Content-Length: " + std::to_string(rw.body.size()) + "\r\n\r\n";
            out += h;
            out += rw.body;
            events.push_back(fmt("%s=rewritten framing=%s bytes_in=%zu bytes_out=%zu%s%s", held_->name(),
                                 framing_.c_str(), b.size(), rw.body.size(), rw.detail.empty() ? "" : " ",
                                 rw.detail.c_str()));
        } else {
            out += held_head_;
            out += raw_;
            if (!why.empty())
                events.push_back(fmt("%s=skipped reason=%s framing=%s bytes=%zu", held_->name(), why.c_str(),
                                     framing_.c_str(), b.size()));
        }
        held_head_.clear();
        raw_.clear();
        body_.clear();
        held_ = nullptr;
        release(); // ended: rewritten or relayed
    }
    state_ = State::head;
    left_ = 0;
    line_.clear();
}

void ResponseStream::feed(const char *d, size_t len, std::string &out, std::vector<std::string> &events)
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
            if (held_ && raw_.size() > held_->body_max()) abandon_held(out, events, "too-large");
            check_budget(out, events);
            if (left_ == 0) end_response(out, events);
            break;
        }
        case State::body_close:
            raw_bytes(d + i, len - i, out);
            i = len;
            if (held_ && raw_.size() > held_->body_max()) abandon_held(out, events, "too-large");
            check_budget(out, events);
            break;
        case State::chunk_size:
        case State::chunk_crlf:
        case State::chunk_trailer: {
            const char c = d[i++];
            raw_bytes(&c, 1, out);
            check_budget(out, events);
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
            if (held_) {
                body_.append(d + i, take);
                if (!charge(take)) over_budget_ = true;
            }
            left_ -= take;
            i += take;
            // Chunk framing adds bytes to raw_: tiny chunks with long
            // extensions must not let it grow unbounded either.
            if (held_ && (body_.size() > held_->body_max() || raw_.size() > 2 * held_->body_max()))
                abandon_held(out, events, "too-large");
            check_budget(out, events);
            if (left_ == 0) state_ = State::chunk_crlf;
            break;
        }
        }
    }
}

void ResponseStream::finish(std::string &out, std::vector<std::string> &events)
{
    if (state_ == State::body_close) {
        end_response(out, events); // EOF is this body's end
        return;
    }
    // EOF inside a length or chunked body, or a partial head: whatever was
    // held goes out exactly as received.
    abandon_held(out, events, "incomplete");
    out += head_;
    head_.clear();
    state_ = State::passthrough;
}

} // namespace sheepssl
