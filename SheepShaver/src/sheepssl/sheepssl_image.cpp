// SheepSSL WebP/AVIF conversion for classic browsers (#47 slice 5). See sheepssl_image.h.
#include "sheepssl_image.h"
#include "sheepssl_html.h"
#include "sheepssl_simplify.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

#if SHEEPSSL_HAVE_IMAGEIO
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#endif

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

uint32_t le32(const std::string &s, size_t p)
{
    return uint32_t(uint8_t(s[p])) | uint32_t(uint8_t(s[p + 1])) << 8 | uint32_t(uint8_t(s[p + 2])) << 16 |
           uint32_t(uint8_t(s[p + 3])) << 24;
}

uint64_t be(const std::string &s, size_t p, int n)
{
    uint64_t v = 0;
    for (int i = 0; i < n; ++i) v = v << 8 | uint8_t(s[p + i]);
    return v;
}

bool webp_ok(const std::string &b, std::string &why)
{
    if (b.size() < 20 || b.compare(0, 4, "RIFF") != 0 || b.compare(8, 4, "WEBP") != 0) {
        why = "not-webp";
        return false;
    }
    // The RIFF size counts everything after its own field. Bytes after it are
    // allowed (ImageIO ignores them); fewer than it says is a truncated body.
    const uint64_t riff_end = uint64_t(le32(b, 4)) + 8;
    if (riff_end > b.size()) {
        why = "truncated";
        return false;
    }
    if (riff_end < 20) {
        why = "bad-chunk";
        return false;
    }
    size_t p = 12;
    bool first = true;
    while (p < riff_end) {
        if (riff_end - p < 8) {
            why = "bad-chunk";
            return false;
        }
        const std::string tag = b.substr(p, 4);
        const uint64_t size = le32(b, p + 4);
        if (first && tag != "VP8 " && tag != "VP8L" && tag != "VP8X") {
            why = "bad-chunk";
            return false;
        }
        first = false;
        // Chunks are padded to an even size (RIFF); the padding must fit too.
        const uint64_t end = uint64_t(p) + 8 + size + (size & 1);
        if (end > riff_end) {
            why = "truncated";
            return false;
        }
        p = size_t(end);
    }
    return true;
}

bool avif_ok(const std::string &b, std::string &why)
{
    size_t p = 0;
    bool image_box = false;
    while (p < b.size()) {
        if (b.size() - p < 8) {
            why = "truncated";
            return false;
        }
        uint64_t size = be(b, p, 4);
        size_t header = 8;
        const std::string type = b.substr(p + 4, 4);
        if (size == 1) {
            if (b.size() - p < 16) {
                why = "truncated";
                return false;
            }
            size = be(b, p + 8, 8);
            header = 16;
        } else if (size == 0) {
            size = b.size() - p; // the last box, to the end of the file
        }
        if (size < header) {
            why = "bad-box";
            return false;
        }
        if (size > b.size() - p) {
            why = p == 0 && type != "ftyp" ? "not-avif" : "truncated";
            return false;
        }
        if (p == 0) {
            // ftyp: major brand, minor version, compatible brands.
            if (type != "ftyp" || size < header + 8) {
                why = "not-avif";
                return false;
            }
            bool brand = false;
            for (size_t q = p + header; q + 4 <= p + size; q += 4) {
                if (q == p + header + 4) continue; // minor version, not a brand
                const std::string br = b.substr(q, 4);
                brand |= br == "avif" || br == "avis";
            }
            if (!brand) {
                why = "not-avif";
                return false;
            }
        }
        image_box |= type == "meta" || type == "moov";
        p += size_t(size);
    }
    if (p == 0) {
        why = "not-avif";
        return false;
    }
    if (!image_box) {
        why = "no-image-box";
        return false;
    }
    return true;
}

} // namespace

ImageFormat image_format_of(const std::string &media)
{
    if (media == "image/webp") return ImageFormat::webp;
    if (media == "image/avif") return ImageFormat::avif;
    return ImageFormat::none;
}

const char *image_format_name(ImageFormat f)
{
    return f == ImageFormat::webp ? "webp" : f == ImageFormat::avif ? "avif" : "none";
}

