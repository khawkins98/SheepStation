/*
 * TestbenchReport: standalone Retro68 helper that reads :TestbenchPlan
 * (optional: "rc=<0-49> nonce=<X>" or "rc=<0-49>") or defaults to rc=0 and
 * reports to SheepStation via [SHEEPSTATION-TESTBENCH] on OP_DEBUG_STR (0xfe67).
 * Refuses cleanly without invoking 0xfe67 when the host-presence signature
 * ('Baah' + 'SHST') is absent.
 */
#include "testbench_report.h"

#include <stdlib.h>

static void parse_plan_file(unsigned *rc_out, char *nonce_out, size_t nonce_cap)
{
    FSSpec spec;
    char buf[160];
    size_t len = 0;
    const char *p;

    *rc_out = 0u;
    if (nonce_cap > 0) {
        nonce_out[0] = '\0';
    }
    if (gt_document_beside_me("\pTestbenchPlan", &spec) != noErr) {
        return;
    }
    if (gt_read_file_text(&spec, buf, sizeof buf, &len) != noErr) {
        return;
    }
    p = strstr(buf, "rc=");
    if (p != NULL) {
        long v = strtol(p + 3, NULL, 10);
        if (v >= 0 && v <= (long)kTbMaxRc) {
            *rc_out = (unsigned)v;
        }
    }
    p = strstr(buf, "nonce=");
    if (p != NULL && nonce_cap > 1) {
        size_t i = 0;
        p += 6;
        while (p[i] != '\0' && p[i] != '\r' && p[i] != '\n' &&
               p[i] != ' ' && p[i] != '\t' && i + 1 < nonce_cap) {
            nonce_out[i] = p[i];
            ++i;
        }
        nonce_out[i] = '\0';
    }
}

int main(void)
{
    unsigned rc = 0u;
    char nonce[65];

    gt_init_toolbox();
    if (!gt_host_present()) {
        return 0;
    }
    parse_plan_file(&rc, nonce, sizeof nonce);
    if (nonce[0] != '\0') {
        (void)tb_report(rc, nonce);
    } else {
        (void)tb_report_auto(rc);
    }
    return 0;
}
