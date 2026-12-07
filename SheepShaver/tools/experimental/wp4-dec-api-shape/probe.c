/* SPDX-License-Identifier: MIT
 * Passive API shape study, not a DEC or Mac OS witness. Register-PC is retained
 * raw; the translated instruction metadata supplies the boundary. Memory flags
 * grant no register authority: the actual pre callback owns the operand latch.
 */
#include <qemu-plugin.h>
#include <glib.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <inttypes.h>
#include <fcntl.h>
#include <unistd.h>
QEMU_PLUGIN_EXPORT int qemu_plugin_version=QEMU_PLUGIN_VERSION;
#define NR 44
static char names[NR][8];
static struct qemu_plugin_register *handles[NR];
static int bound[NR],fd=-1,closed,terminal,rd_returned;
static unsigned seq,ordinal,memcount,discons,rfi_pending,output_bytes;
#define MAX_DESC 256
#define MAX_ALIAS 8
#define MAX_TRANSLATIONS 4096
static unsigned translations;
typedef struct {struct qemu_plugin_register *handle;char *name,*feature;int readonly;} Descriptor;
static Descriptor descriptors[MAX_DESC];
static unsigned descriptor_count,alias_count[3],aliases[3][MAX_ALIAS];
static int selected[NR];
static const char *alias_names[]={"lr","ctr","xer"};
static uint32_t latch_pc,latch_r1,latch_r4;
static GByteArray *bytes;
static GChecksum *sum;
static char run[33];
typedef struct {uint32_t pc,word;} Insn;
static void emit(const char *kind,const char *fmt,...)
{
    char fields[24000],line[25000]; va_list ap;
    if(closed)return;
    if(seq>=512){closed=1;return;}
    va_start(ap,fmt); int a=vsnprintf(fields,sizeof fields,fmt,ap);va_end(ap);
    int n=snprintf(line,sizeof line,"{\"schema\":2,\"seq\":%u,\"run\":\"%s\",\"kind\":\"%s\"%s}\n",seq+1,run,kind,fields);
    if(a<0 || (size_t)a>=sizeof fields || n<0 || (size_t)n>=sizeof line || output_bytes+(unsigned)n>1048576u || write(fd,line,(size_t)n)!=n || fsync(fd)){closed=1;return;}
    seq++;output_bytes+=(unsigned)n;g_checksum_update(sum,(const guchar*)line,(gssize)n);
}
static int rd(unsigned r,uint32_t *value,int *length)
{
    *length=-1;rd_returned=0;g_byte_array_set_size(bytes,0);
    if(!bound[r])return 0;
    int ok=qemu_plugin_read_register(handles[r],bytes);rd_returned=ok;
    *length=(int)bytes->len;
    if(!ok || bytes->len!=4)return 0;
    *value=(uint32_t)bytes->data[0]<<24|(uint32_t)bytes->data[1]<<16|(uint32_t)bytes->data[2]<<8|bytes->data[3];return 1;
}
/* Descriptor identity is evidence, not a choice of the correct alias. All
 * matching LR/CTR/XER handles are read in R_REGS context; no arbitrary SPR is
 * touched merely because its descriptor appeared in the inventory. */
