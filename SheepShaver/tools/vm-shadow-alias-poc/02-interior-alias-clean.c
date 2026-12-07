/* PoC v2: the PRODUCTION-correct decomposition.
 * Alias only the 16 KiB-aligned INTERIOR (round ea UP, ea+size DOWN); software-
 * route only the head fringe [ea, roundup(ea)) and tail fringe. Prove:
 *   (1) interior EA reads/writes alias to PA with ZERO collateral, and
 *   (2) the head-fringe guest bytes below the interior KEEP their own identity
 *       (not clobbered) — i.e. no other-guest-memory corruption.
 */
#include <stdio.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/mman.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>

#define REGION 0x04000000u
#define EA     0x00375000u
#define PA     0x00379000u
#define SIZE   0x00100000u
#define HOSTPG 0x4000u
static uint32_t tag(uint32_t o){ return 0xC0DE0000u | (o>>12); }

int main(void){
    uint8_t *b = mmap(NULL, REGION, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANON,-1,0);
    if (b==MAP_FAILED){ perror("mmap"); return 1; }
    for (uint32_t o=0;o<REGION;o+=0x1000u) *(uint32_t*)(b+o)=tag(o);

    uint32_t ea_in = (EA + HOSTPG-1) & ~(HOSTPG-1);          /* 0x378000 round UP */
    uint32_t ea_end= (EA + SIZE) & ~(HOSTPG-1);             /* 0x474000 round DOWN */
    uint32_t in_sz = ea_end - ea_in;                         /* interior size */
    uint32_t pa_in = ea_in + (PA-EA);                        /* 0x37c000 */
    uint32_t head  = ea_in - EA;                             /* 0x3000 head fringe */
    uint32_t tail  = (EA+SIZE) - ea_end;                     /* 0x1000 tail fringe */
    printf("interior EA[0x%x,0x%x) sz=0x%x -> PA base 0x%x  (16K-aligned: %s)\n",
           ea_in, ea_end, in_sz, pa_in, ((ea_in|pa_in|in_sz)&(HOSTPG-1))?"NO":"YES");
    printf("head fringe=0x%x  tail fringe=0x%x  (software) -> %.2f%% of region software\n",
           head, tail, 100.0*(head+tail)/(double)SIZE);

    memory_object_size_t sz=in_sz; mem_entry_name_port_t ent=MACH_PORT_NULL;
    kern_return_t kr=mach_make_memory_entry_64(mach_task_self(),&sz,
        (mach_vm_address_t)(uintptr_t)(b+pa_in),VM_PROT_READ|VM_PROT_WRITE,&ent,MACH_PORT_NULL);
    if (kr){ printf("make_entry kr=%d %s\n",kr,mach_error_string(kr)); return 2; }
    mach_vm_address_t dst=(mach_vm_address_t)(uintptr_t)(b+ea_in);
    kr=mach_vm_map(mach_task_self(),&dst,in_sz,0,VM_FLAGS_OVERWRITE,ent,0,FALSE,
        VM_PROT_READ|VM_PROT_WRITE,VM_PROT_READ|VM_PROT_WRITE,VM_INHERIT_NONE);
    if (kr){ printf("vm_map kr=%d %s\n",kr,mach_error_string(kr)); return 3; }

    int ok=1;
    /* (1) interior aliases correctly, no collateral */
    uint32_t g=*(uint32_t*)(b+ea_in), w=tag(pa_in);
    printf("INTERIOR head @0x%x: got=0x%08x want=0x%08x %s\n",ea_in,g,w,g==w?"OK":(ok=0,"FAIL"));
    uint32_t g2=*(uint32_t*)(b+ea_end-0x1000u), w2=tag(pa_in+in_sz-0x1000u);
    printf("INTERIOR last @0x%x: got=0x%08x want=0x%08x %s\n",ea_end-0x1000u,g2,w2,g2==w2?"OK":(ok=0,"FAIL"));
    *(uint32_t*)(b+ea_in)=0xFEEDBEEFu;
    printf("INTERIOR write readback=0x%08x %s\n",*(uint32_t*)(b+ea_in),*(uint32_t*)(b+ea_in)==0xFEEDBEEFu?"OK":(ok=0,"FAIL"));
    /* (2) head-fringe guest bytes BELOW interior keep their own identity */
    uint32_t hf=*(uint32_t*)(b+EA), hfo=tag(EA);
    printf("HEAD-FRINGE @0x%x kept identity: got=0x%08x orig=0x%08x %s\n",EA,hf,hfo,hf==hfo?"OK (uncorrupted)":(ok=0,"FAIL"));
    /* (3) guest memory BELOW ea (0x374000, other data) untouched */
    uint32_t bl=*(uint32_t*)(b+0x374000u), blo=tag(0x374000u);
    printf("BELOW-EA @0x374000 untouched: got=0x%08x orig=0x%08x %s\n",bl,blo,bl==blo?"OK (uncorrupted)":(ok=0,"FAIL"));

    printf("\nVERDICT: interior hardware-alias %s; only 0x%x bytes (%.2f%%) need software fringe handling.\n",
           ok?"CLEAN (zero collateral)":"FAILED", head+tail, 100.0*(head+tail)/(double)SIZE);
    return ok?0:9;
}
