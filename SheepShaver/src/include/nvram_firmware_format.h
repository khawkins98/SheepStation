#ifndef NS_NVRAM_FIRMWARE_FORMAT_H
#define NS_NVRAM_FIRMWARE_FORMAT_H
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ns_nvram_firmware {
using Bytes = std::vector<uint8_t>;
constexpr size_t bank_bytes = 0x2000;
constexpr size_t image_bytes = 2 * bank_bytes;
// A virtual firmware policy version, NOT the durable Store envelope/layout ID.
constexpr uint32_t newsheep_format_v1 = 1;
// Caller attestation, not proof obtained from bytes or a missing file. A future
// VM owner must establish creation provenance separately before choosing new_device.
// Recovery/update, including interrupted creation, require their own transaction.
enum class CreationContext { unknown, new_device, existing, recovery,
                             interrupted_creation, update };
enum class FormatResult { ok, authority, version, size, not_erased };
// Pure explicit producer: no file access, native publication, defaults or repair.
// Requires exact erased two-bank input AND new-device authority. On any refusal
// both input and output remain unchanged, including when they alias. Success only
// constructs bytes; it proves neither ownership nor durable creation/guest health.
FormatResult format_new_device(CreationContext authority, uint32_t format_version,
                               const Bytes &erased_banks, Bytes &output);
}
#endif
