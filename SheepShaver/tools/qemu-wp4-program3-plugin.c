/*
 * Bounded WP4 program-exception observation, QEMU plugin API 6.
 * Contract and deliberate limits: qemu-wp4-program.md.
 *
 * A faulting word need not receive an instruction-exec callback. Instead the
 * ordinary application copies its fresh nonce in two valid instructions; their
 * next execution boundaries authenticate those copies before the cause word.
 * Exception transition, physical-vector execution, actual vector load and
 * handler continuation are separate producers. No callback writes guest state.
 *
 * One vCPU only. The active scoreboard limits register-reading TB callbacks to
 * the one stimulus window. A later distinct TB is a continued boundary, not a
 * claim that the pre-handler callback itself retired an instruction. Mac OS
 * error dialogs and application/lifecycle health are outside this observer.
 */
#include <glib.h>
#include <qemu-plugin.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define WP4_RECORD_CAP 128u
#define WP4_TB_BUDGET 4096u
#define WP4_RAM_END 0x10000000u
#define WP4_MR5 0x7c651b78u
#define WP4_MR6 0x7c862378u
#define WP4_MARKER 0x38e06a17u
#define WP4_RESULT 0x7ce33b78u
#define WP4_BLR 0x4e800020u
#define WP4_PR 0x4000u
#define WP4_PHYSICAL_MASK 0xc031u
#define WP4_CAUSE_MASK 0x001f0000u

enum Reg {
    R_PC, R_MSR, R_R1, R_R3, R_R4, R_R5, R_R6, R_R7, R_LR,
    R_SRR0, R_SRR1, R_SPRG0, R_SPRG3, R_COUNT
};
static const char *const reg_name[R_COUNT] = {
    "pc", "msr", "r1", "r3", "r4", "r5", "r6", "r7", "lr",
    "srr0", "srr1", "sprg0", "sprg3"
};
static struct qemu_plugin_register *reg_handle[R_COUNT];
static unsigned reg_matches[R_COUNT];
static GByteArray *reg_bytes, *mem_bytes;
static struct qemu_plugin_scoreboard *scoreboard;
static qemu_plugin_u64 active_word;
typedef struct { uint64_t active; } Score;

enum Mode { MODE_BENIGN, MODE_ILLEGAL, MODE_PRIVILEGED };
enum Stop { STOP_RETURN, STOP_OUTSIDE, STOP_CONTINUED };
enum Phase {
    IDLE, COPY_HIGH, COPY_LOW, EXPECT_CAUSE, EXPECT_VECTOR, VECTOR_LOAD,
    EXPECT_HANDLER, HANDLER_ENTERED, HANDLER_PROGRESS, EXPECT_BLR,
    EXPECT_RETURN, DONE, BOUNDED_DONE, REFUSED
};
static enum Mode mode;
static enum Stop stop_mode = STOP_RETURN;
static enum Phase phase;
static char nonce[17], run_token[33];
static const char *const mode_name[] = {"benign", "illegal", "privileged"};
static const char *const stop_name[] = {"return", "outside", "continued"};
static uint32_t nonce_high, nonce_low, entry_pc, cause_pc, prefix_msr;
static uint32_t app_sp, return_pc, kdp, vector_slot, handler_pc, result_value;
static unsigned records, active_tbs, reg_failures, code_rejects;
static int ready, overflow;
static const char *reason = "not-reached";

static uint32_t expected_word(void)
{
    return mode == MODE_ILLEGAL ? 0u :
           mode == MODE_PRIVILEGED ? 0x7ce000a6u : 0x60000000u;
}

static uint32_t expected_cause(void)
{
    return mode == MODE_ILLEGAL ? 0x80000u : 0x40000u;
}

static uint32_t be32(const uint8_t *b)
{
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | b[3];
}



static void active(int enabled)
{
    if (scoreboard) qemu_plugin_u64_set(active_word, 0, enabled ? 1 : 0);
}

