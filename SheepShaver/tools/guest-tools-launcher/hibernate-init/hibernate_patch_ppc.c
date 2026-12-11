/*
 * PowerPC CFM fragment ('NSHP' 128) loaded at INIT time by "SheepStation Hibernate".
 *
 * 1. Chains _DrawMenuBar (0xA937) to inject and enable "Hibernate" at the end
 *    of Finder's Special menu (MenuID 260).
 * 2. Patches the active _MenuSelect trap (0xA93D) once Finder runs so
 *    MenuSelect is intercepted after Control Panels and system patches load.
 * 3. When "Hibernate" is chosen in Finder's Special menu, clears highlighting,
 *    invokes non-blocking 0xFE7F (D0='NSHB', D1=1), and unwinds cleanly.
 */
#include <Multiverse.h>
#include <stdint.h>

enum {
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
    kLowMemMenuList = 0x0A1CU,
    kDoorProcInfo = kPascalStackBased |
                    (kFourByteCode << kCallingConventionWidth) |
                    STACK_ROUTINE_PARAMETER(1, kFourByteCode),
    kMenuSelectProcInfo = kPascalStackBased |
                          (kFourByteCode << kCallingConventionWidth) |
                          STACK_ROUTINE_PARAMETER(1, kFourByteCode)
};

static UniversalProcPtr g_orig_draw_menu_bar_upp = NULL;
static UniversalProcPtr g_draw_menu_bar_upp = NULL;
static UniversalProcPtr g_orig_menu_select_upp = NULL;
static UniversalProcPtr g_menu_select_upp = NULL;
static UniversalProcPtr g_door_68k_upp = NULL;
static uint8_t g_menu_select_hooked = 0;
static uint8_t g_in_patch = 0;

static void zero_bytes(void *ptr, uint32_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0) {
        *p++ = 0;
    }
}

static uint32_t read_lowmem_u32(uint32_t addr)
{
    uint32_t v;
    __asm__ volatile("lwz %0, 0(%1)" : "=r"(v) : "b"(addr));
    return v;
}

static UInt32 call_hibernate_door(UInt32 op)
{
    if (g_door_68k_upp == NULL) {
        return 0;
    }
    return (UInt32)CallUniversalProc(g_door_68k_upp, (ProcInfoType)kDoorProcInfo, op);
}

static const UInt16 kHibernateDoor68k[] = {
    0x203C, 0x4E53, 0x4842, /* move.l #'NSHB', d0 */
    0x222F, 0x0004,         /* move.l 4(sp), d1 */
    0xFE7F,                 /* dc.w 0xFE7F */
    0x2F40, 0x0008,         /* move.l d0, 8(sp) */
    0x4E74, 0x0004          /* rtd #4 */
};

static void fill_hibernate_pstr(Str255 out)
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
    if (text == NULL) {
        return false;
    }
    fill_hibernate_pstr(target);
    if (text[0] != target[0]) {
        return false;
    }
    for (i = 1; i <= target[0]; i++) {
        if (text[i] != target[i]) {
            return false;
        }
    }
    return true;
}

static Boolean current_process_is_finder(void)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;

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

static Boolean handle_if_hibernate_selection(long selected)
{
    int16_t menu_id = (int16_t)((uint32_t)selected >> 16);
    int16_t item_no = (int16_t)((uint32_t)selected & 0xFFFFU);
    MenuHandle special;
    Str255 item_text;

    if (menu_id != kFinderSpecialMenuID || item_no <= 0) {
        return false;
    }
    if (!current_process_is_finder()) {
        return false;
    }
    special = GetMenuHandle(kFinderSpecialMenuID);
    if (special == NULL) {
        return false;
    }
    item_text[0] = 0;
    GetMenuItemText(special, item_no, item_text);
    if (!is_hibernate_label(item_text)) {
        return false;
    }
    HiliteMenu(0);
    (void)call_hibernate_door(kHibernateOpRequest);
    return true;
}

static void ensure_special_hibernate_item(void);

static long patched_MenuSelect(uint32_t start_pt_bits)
{
    long selected = 0L;

    if (!g_in_patch) {
        g_in_patch = 1;
        ensure_special_hibernate_item();
        g_in_patch = 0;
    }
    if (g_orig_menu_select_upp != NULL) {
        selected = (long)CallUniversalProc(g_orig_menu_select_upp,
                                           (ProcInfoType)kMenuSelectProcInfo,
                                           start_pt_bits);
    }
    if (handle_if_hibernate_selection(selected)) {
        return 0L;
    }
    return selected;
}

