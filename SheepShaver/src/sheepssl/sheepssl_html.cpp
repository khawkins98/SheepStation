// SheepSSL HTML simplifier (#47). See sheepssl_html.h for the rules and bounds.
#include "sheepssl_html.h"
#include "sheepssl_css.h"

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace sheepssl {
namespace {

bool is_ws(unsigned char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
bool is_alpha(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_digit(unsigned char c) { return c >= '0' && c <= '9'; }
bool is_alnum(unsigned char c) { return is_alpha(c) || is_digit(c); }
char lower_ch(char c) { return (c >= 'A' && c <= 'Z') ? char(c + 32) : c; }

std::string lower_ascii(std::string s)
{
    for (auto &c : s) c = lower_ch(c);
    return s;
}

std::string trim(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && is_ws(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && is_ws(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool starts_ci(const std::string &s, size_t pos, const char *lit)
{
    const size_t n = std::strlen(lit);
    if (pos + n > s.size()) return false;
    for (size_t k = 0; k < n; ++k)
        if (lower_ch(s[pos + k]) != lit[k]) return false;
    return true;
}

// ------------------------------------------------------------- decoding
//
// A local copy of sheepssl_css.cpp's WHATWG UTF-8 and windows-1252 decoders
// (that file keeps them private). TODO(#47): share them once the framing
// refactor (sheepssl_http) settles which unit owns charset helpers.

// WHATWG windows-1252 for 0x80-0x9F (0xA0-0xFF map to the same code point).
const uint16_t kCp1252[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
    0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
    0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

struct Cp {
    uint32_t cp;
    size_t next;
};

// One step of the WHATWG UTF-8 decoder: an invalid sequence yields U+FFFD and
// consumes its maximal subpart only.
Cp next_utf8(const std::string &s, size_t i, size_t end)
{
    const unsigned char b = static_cast<unsigned char>(s[i]);
    if (b < 0x80) return {b, i + 1};
    int need;
    uint32_t cp;
    unsigned lo = 0x80, hi = 0xBF;
    if (b >= 0xC2 && b <= 0xDF) { need = 1; cp = b & 0x1F; }
    else if (b >= 0xE0 && b <= 0xEF) {
        need = 2; cp = b & 0x0F;
        if (b == 0xE0) lo = 0xA0;
        if (b == 0xED) hi = 0x9F;
    } else if (b >= 0xF0 && b <= 0xF4) {
        need = 3; cp = b & 0x07;
        if (b == 0xF0) lo = 0x90;
        if (b == 0xF4) hi = 0x8F;
    } else {
        return {0xFFFD, i + 1};
    }
    size_t j = i + 1;
    for (int k = 0; k < need; ++k, ++j) {
        if (j >= end) return {0xFFFD, j};
        const unsigned char c = static_cast<unsigned char>(s[j]);
        if (c < lo || c > hi) return {0xFFFD, j};
        lo = 0x80;
        hi = 0xBF;
        cp = (cp << 6) | (c & 0x3F);
    }
    return {cp, j};
}

bool valid_utf8(const std::string &s)
{
    for (size_t i = 0; i < s.size();) {
        const unsigned char b = static_cast<unsigned char>(s[i]);
        if (b < 0x80) { ++i; continue; }
        const Cp c = next_utf8(s, i, s.size());
        if (c.cp == 0xFFFD && !(c.next == i + 3 && s.compare(i, 3, "\xEF\xBF\xBD") == 0)) return false;
        i = c.next;
    }
    return true;
}

void put_utf8(std::string &o, uint32_t cp)
{
    if (cp < 0x80) o += char(cp);
    else if (cp < 0x800) { o += char(0xC0 | (cp >> 6)); o += char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        o += char(0xE0 | (cp >> 12)); o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F));
    } else {
        o += char(0xF0 | (cp >> 18)); o += char(0x80 | ((cp >> 12) & 0x3F));
        o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F));
    }
}

// ------------------------------------------------------------- encoding

// HTML 4.01 (and HTML 3.2's ISO Latin-1 set) names for U+00A0-U+00FF.
const char *const kLatin1Names[96] = {
    "nbsp",   "iexcl",  "cent",   "pound",  "curren", "yen",    "brvbar", "sect",   "uml",    "copy",
    "ordf",   "laquo",  "not",    "shy",    "reg",    "macr",   "deg",    "plusmn", "sup2",   "sup3",
    "acute",  "micro",  "para",   "middot", "cedil",  "sup1",   "ordm",   "raquo",  "frac14", "frac12",
    "frac34", "iquest", "Agrave", "Aacute", "Acirc",  "Atilde", "Auml",   "Aring",  "AElig",  "Ccedil",
    "Egrave", "Eacute", "Ecirc",  "Euml",   "Igrave", "Iacute", "Icirc",  "Iuml",   "ETH",    "Ntilde",
    "Ograve", "Oacute", "Ocirc",  "Otilde", "Ouml",   "times",  "Oslash", "Ugrave", "Uacute", "Ucirc",
    "Uuml",   "Yacute", "THORN",  "szlig",  "agrave", "aacute", "acirc",  "atilde", "auml",   "aring",
    "aelig",  "ccedil", "egrave", "eacute", "ecirc",  "euml",   "igrave", "iacute", "icirc",  "iuml",
    "eth",    "ntilde", "ograve", "oacute", "ocirc",  "otilde", "ouml",   "divide", "oslash", "ugrave",
    "uacute", "ucirc",  "uuml",   "yacute", "thorn",  "yuml"};

// The Latin-1 characters Mac OS Roman has no glyph for (#47 slice 4). The
// browsers map an iso-8859-1 page to MacRoman to draw it, so these show as '?'
// (Navigator 4.77 turns &frac12; into '?'); they are written as ASCII instead
// of an entity. Checked against Python's mac_roman codec, which is the
// Mac OS 8.5+ table (0xDB is the euro, so U+00A4 has no glyph); every other
// U+00A0-U+00FF character has one and stays a named entity. U+00AD (soft
// hyphen) is dropped before this is consulted. nullptr = has a glyph.
const char *latin1_fallback(uint32_t cp)
{
    switch (cp) {
    case 0xA4: return "(currency)";
    case 0xA6: return "|";
    case 0xB2: return "^2";
    case 0xB3: return "^3";
    case 0xB9: return "^1";
    case 0xBC: return "1/4";
    case 0xBD: return "1/2";
    case 0xBE: return "3/4";
    case 0xD0: return "D";
    case 0xD7: return "x";
    case 0xDD: return "Y";
    case 0xDE: return "Th";
    case 0xF0: return "d";
    case 0xFD: return "y";
    case 0xFE: return "th";
    }
    return nullptr;
}

// Latin Extended-A (U+0100-U+017F) base letters; '?' marks the ligatures
// handled in ascii_fallback.
const char kLatinExtA[] = "AaAaAaCcCcCcCcDd"
                          "DdEeEeEeEeEeGgGg"
                          "GgGgHhHhIiIiIiIi"
                          "Ii??JjKkkLlLlLlL"
                          "lLlNnNnNnnNnOoOo"
                          "Oo??RrRrRrSsSsSs"
                          "SsTtTtTtUuUuUuUu"
                          "UuUuWwYyYZzZzZzs";

// The ASCII a 2001 reader would expect for a code point above U+00FF: a
// string literal ("" = drop silently), or nullptr when there is none ("[?]").
// Single Latin Extended-A letters come from kLatinExtA in put_cp instead, so
// this returns only constant data (no shared buffer: the bridge will call the
// simplifier from one thread per connection).
const char *ascii_fallback(uint32_t cp)
{
    switch (cp) {
    case 0x0132: return "IJ";
    case 0x0133: return "ij";
    case 0x0152: return "OE";
    case 0x0153: return "oe";
    }
    if (cp >= 0x0300 && cp <= 0x036F) return ""; // combining marks (decomposed accents)
    if (cp >= 0xFE00 && cp <= 0xFE0F) return ""; // variation selectors
    if (cp >= 0x1F3FB && cp <= 0x1F3FF) return ""; // emoji skin-tone modifiers
    switch (cp) {
    case 0x200B: case 0x200C: case 0x200D: case 0x200E: case 0x200F: case 0x2060: case 0xFEFF:
        return ""; // zero-width and direction marks
    case 0x2018: case 0x2019: case 0x201A: case 0x201B: case 0x2032: case 0x02BC: return "'";
    case 0x201C: case 0x201D: case 0x201E: case 0x201F: case 0x2033: return "\"";
    case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2212: return "-";
    case 0x2014: case 0x2015: return "--";
    case 0x2026: return "...";
    case 0x2022: case 0x2023: case 0x2043: case 0x25CF: case 0x25E6: case 0x2219: return "*";
    case 0x2002: case 0x2003: case 0x2004: case 0x2005: case 0x2006: case 0x2007: case 0x2008:
    case 0x2009: case 0x200A: case 0x202F: case 0x205F: case 0x3000: return " ";
    case 0x2039: return "<";
    case 0x203A: return ">";
    case 0x20AC: return "EUR";
    case 0x2122: return "(TM)";
    case 0x2020: return "+";
    case 0x2021: return "++";
    case 0x2030: return "o/oo";
    case 0x0192: return "f";
    case 0x02C6: return "^";
    case 0x02DC: return "~";
    case 0x2190: return "<-";
    case 0x2192: return "->";
    case 0x2194: return "<->";
    case 0x21D2: return "=>";
    case 0x2191: return "^";
    case 0x2193: return "v";
    case 0x2264: return "<=";
    case 0x2265: return ">=";
    case 0x2260: return "!=";
    case 0x2248: return "~";
    case 0x2044: case 0x2215: return "/";
    case 0x2116: return "No.";
    case 0x2713: case 0x2714: return "v";
    }
    return nullptr;
}

// Named references above U+00FF (HTML 4 symbols and punctuation) that pages
// commonly write; their code point goes through the same fallback. Other
// unknown names are left as written.
struct NamedRef {
    const char *name;
    uint32_t cp;
};
const NamedRef kNamedRefs[] = {
    {"apos", 0x27},      {"lsquo", 0x2018},  {"rsquo", 0x2019},  {"sbquo", 0x201A},  {"ldquo", 0x201C},
    {"rdquo", 0x201D},   {"bdquo", 0x201E},  {"ndash", 0x2013},  {"mdash", 0x2014},  {"hellip", 0x2026},
    {"bull", 0x2022},    {"trade", 0x2122},  {"euro", 0x20AC},   {"dagger", 0x2020}, {"Dagger", 0x2021},
    {"permil", 0x2030},  {"lsaquo", 0x2039}, {"rsaquo", 0x203A}, {"prime", 0x2032},  {"Prime", 0x2033},
    {"minus", 0x2212},   {"thinsp", 0x2009}, {"ensp", 0x2002},   {"emsp", 0x2003},   {"zwj", 0x200D},
    {"zwnj", 0x200C},    {"lrm", 0x200E},    {"rlm", 0x200F},    {"larr", 0x2190},   {"rarr", 0x2192},
    {"uarr", 0x2191},    {"darr", 0x2193},   {"harr", 0x2194},   {"rArr", 0x21D2},   {"le", 0x2264},
    {"ge", 0x2265},      {"ne", 0x2260},     {"asymp", 0x2248},  {"frasl", 0x2044},  {"OElig", 0x0152},
    {"oelig", 0x0153},   {"Scaron", 0x0160}, {"scaron", 0x0161}, {"Yuml", 0x0178},   {"fnof", 0x0192},
    {"circ", 0x02C6},    {"tilde", 0x02DC},  {"hearts", 0x2665}, {"check", 0x2713},  {"nbsp", 0xA0},
};

// ------------------------------------------------------------- tokens

struct Attr {
    std::string name, value;
    bool has_value;
};

struct Tag {
    std::string name;
    std::vector<Attr> attrs;
    bool self_closing = false;
    const Attr *find(const char *n) const
    {
        for (auto &a : attrs)
            if (a.name == n) return &a;
        return nullptr;
    }
    std::string val(const char *n) const
    {
        const Attr *a = find(n);
        return a ? a->value : std::string();
    }
};

bool name_ok(const std::string &n)
{
    if (n.empty()) return false;
    for (char ch : n) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (!(is_alnum(c) || c == '-' || c == '_' || c == ':' || c == '.')) return false;
    }
    return true;
}

bool in_list(const std::string &n, const char *const *list)
{
    for (; *list; ++list)
        if (n == *list) return true;
    return false;
}

const char *const kBlockToDiv[] = {"header", "nav",     "main",   "article", "section", "aside", "footer", "figure",
                                   "figcaption", "hgroup", "details", "dialog", "search", nullptr};
const char *const kInlineToSpan[] = {"time", "data", "bdi", "output", nullptr};
const char *const kDropAttrs[] = {"integrity", "crossorigin", "nonce", "loading", "decoding", "fetchpriority",
                                  nullptr};
const char *const kUrlAttrs[] = {"href", "src", "action", "background", "longdesc", "usemap", nullptr};
const char *const kImgConsumed[] = {"src",         "srcset",         "sizes",       "data-src", "data-lazy-src",
                                    "data-original", "data-srcset", "data-lazy-srcset", nullptr};
const char *const kDropLinkRel[] = {"preload",  "modulepreload", "prefetch", "preconnect",
                                    "dns-prefetch", "prerender",  "manifest", nullptr};
// WHATWG 13.2.6.5: these start tags leave foreign content (outside an
// integration point), so an unclosed <svg> cannot swallow the page.
const char *const kBreakout[] = {"b",   "big", "blockquote", "body", "br",  "center", "code", "dd",    "div",
                                 "dl",  "dt",  "em",  "embed", "h1",  "h2",     "h3",   "h4",    "h5",
                                 "h6",  "head", "hr",  "i",    "img", "li",     "listing", "menu", "meta",
                                 "nobr", "ol", "p",   "pre",  "ruby", "s",      "small", "span", "strong",
                                 "strike", "sub", "sup", "table", "tt", "u",    "ul",    "var",  nullptr};

const char kMarker[] = "<!-- sheepstation-simplified -->";
const char kDoctype[] = "<!DOCTYPE HTML PUBLIC \"-//W3C//DTD HTML 4.01 Transitional//EN\">";
const char kMetaCharset[] = "<meta http-equiv=\"Content-Type\" content=\"text/html; charset=iso-8859-1\">";

// The candidates of a srcset attribute (WHATWG "parse a srcset attribute",
// simplified: descriptors are split on whitespace; h and unknown descriptors
// are ignored).
struct Candidate {
    std::string url;
    double w = 0; // width descriptor, 0 if none
    double x = 1; // density descriptor
};

std::vector<Candidate> parse_srcset(const std::string &s)
{
    std::vector<Candidate> out;
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && (is_ws(static_cast<unsigned char>(s[i])) || s[i] == ',')) ++i;
        if (i >= s.size()) break;
        const size_t us = i;
        while (i < s.size() && !is_ws(static_cast<unsigned char>(s[i]))) ++i;
        Candidate c;
        c.url = s.substr(us, i - us);
        bool ended = false;
        while (!c.url.empty() && c.url.back() == ',') { c.url.pop_back(); ended = true; }
        if (!ended) {
            const size_t ds = i;
            while (i < s.size() && s[i] != ',') ++i;
            const std::string desc = s.substr(ds, i - ds);
            size_t k = 0;
            while (k < desc.size()) {
                while (k < desc.size() && is_ws(static_cast<unsigned char>(desc[k]))) ++k;
                const size_t ts = k;
                while (k < desc.size() && !is_ws(static_cast<unsigned char>(desc[k]))) ++k;
                const std::string t = desc.substr(ts, k - ts);
                if (t.size() < 2) continue;
                const char unit = lower_ch(t.back());
                const double v = std::strtod(t.substr(0, t.size() - 1).c_str(), nullptr);
                if (v <= 0) continue;
                if (unit == 'w') c.w = v;
                else if (unit == 'x') c.x = v;
            }
        }
        if (!c.url.empty()) out.push_back(c);
    }
    return out;
}

// ------------------------------------------------------------- simplifier

// An attribute value with its ASCII character references decoded (numeric
// below 0x80, and amp/lt/gt/quot/apos), for rule matching only: the value is
// still written as the page had it. A browser reads "Content-&#83;ecurity-
// Policy" or "pre&#108;oad" as the plain word, so the rules must too.
std::string ascii_refs(const std::string &v)
{
    if (v.find('&') == std::string::npos) return v;
    // The longest reference accepted is "&#x0000;"-sized ("&#00000;" or a
    // 4-letter name plus '&' and ';' fits too): the ';' is looked for only
    // within kRefMax bytes, so a value of nothing but '&' stays linear
    // (an unbounded find per '&' was quadratic: 4 MiB took minutes).
    static const size_t kRefMax = 10;
    std::string o;
    for (size_t k = 0; k < v.size();) {
        if (v[k] == '&') {
            size_t semi = std::string::npos;
            for (size_t j = k + 1; j < v.size() && j <= k + kRefMax; ++j)
                if (v[j] == ';') { semi = j; break; }
            if (semi != std::string::npos) {
                const std::string r = v.substr(k + 1, semi - k - 1);
                long c = -1;
                if (r.size() > 1 && r[0] == '#') {
                    // Strict digits only (no sign, space or "0x" as strtol
                    // would take): what a browser accepts as a reference.
                    const bool hex = r[1] == 'x' || r[1] == 'X';
                    const size_t ds = hex ? 2 : 1;
                    if (r.size() > ds) {
                        c = 0;
                        for (size_t d = ds; d < r.size() && c >= 0; ++d) {
                            const char ch = lower_ch(r[d]);
                            if (is_digit(ch)) c = c * (hex ? 16 : 10) + (ch - '0');
                            else if (hex && ch >= 'a' && ch <= 'f') c = c * 16 + (ch - 'a' + 10);
                            else c = -1;
                        }
                    }
                } else if (r == "amp") c = '&';
                else if (r == "lt") c = '<';
                else if (r == "gt") c = '>';
                else if (r == "quot") c = '"';
                else if (r == "apos") c = '\'';
                if (c > 0 && c < 0x80) {
                    o += char(c);
                    k = semi + 1;
                    continue;
                }
            }
        }
        o += v[k++];
    }
    return o;
}

class Simplifier {
public:
    Simplifier(const std::string &s, size_t start, HtmlCharset cs, const SimplifyOptions &o, SimplifyStats &st)
        : s_(s), i_(start), n_(s.size()), cs_(cs), opts_(o), st_(st)
    {
    }

    bool run(std::string &out, std::string &why)
    {
        while (i_ < n_ && why_.empty()) step();
        if (why_.empty()) finish();
        if (why_.empty() && out_.size() > kHtmlOutMax) why_ = "output-too-large";
        st_.out_peak = out_.size(); // out_ only grows, so this is its peak
        if (!why_.empty()) { why = why_; return false; }
        out.swap(out_);
        return true;
    }

private:
    enum Ctx { TEXT, TEXT_ESC, ATTR, URL_ATTR };
    bool is_attr_ctx(Ctx ctx) const { return ctx == ATTR || ctx == URL_ATTR; }

    const std::string &s_;
    size_t i_, n_;
    HtmlCharset cs_;
    const SimplifyOptions &opts_;
    SimplifyStats &st_;
    std::string out_, why_;
    bool unknown_run_ = false;
    bool banner_done_ = false, frameset_ = false, plaintext_ = false;
    int noscript_ = 0;                           // open <noscript> elements (their content is kept)
    size_t implied_body_at_ = std::string::npos; // output offset of the first body content
    int template_ = 0;                           // <template> nesting (content dropped)
    int foreign_ = 0, integration_ = 0;          // <svg>/<math> nesting; foreignObject/desc/title inside
    bool svg_collect_ = false, svg_titled_ = false;
    std::string svg_text_;                       // the inline SVG's title (raw), else aria-label
    int media_ = 0;                              // <video>/<audio> nesting (content dropped)
    std::string media_kind_, media_src_;
    bool picture_ = false;
    std::vector<Tag> sources_;

    bool dropping() const { return template_ > 0 || foreign_ > 0 || media_ > 0; }

    // The output cap is checked as bytes are written (every page byte in
    // put_chars, every attribute in emit_tag, every raw() block), so out_
    // never holds more than kHtmlOutMax plus one code point's expansion or
    // one tag name: a hostile page cannot make the simplifier buffer several
    // times the cap before it gives up.
    bool over_cap()
    {
        if (out_.size() > kHtmlOutMax && why_.empty()) why_ = "output-too-large";
        return !why_.empty();
    }
    void cap_check() { over_cap(); }

    // Markup the simplifier writes itself (ASCII). A block that would cross
    // the cap is not appended at all.
    void raw(const std::string &m)
    {
        if (out_.size() + m.size() > kHtmlOutMax) {
            if (why_.empty()) why_ = "output-too-large";
            return;
        }
        out_ += m;
        unknown_run_ = false;
    }

    void put_ascii(char c, Ctx ctx)
    {
        if (c == 0) {
            // NUL: dropped in text (WHATWG's tree builder ignores it there) and
            // in URL attributes; in other attribute values it is U+FFFD, so a
            // rule that compared the value (http-equiv, rel) saw the same
            // mismatch a browser would.
            if (ctx == ATTR && !unknown_run_) out_ += "[?]";
            if (ctx == ATTR) unknown_run_ = true;
            return;
        }
        if (is_attr_ctx(ctx) && c == '"') out_ += "&quot;";
        else if (ctx != TEXT && c == '<') out_ += "&lt;";
        else if (ctx != TEXT && c == '>') out_ += "&gt;";
        else out_ += c;
        unknown_run_ = false;
    }

    void put_cp(uint32_t cp, Ctx ctx)
    {
        if (ctx == URL_ATTR) {
            // #80: percent-encode non-ASCII code points as UTF-8 bytes in both
            // path and query (origin HTTPS servers expect UTF-8 IRIs, matching
            // banner()'s original_url), keeping existing %XX escapes intact.
            if (cp == 0) return;
            if (cp < 0x80) {
                put_ascii(char(cp), URL_ATTR);
                return;
            }
            std::string u8;
            put_utf8(u8, cp);
            static const char kHex[] = "0123456789ABCDEF";
            for (unsigned char b : u8) {
                out_ += '%';
                out_ += kHex[b >> 4];
                out_ += kHex[b & 15];
            }
            unknown_run_ = false;
            return;
        }
        if (cp < 0x80) {
            put_ascii(char(cp), ctx == TEXT ? TEXT_ESC : ctx);
            return;
        }
        if (cp < 0xA0) return;  // C1 controls: nothing to show
        if (cp == 0xAD) return; // soft hyphen: invisible
        if (const char *f = latin1_fallback(cp)) {
            // "3½" must read "3 1/2", not "31/2": a fraction right after a
            // digit gets a space first. The output is ASCII, so a second
            // pass leaves it as it is (idempotence).
            if (cp >= 0xBC && cp <= 0xBE && !out_.empty() && is_digit(out_.back())) out_ += ' ';
            ++st_.ascii_fallbacks;
            for (; *f; ++f) put_ascii(*f, ctx == TEXT ? TEXT_ESC : ctx);
            return;
        }
        if (cp <= 0xFF) {
            out_ += '&';
            out_ += kLatin1Names[cp - 0xA0];
            out_ += ';';
            unknown_run_ = false;
            ++st_.entities;
            return;
        }
        if (cp >= 0x0100 && cp <= 0x017F && kLatinExtA[cp - 0x0100] != '?') {
            ++st_.ascii_fallbacks;
            put_ascii(kLatinExtA[cp - 0x0100], ctx);
            return;
        }
        if (const char *f = ascii_fallback(cp)) {
            ++st_.ascii_fallbacks;
            for (; *f; ++f) put_ascii(*f, ctx == TEXT ? TEXT_ESC : ctx);
            return;
        }
        ++st_.unknown;
        if (!unknown_run_) out_ += "[?]";
        unknown_run_ = true;
    }

    // A complete character reference at s[a] ('&'), ending before end.
    // Returns the index after it and handles it, or a when it is not one.
    size_t char_ref(const std::string &s, size_t a, size_t end, Ctx ctx)
    {
        size_t k = a + 1;
        if (k < end && s[k] == '#') {
            ++k;
            const bool hex = k < end && (s[k] == 'x' || s[k] == 'X');
            if (hex) ++k;
            const size_t ds = k;
            uint32_t v = 0;
            while (k < end && (hex ? std::isxdigit(static_cast<unsigned char>(s[k])) != 0 : is_digit(s[k]))) {
                const unsigned d = is_digit(s[k]) ? unsigned(s[k] - '0') : unsigned(lower_ch(s[k]) - 'a' + 10);
                if (v <= 0x10FFFF) v = v * (hex ? 16 : 10) + d;
                ++k;
            }
            if (k == ds || k >= end || s[k] != ';') return a;
            ++k;
            if (v == 0 || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) v = 0xFFFD;
            if (v >= 0x80 && v <= 0x9F) v = kCp1252[v - 0x80];
            if (v < 0x80) {
                out_.append(s, a, k - a); // ASCII references stay as written
                unknown_run_ = false;
            } else {
                put_cp(v, ctx);
            }
            return k;
        }
        const size_t ns = k;
        while (k < end && k - ns <= 32 && is_alnum(static_cast<unsigned char>(s[k]))) ++k;
        if (k == ns || !is_alpha(static_cast<unsigned char>(s[ns])) || k >= end || s[k] != ';') return a;
        const std::string name = s.substr(ns, k - ns);
        ++k;
        for (const NamedRef &r : kNamedRefs) {
            if (name == r.name) {
                if (r.cp == 0x27) raw("&#39;");
                else put_cp(r.cp, ctx);
                return k;
            }
        }
        // A Latin-1 name MacRoman cannot draw (&frac12;) gets the same ASCII
        // as the character itself, so a page's spelling does not matter.
        for (uint32_t i = 0; i < 96; ++i) {
            if ((ctx == URL_ATTR || latin1_fallback(0xA0 + i)) && name == kLatin1Names[i]) {
                put_cp(0xA0 + i, ctx);
                return k;
            }
        }
        out_.append(s, a, k - a); // another Latin-1 name or an unknown one: as written
        unknown_run_ = false;
        return k;
    }

    // Writes s[a, b) (page bytes in the document charset) as ASCII.
    void put_chars(const std::string &s, size_t a, size_t b, Ctx ctx, bool refs = true)
    {
        for (size_t k = a; k < b;) {
            if (out_.size() > kHtmlOutMax) { cap_check(); return; } // per byte: bounded growth
            const unsigned char c = static_cast<unsigned char>(s[k]);
            if (c == '&' && refs) {
                const size_t e = char_ref(s, k, b, ctx);
                if (e != k) { k = e; continue; }
                out_ += "&amp;";
                unknown_run_ = false;
                ++k;
                continue;
            }
            if (c < 0x80) {
                put_ascii(char(c), ctx);
                ++k;
                continue;
            }
            uint32_t cp;
            if (cs_ == HtmlCharset::utf8) {
                const Cp d = next_utf8(s, k, b);
                cp = d.cp;
                k = d.next;
            } else {
                cp = c >= 0xA0 ? c : kCp1252[c - 0x80];
                ++k;
            }
            put_cp(cp, ctx);
        }
        cap_check();
    }

    void put_attr_value(const std::string &v, bool style = false)
    {
        out_ += "=\"";
        const size_t start = out_.size();
        put_chars(v, 0, v.size(), ATTR);
        // Reduce the encoded spelling so a second pass sees the same
        // delimiters even after replacement of invalid bytes. A surviving
        // HTML reference can hide a quote or semicolon, so skip that case.
        if (style && !over_cap() && out_.find('&', start) == std::string::npos) {
            std::string reduced;
            if (css_reduce(out_.substr(start), true, reduced))
                out_.replace(start, std::string::npos, reduced);
        }
        out_ += '"';
    }

    void put_url_attr_value(const std::string &v)
    {
        out_ += "=\"";
        put_chars(v, 0, v.size(), URL_ATTR);
        out_ += '"';
    }

    void put_attribute(const Attr &a)
    {
        out_ += ' ';
        out_ += a.name;
        if (a.has_value) {
            if (in_list(a.name, kUrlAttrs)) put_url_attr_value(a.value);
            else put_attr_value(a.value, a.name == "style");
        }
    }

    bool attr_dropped(const std::string &n) const
    {
        if (n.size() > 2 && n[0] == 'o' && n[1] == 'n') return true; // on* event handlers
        return in_list(n, kDropAttrs) || !name_ok(n);
    }

    void emit_tag(const std::string &name, const Tag &t, const char *const *skip = nullptr)
    {
        out_ += '<';
        out_ += name;
        for (auto &a : t.attrs) {
            if (over_cap()) return;
            if (attr_dropped(a.name) || (skip && in_list(a.name, skip))) continue;
            put_attribute(a);
        }
        out_ += '>';
        unknown_run_ = false;
        cap_check();
    }

    // ---- banner

    std::string banner() const
    {
        std::string b = kMarker;
        b += "<table width=\"100%\" border=\"0\" cellspacing=\"0\" cellpadding=\"3\" bgcolor=\"#e8e8e8\"><tr><td>"
             "<font size=\"-1\">Simplified by SheepStation";
        if (!opts_.original_url.empty()) {
            b += " &middot; <a href=\"";
            static const char kHex[] = "0123456789ABCDEF";
            for (unsigned char c : opts_.original_url) {
                if (c == '&') b += "&amp;";
                else if (c == '"') b += "&quot;";
                else if (c == '<') b += "&lt;";
                else if (c == '>') b += "&gt;";
                else if (c <= 0x20 || c >= 0x7F) { b += '%'; b += kHex[c >> 4]; b += kHex[c & 15]; }
                else b += char(c);
            }
            b += "\">View original</a>";
        }
        b += "</font></td></tr></table>\n";
        return b;
    }

    // Whether a page was already simplified is decided out of band
    // (opts.banner), never from the page: a marker string inside a script or a
    // comment the page wrote itself must not hide "View original".
    bool banner_wanted() const { return opts_.banner && !banner_done_ && !frameset_; }

    // The first body content (text that is not whitespace, or a start tag that
    // cannot live in <head>) marks where a page without <body> gets its banner.
    void note_body_content()
    {
        if (implied_body_at_ == std::string::npos) implied_body_at_ = out_.size();
    }

    // ---- text

    void text(size_t a, size_t b)
    {
        if (foreign_ > 0) {
            if (svg_collect_) svg_text_.append(s_, a, b - a);
            return;
        }
        if (dropping()) return;
        if (picture_) {
            // only whitespace belongs in <picture>; anything else is still content
            bool ws = true;
            for (size_t k = a; k < b && ws; ++k) ws = is_ws(static_cast<unsigned char>(s_[k]));
            if (ws) return;
        }
        for (size_t k = a; k < b; ++k) {
            if (!is_ws(static_cast<unsigned char>(s_[k])) && s_[k] != 0) { note_body_content(); break; }
        }
        put_chars(s_, a, b, TEXT);
    }

    // ---- tokenizer

    // Parses a tag from s_[p] (the first name character) to its '>'. Returns
    // false at EOF: WHATWG discards a tag that EOF interrupts.
    bool parse_tag(size_t &p, Tag &t) const
    {
        const size_t ns = p;
        while (p < n_ && !is_ws(static_cast<unsigned char>(s_[p])) && s_[p] != '/' && s_[p] != '>') ++p;
        t.name = lower_ascii(s_.substr(ns, p - ns));
        for (;;) {
            while (p < n_ && (is_ws(static_cast<unsigned char>(s_[p])) || s_[p] == '/')) {
                if (s_[p] == '/' && p + 1 < n_ && s_[p + 1] == '>') t.self_closing = true;
                ++p;
            }
            if (p >= n_) return false;
            if (s_[p] == '>') { ++p; return true; }
            const size_t as = p++; // a leading '=' belongs to the name
            while (p < n_ && !is_ws(static_cast<unsigned char>(s_[p])) && s_[p] != '/' && s_[p] != '>' && s_[p] != '=')
                ++p;
            Attr a{lower_ascii(s_.substr(as, p - as)), std::string(), false};
            while (p < n_ && is_ws(static_cast<unsigned char>(s_[p]))) ++p;
            if (p < n_ && s_[p] == '=') {
                ++p;
                while (p < n_ && is_ws(static_cast<unsigned char>(s_[p]))) ++p;
                if (p >= n_) return false;
                if (s_[p] == '"' || s_[p] == '\'') {
                    const char q = s_[p++];
                    const size_t e = s_.find(q, p);
                    if (e == std::string::npos) return false;
                    a.value = s_.substr(p, e - p);
                    p = e + 1;
                } else {
                    const size_t vs = p;
                    while (p < n_ && !is_ws(static_cast<unsigned char>(s_[p])) && s_[p] != '>') ++p;
                    a.value = s_.substr(vs, p - vs);
                }
                a.has_value = true;
            }
            // A duplicate: the first wins. Past kHtmlAttrMax attributes the
            // rest are parsed but dropped, so the duplicate scan costs at most
            // kHtmlAttrMax compares per attribute (it was quadratic).
            if (t.attrs.size() < kHtmlAttrMax && !t.find(a.name.c_str())) t.attrs.push_back(a);
        }
    }

    // "</name" followed by whitespace, '/' or '>' at p (an appropriate end tag).
    bool end_tag_at(size_t p, const char *name) const
    {
        const size_t len = std::strlen(name);
        if (p + 2 + len >= n_ || s_[p] != '<' || s_[p + 1] != '/' || !starts_ci(s_, p + 2, name)) return false;
        const unsigned char c = static_cast<unsigned char>(s_[p + 2 + len]);
        return is_ws(c) || c == '/' || c == '>';
    }

    // RAWTEXT/RCDATA: the content ends at the first appropriate end tag.
    size_t rawtext_end(size_t p, const char *name) const
    {
        for (;;) {
            p = s_.find("</", p);
            if (p == std::string::npos) return n_;
            if (end_tag_at(p, name)) return p;
            p += 2;
        }
    }

    // Script data (WHATWG 13.2.5.4 and 13.2.5.15-13.2.5.31): where the
    // script's end tag starts. Inside "<!--" a "<script" opens the double-
    // escaped state, where "</script" does not end the element.
    size_t script_end(size_t p) const
    {
        enum { DATA, ESC, ESC_DASH, ESC_DASH_DASH, DBL, DBL_DASH, DBL_DASH_DASH } st = DATA;
        while (p < n_) {
            const char c = s_[p];
            switch (st) {
            case DATA:
                if (c == '<') {
                    if (end_tag_at(p, "script")) return p;
                    if (s_.compare(p, 4, "<!--") == 0) { st = ESC_DASH_DASH; p += 4; continue; }
                }
                break;
            case ESC: case ESC_DASH: case ESC_DASH_DASH:
                if (c == '-') st = st == ESC ? ESC_DASH : ESC_DASH_DASH;
                else if (c == '>' && st == ESC_DASH_DASH) st = DATA;
                else if (c == '<') {
                    if (end_tag_at(p, "script")) return p;
                    st = ESC;
                    if (starts_ci(s_, p + 1, "script") && p + 7 < n_) {
                        const unsigned char t = static_cast<unsigned char>(s_[p + 7]);
                        if (is_ws(t) || t == '/' || t == '>') { st = DBL; p += 7; continue; }
                    }
                } else st = ESC;
                break;
            case DBL: case DBL_DASH: case DBL_DASH_DASH:
                if (c == '-') st = st == DBL ? DBL_DASH : DBL_DASH_DASH;
                else if (c == '>' && st == DBL_DASH_DASH) st = DATA;
                else if (c == '<') {
                    st = DBL;
                    if (p + 8 < n_ && s_[p + 1] == '/' && starts_ci(s_, p + 2, "script")) {
                        const unsigned char t = static_cast<unsigned char>(s_[p + 8]);
                        if (is_ws(t) || t == '/' || t == '>') { st = ESC; p += 8; continue; }
                    }
                } else st = DBL;
                break;
            }
            ++p;
        }
        return n_;
    }

    void step()
    {
        if (plaintext_) {
            text(i_, n_);
            i_ = n_;
            return;
        }
        size_t lt = s_.find('<', i_);
        if (lt == std::string::npos) lt = n_;
        if (lt > i_) text(i_, lt);
        i_ = lt;
        if (i_ >= n_) return;
        const unsigned char c = i_ + 1 < n_ ? static_cast<unsigned char>(s_[i_ + 1]) : 0;
        if (c == '!') markup_declaration();
        else if (c == '/') end_tag_open();
        else if (c == '?') bogus_comment(i_ + 1);
        else if (is_alpha(c)) start_tag_open();
        else { lone_lt(); ++i_; }
    }

    void lone_lt()
    {
        if (dropping()) return;
        note_body_content();
        raw("&lt;");
    }

    void bogus_comment(size_t p)
    {
        const size_t e = s_.find('>', p);
        i_ = e == std::string::npos ? n_ : e + 1;
    }

    void markup_declaration()
    {
        if (s_.compare(i_, 4, "<!--") == 0) {
            size_t p = i_ + 4, end;
            if (p < n_ && s_[p] == '>') end = p + 1; // "<!-->" (abrupt empty comment)
            else if (s_.compare(p, 2, "->") == 0) end = p + 2;
            else {
                // One forward scan to the first "-->" or "--!>": searching for
                // each separately ran to EOF for every comment that lacked the
                // other form, which was quadratic in the number of comments.
                end = n_;
                for (size_t q = s_.find("--", p); q != std::string::npos; q = s_.find("--", q + 1)) {
                    if (q + 2 < n_ && s_[q + 2] == '>') { end = q + 3; break; }
                    if (q + 3 < n_ && s_[q + 2] == '!' && s_[q + 3] == '>') { end = q + 4; break; }
                }
            }
            if (!dropping() && s_.compare(i_, end - i_, kMarker) == 0) raw(kMarker);
            i_ = end;
            return;
        }
        if (foreign_ > 0 && s_.compare(i_, 9, "<![CDATA[") == 0) {
            const size_t e = s_.find("]]>", i_ + 9);
            if (svg_collect_) svg_text_.append(s_, i_ + 9, (e == std::string::npos ? n_ : e) - (i_ + 9));
            i_ = e == std::string::npos ? n_ : e + 3;
            return;
        }
        if (starts_ci(s_, i_ + 2, "doctype")) {
            if (!dropping()) raw(kDoctype);
        }
        bogus_comment(i_ + 2);
    }

    void end_tag_open()
    {
        if (i_ + 2 >= n_) { // "</" at EOF is text
            if (!dropping()) raw("&lt;/");
            i_ = n_;
            return;
        }
        const unsigned char c = static_cast<unsigned char>(s_[i_ + 2]);
        if (c == '>') { i_ += 3; return; } // "</>" is ignored
        if (!is_alpha(c)) { bogus_comment(i_ + 2); return; }
        size_t p = i_ + 2;
        Tag t;
        if (!parse_tag(p, t)) { i_ = n_; return; }
        i_ = p;
        end_tag(t);
    }

    void start_tag_open()
    {
        size_t p = i_ + 1;
        Tag t;
        if (!parse_tag(p, t)) { i_ = n_; return; }
        i_ = p;
        start_tag(t);
    }

    bool nest(int &depth)
    {
        if (++depth > kHtmlNestMax) {
            why_ = "nesting";
            return false;
        }
        return true;
    }

    // The tokenizer state switch a start tag causes in the HTML namespace
    // (the tree builder's job in WHATWG, done here for the elements it
    // affects). keep: whether the element's content is written.
    void content_model(const std::string &name, bool keep)
    {
        keep = keep && !dropping();
        size_t e = i_;
        if (name == "script") {
            i_ = script_end(i_);
            return;
        } else if (name == "style") {
            e = rawtext_end(i_, "style");
            if (keep) style_content(i_, e);
        } else if (name == "title" || name == "textarea") {
            // RCDATA: references are decoded, so "&lt;" shows the same '<' and
            // a browser that does not know RCDATA cannot see a tag in it.
            e = rawtext_end(i_, name.c_str());
            if (keep) put_chars(s_, i_, e, TEXT_ESC);
        } else if (name == "iframe" || name == "noembed" || name == "noframes") {
            // Fallback content is DROPPED: Navigator 4 has no <iframe> and
            // renders iframe fallback as live markup, so verbatim RAWTEXT here
            // would turn "<iframe><script>...</script></iframe>" into a running
            // script. noembed/noframes content only shows where embed/frames
            // are unsupported, which is not these browsers.
            // The start and end tags themselves are kept.
            e = rawtext_end(i_, name.c_str());
        } else if (name == "xmp") {
            // Navigator 4 and IE 5 show <xmp> content literally, so it stays
            // as text (encoded for the charset only).
            e = rawtext_end(i_, name.c_str());
            if (keep) put_chars(s_, i_, e, TEXT, false);
        } else if (name == "plaintext") {
            plaintext_ = keep;
            if (!keep) i_ = n_;
            return;
        } else {
            return;
        }
        // Unterminated at EOF: close it, so nothing written later (the banner)
        // lands inside the raw text.
        if (keep && e == n_) raw("</" + name + ">");
        i_ = e;
    }

    void style_content(size_t a, size_t b)
    {
        std::string u8;
        for (size_t k = a; k < b; ++k) {
            const unsigned char c = static_cast<unsigned char>(s_[k]);
            if (c == 0) continue; // NUL: dropped here as everywhere (css_escape_body would keep it)
            if (c < 0x80 || cs_ == HtmlCharset::utf8) u8 += char(c);
            else put_utf8(u8, c >= 0xA0 ? c : kCp1252[c - 0x80]);
        }
        std::string esc, why;
        CssEscapeStats cst;
        if (css_escape_body(u8, "text/css; charset=utf-8", esc, cst, why)) u8.swap(esc);
        if (!why.empty()) {
            why_ = "style:" + why;
            return;
        }
        std::string reduced;
        raw(css_reduce(u8, false, reduced) ? reduced : u8);
    }

    void start_tag(Tag &t)
    {
        const std::string &name = t.name;
        if (foreign_ > 0) {
            if (integration_ == 0 && (in_list(name, kBreakout) ||
                                      (name == "font" && (t.find("color") || t.find("face") || t.find("size"))))) {
                close_foreign();
            } else {
                // Inside an integration point the tags are HTML, so <script>,
                // <style>, <title>... switch the tokenizer exactly as in HTML
                // (content still dropped); otherwise "</svg>" inside a script
                // string would end the SVG and leak the rest as markup.
                const bool html_ns = integration_ > 0;
                if ((name == "svg" || name == "math") && !t.self_closing && !nest(foreign_)) return;
                if (html_ns && name != "svg" && name != "math") content_model(name, false);
                if ((name == "foreignobject" || name == "desc" || name == "title") && !t.self_closing) {
                    ++integration_;
                    if (name == "title" && foreign_ == 1 && integration_ == 1 && !svg_titled_) {
                        svg_collect_ = true;
                        svg_titled_ = true;
                        svg_text_.clear();
                    }
                }
                return; // foreign content: no tokenizer switch, nothing written
            }
        }
        if (template_ > 0) {
            if (name == "template" && !nest(template_)) return;
            content_model(name, false);
            return;
        }
        if (media_ > 0) {
            if (name == "source" && media_src_.empty()) media_src_ = t.val("src");
            if ((name == "video" || name == "audio") && !nest(media_)) return;
            content_model(name, false);
            return;
        }
        // An unclosed <picture> ends at the first tag that cannot belong to
        // it, so its whitespace rule cannot outlive it.
        if (picture_ && name != "source" && name != "img") { picture_ = false; sources_.clear(); }
        if (name == "script") { ++st_.scripts; content_model(name, false); return; }
        if (name == "template") { ++st_.scripts; nest(template_); return; }
        if (name == "noscript") { ++noscript_; return; } // scripting is off: keep the content, lose the tag
        // An <iframe> in <noscript> is a tracker fallback (the Google Tag
        // Manager pattern); promoting it would make it live in IE 5.
        if (name == "iframe" && noscript_ > 0) { content_model(name, false); return; }
        if (name == "svg" || name == "math") {
            if (t.self_closing) return;
            svg_text_ = name == "svg" ? t.val("aria-label") : std::string();
            svg_titled_ = svg_collect_ = false;
            integration_ = 0;
            nest(foreign_);
            return;
        }
        if (name == "picture") { picture_ = true; sources_.clear(); return; }
        if (name == "source") { if (picture_) sources_.push_back(t); return; }
        if (name == "img") { note_body_content(); image(t); return; }
        if (name == "video" || name == "audio") {
            media_kind_ = name;
            media_src_ = t.val("src");
            nest(media_);
            return;
        }
        if (name == "link") {
            const std::string rel = " " + lower_ascii(ascii_refs(t.val("rel"))) + " ";
            for (const char *const *r = kDropLinkRel; *r; ++r) {
                for (size_t p = 0; p < rel.size(); ++p) {
                    if (!is_ws(static_cast<unsigned char>(rel[p]))) continue;
                    const size_t len = std::strlen(*r);
                    if (rel.compare(p + 1, len, *r) == 0 && p + 1 + len < rel.size() &&
                        is_ws(static_cast<unsigned char>(rel[p + 1 + len])))
                        return;
                }
            }
            emit_tag(name, t);
            return;
        }
        if (name == "meta") {
            const std::string he = lower_ascii(trim(ascii_refs(t.val("http-equiv"))));
            if (he == "content-security-policy" || he == "content-security-policy-report-only") return;
            if (t.find("charset") || he == "content-type") { raw(kMetaCharset); return; }
            emit_tag(name, t);
            return;
        }
        if (name == "frameset") frameset_ = true;
        if (!name_ok(name) || name.find('-') != std::string::npos) {
            note_body_content(); // custom elements (and unusable names) unwrap
            return;
        }
        static const char *const kHeadish[] = {"html", "head", "title", "base", "basefont", "bgsound", "style",
                                               "frameset", "frame", "noframes", nullptr};
        if (name != "body" && !in_list(name, kHeadish)) note_body_content();
        if (in_list(name, kBlockToDiv)) { ++st_.renamed; emit_tag("div", t); }
        else if (name == "summary") { ++st_.renamed; emit_tag("div", t); raw("<b>"); }
        else if (name == "mark") { ++st_.renamed; emit_tag("b", t); }
        else if (in_list(name, kInlineToSpan)) { ++st_.renamed; emit_tag("span", t); }
        else emit_tag(name, t);
        if (name == "body" && banner_wanted()) {
            raw(banner());
            banner_done_ = true;
        }
        content_model(name, true);
    }

    void end_tag(const Tag &t)
    {
        const std::string &name = t.name;
        if (foreign_ > 0) {
            if (name == "svg" || name == "math") {
                if (--foreign_ == 0) close_foreign();
            } else if ((name == "foreignobject" || name == "desc" || name == "title") && integration_ > 0) {
                --integration_;
                if (name == "title") svg_collect_ = false;
            }
            return;
        }
        if (template_ > 0) { if (name == "template") --template_; return; }
        if (media_ > 0) {
            if ((name == "video" || name == "audio") && --media_ == 0) close_media();
            return;
        }
        if (name == "noscript") { if (noscript_ > 0) --noscript_; return; }
        // An unclosed <noscript> must not drop every later iframe: the body
        // end closes whatever is still open.
        if (name == "body") noscript_ = 0;
        if (name == "iframe" && noscript_ > 0) return; // its start tag was dropped too
        if (name == "script" || name == "template" || name == "svg" || name == "math" ||
            name == "source" || name == "video" || name == "audio")
            return;
        if (name == "picture") { picture_ = false; sources_.clear(); return; }
        if (!name_ok(name) || name.find('-') != std::string::npos) return;
        if (in_list(name, kBlockToDiv)) raw("</div>");
        else if (name == "summary") raw("</b></div>");
        else if (name == "mark") raw("</b>");
        else if (in_list(name, kInlineToSpan)) raw("</span>");
        else raw("</" + name + ">");
    }

    void close_foreign()
    {
        foreign_ = integration_ = 0;
        svg_collect_ = false;
        const std::string t = trim(svg_text_);
        svg_text_.clear();
        if (template_ > 0 || media_ > 0 || t.empty()) return;
        note_body_content();
        put_chars(t, 0, t.size(), TEXT_ESC);
    }

    void close_media()
    {
        if (media_src_.empty()) return;
        note_body_content();
        out_ += "<a href";
        put_url_attr_value(media_src_);
        raw(media_kind_ == "audio" ? ">[Audio]</a>" : ">[Video]</a>");
        media_src_.clear();
    }

    // ---- images

    void image(const Tag &t)
    {
        std::string src = t.val("src");
        const std::string ls = lower_ascii(trim(src));
        if (ls.empty() || ls.compare(0, 5, "data:") == 0) {
            for (const char *k : {"data-src", "data-lazy-src", "data-original"}) {
                const std::string v = trim(t.val(k));
                if (!v.empty()) { src = v; break; }
            }
        }
        std::string url;
        int rank = 0;
        // <picture>: the first <source> that offers a classic image wins.
        for (const Tag &so : sources_) {
            const std::string type = lower_ascii(trim(ascii_refs(so.val("type"))));
            std::string set = so.val("srcset");
            if (set.empty()) set = so.val("data-srcset");
            int r = 0;
            const std::string u = html_pick_srcset(set, opts_.max_image_width, &r);
            if (u.empty()) continue;
            if (!type.empty()) {
                if (type != "image/jpeg" && type != "image/jpg" && type != "image/png" && type != "image/gif") continue;
                r = 2;
            } else if (r < 2) {
                continue;
            }
            url = u;
            rank = r;
            break;
        }
        if (url.empty()) {
            std::string set = t.val("srcset");
            if (set.empty()) set = t.val("data-srcset");
            // WHATWG "update the source set": without width descriptors, src
            // is the 1x candidate (unless srcset names one), so a small 1x src
            // beats a 2x candidate that would exceed max_image_width.
            const std::string tsrc = trim(src);
            if (!tsrc.empty() && !set.empty()) {
                bool w = false, one = false;
                for (const Candidate &c : parse_srcset(set)) {
                    if (c.w > 0) w = true;
                    else if (c.x == 1) one = true;
                }
                if (!w && !one) set = tsrc + " 1x, " + set;
            }
            int r = 0;
            const std::string u = html_pick_srcset(set, opts_.max_image_width, &r);
            const int sr = html_image_rank(trim(src));
            if (!u.empty() && r >= sr) { url = u; rank = r; }
            else { url = trim(src); rank = sr; }
        }
        if (rank == 0 && opts_.images_convertible) convertible_image(t, src, url, rank);
        sources_.clear();
        const bool in_picture = picture_;
        picture_ = false; // one <img> per <picture>: whatever follows is ordinary content
        if (rank == 0) {
            ++st_.images_to_alt;
            const std::string alt = t.val("alt");
            put_chars(alt, 0, alt.size(), TEXT_ESC);
            return;
        }
        if (url != t.val("src") || t.find("srcset") || in_picture) ++st_.images;
        out_ += "<img src";
        put_url_attr_value(url);
        emit_tag_attrs(t);
    }

    // #47 slice 5: nothing classic or unknown is on offer, and the bridge
    // converts WebP/AVIF responses, so keep one of those rather than the alt
    // text (SimplifyOptions::images_convertible says the order). Sets url and
    // rank (1, like an unknown format) only when a candidate is found.
    void convertible_image(const Tag &t, const std::string &src, std::string &url, int &rank) const
    {
        std::string set = t.val("srcset");
        if (set.empty()) set = t.val("data-srcset");
        bool widths = false;
        for (const Candidate &c : parse_srcset(set)) widths |= c.w > 0;
        // With width descriptors the width rule decides; without them src is
        // the 1x candidate and goes first (as in image()).
        std::string u = widths ? html_pick_convertible(set, opts_.max_image_width) : std::string();
        if (u.empty() && html_image_convertible(trim(src))) u = trim(src);
        if (u.empty() && !widths) u = html_pick_convertible(set, opts_.max_image_width);
        for (const Tag &so : sources_) {
            if (!u.empty()) break;
            const std::string type = lower_ascii(trim(ascii_refs(so.val("type"))));
            const bool typed = type == "image/webp" || type == "image/avif";
            if (!typed && !type.empty()) continue;
            std::string ss = so.val("srcset");
            if (ss.empty()) ss = so.val("data-srcset");
            u = html_pick_convertible(ss, opts_.max_image_width, typed);
        }
        if (u.empty()) return;
        url = u;
        rank = 1;
    }

    void emit_tag_attrs(const Tag &t)
    {
        for (auto &a : t.attrs) {
            if (over_cap()) return;
            if (attr_dropped(a.name) || in_list(a.name, kImgConsumed)) continue;
            put_attribute(a);
        }
        out_ += '>';
        unknown_run_ = false;
        cap_check();
    }

    void finish()
    {
        if (foreign_ > 0) close_foreign();
        if (media_ > 0) { media_ = 0; close_media(); }
        if (banner_wanted()) {
            const size_t at = implied_body_at_ == std::string::npos ? out_.size() : implied_body_at_;
            out_.insert(at, banner());
            banner_done_ = true;
            cap_check();
        }
    }
};

// <meta charset> or <meta http-equiv=Content-Type content="...charset=...">
// in the first 1024 bytes (a reduced WHATWG prescan: comments skipped, the
// first meta that names a charset wins).
std::string prescan_charset(const std::string &body)
{
    const size_t lim = body.size() < 1024 ? body.size() : 1024;
    for (size_t p = 0; p < lim; ++p) {
        if (body.compare(p, 4, "<!--") == 0) {
            const size_t e = body.find("-->", p + 4);
            if (e == std::string::npos) return {};
            p = e + 2;
            continue;
        }
        if (!starts_ci(body, p, "<meta") || p + 5 >= body.size() ||
            !(is_ws(static_cast<unsigned char>(body[p + 5])) || body[p + 5] == '/'))
            continue;
        // A tiny attribute reader (the full one lives in Simplifier).
        size_t q = p + 5;
        std::string charset, he, content;
        while (q < body.size() && body[q] != '>') {
            while (q < body.size() && (is_ws(static_cast<unsigned char>(body[q])) || body[q] == '/')) ++q;
            const size_t ns = q;
            while (q < body.size() && !is_ws(static_cast<unsigned char>(body[q])) && body[q] != '=' &&
                   body[q] != '>' && body[q] != '/')
                ++q;
            const std::string an = lower_ascii(body.substr(ns, q - ns));
            std::string av;
            while (q < body.size() && is_ws(static_cast<unsigned char>(body[q]))) ++q;
            if (q < body.size() && body[q] == '=') {
                ++q;
                while (q < body.size() && is_ws(static_cast<unsigned char>(body[q]))) ++q;
                if (q < body.size() && (body[q] == '"' || body[q] == '\'')) {
                    const char qc = body[q++];
                    const size_t e = body.find(qc, q);
                    if (e == std::string::npos) return {};
                    av = body.substr(q, e - q);
                    q = e + 1;
                } else {
                    const size_t vs = q;
                    while (q < body.size() && !is_ws(static_cast<unsigned char>(body[q])) && body[q] != '>') ++q;
                    av = body.substr(vs, q - vs);
                }
            }
            if (an.empty() && q < body.size() && body[q] != '>') ++q;
            if (an == "charset") charset = av;
            else if (an == "http-equiv") he = lower_ascii(trim(av));
            else if (an == "content") content = av;
        }
        if (!charset.empty()) return trim(charset);
        if (he == "content-type") {
            const std::string lc = lower_ascii(content);
            const size_t c = lc.find("charset");
            if (c == std::string::npos) continue;
            size_t k = c + 7;
            while (k < lc.size() && is_ws(static_cast<unsigned char>(lc[k]))) ++k;
            if (k >= lc.size() || lc[k] != '=') continue;
            ++k;
            while (k < lc.size() && is_ws(static_cast<unsigned char>(lc[k]))) ++k;
            if (k < lc.size() && (lc[k] == '"' || lc[k] == '\'')) ++k;
            const size_t vs = k;
            while (k < lc.size() && !is_ws(static_cast<unsigned char>(lc[k])) && lc[k] != ';' && lc[k] != '"' &&
                   lc[k] != '\'')
                ++k;
            if (k > vs) return lc.substr(vs, k - vs);
        }
        p = q;
    }
    return {};
}

} // namespace

