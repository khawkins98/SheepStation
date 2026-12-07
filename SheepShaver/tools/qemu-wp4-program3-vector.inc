/* Separate schema-3 vector lane. The serving load supplies an address only;
 * it does not prove task ownership, handler completion, or a return contract. */
static struct qemu_plugin_scoreboard *vector3_score;
static qemu_plugin_u64 vector3_word;
static int vector3_running, vector3_token, vector3_loaded, vector3_proxy_pending;
static unsigned vector3_step;
static uint32_t vector3_sprg, vector3_r1, vector3_lr;
static const uint32_t vector3_pcs[] = {0x700,0x708,0x70c,0x710,0x714,0x718,0x71c,0x720};
static const uint32_t vector3_words[] = {0x48000008,0x7c3143a6,0x7c2802a6,0x7c3243a6,
                                        0x7c3342a6,0x8021001c,0x7c2803a6,0x4e800021};
static void vector3_off(void)
{
    vector3_running=0; vector3_token=0;
    if(vector3_score) qemu_plugin_u64_set(vector3_word,0,0);
}
static void vector3_fail(const char *why) { vector3_off(); refuse(why); }
static void vector3_arm(uint32_t sprg3)
{
    if (vector3_running || vector3_step || !sprg3 || (sprg3&3u) ||
        sprg3 > WP4_RAM_END - 0x20u) { vector3_fail("vector3-supplier-range"); return; }
    vector3_sprg=sprg3; vector3_running=1;
    qemu_plugin_u64_set(vector3_word,0,1);
}
static void vector3_tb(unsigned cpu,void *userdata)
{
    (void)userdata;
    if (vector3_running && cpu) vector3_fail("vector3-extra-vcpu");
}
static void vector3_insn(unsigned cpu,void *userdata)
{
    if (!vector3_running) return;
    if (phase==REFUSED) {vector3_off();return;}
    uint64_t site=(uint64_t)(uintptr_t)userdata;
    uint32_t pc=(uint32_t)(site>>32), word=(uint32_t)site;
    uint32_t r1,lr,sprg,raw_nip;
    if (cpu || vector3_step>=8 || pc!=vector3_pcs[vector3_step] ||
        word!=vector3_words[vector3_step] || vector3_token) {
        vector3_fail("vector3-order-word"); return;
    }
    if (!read_reg(R_PC,&raw_nip) || !read_reg(R_R1,&r1) ||
        !read_reg(R_LR,&lr) || !read_reg(R_SPRG3,&sprg)) {
        vector3_fail("vector3-register-state"); return;
    }
    if (sprg!=vector3_sprg || (pc==0x718 && r1!=sprg) ||
        (pc==0x71c && (!vector3_loaded || r1!=handler_pc)) ||
        (pc==0x720 && (!vector3_loaded || lr!=handler_pc))) {
        vector3_fail("vector3-operand-disagreement"); return;
    }
    vector3_r1=r1;vector3_lr=lr;
    boundary_record("vector-instruction-pre","instruction-exec-pre",pc,raw_nip,
        ",\"word\":\"%08x\",\"ordinal\":%u,\"r1\":\"%08x\",\"lr\":\"%08x\",\"sprg3\":\"%08x\"",
        word,vector3_step+1,r1,lr,sprg);
    if (phase==REFUSED) {vector3_off();return;}
    ++vector3_step;
    if (pc==0x718) vector3_token=1;
    if (pc==0x720) {
        if (!vector3_loaded) {vector3_fail("vector3-missing-load");return;}
        phase=EXPECT_HANDLER;
    }
}
static void vector3_memory(unsigned cpu,qemu_plugin_meminfo_t info,uint64_t ea,void *userdata)
{
    if (!vector3_running) return;
    if (phase==REFUSED) {vector3_off();return;}
    uint64_t site=(uint64_t)(uintptr_t)userdata;
    if (cpu || !vector3_token || vector3_loaded || (uint32_t)(site>>32)!=0x718u ||
        (uint32_t)site!=0x8021001cu || ea!=(uint64_t)vector3_sprg+0x1cu) {
        vector3_fail("vector3-memory-token");return;
    }
    /* Consume before reading the actual callback: duplicates cannot inherit it.
     * Never read registers or debug memory in this callback. */
    vector3_token=0;
    struct qemu_plugin_hwaddr *h=qemu_plugin_get_hwaddr(info,ea);
    if (!h || qemu_plugin_hwaddr_is_io(h) || qemu_plugin_mem_is_store(info) ||
        qemu_plugin_mem_size_shift(info)!=2 || !qemu_plugin_mem_is_big_endian(info) ||
        qemu_plugin_hwaddr_phys_addr(h)!=ea) {vector3_fail("vector3-memory-shape");return;}
    qemu_plugin_mem_value v=qemu_plugin_mem_get_value(info);
    if (v.type!=QEMU_PLUGIN_MEM_VALUE_U32 || !v.data.u32 || (v.data.u32&3u) ||
        v.data.u32>WP4_RAM_END-4u) {vector3_fail("vector3-target-range");return;}
    handler_pc=v.data.u32;vector_slot=(uint32_t)ea;vector3_loaded=1;
    record("vector-supplier-read",",\"callback\":\"memory-read\",\"callback_pc\":\"00000718\","
        "\"ea\":\"%08x\",\"pa\":\"%08x\",\"width\":4,\"big_endian\":true,"
        "\"sprg3\":\"%08x\",\"r1\":\"%08x\",\"lr\":\"%08x\","
        "\"value\":\"%08x\",\"producer\":\"actual-memory-read\"",
        vector_slot,vector_slot,vector3_sprg,vector3_r1,vector3_lr,handler_pc);
    if (phase==REFUSED) vector3_off();
}

/* This callback's datum belongs to the same translated TB as the parent
 * boundary callback. haddr is an opaque translation-time proxy, not a guest PA;
 * retain presence only, never dereference or infer map stability from it. */
static void vector3_proxy_cb(unsigned cpu,void *userdata)
{
    if (!vector3_proxy_pending) return;
    uint64_t token=(uint64_t)(uintptr_t)userdata;
    vector3_proxy_pending=0;
    if (cpu || phase!=HANDLER_ENTERED || (uint32_t)(token>>1)!=handler_pc || !(token&1u)) {
        refuse("vector3-target-proxy"); return;
    }
    record("vector-target-translation-proxy",",\"callback\":\"tb-exec-pre\","
        "\"callback_pc\":\"%08x\",\"non_null\":true,"
        "\"scope\":\"translation-time-opaque-not-pa\"",handler_pc);
    if (stop_mode==STOP_OUTSIDE && phase!=REFUSED) {
        phase=BOUNDED_DONE; reason="bounded-outside-observed"; active(0);
    }
}