static void record(const char *kind, const char *format, ...)
{
    char fields[1536], line[2048];
    va_list ap;
    int n;
    if (records >= WP4_RECORD_CAP - 1u) {
        overflow = 1; phase = REFUSED; reason = "record-cap"; active(0);
        return;
    }
    va_start(ap, format);
    n = vsnprintf(fields, sizeof fields, format, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof fields) {
        overflow = 1; phase = REFUSED; reason = "format-cap"; active(0);
        return;
    }
    ++records;
    n = snprintf(line, sizeof line,
        "[WP4-PROGRAM-ORACLE3] {\"schema\":3,\"seq\":%u,\"run\":\"%s\","
        "\"nonce\":\"%s\",\"mode\":\"%s\",\"kind\":\"%s\"%s}\n",
        records, run_token, nonce, mode_name[mode], kind, fields);
    if (n < 0 || (size_t)n >= sizeof line) {
        overflow = 1; phase = REFUSED; reason = "format-cap"; active(0);
        return;
    }
    qemu_plugin_outs(line);
}

/* Callback metadata identifies the executing site. The GDB `pc` register is
 * an unmodified architectural NIP sample: PPC directly chained TBs need not
 * update it, and insn-start metadata does not synchronize it. Keep both so a
 * stale raw NIP cannot falsely reject real copies or masquerade as a site. */
static void boundary_record(const char *kind, const char *callback,
    uint32_t pc, uint32_t raw_nip, const char *format, ...)
{
    char fields[1024];
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(fields, sizeof fields, format, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof fields) {
        overflow = 1; phase = REFUSED; reason = "format-cap"; active(0);
        return;
    }
    record(kind, ",\"callback\":\"%s\",\"callback_pc\":\"%08x\","
        "\"raw_nip\":\"%08x\"%s", callback, pc, raw_nip, fields);
}

static void vector3_off(void);
static void refuse(const char *why)
{
    vector3_off();
    if (phase == REFUSED) return;
    phase = REFUSED; reason = why; active(0);
    record("refused", ",\"reason\":\"%s\"", why);
}

static int read_reg(enum Reg r, uint32_t *value)
{
    if (reg_matches[r] != 1u) { ++reg_failures; return 0; }
    g_byte_array_set_size(reg_bytes, 0);
    if (!qemu_plugin_read_register(reg_handle[r], reg_bytes) ||
        reg_bytes->len != 4) {
        ++reg_failures; return 0;
    }
    *value = be32(reg_bytes->data);
    return 1;
}

#include "qemu-wp4-program3-vector.inc"

/* This is a source-identity read, never the handler load's value supplier. The
 * supplier below uses the memory callback's real value and hardware address. */
static int source_words(uint32_t entry)
{
    const uint32_t expected[6] = {
        WP4_MR5, WP4_MR6, WP4_MARKER, expected_word(), WP4_RESULT, WP4_BLR
    };
    unsigned i;
    if (!entry || (entry & 3u) || entry > UINT32_MAX - 24u) return 0;
    g_byte_array_set_size(mem_bytes, 0);
    if (!qemu_plugin_read_memory_vaddr(entry, mem_bytes, 24) ||
        mem_bytes->len != 24) return 0;
    for (i = 0; i < 6; ++i)
        if (be32(mem_bytes->data + i * 4) != expected[i]) return 0;
    return 1;
}

static int boundary(uint32_t pc, uint32_t *raw_nip)
{
    /* PC is QEMU's bound instruction metadata, never supplied by raw NIP.
     * Keep the source/offset guards: ignoring a stale register is not permission
     * to admit callbacks at arbitrary words or reuse modified source bytes. */
    if (pc < entry_pc || pc > entry_pc + 20u || ((pc - entry_pc) & 3u)) {
        refuse("instruction-metadata-range"); return 0;
    }
    if (!read_reg(R_PC, raw_nip)) { refuse("register-unavailable"); return 0; }
    if (!source_words(entry_pc)) {
        ++code_rejects; refuse("changed-stub-words"); return 0;
    }
    return 1;
}

static uint64_t unpack_site(void *userdata) { return (uint64_t)(uintptr_t)userdata; }

