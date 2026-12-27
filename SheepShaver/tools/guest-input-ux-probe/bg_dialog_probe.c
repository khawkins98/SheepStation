/*
 * bg_dialog_probe.c - Clean-room Retro68 Classic PPC companion app for
 * Issue #205 Section 3 (background-dialog negative control).
 *
 * Opens a visible dialog window ("BgDialogAlert" with an OK button) and stays
 * open behind InputUxProbe. Counts any clicks hitting its dialog or OK button
 * and writes a receipt to TestOut:bg_dialog_journal.txt on clean quit ('q' or
 * safety timeout). Uses only public Mac OS 9 Toolbox APIs.
 */

#include <Multiverse.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static void cstr_to_pstr(const char *src, Str255 dst)
{
    size_t n = strlen(src);
    if (n > 255)
        n = 255;
    dst[0] = (unsigned char)n;
    memcpy(dst + 1, src, n);
}

static Boolean find_testout_vref(short *out_vref)
{
    HParamBlockRec pb;
    Str63 vname;
    short idx;
    const char *want = "TestOut";
    size_t wlen = strlen(want);

    for (idx = 1; idx <= 32; ++idx) {
        memset(&pb, 0, sizeof pb);
        memset(vname, 0, sizeof vname);
        pb.volumeParam.ioNamePtr = vname;
        pb.volumeParam.ioVolIndex = idx;
        if (PBHGetVInfoSync(&pb) != noErr)
            break;
        if ((size_t)vname[0] == wlen && memcmp(vname + 1, want, wlen) == 0) {
            *out_vref = pb.volumeParam.ioVRefNum;
            return true;
        }
    }
    return false;
}

enum { kFsRtDirID = 2 };

static void write_journal(short vref, unsigned long ok_clicks,
                          unsigned long win_clicks, unsigned long alive_ticks,
                          const char *exit_reason)
{
    FSSpec spec;
    Str255 pname;
    short ref = 0;
    char buf[256];
    long count;
    int len;

    if (vref == 0)
        return;
    cstr_to_pstr("bg_dialog_journal.txt", pname);
    if (FSMakeFSSpec(vref, kFsRtDirID, pname, &spec) != noErr &&
        FSMakeFSSpec(vref, kFsRtDirID, pname, &spec) != fnfErr) {
        return;
    }
    (void)FSpDelete(&spec);
    if (FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript) != noErr)
        return;
    if (FSpOpenDF(&spec, fsRdWrPerm, &ref) != noErr)
        return;
    len = snprintf(buf, sizeof buf,
                   "PASS BG_DIALOG_STATUS ok_clicks=%lu win_clicks=%lu "
                   "alive_ticks=%lu exit=%s\n",
                   ok_clicks, win_clicks, alive_ticks, exit_reason);
    if (len > 0) {
        count = (long)len;
        (void)FSWrite(ref, &count, buf);
    }
    (void)FSClose(ref);
    (void)FlushVol(NULL, vref);
}

int main(void)
{
    DialogPtr dlg;
    EventRecord evt;
    short vref = 0;
    unsigned long start_ticks;
    unsigned long ok_clicks = 0;
    unsigned long win_clicks = 0;
    const char *exit_reason = "timeout";
    Boolean running = true;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();
    FlushEvents(everyEvent, 0);

    (void)find_testout_vref(&vref);
    dlg = GetNewDialog(128, NULL, (WindowPtr)-1);
    if (!dlg) {
        write_journal(vref, 0, 0, 0, "no_dialog");
        return 1;
    }
    SetPort((GrafPtr)dlg);
    DrawDialog(dlg);

    start_ticks = TickCount();
    while (running) {
        unsigned long elapsed = TickCount() - start_ticks;
        if (elapsed > 60UL * 180UL) {
            exit_reason = "safety_timeout";
            break;
        }
        if (WaitNextEvent(everyEvent, &evt, 4, NULL)) {
            DialogPtr hit_dlg = NULL;
            short hit_item = 0;

            if (evt.what == keyDown || evt.what == autoKey) {
                char ch = (char)(evt.message & charCodeMask);
                if (ch == 'q' || ch == 'Q') {
                    exit_reason = "key_q";
                    running = false;
                    continue;
                }
            } else if (evt.what == mouseDown) {
                win_clicks++;
            }

            if (IsDialogEvent(&evt)) {
                if (DialogSelect(&evt, &hit_dlg, &hit_item)) {
                    if (hit_dlg == dlg && hit_item == 1) {
                        ok_clicks++;
                    }
                }
            }
        }
    }

    DisposeDialog(dlg);
    write_journal(vref, ok_clicks, win_clicks, TickCount() - start_ticks, exit_reason);
    return 0;
}
