/*
 * input_ux_probe.c - Clean-room Retro68 Classic PowerPC probe for Issue #205
 * Section 3 live Mac OS 9.2.2 v02.28 input UX contracts:
 *
 *   1. mode=alert-capture:
 *      Foreground game-style motion tracking window ("InputUxGame") raising
 *      a standard modal Alert(128, NULL) on host trigger keys ('1' relative
 *      capture, '2' absolute control, '3' keyboard control), recording single
 *      OK dismissal, stray-click absence, resumed motion ('r'), and
 *      background-dialog motion isolation ('b').
 *
 *   2. mode=cursor-latency:
 *      Quiet idle window ("CursorLatencyProbe", 0 VRAM draws during idle 'i')
 *      vs. 60 Hz continuously animated window ('a'), so the host measures
 *      guest cursor update latency and host visible presentation latency
 *      across pointer modes.
 *
 *   3. mode=cmd-period-cancel:
 *      Foreground tool window ("CmdPeriodProbe") supporting:
 *        'r' - responsive blocked operation (progress dialog polling events
 *              for Command-period; logs cancellation + GetKeys release state)
 *        'k' - follow-up unmodified key check (verifies cmdKey is not stuck)
 *        's' - non-polling 5-second TickCount spin (timeout negative control)
 *        'm' - post-timeout follow-up unmodified key check
 *
 * Uses only public Mac OS 9 Toolbox, Dialog Manager, Event Manager, Process
 * Manager, and File Manager APIs (zero SheepStation testbench headers or
 * emulator traps). Reads TestOut:PlanData and writes TestOut:input_ux_journal.txt.
 */

#include <Multiverse.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Minimal HFS volume helpers on TestOut ---- */

typedef struct Journal {
    short refnum;
    short vrefnum;
    Boolean open;
} Journal;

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

static Boolean journal_open(Journal *j, short vref, const char *filename, Boolean append)
{
    FSSpec spec;
    Str255 pname;
    OSErr err;

    memset(j, 0, sizeof *j);
    if (vref == 0)
        return false;
    cstr_to_pstr(filename, pname);
    err = FSMakeFSSpec(vref, kFsRtDirID, pname, &spec);
    if (err != noErr && err != fnfErr)
        return false;
    if (!append) {
        (void)FSpDelete(&spec);
        if (FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript) != noErr)
            return false;
    } else if (err == fnfErr) {
        if (FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript) != noErr)
            return false;
    }
    if (FSpOpenDF(&spec, fsRdWrPerm, &j->refnum) != noErr)
        return false;
    if (append)
        (void)SetFPos(j->refnum, fsFromLEOF, 0);
    j->vrefnum = vref;
    j->open = true;
    return true;
}

static void journal_printf(Journal *j, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    int len;
    long count;

    if (!j->open)
        return;
    va_start(ap, fmt);
    len = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (len <= 0)
        return;
    if (len >= (int)sizeof buf)
        len = (int)sizeof buf - 1;
    count = (long)len;
    (void)FSWrite(j->refnum, &count, buf);
    (void)FlushVol(NULL, j->vrefnum);
}

static void journal_close(Journal *j)
{
    if (!j->open)
        return;
    (void)FSClose(j->refnum);
    (void)FlushVol(NULL, j->vrefnum);
    j->open = false;
}

static Boolean read_plan_data(short vref, char *mode_out, size_t mode_cap,
                              char *nonce_out, size_t nonce_cap)
{
    FSSpec spec;
    Str255 pname;
    short ref = 0;
    char buf[1024];
    long count = (long)(sizeof buf - 1);
    char *line;

    mode_out[0] = '\0';
    nonce_out[0] = '\0';
    if (vref == 0)
        return false;
    cstr_to_pstr("PlanData", pname);
    if (FSMakeFSSpec(vref, kFsRtDirID, pname, &spec) != noErr)
        return false;
    if (FSpOpenDF(&spec, fsRdPerm, &ref) != noErr)
        return false;
    (void)FSRead(ref, &count, buf);
    (void)FSClose(ref);
    if (count < 0)
        count = 0;
    buf[count] = '\0';

    line = buf;
    while (*line) {
        char *eol = line;
        while (*eol && *eol != '\n' && *eol != '\r')
            ++eol;
        if (*eol) {
            *eol = '\0';
            ++eol;
            while (*eol == '\n' || *eol == '\r')
                ++eol;
        }
        if (strncmp(line, "mode=", 5) == 0) {
            snprintf(mode_out, mode_cap, "%s", line + 5);
        } else if (strncmp(line, "nonce=", 6) == 0) {
            snprintf(nonce_out, nonce_cap, "%s", line + 6);
        }
        line = eol;
    }
    return mode_out[0] != '\0';
}

