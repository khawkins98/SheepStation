#define UNCLASSIC_VOLUME 1
#include "../../mac/bridge.h"
#include "volume_protocol.h"

// Only the Classic guest has access to the disk. Linux can submit a
// relative path, never a vRefNum, a directory ID or an open file number.
typedef enum { unknownDisk, startupDisk, temporaryGallery } DiskRole;

typedef struct {
    short ref, drive, driver;
    DiskRole role;
    UInt32 created;
    Str255 name;
} Volume;

enum { maxChoices = 4, rootID = 2 };
static Volume volumes[maxChoices];
static int count, selected = -1, sharing, ended, quit;
static WindowPtr window;
static ControlHandle choices[maxChoices], action;
static const char *status;
static int checkSave;

static int localDisk(Volume *disk, short index, short ref)
{
    HParamBlockRec pb = {0};
    HVolumeParam *v = &pb.volumeParam;
    disk->name[0] = 0;
    v->ioNamePtr = disk->name;
    v->ioVolIndex = index;
    v->ioVRefNum = ref;
    if (PBHGetVInfoSync(&pb)) return -1;
    // A foreign filesystem (including ExtFS) can report the HFS signature.
    // Require native HFS, a real volume reference and a writable drive.
    if (v->ioVFSID || v->ioVRefNum >= 0 || v->ioVDrvInfo <= 0 ||
        (v->ioVSigWord != 0x4244 && v->ioVSigWord != 0x482b) ||
        (v->ioVAtrb & 0x8080) || !disk->name[0]) return 0;
    disk->ref = v->ioVRefNum;
    disk->drive = v->ioVDrvInfo;
    disk->driver = v->ioVDRefNum;
    disk->created = v->ioVCrDate;
    return 1;
}

// A startup volume may itself be a disposable clone. The System Folder
// identifies the boot disk, not whether the host will save its changes.
static short startupRef(void)
{
    enum { onSystemDisk = -32768 };
    short ref;
    int32_t folder;
    if (FindFolder(onSystemDisk, kSystemFolderType, false, &ref, &folder)) return 0;
    return ref < 0 ? ref : 0;
}

static short applicationRef(void)
{
    ProcessSerialNumber me = {0, kCurrentProcess};
    FSSpec self = {0};
    ProcessInfoRec info = {0};
    info.processInfoLength = sizeof info;
    info.processAppSpec = &self;
    if (GetProcessInformation(&me, &info)) return 0;
    return self.vRefNum;
}

static DiskRole diskRole(const Volume *disk, short startup, short application)
{
    // run.py builds Gallery anew with this app on it. Use its location
    // and name only as a warning hint, never as authority to grant access.
    if (!startup) return unknownDisk;
    if (disk->ref == startup) return startupDisk;
    if (disk->ref == application && disk->name[0] == 7 &&
        !memcmp(disk->name + 1, "Gallery", 7)) return temporaryGallery;
    return unknownDisk;
}

// Do not follow a volume rename, eject or reference reassignment.
static int mounted(void)
{
    Volume now, *disk = &volumes[selected];
    return localDisk(&now, 0, disk->ref) == 1 && now.ref == disk->ref &&
        now.drive == disk->drive && now.driver == disk->driver &&
        now.created == disk->created && now.name[0] == disk->name[0] &&
        !memcmp(now.name + 1, disk->name + 1, now.name[0]);
}

static int fileError(OSErr err)
{
    switch (err) {
    case noErr: return vOK;
    case fnfErr: case dirNFErr: return vMissing;
    case dupFNErr: return vExists;
    case fLckdErr: case wPrErr: case wrPermErr: case permErr:
    case opWrErr: case vLckdErr: case bdNamErr: return vDenied;
    default: return vIO;
    }
}

typedef struct {
    FSSpec spec;
    long id;
    uint32_t size;
    int kind, protected;
} Entry;

