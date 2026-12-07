/* Host-only actual plugin/control fixture. Synthetic APIs are not guest proof. */
#include <assert.h>
#include <setjmp.h>
#include <stdlib.h>
static jmp_buf stopped;
static void fixture_exit(int status) { assert(status == 0); longjmp(stopped, 1); }
#define exit fixture_exit
#include "qemu-memwatch-plugin.c"
#undef exit

static char output[32768];
static unsigned lookups, physical, classification, registrations, value_reads;
static int available, io_value, store_value = 1;
static unsigned shift_value = 2;
static uint64_t pa_value;
static qemu_plugin_mem_value supplied_value;
static qemu_plugin_vcpu_mem_cb_t registered_mem_cb;
static void *registered_userdata;
static enum qemu_plugin_cb_flags flags_seen;
static enum qemu_plugin_mem_rw rw_seen;
struct qemu_plugin_hwaddr { int unused; } handle;
struct qemu_plugin_register { unsigned slot; } reg_handles[8];
static unsigned register_reads, memory_reads, insn_reads;
static unsigned reg_width[8], insn_width = 4, insn_got = 4;
static int reg_ok[8], memory_ok = 1, memory_got = -1, mem_be = 1;
static uint32_t reg_value[8];
static uint8_t translated[4] = {0x90,0x91,0,0};
static uint64_t translated_pc = 0x68061474, read_addresses[4];
static size_t read_lengths[4];
void qemu_plugin_outs(const char *s) { assert(strlen(output)+strlen(s)<sizeof(output)); strcat(output,s); }
bool qemu_plugin_mem_is_store(qemu_plugin_meminfo_t i) { (void)i; return store_value; }
unsigned qemu_plugin_mem_size_shift(qemu_plugin_meminfo_t i) { (void)i; return shift_value; }
qemu_plugin_mem_value qemu_plugin_mem_get_value(qemu_plugin_meminfo_t i) {
    assert(i==17); value_reads++; return supplied_value;
}
struct qemu_plugin_hwaddr *qemu_plugin_get_hwaddr(qemu_plugin_meminfo_t i, uint64_t va) {
    assert(i==17 && va==0xf20); lookups++; return available ? &handle : NULL;
}
uint64_t qemu_plugin_hwaddr_phys_addr(const struct qemu_plugin_hwaddr *h) { assert(h==&handle); physical++; return pa_value; }
bool qemu_plugin_hwaddr_is_io(const struct qemu_plugin_hwaddr *h) { assert(h==&handle); classification++; return io_value; }
GArray *qemu_plugin_get_registers(void) {
    GArray *a = g_array_new(FALSE,FALSE,sizeof(qemu_plugin_reg_descriptor));
    assert(g_reg_n <= 8);
    for (int r=0;r<g_reg_n;r++) {
        reg_handles[r].slot=r;
        qemu_plugin_reg_descriptor d = {&reg_handles[r],g_reg_names[r],NULL,true};
        g_array_append_val(a,d);
    }
    return a;
}
bool qemu_plugin_read_register(struct qemu_plugin_register *h, GByteArray *b) {
    unsigned r=h->slot; assert(r<8); register_reads++;
    for (unsigned n=0;n<reg_width[r];n++) {
        uint8_t v=n<4 ? (uint8_t)(reg_value[r] >> (8*(mem_be ? 3-n:n))) : 0xa5;
        g_byte_array_append(b,&v,1);
    }
    return reg_ok[r];
}
bool qemu_plugin_read_memory_vaddr(uint64_t a, GByteArray *b, size_t n) {
    assert(memory_reads<4); read_addresses[memory_reads]=a;
    read_lengths[memory_reads++]=n;
    unsigned got=memory_got<0 ? n:(unsigned)memory_got;
    for (unsigned i=0;i<got;i++) { uint8_t v=i; g_byte_array_append(b,&v,1); }
    return memory_ok;
}
bool qemu_plugin_mem_is_big_endian(qemu_plugin_meminfo_t i) { assert(i==17); return mem_be; }
size_t qemu_plugin_insn_size(const struct qemu_plugin_insn *i) { (void)i; return insn_width; }
size_t qemu_plugin_insn_data(const struct qemu_plugin_insn *i, void *dest, size_t len) {
    (void)i; assert(len==4 && insn_got<=4); insn_reads++;
    memcpy(dest,translated,insn_got); return insn_got;
}
void qemu_plugin_register_vcpu_tb_trans_cb(qemu_plugin_id_t id, qemu_plugin_vcpu_tb_trans_cb_t cb) { (void)id; assert(cb==tb_trans_cb); registrations++; }
size_t qemu_plugin_tb_n_insns(const struct qemu_plugin_tb *tb) { (void)tb; return 1; }
struct qemu_plugin_insn *qemu_plugin_tb_get_insn(const struct qemu_plugin_tb *tb, size_t n) { (void)tb; assert(n==0); return (struct qemu_plugin_insn *)&handle; }
uint64_t qemu_plugin_insn_vaddr(const struct qemu_plugin_insn *i) { (void)i; return translated_pc; }
void qemu_plugin_register_vcpu_mem_cb(struct qemu_plugin_insn *i, qemu_plugin_vcpu_mem_cb_t cb,
        enum qemu_plugin_cb_flags flags, enum qemu_plugin_mem_rw rw, void *u) {
    (void)i; assert(cb==mem_cb && (g_qualify || (uintptr_t)u==0x68061474)); flags_seen=flags; rw_seen=rw;
    registered_mem_cb=cb; registered_userdata=u;
}
static void reset(void) {
    output[0]=0; lookups=physical=classification=registrations=value_reads=0;
    registered_mem_cb=NULL; registered_userdata=NULL;
    g_qualify=0; g_pa=0; g_hits=0; g_max=256; g_stopn=0; g_access=1; g_size=4;
    g_addr_active=1; g_addr_lo=0xf20; g_addr_hi=0xf2f;
    g_val_active=g_pc_active=0; g_val_lo=g_val_hi=0; g_reg_n=g_mem_n=0;
    store_value=1; shift_value=2; available=io_value=0; pa_value=0;
    register_reads=memory_reads=insn_reads=0; g_regs_resolved=0;
    memset(g_reg_handles,0,sizeof(g_reg_handles));
    for (unsigned r=0;r<8;r++) { reg_width[r]=4; reg_ok[r]=1; reg_value[r]=0; }
    reg_value[0]=0x91a2b3c4; reg_value[1]=0xf20; reg_value[2]=0x1000;
    reg_value[3]=0xfffffff2; reg_value[4]=0x2000; reg_value[5]=0x3000;
    reg_value[6]=0xd032; reg_value[7]=0x1f80003f;
    memory_ok=1; memory_got=-1; mem_be=1; insn_width=insn_got=4;
    translated_pc=0x68061474; memcpy(translated,"\x90\x91\x00\x00",4);
    memset(&supplied_value,0,sizeof(supplied_value));
    supplied_value.type=QEMU_PLUGIN_MEM_VALUE_U32; supplied_value.data.u32=0xffc2d738;
}
static void event(void) { mem_cb(7,17,0xf20,g_qualify ? registered_userdata:(void *)(uintptr_t)0x68061474); }
static const char *base="[MEMWATCH] #1 st pc=0x68061474 addr=0x00000f20 val=0x00000000ffc2d738 sz=4";
static void expect_event(const char *suffix) { char expected[256]; snprintf(expected,sizeof(expected),"%s%s\n",base,suffix); assert(!strcmp(output,expected)); }
static void width_controls(void) {
    static const struct {
        unsigned shift;
        enum qemu_plugin_mem_value_type type;
        uint64_t value;
        const char *hex;
    } widths[] = {
        {0,QEMU_PLUGIN_MEM_VALUE_U8,0x91,"0000000000000091"},
        {1,QEMU_PLUGIN_MEM_VALUE_U16,0x91a2,"00000000000091a2"},
        {2,QEMU_PLUGIN_MEM_VALUE_U32,0x91a2b3c4,"0000000091a2b3c4"},
        {3,QEMU_PLUGIN_MEM_VALUE_U64,UINT64_C(0x91a2b3c4d5e6f708),"91a2b3c4d5e6f708"},
    };
    static const struct {
        int available, io;
        uint64_t pa;
        const char *suffix;
    } states[] = {
        {0,0,0," vcpu=7 pa=<unavailable>"},
        {1,0,0," vcpu=7 pa=0x0000000000000000 io=0"},
        {1,0,0x4f20," vcpu=7 pa=0x0000000000004f20 io=0"},
        {1,1,UINT64_C(0xfedcba9876543210)," vcpu=7 pa=0xfedcba9876543210 io=1"},
    };
    unsigned accepted=0, rejected=0;
    puts("HOST TEST: synthetic QEMU API values/PA; no guest delivery evidence");
    for (unsigned w=0; w<G_N_ELEMENTS(widths); w++) {
        for (unsigned filter=0; filter<=4; filter+=4) {
            for (unsigned mode=0; mode<3; mode++) {
                for (unsigned s=0; s<G_N_ELEMENTS(states); s++) {
                    reset();
                    char size_arg[16], expected[256];
                    snprintf(size_arg,sizeof(size_arg),"size=%u",filter);
                    char *args[]={"access=w","addr=0xf20:0xf2f",size_arg,
                                  "max=256","stopn=0",mode==2 ? "pa=1":"pa=0"};
                    assert(qemu_plugin_install(0,NULL,mode ? 6:5,args)==0);
                    snprintf(expected,sizeof(expected),
                        "[MEMWATCH] install: access=w addr=on [0x00000f20,0x00000f2f] "
                        "val=off[0x0,0x0] size=%u stopn=0 max=256%s\n",
                        filter,mode==2 ? " pa=on":"");
                    assert(!strcmp(output,expected) && registrations==1 && !lookups);
                    tb_trans_cb(0,NULL);
                    assert(registered_mem_cb && flags_seen==QEMU_PLUGIN_CB_NO_REGS && rw_seen==QEMU_PLUGIN_MEM_W);
                    shift_value=widths[w].shift;
                    /* API6 promises host-endian unsigned values: no byte swap.
                     * Poison unused union bytes to catch reading a wider member;
                     * asymmetric high-bit values expose swaps/sign extension and
                     * U64 truncation. This stub does not qualify QEMU delivery. */
                    memset(&supplied_value,0xa5,sizeof(supplied_value));
                    supplied_value.type=widths[w].type;
                    switch (supplied_value.type) {
                    case QEMU_PLUGIN_MEM_VALUE_U8: supplied_value.data.u8=widths[w].value; break;
                    case QEMU_PLUGIN_MEM_VALUE_U16: supplied_value.data.u16=widths[w].value; break;
                    case QEMU_PLUGIN_MEM_VALUE_U32: supplied_value.data.u32=widths[w].value; break;
                    case QEMU_PLUGIN_MEM_VALUE_U64: supplied_value.data.u64=widths[w].value; break;
                    default: assert(0);
                    }
                    available=states[s].available; io_value=states[s].io; pa_value=states[s].pa;
                    output[0]=0;
                    registered_mem_cb(7,17,0xf20,registered_userdata);
                    unsigned size=1u<<shift_value;
                    int admits=filter==0 || size==filter;
                    if (admits) {
                        snprintf(expected,sizeof(expected),
                            "[MEMWATCH] #1 st pc=0x68061474 addr=0x00000f20 val=0x%s sz=%u%s\n",
                            widths[w].hex,size,mode==2 ? states[s].suffix:"");
                        assert(!strcmp(output,expected) && g_hits==1 && value_reads==1);
                        assert(lookups==(unsigned)(mode==2));
                        assert(physical==(unsigned)(mode==2 && available) && classification==physical);
                        accepted++;
                    } else {
                        assert(!output[0] && !g_hits && !value_reads && !lookups && !physical && !classification);
                        rejected++;
                    }
                    printf("HOST TEST width=%u size=%u pa=%s state=%u result=%s\n",
                           size,filter,mode==0 ? "absent":mode==1 ? "off":"on",s,admits ? "accepted":"filtered");
                    fputs(output,stdout);
                }
            }
        }
    }
    assert(accepted==60 && rejected==36);
    /* Size0 is width-inclusive only for the plugin's supported value tags.
     * U128 remains unrecorded, not silently truncated into an eight-byte row. */
    reset(); g_size=0; g_pa=1; available=1; shift_value=4;
    supplied_value.type=QEMU_PLUGIN_MEM_VALUE_U128;
    supplied_value.data.u128.low=UINT64_C(0x91a2b3c4d5e6f708);
    supplied_value.data.u128.high=UINT64_C(0x1029384756abcdef);
    event();
    assert(value_reads==1 && !g_hits && !lookups && !output[0]);
    /* Distinct high halves with identical low bits exercise the full U64
     * range comparison, not only the output's hexadecimal formatting. */
    reset(); g_size=0; g_pa=1; available=1; pa_value=0x4f20; shift_value=3;
    supplied_value.type=QEMU_PLUGIN_MEM_VALUE_U64;
    supplied_value.data.u64=UINT64_C(0x91a2b3c4d5e6f708);
    g_val_active=1; g_val_lo=g_val_hi=UINT64_C(0x11a2b3c4d5e6f708);
    event(); assert(value_reads==1 && !g_hits && !lookups && !output[0]);
    g_val_lo=g_val_hi=UINT64_C(0xa1a2b3c4d5e6f708);
    event(); assert(value_reads==2 && !g_hits && !lookups && !output[0]);
    g_val_lo=g_val_hi=UINT64_C(0x91a2b3c4d5e6f708);
    event();
    assert(!strcmp(output,"[MEMWATCH] #1 st pc=0x68061474 addr=0x00000f20 val=0x91a2b3c4d5e6f708 sz=8 vcpu=7 pa=0x0000000000004f20 io=0\n"));
    assert(value_reads==3 && g_hits==1 && lookups==1 && physical==1 && classification==1);
    puts("memwatch width/value actual C fixture: PASS (96 matrix cases: 60 accepted/36 filtered; U128 exclusion; U64 range controls)");
}
static void qualifier_setup(void)
{
    reset();
    qemu_info_t info = {.target_name="ppc", .system_emulation=true,
                        .system={.smp_vcpus=1,.max_vcpus=1}};
    char *args[] = {"qualify=1","access=w","pc=0x68061474","addr=0xf20:0xf20",
                   "size=4","pa=1","max=1","stopn=0",
                   "regs=r4","regs=r17","regs=r24","regs=r27","regs=r18","regs=r19",
                   "regs=msr","regs=sdr1","mem=@0x68061460:64","mem=r24:-64:96",
                   "mem=r18:-4:16","mem=r19:0:40"};
    assert(qemu_plugin_install(0,&info,G_N_ELEMENTS(args),args)==0);
    assert(g_reg_n==8 && g_mem_n==4);
    tb_trans_cb(0,NULL);
    assert(flags_seen==QEMU_PLUGIN_CB_R_REGS && rw_seen==QEMU_PLUGIN_MEM_W);
    available=1; pa_value=0x4f20; output[0]=0;
}
static void qualifier_controls(void)
{
    qualifier_setup(); event();
    assert(strstr(output,"tb_size4=1 tb_got=4 tb_valid=1 tb_bytes=90910000"));
    assert(strstr(output,"mem_be=1 reg_order=be"));
    assert(strstr(output,"r4=0x91a2b3c4") && strstr(output,"r27=0xfffffff2"));
    assert(strstr(output,"sdr1=0x1f80003f") && strstr(output,"qual_end=1\n"));
    assert(strstr(output,"val=0x00000000ffc2d738")); /* callback value, not r4/readback */
    assert(register_reads==8 && memory_reads==4 && strlen(output)<4096);
    const uint64_t addresses[4]={0x68061460,0xfc0,0x1ffc,0x3000};
    const size_t lengths[4]={64,96,16,40};
    size_t total=0;
    for (int m=0;m<4;m++) {
        assert(read_addresses[m]==addresses[m] && read_lengths[m]==lengths[m]);
        total+=read_lengths[m];
    }
    assert(total==216);
    output[0]=0; event();
    assert(!output[0] && register_reads==8 && memory_reads==4); /* max != exit */
    /* LE is qualified by normal STW callback order, not guessed from expected values. */
    qualifier_setup(); mem_be=0; reg_value[6]=0xd033;
    memcpy(translated,"\x00\x00\x91\x90",4); tb_trans_cb(0,NULL); event();
    assert(strstr(output,"tb_bytes=00009190 mem_be=0 reg_order=le"));
    assert(strstr(output,"r4_raw=c4b3a291 r4=0x91a2b3c4") && memory_reads==4);
    qualifier_setup(); reg_value[0]=reg_value[5]=0; event();
    assert(strstr(output,"r4_valid=1 r4_raw=00000000 r4=0x00000000"));
    assert(strstr(output,"r19=0x00000000") && read_addresses[3]==0);
    qualifier_setup(); reg_value[2]=0; event();
    assert(strstr(output,"r24_valid=1") && strstr(output,"m1_addr_valid=0"));
    assert(memory_reads==3); /* valid zero register, invalid underflowing window */
    const unsigned bad_widths[]={0,1,2,3,5,8,16};
    for (unsigned i=0;i<G_N_ELEMENTS(bad_widths);i++) {
        qualifier_setup(); reg_width[2]=bad_widths[i]; event();
        assert(strstr(output,"r24_valid=0") && !strstr(output," r24=0x"));
        assert(strstr(output,"m1_base_valid=0") && memory_reads==3);
    }
    qualifier_setup(); reg_ok[2]=0; event();
    assert(strstr(output,"r24_ok=0 r24_n=4 r24_valid=0") && memory_reads==3);
    qualifier_setup(); mw_resolve_regs(); g_reg_handles[2]=NULL; event();
    assert(strstr(output,"r24_ok=0 r24_n=0 r24_valid=0") && register_reads==7 && memory_reads==3);
    for (int failure=0;failure<2;failure++) {
        qualifier_setup(); memory_ok=!failure; memory_got=3; event();
        assert(strstr(output,"m0_got=3 m0_valid=0") && !strstr(output,"m0_bytes="));
        assert(memory_reads==4 && strstr(output,"qual_end=1\n"));
    }
    qualifier_setup(); memory_got=128; event();
    assert(strstr(output,"m0_got=128 m0_valid=0") && !strstr(output,"m0_bytes="));
    qualifier_setup(); reg_width[6]=3; event();
    assert(strstr(output,"reg_order=unknown") && memory_reads==1);
    qualifier_setup(); reg_value[5]=UINT32_MAX; event();
    assert(strstr(output,"m3_base_valid=1 m3_addr_valid=0") && memory_reads==3);
    qualifier_setup(); memory_ok=0; event(); /* failed read may still resize buffer */
    assert(strstr(output,"m0_ok=0 m0_got=64 m0_valid=0") && !strstr(output,"m0_bytes="));
    for (unsigned n=0;n<4;n++) {
        qualifier_setup(); insn_got=n; tb_trans_cb(0,NULL); event();
        assert(strstr(output,"tb_valid=0") && !strstr(output,"tb_bytes="));
        assert(strstr(output,"reg_order=unknown") && memory_reads==1);
    }
    qualifier_setup(); insn_width=8; tb_trans_cb(0,NULL); event();
    assert(strstr(output,"tb_size4=0 tb_got=0 tb_valid=0") && memory_reads==1);
    qualifier_setup(); translated[0]=0x7c; tb_trans_cb(0,NULL); event();
    assert(strstr(output,"tb_valid=1 tb_bytes=7c910000") &&
           strstr(output,"reg_order=unknown") && memory_reads==1);
    qualifier_setup(); memset(translated,0,4); tb_trans_cb(0,NULL); event();
    assert(strstr(output,"tb_valid=1 tb_bytes=00000000") && memory_reads==1);
    qualifier_setup(); reg_value[6]|=1; event();
    assert(strstr(output,"reg_order=unknown") && memory_reads==1);
    /* Re-translation cannot mutate metadata already attached to an older callback. */
    qualifier_setup(); void *old=registered_userdata;
    translated[0]=0x7c; tb_trans_cb(0,NULL);
    mem_cb(7,17,0xf20,old);
    assert(strstr(output,"tb_bytes=90910000") && memory_reads==4);
    qualifier_setup(); registered_mem_cb=NULL; translated_pc=0x68061470; tb_trans_cb(0,NULL);
    assert(!registered_mem_cb);
    qualifier_setup(); store_value=0; event(); store_value=1;
    shift_value=3; event(); shift_value=2;
    mem_cb(7,17,0xf21,registered_userdata);
    assert(!output[0] && !value_reads && !lookups && !register_reads && !memory_reads);
    qualifier_setup(); available=0; event();
    assert(strstr(output,"pa=<unavailable>") && strstr(output,"qual_end=1\n"));
    qualifier_setup(); pa_value=0; event();
    assert(strstr(output,"pa=0x0000000000000000 io=0"));
    qualifier_setup(); io_value=1; event();
    assert(strstr(output,"pa=0x0000000000004f20 io=1"));
    qemu_info_t info={.target_name="ppc",.system_emulation=true,
                     .system={.smp_vcpus=1,.max_vcpus=1}};
    qualifier_setup(); g_max=2;
    assert(qemu_plugin_install(0,&info,0,NULL)==-1);
    qualifier_setup(); info.system.max_vcpus=2;
    assert(qemu_plugin_install(0,&info,0,NULL)==-1);
    qualifier_setup(); info.system.max_vcpus=1; info.target_name="ppc64";
    assert(qemu_plugin_install(0,&info,0,NULL)==-1);
    qualifier_setup(); info.target_name="ppc"; g_mem[3].len=41;
    assert(qemu_plugin_install(0,&info,0,NULL)==-1);
    reset(); char *bad="qualify=01";
    assert(qemu_plugin_install(0,NULL,1,&bad)==-1 && !registrations);
    puts("memwatch operation qualifier actual C fixture: PASS (synthetic API controls only)");
}
int main(int argc, char **argv) {
    if (argc==2 && !strcmp(argv[1],"--widths")) { width_controls(); return 0; }
    if (argc==2 && !strcmp(argv[1],"--qualifier")) { qualifier_controls(); return 0; }
    assert(argc==1);
    const char *receipt="[MEMWATCH] install: access=w addr=on [0x00000f20,0x00000f2f] val=off[0x0,0x0] size=4 stopn=0 max=256";
    char expected[256];
    for (int mode=0; mode<3; mode++) {
        reset(); char *arg= mode==2 ? "pa=1" : "pa=0";
        assert(qemu_plugin_install(0,NULL,mode ? 1:0,&arg)==0);
        snprintf(expected,sizeof(expected),"%s%s\n",receipt,mode==2 ? " pa=on":"");
        assert(!strcmp(output,expected) && registrations==1 && lookups==0);
        tb_trans_cb(0,NULL); assert(flags_seen==QEMU_PLUGIN_CB_NO_REGS && rw_seen==QEMU_PLUGIN_MEM_W);
        output[0]=0; event(); expect_event(mode==2 ? " vcpu=7 pa=<unavailable>":"");
        assert(lookups==(unsigned)(mode==2) && physical==0 && classification==0);
    }
    reset(); char *bad="pa=01"; assert(qemu_plugin_install(0,NULL,1,&bad)==-1 && registrations==0 && !output[0]);
    reset(); g_pa=1; available=1; event(); expect_event(" vcpu=7 pa=0x0000000000000000 io=0");
    assert(lookups==1 && physical==1 && classification==1);
    reset(); g_pa=1; available=1; io_value=1; pa_value=UINT64_MAX; event(); expect_event(" vcpu=7 pa=0xffffffffffffffff io=1");
    assert(lookups==1 && physical==1 && classification==1);
    reset(); g_pa=1; available=1; pa_value=0x4f20; event(); expect_event(" vcpu=7 pa=0x0000000000004f20 io=0");
    /* Rejected accesses neither acquire handles nor consume ordinals. */
    reset(); g_pa=1; store_value=0; event(); store_value=1;
    shift_value=3; event(); shift_value=2;
    mem_cb(7,17,0xf30,(void *)(uintptr_t)0x68061474);
    g_pc_active=1; g_pc_lo=0; g_pc_hi=1; event(); g_pc_active=0;
    g_val_active=1; g_val_lo=0; g_val_hi=1; event(); g_val_active=0;
    assert(!g_hits && !lookups && !output[0]);
    g_max=1; event(); assert(g_hits==1 && lookups==1); output[0]=0;
    event(); assert(g_hits==2 && lookups==1 && !output[0]);
    g_stopn=3;
    if (!setjmp(stopped)) { event(); assert(0); }
    assert(g_hits==3 && lookups==1 && strstr(output,"stopn=3 reached"));
    /* PA never promotes callback register access or alters access selection. */
    reset(); g_pa=1; g_reg_n=1; g_access=3; tb_trans_cb(0,NULL);
    assert(flags_seen==QEMU_PLUGIN_CB_R_REGS && rw_seen==QEMU_PLUGIN_MEM_RW);
    puts("memwatch PA actual C fixture: PASS");
    return 0;
}
