/* Synthetic API-6 host control, NOT an emulator or a live qualification.
 * Include the actual producer and the actual installed header. The API below
 * supplies explicit fixture states; no guest, media, or monitor is contacted. */
#ifndef WP4_PLUGIN_SOURCE
#define WP4_PLUGIN_SOURCE "qemu-wp4-program-plugin.c"
#endif
#include WP4_PLUGIN_SOURCE
#include <assert.h>

struct qemu_plugin_register { unsigned index; };
struct qemu_plugin_scoreboard { uint64_t value; };
struct qemu_plugin_hwaddr { unsigned unused; };
struct qemu_plugin_insn {
    uint32_t pc, word;
    qemu_plugin_vcpu_udata_cb_t exec;
    qemu_plugin_vcpu_mem_cb_t mem;
    void *exec_data, *mem_data;
    int conditional;
    qemu_plugin_vcpu_udata_cb_t diag_exec;
    void *diag_data;
    qemu_plugin_vcpu_mem_cb_t diag_mem;
    void *diag_mem_data;
};
struct qemu_plugin_tb {
    struct qemu_plugin_insn insns[6];
    size_t count;
    qemu_plugin_vcpu_udata_cb_t exec;
    void *data;
    qemu_plugin_vcpu_udata_cb_t diag_exec;
    void *diag_data;
};
static struct qemu_plugin_register handles[R_COUNT];
static uint32_t fixture_regs[R_COUNT], fixture_words[6];
static uint32_t fixture_entry = 0x100000;
static struct qemu_plugin_hwaddr fixture_hw;
static struct qemu_plugin_scoreboard fixture_score,fixture_diag_score;
static unsigned fixture_score_calls,fixture_debug_after_refusal;
static int fixture_in_diag_memory;
static qemu_plugin_vcpu_simple_cb_t init_callback;
static qemu_plugin_vcpu_tb_trans_cb_t translate_callback;
static qemu_plugin_vcpu_discon_cb_t discon_callback;
static qemu_plugin_udata_cb_t exit_callback;
static void *exit_data;
static const char *scenario;
static uint64_t fixture_pa = 0x137c;
static unsigned fixture_width = 2;
static bool fixture_io;
static uint32_t fixture_handler = 0xf1dc58;
static int fixture_value_type = QEMU_PLUGIN_MEM_VALUE_U32;
#define IS(s) (!strcmp(scenario, (s)))
#define DIAGNOSTIC() (!strncmp(scenario,"diag-",5))
#define UNUSED(x) (void)(x)

