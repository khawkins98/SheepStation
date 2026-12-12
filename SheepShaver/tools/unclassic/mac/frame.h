#ifndef UNCLASSIC_FRAME_H
#define UNCLASSIC_FRAME_H
#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint32_t revision;
    int undo, inverted;
    unsigned char pixels[4096];
} Frame;

/* Excludes LF. Only successful parses replace the backing image. */
int decode(Frame *frame, int id, const char *line, size_t length);
#endif
