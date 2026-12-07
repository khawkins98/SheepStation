/* A rejected lane stays rejected. This independent, one-use scoreboard only
 * preserves missing vector-time facts; none of these rows qualify a handler.
 * In particular, do not replace the parent's System-table guard with guessed
 * SPRG3 arithmetic. A serving load needs independently reviewed live custody;
 * even an observed load does not qualify the handler or its return.
 */
#define VECTOR_DIAG_INSNS 32u
#define VECTOR_DIAG_MEMS 64u
#define VECTOR_DIAG_ROWS 256u
#define VECTOR_DIAG_BYTES 131072u
#define VECTOR_DIAG_REGS (R_COUNT + 1u)
static struct qemu_plugin_scoreboard *vector_diag_score;
static qemu_plugin_u64 vector_diag_word;
static struct qemu_plugin_register *vector_diag_handle[VECTOR_DIAG_REGS];
static unsigned vector_diag_matches[VECTOR_DIAG_REGS];
static GByteArray *vector_diag_bytes;
static unsigned vector_diag_rows, vector_diag_size, vector_diag_insns, vector_diag_mems;
static int vector_diag_attempted, vector_diag_running, vector_diag_token_valid;
static uint64_t vector_diag_token_site;
static uint32_t vector_diag_token_bank[VECTOR_DIAG_REGS];

static const char *vector_diag_name(unsigned r)
{ return r == R_COUNT ? "r0" : reg_name[r]; }
static const char *vector_diag_feature(unsigned r)
{ return r >= R_SRR0 && r < R_COUNT ? "org.qemu.power.spr" : "org.gnu.gdb.power.core"; }
static void vector_diag_bind(GArray *registers)
{
    for (guint i = 0; i < registers->len; ++i) {
        qemu_plugin_reg_descriptor *d = &g_array_index(registers, qemu_plugin_reg_descriptor, i);
        for (unsigned r = 0; r < VECTOR_DIAG_REGS; ++r)
            if (d->name && d->feature && !strcmp(d->name, vector_diag_name(r)) &&
                !strcmp(d->feature, vector_diag_feature(r))) {
                ++vector_diag_matches[r]; vector_diag_handle[r] = d->handle;
            }
    }
}
/* Handle zero is valid (actual QEMU r0). Count the exact(name,feature) matches
 * separately: neither a non-NULL pointer nor first/last name is authority. */