static int lookup(long parent, short index, Str255 name, Entry *entry)
{
    CInfoPBRec pb = {0};
    HFileInfo *f = &pb.hFileInfo;
    f->ioVRefNum = volumes[selected].ref;
    f->ioDirID = parent;
    f->ioNamePtr = name;
    f->ioFDirIndex = index;
    OSErr err = PBGetCatInfoSync(&pb);
    if (err) return index && err == fnfErr ? vEnd : fileError(err);
    if (!volumeName(name + 1, name[0])) return vDenied;
    *entry = (Entry){0};
    if (f->ioFlAttrib & 0x10) { /* directory bit (ioDirMask in Universal Interfaces Files.h) */
        entry->kind = vFolder;
        entry->id = pb.dirInfo.ioDrDirID;
        if (entry->id <= rootID || pb.dirInfo.ioDrParID != parent) return vDenied;
    } else {
        if (f->ioFlParID != parent || (f->ioFlFndrInfo.fdFlags & 0x8000) ||
            f->ioFlLgLen < 0) return vDenied; // aliases and oversized forks
        entry->kind = vFile;
        entry->size = f->ioFlLgLen;
        entry->protected = f->ioFlFndrInfo.fdType == 'APPL' || (f->ioFlAttrib & 1);
    }
    return vOK;
}

static int resolve(const Request *r, const uint8_t *path, Entry *result)
{
    if (!volumePath(path, r->path)) return vDenied;
    *result = (Entry){ .kind = vFolder, .id = rootID };
    size_t pos = 0;
    while (pos < r->path) {
        if (result->kind != vFolder) return vNotDir;
        long parent = result->id;
        size_t start = pos;
        while (pos < r->path && path[pos] != '/') pos++;
        Str255 name;
        name[0] = pos - start;
        memcpy(name + 1, path + start, name[0]);
        int err = lookup(parent, 0, name, result);
        if (pos == r->path) {
            FSSpec spec = { .vRefNum = volumes[selected].ref, .parID = parent };
            spec.name[0] = pos - start;
            memcpy(spec.name + 1, path + start, spec.name[0]);
            if (r->op == 'C' || r->op == 'N') {
                if (!err) return vExists;
                if (err != vMissing) return err;
                // Create never opens or truncates an existing document.
                err = fileError(FSpCreate(&spec, 'ttxt', 'TEXT', smSystemScript));
                if (!err) *result = (Entry){ .kind = vFile, .spec = spec };
                return err;
            }
            result->spec = spec;
        }
        if (err) return err;
        pos++;
    }
    return r->op == 'C' ? vExists : vOK;
}

static int dataFork(const Request *r, Entry *entry, const uint8_t *data,
                    uint8_t *out, size_t *length)
{
    if (entry->kind != vFile) return vIsDir;
    if (r->op == 'R') {
        if (r->offset >= entry->size || !r->length) return vOK;
    } else if (entry->protected || !writeFits(entry->size, r->offset, r->length)) {
        return vDenied;
    }
    short ref;
    OSErr err = FSpOpenDF(&entry->spec, r->op == 'R' ? fsRdPerm : fsWrPerm, &ref);
    if (err) return fileError(err);
    if (ref <= 0) return vDenied; // a device reference is never a data fork
    // Keep Finder metadata and the resource fork intact. This is direct
    // file I/O. A write error can leave a partially changed data fork.
    if (r->op == 'Z') {
        err = SetEOF(ref, 0);
        entry->size = 0;
    } else if (!(err = SetFPos(ref, fsFromStart, r->offset))) {
        long n = r->length;
        if (r->op == 'R') {
            if (r->length > entry->size - r->offset) n = entry->size - r->offset;
            long expected = n;
            err = FSRead(ref, &n, out);
            if (!err && n != expected) err = ioErr;
            if (!err) *length = n;
        } else {
            err = FSWrite(ref, &n, data);
            if (!err && n != (long)r->length) err = ioErr;
            if (!err && r->offset + r->length > entry->size)
                entry->size = r->offset + r->length;
        }
    }
    OSErr closeErr = FSClose(ref);
    return fileError(err ? err : closeErr);
}

