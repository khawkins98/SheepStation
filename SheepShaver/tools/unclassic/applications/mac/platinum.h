#ifndef UC_PLATINUM_H
#define UC_PLATINUM_H

/* Same Appearance Manager selectors as SheepKit. Multiverse omits these. */
extern pascal SInt32 RegisterAppearanceClient(void);
extern pascal SInt32 SetThemeWindowBackground(WindowPtr, short, Boolean);
extern pascal SInt32 GetThemeTextColor(short, short, Boolean, RGBColor *);

static void themeInk(void)
{
    RGBColor ink;
    if (GetThemeTextColor(1, 32, true, &ink) == noErr) RGBForeColor(&ink);
    else ForeColor(blackColor);
}

/* Bound user-provided names in pixels, including in narrow wrapper windows. */
static void fitted(short x, short y, short width, const char *s)
{
    short n = (short)strlen(s);
    int clipped = TextWidth((Ptr)s, 0, n) > width;
    if (clipped) {
        width -= CharWidth(0xc9);
        while (n && TextWidth((Ptr)s, 0, n) > width) --n;
    }
    MoveTo(x, y);
    DrawText((Ptr)s, 0, n);
    if (clipped) DrawChar(0xc9);
}
#endif
