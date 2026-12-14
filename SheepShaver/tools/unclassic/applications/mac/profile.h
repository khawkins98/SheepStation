#ifndef UNCLASSIC_APP_PROFILE_H
#define UNCLASSIC_APP_PROFILE_H

#include <stdint.h>
#include <string.h>

// The process signature is a big-endian Classic OSType. Compare its
// bytes independently of the host running the protocol tests. The
// overlay supplies no menu, title or endpoint outside this closed list.
typedef struct {
    char record[7];
    const char *name;
} AppProfile;

static const AppProfile *matchProfile(uint32_t creator, const void *record, size_t length)
{
    static const AppProfile profiles[] = {
        {"1WUcWb", "Firefox"}, {"1CUcCa", "Calculator"},
        {"1MUcMp", "Mousepad"}, {"1AUcAw", "AbiWord"},
        {"1GUcGn", "Gnumeric"}, {"1RUcRi", "Ristretto"},
        {"1LUcWr", "Writer"}, {"1PUc20", "2048"}
    };
    if (!record || length != 6) return NULL;
    const unsigned char signature[] = {creator >> 24, creator >> 16, creator >> 8, creator};
    for (size_t i = 0; i < sizeof profiles / sizeof profiles[0]; i++) {
        const AppProfile *p = &profiles[i];
        if (!memcmp(record, p->record, length) && !memcmp(signature, p->record + 2, 4))
            return p;
    }
    return NULL;
}
#endif
