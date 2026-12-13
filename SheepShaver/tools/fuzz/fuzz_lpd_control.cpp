// LibFuzzer + ASan harness for SheepStation's LPD control-file parser and title sanitizer.

#include "printer_policy.h"

#include <cstddef>
#include <cstdint>
#include <string>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (!data || size > 65536)
        return 0;

    std::string input(reinterpret_cast<const char *>(data), size);

    printer::ControlFileInfo cf = printer::parse_control_file(input);
    (void)printer::sanitize_job_title(input);
    std::string safe_title = printer::sanitize_job_title(cf.preferred_title());
    (void)printer::log_token_safe(cf.host);
    (void)printer::log_token_safe(cf.user);

    uint64_t count = 0;
    std::string name;
    (void)printer::parse_subcommand_header(input, count, name);

    size_t nl = input.find('\n');
    if (nl != std::string::npos) {
        uint64_t count2 = 0;
        std::string name2;
        (void)printer::parse_subcommand_header(input.substr(0, nl), count2, name2);
    }

    (void)printer::format_job_log(static_cast<uint64_t>(size),
                                  static_cast<uint64_t>(size),
                                  safe_title,
                                  "/tmp/fuzz-out.ps",
                                  "ps",
                                  "ok");
    return 0;
}
