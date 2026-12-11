/*
 * "SheepStation Hibernate" Classic Mac OS 9 System Extension ('INIT' 128).
 *
 * Self-contained, PC-relative 68k resident trap patch that:
 * 1. Probes the SheepShaver NewWorld F-line Hibernate door (0xFE7F, D0='NSHB', D1=0)
 *    at INIT time and stays dormant on unsupported emulators or real hardware.
 * 2. Copies itself into the System Heap (NewPtrSysClear) and chains _DrawMenuBar
 *    (0xA937) and _MenuSelect (0xA93D) via SetToolboxTrapAddress (0xA647).
 * 3. When Finder ('FNDR'/'MACS') owns MenuID 260 ("Special"), ensures a "Hibernate"
 *    item is appended once at the end (preserving all original command indices)
 *    and enabled.
 * 4. When "Hibernate" is chosen in MenuSelect, clears menu highlighting, issues
 *    a non-blocking one-shot request (0xFE7F, D0='NSHB', D1=1), and returns 0L
 *    so MenuSelect unwinds back to Finder cleanly before the host captures and
 *    closes the Mac at depth 1.
 */
#include <Multiverse.h>
#include <stdint.h>

enum {
    kHibernateFLineOpcode = 0xFE7F,
    kHibernateMagic = 0x4E534842UL,   /* 'NSHB' */
    kHibernateReplyOk = 0x4E534F4BUL, /* 'NSOK' */
    kHibernateOpQuery = 0UL,
    kHibernateOpRequest = 1UL,
    kFinderSpecialMenuID = 260,
    kFinderSignature = 0x4D414353UL,  /* 'MACS' */
    kFinderType = 0x464E4452UL,       /* 'FNDR' */
    kTrapOSDispatch = 0xA88F,
    kTrapUnimplemented = 0xA89F,
    kTrapGetMenuHandle = 0xA949,
    kLowMemMenuList = 0x0A1CU
};

typedef pascal void (*DrawMenuBarFn)(void);
typedef pascal long (*MenuSelectFn)(Point startPt);

extern uint8_t _init_blob_start[];
extern uint8_t _init_blob_end[];

static DrawMenuBarFn g_orig_draw_menu_bar __attribute__((section(".data"))) = NULL;
static MenuSelectFn g_orig_menu_select __attribute__((section(".data"))) = NULL;
static uint8_t g_in_patch __attribute__((section(".data"))) = 0;

static inline void zero_bytes(void *ptr, uint32_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0) {
        *p++ = 0;
    }
}

static inline unsigned long call_hibernate_door(unsigned long op)
{
    register unsigned long d0 __asm__("d0") = kHibernateMagic;
    register unsigned long d1 __asm__("d1") = op;
    __asm__ volatile(
        ".short 0xfe7f"
        : "+d"(d0)
        : "d"(d1)
        : "memory", "cc");
    return d0;
}

static inline void fill_hibernate_pstr(Str255 out)
{
    out[0] = 9;
    out[1] = 'H';
    out[2] = 'i';
    out[3] = 'b';
    out[4] = 'e';
    out[5] = 'r';
    out[6] = 'n';
    out[7] = 'a';
    out[8] = 't';
    out[9] = 'e';
    out[10] = '\0';
}

static Boolean is_hibernate_label(ConstStr255Param text)
{
    Str255 target;
    uint8_t i;
    if (text == NULL) return false;
    fill_hibernate_pstr(target);
    if (text[0] != target[0]) return false;
    for (i = 1; i <= target[0]; i++) {
        if (text[i] != target[i]) return false;
    }
    return true;
}

static Boolean current_process_is_finder(void)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;

    /* Early INIT-time callers (InitMenus / extension splashes) can invoke
     * DrawMenuBar before Process Manager installs _OSDispatch (0xA88F); calling
     * GetCurrentProcess() then raises dsCoreErr (0x000c). */
    if (GetToolTrapAddress(kTrapOSDispatch & 0x03FF) ==
        GetToolTrapAddress(kTrapUnimplemented & 0x03FF)) {
        return false;
    }
    psn.highLongOfPSN = 0;
    psn.lowLongOfPSN = 0;
    if (GetCurrentProcess(&psn) != noErr) {
        return false;
    }
    zero_bytes(&info, sizeof(info));
    info.processInfoLength = sizeof(info);
    if (GetProcessInformation(&psn, &info) != noErr) {
        return false;
    }
    return info.processSignature == kFinderSignature &&
           info.processType == kFinderType;
}