HtmlCharset html_charset_from_label(const std::string &label)
{
    const std::string l = lower_ascii(trim(label));
    static const char *const kUtf8[] = {"utf-8", "utf8", "unicode-1-1-utf-8", "unicode11utf8",
                                        "unicode20utf8", "x-unicode20utf8", nullptr};
    static const char *const k1252[] = {"windows-1252", "ansi_x3.4-1968", "ascii", "cp1252", "cp819",
                                        "csisolatin1", "ibm819", "iso-8859-1", "iso-ir-100", "iso8859-1",
                                        "iso88591", "iso_8859-1", "iso_8859-1:1987", "l1", "latin1",
                                        "us-ascii", "x-cp1252", nullptr};
    if (in_list(l, kUtf8)) return HtmlCharset::utf8;
    if (in_list(l, k1252)) return HtmlCharset::windows1252;
    return HtmlCharset::unsupported;
}

HtmlCharset html_decode_choice(const std::string &body, const std::string &charset_label, bool &bom,
                               std::string &why)
{
    bom = false;
    if (body.compare(0, 3, "\xEF\xBB\xBF") == 0) { bom = true; return HtmlCharset::utf8; }
    if (body.compare(0, 2, "\xFE\xFF") == 0 || body.compare(0, 2, "\xFF\xFE") == 0) {
        why = "utf-16-bom";
        return HtmlCharset::unsupported;
    }
    if (!trim(charset_label).empty()) {
        const HtmlCharset c = html_charset_from_label(charset_label);
        if (c == HtmlCharset::unsupported) why = "charset";
        return c;
    }
    const std::string meta = lower_ascii(prescan_charset(body));
    if (!meta.empty()) {
        // WHATWG prescan: a meta naming UTF-16 means UTF-8 (the bytes are ASCII-compatible).
        if (meta == "utf-16" || meta == "utf-16le" || meta == "utf-16be") return HtmlCharset::utf8;
        const HtmlCharset c = html_charset_from_label(meta);
        if (c == HtmlCharset::unsupported) why = "meta-charset";
        return c;
    }
    return valid_utf8(body) ? HtmlCharset::utf8 : HtmlCharset::windows1252;
}