static void insn_cb(unsigned int vcpu, void *userdata)
{
    const uint64_t site = unpack_site(userdata);
    const uint32_t pc = (uint32_t)(site >> 32), word = (uint32_t)site;
    uint32_t hi, lo, msr, value, stack, link, raw_nip;
    if (vcpu != 0) { refuse("extra-vcpu"); return; }
    if (!ready || phase == REFUSED || phase == BOUNDED_DONE) return;
    if (word == WP4_MR5) {
        if (!read_reg(R_R3, &hi) || !read_reg(R_R4, &lo)) {
            refuse("register-unavailable"); return;
        }
        if (hi != nonce_high || lo != nonce_low) return;
        if (!source_words(pc)) { ++code_rejects; return; }
        if (phase != IDLE) { refuse("duplicate-stimulus"); return; }
        entry_pc = pc; cause_pc = pc + 12u;
        if (!boundary(pc, &raw_nip) || !read_reg(R_MSR, &msr) ||
            !read_reg(R_R1, &stack) || !read_reg(R_LR, &link)) {
            refuse("register-unavailable"); return;
        }
        if (!(msr & WP4_PR)) { refuse("stimulus-not-user-mode"); return; }
        if (!stack || (stack & 3u) || !link || (link & 3u)) {
            refuse("invalid-call-boundary"); return;
        }
        prefix_msr = msr; app_sp = stack; return_pc = link;
        phase = COPY_HIGH; active(1);
        boundary_record("stub-entry-pre", "instruction-exec-pre", pc, raw_nip,
            ",\"entry\":\"%08x\",\"cause_pc\":\"%08x\","
            "\"word\":\"%08x\",\"msr\":\"%08x\",\"sp\":\"%08x\",\"lr\":\"%08x\"",
            entry_pc, cause_pc, expected_word(), msr, stack, link);
        return;
    }
    if (phase == IDLE || phase == DONE) return;
    if (word == WP4_MR6 && pc == entry_pc + 4u) {
        if (phase != COPY_HIGH || !boundary(pc, &raw_nip)) { refuse("prefix-order"); return; }
        if (!read_reg(R_R5, &hi) || hi != nonce_high) {
            refuse("nonce-high-copy"); return;
        }
        phase = COPY_LOW;
        boundary_record("nonce-high-copied", "instruction-exec-pre", pc, raw_nip, ",\"r5\":\"%08x\"", hi);
    } else if (word == WP4_MARKER && pc == entry_pc + 8u) {
        if (phase != COPY_LOW || !boundary(pc, &raw_nip)) { refuse("prefix-order"); return; }
        if (!read_reg(R_R5, &hi) || !read_reg(R_R6, &lo) ||
            !read_reg(R_MSR, &msr) || hi != nonce_high || lo != nonce_low ||
            msr != prefix_msr) { refuse("prefix-registers"); return; }
        phase = EXPECT_CAUSE;
        boundary_record("prefix-pre-marker", "instruction-exec-pre", pc, raw_nip,
            ",\"cause_pc\":\"%08x\",\"r5\":\"%08x\","
            "\"r6\":\"%08x\",\"msr\":\"%08x\"",
            cause_pc, hi, lo, msr);
    } else if (word == WP4_RESULT && pc == entry_pc + 16u) {
        if ((mode == MODE_BENIGN && phase != EXPECT_CAUSE) ||
            (mode != MODE_BENIGN && phase != HANDLER_PROGRESS) || !boundary(pc, &raw_nip)) {
            refuse("stub-resume-order"); return;
        }
        if (!read_reg(R_R7, &value) || !read_reg(R_R1, &stack) ||
            !read_reg(R_MSR, &msr) || stack != app_sp) {
            refuse("stub-resume-registers"); return;
        }
        if (mode == MODE_BENIGN && value != 0x6a17u) {
            refuse("benign-result"); return;
        }
        result_value = value; phase = EXPECT_BLR;
        boundary_record(mode == MODE_BENIGN ? "post-nop-boundary" : "stub-resumed",
            "instruction-exec-pre", pc, raw_nip,
            ",\"r7\":\"%08x\",\"sp\":\"%08x\",\"msr\":\"%08x\"",
            value, stack, msr);
    } else if (word == WP4_BLR && pc == entry_pc + 20u) {
        if (phase != EXPECT_BLR || !boundary(pc, &raw_nip)) { refuse("blr-order"); return; }
        if (!read_reg(R_R3, &value) || !read_reg(R_LR, &link) ||
            value != result_value || link != return_pc) {
            refuse("stub-result-registers"); return;
        }
        phase = EXPECT_RETURN;
        boundary_record("stub-result-pre-blr", "instruction-exec-pre", pc, raw_nip,
            ",\"r3\":\"%08x\",\"lr\":\"%08x\"", value, link);
    }
}