void qemu_plugin_outs(const char *s) { fputs(s, stdout); }
void qemu_plugin_u64_set(qemu_plugin_u64 e, unsigned v, uint64_t value)
{ UNUSED(v); e.score->value = value; }
struct qemu_plugin_scoreboard *qemu_plugin_scoreboard_new(size_t size)
{ assert(size == sizeof(Score)); return fixture_score_calls++ ? &fixture_diag_score : &fixture_score; }
bool qemu_plugin_read_register(struct qemu_plugin_register *h, GByteArray *b)
{
    if(fixture_in_diag_memory)exit(10);
    unsigned index=h?h->index:R_COUNT;
    assert(index<=R_COUNT);
    if((IS("diag-read-fail") && phase==REFUSED && index==R_R1))return false;
    if ((IS("read-fail") && index == R_R5) ||
        (IS("pc-read-fail") && index == R_PC)) return false;
    uint32_t x = index==R_COUNT?0x01234567u:fixture_regs[index];
    uint8_t bytes[4] = {x >> 24, x >> 16, x >> 8, x};
    g_byte_array_append(b, bytes, (IS("pc-bad-width") || (IS("diag-short") && phase==REFUSED)) && index == R_PC ? 3 : 4); return true;
}
bool qemu_plugin_read_memory_vaddr(uint64_t addr, GByteArray *b, size_t len)
{
    if(phase==REFUSED){++fixture_debug_after_refusal;return false;}
    if (IS("memory-unavailable") || addr != fixture_entry || len != 24) return false;
    for (unsigned i = 0; i < 6; ++i) {
        uint32_t x = fixture_words[i];
        uint8_t bytes[4] = {x >> 24, x >> 16, x >> 8, x};
        g_byte_array_append(b, bytes, 4);
    }
    return true;
}
GArray *qemu_plugin_get_registers(void)
{
    if (IS("missing-list")) return NULL;
    GArray *a = g_array_new(false, false, sizeof(qemu_plugin_reg_descriptor));
    for (unsigned i = 0; i < R_COUNT; ++i) {
        if (IS("missing-register") && i == R_SRR1) continue;
        handles[i].index = i;
        qemu_plugin_reg_descriptor d = {&handles[i], reg_name[i], IS("diag-missing-feature")?NULL:vector_diag_feature(i), true};
        g_array_append_val(a, d);
    }
    qemu_plugin_reg_descriptor zero={NULL,"r0","org.gnu.gdb.power.core",true};g_array_append_val(a,zero);
    if(IS("diag-ambiguous-feature")){qemu_plugin_reg_descriptor duplicate={&handles[R_LR],"lr","org.gnu.gdb.power.core",true};g_array_append_val(a,duplicate);}
    if(IS("diag-shadow-alias")){static struct qemu_plugin_register shadow={R_COUNT+1};qemu_plugin_reg_descriptor duplicate={&shadow,"lr","org.qemu.power.spr",true};g_array_append_val(a,duplicate);}
    return a;
}
void qemu_plugin_register_vcpu_init_cb(qemu_plugin_id_t id, qemu_plugin_vcpu_simple_cb_t cb)
{ UNUSED(id); init_callback = cb; }
void qemu_plugin_register_vcpu_tb_trans_cb(qemu_plugin_id_t id, qemu_plugin_vcpu_tb_trans_cb_t cb)
{ UNUSED(id); translate_callback = cb; }
void qemu_plugin_register_vcpu_discon_cb(qemu_plugin_id_t id,
    enum qemu_plugin_discon_type type, qemu_plugin_vcpu_discon_cb_t cb)
{ UNUSED(id); assert(type == QEMU_PLUGIN_DISCON_ALL); discon_callback = cb; }
void qemu_plugin_register_atexit_cb(qemu_plugin_id_t id, qemu_plugin_udata_cb_t cb, void *data)
{ UNUSED(id); exit_callback = cb; exit_data = data; }
void qemu_plugin_register_vcpu_tb_exec_cond_cb(struct qemu_plugin_tb *tb,
    qemu_plugin_vcpu_udata_cb_t cb, enum qemu_plugin_cb_flags flags,
    enum qemu_plugin_cond cond, qemu_plugin_u64 e, uint64_t imm, void *data)
{
    assert(flags == QEMU_PLUGIN_CB_R_REGS && cond == QEMU_PLUGIN_COND_NE && imm == 0);
    if(e.score==&fixture_diag_score){tb->diag_exec=cb;tb->diag_data=data;}
    else {tb->exec = cb; tb->data = data;}
}
void qemu_plugin_register_vcpu_insn_exec_cb(struct qemu_plugin_insn *i,
    qemu_plugin_vcpu_udata_cb_t cb, enum qemu_plugin_cb_flags flags, void *data)
{ assert(flags == QEMU_PLUGIN_CB_R_REGS); i->exec = cb; i->exec_data = data; }
void qemu_plugin_register_vcpu_insn_exec_cond_cb(struct qemu_plugin_insn *i,
    qemu_plugin_vcpu_udata_cb_t cb, enum qemu_plugin_cb_flags flags,
    enum qemu_plugin_cond cond, qemu_plugin_u64 e, uint64_t imm, void *data)
{
    assert(cond == QEMU_PLUGIN_COND_NE && imm == 0 && flags==QEMU_PLUGIN_CB_R_REGS);
    if(e.score==&fixture_diag_score){i->diag_exec=cb;i->diag_data=data;}
    else {qemu_plugin_register_vcpu_insn_exec_cb(i, cb, flags, data); i->conditional = 1;}
}
void qemu_plugin_register_vcpu_mem_cb(struct qemu_plugin_insn *i,
    qemu_plugin_vcpu_mem_cb_t cb, enum qemu_plugin_cb_flags flags,
    enum qemu_plugin_mem_rw rw, void *data)
{
    assert(flags == QEMU_PLUGIN_CB_NO_REGS);
    if(cb==vector_diag_memory){assert(rw==QEMU_PLUGIN_MEM_RW);i->diag_mem=cb;i->diag_mem_data=data;}
    else {assert(rw==QEMU_PLUGIN_MEM_R);i->mem = cb; i->mem_data = data;}
}
size_t qemu_plugin_tb_n_insns(const struct qemu_plugin_tb *tb) { return tb->count; }
struct qemu_plugin_insn *qemu_plugin_tb_get_insn(const struct qemu_plugin_tb *tb, size_t i)
{ assert(i < tb->count); return (struct qemu_plugin_insn *)&tb->insns[i]; }
size_t qemu_plugin_insn_data(const struct qemu_plugin_insn *i, void *dest, size_t len)
{
    assert(len == 4); uint8_t *b = dest;
    b[0] = i->word >> 24; b[1] = i->word >> 16; b[2] = i->word >> 8; b[3] = i->word;
    return 4;
}
uint64_t qemu_plugin_insn_vaddr(const struct qemu_plugin_insn *i) { return i->pc; }
unsigned qemu_plugin_mem_size_shift(qemu_plugin_meminfo_t info)
{ UNUSED(info); return fixture_width; }
bool qemu_plugin_mem_is_store(qemu_plugin_meminfo_t info) { UNUSED(info); return IS("diag-store"); }
bool qemu_plugin_mem_is_big_endian(qemu_plugin_meminfo_t info) { UNUSED(info); return true; }
qemu_plugin_mem_value qemu_plugin_mem_get_value(qemu_plugin_meminfo_t info)
{
    UNUSED(info); qemu_plugin_mem_value v = {.type = fixture_value_type};
    v.data.u32 = fixture_handler; return v;
}
struct qemu_plugin_hwaddr *qemu_plugin_get_hwaddr(qemu_plugin_meminfo_t info, uint64_t addr)
{ UNUSED(info); UNUSED(addr); return (IS("missing-hwaddr") || IS("diag-no-hardware")) ? NULL : &fixture_hw; }
bool qemu_plugin_hwaddr_is_io(const struct qemu_plugin_hwaddr *h)
{ UNUSED(h); return fixture_io; }
uint64_t qemu_plugin_hwaddr_phys_addr(const struct qemu_plugin_hwaddr *h)
{ UNUSED(h); return fixture_pa; }

