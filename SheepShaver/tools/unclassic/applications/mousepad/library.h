#ifndef UNCLASSIC_LIBRARY_H
#define UNCLASSIC_LIBRARY_H

/* Finder's bundle signature resource supplies the display name only.
 * Linux has already mapped the exact host-selected process before boot. */
static Str31 appTitle;
static int loadTitle(void)
{
    Handle h = Get1Resource('UcLb', 0);
    if (!h) return 0;
    Size size = GetHandleSize(h);
    if (!*h || size < 2 || size > 32) return 0;
    const unsigned char *p = (const unsigned char *)*h;
    if (p[0] != size - 1) return 0;
    for (int i = 1; i < size; i++)
        if (p[i] < 32 || p[i] > 126) return 0;
    memcpy(appTitle, p, size);
    return 1;
}
#define WINDOW_TITLE appTitle
#define ABOUT_TITLE appTitle
#define ABOUT_TEXT "\pOffline Linux session. File and Edit send standard shortcuts. Linux home is temporary. Shared disk changes may persist."
#define STATUS_PREFIX "Linux  /  ARM64"
#define READY_TEXT "Temporary Linux home"
#endif
