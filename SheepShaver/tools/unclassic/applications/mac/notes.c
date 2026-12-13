#define UNCLASSIC_NOTES 1
#include "../../mac/bridge.h"
#include <stdio.h>
typedef struct {
    char name[17], text[193];
    int dirty;
} Doc;
static Doc docs[2];
static WindowPtr windows[2];
static int online, quit, editing = -1;
static char mode, name[17], token[17], tag[9], version, revision[24], status[64];
static int active(void) {
    WindowPtr w = FrontWindow();
    return w == windows[0] ? 0 : w == windows[1] ? 1 : -1;
}
static void refresh(void) {
    for (int i = 0; i < 2; i++) {
        Str255 title;
        title[0] = sprintf((char *)title + 1, "%.16s%s   -   Linux Notes",
                           docs[i].name[0] ? docs[i].name : (i ? "Untitled 2" : "Untitled 1"),
                           docs[i].dirty ? " *" : "");
        SetWTitle(windows[i], title);
        SetPort(windows[i]);
        InvalRect(&windows[i]->portRect);
    }
}
static void label(int x, int y, const char *s) {
    MoveTo(x, y);
    DrawText((Ptr)s, 0, strlen(s));
}
static void paintNote(int i) {
    WindowPtr w = windows[i];
    SetPort(w);
    BeginUpdate(w);
    EraseRect(&w->portRect);
    char line[128];
    Doc *d = &docs[i];
    TextFont(4);
    TextSize(12);
    int col = 0, rows = 1;
    for (char *p = d->text; *p; p++) {
        if (*p == '~' || col == 52) {
            rows++;
            col = 0;
            if (*p == '~')
                continue;
        }
        col++;
    }
    int y = 21 - 16 * (rows > 7 ? rows - 7 : 0);
    col = 0;
    for (char *p = d->text; *p; p++) {
        if (*p == '~' || col == 52) {
            y += 16;
            col = 0;
            if (*p == '~')
                continue;
        }
        if (y >= 21 && y <= 117) {
            MoveTo(12 + col * CharWidth('M'), y);
            DrawChar(*p);
        }
        col++;
    }
    if (i == active() && editing < 0 && online && y <= 117) {
        MoveTo(12 + col * CharWidth('M'), y - 11);
        Line(0, 13);
    }
    MoveTo(0, 129);
    Line(460, 0);
    TextFont(1);
    TextSize(10);
    if (editing == i) {
        sprintf(line, "%s   %s_      Return to confirm    Esc to cancel",
                mode == 'S' ? "Save As" : "Open", name);
        label(10, 147, line);
    } else {
        sprintf(line, "Linux ARM64   /   v%c   /   Revision %s      %s", version ? version : '-',
                revision,
                online ? (d->dirty     ? "Draft"
                          : d->name[0] ? "Saved"
                                       : "New note")
                       : "Disconnected");
        label(10, 147, line);
        if (rows > 7)
            label(314, 147, "Earlier lines above");
    }
    label(10, 164, status);
    EndUpdate(w);
}
static int snapshot(char *payload) {
    char *f[7];
    f[0] = payload;
    for (int k = 1; k < 7; k++) {
        char *p = strchr(f[k - 1], '|');
        if (!p)
            return 0;
        *p = 0;
        f[k] = p + 1;
    }
    if (strlen(f[0]) != 1 || strlen(f[1]) >= sizeof status || strlen(f[2]) >= sizeof revision)
        return 0;
    Doc next[2] = {0};
    for (int i = 0; i < 2; i++) {
        char *n = f[3 + 2 * i], *t = f[4 + 2 * i];
        if (!*n || strlen(n) > 17 || strlen(t) > 192)
            return 0;
        next[i].dirty = n[0] == '1';
        strcpy(next[i].name, n + 1);
        strcpy(next[i].text, t);
    }
    memcpy(docs, next, sizeof docs);
    version = f[0][0];
    strcpy(revision, f[2]);
    strcpy(status,
           strcmp(f[1], "OK") ? f[1] : "Command-S to save    /    Command-1 or 2 to switch notes");
    return 1;
}
/* One request at a time. Never retry a write with an unknown outcome.
 * A new handshake separates old replies from a fresh full snapshot. */
