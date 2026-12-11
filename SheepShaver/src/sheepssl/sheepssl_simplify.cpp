// SheepSSL HTML simplifier transform (#47 slice 3). See sheepssl_simplify.h.
#include "sheepssl_simplify.h"
#include "sheepssl_css.h"
#include "sheepssl_html.h"
#include "sheepssl_policy.h"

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

bool ends_with(const std::string &s, const std::string &suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

} // namespace

bool html_simplify_enabled(const char *env) { return parse_choice(env) == Choice::on; }

std::string format_html_simplify_witness(const char *env)
{
    const Choice c = parse_choice(env);
    const char *source = c == Choice::unset ? "default" : c == Choice::invalid ? "env-invalid" : "env";
    return std::string("html_simplify=") + (html_simplify_enabled(env) ? "on" : "off") + " source=" + source;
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
    while (pos < head.size()) {
        size_t e = head.find('\n', pos);
        e = e == std::string::npos ? head.size() : e + 1;
        const std::string l = head.substr(pos, e - pos);
        pos = e;
        if (field_name(l) == "accept-encoding") {
            ae_stripped = true;
            continue;
        }
        out += l;
    }
    return out;
}

const char *const kHtmlDropHeaders[6] = {"ETag", "Last-Modified", "Content-MD5", "Digest", "Content-Location",
                                         "Expires"};

namespace {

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
    bool apply(const Request &req, const std::string &body, const std::string &content_type, BodyRewrite &rw,
               std::string &why) const override
    {
        SimplifyOptions opts;
        // The bridge simplifies each upstream body exactly once and never
        // feeds its own output back in, so every page gets its banner.
        opts.banner = true;
        opts.original_url = original_view_url(req.url);
        std::string ct;
        SimplifyStats st;
        if (!simplify_html(body, charset_param(content_type), opts, rw.body, ct, why, st)) return false;
        rw.set_headers.push_back({"Content-Type", ct});
        rw.set_headers.push_back({"Cache-Control", kHtmlCacheControl});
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
    if (css_on) ts.push_back(&css_escape_transform());
    if (html_on) ts.push_back(&html_simplify_transform());
    return ts;
}

} // namespace sheepssl