static void discon_cb(qemu_plugin_id_t id, unsigned int vcpu,
    enum qemu_plugin_discon_type type, uint64_t from, uint64_t to)
{
    (void)id;
    if (vector3_running) { vector3_off(); refuse("intervening-discontinuity"); return; }
    if (vcpu != 0) { refuse("extra-vcpu"); return; }
    if (!ready || phase == IDLE || phase == DONE || phase == BOUNDED_DONE || phase == REFUSED) return;
    record("discontinuity", ",\"callback\":\"discontinuity\",\"type\":%u,\"from\":\"%016" PRIx64
        "\",\"to\":\"%016" PRIx64 "\"", (unsigned)type, from, to);
    /* Do not read registers here: the API's source/destination metadata is
     * useful, but its architectural snapshot is not the vector boundary. */
    if (mode == MODE_BENIGN || phase != EXPECT_CAUSE ||
        type != QEMU_PLUGIN_DISCON_EXCEPTION || from != cause_pc || to != 0x700u) {
        refuse("unexpected-discontinuity"); return;
    }
    phase = EXPECT_VECTOR;
}

static void tb_cb(unsigned int vcpu, void *userdata)
{
    const uint64_t site = unpack_site(userdata);
    const uint32_t pc = (uint32_t)(site >> 32), first_word = (uint32_t)site;
    uint32_t msr, srr0, srr1, hi, lo, marker, sprg3, raw_nip, stack, value;
    if (vcpu != 0) { refuse("extra-vcpu"); return; }
    if (!ready || phase == IDLE || phase == DONE || phase == BOUNDED_DONE || phase == REFUSED) return;
    if (++active_tbs > WP4_TB_BUDGET) { refuse("active-tb-cap"); return; }
    if (!read_reg(R_PC, &raw_nip)) {
        refuse("register-unavailable"); return;
    }
    /* Prefix splits may only advance to the next admitted word. This prevents
     * jumping away and later reusing a stale nonce latch at the same PC. */
    if ((phase == COPY_HIGH && pc != entry_pc + 4u) ||
        (phase == COPY_LOW && pc != entry_pc + 8u) ||
        (phase == EXPECT_CAUSE && pc != cause_pc &&
         !(mode == MODE_BENIGN && pc == entry_pc + 16u))) {
        refuse("prefix-tb-gap"); return;
    }
    if (phase == EXPECT_CAUSE && pc == cause_pc && first_word != expected_word()) {
        refuse("translated-cause-mismatch"); return;
    }
    if (phase == EXPECT_VECTOR) {
        if (pc != 0x700u || !read_reg(R_MSR, &msr) ||
            !read_reg(R_SRR0, &srr0) || !read_reg(R_SRR1, &srr1) ||
            !read_reg(R_R5, &hi) || !read_reg(R_R6, &lo) ||
            !read_reg(R_R7, &marker) || !read_reg(R_SPRG0, &kdp) ||
            !read_reg(R_SPRG3, &sprg3)) {
            refuse("vector-registers"); return;
        }
        if ((msr & WP4_PHYSICAL_MASK) || srr0 != cause_pc ||
            (srr1 & WP4_CAUSE_MASK) != expected_cause() ||
            srr1 != ((prefix_msr & 0x0200ffffu) | expected_cause()) ||
            !(srr1 & WP4_PR) || hi != nonce_high || lo != nonce_low ||
            marker != 0x6a17u) { refuse("vector-state"); return; }
        /* The current SPRG3 is an operand, not evidence of task ownership.
         * Only the separately witnessed serving read can supply the target. */
        phase = VECTOR_LOAD; vector3_arm(sprg3);
        vector_slot = sprg3 + 0x1cu;
        if (phase==REFUSED) return;
        boundary_record("physical-vector-pre", "tb-exec-pre", pc, raw_nip,
            ",\"word\":\"%08x\",\"msr\":\"%08x\","
            "\"srr0\":\"%08x\",\"srr1\":\"%08x\",\"r5\":\"%08x\","
            "\"r6\":\"%08x\",\"r7\":\"%08x\",\"kdp\":\"%08x\","
            "\"sprg3\":\"%08x\",\"slot\":\"%08x\"",
            first_word, msr, srr0, srr1, hi, lo, marker, kdp, sprg3, vector_slot);
    } else if (phase == VECTOR_LOAD) {
        if (pc < 0x700u || pc >= 0x800u) refuse("vector-load-not-observed");
    } else if (phase == EXPECT_HANDLER) {
        if (pc >= 0x700u && pc < 0x800u) return;
        uint32_t vector_lr;
        if (pc != handler_pc || !read_reg(R_LR, &vector_lr) || vector_lr != 0x724u) {
            refuse("unexpected-vector-target"); return;
        }
        vector3_off();
        if (!read_reg(R_MSR, &msr) || (msr & WP4_PHYSICAL_MASK)) {
            refuse("handler-mode"); return;
        }
        phase = HANDLER_ENTERED; vector3_proxy_pending=1;
        boundary_record("vector-outside-pre", "tb-exec-pre", pc, raw_nip,
            ",\"word\":\"%08x\",\"msr\":\"%08x\",\"lr\":\"%08x\"",
            first_word, msr, vector_lr);
    } else if (phase == HANDLER_ENTERED && pc != handler_pc) {
        uint32_t sp,lr,r3,r7;
        if (vector3_proxy_pending) {refuse("vector3-target-proxy-missing");return;}
        if (!read_reg(R_R1,&sp) || !read_reg(R_LR,&lr) || !read_reg(R_R3,&r3) ||
            !read_reg(R_R7,&r7) || !read_reg(R_MSR,&msr)) {refuse("continuation-registers");return;}
        phase = HANDLER_PROGRESS;
        boundary_record("outside-next-distinct-tb", "tb-exec-pre", pc, raw_nip,
            ",\"from\":\"%08x\",\"sp\":\"%08x\",\"lr\":\"%08x\","
            "\"r3\":\"%08x\",\"r7\":\"%08x\",\"msr\":\"%08x\","
            "\"boundary\":\"next-distinct-tb-no-discontinuity\"", handler_pc,sp,lr,r3,r7,msr);
        if (stop_mode == STOP_CONTINUED && phase != REFUSED) {
            phase = BOUNDED_DONE; reason = "bounded-continued-observed"; active(0);
        }
    } else if (phase == EXPECT_RETURN) {
        if (pc != return_pc || !read_reg(R_R1, &stack) ||
            !read_reg(R_R3, &value) || !read_reg(R_MSR, &msr) ||
            stack != app_sp || value != result_value) {
            refuse("stub-return-boundary"); return;
        }
        phase = DONE; reason = "stub-return-observed"; active(0);
        boundary_record("stub-return", "tb-exec-pre", pc, raw_nip,
            ",\"sp\":\"%08x\",\"r3\":\"%08x\","
            "\"msr\":\"%08x\",\"boundary\":\"caller-tb-after-blr\"",
            stack, value, msr);
    }
}

