/*
 * Full Mac OS 9.2.2 Gestalt selector census probe.
 * Design precedent: Copland-Revamped (SamwiseMerriadoc) gestaltprobe, adapted to
 * flush outputs every 16 selectors to TestOut:gestalt.txt and report via TestbenchReport
 * when gt_host_present() holds (stays safe on QEMU mac99 / real Macs without 0xfe67).
 */
#include "testbench_io.h"

#include <stdint.h>

static void fourcc_str(uint32_t sel, char out[5])
{
    int i;
    for (i = 0; i < 4; ++i) {
        unsigned char c = (unsigned char)((sel >> (24 - 8 * i)) & 0xffu);
        out[i] = (c >= 0x20 && c < 0x7f && c != ',') ? (char)c : '?';
    }
    out[4] = '\0';
}

static const uint32_t kSelectors[] = {
    /* System / CPU / Memory / Architecture */
    'sysv', 'sysu', 'sysa', 'mach', 'proc', 'cput', 'ppcf', 'fpu ',
    'mmu ', 'addr', 'ram ', 'lram', 'lmem', 'pgsz', 'rom ', 'romv',
    'vm  ', 'flmp', 'pclk', 'bclk', 'mclk', 'ptbl', 'nwk ', 'nk  ',
    'mp  ', 'mpcp', 'atvc', 'sltc', 'prty', 'hdwr', 'powr', 'pmgr',
    'tmgr', 'os  ', 'ostt', 'tbbt', 'xttt', 'vers', 'micn', 'kbd ',
    'a/ux', 'l2cr', 'l3cr', 'cpus', 'mcpu', 'mtyp', 'nvrm', 'pram',
    'exec', 'rtim', 'clok', 'rtas', 'chrp', 'of  ', 'nwr ', 'boot',
    /* QuickDraw / Display / Color / Sound */
    'qd  ', 'qdrw', 'dply', 'dpth', 'ndrv', 'pci ', 'agp ', 'vram',
    'snd ', 'mixr', 'sndi', 'snda', 'ttsc', 'appr', 'anim', 'thds',
    /* File System / Resources / Toolbox / AppleEvents */
    'alis', 'evnt', 'atlk', 'conn', 'crm ', 'ctbv', 'dbac', 'ditl',
    'easy', 'edtn', 'fold', 'font', 'fs  ', 'fxfr', 'help', 'icon',
    'misc', 'nmgr', 'pop!', 'ppc ', 'rsrc', 'scr#', 'scri', 'stdf',
    'nlup', 'term', 'te  ', 'ser ', 'nav ', 'ascr', 'drag', 'tsmv',
    'txtn', 'utf8', 'unic', 'flid', 'hfs+', 'extf',
    /* Networking / Carbon / QuickTime / Buses */
    'otan', 'otvr', 'enet', 'gmac', 'usb ', 'usbm', 'usbh', 'hid ',
    'ata ', 'atpi', 'scsi', 'fwir', 'cfrg', 'cfmg', 'cbon', 'cbvn',
    'qtim', 'qtvr', 'qtic', 'qts ', 'qtx ',
    /* Host-specific probes (expect undef -5551 on real Mac / QEMU) */
    'SHST', 'Baah'
};

int main(void)
{
    TbLog log;
    TbLog done_log;
    size_t i, n = sizeof(kSelectors) / sizeof(kSelectors[0]);
    unsigned ok_cnt = 0u, err_cnt = 0u;
    UInt32 ticks = TickCount();

    gt_init_toolbox();
    (void)tb_log_open(&log, "gestalt.txt", 16u);
    tb_log_line(&log, "BEGIN gestaltprobe count=%u host_present=%u ticks=%lu",
                (unsigned)n, (unsigned)gt_host_present(), (unsigned long)ticks);

    for (i = 0; i < n; ++i) {
        uint32_t sel = kSelectors[i];
        LONGINT val = 0;
        OSErr err = Gestalt((OSType)sel, &val);
        char name[5];
        fourcc_str(sel, name);
        if (err == noErr) {
            ++ok_cnt;
        } else {
            ++err_cnt;
        }
        tb_log_line(&log, "SEL,%s,%08x,%d,%08lx",
                    name, (unsigned)sel, (int)err, (unsigned long)(uint32_t)val);
    }

    tb_log_line(&log, "END total=%u ok=%u err=%u", (unsigned)n, ok_cnt, err_cnt);
    tb_log_close(&log);

    if (tb_log_open(&done_log, "gestalt.done", 1u)) {
        tb_log_line(&done_log, "ok=%u err=%u", ok_cnt, err_cnt);
        tb_log_close(&done_log);
    }

    if (gt_host_present()) {
        (void)tb_report_auto(0u);
    }
    return 0;
}
