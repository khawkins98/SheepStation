#ifndef UNCLASSIC_EDITOR_KEYS_H
#define UNCLASSIC_EDITOR_KEYS_H

#include "../../mac/web_keys.h"

// The standalone Mousepad pilot accepts uppercase but only the library
// and shared workers understand the complete printable US punctuation set.
static const char *editorKey(unsigned char ch, unsigned modifiers, int punctuation, char literal[2])
{
    const char *name = webKey(ch, modifiers);
    if ((name && ch >= 'A' && ch <= 'Z') ||
        (!name && punctuation && ch >= '!' && ch <= '~' && !(modifiers & 0xd900))) {
        literal[0] = (char)ch;
        literal[1] = 0;
        return literal;
    }
    return name;
}
#endif
