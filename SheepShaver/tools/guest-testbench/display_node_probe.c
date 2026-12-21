/*
 * display_node_probe.c - Phase 1 Mac OS 9.2.2 NameRegistry display node probe.
 *
 * Inspects Devices:device-tree:pci:video via NameRegistryLib and records:
 *   - NameRegistry path, name, device_type, model, compatible string list;
 *   - PCI vendor-id, device-id, class-code, interrupts;
 *   - AAPL,address and assigned-addresses BAR0/BAR1 invariants;
 *   - Presence/absence and versioned fields of "SheepStation,display-caps"
 *     (magic 0x53534443 "SSDC", version 0x00010000, implemented feature mask,
 *     and BAR1 control ABI version 0x00010000).
 *
 * Optional TestOut:display_expect.txt ("standard", "sheepstation_off",
 * "sheepstation_probe", or "prepare_disable_ati") enforces exact in-guest
 * policy agreement or parks stock ATI extensions into Extensions (Disabled) on
 * a private clone before Standard/SheepStation Display VM-off boots.
 */

#include "testbench_io.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Apple Universal Interfaces 3.4 NameRegistry.h C ABI. */
typedef int32_t NsOSStatus;

typedef struct RegEntryID {
    uint32_t contents[4];
} RegEntryID;

typedef void *RegEntryIter;
typedef uint32_t RegEntryIterationOp;
typedef int32_t RegCStrPathName;
typedef uint32_t RegPropertyValueSize;

enum {
    kRegIterContinue = 0x00000001u,
    kNrNotFoundErr = -2539,
    kCapsMagic = 0x53534443u,
    kCapsVersion1 = 0x00010000u,
    kControlAbiVersion1 = 0x00010000u,
    kCapScanoutBar0 = 0x00000001u,
    kCapVblIrqBar1 = 0x00000002u,
    kCapNqdProbe = 0x00000004u,
    kCapAllImplemented = 0x00000007u
};

extern NsOSStatus RegistryEntryIDInit(RegEntryID *id);
extern NsOSStatus RegistryEntryIDDispose(RegEntryID *id);
extern NsOSStatus RegistryCStrEntryLookup(const RegEntryID *searchPointID,
                                          const char *pathName,
                                          RegEntryID *foundEntry);
extern NsOSStatus RegistryEntryIterateCreate(RegEntryIter *cookie);
extern NsOSStatus RegistryEntryIterateDispose(RegEntryIter *cookie);
extern NsOSStatus RegistryEntryIterate(RegEntryIter *cookie,
                                       RegEntryIterationOp relationship,
                                       RegEntryID *foundEntry,
                                       Boolean *done);
extern NsOSStatus RegistryEntryToPathSize(const RegEntryID *entryID,
                                          Size *pathSize);
extern NsOSStatus RegistryCStrEntryToPath(const RegEntryID *entryID,
                                          char *pathName,
                                          Size pathSize);
extern NsOSStatus RegistryPropertyGetSize(const RegEntryID *entryID,
                                          const char *propertyName,
                                          RegPropertyValueSize *propertySize);
extern NsOSStatus RegistryPropertyGet(const RegEntryID *entryID,
                                      const char *propertyName,
                                      void *propertyValue,
                                      RegPropertyValueSize *propertySize);

static Boolean read_expect_file(char *out, size_t cap)
{
    FSSpec spec;
    short vref = 0;
    size_t len = 0;
    OSErr err;

    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (tb_find_named_volume("TestOut", &vref)) {
        err = FSMakeFSSpec(vref, 2L, "\pdisplay_expect.txt", &spec);
    } else {
        err = gt_document_beside_me("\pdisplay_expect.txt", &spec);
    }
    if (err != noErr) {
        return false;
    }
    if (gt_read_file_text(&spec, out, cap, &len) != noErr) {
        return false;
    }
    while (len > 0 && (out[len - 1] == '\r' || out[len - 1] == '\n' ||
                       out[len - 1] == ' ' || out[len - 1] == '\t')) {
        out[--len] = '\0';
    }
    return out[0] != '\0';
}

static NsOSStatus get_cstr_prop(const RegEntryID *entry, const char *prop,
                                char *out, size_t cap, RegPropertyValueSize *out_sz)
{
    RegPropertyValueSize sz = 0u;
    NsOSStatus st;

    out[0] = '\0';
    st = RegistryPropertyGetSize(entry, prop, &sz);
    if (st != noErr) {
        if (out_sz != NULL) *out_sz = 0u;
        return st;
    }
    if (out_sz != NULL) *out_sz = sz;
    if (sz == 0u || (size_t)sz > cap) {
        return paramErr;
    }
    st = RegistryPropertyGet(entry, prop, out, &sz);
    if (st != noErr) {
        return st;
    }
    out[(sz < cap) ? sz : (cap - 1u)] = '\0';
    return noErr;
}