static uint32_t insn_word(struct qemu_plugin_insn *insn)
{
    uint8_t bytes[4];
    if (qemu_plugin_insn_data(insn, bytes, sizeof bytes) != sizeof bytes) return UINT32_MAX;
    return be32(bytes);
}

static void tb_trans(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    const size_t n = qemu_plugin_tb_n_insns(tb);
    size_t i;
    (void)id;
    if (!n) return;
    struct qemu_plugin_insn *first = qemu_plugin_tb_get_insn(tb, 0);
    const uint64_t first_pc = qemu_plugin_insn_vaddr(first);
    const uint64_t tb_site = (first_pc << 32) | insn_word(first);
    qemu_plugin_register_vcpu_tb_exec_cond_cb(tb, tb_cb, QEMU_PLUGIN_CB_R_REGS,
        QEMU_PLUGIN_COND_NE, active_word, 0, (void *)(uintptr_t)tb_site);
    qemu_plugin_register_vcpu_tb_exec_cond_cb(tb,vector3_tb,QEMU_PLUGIN_CB_R_REGS,
        QEMU_PLUGIN_COND_NE,vector3_word,0,(void *)(uintptr_t)tb_site);
    /* Presence is bound to this TB translation, never treated as numeric PA. */
    uint64_t proxy_token=(first_pc<<1) | (qemu_plugin_insn_haddr(first)!=NULL);
    qemu_plugin_register_vcpu_tb_exec_cond_cb(tb,vector3_proxy_cb,QEMU_PLUGIN_CB_R_REGS,
        QEMU_PLUGIN_COND_NE,active_word,0,(void *)(uintptr_t)proxy_token);
    for (i = 0; i < n; ++i) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        const uint64_t pc = qemu_plugin_insn_vaddr(insn);
        const uint32_t word = insn_word(insn);
        const uint64_t site = (pc << 32) | word;
        if (word == WP4_MR5) {
            /* Reject known non-prefixes at translation, but retain split-TB
             * candidates. Runtime reads authenticate all six actual words. */
            const uint32_t words[6] = {WP4_MR5, WP4_MR6, WP4_MARKER,
                expected_word(), WP4_RESULT, WP4_BLR};
            size_t j;
            for (j = 1; j < 6 && i + j < n; ++j) {
                struct qemu_plugin_insn *next = qemu_plugin_tb_get_insn(tb, i + j);
                if (qemu_plugin_insn_vaddr(next) != pc + j * 4 ||
                    insn_word(next) != words[j]) break;
            }
            if (j < 6 && i + j < n) continue;
            qemu_plugin_register_vcpu_insn_exec_cb(insn, insn_cb,
                QEMU_PLUGIN_CB_R_REGS, (void *)(uintptr_t)site);
        } else if (word == WP4_MR6 || word == WP4_MARKER ||
                   word == WP4_RESULT || word == WP4_BLR) {
            if (word == WP4_MARKER && i + 1 < n &&
                (qemu_plugin_insn_vaddr(qemu_plugin_tb_get_insn(tb, i + 1)) != pc + 4 ||
                 insn_word(qemu_plugin_tb_get_insn(tb, i + 1)) != expected_word())) continue;
            qemu_plugin_register_vcpu_insn_exec_cond_cb(insn, insn_cb,
                QEMU_PLUGIN_CB_R_REGS, QEMU_PLUGIN_COND_NE, active_word, 0,
                (void *)(uintptr_t)site);
        }
        if (pc >= 0x700u && pc < 0x800u) {
            qemu_plugin_register_vcpu_insn_exec_cond_cb(insn,vector3_insn,QEMU_PLUGIN_CB_R_REGS,
                QEMU_PLUGIN_COND_NE,vector3_word,0,(void *)(uintptr_t)site);
            qemu_plugin_register_vcpu_mem_cb(insn,vector3_memory,QEMU_PLUGIN_CB_NO_REGS,
                QEMU_PLUGIN_MEM_RW,(void *)(uintptr_t)site);
        }
    }
}