/* ---- KeyMap / Process helpers ---- */

static Boolean keymap_is_down(const uint8_t km[16], int mac_keycode)
{
    if (mac_keycode < 0 || mac_keycode > 127)
        return false;
    return (km[mac_keycode >> 3] & (1u << (mac_keycode & 7))) != 0;
}

static Boolean is_self_front_window(WindowPtr win)
{
    return (win != NULL) && (FrontWindow() == win);
}

static void draw_status_window(WindowPtr win, const char *title, const char *line1,
                               const char *line2)
{
    Rect r;
    Str255 p1, p2;
    (void)title;

    SetPort((GrafPtr)win);
    r = win->portRect;
    EraseRect(&r);
    TextFont(0);
    TextSize(12);

    cstr_to_pstr(line1, p1);
    MoveTo(18, 40);
    DrawString(p1);

    if (line2 && line2[0]) {
        cstr_to_pstr(line2, p2);
        MoveTo(18, 68);
        DrawString(p2);
    }
}

static Point global_mouse_pos(WindowPtr win)
{
    Point pt;
    SetPort((GrafPtr)win);
    GetMouse(&pt);
    LocalToGlobal(&pt);
    return pt;
}

/* ---- Mode 1: alert-capture ---- */

static void run_alert_capture(Journal *j, const char *nonce)
{
    Rect bounds;
    Str255 wtitle;
    WindowPtr win;
    EventRecord evt;
    Point prev_pt, cur_pt;
    unsigned long moves = 0;
    unsigned long dx_abs = 0;
    unsigned long dy_abs = 0;
    unsigned long alerts_run = 0;
    unsigned long start_ticks = TickCount();
    Boolean running = true;

    SetRect(&bounds, 48, 48, 592, 416);
    cstr_to_pstr("InputUxGame", wtitle);
    win = NewWindow(NULL, &bounds, wtitle, true, noGrowDocProc, (WindowPtr)-1, false, 0);
    if (!win) {
        journal_printf(j, "FAIL ALERT_CAPTURE reason=no_window\n");
        return;
    }
    draw_status_window(win, "InputUxGame",
                       "Mode: alert-capture (foreground motion tracking)",
                       "Keys: 0=reset 1=rel-alert 2=abs-alert 3=kbd-alert r=resume b=bg q=quit");
    prev_pt = global_mouse_pos(win);
    journal_printf(j, "READY mode=alert-capture nonce=%s cursor=%d,%d\n",
                   nonce, (int)prev_pt.h, (int)prev_pt.v);

    while (running) {
        if (TickCount() - start_ticks > 60UL * 240UL) {
            journal_printf(j, "FAIL ALERT_CAPTURE reason=safety_timeout\n");
            break;
        }
        cur_pt = global_mouse_pos(win);
        if (cur_pt.h != prev_pt.h || cur_pt.v != prev_pt.v) {
            int dx = (int)cur_pt.h - (int)prev_pt.h;
            int dy = (int)cur_pt.v - (int)prev_pt.v;
            moves++;
            dx_abs += (unsigned long)(dx < 0 ? -dx : dx);
            dy_abs += (unsigned long)(dy < 0 ? -dy : dy);
            prev_pt = cur_pt;
        }

        if (WaitNextEvent(everyEvent, &evt, 1, NULL)) {
            if (evt.what == updateEvt && (WindowPtr)evt.message == win) {
                BeginUpdate(win);
                draw_status_window(win, "InputUxGame",
                                   "Mode: alert-capture (foreground motion tracking)",
                                   "Waiting for host commands");
                EndUpdate(win);
            } else if (evt.what == keyDown || evt.what == autoKey) {
                char ch = (char)(evt.message & charCodeMask);
                if (ch == '0') {
                    moves = 0;
                    dx_abs = 0;
                    dy_abs = 0;
                    prev_pt = global_mouse_pos(win);
                    journal_printf(j, "PHASE_RESET cursor=%d,%d front_self=%d\n",
                                   (int)prev_pt.h, (int)prev_pt.v,
                                   is_self_front_window(win) ? 1 : 0);
                } else if (ch == '1' || ch == '2' || ch == '3') {
                    const char *tag = (ch == '1') ? "rel_capture"
                                    : (ch == '2') ? "abs_control"
                                                  : "kbd_control";
                    unsigned long pre_moves = moves;
                    unsigned long pre_dx = dx_abs;
                    unsigned long pre_dy = dy_abs;
                    unsigned long t0 = TickCount();
                    short item;
                    unsigned long stray_clicks = 0;
                    unsigned long drain_until;
                    EventRecord devt;

                    item = Alert(128, NULL);
                    alerts_run++;

                    /* Verify no stray duplicate click leaked onto the game window. */
                    drain_until = TickCount() + 4;
                    while (TickCount() < drain_until) {
                        if (WaitNextEvent(mDownMask | updateMask, &devt, 1, NULL)) {
                            if (devt.what == mouseDown) {
                                stray_clicks++;
                            } else if (devt.what == updateEvt && (WindowPtr)devt.message == win) {
                                BeginUpdate(win);
                                draw_status_window(win, "InputUxGame",
                                                   "Alert dismissed; motion resumed", tag);
                                EndUpdate(win);
                            }
                        }
                    }

                    /* Reset post-dismissal counters so host 'r' reports resumed motion only. */
                    prev_pt = global_mouse_pos(win);
                    moves = 0;
                    dx_abs = 0;
                    dy_abs = 0;
                    journal_printf(j,
                                   "PASS ALERT_DISMISSED tag=%s item=%d alert_calls=1 "
                                   "pre_moves=%lu pre_dx=%lu pre_dy=%lu ticks=%lu "
                                   "stray_mousedown=%lu front_self=%d cursor=%d,%d\n",
                                   tag, (int)item, pre_moves, pre_dx, pre_dy,
                                   (unsigned long)(TickCount() - t0), stray_clicks,
                                   is_self_front_window(win) ? 1 : 0,
                                   (int)prev_pt.h, (int)prev_pt.v);
                } else if (ch == 'r' || ch == 'R') {
                    cur_pt = global_mouse_pos(win);
                    journal_printf(j,
                                   "PASS MOTION_RESUME moves=%lu dx_abs=%lu dy_abs=%lu "
                                   "front_self=%d cursor=%d,%d\n",
                                   moves, dx_abs, dy_abs,
                                   is_self_front_window(win) ? 1 : 0,
                                   (int)cur_pt.h, (int)cur_pt.v);
                } else if (ch == 'b' || ch == 'B') {
                    cur_pt = global_mouse_pos(win);
                    journal_printf(j,
                                   "PASS BG_DIALOG_MOTION moves=%lu dx_abs=%lu dy_abs=%lu "
                                   "front_self=%d cursor=%d,%d\n",
                                   moves, dx_abs, dy_abs,
                                   is_self_front_window(win) ? 1 : 0,
                                   (int)cur_pt.h, (int)cur_pt.v);
                } else if (ch == 'q' || ch == 'Q') {
                    running = false;
                }
            }
        }
    }

    DisposeWindow(win);
    journal_printf(j, "SUMMARY mode=alert-capture alerts=%lu done=1\n", alerts_run);
}