static void ensure_menu_select_hooked(void)
{
    UniversalProcPtr orig;

    if (g_menu_select_hooked || g_menu_select_upp == NULL) {
        return;
    }
    orig = (UniversalProcPtr)GetToolTrapAddress(_MenuSelect & 0x03FF);
    if (orig == NULL || orig == g_menu_select_upp) {
        g_menu_select_hooked = 1;
        return;
    }
    g_orig_menu_select_upp = orig;
    g_menu_select_hooked = 1;
    SetToolTrapAddress((ProcPtr)g_menu_select_upp, _MenuSelect & 0x03FF);
}

static void ensure_special_hibernate_item(void)
{
    MenuHandle special;
    int16_t count;
    int16_t i;
    Str255 item_text;
    Str255 hib_label;
    uint32_t menu_list = read_lowmem_u32(kLowMemMenuList);

    if (menu_list == 0u || menu_list == 0xFFFFFFFFu ||
        GetToolTrapAddress(kTrapGetMenuHandle & 0x03FF) ==
            GetToolTrapAddress(kTrapUnimplemented & 0x03FF)) {
        return;
    }
    if (!current_process_is_finder()) {
        return;
    }
    ensure_menu_select_hooked();
    special = GetMenuHandle(kFinderSpecialMenuID);
    if (special == NULL) {
        return;
    }
    count = CountMItems(special);
    if (count < 2) {
        return;
    }
    for (i = 1; i <= count; i++) {
        item_text[0] = 0;
        GetMenuItemText(special, i, item_text);
        if (is_hibernate_label(item_text)) {
            EnableItem(special, i);
            return;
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
        }
    }
}

static void patched_DrawMenuBar(void)
{
    if (!g_in_patch) {
        g_in_patch = 1;
        ensure_special_hibernate_item();
        g_in_patch = 0;
    }
    if (g_orig_draw_menu_bar_upp != NULL) {
        (void)CallUniversalProc(g_orig_draw_menu_bar_upp, kPascalStackBased);
    }
}

void hibernate_patch_main(void)
{
    UniversalProcPtr orig_dmb;

    g_door_68k_upp = NewRoutineDescriptor((ProcPtr)kHibernateDoor68k,
                                          (ProcInfoType)kDoorProcInfo,
                                          kM68kISA);
    if (g_door_68k_upp == NULL) {
        return;
    }
    if (call_hibernate_door(kHibernateOpQuery) != kHibernateReplyOk) {
        DisposeRoutineDescriptor(g_door_68k_upp);
        g_door_68k_upp = NULL;
        return;
    }

    orig_dmb = (UniversalProcPtr)GetToolTrapAddress(_DrawMenuBar & 0x03FF);
    if (orig_dmb == NULL) {
        DisposeRoutineDescriptor(g_door_68k_upp);
        g_door_68k_upp = NULL;
        return;
    }

    /* Allocate UPPs at INIT time while the System Heap is active. */
    g_draw_menu_bar_upp = NewRoutineDescriptor((ProcPtr)patched_DrawMenuBar,
                                               (ProcInfoType)kPascalStackBased,
                                               kPowerPCISA);
    g_menu_select_upp = NewRoutineDescriptor((ProcPtr)patched_MenuSelect,
                                             (ProcInfoType)kMenuSelectProcInfo,
                                             kPowerPCISA);
    if (g_draw_menu_bar_upp == NULL || g_menu_select_upp == NULL) {
        if (g_draw_menu_bar_upp != NULL) {
            DisposeRoutineDescriptor(g_draw_menu_bar_upp);
            g_draw_menu_bar_upp = NULL;
        }
        if (g_menu_select_upp != NULL) {
            DisposeRoutineDescriptor(g_menu_select_upp);
            g_menu_select_upp = NULL;
        }
        DisposeRoutineDescriptor(g_door_68k_upp);
        g_door_68k_upp = NULL;
        return;
    }

    g_orig_draw_menu_bar_upp = orig_dmb;
    g_orig_menu_select_upp = NULL;
    g_menu_select_hooked = 0;
    g_in_patch = 0;

    SetToolTrapAddress((ProcPtr)g_draw_menu_bar_upp, _DrawMenuBar & 0x03FF);
}