static void translate(struct qemu_plugin_tb *tb, uint32_t pc, uint32_t word)
{
    memset(tb, 0, sizeof *tb); tb->count = 1;
    tb->insns[0].pc = pc; tb->insns[0].word = word;
    translate_callback(1, tb);
}
static void tb_boundary(struct qemu_plugin_tb *tb)
{
    /* Default model keeps architectural NIP at branch/exception updates only.
     * Direct chaining and instruction-start callbacks do not assign GDB PC.
     * The alternative precise model is explicitly synthetic, never API proof. */
    if (IS("precise-nip")) fixture_regs[R_PC] = tb->insns[0].pc;
    if(IS("diag-before-parent") && fixture_diag_score.value && tb->diag_exec)tb->diag_exec(0,tb->diag_data);
    if (fixture_score.value && tb->exec) tb->exec(0, tb->data);
    if(!IS("diag-before-parent") && fixture_diag_score.value && tb->diag_exec)tb->diag_exec(0,tb->diag_data);
}
static void instruction(struct qemu_plugin_tb *tb)
{
    tb_boundary(tb);
    struct qemu_plugin_insn *i = &tb->insns[0];
    if (i->exec && (!i->conditional || fixture_score.value)) i->exec(0, i->exec_data);
    if(i->diag_exec && fixture_diag_score.value)i->diag_exec(0,i->diag_data);
}

