// Offline unit test for the #47 slice 5 WebP/AVIF converter (sheepssl_image.cpp):
// the pure container checks, size and memory bounds and the decode gate on
// every platform; on macOS, the ImageIO conversion of the synthetic fixtures
// in fixtures/image/ (made by make_image_fixtures.py), the transform through
// a real ResponseStream (headers, budget, Off control), the simplifier's
// matching image rule, and a mutation fuzz for crashes. No network.
//
// Built and run by sheepssl-unit-test.sh, also against its mutants of
// sheepssl_image.cpp. Usage: sheepssl_image_test [fixtures/image]
#include "sheepssl_css.h"
#include "sheepssl_html.h"
#include "sheepssl_http.h"
#include "sheepssl_image.h"
#include "sheepssl_simplify.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <new>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if SHEEPSSL_HAVE_IMAGEIO
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#endif

using namespace sheepssl;

static int g_fail = 0;
static const char *g_ctx = "";
#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            fprintf(stderr, "FAIL %s:%d [%s]: %s\n", __FILE__, __LINE__, g_ctx, #cond); \
            ++g_fail;                                                                  \
        }                                                                              \
    } while (0)

static std::string g_dir = "fixtures/image";

static std::string load(const char *name)
{
    std::ifstream f(g_dir + "/" + name, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    const std::string s = ss.str();
    if (s.empty()) {
        fprintf(stderr, "FAIL missing fixture %s/%s\n", g_dir.c_str(), name);
        ++g_fail;
    }
    return s;
}

static bool has(const std::string &s, const std::string &needle) { return s.find(needle) != std::string::npos; }

static std::string le32s(uint32_t v)
{
    std::string s(4, '\0');
    for (int i = 0; i < 4; ++i) s[i] = char((v >> (8 * i)) & 0xFF);
    return s;
}

static std::string be32s(uint32_t v)
{
    std::string s(4, '\0');
    for (int i = 0; i < 4; ++i) s[i] = char((v >> (8 * (3 - i))) & 0xFF);
    return s;
}

static std::string box(const char *type, const std::string &payload)
{
    return be32s(uint32_t(8 + payload.size())) + type + payload;
}

// ---------------------------------------------------------------- pure parts

static void test_container()
{
    g_ctx = "container";
    std::string why;
    CHECK(image_format_of("image/webp") == ImageFormat::webp);
    CHECK(image_format_of("image/avif") == ImageFormat::avif);
    CHECK(image_format_of("image/heic") == ImageFormat::none);
    CHECK(image_format_of("image/jxl") == ImageFormat::none);
    CHECK(image_format_of("image/jpeg") == ImageFormat::none);
    CHECK(image_format_of("") == ImageFormat::none);

    for (const char *f : {"opaque-1200x600.webp", "alpha-300x200.webp", "anim-3-160x120.webp",
                          "opaque-alpha-flag-200x100.webp", "huge-5000x4000.webp", "tall-800x4000.webp",
                          "exif-rot6-200x100.webp"}) {
        CHECK(image_container_ok(load(f), ImageFormat::webp, why));
        CHECK(!image_container_ok(load(f), ImageFormat::avif, why) && why == "not-avif");
    }
    for (const char *f : {"opaque-1000x500.avif", "alpha-120x80.avif", "anim-2-96x64.avif",
                          "ispe-lie-opaque.avif", "ispe-lie-alpha.avif"}) {
        CHECK(image_container_ok(load(f), ImageFormat::avif, why));
        CHECK(!image_container_ok(load(f), ImageFormat::webp, why) && why == "not-webp");
    }
    CHECK(!image_container_ok("x", ImageFormat::none, why) && why == "unsupported");

    // WebP: truncation anywhere inside the RIFF is refused before any decoder.
    const std::string w = load("opaque-1200x600.webp");
    for (size_t n : {size_t(0), size_t(11), size_t(19), size_t(20), w.size() / 2, w.size() - 1}) {
        CHECK(!image_container_ok(w.substr(0, n), ImageFormat::webp, why));
        CHECK(n < 20 ? why == "not-webp" : why == "truncated");
    }
    CHECK(image_container_ok(w + "trailing", ImageFormat::webp, why)); // bytes after the RIFF are ignored
    {
        // A chunk that claims more than the RIFF holds.
        std::string bad = w;
        bad.replace(16, 4, le32s(uint32_t(w.size())));
        CHECK(!image_container_ok(bad, ImageFormat::webp, why) && why == "truncated");
        // The first chunk must be an image chunk.
        bad = w;
        bad.replace(12, 4, "EXIF");
        CHECK(!image_container_ok(bad, ImageFormat::webp, why) && why == "bad-chunk");
        // A RIFF size too small for one chunk header.
        bad = w;
        bad.replace(4, 4, le32s(8));
        CHECK(!image_container_ok(bad, ImageFormat::webp, why) && why == "bad-chunk");
        // A partial chunk header at the RIFF's end.
        const std::string riff = "WEBP" + std::string("VP8L") + le32s(2) + "ab" + "XYZ";
        CHECK(!image_container_ok("RIFF" + le32s(uint32_t(riff.size())) + riff, ImageFormat::webp, why) &&
              why == "bad-chunk");
        // An odd chunk's padding byte must fit.
        const std::string odd = "WEBP" + std::string("VP8L") + le32s(3) + "abc";
        CHECK(!image_container_ok("RIFF" + le32s(uint32_t(odd.size())) + odd + "\0", ImageFormat::webp, why) &&
              why == "truncated");
        CHECK(image_container_ok("RIFF" + le32s(uint32_t(odd.size() + 1)) + odd + std::string(1, '\0'),
                                 ImageFormat::webp, why));
    }

    // AVIF: an ISOBMFF top-level walk.
    const std::string a = load("opaque-1000x500.avif");
    for (size_t n : {a.size() - 1, a.size() / 2, size_t(40), size_t(7)}) {
        CHECK(!image_container_ok(a.substr(0, n), ImageFormat::avif, why));
        CHECK(why == "truncated" || why == "not-avif");
    }
    const std::string ftyp = box("ftyp", std::string("avif") + be32s(0) + "mif1" + "miaf");
    CHECK(image_container_ok(ftyp + box("meta", "x") + box("mdat", "yy"), ImageFormat::avif, why));
    CHECK(!image_container_ok(ftyp + box("mdat", "yy"), ImageFormat::avif, why) && why == "no-image-box");
    CHECK(!image_container_ok(box("ftyp", std::string("heic") + be32s(0) + "mif1") + box("meta", ""),
                              ImageFormat::avif, why) &&
          why == "not-avif");
    // the minor version is not a brand
    CHECK(!image_container_ok(box("ftyp", std::string("mif1") + "avif") + box("meta", ""), ImageFormat::avif, why) &&
          why == "not-avif");
    // a compatible avis brand counts
    CHECK(image_container_ok(box("ftyp", std::string("mif1") + be32s(0) + "avis") + box("moov", ""),
                             ImageFormat::avif, why));
    CHECK(!image_container_ok(box("meta", "") + ftyp, ImageFormat::avif, why) && why == "not-avif");
    // the first box must be ftyp, even one whose payload looks like brands
    CHECK(!image_container_ok(box("meta", std::string("avif") + be32s(0) + "avif") + box("mdat", ""),
                              ImageFormat::avif, why) &&
          why == "not-avif");
    CHECK(!image_container_ok(ftyp + box("meta", "") + be32s(4) + "mdat", ImageFormat::avif, why) &&
          why == "bad-box");
    // 64-bit size, and size 0 (to the end)
    CHECK(image_container_ok(ftyp + be32s(1) + "meta" + be32s(0) + be32s(18) + "xy", ImageFormat::avif, why));
    CHECK(!image_container_ok(ftyp + be32s(1) + "meta" + be32s(1) + be32s(18) + "xy", ImageFormat::avif, why) &&
          why == "truncated");
    CHECK(!image_container_ok(ftyp + be32s(1) + "meta" + be32s(0), ImageFormat::avif, why) && why == "truncated");
    CHECK(image_container_ok(ftyp + be32s(0) + "meta" + "anything", ImageFormat::avif, why));
    CHECK(!image_container_ok("", ImageFormat::avif, why) && why == "not-avif");
    CHECK(!image_container_ok(box("ftyp", "avif"), ImageFormat::avif, why) && why == "not-avif");
}

static void test_target_size()
{
    g_ctx = "target-size";
    unsigned tw = 0, th = 0;
    std::string why;
    CHECK(image_target_size(1200, 600, 800, tw, th, why) && tw == 800 && th == 400);
    CHECK(image_target_size(300, 200, 800, tw, th, why) && tw == 300 && th == 200); // never enlarged
    CHECK(image_target_size(800, 4000, 800, tw, th, why) && uint64_t(tw) * th <= kImageOutPixelsMax);
    CHECK(tw == 632 && th == 3162);
    CHECK(image_target_size(1, 16384, 800, tw, th, why) && tw == 1 && th == 16384);
    CHECK(image_target_size(16384, 1, 800, tw, th, why) && tw == 800 && th == 1);
    CHECK(image_target_size(1001, 3, 800, tw, th, why) && tw == 800 && th == 2);
    // floor(width) x round(height) can pass the pixel cap by part of a row: one row less.
    CHECK(image_target_size(155, 13417, 800, tw, th, why) && tw == 152 && th == 13157);
    CHECK(uint64_t(tw) * th <= kImageOutPixelsMax);
    CHECK(image_target_size(4096, 4096, 800, tw, th, why) && tw == 800 && th == 800);
    CHECK(!image_target_size(4097, 4096, 800, tw, th, why) && why == "too-many-pixels");
    CHECK(!image_target_size(16385, 1, 800, tw, th, why) && why == "too-large-side");
    CHECK(!image_target_size(1, 16385, 800, tw, th, why) && why == "too-large-side");
    CHECK(!image_target_size(0, 10, 800, tw, th, why) && why == "no-size");
    CHECK(!image_target_size(10, 0, 800, tw, th, why) && why == "no-size");
    CHECK(!image_target_size(uint64_t(1) << 40, uint64_t(1) << 40, 800, tw, th, why) && why == "too-large-side");
    // Every accepted size: within both output caps, at least 1x1.
    for (uint64_t w = 1; w <= kImageSideMax; w = w * 3 + 1)
        for (uint64_t h = 1; h <= kImageSideMax; h = h * 5 + 2) {
            if (!image_target_size(w, h, 800, tw, th, why)) {
                CHECK(w * h > kImagePixelsMax);
                continue;
            }
            CHECK(tw >= 1 && th >= 1 && tw <= 800 && tw <= w && th <= h);
            CHECK(uint64_t(tw) * th <= kImageOutPixelsMax);
        }
    // The largest decode the caps allow fits the gate, with room beside it.
    CHECK(image_decode_charge(4096, 4096, 800, 800) + (32u << 20) <= kImageDecodeBudgetMax);
    // 5 bytes per input pixel: ImageIO held ~1.2x a 4-byte frame (measured, see the header).
    CHECK(image_decode_charge(10, 10, 5, 5) == 10 * 10 * 5 + 5 * 5 * 8);
}

static void test_gate()
{
    g_ctx = "gate";
    DecodeGate g(100);
    CHECK(g.acquire(60, 0) && g.used() == 60);
    CHECK(!g.acquire(41, 0) && g.used() == 60); // no room, no wait: refused, nothing reserved
    CHECK(g.acquire(40, 0) && g.used() == 100);
    g.release(40);
    const auto t2 = std::chrono::steady_clock::now();
    CHECK(!g.acquire(101, 2000)); // larger than the whole budget: refused at once, no wait
    CHECK(std::chrono::steady_clock::now() - t2 < std::chrono::milliseconds(1000));
    // A waiter is admitted when another decode releases its share.
    const auto t0 = std::chrono::steady_clock::now();
    std::thread rel([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        g.release(60);
    });
    CHECK(g.acquire(80, 5000));
    rel.join();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(4000));
    CHECK(g.used() == 80);
    // ... and times out when nobody does.
    const auto t1 = std::chrono::steady_clock::now();
    CHECK(!g.acquire(30, 50));
    CHECK(std::chrono::steady_clock::now() - t1 >= std::chrono::milliseconds(45));
    g.release(80);
    CHECK(g.used() == 0);
    g.release(5); // over-release never wraps
    CHECK(g.used() == 0);
    // Hold: released on every exit, an exception included; nothing released
    // when it was never acquired.
    try {
        const DecodeGate::Hold h(&g, 70, 0);
        CHECK(h.held() && g.used() == 70);
        throw std::bad_alloc();
    } catch (const std::bad_alloc &) {
    }
    CHECK(g.used() == 0);
    {
        const DecodeGate::Hold a(&g, 70, 0);
        {
            const DecodeGate::Hold b(&g, 70, 0); // no room: not held
            CHECK(a.held() && !b.held() && g.used() == 70);
        }
        CHECK(g.used() == 70); // b released nothing: a's share is intact
    }
    CHECK(g.used() == 0);
    {
        const DecodeGate::Hold none(nullptr, 1u << 30, 0); // no gate: always held, nothing charged
        CHECK(none.held());
    }
}