/* ---- Mode 2: cursor-latency ---- */

static void run_cursor_latency(Journal *j, const char *nonce)
{
    Rect bounds, anim_rect;
    Str255 wtitle;
    WindowPtr win;
    EventRecord evt;
    Point prev_pt, cur_pt;
    Boolean animating = false;
    Boolean running = true;
    unsigned long idle_loops = 0;
    unsigned long anim_frames = 0;
    unsigned long guest_moves = 0;
    unsigned long last_anim_tick = 0;
    unsigned long start_ticks = TickCount();
    const Pattern *pats[4];

    pats[0] = &qd.white;
    pats[1] = &qd.ltGray;
    pats[2] = &qd.gray;
    pats[3] = &qd.dkGray;

    SetRect(&bounds, 40, 48, 600, 430);
    cstr_to_pstr("CursorLatencyProbe", wtitle);
    win = NewWindow(NULL, &bounds, wtitle, true, noGrowDocProc, (WindowPtr)-1, false, 0);
    if (!win) {
        journal_printf(j, "FAIL CURSOR_LATENCY reason=no_window\n");
        return;
    }
    SetRect(&anim_rect, 40, 110, 200, 270);
    draw_status_window(win, "CursorLatencyProbe",
                       "Mode: cursor-latency (IDLE - zero VRAM draws)",
                       "Keys: i=idle a=animated q=quit");
    prev_pt = global_mouse_pos(win);
    journal_printf(j, "READY mode=cursor-latency nonce=%s cursor=%d,%d\n",
                   nonce, (int)prev_pt.h, (int)prev_pt.v);

    while (running) {
        if (TickCount() - start_ticks > 60UL * 240UL) {
            journal_printf(j, "FAIL CURSOR_LATENCY reason=safety_timeout\n");
            break;
        }
        cur_pt = global_mouse_pos(win);
        if (cur_pt.h != prev_pt.h || cur_pt.v != prev_pt.v) {
            guest_moves++;
            prev_pt = cur_pt;
        }

        if (animating) {
            unsigned long now = TickCount();
            if (now != last_anim_tick) {
                last_anim_tick = now;
                SetPort((GrafPtr)win);
                FillRect(&anim_rect, pats[anim_frames & 3u]);
                FrameRect(&anim_rect);
                anim_frames++;
            }
        } else {
            idle_loops++;
        }

        if (WaitNextEvent(everyEvent, &evt, animating ? 0 : 1, NULL)) {
            if (evt.what == updateEvt && (WindowPtr)evt.message == win) {
                BeginUpdate(win);
                draw_status_window(win, "CursorLatencyProbe",
                                   animating ? "Mode: cursor-latency (ANIMATED ~60Hz)"
                                             : "Mode: cursor-latency (IDLE - zero VRAM draws)",
                                   "Keys: i=idle a=animated q=quit");
                EndUpdate(win);
            } else if (evt.what == keyDown || evt.what == autoKey) {
                char ch = (char)(evt.message & charCodeMask);
                if (ch == 'a' || ch == 'A') {
                    animating = true;
                    last_anim_tick = 0;
                    draw_status_window(win, "CursorLatencyProbe",
                                       "Mode: cursor-latency (ANIMATED ~60Hz)",
                                       "Continuously redrawing animation box");
                    journal_printf(j, "PHASE state=animated anim_frames=%lu guest_moves=%lu\n",
                                   anim_frames, guest_moves);
                } else if (ch == 'i' || ch == 'I') {
                    animating = false;
                    draw_status_window(win, "CursorLatencyProbe",
                                       "Mode: cursor-latency (IDLE - zero VRAM draws)",
                                       "Quiet desktop control");
                    journal_printf(j, "PHASE state=idle idle_loops=%lu guest_moves=%lu\n",
                                   idle_loops, guest_moves);
                } else if (ch == 'q' || ch == 'Q') {
                    running = false;
                }
            }
        }
    }

    DisposeWindow(win);
    journal_printf(j, "PASS CURSOR_LATENCY idle_loops=%lu anim_frames=%lu guest_moves=%lu\n",
                   idle_loops, anim_frames, guest_moves);
    journal_printf(j, "SUMMARY mode=cursor-latency done=1\n");
}