int html_image_rank(const std::string &url)
{
    const std::string u = lower_ascii(trim(url));
    if (u.empty() || u.compare(0, 5, "data:") == 0) return 0; // no 2001 browser reads data: URLs
    const size_t qpos = u.find_first_of("?#");
    const std::string path = u.substr(0, qpos);
    const std::string query = qpos == std::string::npos ? std::string() : u.substr(qpos);
    const size_t slash = path.rfind('/');
    const size_t dot = path.rfind('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        const std::string ext = path.substr(dot + 1);
        static const char *const kClassic[] = {"jpg", "jpeg", "jpe", "jfif", "png", "gif", nullptr};
        static const char *const kModern[] = {"webp", "avif", "svg", "svgz", "heic", "heif", "jxl", "jp2", nullptr};
        if (in_list(ext, kClassic)) return 2;
        if (in_list(ext, kModern)) return 0;
    }
    // Extension-less renderers that serve SVG (Wikimedia's math images:
    // /media/math/render/svg/<hash>).
    if (path.find("/svg/") != std::string::npos) return 0;
    for (const char *m : {"fm=webp", "fm=avif", "format=webp", "format=avif", "f=webp", "f=avif"})
        if (query.find(m) != std::string::npos) return 0;
    for (const char *c : {"fm=jpg", "fm=png", "fm=gif", "format=jpg", "format=jpeg", "format=png", "format=gif"})
        if (query.find(c) != std::string::npos) return 2;
    return 1;
}

