#ifndef UNCLASSIC_FRAME_H
#define UNCLASSIC_FRAME_H
#include <stdint.h>
#include <stddef.h>

/* Only these three actions can be bound to the Scene menu. */
enum { maxEntries = 3, maxLabel = 24, maxReply = 8212 + maxEntries * (7 + maxLabel + 1) };
typedef struct {
    char verb[7];
    char label[maxLabel + 1];
} SceneEntry;

typedef struct {
    int count;
    SceneEntry entries[maxEntries];
    uint32_t revision;
    int undo, inverted;
    unsigned char pixels[4096];
} Frame;

/* Excludes LF. Only successful parses replace the backing image. */
int decode(Frame *frame, int id, const char *line, size_t length);
#endif