/* ---- Mode 3: cmd-period-cancel ---- */

static Boolean is_command_period_event(const EventRecord *evt)
{
    char ch;
    int keycode;
    if (evt->what != keyDown && evt->what != autoKey)
        return false;
    if ((evt->modifiers & cmdKey) == 0)
        return false;
    ch = (char)(evt->message & charCodeMask);
    keycode = (int)((evt->message & keyCodeMask) >> 8);
    return (ch == '.') || (keycode == 0x2f);
}

static void run_cmd_period_cancel(Journal *j, const char *nonce)
{
    Rect bounds;
    Str255 wtitle;
    WindowPtr win;
    EventRecord evt;
    Boolean running = true;
    unsigned long start_ticks = TickCount();
    int responsive_done = 0;
    int nonpoll_done = 0;

    SetRect(&bounds, 50, 50, 580, 380);
    cstr_to_pstr("CmdPeriodProbe", wtitle);
    win = NewWindow(NULL, &bounds, wtitle, true, noGrowDocProc, (WindowPtr)-1, false, 0);
    if (!win) {
        journal_printf(j, "FAIL CMD_PERIOD reason=no_window\n");
        return;
    }
    draw_status_window(win, "CmdPeriodProbe",
                       "Mode: cmd-period-cancel",
                       "Keys: r=responsive-block k=mod-check s=nonpoll-spin m=post-spin q=quit");
    journal_printf(j, "READY mode=cmd-period-cancel nonce=%s front_self=%d\n",
                   nonce, is_self_front_window(win) ? 1 : 0);

    while (running) {
        if (TickCount() - start_ticks > 60UL * 240UL) {
            journal_printf(j, "FAIL CMD_PERIOD reason=safety_timeout\n");
            break;
        }
        if (WaitNextEvent(everyEvent, &evt, 1, NULL)) {
            if (evt.what == updateEvt && (WindowPtr)evt.message == win) {
                BeginUpdate(win);
                draw_status_window(win, "CmdPeriodProbe",
                                   "Mode: cmd-period-cancel",
                                   "Ready for host commands");
                EndUpdate(win);
            } else if (evt.what == keyDown || evt.what == autoKey) {
                char ch = (char)(evt.message & charCodeMask);
                Boolean cmd_mod = (evt.modifiers & cmdKey) != 0;

                if (ch == 'r' || ch == 'R') {
                    DialogPtr dlg = GetNewDialog(129, NULL, (WindowPtr)-1);
                    unsigned long t0 = TickCount();
                    Boolean canceled = false;
                    uint8_t km[16];
                    unsigned long wait_up_until;

                    if (dlg) {
                        SetPort((GrafPtr)dlg);
                        DrawDialog(dlg);
                    }
                    /* Responsive blocked operation polling for Command-period (up to 30s). */
                    while ((TickCount() - t0) < 60UL * 30UL) {
                        EventRecord bevt;
                        if (WaitNextEvent(everyEvent, &bevt, 1, NULL)) {
                            if (is_command_period_event(&bevt)) {
                                canceled = true;
                                break;
                            }
                            if (dlg && IsDialogEvent(&bevt)) {
                                DialogPtr hd = NULL;
                                short hi = 0;
                                (void)DialogSelect(&bevt, &hd, &hi);
                            }
                        }
                    }
                    if (dlg)
                        DisposeDialog(dlg);
                    draw_status_window(win, "CmdPeriodProbe",
                                       canceled ? "Responsive block CANCELED by Command-period"
                                                : "Responsive block TIMED OUT",
                                       "Send 'k' for modifier-release check");

                    /* Allow brief window for key-up delivery, then inspect GetKeys. */
                    wait_up_until = TickCount() + 20;
                    memset(km, 0, sizeof km);
                    while (TickCount() < wait_up_until) {
                        EventRecord uevt;
                        (void)WaitNextEvent(keyUpMask, &uevt, 1, NULL);
                        GetKeys(km);
                        if (!keymap_is_down(km, 0x37) && !keymap_is_down(km, 0x2f))
                            break;
                    }
                    GetKeys(km);
                    if (canceled) {
                        responsive_done = 1;
                        journal_printf(j,
                                       "PASS RESPONSIVE_CANCEL canceled=1 elapsed_ticks=%lu "
                                       "cmd_still_down=%d period_still_down=%d\n",
                                       (unsigned long)(TickCount() - t0),
                                       keymap_is_down(km, 0x37) ? 1 : 0,
                                       keymap_is_down(km, 0x2f) ? 1 : 0);
                    } else {
                        journal_printf(j,
                                       "FAIL RESPONSIVE_CANCEL canceled=0 elapsed_ticks=%lu\n",
                                       (unsigned long)(TickCount() - t0));
                    }
                } else if (ch == 'k' || ch == 'K') {
                    uint8_t km[16];
                    GetKeys(km);
                    journal_printf(j,
                                   "PASS MODIFIER_RELEASE key=%c cmd_mod=%d cmd_key=%d period_key=%d\n",
                                   ch, cmd_mod ? 1 : 0,
                                   keymap_is_down(km, 0x37) ? 1 : 0,
                                   keymap_is_down(km, 0x2f) ? 1 : 0);
                } else if (ch == 's' || ch == 'S') {
                    unsigned long t0 = TickCount();
                    unsigned long spin_target = 60UL * 5UL; /* 5-second non-polling spin */
                    draw_status_window(win, "CmdPeriodProbe",
                                       "Non-Polling Spin Active (5s, zero event polling)",
                                       "Host Command-period MUST time out cleanly");
                    /* Deliberately do NOT call WaitNextEvent / EventAvail / GetNextEvent. */
                    while ((TickCount() - t0) < spin_target) {
                        /* Pure guest CPU busy-wait (timeout negative control). */
                    }
                    FlushEvents(everyEvent, 0);
                    nonpoll_done = 1;
                    draw_status_window(win, "CmdPeriodProbe",
                                       "Non-Polling Spin Complete",
                                       "Send 'm' for post-timeout modifier check");
                    journal_printf(j, "PASS NONPOLL_FINISHED polled_during_spin=0 spin_ticks=%lu\n",
                                   (unsigned long)(TickCount() - t0));
                } else if (ch == 'm' || ch == 'M') {
                    uint8_t km[16];
                    GetKeys(km);
                    journal_printf(j,
                                   "PASS POST_TIMEOUT_CLEAN key=%c cmd_mod=%d cmd_key=%d period_key=%d\n",
                                   ch, cmd_mod ? 1 : 0,
                                   keymap_is_down(km, 0x37) ? 1 : 0,
                                   keymap_is_down(km, 0x2f) ? 1 : 0);
                } else if (ch == 'q' || ch == 'Q') {
                    running = false;
                }
            }
        }
    }

    DisposeWindow(win);
    journal_printf(j, "SUMMARY mode=cmd-period-cancel responsive=%d nonpoll=%d done=1\n",
                   responsive_done, nonpoll_done);
}