static void quoted(GString *s,const char *text)
{
    if(!text){g_string_append(s,"null");return;}
    g_string_append_c(s,'"');
    for(const unsigned char *p=(const unsigned char*)text;*p;p++){
        if(*p=='"' || *p=='\\')g_string_append_printf(s,"\\%c",*p);
        else if(*p<32 || *p>=127)g_string_append_printf(s,"\\u%04x",*p);
        else g_string_append_c(s,(char)*p);
    }
    g_string_append_c(s,'"');
}
static void raw_bytes(GString *s)
{
    g_string_append(s,",\"raw_be\":\"");
    for(unsigned i=0;i<bytes->len && i<16;i++)g_string_append_printf(s,"%02x",bytes->data[i]);
    g_string_append_printf(s,"\",\"raw_truncated\":%s",bytes->len>16?"true":"false");
}
static void alias_read(GString *s,unsigned index)
{
    Descriptor *d=&descriptors[index];g_byte_array_set_size(bytes,0);
    int returned=qemu_plugin_read_register(d->handle,bytes);int ok=returned && bytes->len==4;
    g_string_append_printf(s,"{\"descriptor\":%u,\"feature\":",index);quoted(s,d->feature);
    g_string_append_printf(s,",\"returned\":%s,\"ok\":%s,\"len\":%u,\"value\":",returned?"true":"false",ok?"true":"false",bytes->len);
    if(ok)g_string_append_printf(s,"\"%08x\"",(uint32_t)bytes->data[0]<<24|(uint32_t)bytes->data[1]<<16|(uint32_t)bytes->data[2]<<8|bytes->data[3]);else g_string_append(s,"null");
    raw_bytes(s);g_string_append_c(s,'}');
}
static void alias_bank(GString *s)
{
    g_string_append(s,",\"aliases\":{");
    for(unsigned group=0;group<3;group++){
        unsigned count=alias_count[group];
        g_string_append_printf(s,"%s\"%s\":{\"count\":%u,\"first\":",group?",":"",alias_names[group],count);
        if(count)alias_read(s,aliases[group][0]);else g_string_append(s,"null");
        g_string_append(s,",\"last\":");
        if(count)alias_read(s,aliases[group][count-1]);else g_string_append(s,"null");
        g_string_append(s,",\"all\":[");
        for(unsigned i=0;i<count;i++){if(i)g_string_append_c(s,',');alias_read(s,aliases[group][i]);}
        g_string_append(s,"]}");
    }
    g_string_append_c(s,'}');
}
static void bank(GString *s)
{
    g_string_append(s,",\"bank\":{");
    for(unsigned r=0;r<NR;r++){
        uint32_t v=0;int length;int ok=rd(r,&v,&length);
        g_string_append_printf(s,"%s\"%s\":{\"bound\":%s,\"ok\":%s,\"len\":%d,\"value\":",r?",":"",names[r],bound[r]?"true":"false",ok?"true":"false",length);
        if(ok)g_string_append_printf(s,"\"%08x\"",v);else g_string_append(s,"null");
        g_string_append_printf(s,",\"returned\":%s",rd_returned?"true":"false");raw_bytes(s);g_string_append_c(s,'}');
    }
    g_string_append_c(s,'}');
}
static void ram(GString *s)
{
    GByteArray *b=g_byte_array_new();
    int status=qemu_plugin_read_memory_hwaddr(0x10000,b,8);
    g_string_append_printf(s,",\"ram_status\":%d,\"ram_len\":%u,\"ram_bytes\":\"",status,b->len);
    for(unsigned i=0;i<b->len && i<8;i++)g_string_append_printf(s,"%02x",b->data[i]);
    g_string_append_c(s,'"');g_byte_array_unref(b);
}
static void order(unsigned cpu,void *data)
{
    uintptr_t v=(uintptr_t)data;
    if(terminal || closed)return;
    emit("order",",\"cpu\":%u,\"pc\":\"%08x\",\"slot\":%u,\"ordinal_before\":%u",cpu,(uint32_t)(v>>1),(unsigned)(v&1),ordinal);
}
static void pre(unsigned cpu,void *data)
{
    Insn *in=data;
    if(terminal || closed)return;
    if(cpu || ++ordinal>100){emit("refused",",\"reason\":\"cpu-or-work-cap\"");closed=1;return;}
    GString *s=g_string_new(NULL);
    g_string_append_printf(s,",\"cpu\":%u,\"ordinal\":%u,\"callback_pc\":\"%08x\",\"word\":\"%08x\",\"older_rfi_token\":%u",cpu,ordinal,in->pc,in->word,rfi_pending);
    bank(s);alias_bank(s);ram(s);emit("pre","%s",s->str);g_string_free(s,TRUE);
    /* Consume an older token before arming this instruction. Equal numerical
     * PCs do not identify an execution instance; ordinal provides that join. */
    if(rfi_pending){emit("rfi-next",",\"source_ordinal\":%u,\"next_ordinal\":%u,\"callback_pc\":\"%08x\"",rfi_pending,ordinal,in->pc);rfi_pending=0;}
    int len;uint32_t a=0,b=0;
    rd(1,&a,&len);rd(4,&b,&len);latch_pc=in->pc;latch_r1=a;latch_r4=b;
    if(in->word==0x4c000064)rfi_pending=ordinal;
    if(in->pc==0xfff00500){terminal=1;emit("first-park",",\"ordinal\":%u,\"mem_count\":%u,\"discontinuities\":%u",ordinal,memcount,discons);}
}
static void memory(unsigned cpu,qemu_plugin_meminfo_t info,uint64_t va,void *data)
{
    Insn *in=data;
    if(terminal || closed)return;
    struct qemu_plugin_hwaddr *hw=qemu_plugin_get_hwaddr(info,va);
    qemu_plugin_mem_value val=qemu_plugin_mem_get_value(info);
    GString *s=g_string_new(NULL);
    g_string_append_printf(s,",\"cpu\":%u,\"ordinal\":%u,\"pc\":\"%08x\",\"word\":\"%08x\",\"latch_pc\":\"%08x\",\"latch_r1\":\"%08x\",\"latch_r4\":\"%08x\",\"va\":\"%016"PRIx64"\",\"hw\":%s,\"pa\":\"%016"PRIx64"\",\"io\":%s,\"size_shift\":%u,\"store\":%s,\"big_endian\":%s,\"value_type\":%u,\"u32\":%u",cpu,ordinal,in->pc,in->word,latch_pc,latch_r1,latch_r4,va,hw?"true":"false",hw?qemu_plugin_hwaddr_phys_addr(hw):0,hw&&qemu_plugin_hwaddr_is_io(hw)?"true":"false",qemu_plugin_mem_size_shift(info),qemu_plugin_mem_is_store(info)?"true":"false",qemu_plugin_mem_is_big_endian(info)?"true":"false",val.type,val.type==QEMU_PLUGIN_MEM_VALUE_U32?val.data.u32:0);
    const char *dev=hw?qemu_plugin_hwaddr_device_name(hw):NULL;
    gchar *escaped=g_strescape(dev?dev:"",NULL);g_string_append_printf(s,",\"device\":\"%s\"",escaped);g_free(escaped);
    ram(s);emit("memory","%s",s->str);g_string_free(s,TRUE);memcount++;
}
static void translate(qemu_plugin_id_t id,struct qemu_plugin_tb *tb)
{
    (void)id;
    if (closed || terminal) return;
    for(size_t i=0;i<qemu_plugin_tb_n_insns(tb);i++){
        if (closed || terminal) return;
        struct qemu_plugin_insn *in=qemu_plugin_tb_get_insn(tb,i);uint64_t pc=qemu_plugin_insn_vaddr(in);
        if(pc<0xfff00180 || pc>0xfff00500)continue;
        uint8_t raw[4];if(qemu_plugin_insn_data(in,raw,4)!=4)continue;
        // QEMU owns callbacks until exit; bound their userdata even when a
        // malformed fixture repeatedly retranslates the same instruction.
        if (translations == MAX_TRANSLATIONS) {
            emit("refused",",\"reason\":\"translation-cap\""); closed=1; return;
        }
        ++translations;
        Insn *v=g_new(Insn,1);v->pc=(uint32_t)pc;v->word=(uint32_t)raw[0]<<24|(uint32_t)raw[1]<<16|(uint32_t)raw[2]<<8|raw[3];
        qemu_plugin_register_vcpu_insn_exec_cb(in,order,QEMU_PLUGIN_CB_NO_REGS,(void*)(uintptr_t)(pc<<1));
        qemu_plugin_register_vcpu_insn_exec_cb(in,pre,QEMU_PLUGIN_CB_R_REGS,v);
        qemu_plugin_register_vcpu_insn_exec_cb(in,order,QEMU_PLUGIN_CB_NO_REGS,(void*)(uintptr_t)((pc<<1)|1));
        qemu_plugin_register_vcpu_mem_cb(in,memory,QEMU_PLUGIN_CB_NO_REGS,QEMU_PLUGIN_MEM_RW,v);
    }
}
static void init(qemu_plugin_id_t id,unsigned cpu)
{
    (void)id;
    if(cpu){emit("refused",",\"reason\":\"extra-vcpu\"");closed=1;return;}
    for(unsigned i=0;i<32;i++)snprintf(names[i],sizeof names[i],"r%u",i);
    const char *tail[]={"pc","msr","lr","ctr","cr","xer","srr0","srr1","sprg0","sprg1","sprg2","sprg3"};
    for(unsigned i=32;i<NR;i++)snprintf(names[i],sizeof names[i],"%s",tail[i-32]);
    for(unsigned r=0;r<NR;r++)selected[r]=-1;
    GArray *regs=qemu_plugin_get_registers();
    if(!regs || regs->len>MAX_DESC){emit("refused",",\"reason\":\"register-list-unavailable-or-cap\"");closed=1;return;}
    descriptor_count=regs->len;
    for(unsigned i=0;i<regs->len;i++){
        qemu_plugin_reg_descriptor *d=&g_array_index(regs,qemu_plugin_reg_descriptor,i);
        if(!d->name || strlen(d->name)>127 || (d->feature && strlen(d->feature)>127)){emit("refused",",\"reason\":\"descriptor-string-cap\"");closed=1;break;}
        descriptors[i]=(Descriptor){d->handle,g_strdup(d->name),g_strdup(d->feature),d->is_readonly};
        GString *s=g_string_new(NULL);
        g_string_append_printf(s,",\"ordinal\":%u,\"handle\":\"%016"PRIxPTR"\",\"readonly\":%s,\"name\":",i,(uintptr_t)d->handle,d->is_readonly?"true":"false");quoted(s,d->name);g_string_append(s,",\"feature\":");quoted(s,d->feature);emit("inventory","%s",s->str);g_string_free(s,TRUE);
        /* Keep baseline last-match selection visible as data, but never
         * call it authoritative: guest readback qualifies each alias later. */
        for(unsigned r=0;r<NR;r++)if(!strcmp(names[r],d->name)){handles[r]=d->handle;bound[r]=1;selected[r]=(int)i;}
        for(unsigned group=0;group<3;group++)if(!strcmp(alias_names[group],d->name)){
            if(alias_count[group]>=MAX_ALIAS){emit("refused",",\"reason\":\"alias-count-cap\"");closed=1;break;}
            aliases[group][alias_count[group]++]=i;
        }
    }
    g_array_free(regs,TRUE);
    for(unsigned r=0;r<NR;r++)emit("descriptor",",\"name\":\"%s\",\"bound\":%s,\"null_handle\":%s,\"selected_ordinal\":%d",names[r],bound[r]?"true":"false",handles[r]?"false":"true",selected[r]);
    emit("armed",",\"requested_registers\":%d,\"inventory_count\":%u",NR,descriptor_count);
}
static void discon(qemu_plugin_id_t id,unsigned cpu,enum qemu_plugin_discon_type type,uint64_t from,uint64_t to)
{
    (void)id;
    if(closed || terminal)return;
    emit("discontinuity",",\"cpu\":%u,\"type\":%u,\"from\":\"%016"PRIx64"\",\"to\":\"%016"PRIx64"\",\"invalidated_rfi_token\":%u",cpu,type,from,to,rfi_pending);rfi_pending=0;discons++;
}
static void end(qemu_plugin_id_t id,void *data)
{
    (void)id;(void)data;
    GChecksum *copy=g_checksum_copy(sum);
    char digest[65];snprintf(digest,sizeof digest,"%s",g_checksum_get_string(copy));g_checksum_free(copy);
    emit("end",",\"terminal\":%s,\"prior_rows\":%u,\"sha256_prior\":\"%s\",\"sink_closed\":%s",terminal?"true":"false",seq,digest,closed?"true":"false");
    if(fd>=0)close(fd);
}
QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,const qemu_info_t *info,int argc,char **argv)
{
    /* QEMU parses bare tokens as boolean key=on before install. Require
     * explicit key/value options: otherwise a valid path/run is changed before
     * this function sees it. Positional keys also reject unknown/duplicates. */
    if(argc!=2 || strncmp(argv[0],"result=",7) || !argv[0][7] || strncmp(argv[1],"run=",4) || strlen(argv[1]+4)!=32 || !info->system_emulation || strcmp(info->target_name,"ppc") || info->system.smp_vcpus!=1 || info->system.max_vcpus!=1 || sizeof(uintptr_t)<8)return -1;
    snprintf(run,sizeof run,"%s",argv[1]+4);
    for(unsigned i=0;i<32;i++)if(!g_ascii_isxdigit(run[i]))return -1;
    fd=open(argv[0]+7,O_CREAT|O_EXCL|O_WRONLY,0600);if(fd<0)return -1;
    sum=g_checksum_new(G_CHECKSUM_SHA256);bytes=g_byte_array_new();
    emit("installed",",\"api\":%d,\"scope\":\"asset-free-api-only\",\"guest_reset_notification\":\"not-exposed-by-public-header\"",QEMU_PLUGIN_VERSION);
    qemu_plugin_register_vcpu_init_cb(id,init);qemu_plugin_register_vcpu_tb_trans_cb(id,translate);
    qemu_plugin_register_vcpu_discon_cb(id,QEMU_PLUGIN_DISCON_ALL,discon);qemu_plugin_register_atexit_cb(id,end,NULL);return 0;
}
