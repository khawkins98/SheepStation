#ifndef UNCLASSIC_SCREEN_H
#define UNCLASSIC_SCREEN_H

enum { cols = 80, rows = 24 };
typedef struct {
    char text[rows][cols];
    int x, y, savedX, savedY, wrap;
    int state, arg, args[2];
} Screen;

void clearScreen(Screen *s);
void feed(Screen *s, unsigned char c);
#endif