static NsOSStatus get_u32_prop(const RegEntryID *entry, const char *prop,
                               uint32_t *out_val)
{
    RegPropertyValueSize sz = 0u;
    uint32_t v = 0u;
    NsOSStatus st = RegistryPropertyGetSize(entry, prop, &sz);
    if (st != noErr) {
        return st;
    }
    if (sz != 4u) {
        return paramErr;
    }
    st = RegistryPropertyGet(entry, prop, &v, &sz);
    if (st == noErr) {
        *out_val = v;
    }
    return st;
}

static Boolean find_display_node(RegEntryID *out_entry, char *out_how, size_t how_cap)
{
    NsOSStatus st;
    RegEntryIter iter = NULL;
    Boolean done = false;

    (void)RegistryEntryIDInit(out_entry);
    st = RegistryCStrEntryLookup(NULL, "Devices:device-tree:pci:video", out_entry);
    if (st == noErr) {
        snprintf(out_how, how_cap, "direct_lookup");
        return true;
    }

    if (RegistryEntryIterateCreate(&iter) != noErr || iter == NULL) {
        snprintf(out_how, how_cap, "iterate_create_failed_%ld", (long)st);
        return false;
    }
    while (!done) {
        RegEntryID cur;
        char dtype[32];
        (void)RegistryEntryIDInit(&cur);
        st = RegistryEntryIterate(&iter, kRegIterContinue, &cur, &done);
        if (st != noErr || done) {
            break;
        }
        if (get_cstr_prop(&cur, "device_type", dtype, sizeof dtype, NULL) == noErr &&
            strcmp(dtype, "display") == 0) {
            *out_entry = cur;
            (void)RegistryEntryIterateDispose(&iter);
            snprintf(out_how, how_cap, "device_type_scan");
            return true;
        }
        (void)RegistryEntryIDDispose(&cur);
    }
    (void)RegistryEntryIterateDispose(&iter);
    snprintf(out_how, how_cap, "not_found");
    return false;
}

static Boolean is_ati_extension_name(const unsigned char *pstr)
{
    static const char k_gl_ati[] = "OpenGLRendererATI";
    size_t n;

    if (pstr == NULL) {
        return false;
    }
    n = (size_t)pstr[0];
    if (n >= 4u && memcmp(pstr + 1, "ATI ", 4u) == 0) {
        return true;
    }
    if (n == sizeof(k_gl_ati) - 1u &&
        memcmp(pstr + 1, k_gl_ati, sizeof(k_gl_ati) - 1u) == 0) {
        return true;
    }
    return false;
}

static OSErr scan_or_move_ati_extensions(TbLog *log, short vref, long src_dir,
                                         long dst_dir, const char *tag,
                                         unsigned *out_matches)
{
    short index = 1;

    *out_matches = 0u;
    while (index > 0) {
        Str255 name;
        CInfoPBRec item;
        OSErr err;

        memset(name, 0, sizeof name);
        memset(&item, 0, sizeof item);
        item.hFileInfo.ioVRefNum = vref;
        item.hFileInfo.ioDirID = src_dir;
        item.hFileInfo.ioFDirIndex = index;
        item.hFileInfo.ioNamePtr = name;
        err = PBGetCatInfoSync(&item);
        if (err == fnfErr) {
            return noErr;
        }
        if (err != noErr) {
            return err;
        }
        if ((item.hFileInfo.ioFlAttrib & 0x10) != 0 || !is_ati_extension_name(name)) {
            index++;
            continue;
        }
        (*out_matches)++;
        if (tag != NULL) {
            tb_log_line(log,
                        "ATI_EXT_%s name=%.*s creator=0x%08lx type=0x%08lx",
                        tag, (int)name[0], (const char *)(name + 1),
                        (unsigned long)item.hFileInfo.ioFlFndrInfo.fdCreator,
                        (unsigned long)item.hFileInfo.ioFlFndrInfo.fdType);
        }
        if (dst_dir == 0L) {
            index++;
            continue;
        }
        {
            CMovePBRec move;
            memset(&move, 0, sizeof move);
            move.ioVRefNum = vref;
            move.ioDirID = src_dir;
            move.ioNamePtr = name;
            move.ioNewDirID = dst_dir;
            err = PBCatMoveSync(&move);
            if (err != noErr) {
                return err;
            }
        }
    }
    return paramErr;
}