static void diagnostic_memory(struct qemu_plugin_tb *tb)
{
    fixture_in_diag_memory=1;
    if(tb->insns[0].diag_mem && fixture_diag_score.value)
        tb->insns[0].diag_mem(0,0,fixture_pa,tb->insns[0].diag_mem_data);
    fixture_in_diag_memory=0;
}
static void diagnostic_fixture(void)
{
    struct qemu_plugin_tb prefix[7],outside;
    const uint32_t pcs[]={0x708,0x70c,0x710,0x714,0x718,0x71c,0x720};
    const uint32_t words[]={0x7c3143a6,0x7c2802a6,0x7c3243a6,0x7c3342a6,0x8021001c,0x7c2803a6,0x4e800021};
    for(unsigned i=0;i<7;i++)translate(&prefix[i],pcs[i],words[i]);
    translate(&outside,fixture_handler,0x60000000);
    fixture_pa=0x20001c;
    if(IS("diag-io"))fixture_io=true;
    if(IS("diag-wide"))fixture_width=3;
    if(IS("diag-value-type"))fixture_value_type=QEMU_PLUGIN_MEM_VALUE_U64;
    if(IS("diag-parent-end"))return;
    for(unsigned i=0;i<7;i++){
        if(i==4 && IS("diag-reordered-memory"))diagnostic_memory(&prefix[i]);
        if(!(i==4 && IS("diag-missing-pre")))instruction(&prefix[i]);
        if(i==3)fixture_regs[R_R1]=fixture_regs[R_SPRG3];
        if(i==4){
            /* The load can update r1 before its mem callback. Only the actual
             * pre latch may supply operands; debug reads are forbidden here. */
            fixture_regs[R_R1]=fixture_handler;
            diagnostic_memory(&prefix[i]);
            if(IS("diag-memory-cap"))for(unsigned k=0;k<64;k++)diagnostic_memory(&prefix[i]);
        }
        if(i==5)fixture_regs[R_LR]=fixture_regs[R_R1];
        if(i==4 && IS("diag-extra-vcpu"))vector_diag_insn(1,prefix[i].insns[0].diag_data);
        if(i==4 && IS("diag-extra-init"))init_callback(1,1);
        if(i==4 && IS("diag-intervening"))discon_callback(1,0,QEMU_PLUGIN_DISCON_EXCEPTION,0x718,0x700);
        if(i==4 && IS("diag-instruction-cap"))for(unsigned k=0;k<40;k++)instruction(&prefix[i]);
        if(i==4 && IS("diag-row-cap"))for(unsigned k=0;k<260;k++)if(vector_diag_running)vector_diag_emit(0,"fixture-only","");
        if(i==4 && IS("diag-byte-cap")){
            char padding[1800];memset(padding,'x',sizeof padding-1);padding[sizeof padding-1]=0;
            for(unsigned k=0;k<100;k++)if(vector_diag_running)vector_diag_emit(0,"fixture-only",",\"padding\":\"%s\"",padding);
        }
    }
    if(!IS("diag-stale-nip"))fixture_regs[R_PC]=fixture_handler;
    tb_boundary(&outside);
    for(unsigned k=0;k<10;k++){instruction(&prefix[4]);tb_boundary(&outside);diagnostic_memory(&prefix[4]);}
    if(fixture_debug_after_refusal)exit(9);
}