// ------------------------------------------------------- the transform, streamed

static std::string response(const std::string &extra_headers, const std::string &body, int status = 200)
{
    return "HTTP/1.1 " + std::to_string(status) + " X\r\n" + extra_headers +
           "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body;
}

struct Run {
    std::string out;
    std::vector<std::string> events;
};

static Run stream_one(const std::vector<const BodyTransform *> &ts, const std::string &req, const std::string &resp,
                      HoldBudget *budget = nullptr)
{
    ResponseStream rs(ts, "ok.localhost", 443, budget);
    rs.request(req);
    Run r;
    rs.feed(resp.data(), resp.size(), r.out, r.events);
    rs.finish(r.out, r.events);
    return r;
}

static void test_wants()
{
    g_ctx = "wants";
    const BodyTransform &t = image_convert_transform();
    CHECK(std::strcmp(t.name(), "image_convert") == 0);
    CHECK(t.body_max() == kImageBodyMax && t.out_max() == kImageOutMax);
    Request get, head, orig;
    get.method = "GET";
    head.method = "HEAD";
    orig.method = "GET";
    orig.flags.push_back(kOriginalFlag);
    const bool live = images_convertible();
    const std::string h = "HTTP/1.1 200 OK\r\nContent-Type: image/webp\r\n\r\n";
    CHECK(t.wants(get, 200, h) == live);
    CHECK(t.wants(get, 200, "HTTP/1.1 200 OK\r\nContent-Type: Image/AVIF; q=1\r\n\r\n") == live);
    CHECK(!t.wants(head, 200, h));
    CHECK(!t.wants(orig, 200, h));
    CHECK(!t.wants(get, 203, h) && !t.wants(get, 206, h) && !t.wants(get, 404, h));
    CHECK(!t.wants(get, 200, "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\n\r\n"));
    CHECK(!t.wants(get, 200, "HTTP/1.1 200 OK\r\nContent-Type: image/heic\r\n\r\n"));
    CHECK(!t.wants(get, 200, "HTTP/1.1 200 OK\r\nContent-Type: image/jxl\r\n\r\n"));
    CHECK(!t.wants(get, 200, "HTTP/1.1 200 OK\r\n\r\n"));
    CHECK(!t.wants(get, 200, "HTTP/1.1 200 OK\r\nContent-Type: image/webp\r\nContent-Type: image/webp\r\n\r\n"));
    // Off: no transform list carries the converter, so no image is touched.
    for (bool css : {false, true})
        for (const BodyTransform *x : bridge_transforms(css, false)) CHECK(x != &t);
    for (const BodyTransform *x : bridge_transforms(true, true))
        if (x == &t) CHECK(live);
}

