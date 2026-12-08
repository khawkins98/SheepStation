#ifndef CLASSIC_SOFTWARE_COPY_H
#define CLASSIC_SOFTWARE_COPY_H

#include <Multiverse.h>
#include <stddef.h>

typedef enum {
    kApplication,
    kExtension,
    kControlPanel,
    kTheme
} Destination;

typedef void (*ClassicCopyYieldFn)(void *ctx);

OSErr classic_folder_id(FSSpec *folder, long *directory);
Boolean classic_install(FSSpec *source, Destination kind, char *status, size_t capacity,
                        ClassicCopyYieldFn yield_fn, void *yield_ctx);

#endif