// Keep the new data fork open for the entire transfer. Reopening its
// pathname per chunk could redirect writes after a Finder rename.
static short publishing;
static uint32_t published;

static OSErr finishPublish(void)
{
    short ref = publishing;
    publishing = 0;
    published = 0;
    return ref > 0 ? FSClose(ref) : noErr;
}

// Each record consumes one real catalog index, even when the name
// cannot be shared. No identifiers, metadata snapshots or unsupported
// names leave the Mac. Later requests still resolve the path afresh.
static int listBatch(const Request *r, long parent, uint8_t *out, size_t *length)
{
    _Static_assert(vBatch * (2 + 31) <= vChunk, "directory batch exceeds reply");
    size_t n = 0;
    for (uint32_t i = 0; i < r->length; i++) {
        Entry child;
        Str255 name = {0};
        int err = lookup(parent, r->offset + i, name, &child);
        if (err == vEnd) {
            out[n++] = vDone;
            break;
        }
        if (err == vDenied) {
            out[n++] = vSkip;
            continue;
        }
        if (err) return err;
        out[n++] = child.kind;
        memcpy(out + n, name, 1 + name[0]);
        n += 1 + name[0];
    }
    *length = n;
    return vOK;
}

static int operate(const Request *r, const uint8_t *path, Entry *entry,
                   uint8_t *out, size_t *length)
{
    if (r->op == 'A') {
        if (!publishing || published != r->offset) {
            finishPublish();
            return vDenied;
        }
        long count = r->length;
        OSErr error = FSWrite(publishing, &count, path);
        if (error || count != (long)r->length) {
            finishPublish();
            return vIO;
        }
        published += r->length;
        *entry = (Entry){ .kind = vFile, .size = published };
        return vOK;
    }
    if (r->op == 'F') {
        if (finishPublish()) return vIO;
        // respond() just rechecked the selected drive. FlushVol covers
        // Classic buffers only, with no promise of host power-loss safety.
        *entry = (Entry){ .kind = vFolder };
        return fileError(FlushVol(NULL, volumes[selected].ref));
    }
    if (publishing) return vDenied;
    int err = resolve(r, path, entry);
    if (!err && r->op == 'N') {
        short ref = 0;
        OSErr error = FSpOpenDF(&entry->spec, fsWrPerm, &ref);
        if (error) return fileError(error);
        if (ref <= 0) return vDenied;
        publishing = ref;
        return vOK;
    }
    if (err || r->op == 'S' || r->op == 'C') return err;
    if (r->op != 'L' && r->op != 'B')
        return dataFork(r, entry, path + r->path, out, length);
    if (entry->kind != vFolder) return vNotDir;
    if (r->op == 'B') return listBatch(r, entry->id, out, length);
    if (!r->path && r->offset == vProbe) {
        *length = sizeof VOLUME_BATCH_TOKEN - 1;
        memcpy(out, VOLUME_BATCH_TOKEN, *length);
        return vOK;
    }
    if (r->offset > INT16_MAX) return vEnd;
    Str255 name = {0};
    err = lookup(entry->id, r->offset, name, entry);
    if (err) return err;
    *length = name[0];
    memcpy(out, name + 1, *length);
    return vOK;
}

static uint8_t input[vHeader + vPath + vChunk], output[vReply + vChunk];
static size_t received, target, sent, ready;
static Request request;

static void refresh(void)
{
    SetPort(window);
    for (int i = 0; i < count; i++) {
        SetControlValue(choices[i], selected == i);
        HiliteControl(choices[i], sharing || ended ? 255 : 0);
    }
    SetControlTitle(action, (ConstStringPtr)(sharing ? "\pStop Sharing" : "\pShare"));
    HiliteControl(action, selected < 0 || ended ? 255 : 0);
    InvalRect(&window->portRect);
}

static void revoke(const char *message)
{
    // Stop immediately, including mid-transfer. Closing an unfinished
    // fork does not make it complete. Never retry a write on revocation.
    if (publishing) checkSave = 1;
    finishPublish();
    if (sharing) terminalSession('X');
    sharing = 0;
    ended = 1;
    status = message;
    refresh();
}