bool image_container_ok(const std::string &body, ImageFormat f, std::string &why)
{
    why.clear();
    if (f == ImageFormat::webp) return webp_ok(body, why);
    if (f == ImageFormat::avif) return avif_ok(body, why);
    why = "unsupported";
    return false;
}

bool image_target_size(uint64_t w, uint64_t h, unsigned max_width, unsigned &tw, unsigned &th, std::string &why)
{
    tw = th = 0;
    if (w == 0 || h == 0 || max_width == 0) {
        why = "no-size";
        return false;
    }
    if (w > kImageSideMax || h > kImageSideMax) {
        why = "too-large-side";
        return false;
    }
    if (w * h > kImagePixelsMax) {
        why = "too-many-pixels";
        return false;
    }
    // Width first, then the pixel cap; each side at least 1 px. Neither step
    // enlarges, so neither side passes the input's (floor(sw) <= w, and
    // floor(sh + 0.5) <= h because sh <= h is an integer bound).
    double sw = double(w), sh = double(h);
    if (sw > max_width) {
        sh = sh * max_width / sw;
        sw = max_width;
    }
    if (sw * sh > double(kImageOutPixelsMax)) {
        const double k = std::sqrt(double(kImageOutPixelsMax) / (sw * sh));
        sw *= k;
        sh *= k;
    }
    tw = unsigned(std::max(1.0, std::floor(sw)));
    th = unsigned(std::max(1.0, std::floor(sh + 0.5)));
    // Rounding the height up can pass the cap by a row; take it back.
    while (uint64_t(tw) * th > kImageOutPixelsMax && th > 1) --th;
    return true;
}

size_t image_decode_charge(uint64_t w, uint64_t h, unsigned tw, unsigned th)
{
    return size_t(w * h * 5 + uint64_t(tw) * th * 8);
}

bool DecodeGate::acquire(size_t n, unsigned wait_ms)
{
    if (n > max_) return false;
    std::unique_lock<std::mutex> lk(m_);
    const bool ok =
        cv_.wait_for(lk, std::chrono::milliseconds(wait_ms), [&] { return used_ + n <= max_; });
    if (ok) used_ += n;
    return ok;
}

void DecodeGate::release(size_t n)
{
    {
        std::lock_guard<std::mutex> lk(m_);
        used_ = n > used_ ? 0 : used_ - n;
    }
    cv_.notify_all();
}

DecodeGate::Hold::Hold(DecodeGate *g, size_t n, unsigned wait_ms)
    : g_(g), n_(n), ok_(!g || g->acquire(n, wait_ms))
{
}

DecodeGate::Hold::~Hold()
{
    if (g_ && ok_) g_->release(n_);
}

size_t DecodeGate::used() const
{
    std::lock_guard<std::mutex> lk(m_);
    return used_;
}

const char *const kImageDropHeaders[6] = {"ETag", "Last-Modified", "Content-MD5", "Digest", "Content-Location",
                                          "Accept-Ranges"};