/* ---- Mode 4: kbd-restart-207 (live #207 tap timing, dual-Ctrl, recapture/restart reset) ---- */

static int count_keys_down(const uint8_t km[16])
{
    int i, n = 0;
    for (i = 0; i < 128; ++i) {
        if (keymap_is_down(km, i))
            n++;
    }
    return n;
}

static void run_kbd_restart_207(Journal *j, const char *nonce)
{
    Rect bounds;
    Str255 wtitle;
    WindowPtr win;
    EventRecord evt;
    Point prev_pt, cur_pt;
    uint8_t km[16];
    unsigned long moves = 0, dx_abs = 0, dy_abs = 0;
    unsigned long start_ticks = TickCount();
    Boolean running = true;
    Boolean recording = false;
    char word[64];
    int word_len = 0;
    int word_any_cmd = 0;
    int word_any_ctrl = 0;
    long kchr_id = GetScriptVariable(smRoman, smScriptKeys);

    SetRect(&bounds, 50, 50, 580, 380);
    cstr_to_pstr("KbdRestart207", wtitle);
    win = NewWindow(NULL, &bounds, wtitle, true, noGrowDocProc, (WindowPtr)-1, false, 0);
    if (!win) {
        journal_printf(j, "FAIL KBD_RESTART_207 reason=no_window\n");
        return;
    }
    draw_status_window(win, "KbdRestart207",
                       "Mode: kbd-restart-207 (#207 live tap/dual-Ctrl/restart checks)",
                       "Keys: [=start ]=end c=ctrl-check 0=reset m=motion q=quit");
    memset(km, 0, sizeof km);
    GetKeys(km);
    prev_pt = global_mouse_pos(win);
    journal_printf(j,
                   "READY mode=kbd-restart-207 nonce=%s button_down=%d keys_down=%d "
                   "kchr=%ld cursor=%d,%d\n",
                   nonce, Button() ? 1 : 0, count_keys_down(km), kchr_id,
                   (int)prev_pt.h, (int)prev_pt.v);

    while (running) {
        if (TickCount() - start_ticks > 60UL * 240UL) {
            journal_printf(j, "FAIL KBD_RESTART_207 reason=safety_timeout\n");
            break;
        }
        cur_pt = global_mouse_pos(win);
        if (cur_pt.h != prev_pt.h || cur_pt.v != prev_pt.v) {
            int dx = (int)cur_pt.h - (int)prev_pt.h;
            int dy = (int)cur_pt.v - (int)prev_pt.v;
            moves++;
            dx_abs += (unsigned long)(dx < 0 ? -dx : dx);
            dy_abs += (unsigned long)(dy < 0 ? -dy : dy);
            prev_pt = cur_pt;
        }
        if (WaitNextEvent(everyEvent, &evt, 1, NULL)) {
            if (evt.what == updateEvt && (WindowPtr)evt.message == win) {
                BeginUpdate(win);
                draw_status_window(win, "KbdRestart207",
                                   "Mode: kbd-restart-207 (#207 live checks)",
                                   "Active");
                EndUpdate(win);
            } else if (evt.what == keyDown || evt.what == autoKey) {
                char ch = (char)(evt.message & charCodeMask);
                int keycode = (int)((evt.message & keyCodeMask) >> 8);
                if (recording) {
                    if (ch == ']') {
                        word[word_len] = '\0';
                        recording = false;
                        journal_printf(j,
                                       "PASS TYPED_WORD text=%s len=%d any_cmd=%d any_ctrl=%d\n",
                                       word, word_len, word_any_cmd, word_any_ctrl);
                    } else if (word_len < (int)(sizeof word - 1)) {
                        word[word_len++] = (ch >= 0x20 && ch <= 0x7e) ? ch : '?';
                        if (evt.modifiers & cmdKey) word_any_cmd = 1;
                        if (evt.modifiers & 0x9000) word_any_ctrl = 1; /* controlKey | rightControlKey */
                    }
                } else if (ch == '[') {
                    recording = true;
                    word_len = 0;
                    word_any_cmd = 0;
                    word_any_ctrl = 0;
                } else if (keycode == 0x08 /* 'c' even with Control held */) {
                    int lctrl_down, rctrl_down;
                    memset(km, 0, sizeof km);
                    GetKeys(km);
                    /* Mac OS KMAP maps ADB Left Control (0x36) -> vkey 0x3b and
                     * ADB Right Control (0x7d) -> vkey 0x3e in GetKeys(). */
                    lctrl_down = keymap_is_down(km, 0x3b) || keymap_is_down(km, 0x36);
                    rctrl_down = keymap_is_down(km, 0x3e) || keymap_is_down(km, 0x7d);
                    journal_printf(j,
                                   "PASS DUAL_CTRL_CHECK ctrl_mod=%d lctrl=%d rctrl=%d "
                                   "mod=0x%04x char=0x%02x\n",
                                   (evt.modifiers & 0x9000) ? 1 : 0,
                                   lctrl_down ? 1 : 0,
                                   rctrl_down ? 1 : 0,
                                   (unsigned int)evt.modifiers,
                                   (unsigned char)ch);
                } else if (ch == '0') {
                    moves = 0;
                    dx_abs = 0;
                    dy_abs = 0;
                    prev_pt = global_mouse_pos(win);
                } else if (ch == 'm' || ch == 'M') {
                    cur_pt = global_mouse_pos(win);
                    journal_printf(j,
                                   "PASS REL_MOTION moves=%lu dx_abs=%lu dy_abs=%lu "
                                   "button_down=%d cursor=%d,%d\n",
                                   moves, dx_abs, dy_abs, Button() ? 1 : 0,
                                   (int)cur_pt.h, (int)cur_pt.v);
                } else if (ch == 'q' || ch == 'Q') {
                    running = false;
                }
            }
        }
    }

    DisposeWindow(win);
    journal_printf(j, "SUMMARY mode=kbd-restart-207 done=1\n");
}

int main(void)
{
    short vref = 0;
    Journal j;
    char mode[64];
    char nonce[64];
    Boolean append_mode;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();
    FlushEvents(everyEvent, 0);

    (void)find_testout_vref(&vref);
    if (!read_plan_data(vref, mode, sizeof mode, nonce, sizeof nonce)) {
        snprintf(mode, sizeof mode, "alert-capture");
        snprintf(nonce, sizeof nonce, "default");
    }
    append_mode = (strcmp(mode, "kbd-restart-207") == 0);
    (void)journal_open(&j, vref, "input_ux_journal.txt", append_mode);

    if (strcmp(mode, "alert-capture") == 0) {
        run_alert_capture(&j, nonce);
    } else if (strcmp(mode, "cursor-latency") == 0) {
        run_cursor_latency(&j, nonce);
    } else if (strcmp(mode, "cmd-period-cancel") == 0) {
        run_cmd_period_cancel(&j, nonce);
    } else if (strcmp(mode, "kbd-restart-207") == 0) {
        run_kbd_restart_207(&j, nonce);
    } else {
        journal_printf(&j, "FAIL UNKNOWN_MODE mode=%s\n", mode);
    }

    journal_close(&j);
    return 0;
}