// Off control: with the simplifier off, a WebP response (and a page linking
// one) leaves the bridge byte for byte as before slice 5, through the same
// stream the bridge builds.
static void test_off_control()
{
    g_ctx = "off-control";
    const std::string webp = load("opaque-1200x600.webp");
    const std::string resp = response("Content-Type: image/webp\r\nETag: \"w\"\r\nAccept-Ranges: bytes\r\n", webp);
    const std::string page =
        response("Content-Type: text/html\r\n", "<body><img src=\"/a.webp\" alt=\"A\"><img src=\"/b.avif\"></body>");
    for (bool css : {false, true}) {
        const Run r = stream_one(bridge_transforms(css, false), "GET /a.webp HTTP/1.1\r\n\r\n", resp);
        CHECK(r.out == resp && r.events.empty());
        const Run p = stream_one(bridge_transforms(css, false), "GET / HTTP/1.1\r\n\r\n", page);
        CHECK(p.out == page && p.events.empty());
    }
}

// The simplifier's half (#47 slice 5): with the converter registered, a
// WebP/AVIF-only <img> keeps its URL; without it, alt text as before.
static void test_html_rule()
{
    g_ctx = "html-rule";
    const std::string page =
        response("Content-Type: text/html\r\n", "<body><img src=\"/a.webp\" alt=\"A\"><img src=b.svg alt=B></body>");
    const Run r = stream_one(bridge_transforms(false, true), "GET / HTTP/1.1\r\n\r\n", page);
    CHECK(has(r.out, "<img src=\"/a.webp\" alt=\"A\">") == images_convertible());
    CHECK(!has(r.out, "b.svg") && has(r.out, "B"));
    CHECK(r.events.size() == 1 && has(r.events[0], images_convertible() ? " images_to_alt=1 " : " images_to_alt=2 "));
}

