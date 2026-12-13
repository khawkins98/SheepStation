#ifndef UNCLASSIC_APP_PROFILE_H
#define UNCLASSIC_APP_PROFILE_H

#include <stdint.h>
#include <string.h>

// The process signature is a big-endian Classic OSType. Compare its
// numeric value independently of the host running the protocol tests.
static char profileSlot(uint32_t creator, const void *record, size_t length)
{
    if (!record || length != 6) return 0;
    if (creator == 0x55635762 && !memcmp(record, "1WUcWb", 6)) return 'W';
    if (creator == 0x55634361 && !memcmp(record, "1CUcCa", 6)) return 'C';
    return 0;
}
#endif
