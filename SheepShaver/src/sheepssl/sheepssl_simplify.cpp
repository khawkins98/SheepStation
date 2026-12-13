// SheepSSL HTML simplifier transform (#47 slice 3). See sheepssl_simplify.h.
#include "sheepssl_simplify.h"
#include "sheepssl_css.h"
#include "sheepssl_html.h"
#include "sheepssl_image.h"
#include "sheepssl_policy.h"

#include <cctype>
#include <cstdarg>
#include <cstdio>

namespace sheepssl {
namespace {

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

std::string lower_c(std::string s)
{
    for (auto &c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string &s)
{
    const size_t a = s.find_first_not_of(" \t");
    if (a == std::string::npos) return {};
    const size_t b = s.find_last_not_of(" \t");
    return s.substr(a, b - a + 1);
}

// The comma-separated directives of every value, trimmed, empty ones dropped.
std::vector<std::string> directives(const std::vector<std::string> &values)
{
    std::vector<std::string> out;
    for (auto &v : values) {
        size_t pos = 0;
        while (pos <= v.size()) {
            size_t comma = v.find(',', pos);
            if (comma == std::string::npos) comma = v.size();
            const std::string d = trim(v.substr(pos, comma - pos));
            if (!d.empty()) out.push_back(d);
            pos = comma + 1;
        }
    }
    return out;
}

// The directive's name: "max-age=600" -> "max-age", lower case.
std::string directive_name(const std::string &d) { return lower_c(trim(d.substr(0, d.find('=')))); }

bool ends_with(const std::string &s, const std::string &suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

} // namespace

SimplifyDecision decide_html_simplify(const char *pref, const char *env, bool product_default)
{
    SimplifyDecision d;
    const Choice e = parse_choice(env), p = parse_choice(pref);
    d.env_refused = e == Choice::invalid;
    d.pref_refused = p == Choice::invalid;
    if (e == Choice::on || e == Choice::off) {
        d.on = e == Choice::on;
        d.source = "env";
    } else if (e == Choice::auto_) {
        d.on = product_default;
        d.source = "default(auto)"; // the env forced the default: visible over a pref choice
    } else if (p == Choice::on || p == Choice::off) {
        d.on = p == Choice::on;
        d.source = "pref";
    } else {
        d.on = product_default;
    }
    return d;
}

std::string format_html_simplify_witness(const SimplifyDecision &d)
{
    std::string s = std::string("html_simplify=") + (d.on ? "on" : "off") + " source=" + d.source;
    if (d.env_refused) s += " env=refused";
    if (d.pref_refused) s += " pref=refused";
    return s;
}

std::string original_view_url(const std::string &url)
{
    if (url.empty()) return {};
    return url + (url.find('?') == std::string::npos ? "?" : "&") + kOriginalMarker;
}

bool strip_original_marker(std::string &target)
{
    const size_t q = target.find('?');
    if (q == std::string::npos) return false;
    // The exact inverse of original_view_url: it appended "?marker" to a
    // target with no query, else "&marker". Only that suffix is removed.
    const std::string m = kOriginalMarker;
    if (target.size() == q + 1 + m.size() && ends_with(target, m)) {
        target.erase(q);
        return true;
    }
    if (ends_with(target, "&" + m)) {
        target.erase(target.size() - m.size() - 1);
        return true;
    }
    return false;
}

std::string simplified_cache_control(const std::string &received_head)
{
    // Every directive the site sent is kept (first spelling of each name), so
    // no-store, private, no-transform... survive; no-cache is added when
    // absent, and no-store too when only a Pragma line asked for it.
    const std::vector<std::string> cc = directives(values_of(received_head, "cache-control"));
    const std::vector<std::string> pragma = directives(values_of(received_head, "pragma"));
    std::vector<std::string> names, out;
    for (auto &d : cc) {
        const std::string n = directive_name(d);
        bool seen = false;
        for (auto &x : names) seen |= x == n;
        if (seen) continue;
        names.push_back(n);
        out.push_back(d);
    }
    auto has = [&](const char *n) {
        for (auto &x : names)
            if (x == n) return true;
        return false;
    };
    bool pragma_no_store = false;
    for (auto &d : pragma) pragma_no_store |= directive_name(d) == "no-store";
    if (pragma_no_store && !has("no-store")) out.insert(out.begin(), "no-store");
    // Only an UNQUALIFIED no-cache makes the whole copy revalidate. The
    // field-qualified form (no-cache="Set-Cookie") restricts just the named
    // fields (RFC 9111 5.2.2.4), so it does not count: plain no-cache is added
    // in front of it. The check reads the KEPT directives: when the site sent
    // the qualified form first, a later plain one was dropped as a duplicate
    // name above and must be added back.
    bool plain_no_cache = false;
    for (auto &d : out) plain_no_cache |= lower_c(d) == "no-cache";
    if (!plain_no_cache) out.insert(out.begin(), "no-cache");
    std::string joined;
    for (auto &d : out) joined += (joined.empty() ? "" : ", ") + d;
    return joined;
}

std::string html_request_head(const std::string &head, bool &original, bool &ae_stripped)
{
    original = ae_stripped = false;
    const size_t eol = head.find('\n');
    if (eol == std::string::npos) return head;
    std::string line = head.substr(0, eol + 1);
    // "METHOD SP target SP version": only the target changes.
    const size_t sp1 = line.find(' ');
    const size_t sp2 = sp1 == std::string::npos ? std::string::npos : line.find(' ', sp1 + 1);
    if (sp2 != std::string::npos) {
        std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);
        if (strip_original_marker(target)) {
            original = true;
            line = line.substr(0, sp1 + 1) + target + line.substr(sp2);
        }
    }
    std::string out = line;
    size_t pos = eol + 1;
    bool dropping = false;
    while (pos < head.size()) {
        size_t e = head.find('\n', pos);
        e = e == std::string::npos ? head.size() : e + 1;
        const std::string l = head.substr(pos, e - pos);
        pos = e;
        // An obs-fold continuation (leading SP/HT) belongs to the line before
        // it: it goes with a dropped Accept-Encoding, never alone.
        const bool folded = !l.empty() && (l[0] == ' ' || l[0] == '\t');
        if (folded && dropping) continue;
        dropping = false;
        if (!folded && field_name(l) == "accept-encoding") {
            ae_stripped = dropping = true;
            continue;
        }
        out += l;
    }
    return out;
}

const char *const kHtmlDropHeaders[5] = {"ETag", "Last-Modified", "Content-MD5", "Digest", "Content-Location"};

namespace {

// Escape before reducing. Even a sheet the reducer cannot parse must get
// Navigator's non-ASCII workaround. Keep the legacy transform for Off.
class SimplifiedSheet : public BodyTransform {
public:
    const char *name() const override { return css_escape_transform().name(); }
    std::string request_head(const std::string &head, Request &req) const override
    {
        return css_escape_transform().request_head(head, req);
    }
    bool wants(const Request &req, int status, const std::string &head) const override
    {
        return css_escape_transform().wants(req, status, head);
    }
    size_t body_max() const override { return kCssBodyMax; }
    size_t out_max() const override { return kCssOutMax; }
    bool apply(const Request &req, const std::string &body, const std::string &content_type, BodyRewrite &rw,
               std::string &why) const override
    {
        const bool escaped = css_escape_transform().apply(req, body, content_type, rw, why);
        // Only a clean ASCII no-op is eligible after an escape refusal.
        if (!why.empty() || req.has_flag(kOriginalFlag)) return escaped;
        std::string reduced;
        if (!css_reduce(escaped ? rw.body : body, false, reduced)) return escaped;
        rw.body.swap(reduced);
        if (!escaped) rw.detail = "escaped=0 replaced=0";
        rw.detail += " reduced=1";
        // An origin validator could otherwise revalidate this copy after
        // switching simplification off. Escape-only responses keep theirs.
        rw.set_headers.push_back({"Expires", kHtmlExpires});
        for (const char *h : kHtmlDropHeaders) rw.drop_headers.push_back(h);
        return true;
    }
    void finish_head(const std::string &received_head, BodyRewrite &rw) const override
    {
        if (!rw.drop_headers.empty())
            rw.set_headers.push_back({"Cache-Control", simplified_cache_control(received_head)});
    }
};

class HtmlSimplifyTransform : public BodyTransform {
public:
    const char *name() const override { return "html_simplify"; }
    std::string request_head(const std::string &head, Request &req) const override
    {
        bool original = false, ae = false;
        std::string out = html_request_head(head, original, ae);
        if (original) req.flags.push_back(kOriginalFlag);
        return out;
    }
    bool wants(const Request &req, int status, const std::string &head) const override
    {
        if (req.head() || req.has_flag(kOriginalFlag)) return false;
        const std::vector<std::string> ct = values_of(head, "content-type");
        return status == 200 && ct.size() == 1 && media_type(ct.front()) == "text/html";
    }
    size_t body_max() const override { return kHtmlBodyMax; }
    // simplify_html() already refuses past this cap ("output-too-large"), so
    // the stream's own check never changes an HTML outcome.
    size_t out_max() const override { return kHtmlOutMax; }
    void finish_head(const std::string &received_head, BodyRewrite &rw) const override
    {
        rw.set_headers.push_back({"Cache-Control", simplified_cache_control(received_head)});
    }
    bool apply(const Request &req, const std::string &body, const std::string &content_type, BodyRewrite &rw,
               std::string &why) const override
    {
        SimplifyOptions opts;
        // The bridge simplifies each upstream body exactly once and never
        // feeds its own output back in, so every page gets its banner.
        opts.banner = true;
        opts.original_url = original_view_url(req.url);
        // Exactly when bridge_transforms registers the image transform beside
        // this one (#47 slice 5): WebP/AVIF-only images keep their URL.
        opts.images_convertible = images_convertible();
        std::string ct;
        SimplifyStats st;
        if (!simplify_html(body, charset_param(content_type), opts, rw.body, ct, why, st)) return false;
        rw.set_headers.push_back({"Content-Type", ct});
        rw.set_headers.push_back({"Expires", kHtmlExpires});
        for (const char *h : kHtmlDropHeaders) rw.drop_headers.push_back(h);
        rw.detail = fmt("scripts=%zu renamed=%zu images=%zu images_to_alt=%zu entities=%zu fallbacks=%zu unknown=%zu "
                        "link=%d",
                        st.scripts, st.renamed, st.images, st.images_to_alt, st.entities, st.ascii_fallbacks,
                        st.unknown, opts.original_url.empty() ? 0 : 1);
        return true;
    }
};

} // namespace

const BodyTransform &html_simplify_transform()
{
    static const HtmlSimplifyTransform t;
    return t;
}

std::vector<const BodyTransform *> bridge_transforms(bool css_on, bool html_on)
{
    std::vector<const BodyTransform *> ts;
    static const SimplifiedSheet sheet;
    if (css_on) ts.push_back(html_on ? &sheet : &css_escape_transform());
    if (html_on) ts.push_back(&html_simplify_transform());
    // WebP/AVIF conversion (#47 slice 5) runs with the simplifier, on the
    // same switch, wherever ImageIO decodes both formats.
    if (html_on && images_convertible()) ts.push_back(&image_convert_transform());
    return ts;
}

} // namespace sheepssl