static void share(void)
{
    if (ended || sharing || selected < 0) return;
    if (!mounted()) { revoke("Volume unavailable. Quit and reopen to try again."); return; }
    if (!terminalSession('T')) { revoke("Sharing unavailable. Shut down and relaunch to retry."); return; }
    sharing = 1;
    output[0] = '+';
    ready = 1;
    status = "Sharing at /mac. Keep this window open.";
    refresh();
}

static void respond(void)
{
    if (!mounted()) { revoke("Volume changed. Sharing stopped."); return; }
    Entry entry;
    size_t n = 0;
    int err = operate(&request, input + vHeader, &entry, output + vReply, &n);
    if (!checkSave && saveFailed(request.op, err)) {
        // Keep the first warning visible across later successful requests.
        checkSave = 1;
        refresh();
    }
    memset(output, 0, vReply);
    output[0] = err;
    if (!err) {
        output[1] = entry.kind;
        output[2] = n >> 8;
        output[3] = n;
        output[4] = entry.size >> 24;
        output[5] = entry.size >> 16;
        output[6] = entry.size >> 8;
        output[7] = entry.size;
    }
    ready = vReply + (err ? 0 : n);
    received = target = sent = 0;
}

// Exactly one outstanding RPC. Bound each turn so even sustained transfers
// leave time for the other Classic apps and the Stop Sharing control.
// After progress, give the next request one zero-sleep turn through
// WaitNextEvent. An idle poll immediately restores the one-tick sleep.
static int pump(void)
{
    UInt32 start = TickCount(), regs[4];
    int moved = 0;
    for (int i = 0; sharing && i < 128 && (UInt32)(TickCount() - start) < 2; i++) {
        if (sent < ready) {
            size_t left = ready - sent;
            int n = transfer(regs, (const char *)output + sent, left > 31 ? 31 : left);
            if (n < 0) goto lost;
            if (!n) return moved;
            moved = 1;
            sent += n;
        } else {
            int n = transfer(regs, NULL, 0);
            if (!n) return moved;
            if (n < 0 || (size_t)n > sizeof input - received) goto lost;
            memcpy(input + received, regs + 1, n);
            moved = 1;
            received += n;
            if (received < vHeader) continue;
            if (!target) target = requestSize(input, &request);
            if (!target || received > target) goto lost;
            if (received == target) respond();
        }
    }
    return moved;
lost:
    revoke("Connection lost. Sharing stopped.");
    return 0;
}

static void text(short x, short y, const char *s)
{
    MoveTo(x, y);
    DrawText((Ptr)s, 0, strlen(s));
}

static const char *retention(void)
{
    if (selected < 0) return "Gallery is temporary. Other disks may also reset.";
    switch (volumes[selected].role) {
    case startupDisk: return "Only a workspace keeps startup disk changes. Trials reset.";
    case temporaryGallery: return "Gallery is temporary. Its files are lost at shutdown.";
    default: return "This disk may lose its files at shutdown. Keep a backup.";
    }
}

static void draw(void)
{
    SetPort(window);
    BeginUpdate(window);
    EraseRect(&window->portRect);
    TextFont(0);
    TextSize(12);
    text(18, 26, "Choose a volume to share with Linux");
    TextFont(3);
    TextSize(12);
    text(18, 45, "After sharing, shut down in Finder and relaunch to switch disks.");
    if (!count) text(18, 70, "No writable local volumes available.");
    for (int i = 0; i < count; i++) {
        Str255 drive;
        NumToString(volumes[i].drive, drive);
        text(370, 70 + 28 * i, volumes[i].role == startupDisk ? "Startup disk" :
             volumes[i].role == temporaryGallery ? "Temporary" : "May reset");
        TextSize(10);
        text(454, 70 + 28 * i, "Drive ");
        DrawString(drive);
        TextSize(12);
    }
    MoveTo(18, 178);
    LineTo(510, 178);
    text(18, 202, "All Linux apps and Terminal can read and change the entire disk,");
    text(18, 220, "including system files. Use a test disk without secrets.");
    TextFace(bold);
    text(18, 244, retention());
    TextFace(0);
    TextSize(10);
    if (checkSave) {
        TextFace(bold);
        text(18, 263, "A save may be incomplete. Check your files.");
        TextFace(0);
    }
    text(18, 291, status);
    DrawControls(window);
    EndUpdate(window);
}

