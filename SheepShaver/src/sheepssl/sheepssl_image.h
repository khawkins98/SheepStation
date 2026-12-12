// SheepSSL: WebP/AVIF images converted for classic browsers (#47, M1 slice 5).
//
// Navigator 4.77 and IE 5 decode GIF, JPEG and (mostly) PNG. Old browsers
// send no image/webp in Accept, so most sites already answer with JPEG, but
// sites that link .webp/.avif files directly, or ignore Accept, send formats
// the guest shows as a broken image. With the simplifier on, the bridge runs
// one more ResponseStream body transform, "image_convert", which decodes such
// a response with macOS ImageIO and re-encodes it as JPEG (no transparency)
// or PNG (transparency), at most kHtmlImageWidthMax (800) px wide. The HTML
// simplifier keeps WebP/AVIF-only <img> tags pointing at those URLs instead
// of replacing them with alt text (SimplifyOptions::images_convertible), so a
// simplified page shows its pictures.
//
// Decoding untrusted images is an attack surface inside the emulator
// process, so the order is fixed and every step can refuse:
//   1. wants(): a 200 response to a non-HEAD request without the "View
//      original" mark, with exactly one Content-Type naming image/webp or
//      image/avif, and ImageIO on this Mac decoding that format. HEIC and
//      JPEG XL are deliberately NOT taken even where ImageIO decodes them:
//      sites send them only to browsers that advertise them, and every
//      extra format is one more decoder exposed for no visible gain;
//   2. image_container_ok(): pure checks of the outer container (RIFF/WEBP
//      chunk walk; ISOBMFF top-level box walk with an avif/avis brand), so a
//      body that is not the declared format, or is truncated, never reaches
//      a decoder. ImageIO itself sniffs content and decodes ~60 formats, so
//      this, plus (3), is what keeps a mislabelled TIFF/RAW/ICNS... away
//      from its decoder;
//   3. ImageIO's own sniffed type must equal the declared format's UTI, and
//      the source must report "complete";
//   4. dimensions come from CGImageSourceCopyPropertiesAtIndex (header only)
//      and are bounded BEFORE any pixel is decoded (kImageSideMax,
//      kImagePixelsMax);
//   5. decode memory is reserved from a process-wide DecodeGate first
//      (kImageDecodeBudgetMax): a request waits up to kImageDecodeWaitMs for
//      room and is otherwise relayed unchanged;
//   6. an animated WebP keeps frame 0, deliberately (classic browsers do
//      animate GIF, but re-encoding animation is out of scope). An animated
//      AVIF is sniffed as public.avis, so step 3 refuses it (unit-tested). A
//      frame with no visible pixel at all (ImageIO's answer to an AVIF whose
//      ispe understates the coded size) is refused as "decode";
//   7. any failure relays the original response exactly as received
//      ("image_convert=skipped reason=..."): the guest then shows the same
//      broken image it shows today, never a corrupted stream.
//
// Off (the simplifier off) registers nothing, so image bytes are exactly what
// they were before #47. Linux and other non-Apple builds compile the pure
// parts only: image_decoder_available() is false there, the transform is never
// registered and images_convertible stays false (SheepSSL is macOS-only).
#pragma once
#include "sheepssl_http.h"

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>

// The ImageIO half is built on Apple platforms only. SHEEPSSL_NO_IMAGEIO
// builds the non-Apple variant on a Mac too, so the unit test can check the
// path the Linux CI compiles (nothing registered, images_convertible false).
#if defined(__APPLE__) && !defined(SHEEPSSL_NO_IMAGEIO)
#define SHEEPSSL_HAVE_IMAGEIO 1
#else
#define SHEEPSSL_HAVE_IMAGEIO 0
#endif