static OSErr audit_or_disable_ati_extensions(TbLog *log, Boolean move_to_disabled,
                                             unsigned *out_moved,
                                             unsigned *out_active,
                                             unsigned *out_disabled)
{
    short active_vref = 0, disabled_vref = 0;
    long active_dir = 0L, disabled_dir = 0L;
    OSErr err;

    *out_moved = 0u;
    *out_active = 0u;
    *out_disabled = 0u;

    err = FindFolder(-32768, kExtensionFolderType, false, &active_vref, &active_dir);
    if (err != noErr) {
        return err;
    }
    err = FindFolder(-32768, 'extD', move_to_disabled, &disabled_vref, &disabled_dir);
    if (err != noErr && !move_to_disabled) {
        /* Extensions (Disabled) need not exist yet on a clean read-only audit. */
        err = scan_or_move_ati_extensions(log, active_vref, active_dir, 0L, NULL, out_active);
        return err;
    }
    if (err != noErr) {
        return err;
    }
    if (active_vref != disabled_vref || active_dir == disabled_dir) {
        return paramErr;
    }
    if (move_to_disabled) {
        err = scan_or_move_ati_extensions(log, active_vref, active_dir, disabled_dir,
                                          "MOVED", out_moved);
        if (err != noErr) {
            return err;
        }
        err = FlushVol(NULL, active_vref);
        if (err != noErr) {
            return err;
        }
    }
    err = scan_or_move_ati_extensions(log, active_vref, active_dir, 0L, NULL, out_active);
    if (err != noErr) {
        return err;
    }
    err = scan_or_move_ati_extensions(log, disabled_vref, disabled_dir, 0L, NULL, out_disabled);
    return err;
}