static int16_t ensure_special_hibernate_item(void)
{
    MenuHandle special;
    int16_t count;
    int16_t i;
    Str255 item_text;
    Str255 hib_label;

    uint32_t menu_list = *(const volatile uint32_t *)kLowMemMenuList;
    if (menu_list == 0u || menu_list == 0xFFFFFFFFu ||
        GetToolTrapAddress(kTrapGetMenuHandle & 0x03FF) ==
            GetToolTrapAddress(kTrapUnimplemented & 0x03FF)) {
        return 0;
    }
    if (!current_process_is_finder()) {
        return 0;
    }
    special = GetMenuHandle(kFinderSpecialMenuID);
    if (special == NULL) {
        return 0;
    }
    count = CountMItems(special);
    if (count < 2) {
        return 0;
    }
    for (i = 1; i <= count; i++) {
        item_text[0] = 0;
        GetMenuItemText(special, i, item_text);
        if (is_hibernate_label(item_text)) {
            EnableItem(special, i);
            return i;
        }
    }
    fill_hibernate_pstr(hib_label);
    AppendMenu(special, hib_label);
    count = CountMItems(special);
    if (count > 0) {
        item_text[0] = 0;
        GetMenuItemText(special, count, item_text);
        if (is_hibernate_label(item_text)) {
            EnableItem(special, count);
            return count;
        }
    }
    return 0;
}

static pascal void patched_DrawMenuBar(void)
{
    DrawMenuBarFn orig = g_orig_draw_menu_bar;
    if (!g_in_patch) {
        g_in_patch = 1;
        (void)ensure_special_hibernate_item();
        g_in_patch = 0;
    }
    if (orig != NULL) {
        orig();
    }
}

static pascal long patched_MenuSelect(Point startPt)
{
    MenuSelectFn orig = g_orig_menu_select;
    int16_t hib_item = 0;
    long selected;

    if (!g_in_patch) {
        g_in_patch = 1;
        hib_item = ensure_special_hibernate_item();
        g_in_patch = 0;
    }
    selected = orig != NULL ? orig(startPt) : 0L;
    if (hib_item > 0) {
        int16_t menu_id = (int16_t)((uint32_t)selected >> 16);
        int16_t item_no = (int16_t)((uint32_t)selected & 0xFFFFU);
        if (menu_id == kFinderSpecialMenuID && item_no == hib_item) {
            MenuHandle special = GetMenuHandle(kFinderSpecialMenuID);
            if (special != NULL) {
                Str255 item_text;
                item_text[0] = 0;
                GetMenuItemText(special, item_no, item_text);
                if (is_hibernate_label(item_text)) {
                    HiliteMenu(0);
                    (void)call_hibernate_door(kHibernateOpRequest);
                    return 0L;
                }
            }
        }
    }
    return selected;
}

__attribute__((section(".text.entry")))
void hibernate_init_entry(void)
{
    uint32_t blob_size;
    Ptr sys_copy;
    uint32_t dmb_off;
    uint32_t ms_off;

    if (call_hibernate_door(kHibernateOpQuery) != kHibernateReplyOk) {
        return;
    }

    g_orig_draw_menu_bar = (DrawMenuBarFn)GetToolTrapAddress(_DrawMenuBar & 0x03FF);
    g_orig_menu_select = (MenuSelectFn)GetToolTrapAddress(_MenuSelect & 0x03FF);
    g_in_patch = 0;
    if (g_orig_draw_menu_bar == NULL || g_orig_menu_select == NULL) {
        return;
    }

    blob_size = (uint32_t)(_init_blob_end - _init_blob_start);
    if (blob_size == 0) {
        return;
    }
    sys_copy = NewPtrSysClear((Size)blob_size);
    if (sys_copy == NULL) {
        return;
    }

    BlockMoveData(_init_blob_start, sys_copy, (Size)blob_size);
    FlushCodeCache();

    dmb_off = (uint32_t)((const uint8_t *)patched_DrawMenuBar - _init_blob_start);
    ms_off = (uint32_t)((const uint8_t *)patched_MenuSelect - _init_blob_start);

    SetToolTrapAddress((ProcPtr)(sys_copy + dmb_off), _DrawMenuBar & 0x03FF);
    SetToolTrapAddress((ProcPtr)(sys_copy + ms_off), _MenuSelect & 0x03FF);
    FlushCodeCache();
}
