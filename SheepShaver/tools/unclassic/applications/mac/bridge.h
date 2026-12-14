#ifndef UNCLASSIC_APPLICATIONS_BRIDGE_H
#define UNCLASSIC_APPLICATIONS_BRIDGE_H
#include "../../../guest-tools-launcher/guest_tools_common.h"

/* Guest Tools Settings ABI. The stub saves D2/D3, pushes the Pascal
 * message and copies D0..D3 into caller memory on the guest side. */
static UInt16 stub[] = {
    0x2f02,         /* move.l d2,-(sp) */
    0x2f03,         /* move.l d3,-(sp) */
    0x2f2f, 0x000c, /* move.l 12(sp),-(sp)  -> pstr */
    0x42a7,         /* clr.l  -(sp)         -> dummy return slot */
    0x7000,         /* moveq  #0,d0 */
    0x7200,         /* moveq  #0,d1 */
    0x7400,         /* moveq  #0,d2 */
    0x7600,         /* moveq  #0,d3 */
    0xfe67,         /* M68K_EMUL_OP_DEBUG_STR */
    0x508f,         /* addq.l #8,sp */
    0x226f, 0x0010, /* movea.l 16(sp),a1    -> out_regs */
    0x22c0,         /* move.l d0,(a1)+ */
    0x22c1,         /* move.l d1,(a1)+ */
    0x22c2,         /* move.l d2,(a1)+ */
    0x22c3,         /* move.l d3,(a1)+ */
    0x261f,         /* move.l (sp)+,d3 */
    0x241f,         /* move.l (sp)+,d2 */
    0x4e75          /* rts */
};

_Static_assert(TARGET_CPU_PPC && sizeof(UInt32) == 4, "PPC32 CFM only");


#include <Processes.h>
extern pascal OSErr GetFrontProcess(ProcessSerialNumber *);
enum {suspendResumeMessage=1,resumeFlag=1};
#ifdef UNCLASSIC_MANAGED
static char managedSlot;
#define SLOT managedSlot
#elif defined(UNCLASSIC_WEB)
#define SLOT 'W'
#else
#define SLOT 'C'
#endif
static UInt32 generation, grant;
static int transact(UInt32 regs[4], char op, const char *line, size_t count) {
    if (!gt_host_present() || count > 31) return -1;
    Str255 msg;
    msg[0]=22+count;
    memcpy(msg+1,"[UNCLASSIC2]",12);
    msg[13]=SLOT;
    msg[14]=op;
    memcpy(msg+15,&generation,4);
    memcpy(msg+19,&grant,4);
    if(count) memcpy(msg+23,line,count);
    memset(regs,0,sizeof(UInt32)*4);
    CallUniversalProc((UniversalProcPtr)(void *)stub,0x3f1,msg,regs);
    if((regs[0]&0xffffff00u)!=0x55430000u)return -1;
    return regs[0]&255;
}
static int terminalSession(char op) {
    UInt32 regs[4];
    int result=transact(regs,op,NULL,0);
    if(result!=0)return 0;
    if(op=='T')generation=regs[1];
    if(op=='A')grant=regs[1];
    if(op=='D')grant=0;
    return 1;
}
static int transfer(UInt32 regs[4],const char *out,size_t count) {
    int n=transact(regs,out?'W':'R',out,count);
    if(n<0 || (out ? (n && (size_t)n!=count) : n>12))return -1;
    return n;
}
#endif
