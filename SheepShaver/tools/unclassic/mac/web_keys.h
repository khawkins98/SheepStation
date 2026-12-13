#ifndef UNCLASSIC_WEB_KEYS_H
#define UNCLASSIC_WEB_KEYS_H
#include <stddef.h>

/* Classic Event Manager character codes. Reject modifiers that could
 * masquerade as control characters (e.g. Control-C vs keypad Enter). */
static const char *webKey(unsigned char key, unsigned modifiers)
{
    static const char alphabet[][2] = {
        "a","b","c","d","e","f","g","h","i","j","k","l","m",
        "n","o","p","q","r","s","t","u","v","w","x","y","z"
    };
    static const char digits[][2] = {"0","1","2","3","4","5","6","7","8","9"};
    if (modifiers & 0xd900) return NULL; /* Command, Option, Control and right variants */
    if (key >= 'a' && key <= 'z') return alphabet[key-'a'];
    if (key >= 'A' && key <= 'Z') return alphabet[key-'A'];
    if (key >= '0' && key <= '9') return digits[key-'0'];
    switch (key) {
    case ' ': return "space";
    case 8: return "backspace";
    case 3: case '\r': return "enter";
    case 27: return "escape";
    case '\t': return "tab";
    case '.': return "period";
    case '-': return "minus";
    case 28: return "left";
    case 29: return "right";
    case 30: return "up";
    case 31: return "down";
    case 11: return "pageup";
    case 12: return "pagedown";
    case 1: return "home";
    default: return NULL;
    }
}
#endif