static int exchange(const char *command) {
    char out[64], line[560];
    int len = sprintf(out, "%s%s:%s\n", command[0] == 'H' ? "!\n" : "", tag, command);
    const char *why = "Timeout. Command-R reloads the last checkpoint.";
    int sent = 0, used = 0;
    UInt32 regs[4];
    UInt32 start = TickCount();
    while (TickCount() - start < 120) {
        if (sent < len) {
            int n = transfer(regs, out + sent, len - sent);
            if (n < 0) {
                why = "Link lost. Start a new session to recover.";
                break;
            }
            sent += n;
            if (sent < len)
                continue;
        }
        int n = transfer(regs, NULL, 0);
        if (n < 0) {
            why = "Link lost. Start a new session to recover.";
            break;
        }
        if (!n) {
            SystemTask();
            continue;
        }
        char *p = (char *)(regs + 1);
        for (int j = 0; j < n; j++) {
            if (p[j] == '\n') {
                line[used] = 0;
                if (used >= 9 && line[8] == ':' && !memcmp(tag, line, 8)) {
                    if (!strcmp(line + 9, "STALE")) {
                        why = "Old shortcut. Open the current copy in Gallery.";
                        goto failed;
                    }
                    if (!snapshot(line + 9))
                        goto failed;
                    online = 1;
                    refresh();
                    return 1;
                }
                used = 0;
            } else if (used < 559)
                line[used++] = p[j];
            else
                goto failed;
        }
    }
failed:
    online = 0;
    editing = -1;
    strcpy(status, why);
    refresh();
    return 0;
}
static void reconnect(void) {
    char cmd[24];
    editing = -1;
    sprintf(tag, "%08lX", (unsigned long)TickCount());
    sprintf(cmd, "H%s", token);
    exchange(cmd);
}
static void beginName(int i, char op) {
    editing = i;
    mode = op;
    name[0] = 0;
    strcpy(status, "Use 1 to 16 lowercase letters or digits.");
    refresh();
}
static void key(int c) {
    int i = active();
    if (!online || i < 0)
        return;
    char cmd[28];
    if (editing >= 0) {
        if (editing != i)
            return;
        int n = strlen(name);
        if (c == 27) {
            editing = -1;
            status[0] = 0;
        } else if ((c == 13 || c == 3) && n) {
            sprintf(cmd, "%c%d%s", mode, i, name);
            editing = -1;
            exchange(cmd);
            return;
        } else if (c == 8 && n)
            name[n - 1] = 0;
        else if (n < 16 && ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
            name[n] = c;
            name[n + 1] = 0;
        } else
            SysBeep(1);
        refresh();
        return;
    }
    if (c != 8 && c != 13 && (c < 32 || c > 125 || c == 124)) {
        SysBeep(1);
        return;
    }
    sprintf(cmd, "K%d%02x", i, c);
    exchange(cmd);
}
static void closeNotes(int i) {
    if (editing >= 0) {
        SysBeep(1);
        return;
    }
    if (!online || (i < 0 ? (docs[0].dirty || docs[1].dirty) : docs[i].dirty)) {
        if (online)
            exchange("M1");
        int confirmed = gt_confirm((ConstStringPtr) "\pClose with unsaved changes?",
                                   (ConstStringPtr) "\pConfirmed edits stay in draft recovery. "
                                                    "Cancel to save a named copy first.",
                                   (ConstStringPtr) "\pKeep Draft", (ConstStringPtr) "\pCancel");
        if (online)
            exchange("M0");
        if (!confirmed)
            return;
    }
    if (i < 0) {
        quit = 1;
        return;
    }
    HideWindow(windows[i]);
    if (active() < 0)
        quit = 1;
}
static void choose(long cmd) {
    int i = active(), item = cmd & 65535, menu = cmd >> 16;
    HiliteMenu(0);
    if (!item)
        return;
    if (menu == 128 && item == 1) {
        if (online) exchange("M1");
        gt_alert(kAlertNoteAlert, (ConstStringPtr) "\pLinux Notes",
                 (ConstStringPtr) "\pTwo short notes on ARM64 Linux. Offline pilot. Append or "
                                  "backspace up to 192 ASCII characters per note.");
        if (online) exchange("M0");
    }
    if (menu == 129 && item == 6) {
        closeNotes(-1);
        return;
    }
    if (editing >= 0) {
        SysBeep(1);
        return;
    }
    if (menu == 130) {
        if (item == 3)
            reconnect();
        else if (item == 1 || item == 2) {
            ShowWindow(windows[item - 1]);
            SelectWindow(windows[item - 1]);
            refresh();
        }
    }
    if (menu == 129 && i >= 0) {
        if (item == 4) {
            closeNotes(i);
            return;
        }
        if (!online)
            return;
        if (item == 1 || item == 3 || (item == 2 && !docs[i].name[0]))
            beginName(i, item == 1 ? 'O' : 'S');
        else if (item == 2)
            exchange(i ? "S1" : "S0");
    }
}
static void mouse(EventRecord *e) {
    WindowPtr w;
    switch (FindWindow(e->where, &w)) {
    case inMenuBar: {
        if (online)
            exchange("M1");
        long choice = MenuSelect(e->where);
        if (online)
            exchange("M0");
        choose(choice);
        break;
    }
    case inSysWindow:
        SystemClick(e, w);
        break;
    case inDrag:
        DragWindow(w, e->where, &qd.screenBits.bounds);
        break;
    case inGoAway:
        if ((w == windows[0] || w == windows[1]) && TrackGoAway(w, e->where))
            closeNotes(w == windows[1]);
        break;
    case inContent:
        if (editing < 0)
            SelectWindow(w);
        break;
    }
}
int main(void) {
    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();
    MakeDataExecutable(stub, sizeof stub);
    Handle pin = Get1Resource('UTok', 128);
    if (!pin || GetHandleSize(pin) != 16)
        return 1;
    memcpy(token, *pin, 16);
    SetMenuBar(GetNewMBar(128));
    DrawMenuBar();
    for (int i = 1; i >= 0; i--) {
        Rect r = {52 + i * 199, 45 + i * 64, 226 + i * 199, 505 + i * 64};
        windows[i] = NewWindow(NULL, &r, (ConstStringPtr) "\pLinux Notes", true, noGrowDocProc,
                               (WindowPtr)-1, true, 0);
        if (!windows[i])
            return 2;
    }
    reconnect();
    while (!quit) {
        EventRecord e;
        if (!WaitNextEvent(everyEvent, &e, 4, NULL))
            continue;
        switch (e.what) {
        case mouseDown:
            mouse(&e);
            break;
        case keyDown:
        case autoKey:
            if (e.modifiers & 0x100) {
                if (e.what == keyDown)
                    choose(MenuKey(e.message & charCodeMask));
            } else
                key(e.message & charCodeMask);
            break;
        case activateEvt:
            refresh();
            break;
        case updateEvt:
            for (int i = 0; i < 2; i++)
                if ((WindowPtr)e.message == windows[i])
                    paintNote(i);
            break;
        }
    }
    return 0;
}