static void vcpu_init(qemu_plugin_id_t id, unsigned int vcpu)
{
    unsigned found = 0;
    guint i;
    int k;
    GArray *registers;
    (void)id;
    if (vector3_running) refuse("vcpu-init-during-window");
    if (vcpu != 0) { refuse("extra-vcpu"); return; }
    reg_bytes = g_byte_array_new(); mem_bytes = g_byte_array_new();
    registers = qemu_plugin_get_registers();
    if (!registers) { refuse("required-register-list-missing"); return; }
    for (i = 0; i < registers->len; ++i) {
        qemu_plugin_reg_descriptor *d = &g_array_index(registers, qemu_plugin_reg_descriptor, i);
        for (k = 0; k < R_COUNT; ++k) {
            const char *feature = k >= R_SRR0 ? "org.qemu.power.spr" : "org.gnu.gdb.power.core";
            if (d->name && d->feature && !strcmp(d->name, reg_name[k]) && !strcmp(d->feature, feature)) {
                reg_handle[k] = d->handle; ++reg_matches[k];
            }
        }
    }
    for (k=0;k<R_COUNT;++k) if (reg_matches[k]==1u) ++found;
    g_array_free(registers, TRUE);
    if (found != R_COUNT) { refuse("required-register-missing"); return; }
    ready = 1;
    if (stop_mode == STOP_RETURN) {
        record("armed", ",\"vcpu\":0,\"registers\":%u,\"record_cap\":%u,\"tb_budget\":%u",
            found, WP4_RECORD_CAP, WP4_TB_BUDGET);
    } else {
        record("armed", ",\"vcpu\":0,\"registers\":%u,\"record_cap\":%u,\"tb_budget\":%u,\"stop\":\"%s\"",
            found, WP4_RECORD_CAP, WP4_TB_BUDGET, stop_name[stop_mode]);
    }
}

