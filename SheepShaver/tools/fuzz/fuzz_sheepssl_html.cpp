// LibFuzzer + ASan harness for #65/#47/#90 SheepSSL HTML simplifier and CSS reducer.

#include "sheepssl_css.h"
#include "sheepssl_html.h"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (!data || size == 0 || size > 131072)
        return 0;

    static const char *const kCharsets[] = {
        "",
        "utf-8",
        "iso-8859-1",
        "windows-1252",
        "macintosh",
        "us-ascii",
        "x-unknown-fuzz",
    };

    const uint8_t flags = data[0];
    const char *charset = kCharsets[flags % (sizeof(kCharsets) / sizeof(kCharsets[0]))];
    const std::string body(reinterpret_cast<const char *>(data + 1), size - 1);

    sheepssl::SimplifyOptions opts;
    opts.banner = (flags & 0x08) != 0;
    opts.images_convertible = (flags & 0x10) != 0;
    opts.max_image_width = (flags & 0x20) ? 1024 : 320;
    if ((flags & 0x40) != 0)
        opts.original_url = "https://example.localhost/path?raw=1";

    std::string out;
    std::string out_content_type;
    std::string why;
    sheepssl::SimplifyStats stats;
    (void)sheepssl::simplify_html(body, charset, opts, out, out_content_type, why, stats);

    // Also exercise srcset, decode-choice, and #90 CSS reduction helpers directly.
    bool bom = false;
    std::string decode_why;
    (void)sheepssl::html_decode_choice(body, charset, bom, decode_why);
    (void)sheepssl::html_pick_srcset(body, opts.max_image_width);

    std::string css_out;
    (void)sheepssl::css_reduce(body, (flags & 0x80) != 0, css_out);
    return 0;
}