int main(int argc, char **argv)
{
    scenario = argc > 1 ? argv[1] : "good";
    const char *mode_arg = argc > 2 ? argv[2] : "illegal";
    char mode_option[40]; snprintf(mode_option, sizeof mode_option, "mode=%s", mode_arg);
    char *options[] = {"nonce=123456789abcdef0", "run=11112222333344445555666677778888", mode_option};
    qemu_info_t info = {.target_name = "ppc", .version = {.cur = 6, .min = 6},
        .system_emulation = true, .system = {.smp_vcpus = 1, .max_vcpus = 1}};
    if (IS("smp2")) info.system.smp_vcpus = 2;
    if (IS("bad-api")) info.version.cur = 5;
    if (IS("zero-nonce")) options[0] = "nonce=0000000000000000";
    if (IS("duplicate-option")) options[1] = options[0];
    int rc = qemu_plugin_install(1, &info, 3, options);
    if (rc) { puts("INSTALL-REFUSED"); return 0; }
    init_callback(1, 0);
    fixture_regs[R_MSR] = IS("pr0") ? 0x30 : 0x4030;
    fixture_regs[R_R1] = 0x200000; fixture_regs[R_LR] = 0x300000;
    fixture_regs[R_R3] = IS("wrong-nonce") ? 1 : 0x12345678;
    fixture_regs[R_R4] = 0x9abcdef0;
    uint32_t words[] = {WP4_MR5, WP4_MR6, WP4_MARKER, expected_word(), WP4_RESULT, WP4_BLR};
    memcpy(fixture_words, words, sizeof words);
    fixture_regs[R_PC] = IS("entry-stale-nip") ? 0x400000 : fixture_entry;
    if (IS("replay-boundary")) {
        /* Guard-only replay of asset-free F observations. Source words here are
         * synthetic; no nonce/PR1/cause/handler/app observation is asserted. */
        fixture_entry = entry_pc = 0xfff00180;
        for (unsigned j = 0; j < 3; ++j) {
            uint32_t site, raw, sampled;
            if (scanf("%x %x", &site, &raw) != 2 || site != entry_pc + j * 4) return 2;
            fixture_regs[R_PC] = raw;
            if (!boundary(site, &sampled) || sampled != raw) return 3;
            printf("GUARD-REPLAY site=%08x raw_nip=%08x\n", site, sampled);
        }
        char extra;
        if (scanf(" %c", &extra) != EOF) return 4;
        return 0;
    }
    struct qemu_plugin_tb stub[6], vector, handler, continued, caller, detour;
    /* All blocks pretranslate while the scoreboard is OFF, including a
     * one-word cause TB that never receives a normal exec callback. */
    for (unsigned j = 0; j < 6; ++j)
        translate(&stub[j], 0x100000 + j * 4,
                  IS("cause-metadata") && j == 3 ? 0x60000000 : words[j]);
    translate(&vector, 0x700, DIAGNOSTIC()?0x48000008:0x7d1042a6);
    translate(&handler, fixture_handler, 0x7c0802a6);
    translate(&continued, fixture_handler + 4, 0x90010008);
    translate(&caller, 0x300000, 0x60000000);
    translate(&detour, 0x400000, 0x60000000);
    if (IS("missing-prefix-callback")) stub[1].insns[0].exec = NULL;
    if (IS("whole-tb") || IS("whole-stale-cause")) {
        struct qemu_plugin_tb whole = {0}; whole.count = 6;
        for (unsigned j = 0; j < 6; ++j) {
            whole.insns[j].pc = 0x100000 + j * 4;
            whole.insns[j].word = IS("whole-stale-cause") && j == 3 ? 0x60000000 : words[j];
        }
        translate_callback(1, &whole);
        stub[0] = whole;
        for (unsigned j = 1; j < 3; ++j) {
            stub[j].insns[0] = whole.insns[j]; stub[j].exec = NULL;
        }
        stub[3].exec = NULL;
    }
    if (IS("wrong-instruction-metadata")) stub[1].insns[0].exec_data =
        (void *)(uintptr_t)(((uint64_t)0x100008 << 32) | WP4_MR6);
    if (IS("stale-tb-metadata")) stub[1].data = stub[0].data;
    if (IS("wrong-vector-metadata")) vector.data =
        (void *)(uintptr_t)(((uint64_t)0x704 << 32) | vector.insns[0].word);
    if (IS("wrong-memory-metadata")) vector.insns[0].mem_data = (void *)(uintptr_t)0x900;
    if (IS("wrong-caller-metadata")) caller.data =
        (void *)(uintptr_t)(((uint64_t)0x300004 << 32) | caller.insns[0].word);
    instruction(&stub[0]); fixture_regs[R_R5] = fixture_regs[R_R3];
    if (IS("wrong-high-copy") || IS("transient-high-copy")) fixture_regs[R_R5] ^= 1;
    if (IS("detour")) tb_boundary(&detour);
    instruction(&stub[1]); fixture_regs[R_R6] = fixture_regs[R_R4];
    if (IS("transient-high-copy")) fixture_regs[R_R5] ^= 1;
    if (IS("wrong-low-copy")) fixture_regs[R_R6] ^= 1;
    if (IS("changed-prefix-msr")) fixture_regs[R_MSR] ^= 0x20;
    if (IS("changed-source")) fixture_words[3] = 0xffffffff;
    instruction(&stub[2]); fixture_regs[R_R7] = 0x6a17;
    tb_boundary(&stub[3]); /* Deliberately no insn callback for the cause. */
    if (IS("extra-vcpu")) discon_callback(1, 1, QEMU_PLUGIN_DISCON_EXCEPTION, 0x10000c, 0x700);
    if (mode != MODE_BENIGN) {
        if (!IS("no-discon")) discon_callback(1, 0,
            IS("wrong-discon") ? QEMU_PLUGIN_DISCON_INTERRUPT : QEMU_PLUGIN_DISCON_EXCEPTION,
            0x10000c, 0x700);
        fixture_regs[R_PC] = 0x700; /* Synthetic architectural exception update. */
        fixture_regs[R_MSR] = IS("vector-pr") ? 0x4000 : 0;
        fixture_regs[R_SRR0] = IS("wrong-srr0") ? 0x100008 : 0x10000c;
        fixture_regs[R_SRR1] = IS("wrong-cause") ? 0x44030 :
            (0x4030 | expected_cause());
        fixture_regs[R_SPRG0] = 0x1000;
        fixture_regs[R_SPRG3] = DIAGNOSTIC()?0x200000u:IS("wrong-table") ? 0x1364 : 0x1360;
        if(DIAGNOSTIC())instruction(&vector);else tb_boundary(&vector);
        if(DIAGNOSTIC()){diagnostic_fixture();goto finish;}
        fixture_io = IS("io");
        if (IS("wide")) fixture_width = 3;
        if (IS("wrong-pa")) fixture_pa += 4;
        if (IS("value-type")) fixture_value_type = QEMU_PLUGIN_MEM_VALUE_U64;
        if (IS("handler-band")) fixture_handler = 0x50000000;
        if (!IS("missing-load") && vector.insns[0].mem)
            vector.insns[0].mem(0, 0, 0x137c, vector.insns[0].mem_data);
        if (IS("duplicate-load") && vector.insns[0].mem)
            vector.insns[0].mem(0, 0, 0x137c, vector.insns[0].mem_data);
        if (IS("wrong-handler")) handler.data =
            (void *)(uintptr_t)(((uint64_t)(fixture_handler + 4) << 32) | handler.insns[0].word);
        tb_boundary(&handler);
        if (IS("unexpected-discon"))
            discon_callback(1, 0, QEMU_PLUGIN_DISCON_INTERRUPT, 0xf1dc58, 0x900);
        if (IS("no-progress")) goto finish;
        tb_boundary(&continued);
        if (IS("cap")) for (unsigned j = 0; j < WP4_TB_BUDGET; ++j) tb_boundary(&continued);
    } else if (IS("unexpected-discon")) {
        discon_callback(1, 0, QEMU_PLUGIN_DISCON_EXCEPTION, 0x10000c, 0x700);
    }
    if (IS("handler-only")) goto finish;
    if (mode != MODE_BENIGN)
        fixture_regs[R_PC] = 0x100010; /* Synthetic architectural exception return. */
    fixture_regs[R_MSR] = 0x4030;
    if (IS("return-sp")) fixture_regs[R_R1] += 16;
    instruction(&stub[4]); fixture_regs[R_R3] = fixture_regs[R_R7];
    if (IS("return-value")) fixture_regs[R_R3] += 1;
    instruction(&stub[5]);
    fixture_regs[R_PC] = 0x300000; /* Synthetic architectural BLR target. */
    tb_boundary(&caller);
    if (IS("duplicate-stimulus")) {
        fixture_regs[R_R3] = 0x12345678; fixture_regs[R_R4] = 0x9abcdef0;
        instruction(&stub[0]);
    }
    if (IS("overflow")) for (unsigned j = 0; j < WP4_RECORD_CAP; ++j) record("synthetic", "");
finish:
    exit_callback(1, exit_data);
    return 0;
}