static void finished(qemu_plugin_id_t id, void *userdata)
{
    char line[1536];
    const char *status = phase == DONE ? "observed" : phase == REFUSED ? "refused" : "unmeasured";
    (void)id; (void)userdata;
    vector3_off();
    if (phase != DONE && phase != BOUNDED_DONE && phase != REFUSED && phase != IDLE) reason = "incomplete-sequence";
    ++records;
    snprintf(line, sizeof line,
        "[WP4-PROGRAM-ORACLE3] {\"schema\":3,\"seq\":%u,\"run\":\"%s\","
        "\"nonce\":\"%s\",\"mode\":\"%s\",\"kind\":\"summary\","
        "\"status\":\"%s\",\"reason\":\"%s\",\"records\":%u,\"overflow\":%d,"
        "\"active_tbs\":%u,\"register_failures\":%u,\"code_rejects\":%u,"
        "\"guest_error\":\"external-unmeasured\"}\n",
        records, run_token, nonce, mode_name[mode], status, reason, records,
        overflow, active_tbs, reg_failures, code_rejects);
    qemu_plugin_outs(line);
    active(0);
}

static int hex_field(const char *s, size_t length)
{
    size_t i;
    if (strlen(s) != length) return 0;
    for (i = 0; i < length; ++i)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return 1;
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
    const qemu_info_t *info, int argc, char **argv)
{
    int i, seen_nonce = 0, seen_mode = 0, seen_run = 0, seen_stop = 0;
    if (!info->system_emulation || strcmp(info->target_name, "ppc") ||
        info->version.cur < 6 || info->system.smp_vcpus != 1 ||
        info->system.max_vcpus != 1 || sizeof(uintptr_t) < 8) return 1;
    for (i = 0; i < argc; ++i) {
        if (!strncmp(argv[i], "nonce=", 6) && !seen_nonce &&
            hex_field(argv[i] + 6, 16)) {
            memcpy(nonce, argv[i] + 6, 17); seen_nonce = 1;
        } else if (!strncmp(argv[i], "run=", 4) && !seen_run &&
                   hex_field(argv[i] + 4, 32)) {
            memcpy(run_token, argv[i] + 4, 33); seen_run = 1;
        } else if (!strncmp(argv[i], "mode=", 5) && !seen_mode) {
            int m;
            for (m = MODE_BENIGN; m <= MODE_PRIVILEGED; ++m)
                if (!strcmp(argv[i] + 5, mode_name[m])) break;
            if (m > MODE_PRIVILEGED) return 1;
            mode = (enum Mode)m; seen_mode = 1;
        } else if (!strncmp(argv[i], "stop=", 5) && !seen_stop) {
            int s;
            for (s = STOP_RETURN; s <= STOP_CONTINUED; ++s)
                if (!strcmp(argv[i] + 5, stop_name[s])) break;
            if (s > STOP_CONTINUED) return 1;
            stop_mode = (enum Stop)s; seen_stop = 1;
        } else return 1;
    }
    if (!seen_nonce || !seen_mode || !seen_run || mode == MODE_BENIGN) return 1;
    /* The full sixteen digits may exceed unsigned long on a 32-bit host, which
     * is refused above. Explicit halves keep the register contract portable. */
    {
        char half[9];
        memcpy(half, nonce, 8); half[8] = 0;
        nonce_high = (uint32_t)strtoul(half, NULL, 16);
        nonce_low = (uint32_t)strtoul(nonce + 8, NULL, 16);
    }
    if (!(nonce_high | nonce_low)) return 1;
    scoreboard = qemu_plugin_scoreboard_new(sizeof(Score));
    active_word = (qemu_plugin_u64){scoreboard, offsetof(Score, active)};
    vector3_score=qemu_plugin_scoreboard_new(sizeof(Score));
    vector3_word=(qemu_plugin_u64){vector3_score,offsetof(Score,active)};
    qemu_plugin_register_vcpu_init_cb(id, vcpu_init);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans);
    qemu_plugin_register_vcpu_discon_cb(id, QEMU_PLUGIN_DISCON_ALL, discon_cb);
    qemu_plugin_register_atexit_cb(id, finished, NULL);
    return 0;
}