static int vector_diag_snapshot(uint32_t *v, int *lengths, unsigned *available)
{
    *available = 0;
    for (unsigned r = 0; r < VECTOR_DIAG_REGS; ++r) {
        lengths[r] = -1;
        if (vector_diag_matches[r] != 1u) continue;
        g_byte_array_set_size(vector_diag_bytes, 0);
        int ok = qemu_plugin_read_register(vector_diag_handle[r], vector_diag_bytes);
        lengths[r] = (int)vector_diag_bytes->len;
        if (!ok || lengths[r] != 4) continue;
        v[r] = be32(vector_diag_bytes->data); *available |= 1u << r;
    }
    return *available == (1u << VECTOR_DIAG_REGS) - 1u;
}
static void vector_diag_bank_fields(char *dest, size_t size, const uint32_t *v,
                                    const int *lengths, unsigned available)
{
    GString *s = g_string_new(NULL);
    g_string_append_printf(s,",\"available_mask\":%u,\"bank\":{", available);
    for (unsigned r = 0; r < VECTOR_DIAG_REGS; ++r) {
        g_string_append_printf(s,"%s\"%s\":",r?",":"",vector_diag_name(r));
        if (available & (1u << r)) g_string_append_printf(s,"\"%08x\"",v[r]);
        else g_string_append(s,"null");
    }
    g_string_append(s,"},\"lengths\":[");
    for (unsigned r=0;r<VECTOR_DIAG_REGS;++r)g_string_append_printf(s,"%s%d",r?",":"",lengths[r]);
    g_string_append(s,"],\"binding_counts\":[");
    for (unsigned r=0;r<VECTOR_DIAG_REGS;++r)g_string_append_printf(s,"%s%u",r?",":"",vector_diag_matches[r]);
    g_string_append_c(s,']');
    snprintf(dest,size,"%s",s->str);g_string_free(s,TRUE);
}
static void vector_diag_close(const char *status, const char *why);
static int vector_diag_emit(int footer,const char *event,const char *format,...)
{
    char fields[2048],line[2560];va_list ap;
    va_start(ap,format);int n=vsnprintf(fields,sizeof fields,format,ap);va_end(ap);
    if(n<0 || (size_t)n>=sizeof fields){if(!footer)vector_diag_close("incomplete","format-cap");return 0;}
    int size=snprintf(line,sizeof line,
        "[WP4-PROGRAM-VECTOR-DIAG] {\"schema\":1,\"seq\":%u,\"run\":\"%s\","
        "\"nonce\":\"%s\",\"mode\":\"%s\",\"event\":\"%s\",\"cause_pc\":\"%08x\","
        "\"parent_status\":\"refused\",\"qualification\":\"none\"%s}\n",
        vector_diag_rows+1u,run_token,nonce,mode_name[mode],event,cause_pc,fields);
    /* Reserve one bounded footer before writing. outs has no acknowledgement:
     * transport completeness still needs retained-output/run authentication. */
    if(size<0 || (size_t)size>=sizeof line ||
       vector_diag_rows >= (footer?VECTOR_DIAG_ROWS:VECTOR_DIAG_ROWS-1u) ||
       vector_diag_size+(unsigned)size > VECTOR_DIAG_BYTES-(footer?0u:2560u)) {
        if(!footer)vector_diag_close("incomplete","output-cap");
        return 0;
    }
    ++vector_diag_rows;vector_diag_size+=(unsigned)size;qemu_plugin_outs(line);return 1;
}
static void vector_diag_close(const char *status,const char *why)
{
    if(!vector_diag_running)return;
    vector_diag_running=0;vector_diag_token_valid=0;
    qemu_plugin_u64_set(vector_diag_word,0,0);
    vector_diag_emit(1,"end",",\"status\":\"%s\",\"reason\":\"%s\","
        "\"instructions\":%u,\"memory_callbacks\":%u,\"prior_rows\":%u,\"prior_bytes\":%u",
        status,why,vector_diag_insns,vector_diag_mems,vector_diag_rows,vector_diag_size);
}
static void vector_diag_begin(unsigned cpu,uint32_t pc,uint32_t word,uint32_t raw_nip,
                              uint32_t msr,uint32_t srr0,uint32_t srr1,uint32_t base,uint32_t table)
{
    if(vector_diag_attempted)return;
    vector_diag_attempted=vector_diag_running=1;vector_diag_token_valid=0;
    qemu_plugin_u64_set(vector_diag_word,0,1);
    uint32_t v[VECTOR_DIAG_REGS]={0};int lengths[VECTOR_DIAG_REGS];unsigned available;
    int complete=vector_diag_snapshot(v,lengths,&available);char fields[1400];
    vector_diag_bank_fields(fields,sizeof fields,v,lengths,available);
    vector_diag_emit(0,"refusal-bank",",\"callback\":\"tb-exec-pre\",\"callback_pc\":\"%08x\","
        "\"word\":\"%08x\",\"raw_nip\":\"%08x\",\"cpu\":%u,"
        "\"kdp\":\"%08x\",\"sprg3\":\"%08x\",\"msr\":\"%08x\","
        "\"srr0\":\"%08x\",\"srr1\":\"%08x\",\"kdp_nonzero\":%s,"
        "\"kdp_aligned\":%s,\"kdp_in_range\":%s,\"system_table_match\":%s%s",
        pc,word,raw_nip,cpu,base,table,msr,srr0,srr1,base?"true":"false",
        !(base&3u)?"true":"false",base<=WP4_RAM_END-0x380u?"true":"false",
        table==base+0x360u?"true":"false",fields);
    if(!complete){vector_diag_close("refused","diagnostic-register-state");return;}
    if(cpu || v[R_PC]!=raw_nip || v[R_MSR]!=msr || v[R_SRR0]!=srr0 || v[R_SRR1]!=srr1 ||
       v[R_SPRG0]!=base || v[R_SPRG3]!=table)vector_diag_close("refused","refusal-bank-disagreement");
}
static void vector_diag_tb(unsigned cpu,void *userdata)
{
    if(!vector_diag_running)return;
    vector_diag_token_valid=0;
    if(cpu){vector_diag_close("refused","extra-vcpu");return;}
    uint64_t site=(uint64_t)(uintptr_t)userdata;uint32_t pc=(uint32_t)(site>>32);
    if(pc>=0x700u && pc<0x800u)return;
    uint32_t v[VECTOR_DIAG_REGS]={0};int lengths[VECTOR_DIAG_REGS];unsigned available;
    int complete=vector_diag_snapshot(v,lengths,&available);char fields[1400];
    vector_diag_bank_fields(fields,sizeof fields,v,lengths,available);
    vector_diag_emit(0,"first-outside-tb",",\"callback\":\"tb-exec-pre\","
        "\"callback_pc\":\"%08x\",\"word\":\"%08x\"%s",pc,(uint32_t)site,fields);
    vector_diag_close(complete?"incomplete":"refused",complete?"first-outside-tb":"diagnostic-register-state");
}
static void vector_diag_insn(unsigned cpu,void *userdata)
{
    if(!vector_diag_running)return;
    vector_diag_token_valid=0;
    if(cpu){vector_diag_close("refused","extra-vcpu");return;}
    uint64_t site=(uint64_t)(uintptr_t)userdata;uint32_t pc=(uint32_t)(site>>32);
    if(pc<0x700u || pc>=0x800u){vector_diag_close("refused","instruction-outside-vector");return;}
    if(vector_diag_insns==VECTOR_DIAG_INSNS){vector_diag_close("incomplete","instruction-cap");return;}
    uint32_t v[VECTOR_DIAG_REGS]={0};int lengths[VECTOR_DIAG_REGS];unsigned available;
    int complete=vector_diag_snapshot(v,lengths,&available);char fields[1400];
    vector_diag_bank_fields(fields,sizeof fields,v,lengths,available);++vector_diag_insns;
    if(!vector_diag_emit(0,"instruction-pre",",\"callback_pc\":\"%08x\",\"word\":\"%08x\","
        "\"cpu\":%u,\"instruction_ordinal\":%u%s",pc,(uint32_t)site,cpu,vector_diag_insns,fields))return;
    if(!complete){vector_diag_close("refused","diagnostic-register-state");return;}
    vector_diag_token_site=site;memcpy(vector_diag_token_bank,v,sizeof v);vector_diag_token_valid=1;
}
static void vector_diag_memory(unsigned cpu,qemu_plugin_meminfo_t info,uint64_t ea,void *userdata)
{
    if(!vector_diag_running)return;
    if(cpu || !vector_diag_token_valid || vector_diag_token_site!=(uint64_t)(uintptr_t)userdata){
        vector_diag_close("refused","memory-pre-token");return;
    }
    if(vector_diag_mems==VECTOR_DIAG_MEMS){vector_diag_close("incomplete","memory-cap");return;}
    struct qemu_plugin_hwaddr *h=qemu_plugin_get_hwaddr(info,ea);
    int io=h && qemu_plugin_hwaddr_is_io(h),store=qemu_plugin_mem_is_store(info);
    qemu_plugin_mem_value value=qemu_plugin_mem_get_value(info);
    char scalar[16];
    if(value.type==QEMU_PLUGIN_MEM_VALUE_U32)snprintf(scalar,sizeof scalar,"%u",value.data.u32);
    else snprintf(scalar,sizeof scalar,"null");
    ++vector_diag_mems;
    vector_diag_emit(0,"memory",",\"callback_pc\":\"%08x\",\"word\":\"%08x\","
        "\"instruction_ordinal\":%u,\"access_ordinal\":%u,\"ea\":\"%016"PRIx64"\","
        "\"hardware_available\":%s,\"pa\":\"%016"PRIx64"\",\"io\":%s,"
        "\"size_shift\":%u,\"store\":%s,\"big_endian\":%s,\"value_type\":%u,"
        "\"value_u32\":%s,\"latched_r1\":\"%08x\",\"latched_sprg3\":\"%08x\","
        "\"latched_lr\":\"%08x\",\"latched_msr\":\"%08x\",\"source\":\"actual-memory-callback\"",
        (uint32_t)(vector_diag_token_site>>32),(uint32_t)vector_diag_token_site,
        vector_diag_insns,vector_diag_mems,ea,h?"true":"false",h?qemu_plugin_hwaddr_phys_addr(h):0,
        io?"true":"false",qemu_plugin_mem_size_shift(info),store?"true":"false",
        qemu_plugin_mem_is_big_endian(info)?"true":"false",value.type,
        scalar,
        vector_diag_token_bank[R_R1],vector_diag_token_bank[R_SPRG3],
        vector_diag_token_bank[R_LR],vector_diag_token_bank[R_MSR]);
    if(!h || io || store || qemu_plugin_mem_size_shift(info)!=2 || value.type!=QEMU_PLUGIN_MEM_VALUE_U32)
        vector_diag_close("refused","memory-shape");
}
