/* SPDX-License-Identifier: MIT
 * SYNTHETIC public-API backend for actual probe callbacks. Never launches QEMU.
 * The tiny guest model supplies independent ordinary integer/SPR semantics;
 * synthetic alias layouts are controls, not facts about an installed QEMU.
 */
#include <qemu-plugin.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
struct Callback {qemu_plugin_vcpu_udata_cb_t fn;enum qemu_plugin_cb_flags flags;void *data;};
struct qemu_plugin_insn {uint32_t pc,word;struct Callback cb[3];unsigned count;qemu_plugin_vcpu_mem_cb_t mem;void *memdata;enum qemu_plugin_cb_flags memflags;};
struct qemu_plugin_tb {struct qemu_plugin_insn insn;};
#include "probe.c"
static uint32_t gpr[32],sys[12],shadow[3],ramwords[2],access_value;static uint64_t access_address;
static int access_store;static enum qemu_plugin_cb_flags context_flags;static const char *mode;
static qemu_plugin_vcpu_simple_cb_t init_cb;static qemu_plugin_vcpu_tb_trans_cb_t trans_cb;static qemu_plugin_udata_cb_t end_cb;
static void *end_data;static unsigned forbidden_reads;
static const char *const regnames[]={"pc","msr","lr","ctr","cr","xer","srr0","srr1","sprg0","sprg1","sprg2","sprg3"};
static void add(GArray *a,unsigned logical,const char *name,const char *feature)
{qemu_plugin_reg_descriptor d={(struct qemu_plugin_register*)(uintptr_t)logical,name,feature,false};g_array_append_val(a,d);}
GArray *qemu_plugin_get_registers(void)
{
 GArray *a=g_array_new(FALSE,FALSE,sizeof(qemu_plugin_reg_descriptor));
 static char gnames[32][8];
 if(!strcmp(mode,"reverse"))for(unsigned i=0;i<3;i++)add(a,44+i,alias_names[i],"org.qemu.power.spr");
 for(unsigned i=0;i<32;i++){snprintf(gnames[i],8,"r%u",i);add(a,i,gnames[i],"org.gnu.gdb.power.core");}
 for(unsigned i=0;i<12;i++){if(!strcmp(mode,"absent") && (i==2 || i==3 || i==5))continue;add(a,32+i,regnames[i],i<6?"org.gnu.gdb.power.core":"org.qemu.power.spr");}
 if(strcmp(mode,"reverse") && strcmp(mode,"absent"))for(unsigned i=0;i<3;i++)add(a,44+i,alias_names[i],"org.qemu.power.spr");
 add(a,47,"dec","org.qemu.power.spr");add(a,48,"tbl","org.qemu.power.spr");return a;
}
bool qemu_plugin_read_register(struct qemu_plugin_register *h,GByteArray *b)
{
 assert(context_flags==QEMU_PLUGIN_CB_R_REGS);unsigned logical=(unsigned)(uintptr_t)h;
 if(logical>=47){forbidden_reads++;abort();}
 uint32_t value=logical<32?gpr[logical]:logical<44?sys[logical-32]:shadow[logical-44];
 if(!strcmp(mode,"multiple") && logical>=44)value=sys[(unsigned[]){2,3,5}[logical-44]];
 if(!strcmp(mode,"none") && (logical==34 || logical==35 || logical==37))value=0;
 unsigned width=!strcmp(mode,"long") && logical==34?8:4;
 for(unsigned i=0;i<width;i++){uint8_t v=i<4?(uint8_t)(value>>(24-8*i)):0;g_byte_array_append(b,&v,1);}return !(!strcmp(mode,"false-read") && logical==34);
}
enum qemu_plugin_hwaddr_operation_result qemu_plugin_read_memory_hwaddr(uint64_t addr,GByteArray *b,size_t len)
{assert(addr==0x10000 && len==8);for(unsigned i=0;i<8;i++){uint8_t v=(uint8_t)(ramwords[i/4]>>(24-8*(i%4)));g_byte_array_append(b,&v,1);}return QEMU_PLUGIN_HWADDR_OPERATION_OK;}
struct qemu_plugin_hwaddr *qemu_plugin_get_hwaddr(qemu_plugin_meminfo_t info,uint64_t addr){(void)info;assert(addr==access_address);return (struct qemu_plugin_hwaddr*)(uintptr_t)1;}
bool qemu_plugin_hwaddr_is_io(const struct qemu_plugin_hwaddr *h){(void)h;return false;}
uint64_t qemu_plugin_hwaddr_phys_addr(const struct qemu_plugin_hwaddr *h){(void)h;return access_address;}
const char *qemu_plugin_hwaddr_device_name(const struct qemu_plugin_hwaddr *h){(void)h;return "synthetic-owned-ram";}
qemu_plugin_mem_value qemu_plugin_mem_get_value(qemu_plugin_meminfo_t info){(void)info;qemu_plugin_mem_value v={.type=QEMU_PLUGIN_MEM_VALUE_U32};v.data.u32=access_value;return v;}
unsigned int qemu_plugin_mem_size_shift(qemu_plugin_meminfo_t info){(void)info;return 2;}
bool qemu_plugin_mem_is_store(qemu_plugin_meminfo_t info){(void)info;return access_store;}
bool qemu_plugin_mem_is_big_endian(qemu_plugin_meminfo_t info){(void)info;return true;}
size_t qemu_plugin_tb_n_insns(const struct qemu_plugin_tb *tb){(void)tb;return 1;}
struct qemu_plugin_insn *qemu_plugin_tb_get_insn(const struct qemu_plugin_tb *tb,size_t index){assert(index==0);return (struct qemu_plugin_insn*)&tb->insn;}
uint64_t qemu_plugin_insn_vaddr(const struct qemu_plugin_insn *in){return in->pc;}
size_t qemu_plugin_insn_data(const struct qemu_plugin_insn *in,void *dest,size_t n){assert(n==4);for(unsigned i=0;i<4;i++)((uint8_t*)dest)[i]=(uint8_t)(in->word>>(24-8*i));return 4;}
void qemu_plugin_register_vcpu_insn_exec_cb(struct qemu_plugin_insn *in,qemu_plugin_vcpu_udata_cb_t cb,enum qemu_plugin_cb_flags flags,void *data)
{assert(in->count<3);in->cb[in->count++]=(struct Callback){cb,flags,data};}
void qemu_plugin_register_vcpu_mem_cb(struct qemu_plugin_insn *in,qemu_plugin_vcpu_mem_cb_t cb,enum qemu_plugin_cb_flags flags,enum qemu_plugin_mem_rw rw,void *data)
{assert(flags==QEMU_PLUGIN_CB_NO_REGS && rw==QEMU_PLUGIN_MEM_RW);in->mem=cb;in->memdata=data;in->memflags=flags;}
void qemu_plugin_register_vcpu_init_cb(qemu_plugin_id_t id,qemu_plugin_vcpu_simple_cb_t cb){(void)id;init_cb=cb;}
void qemu_plugin_register_vcpu_tb_trans_cb(qemu_plugin_id_t id,qemu_plugin_vcpu_tb_trans_cb_t cb){(void)id;trans_cb=cb;}
void qemu_plugin_register_vcpu_discon_cb(qemu_plugin_id_t id,enum qemu_plugin_discon_type t,qemu_plugin_vcpu_discon_cb_t cb){(void)id;(void)t;(void)cb;}
void qemu_plugin_register_atexit_cb(qemu_plugin_id_t id,qemu_plugin_udata_cb_t cb,void *d){(void)id;end_cb=cb;end_data=d;}
static uint32_t spr_read(unsigned n)
{switch(n){case 1:return sys[5];case 8:return sys[2];case 9:return sys[3];case 26:return sys[6];case 27:return sys[7];default:assert(n>=272 && n<=275);return sys[8+n-272];}}
static void spr_write(unsigned n,uint32_t value)
{switch(n){case 1:sys[5]=value;return;case 8:sys[2]=value;return;case 9:sys[3]=value;return;case 26:sys[6]=value;return;case 27:sys[7]=value;return;default:assert(n>=272 && n<=275);sys[8+n-272]=value;}}
int main(int argc,char **argv)
{
 assert(argc==4);mode=argv[1];FILE *f=fopen(argv[2],"rb");assert(f);uint8_t *rom=g_malloc(1048576);assert(fread(rom,1,1048576,f)==1048576);fclose(f);
 char output[4096];snprintf(output,sizeof output,"result=%s",argv[3]);char *options[]={output,"run=11111111111111111111111111111111"};qemu_info_t info={.target_name="ppc",.system_emulation=true,.system={.smp_vcpus=1,.max_vcpus=1}};assert(qemu_plugin_install(1,&info,2,options)==0);init_cb(1,0);
 if(!strcmp(mode,"translation-cap")){
  struct qemu_plugin_tb tb={.insn={.pc=0xfff00180,.word=0x60000000}};
  terminal=1;trans_cb(1,&tb);assert(translations==0 && !tb.insn.count);terminal=0;
  for(unsigned i=0;i<MAX_TRANSLATIONS;i++){tb.insn.count=0;trans_cb(1,&tb);assert(tb.insn.count==3);}
  tb.insn.count=0;trans_cb(1,&tb);assert(closed && translations==MAX_TRANSLATIONS && !tb.insn.count);
  tb.insn.count=0;trans_cb(1,&tb);assert(translations==MAX_TRANSLATIONS && !tb.insn.count);
  end_cb(1,end_data);return 0;
 }
 if(!strcmp(mode,"omit-alias"))alias_count[0]--;
 if(!strcmp(mode,"feature")){unsigned index=aliases[0][0];g_free(descriptors[index].feature);descriptors[index].feature=g_strdup("wrong-feature");}
 sys[0]=0xfff00100;sys[1]=0x40;uint32_t pc=0xfff00100;
 for(unsigned steps=0;steps<100;steps++){
  uint8_t *p=rom+(pc-0xfff00000);uint32_t w=(uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];struct qemu_plugin_tb tb={.insn={.pc=pc,.word=w}};trans_cb(1,&tb);
  for(unsigned i=0;i<tb.insn.count;i++){context_flags=tb.insn.cb[i].flags;if(!strcmp(mode,"omit-pre") && pc==0xfff001c0 && i==1)continue;tb.insn.cb[i].fn(0,tb.insn.cb[i].data);}if(terminal)break;
  uint32_t next=pc+4;unsigned op=w>>26,rt=(w>>21)&31,ra=(w>>16)&31;int32_t imm=(int16_t)(w&0xffff);
  if(op==14)gpr[rt]=(ra?gpr[ra]:0)+(uint32_t)imm;
  else if(op==15)gpr[rt]=(ra?gpr[ra]:0)+((uint32_t)imm<<16);
  else if(op==24)gpr[ra]=gpr[rt]|(w&0xffff);
  else if(op==18){int32_t displacement=(int32_t)(w&0x03fffffc);if(displacement&0x02000000)displacement|=(int32_t)0xfc000000;next=pc+(uint32_t)displacement;sys[0]=next;}
  else if(op==32 || op==36){access_address=gpr[ra]+(uint32_t)imm;assert(access_address==0x10000 || access_address==0x10004);access_store=op==36;unsigned ix=(unsigned)(access_address-0x10000)/4;if(access_store)ramwords[ix]=gpr[rt];else gpr[rt]=ramwords[ix];access_value=access_store?gpr[rt]:ramwords[ix];assert(tb.insn.mem);context_flags=tb.insn.memflags;tb.insn.mem(0,0,access_address,tb.insn.memdata);}
  else if(w==0x7d2000a6)gpr[9]=sys[1];
  else if(w==0x4c000064){next=sys[6];sys[1]=sys[7];sys[0]=next;}
  else if(op==31 && ((w>>1)&1023)==144)sys[4]=gpr[rt];
  else if(op==31 && (((w>>1)&1023)==339 || ((w>>1)&1023)==467)){
   unsigned n=((w>>16)&31)|(((w>>11)&31)<<5);if(((w>>1)&1023)==467)spr_write(n,gpr[rt]);else{gpr[rt]=spr_read(n);if(!strcmp(mode,"wrong-readback") && n==8)gpr[rt]^=1;}
  }else abort();pc=next;
 }
 assert(terminal && !forbidden_reads);end_cb(1,end_data);return 0;
}