#if SHEEPSSL_HAVE_IMAGEIO
namespace {

// CoreFoundation references released on every path.
template <class T> struct CF {
    T ref = nullptr;
    explicit CF(T r = nullptr) : ref(r) {}
    ~CF()
    {
        if (ref) CFRelease(ref);
    }
    CF(const CF &) = delete;
    CF &operator=(const CF &) = delete;
    explicit operator bool() const { return ref != nullptr; }
};

CFStringRef uti_of(ImageFormat f)
{
    return f == ImageFormat::webp ? CFSTR("org.webmproject.webp") : CFSTR("public.avif");
}

CFDictionaryRef dict(const void **keys, const void **values, CFIndex n)
{
    return CFDictionaryCreate(nullptr, keys, values, n, &kCFTypeDictionaryKeyCallBacks,
                              &kCFTypeDictionaryValueCallBacks);
}

bool number(CFDictionaryRef d, CFStringRef key, long long &v)
{
    const void *n = CFDictionaryGetValue(d, key);
    if (!n || CFGetTypeID(n) != CFNumberGetTypeID()) return false;
    return CFNumberGetValue(static_cast<CFNumberRef>(n), kCFNumberLongLongType, &v);
}

bool decoder_listed(ImageFormat f)
{
    CF<CFArrayRef> types(CGImageSourceCopyTypeIdentifiers());
    if (!types) return false;
    return CFArrayContainsValue(types.ref, CFRangeMake(0, CFArrayGetCount(types.ref)), uti_of(f));
}

// Decodes frame 0 of src to tw x th sRGB RGBA8 and encodes it. The caller has
// bounded the size and reserved the memory.
bool render(CGImageSourceRef src, unsigned tw, unsigned th, ImageConversion &out, std::string &why)
{
    const int max_px = int(std::max(tw, th));
    CF<CFNumberRef> max_n(CFNumberCreate(nullptr, kCFNumberIntType, &max_px));
    // FromImageAlways: never an embedded thumbnail, which may show other
    // content than the image. WithTransform: EXIF orientation applied, so the
    // oriented size the caller computed is what comes out.
    const void *tk[] = {kCGImageSourceCreateThumbnailFromImageAlways, kCGImageSourceThumbnailMaxPixelSize,
                        kCGImageSourceCreateThumbnailWithTransform, kCGImageSourceShouldCache,
                        kCGImageSourceShouldCacheImmediately};
    const void *tv[] = {kCFBooleanTrue, max_n.ref, kCFBooleanTrue, kCFBooleanFalse, kCFBooleanFalse};
    CF<CFDictionaryRef> topts(dict(tk, tv, 5));
    CF<CGImageRef> img(CGImageSourceCreateThumbnailAtIndex(src, 0, topts.ref));
    if (!img) {
        why = "decode";
        return false;
    }
    // sRGB 8-bit: classic browsers have no colour management, and P3 or
    // 10-bit sources become what they would show on an sRGB screen.
    CF<CGColorSpaceRef> cs(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
    CF<CGContextRef> ctx(CGBitmapContextCreate(nullptr, tw, th, 8, size_t(tw) * 4, cs.ref,
                                               kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big));
    if (!ctx) {
        why = "decode";
        return false;
    }
    CGContextSetInterpolationQuality(ctx.ref, kCGInterpolationHigh);
    CGContextClearRect(ctx.ref, CGRectMake(0, 0, tw, th));
    CGContextDrawImage(ctx.ref, CGRectMake(0, 0, tw, th), img.ref);
    // Many WebP/AVIF files carry an alpha channel that is opaque everywhere;
    // they become JPEG, which is smaller and which every classic browser
    // shows. Only real transparency becomes PNG.
    const uint8_t *px = static_cast<const uint8_t *>(CGBitmapContextGetData(ctx.ref));
    bool alpha = false;
    if (!px) {
        why = "decode";
        return false;
    }
    const size_t stride = CGBitmapContextGetBytesPerRow(ctx.ref);
    bool visible = false;
    for (unsigned y = 0; y < th; ++y)
        for (unsigned x = 0; x < tw; ++x) {
            const uint8_t a = px[y * stride + x * 4 + 3];
            alpha |= a != 0xFF;
            visible |= a != 0;
        }
    // Nothing drawn at all: ImageIO returned an empty frame, as it does for an
    // AVIF whose ispe box lies about the coded size (slice 5 review). A white
    // box would hide the failure; relaying the original is the honest outcome.
    if (!visible) {
        why = "decode";
        return false;
    }
    // A PNG keeps its alpha channel, but its colour channels are matted onto
    // white: Navigator 4.77 ignores PNG alpha and draws the colour channels
    // as they are, so a transparent pixel left at (0,0,0) shows black (measured
    // live, sheepssl-922-20261212-021618). With the matte it shows white, the
    // background of nearly every page, while IE 5, which applies alpha, still
    // composites the opaque and fully transparent pixels exactly (a
    // half-transparent edge pixel is lightened, a faint halo on dark pages).
    // Premultiplied p = c*a/255, so c*a/255 + 255*(1 - a/255) = p + 255 - a.
    std::vector<uint8_t> matte;
    if (alpha) {
        matte.resize(size_t(tw) * th * 4);
        for (unsigned y = 0; y < th; ++y)
            for (unsigned x = 0; x < tw; ++x) {
                const uint8_t *s = px + y * stride + x * 4;
                uint8_t *d = &matte[(size_t(y) * tw + x) * 4];
                for (int k = 0; k < 3; ++k) d[k] = uint8_t(std::min(255, s[k] + 255 - s[3]));
                d[3] = s[3];
            }
    }
    CF<CGDataProviderRef> prov(alpha ? CGDataProviderCreateWithData(nullptr, matte.data(), matte.size(), nullptr)
                                     : nullptr);
    CF<CGImageRef> flat(alpha ? (prov ? CGImageCreate(tw, th, 8, 32, size_t(tw) * 4, cs.ref,
                                                      kCGImageAlphaLast | kCGBitmapByteOrder32Big, prov.ref,
                                                      nullptr, false, kCGRenderingIntentDefault)
                                      : nullptr)
                              : CGBitmapContextCreateImage(ctx.ref));
    CF<CFMutableDataRef> data(CFDataCreateMutable(nullptr, 0));
    if (!flat || !data) {
        why = "encode";
        return false;
    }
    CF<CGImageDestinationRef> dst(
        CGImageDestinationCreateWithData(data.ref, alpha ? CFSTR("public.png") : CFSTR("public.jpeg"), 1, nullptr));
    if (!dst) {
        why = "encode";
        return false;
    }
    const double q = kImageJpegQuality;
    CF<CFNumberRef> qn(CFNumberCreate(nullptr, kCFNumberDoubleType, &q));
    const void *ek[] = {kCGImageDestinationLossyCompressionQuality};
    const void *ev[] = {qn.ref};
    CF<CFDictionaryRef> eopts(dict(ek, ev, 1));
    CGImageDestinationAddImage(dst.ref, flat.ref, alpha ? nullptr : eopts.ref);
    if (!CGImageDestinationFinalize(dst.ref)) {
        why = "encode";
        return false;
    }
    const size_t n = size_t(CFDataGetLength(data.ref));
    if (n > kImageOutMax) {
        why = "output-too-large";
        return false;
    }
    out.body.assign(reinterpret_cast<const char *>(CFDataGetBytePtr(data.ref)), n);
    out.content_type = alpha ? "image/png" : "image/jpeg";
    out.alpha = alpha;
    out.out_w = tw;
    out.out_h = th;
    return true;
}

} // namespace

bool image_decoder_available(ImageFormat f)
{
    static const bool webp = decoder_listed(ImageFormat::webp);
    static const bool avif = decoder_listed(ImageFormat::avif);
    return f == ImageFormat::webp ? webp : f == ImageFormat::avif ? avif : false;
}

bool image_convert(const std::string &body, ImageFormat f, unsigned max_width, DecodeGate *gate,
                   ImageConversion &out, std::string &why)
{
    out = ImageConversion();
    why.clear();
    if (!image_decoder_available(f)) {
        why = "unsupported";
        return false;
    }
    if (body.size() > kImageBodyMax) {
        why = "too-large";
        return false;
    }
    if (!image_container_ok(body, f, why)) return false;
    // A copy (at most kImageBodyMax, and held under the stream's budget
    // already): with a no-copy CFData, safety would depend on ImageIO never
    // keeping a reference past this call, which nothing documents.
    CF<CFDataRef> data(CFDataCreate(nullptr, reinterpret_cast<const UInt8 *>(body.data()), CFIndex(body.size())));
    const void *sk[] = {kCGImageSourceShouldCache, kCGImageSourceTypeIdentifierHint};
    const void *sv[] = {kCFBooleanFalse, uti_of(f)};
    CF<CFDictionaryRef> sopts(dict(sk, sv, 2));
    CF<CGImageSourceRef> src(data ? CGImageSourceCreateWithData(data.ref, sopts.ref) : nullptr);
    if (!src) {
        why = "decode";
        return false;
    }
    // ImageIO picks its decoder by sniffing the bytes, whatever the hint says;
    // only the declared format's decoder may run.
    CFStringRef type = CGImageSourceGetType(src.ref);
    if (!type || !CFEqual(type, uti_of(f))) {
        why = "type-mismatch";
        return false;
    }
    if (CGImageSourceGetStatus(src.ref) != kCGImageStatusComplete) {
        why = "incomplete";
        return false;
    }
    out.frames = CGImageSourceGetCount(src.ref);
    if (out.frames == 0) {
        why = "no-frames";
        return false;
    }
    CF<CFDictionaryRef> props(CGImageSourceCopyPropertiesAtIndex(src.ref, 0, sopts.ref));
    long long w = 0, h = 0, orient = 1;
    if (!props || !number(props.ref, kCGImagePropertyPixelWidth, w) ||
        !number(props.ref, kCGImagePropertyPixelHeight, h) || w <= 0 || h <= 0) {
        why = "no-size";
        return false;
    }
    number(props.ref, kCGImagePropertyOrientation, orient);
    if (orient >= 5 && orient <= 8) std::swap(w, h); // rotated a quarter turn
    unsigned tw = 0, th = 0;
    if (!image_target_size(uint64_t(w), uint64_t(h), max_width, tw, th, why)) return false;
    out.in_w = unsigned(w);
    out.in_h = unsigned(h);
    const size_t charge = image_decode_charge(uint64_t(w), uint64_t(h), tw, th);
    const DecodeGate::Hold hold(gate, charge, kImageDecodeWaitMs);
    if (!hold.held()) {
        why = "decode-busy";
        return false;
    }
    return render(src.ref, tw, th, out, why);
}

#else // !SHEEPSSL_HAVE_IMAGEIO: SheepSSL is macOS-only; the pure parts above are still unit-tested.

bool image_decoder_available(ImageFormat) { return false; }

bool image_convert(const std::string &, ImageFormat, unsigned, DecodeGate *, ImageConversion &out,
                   std::string &why)
{
    out = ImageConversion();
    why = "unsupported";
    return false;
}

#endif

bool images_convertible()
{
    return image_decoder_available(ImageFormat::webp) && image_decoder_available(ImageFormat::avif);
}

namespace {

class ImageConvertTransform : public BodyTransform {
public:
    const char *name() const override { return "image_convert"; }
    bool wants(const Request &req, int status, const std::string &head) const override
    {
        if (req.head() || req.has_flag(kOriginalFlag) || status != 200) return false;
        const std::vector<std::string> ct = values_of(head, "content-type");
        if (ct.size() != 1) return false;
        const ImageFormat f = image_format_of(media_type(ct.front()));
        return f != ImageFormat::none && image_decoder_available(f);
    }
    size_t body_max() const override { return kImageBodyMax; }
    size_t out_max() const override { return kImageOutMax; }
    bool apply(const Request &req, const std::string &body, const std::string &content_type, BodyRewrite &rw,
               std::string &why) const override
    {
        (void)req;
        const ImageFormat f = image_format_of(media_type(content_type));
        ImageConversion c;
        if (!image_convert(body, f, kHtmlImageWidthMax, &gate(), c, why)) return false;
        rw.body.swap(c.body);
        rw.set_headers.push_back({"Content-Type", c.content_type});
        for (const char *h : kImageDropHeaders) rw.drop_headers.push_back(h);
        rw.detail = fmt("from=%s to=%s in=%ux%u out=%ux%u frames=%zu", image_format_name(f), c.alpha ? "png" : "jpeg",
                        c.in_w, c.in_h, c.out_w, c.out_h, c.frames);
        return true;
    }

private:
    // One gate for every connection thread (function-local static: built
    // thread-safely on first use, never destroyed while a thread runs).
    static DecodeGate &gate()
    {
        static DecodeGate *const g = new DecodeGate(kImageDecodeBudgetMax);
        return *g;
    }
};

} // namespace

const BodyTransform &image_convert_transform()
{
    static const ImageConvertTransform t;
    return t;
}

} // namespace sheepssl
