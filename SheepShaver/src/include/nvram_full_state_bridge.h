#ifndef NS_NVRAM_FULL_STATE_BRIDGE_H
#define NS_NVRAM_FULL_STATE_BRIDGE_H
#include <cstddef>
#include <cstdint>
// Private fixed Rust symbols. No function pointer or role-list registration
// exists. Strings are copied out while the registry lock retains their owner.
extern "C" {
int ns_full_state_capture_actual_profile(int, const char *, uint64_t, uint64_t, uint64_t *);
int ns_full_state_release_profile(uint64_t);
int ns_full_state_hash_file(int, char *);
int ns_full_state_archive_prefs_valid(int);
int ns_full_state_begin_publication(uint64_t, int, uint64_t *);
int ns_full_state_check_publication(uint64_t, uint64_t);
int ns_full_state_end_publication(uint64_t, uint64_t);
int ns_full_state_publish_restored_profile(uint64_t, uint64_t, const char *, const uint8_t *, size_t, int *);
int ns_full_state_capture_pending_profile(int, const char *, uint64_t, uint64_t, uint64_t *);
int ns_full_state_settle_own_publication(uint64_t, const char *);
int ns_full_state_resume_projection_valid(uint64_t, const uint8_t *, size_t, const uint8_t *, size_t);
int ns_full_state_profile_field(uint64_t, uint32_t, uint8_t *, size_t, size_t *);
int ns_full_state_archive_profile_valid(uint64_t, const uint8_t *, size_t);
int ns_full_state_profile_role_count(uint64_t, size_t *);
int ns_full_state_profile_role(uint64_t, size_t, uint32_t, char *, size_t, size_t *, int *);
}
#endif
