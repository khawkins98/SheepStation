// SheepSSL CSS escape workaround (#3756). See sheepssl_css.h for the bounds.
#include "sheepssl_css.h"
#include "sheepssl_policy.h"

#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <unordered_set>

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

namespace {

// Only remove complete rules or declarations. Keep the original byte ranges
// (including comments, quoted punctuation and terminators) so removal cannot
// join tokens or introduce a new </style> in HTML raw text. "code" is only
// for classification. Never emit it or try to reconstruct a selector.
bool css_part(const std::string &s, size_t &i, std::string &code, char &end, bool skip_block = false)
{
    code.clear();
    end = 0;
    // Bound nesting independently of the sheet size. A deeper sheet or an
    // ambiguous boundary abandons the entire reduction, including prior edits.
    char stack[64];
    size_t depth = 0;
    if (skip_block) stack[depth++] = '}';
    while (i < s.size()) {
        char c = s[i++];
        if (c == '/' && i < s.size() && s[i] == '*') {
            // In an unquoted url() this pair is data. Scanning to the
            // next comment end could swallow a closing brace and move
            // declarations to another selector. Function names can be
            // escaped, so decline this ambiguity in any parentheses.
            for (size_t j = 0; j < depth; ++j)
                if (stack[j] == ')') return false;
            const size_t j = s.find("*/", i + 1);
            if (j == std::string::npos) return false;
            i = j + 2;
            c = ' ';
        } else if (c == '"' || c == '\'') {
            const char quote = c;
            while (i < s.size() && s[i] != quote) {
                const char ch = s[i++];
                if (ch == '\n' || ch == '\r' || ch == '\f') return false;
                if (ch == '\\' && i < s.size()) {
                    if (s[i++] == '\r' && i < s.size() && s[i] == '\n') ++i;
                }
            }
            if (i == s.size()) return false;
            ++i;
            c = '"';
        } else if (c == '\\') {
            if (i == s.size() || s[i] == '\n' || s[i] == '\r' || s[i] == '\f') return false;
            ++i;
        } else if (!depth && (c == ';' || c == '{' || c == '}')) {
            end = c;
            return true;
        } else if (c == '(' || c == '[' || c == '{') {
            if (depth == sizeof stack) return false;
            stack[depth++] = c == '(' ? ')' : c == '[' ? ']' : '}';
        } else if (c == ')' || c == ']' || c == '}') {
            if (!depth || stack[--depth] != c) return false;
            if (skip_block && !depth) return true;
        }
        if (!skip_block) code += c;
    }
    return depth == 0;
}

bool css_classic(const std::string &decl)
{
    static const std::unordered_set<std::string> properties = {
        "color", "background", "background-color", "background-image", "background-repeat",
        "background-attachment", "background-position", "font", "font-family", "font-size",
        "font-style", "font-weight", "font-variant", "line-height", "letter-spacing", "word-spacing",
        "text-align", "text-decoration", "text-indent", "text-transform", "vertical-align", "white-space",
        "display", "width", "min-width", "max-width", "height", "min-height", "max-height",
        "margin", "margin-left", "margin-right", "margin-top", "margin-bottom",
        "padding", "padding-left", "padding-right", "padding-top", "padding-bottom",
        "border", "border-color", "border-style", "border-width", "border-collapse", "border-spacing",
        "border-left", "border-left-color", "border-left-style", "border-left-width",
        "border-right", "border-right-color", "border-right-style", "border-right-width",
        "border-top", "border-top-color", "border-top-style", "border-top-width",
        "border-bottom", "border-bottom-color", "border-bottom-style", "border-bottom-width",
        "list-style", "list-style-image", "list-style-position", "list-style-type", "content"
    };
    const size_t colon = decl.find(':');
    if (colon == std::string::npos) return false;
    const std::string prop = lower_c(trim(decl.substr(0, colon)));
    if (!properties.count(prop)) return false;
    std::string value = lower_c(trim(decl.substr(colon + 1)));
    const size_t bang = value.find('!');
    if (bang != std::string::npos && trim(value.substr(bang + 1)) == "important")
        value = trim(value.substr(0, bang));
    if (value.empty()) return false;
    // Family names may be unquoted identifiers. Keep the escapes from
    // css_escape_body and the rest of the fallback list. Function calls
    // such as var() still disqualify the declaration.
    if (prop == "font-family") return value.find('(') == std::string::npos;
    if (prop == "display")
        return value == "block" || value == "inline" || value == "list-item" ||
               value == "none" || value == "inherit";

    // A conservative compatibility filter, not a validator or sanitizer.
    // Reject unfamiliar functions and dimensions even on familiar properties
    // so old fallback declarations survive var(), calc(), gradients and rem.
    for (size_t i = 0; i < value.size();) {
        const char c = value[i];
        if (c == '(' || c == '\\') return false;
        if (c == '#') {
            const size_t hex = ++i;
            while (i < value.size() && std::isxdigit(static_cast<unsigned char>(value[i]))) ++i;
            if (i - hex != 3 && i - hex != 6) return false;
            continue;
        }
        if ((c < 'a' || c > 'z') && c != '-' && c != '_') { ++i; continue; }
        const size_t start = i++;
        while (i < value.size() && ((value[i] >= 'a' && value[i] <= 'z') ||
                                    value[i] == '-' || value[i] == '_')) ++i;
        const std::string word = value.substr(start, i - start);
        if (i < value.size() && value[i] == '(') {
            if (word != "rgb" && word != "url") return false;
            ++i;
            while (i < value.size() && value[i] != ')') {
                if (value[i] == '(' || value[i] == '\\') return false;
                ++i;
            }
        } else if (start && value[start - 1] >= '0' && value[start - 1] <= '9' &&
                   word != "px" && word != "em" && word != "ex" && word != "in" &&
                   word != "cm" && word != "mm" && word != "pt" && word != "pc") {
            return false;
        }
    }
    return true;
}

bool css_declarations(const std::string &s, size_t &i, bool inline_style, std::string &out)
{
    std::string code;
    for (;;) {
        const size_t start = i;
        char end;
        if (!css_part(s, i, code, end)) return false;
        if (end == '{') {
            // A nested rule ends at its block. A custom property can
            // instead *contain* blocks, so discarding only its first one
            // could promote more of the value into live declarations.
            const std::string prelude = trim(code);
            const bool custom = prelude.compare(0, 2, "--") == 0;
            // An escaped name may itself spell --x. A type selector
            // followed by a pseudo-class also looks like a property
            // with a block value. Leave either ambiguity untouched.
            if (prelude.find('\\') != std::string::npos) return false;
            if (!custom && prelude.find(':') != std::string::npos &&
                prelude.find_first_of("@&#.[:>+~*") != 0) return false;
            do {
                if (!css_part(s, i, code, end, true)) return false;
                if (custom && !css_part(s, i, code, end)) return false;
            } while (end == '{');
            if (custom && end != ';') return inline_style ? !end : end == '}';
            continue;
        }
        if (trim(code).empty() || css_classic(code))
            out.append(s, start, i - start - (end == '}'));
        if (end != ';') return inline_style ? !end : end == '}';
    }
}

} // namespace