namespace sheepssl {

enum class ImageFormat { none, webp, avif };

// Why 8 MiB in: web WebP/AVIF photos are typically 30-500 KB and a large
// hero image 1-3 MB; 8 MiB covers those with headroom. A larger image streams
// through unchanged. It is held whole (the shared HoldBudget counts it, twice
// when chunked) because no decoder can start on a partial body here.
constexpr size_t kImageBodyMax = 8u << 20;
// Why 8 MiB out: the output is at most kImageOutPixelsMax pixels; a JPEG of
// that is well under 1 MB, and even a PNG of incompressible noise with alpha
// is at most ~8 MB (4 bytes/px). Past it the original is relayed.
constexpr size_t kImageOutMax = 8u << 20;
// Bounds read from the header before decoding. WebP's own limit is 16383 per
// side; AVIF has none, so 16384 is a format-neutral cap that every real web
// image meets. 2^24 pixels (16.7 Mpx: 4096x4096, or a 12 Mpx phone photo
// with room) bounds the full-size decode ImageIO may do before it scales:
// 80 MiB at the 5 bytes/px the gate charges (below).
constexpr uint64_t kImageSideMax = 16384;
constexpr uint64_t kImagePixelsMax = uint64_t(1) << 24;
// Output pixel cap: Navigator 4 and IE 5 decode each image into an offscreen
// buffer (up to 4 bytes/px) inside their own fixed Mac OS 9 memory partition,
// typically a few tens of MB. 2,000,000 px is at most 8 MB there, e.g.
// 800x2500: a tall infographic stays readable while one image is unlikely to
// exhaust the browser (the partition sizes in use are UNMEASURED here).
constexpr uint64_t kImageOutPixelsMax = 2000000;
// The process-wide decode memory budget, charged 5 bytes per input pixel plus
// 8 per output pixel (the scaled image and the drawing context). Why 5, not
// the 4 of an RGBA buffer: a 4096x4096 lossless WebP grew the process RSS by
// ~78 MB against a 4-byte charge of 69 MiB (slice 5 review, 2026-12-12), so
// ImageIO holds ~1.2x the decoded frame; 5 bytes covers that. 128 MiB admits
// one maximal decode (80 + 16 MiB) beside typical small ones, while 32
// connections cannot multiply it into gigabytes. Still an estimate: a
// 10/12-bit AVIF may use more inside ImageIO (UNMEASURED).
constexpr size_t kImageDecodeBudgetMax = 128u << 20;
// How long a decode waits for budget before the original is relayed. Image
// requests of one page arrive together; waiting a little converts them in
// turn instead of failing the ones that lost the race.
constexpr unsigned kImageDecodeWaitMs = 10000;
// JPEG quality 0.8: visually clean for photos at a third of the size of 0.95.
constexpr double kImageJpegQuality = 0.8;

// "image/webp" -> webp, "image/avif" -> avif (media type, lower case, as
// media_type() returns), anything else none.
ImageFormat image_format_of(const std::string &media);
const char *image_format_name(ImageFormat f); // "webp", "avif", "none"

// Pure container checks, no decoding. WebP: "RIFF" size "WEBP", the RIFF size
// within the body, and a walk of every chunk header inside it (each within
// the RIFF payload) starting with VP8, VP8L or VP8X. AVIF: an ISOBMFF walk of
// the top-level boxes (32- and 64-bit sizes, size 0 = to the end) where every
// box fits in the body, the first is ftyp with an avif or avis brand, and a
// meta or moov box is present. false with why ("not-webp", "not-avif",
// "truncated", "bad-chunk", "bad-box", "no-image-box").
bool image_container_ok(const std::string &body, ImageFormat f, std::string &why);

// The output size for an oriented w x h input: at most max_width wide and
// kImageOutPixelsMax pixels, aspect ratio kept (each side at least 1 px),
// never enlarged. false with why ("no-size", "too-large-side",
// "too-many-pixels") when the input passes the pre-decode bounds.
bool image_target_size(uint64_t w, uint64_t h, unsigned max_width, unsigned &tw, unsigned &th, std::string &why);

// The bytes a decode reserves from the DecodeGate.
size_t image_decode_charge(uint64_t w, uint64_t h, unsigned tw, unsigned th);

// A counting budget that waits: acquire(n) blocks until n more bytes fit
// under max (or wait_ms passes: false, nothing reserved). n > max fails at
// once. Thread-safe.
class DecodeGate {
public:
    explicit DecodeGate(size_t max) : max_(max) {}
    bool acquire(size_t n, unsigned wait_ms);
    void release(size_t n);
    size_t used() const;
    size_t max() const { return max_; }

    // A reservation released when it goes out of scope, so an exception
    // (bad_alloc inside ImageIO or the encoder) cannot leak the charge and
    // leave every later image "decode-busy". held() is false when acquire
    // failed (then nothing is released).
    class Hold {
    public:
        Hold(DecodeGate *g, size_t n, unsigned wait_ms);
        ~Hold();
        Hold(const Hold &) = delete;
        Hold &operator=(const Hold &) = delete;
        bool held() const { return ok_; }

    private:
        DecodeGate *g_;
        size_t n_;
        bool ok_;
    };

private:
    mutable std::mutex m_;
    std::condition_variable cv_;
    size_t used_ = 0;
    const size_t max_;
};

// One conversion's result.
struct ImageConversion {
    std::string body;
    std::string content_type; // "image/jpeg" or "image/png"
    unsigned in_w = 0, in_h = 0;   // oriented input size
    unsigned out_w = 0, out_h = 0;
    size_t frames = 0;
    bool alpha = false; // the output has transparency (PNG)
};

// Does ImageIO on this Mac decode f? false on non-Apple builds. Decided once
// per process (the OS cannot change under it).
bool image_decoder_available(ImageFormat f);
// Both WebP and AVIF decode here, so the simplifier may keep their URLs
// (SimplifyOptions::images_convertible). LSMinimumSystemVersion is 15.0 and
// ImageIO decodes WebP since macOS 11 and AVIF since macOS 13, so this is
// true on every supported Mac; it is checked anyway so an older or stripped
// system degrades to today's alt text, never to broken images.
bool images_convertible();

// Converts body (declared format f) following steps 2-6 above. false with why
// ("unsupported", the container reasons, "type-mismatch", "incomplete",
// "no-frames", "no-size", "too-large-side", "too-many-pixels", "decode-busy",
// "decode", "encode", "output-too-large") when the caller must relay the
// original. gate may be null (no budget; tests only).
bool image_convert(const std::string &body, ImageFormat f, unsigned max_width, DecodeGate *gate,
                   ImageConversion &out, std::string &why);

// Response headers a converted image must not carry: validators and checksums
// of the original bytes (as kHtmlDropHeaders), and Accept-Ranges, because a
// later Range request would be answered with a slice of the ORIGINAL bytes
// (and a 206 is never converted), splicing WebP into a cached JPEG.
extern const char *const kImageDropHeaders[6];

// The converter as a ResponseStream body transform, named "image_convert".
// Event detail (after the stream's bytes_in/bytes_out): "from=webp to=jpeg
// in=WxH out=WxH frames=N".
// One shared instance; its DecodeGate is process-wide.
const BodyTransform &image_convert_transform();

} // namespace sheepssl