bool html_image_convertible(const std::string &url)
{
    const std::string u = lower_ascii(trim(url));
    if (u.empty() || u.compare(0, 5, "data:") == 0) return false;
    const size_t qpos = u.find_first_of("?#");
    const std::string path = u.substr(0, qpos);
    const std::string query = qpos == std::string::npos ? std::string() : u.substr(qpos);
    const size_t slash = path.rfind('/');
    const size_t dot = path.rfind('.');
    if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
        const std::string ext = path.substr(dot + 1);
        if (ext == "webp" || ext == "avif") return true;
        // An extension html_image_rank knows says what the URL is: a query
        // cannot turn a ".svg" (or a ".jpg") into WebP.
        static const char *const kKnown[] = {"jpg", "jpeg", "jpe", "jfif", "png", "gif", "svg", "svgz",
                                             "heic", "heif", "jxl", "jp2", nullptr};
        if (in_list(ext, kKnown)) return false;
    }
    if (path.find("/svg/") != std::string::npos) return false;
    // Whole query parameters only: fm=, format= or f= with the value webp or
    // avif, so "?ref=webpage" or "?xf=webp" never count. query is lower case
    // and starts with '?' (a '#' ends it).
    if (query.empty() || query[0] != '?') return false;
    size_t p = 1;
    while (p <= query.size()) {
        size_t e = query.find_first_of("&#", p);
        if (e == std::string::npos) e = query.size();
        std::string kv = query.substr(p, e - p);
        // Attribute values reach here undecoded, so "&amp;" separates too.
        if (kv.compare(0, 4, "amp;") == 0) kv.erase(0, 4);
        const size_t eq = kv.find('=');
        if (eq != std::string::npos) {
            const std::string k = kv.substr(0, eq), v = kv.substr(eq + 1);
            if ((k == "fm" || k == "format" || k == "f") && (v == "webp" || v == "avif")) return true;
        }
        if (e >= query.size() || query[e] == '#') break;
        p = e + 1; // next query parameter
    }
    return false;
}