bool css_reduce(const std::string &ascii, bool declarations_only, std::string &out)
{
    if (ascii.size() > kCssOutMax) return false;
    for (unsigned char c : ascii)
        if (!c || c >= 128) return false;
    out.clear();
    size_t i = 0;
    if (declarations_only) return css_declarations(ascii, i, true, out) && out != ascii;

    std::string code;
    while (i < ascii.size()) {
        const size_t start = i;
        char end;
        if (!css_part(ascii, i, code, end)) return false;
        code = trim(code);
        if (code.empty()) {
            if (end && end != ';') return false;
            out.append(ascii, start, i - start);
        } else if (code[0] == '@') {
            if (end == '{') {
                if (!css_part(ascii, i, code, end, true)) return false;
            } else if (end != ';') return false;
        } else {
            if (end != '{') return false;
            const size_t before = out.size();
            out.append(ascii, start, i - start);
            const size_t body = out.size();
            const bool empty = i < ascii.size() && ascii[i] == '}';
            if (!css_declarations(ascii, i, false, out)) return false;
            if (!empty && out.size() == body) out.resize(before);
            else out += '}';
        }
    }
    return out != ascii;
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

// ------------------------------------------------------------ body transform

namespace {

class CssEscapeTransform : public BodyTransform {
public:
    const char *name() const override { return "css_escape"; }
    std::string request_head(const std::string &head, Request &) const override
    {
        bool stripped = false;
        return css_request_head(head, stripped);
    }
    // Is this a sheet the rewrite may touch?
    bool wants(const Request &, int status, const std::string &head) const override
    {
        const std::vector<std::string> ct = values_of(head, "content-type");
        return status == 200 && ct.size() == 1 && media_type(ct.front()) == "text/css";
    }
    size_t body_max() const override { return kCssBodyMax; }
    // css_escape_body() already refuses past this cap with the same reason,
    // so the stream's check never changes a CSS outcome.
    size_t out_max() const override { return kCssOutMax; }
    // Validators (ETag, Last-Modified, ...) are deliberately kept: dropping
    // them would change the bytes the guest has received since #3756, and the
    // escape is deterministic and on unless NS_SHEEPSSL_CSS_ESCAPE=0, so a
    // revalidated sheet still matches what this rewrite produces. Revisit with
    // the #47 Off setting.
    bool apply(const Request &, const std::string &body, const std::string &content_type, BodyRewrite &rw,
               std::string &why) const override
    {
        CssEscapeStats st;
        if (!css_escape_body(body, content_type, rw.body, st, why)) return false;
        rw.detail = fmt("escaped=%zu replaced=%zu", st.escaped, st.replaced);
        return true;
    }
};

} // namespace

const BodyTransform &css_escape_transform()
{
    static const CssEscapeTransform t;
    return t;
}

} // namespace sheepssl
