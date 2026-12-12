#ifndef UNCLASSIC_CALC_PROTOCOL_H
#define UNCLASSIC_CALC_PROTOCOL_H
#include <stddef.h>
#include <stdint.h>

enum { calcWidth = 512, calcHeight = 384, pixelBytes = calcWidth * calcHeight / 8,
       replyLimit = pixelBytes * 2 + 14, maxCommands = 32, commandSize = 32 };

typedef struct {
    uint32_t revision;
    unsigned char pixels[pixelBytes];
    char line[replyLimit];
    size_t used;
    char commands[maxCommands][commandSize];
    size_t head, count, sent;
} Calculator;

int addCommand(Calculator *c, const char *request);
const char *calcKey(unsigned char key);
/* -1 invalid, 0 incomplete, 1 complete */
int receiveReply(Calculator *c, const char *bytes, size_t count);
#endif