std::string html_pick_convertible(const std::string &srcset, unsigned max_width, bool any_format)
{
    // The width rule of html_pick_srcset, over the convertible candidates.
    const std::vector<Candidate> cands = parse_srcset(srcset);
    const Candidate *best = nullptr, *narrow = nullptr;
    double best_w = 0, narrow_w = 0;
    for (const Candidate &c : cands) {
        if (!html_image_convertible(c.url) && !(any_format && html_image_rank(c.url) > 0)) continue;
        const double w = c.w > 0 ? c.w : c.x * max_width;
        if (w <= max_width && (!best || w > best_w)) { best = &c; best_w = w; }
        if (!narrow || w < narrow_w) { narrow = &c; narrow_w = w; }
    }
    if (!narrow) return {};
    return (best ? best : narrow)->url;
}

std::string html_pick_srcset(const std::string &srcset, unsigned max_width, int *rank_out)
{
    const std::vector<Candidate> cands = parse_srcset(srcset);
    int best_rank = 0;
    for (const Candidate &c : cands) {
        const int r = html_image_rank(c.url);
        if (r > best_rank) best_rank = r;
    }
    if (rank_out) *rank_out = best_rank;
    if (best_rank == 0) return {};
    const Candidate *fit = nullptr, *small = nullptr;
    for (const Candidate &c : cands) {
        if (html_image_rank(c.url) != best_rank) continue;
        // Compare as widths; a density descriptor counts as x * max_width, so
        // 1x fits and 2x does not.
        const double w = c.w > 0 ? c.w : c.x * max_width;
        const double fw = fit ? (fit->w > 0 ? fit->w : fit->x * max_width) : 0;
        const double sw = small ? (small->w > 0 ? small->w : small->x * max_width) : 0;
        if (w <= max_width && (!fit || w > fw)) fit = &c;
        if (!small || w < sw) small = &c;
    }
    return (fit ? fit : small)->url;
}

bool simplify_html(const std::string &body, const std::string &charset_label, const SimplifyOptions &opts,
                   std::string &out, std::string &out_content_type, std::string &why, SimplifyStats &stats)
{
    why.clear();
    stats = SimplifyStats();
    if (body.size() > kHtmlBodyMax) { why = "too-large"; return false; }
    bool bom = false;
    const HtmlCharset cs = html_decode_choice(body, charset_label, bom, why);
    if (cs == HtmlCharset::unsupported) return false;
    Simplifier s(body, bom ? 3 : 0, cs, opts, stats);
    std::string o;
    if (!s.run(o, why)) return false;
    out.swap(o);
    out_content_type = "text/html; charset=iso-8859-1";
    return true;
}

bool simplify_html(const std::string &body, const std::string &charset_label, const SimplifyOptions &opts,
                   std::string &out, std::string &out_content_type, std::string &why)
{
    SimplifyStats st;
    return simplify_html(body, charset_label, opts, out, out_content_type, why, st);
}

} // namespace sheepssl