#if SHEEPSSL_HAVE_IMAGEIO
// What a converted body decodes to, read back with ImageIO.
struct Decoded {
    std::string type;
    unsigned w = 0, h = 0;
    std::vector<uint8_t> rgba; // straight-alpha-free: premultiplied RGBA8
};

static bool decode(const std::string &b, Decoded &d)
{
    CFDataRef data = CFDataCreate(nullptr, reinterpret_cast<const UInt8 *>(b.data()), CFIndex(b.size()));
    CGImageSourceRef src = CGImageSourceCreateWithData(data, nullptr);
    CFRelease(data);
    if (!src) return false;
    char t[128] = "";
    if (CFStringRef ty = CGImageSourceGetType(src)) CFStringGetCString(ty, t, sizeof t, kCFStringEncodingUTF8);
    d.type = t;
    CGImageRef img = CGImageSourceCreateImageAtIndex(src, 0, nullptr);
    CFRelease(src);
    if (!img) return false;
    d.w = unsigned(CGImageGetWidth(img));
    d.h = unsigned(CGImageGetHeight(img));
    d.rgba.assign(size_t(d.w) * d.h * 4, 0);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(d.rgba.data(), d.w, d.h, 8, size_t(d.w) * 4, cs,
                                             kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGContextDrawImage(ctx, CGRectMake(0, 0, d.w, d.h), img);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
    CGImageRelease(img);
    return true;
}

static std::string head_of(const std::string &resp) { return resp.substr(0, resp.find("\r\n\r\n") + 4); }

static const uint8_t *px(const Decoded &d, unsigned x, unsigned y) { return &d.rgba[(size_t(y) * d.w + x) * 4]; }

// The straight (unpremultiplied) RGB a decoder that ignores alpha would show
// at (x, y), as 0xRRGGBB: the PNG's own channel values, read without alpha.
static uint32_t png_rgb_at(const std::string &b, unsigned x, unsigned y)
{
    CFDataRef data = CFDataCreate(nullptr, reinterpret_cast<const UInt8 *>(b.data()), CFIndex(b.size()));
    CGImageSourceRef src = CGImageSourceCreateWithData(data, nullptr);
    CFRelease(data);
    CGImageRef img = src ? CGImageSourceCreateImageAtIndex(src, 0, nullptr) : nullptr;
    if (src) CFRelease(src);
    if (!img) return 0x1000000u;
    const unsigned w = unsigned(CGImageGetWidth(img)), h = unsigned(CGImageGetHeight(img));
    CGDataProviderRef prov = CGImageGetDataProvider(img);
    CFDataRef raw = CGDataProviderCopyData(prov);
    uint32_t v = 0x1000000u;
    if (raw && CGImageGetBitsPerPixel(img) == 32 && x < w && y < h) {
        const UInt8 *p = CFDataGetBytePtr(raw) + y * CGImageGetBytesPerRow(img) + x * 4;
        const CGImageAlphaInfo ai = CGImageGetAlphaInfo(img);
        const int off = (ai == kCGImageAlphaFirst || ai == kCGImageAlphaPremultipliedFirst) ? 1 : 0;
        v = uint32_t(p[off]) << 16 | uint32_t(p[off + 1]) << 8 | p[off + 2];
    }
    if (raw) CFRelease(raw);
    CGImageRelease(img);
    return v;
}

static bool convert(const char *file, ImageFormat f, ImageConversion &c, std::string &why, DecodeGate *g = nullptr)
{
    return image_convert(load(file), f, 800, g, c, why);
}

static void test_convert()
{
    g_ctx = "convert";
    ImageConversion c;
    std::string why;
    Decoded d;
    // Opaque WebP wider than 800: JPEG, 800x400.
    CHECK(convert("opaque-1200x600.webp", ImageFormat::webp, c, why));
    CHECK(c.content_type == "image/jpeg" && !c.alpha && c.in_w == 1200 && c.in_h == 600 && c.out_w == 800 &&
          c.out_h == 400 && c.frames == 1);
    CHECK(c.body.compare(0, 3, "\xFF\xD8\xFF") == 0);
    CHECK(decode(c.body, d) && d.type == "public.jpeg" && d.w == 800 && d.h == 400);
    // the gradient survives: red rises left to right, green top to bottom
    CHECK(px(d, 790, 200)[0] > 200 && px(d, 10, 200)[0] < 50 && px(d, 400, 390)[1] > 200 && px(d, 400, 10)[1] < 50);
    // What a 2001 decoder (libjpeg 6) reads: JFIF APP0 first, baseline
    // (SOF0, not progressive SOF2), no ICC profile.
    CHECK(c.body.compare(2, 2, "\xFF\xE0") == 0 && c.body.compare(6, 4, "JFIF") == 0);
    CHECK(has(c.body, std::string("\xFF\xC0", 2)) && !has(c.body, std::string("\xFF\xC2", 2)));
    CHECK(!has(c.body, "ICC_PROFILE"));
    // Real transparency: PNG, size kept, the transparent half still transparent.
    CHECK(convert("alpha-300x200.webp", ImageFormat::webp, c, why));
    CHECK(c.content_type == "image/png" && c.alpha && c.out_w == 300 && c.out_h == 200);
    CHECK(c.body.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0);
    CHECK(decode(c.body, d) && d.type == "public.png" && d.w == 300 && d.h == 200);
    CHECK(px(d, 20, 100)[3] == 0 && px(d, 280, 100)[3] == 255);
    // ... and its colour channels are white there, for Navigator 4, which
    // ignores PNG alpha (straight, not premultiplied, values in the file).
    CHECK(png_rgb_at(c.body, 20, 100) == 0xFFFFFFu);
    // An opaque pixel keeps its colour exactly: the lossless source's gradient,
    // (x*255/299, y*255/199, 128) at (280, 100).
    CHECK(png_rgb_at(c.body, 280, 100) == (uint32_t(280 * 255 / 299) << 16 | uint32_t(100 * 255 / 199) << 8 | 128u));
    // An alpha channel that is opaque everywhere: JPEG.
    CHECK(convert("opaque-alpha-flag-200x100.webp", ImageFormat::webp, c, why));
    CHECK(c.content_type == "image/jpeg" && !c.alpha && c.out_w == 200 && c.out_h == 100);
    // Animated: frame 0 (red), 3 frames counted.
    CHECK(convert("anim-3-160x120.webp", ImageFormat::webp, c, why));
    CHECK(c.frames == 3 && c.content_type == "image/jpeg" && c.out_w == 160 && c.out_h == 120);
    CHECK(decode(c.body, d) && px(d, 80, 60)[0] > 220 && px(d, 80, 60)[1] < 40 && px(d, 80, 60)[2] < 40);
    // EXIF orientation applied: stored 200x100, shown 100x200, red on top.
    CHECK(convert("exif-rot6-200x100.webp", ImageFormat::webp, c, why));
    CHECK(c.in_w == 100 && c.in_h == 200 && c.out_w == 100 && c.out_h == 200);
    CHECK(decode(c.body, d) && px(d, 80, 20)[0] > 200 && px(d, 80, 20)[2] < 60);
    CHECK(px(d, 20, 180)[2] > 200 && px(d, 20, 180)[0] < 60);
    // AVIF, opaque and with alpha.
    CHECK(convert("opaque-1000x500.avif", ImageFormat::avif, c, why));
    CHECK(c.content_type == "image/jpeg" && c.out_w == 800 && c.out_h == 400);
    CHECK(decode(c.body, d) && d.w == 800 && d.h == 400);
    CHECK(convert("alpha-120x80.avif", ImageFormat::avif, c, why));
    CHECK(c.content_type == "image/png" && c.alpha && c.out_w == 120 && c.out_h == 80);
    CHECK(decode(c.body, d) && px(d, 10, 40)[3] == 0 && px(d, 110, 40)[3] == 255);
    // An AVIF whose ispe property lies (coded 1000x1000, ispe 100x100): ImageIO
    // hands back an all-transparent frame, which must be refused, not sent as
    // a blank PNG. Opaque and with alpha.
    CHECK(!convert("ispe-lie-opaque.avif", ImageFormat::avif, c, why) && why == "decode" && c.body.empty());
    CHECK(!convert("ispe-lie-alpha.avif", ImageFormat::avif, c, why) && why == "decode" && c.body.empty());
    // Animated AVIF (an avis sequence): ImageIO types it public.avis, not
    // public.avif, so it is refused and relayed as it came (measured; the
    // container check alone would accept its avis brand).
    CHECK(image_container_ok(load("anim-2-96x64.avif"), ImageFormat::avif, why));
    CHECK(!convert("anim-2-96x64.avif", ImageFormat::avif, c, why) && why == "type-mismatch");
    // Tall: within the width cap but past the output pixel cap.
    CHECK(convert("tall-800x4000.webp", ImageFormat::webp, c, why));
    CHECK(c.out_w == 632 && c.out_h == 3162 && decode(c.body, d) && d.w == 632 && d.h == 3162);
    // Past the input pixel cap: refused from the header, before decoding (no
    // gate charge was ever needed: a zero-size gate still gives this reason).
    DecodeGate none(0);
    CHECK(!convert("huge-5000x4000.webp", ImageFormat::webp, c, why, &none) && why == "too-many-pixels");
    CHECK(c.body.empty() && c.in_w == 0);
    // The gate: no room means the original is relayed; the charge is returned.
    CHECK(!convert("opaque-1200x600.webp", ImageFormat::webp, c, why, &none) && why == "decode-busy");
    DecodeGate g(kImageDecodeBudgetMax);
    CHECK(convert("opaque-1200x600.webp", ImageFormat::webp, c, why, &g) && g.used() == 0);
    // Declared format and bytes must agree.
    CHECK(!convert("opaque-1000x500.avif", ImageFormat::webp, c, why) && why == "not-webp");
    CHECK(!convert("opaque-1200x600.webp", ImageFormat::avif, c, why) && why == "not-avif");
    CHECK(!image_convert("", ImageFormat::webp, 800, nullptr, c, why) && why == "not-webp");
    CHECK(!image_convert("x", ImageFormat::none, 800, nullptr, c, why) && why == "unsupported");
    // An AVIF container whose major brand ImageIO reads as HEIC: our container
    // check passes it (avif is a compatible brand), ImageIO's sniffed type does
    // not, and the HEIC decoder never runs.
    std::string heic = load("opaque-1000x500.avif");
    heic.replace(8, 4, "heic");
    CHECK(!image_convert(heic, ImageFormat::avif, 800, nullptr, c, why) && why == "type-mismatch");
    // Truncated: refused by the container walk.
    const std::string w = load("opaque-1200x600.webp");
    CHECK(!image_convert(w.substr(0, w.size() - 10), ImageFormat::webp, 800, nullptr, c, why) && why == "truncated");
    // Over the input cap.
    CHECK(!image_convert(std::string(kImageBodyMax + 1, 'x'), ImageFormat::webp, 800, nullptr, c, why) &&
          why == "too-large");
    // max_width is honoured.
    CHECK(image_convert(w, ImageFormat::webp, 300, nullptr, c, why) && c.out_w == 300 && c.out_h == 150);
}

static void test_stream()
{
    g_ctx = "stream";
    const std::string webp = load("opaque-1200x600.webp");
    const std::string hdrs = "Content-Type: image/webp\r\nETag: \"w\"\r\nLast-Modified: Mon, 01 Jan 2024 00:00:00 GMT\r\n"
                             "Accept-Ranges: bytes\r\nCache-Control: max-age=600\r\nX-Keep: 1\r\n";
    const std::string resp = response(hdrs, webp);
    const auto ts = bridge_transforms(true, true);
    {
        // A .jpg-less URL (or any URL): the Content-Type decides.
        const Run r = stream_one(ts, "GET /cdn/image?id=7 HTTP/1.1\r\nAccept: */*\r\n\r\n", resp);
        const std::string h = head_of(r.out);
        const std::string body = r.out.substr(h.size());
        CHECK(has(h, "\r\nContent-Type: image/jpeg\r\n"));
        CHECK(has(h, "Content-Length: " + std::to_string(body.size()) + "\r\n"));
        for (const char *d : {"ETag", "Last-Modified", "Accept-Ranges"}) CHECK(!has(h, std::string("\r\n") + d + ":"));
        CHECK(has(h, "\r\nCache-Control: max-age=600\r\n") && has(h, "\r\nX-Keep: 1\r\n"));
        CHECK(body.compare(0, 3, "\xFF\xD8\xFF") == 0);
        CHECK(r.events.size() == 1 && has(r.events[0], "image_convert=rewritten") &&
              has(r.events[0], "bytes_in=" + std::to_string(webp.size()) + " bytes_out=" + std::to_string(body.size()) +
                                   " from=webp to=jpeg in=1200x600 out=800x400 frames=1"));
    }
    {
        // Chunked: de-chunked, converted, re-framed with a length.
        const std::string chunked = "HTTP/1.1 200 OK\r\nContent-Type: image/avif\r\nTransfer-Encoding: chunked\r\n\r\n";
        const std::string a = load("alpha-120x80.avif");
        char sz[32];
        snprintf(sz, sizeof sz, "%zx\r\n", a.size());
        const Run r = stream_one(ts, "GET /x.avif HTTP/1.1\r\n\r\n", chunked + sz + a + "\r\n0\r\n\r\n");
        CHECK(has(head_of(r.out), "\r\nContent-Type: image/png\r\n") && !has(head_of(r.out), "chunked"));
        CHECK(r.events.size() == 1 && has(r.events[0], "from=avif to=png"));
    }
    {
        // Unconvertible: relayed exactly as received, one skipped event.
        const std::string trunc = response(hdrs, webp.substr(0, webp.size() - 1));
        const Run r = stream_one(ts, "GET /a.webp HTTP/1.1\r\n\r\n", trunc);
        CHECK(r.out == trunc);
        CHECK(r.events.size() == 1 && has(r.events[0], "image_convert=skipped reason=truncated"));
        const std::string huge = response("Content-Type: image/webp\r\n", load("huge-5000x4000.webp"));
        const Run h = stream_one(ts, "GET /h.webp HTTP/1.1\r\n\r\n", huge);
        CHECK(h.out == huge && h.events.size() == 1 && has(h.events[0], "reason=too-many-pixels"));
        const std::string png_as_webp = response("Content-Type: image/webp\r\n", "\x89PNG\r\n\x1a\nnot really");
        const Run p = stream_one(ts, "GET /p.webp HTTP/1.1\r\n\r\n", png_as_webp);
        CHECK(p.out == png_as_webp && p.events.size() == 1 && has(p.events[0], "reason=not-webp"));
    }
    {
        // Not ours: HEAD, the View original mark, other types, other statuses.
        Run r = stream_one(ts, "HEAD /a.webp HTTP/1.1\r\n\r\n", "HTTP/1.1 200 OK\r\nContent-Type: image/webp\r\n"
                                                                 "Content-Length: 10\r\n\r\n");
        CHECK(r.events.empty());
        r = stream_one(ts, "GET /a.webp?sheepstation-original=1 HTTP/1.1\r\n\r\n", resp);
        CHECK(has(r.out, webp) && !has(r.out, "image/jpeg"));
        const std::string nf = response("Content-Type: image/webp\r\n", webp, 404);
        r = stream_one(ts, "GET /a.webp HTTP/1.1\r\n\r\n", nf);
        CHECK(r.out == nf && r.events.empty());
        const std::string jpeg = response("Content-Type: image/jpeg\r\n", "\xFF\xD8\xFFjpegbytes");
        r = stream_one(ts, "GET /a.jpg HTTP/1.1\r\n\r\n", jpeg);
        CHECK(r.out == jpeg && r.events.empty());
        // Over body_max by Content-Length: streamed through, never held.
        const std::string big = "HTTP/1.1 200 OK\r\nContent-Type: image/webp\r\nContent-Length: " +
                                std::to_string(kImageBodyMax + 1) + "\r\n\r\nRIFF";
        r = stream_one(ts, "GET /big.webp HTTP/1.1\r\n\r\n", big);
        CHECK(r.out == big && r.events.size() == 1 && has(r.events[0], "image_convert=skipped"));
    }
    {
        // The shared HoldBudget counts held images: over it, relayed unchanged.
        HoldBudget small(webp.size() / 2);
        const Run r = stream_one(ts, "GET /a.webp HTTP/1.1\r\n\r\n", resp, &small);
        CHECK(r.out == resp && r.events.size() == 1 && has(r.events[0], "reason=budget"));
        CHECK(small.used() == 0);
        HoldBudget roomy(kHoldBudgetMax);
        const Run ok = stream_one(ts, "GET /a.webp HTTP/1.1\r\n\r\n", resp, &roomy);
        CHECK(has(ok.out, "image/jpeg") && roomy.used() == 0);
    }
}

// Truncated and mutated images never crash the converter; a success is a
// well-formed output within the caps. Deterministic (fixed LCG seed).
static void test_fuzz()
{
    g_ctx = "fuzz";
    uint32_t seed = 0x5eed47u;
    auto rnd = [&](uint32_t n) {
        seed = seed * 1664525u + 1013904223u;
        return n ? (seed >> 8) % n : 0;
    };
    size_t runs = 0, converted = 0;
    for (const char *file : {"opaque-1200x600.webp", "alpha-300x200.webp", "anim-3-160x120.webp",
                             "opaque-1000x500.avif", "alpha-120x80.avif", "tall-800x4000.webp"}) {
        const std::string orig = load(file);
        const ImageFormat f = has(file, ".avif") ? ImageFormat::avif : ImageFormat::webp;
        for (int i = 0; i < 80; ++i) {
            std::string m = orig;
            switch (i % 4) {
            case 0: m.resize(rnd(uint32_t(m.size()))); break;              // truncation
            case 1:                                                       // byte flips past the header
                for (int k = 0; k < 1 + int(rnd(8)); ++k) m[16 + rnd(uint32_t(m.size() - 16))] ^= char(1 + rnd(255));
                break;
            case 2:                                                       // any byte, headers included
                m[rnd(uint32_t(m.size()))] = char(rnd(256));
                break;
            case 3: {                                                     // a slice removed or duplicated
                const size_t a = rnd(uint32_t(m.size())), n = rnd(64);
                if (i % 8 == 3) m.erase(a, n);
                else m.insert(a, m.substr(a, n));
                break;
            }
            }
            ImageConversion c;
            std::string why;
            ++runs;
            if (!image_convert(m, f, 800, nullptr, c, why)) {
                CHECK(!why.empty() && c.body.empty());
                continue;
            }
            ++converted;
            CHECK(c.out_w >= 1 && c.out_w <= 800 && uint64_t(c.out_w) * c.out_h <= kImageOutPixelsMax);
            CHECK(c.body.size() <= kImageOutMax);
            Decoded d;
            CHECK(decode(c.body, d) && d.w == c.out_w && d.h == c.out_h);
        }
    }
    printf("sheepssl_image_test: fuzz %zu inputs, %zu converted, no crash\n", runs, converted);
}
#endif

int main(int argc, char **argv)
{
    if (argc > 1) g_dir = argv[1];
    test_container();
    test_target_size();
    test_gate();
    test_wants();
    test_off_control();
    test_html_rule();
#if SHEEPSSL_HAVE_IMAGEIO
    if (!images_convertible()) {
        fprintf(stderr, "FAIL ImageIO on this Mac does not decode both WebP and AVIF (macOS 13+ expected)\n");
        ++g_fail;
    } else {
        test_convert();
        test_stream();
        if (!g_fail) test_fuzz();
    }
#else
    printf("sheepssl_image_test: ImageIO conversion tests skipped (built without ImageIO: not macOS, or SHEEPSSL_NO_IMAGEIO)\n");
#endif
    if (g_fail) {
        fprintf(stderr, "sheepssl_image_test: %d check(s) failed\n", g_fail);
        return 1;
    }
    printf("sheepssl_image_test: PASS\n");
    return 0;
}