int main(void)
{
    TbLog log;
    RegEntryID video;
    char how[64];
    char path[256];
    char name[64], dtype[64], model[64], compat_raw[128], expect[64];
    const char *compat_first = "";
    const char *compat_second = "";
    unsigned compat_count = 0u;
    RegPropertyValueSize compat_sz = 0u, caps_sz = 0u, aa_sz = 0u, assign_sz = 0u;
    uint32_t vendor_id = 0u, device_id = 0u, class_code = 0u, irq_pin = 0u;
    uint32_t aapl_addr[2] = {0u, 0u};
    uint32_t assigned[10] = {0u};
    uint32_t caps[4] = {0u, 0u, 0u, 0u};
    NsOSStatus caps_st;
    Boolean caps_present = false;
    Size path_sz = 0;
    long jpos = -1;
    unsigned rc = 0u;
    char detail[384];

    gt_init_toolbox();
    gt_yield_ticks(15);
    (void)read_expect_file(expect, sizeof expect);
    (void)tb_log_open(&log, "display_node_probe.txt", 1u);
    tb_log_line(&log, "BEGIN display_node_probe expect=%s host_present=%u ticks=%lu",
                expect[0] ? expect : "any",
                (unsigned)gt_host_present(), (unsigned long)TickCount());

    {
        Boolean do_move = (strcmp(expect, "prepare_disable_ati") == 0);
        unsigned moved_cnt = 0u, active_cnt = 0u, disabled_cnt = 0u;
        OSErr ext_err = audit_or_disable_ati_extensions(&log, do_move,
                                                        &moved_cnt, &active_cnt, &disabled_cnt);
        tb_log_line(&log,
                    "ATI_EXTENSIONS err=%d moved_count=%u active_count=%u disabled_count=%u",
                    (int)ext_err, moved_cnt, active_cnt, disabled_cnt);
        if (do_move) {
            if (ext_err != noErr || active_cnt != 0u) {
                tb_log_line(&log, "FAIL PREPARE_DISABLE_ATI err=%d active_count=%u",
                            (int)ext_err, active_cnt);
                rc = 25u;
                goto out;
            }
            tb_log_line(&log,
                        "PASS PREPARE_DISABLE_ATI moved_count=%u active_count=%u disabled_count=%u",
                        moved_cnt, active_cnt, disabled_cnt);
        }
    }

    if (!tb_journal_begin(&log, "DISPLAY_NODE_LOOKUP", &jpos)) {
        rc = 10u;
        goto out;
    }
    if (!find_display_node(&video, how, sizeof how)) {
        snprintf(detail, sizeof detail, "DISPLAY_NODE_LOOKUP how=%s", how);
        (void)tb_journal_commit(&log, jpos, "FAIL", detail);
        rc = 11u;
        goto out;
    }
    memset(path, 0, sizeof path);
    if (RegistryEntryToPathSize(&video, &path_sz) == noErr &&
        path_sz > 0 && (size_t)path_sz < sizeof path) {
        (void)RegistryCStrEntryToPath(&video, path, path_sz);
    } else {
        snprintf(path, sizeof path, "<path_unavailable>");
    }
    snprintf(detail, sizeof detail, "DISPLAY_NODE_LOOKUP how=%s path=%s", how, path);
    (void)tb_journal_commit(&log, jpos, "PASS", detail);

    if (get_cstr_prop(&video, "name", name, sizeof name, NULL) != noErr ||
        get_cstr_prop(&video, "device_type", dtype, sizeof dtype, NULL) != noErr ||
        get_cstr_prop(&video, "model", model, sizeof model, NULL) != noErr) {
        tb_log_line(&log, "FAIL CORE_STRINGS missing name/device_type/model");
        rc = 12u;
        goto out_dispose;
    }

    memset(compat_raw, 0, sizeof compat_raw);
    if (RegistryPropertyGetSize(&video, "compatible", &compat_sz) == noErr &&
        compat_sz > 0u && compat_sz < sizeof compat_raw) {
        if (RegistryPropertyGet(&video, "compatible", compat_raw, &compat_sz) == noErr) {
            size_t pos = 0u;
            while (pos < (size_t)compat_sz && compat_raw[pos] != '\0') {
                size_t slen = strlen(compat_raw + pos);
                if (compat_count == 0u) compat_first = compat_raw + pos;
                else if (compat_count == 1u) compat_second = compat_raw + pos;
                compat_count++;
                pos += slen + 1u;
            }
        }
    }

    tb_log_line(&log,
                "NODE_IDENTITY name=%s device_type=%s model=%s "
                "compat_count=%u compat_first=%s compat_second=%s compat_bytes=%lu",
                name, dtype, model, compat_count,
                compat_first[0] ? compat_first : "none",
                compat_second[0] ? compat_second : "none",
                (unsigned long)compat_sz);

    if (get_u32_prop(&video, "vendor-id", &vendor_id) != noErr ||
        get_u32_prop(&video, "device-id", &device_id) != noErr ||
        get_u32_prop(&video, "class-code", &class_code) != noErr ||
        get_u32_prop(&video, "interrupts", &irq_pin) != noErr) {
        tb_log_line(&log, "FAIL PCI_PROPS missing vendor/device/class/interrupts");
        rc = 13u;
        goto out_dispose;
    }
    tb_log_line(&log,
                "NODE_PCI vendor_id=0x%04lx device_id=0x%04lx class_code=0x%06lx interrupts=%lu",
                (unsigned long)vendor_id, (unsigned long)device_id,
                (unsigned long)class_code, (unsigned long)irq_pin);

    if (vendor_id != 0x1234u || device_id != 0x1111u ||
        class_code != 0x00030000u || irq_pin != 1u) {
        tb_log_line(&log, "FAIL PCI_INVARIANT unexpected_pci_ids");
        rc = 14u;
        goto out_dispose;
    }

    if (RegistryPropertyGetSize(&video, "AAPL,address", &aa_sz) != noErr ||
        aa_sz != 8u ||
        RegistryPropertyGet(&video, "AAPL,address", aapl_addr, &aa_sz) != noErr ||
        RegistryPropertyGetSize(&video, "assigned-addresses", &assign_sz) != noErr ||
        assign_sz != 40u ||
        RegistryPropertyGet(&video, "assigned-addresses", assigned, &assign_sz) != noErr) {
        tb_log_line(&log, "FAIL BAR_PROPS aa_sz=%lu assign_sz=%lu",
                    (unsigned long)aa_sz, (unsigned long)assign_sz);
        rc = 15u;
        goto out_dispose;
    }
    tb_log_line(&log,
                "NODE_BARS aapl0=0x%08lx aapl1=0x%08lx "
                "bar0_base=0x%08lx bar0_size=0x%08lx "
                "bar1_base=0x%08lx bar1_size=0x%08lx",
                (unsigned long)aapl_addr[0], (unsigned long)aapl_addr[1],
                (unsigned long)assigned[2], (unsigned long)assigned[4],
                (unsigned long)assigned[7], (unsigned long)assigned[9]);

    if (assigned[2] != 0x81000000u || assigned[4] != 0x01000000u ||
        assigned[7] != 0x82000000u || assigned[9] != 0x00001000u ||
        aapl_addr[1] != 0x82000000u) {
        tb_log_line(&log, "FAIL BAR_INVARIANT unexpected_bar0_or_bar1");
        rc = 16u;
        goto out_dispose;
    }
    tb_log_line(&log, "PASS PCI_BAR_INVARIANTS vendor=0x1234 device=0x1111 bar0=0x81000000 bar1=0x82000000");

    caps_st = RegistryPropertyGetSize(&video, "SheepStation,display-caps", &caps_sz);
    if (caps_st == noErr) {
        if (caps_sz != 16u ||
            RegistryPropertyGet(&video, "SheepStation,display-caps", caps, &caps_sz) != noErr) {
            tb_log_line(&log, "FAIL CAPS_RECORD bad_size=%lu", (unsigned long)caps_sz);
            rc = 17u;
            goto out_dispose;
        }
        caps_present = true;
        tb_log_line(&log,
                    "CAPS_RECORD present=1 size=%lu magic=0x%08lx version=0x%08lx "
                    "features=0x%08lx control_abi=0x%08lx",
                    (unsigned long)caps_sz,
                    (unsigned long)caps[0], (unsigned long)caps[1],
                    (unsigned long)caps[2], (unsigned long)caps[3]);
        if (caps[0] != kCapsMagic || caps[1] != kCapsVersion1 ||
            caps[3] != kControlAbiVersion1 ||
            (caps[2] & ~(uint32_t)kCapAllImplemented) != 0u ||
            (caps[2] & (kCapScanoutBar0 | kCapVblIrqBar1)) !=
                (kCapScanoutBar0 | kCapVblIrqBar1)) {
            tb_log_line(&log, "FAIL CAPS_RECORD invalid_fields");
            rc = 18u;
            goto out_dispose;
        }
        tb_log_line(&log, "PASS CAPS_RECORD valid=1 features=0x%08lx",
                    (unsigned long)caps[2]);
    } else if (caps_st == kNrNotFoundErr) {
        tb_log_line(&log, "CAPS_RECORD present=0 status=%ld", (long)caps_st);
        tb_log_line(&log, "PASS CAPS_RECORD absent_on_standard=1");
    } else {
        tb_log_line(&log, "FAIL CAPS_RECORD unexpected_err=%ld", (long)caps_st);
        rc = 19u;
        goto out_dispose;
    }

    if (expect[0] != '\0') {
        if (strcmp(expect, "standard") == 0) {
            if (strcmp(model, "NewSheep Virtual Display") != 0 ||
                strcmp(compat_first, "NewSheep,Display") != 0 ||
                compat_count != 1u || caps_present) {
                tb_log_line(&log, "FAIL EXPECT_MATCH expected=standard got_model=%s caps=%u",
                            model, (unsigned)caps_present);
                rc = 20u;
                goto out_dispose;
            }
        } else if (strcmp(expect, "sheepstation_off") == 0 ||
                   strcmp(expect, "sheepstation_probe") == 0) {
            uint32_t want_features = kCapScanoutBar0 | kCapVblIrqBar1 |
                (strcmp(expect, "sheepstation_probe") == 0 ? kCapNqdProbe : 0u);
            if (strcmp(model, "SheepStation,Display") != 0 ||
                strcmp(compat_first, "SheepStation,Display") != 0 ||
                strcmp(compat_second, "NewSheep,Display") != 0 ||
                compat_count != 2u || !caps_present || caps[2] != want_features) {
                tb_log_line(&log,
                            "FAIL EXPECT_MATCH expected=%s got_model=%s caps=%u features=0x%08lx want=0x%08lx",
                            expect, model, (unsigned)caps_present,
                            (unsigned long)caps[2], (unsigned long)want_features);
                rc = 21u;
                goto out_dispose;
            }
        } else if (strcmp(expect, "prepare_disable_ati") == 0) {
            if (strcmp(model, "NewSheep Virtual Display") != 0 || caps_present) {
                tb_log_line(&log, "FAIL EXPECT_MATCH expected=prepare_disable_ati got_model=%s",
                            model);
                rc = 22u;
                goto out_dispose;
            }
        }
        tb_log_line(&log, "PASS EXPECT_MATCH expect=%s", expect);
    }

    tb_log_line(&log, "PASS DISPLAY_NODE_PROBE model=%s caps_present=%u",
                model, (unsigned)caps_present);

out_dispose:
    (void)RegistryEntryIDDispose(&video);
out:
    tb_log_line(&log, "END display_node_probe rc=%u", rc);
    tb_log_close(&log);
    if (gt_host_present()) {
        (void)tb_report_auto(rc);
    }
    return (int)rc;
}