static void choose(long cmd)
{
    int item = cmd & 65535;
    Str255 name;
    switch (cmd >> 16) {
    case 128:
        if (item == 1) gt_alert(kAlertNoteAlert, (ConstStringPtr)"\pVolume Sharing",
            (ConstStringPtr)"\pOne volume per session. Only simple filenames and data forks are supported. Quit to stop sharing.");
        else {
            GetMenuItemText(GetMenuHandle(128), item, name);
            OpenDeskAcc(name);
        }
        break;
    case 129: quit = 1; break;
    }
    HiliteMenu(0);
}

static void mouse(EventRecord *event)
{
    Point p = event->where;
    WindowPtr hit;
    ControlHandle control;
    switch (FindWindow(p, &hit)) {
    case inMenuBar: choose(MenuSelect(p)); break;
    case inSysWindow: SystemClick(event, hit); break;
    case inDrag: DragWindow(hit, p, &qd.screenBits.bounds); break;
    case inGoAway: if (TrackGoAway(hit, p)) quit = 1; break;
    case inContent:
        if (hit != window || ended) break;
        if (FrontWindow() != hit) { SelectWindow(hit); break; }
        SetPort(hit);
        GlobalToLocal(&p);
        if (!FindControl(p, hit, &control) || !TrackControl(control, p, NULL)) break;
        if (control == action) {
            if (sharing) revoke("Sharing stopped. Shut down and relaunch to share again.");
            else share();
        } else if (!sharing) {
            for (int i = 0; i < count; i++)
                if (control == choices[i]) selected = i;
            refresh();
        }
        break;
    }
}

int main(void)
{
    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();
    MakeDataExecutable(stub, sizeof stub);
    SetMenuBar(GetNewMBar(128));
    AppendResMenu(GetMenuHandle(128), 'DRVR');
    DrawMenuBar();
    Rect r = {82, 56, 394, 584};
    window = NewCWindow(NULL, &r, (ConstStringPtr)"\pVolume Sharing", true,
                        noGrowDocProc, (WindowPtr)-1, true, 0);
    if (!window) return 1;
    SetPort(window);
    short startup = startupRef(), application = applicationRef();
    for (short i = 1; i <= 32 && count < maxChoices; i++) {
        Volume *disk = &volumes[count];
        int ok = localDisk(disk, i, 0);
        if (ok < 0) break;
        if (!ok) continue;
        disk->role = diskRole(disk, startup, application);
        short y = 55 + count * 28;
        Rect bounds = {y, 18, y + 22, 364};
        choices[count] = NewControl(window, &bounds, disk->name, true, 0, 0, 1, radCtrl, 0);
        if (!choices[count]) return 2;
        count++;
    }
    Rect button = {276, 380, 298, 510};
    action = NewControl(window, &button, (ConstStringPtr)"\pShare", true, 0, 0, 1, pushButProc, 0);
    if (!action) return 2;
    status = "Sharing is off. You may share once this session.";
    refresh();
    int busy = 0;
    while (!quit) {
        EventRecord e;
        if (WaitNextEvent(everyEvent, &e, sharing ? (busy ? 0 : 1) : 8, NULL)) {
            if (e.what == mouseDown) mouse(&e);
            if (e.what == keyDown && (e.modifiers & cmdKey))
                choose(MenuKey(e.message & charCodeMask));
            if (e.what == updateEvt && (WindowPtr)e.message == window) draw();
        }
        busy = sharing && !quit && pump();
    }
    finishPublish();
    if (sharing) terminalSession('X');
    return 0;
}
