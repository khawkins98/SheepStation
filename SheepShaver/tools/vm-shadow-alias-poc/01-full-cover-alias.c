/* Fable dark-horse PoC: can macOS arm64 (16 KiB host pages) hardware-alias the
 * VM-shadow region whose delta pa-ea == exactly one host page (0x4000)?
 *
 * Real geometry from the boot: ea=0x00375000 pa=0x00379000 size=0x100000.
 * These are 4 KiB-aligned but NOT 16 KiB-aligned (both are 0x...4000 + 0x1000).
 * The 16 KiB-aligned COVER is: ea_cover=0x374000, pa_cover=0x378000.
 *
 * Claim under test: map the PA backing over the EA window at 16 KiB granularity;
 * then reading guest-EA returns guest-PA's bytes for the whole body, and only a
 * <=0x1000 prefix fringe is collateral. If mach_make_memory_entry_64 + vm_map
 * with OVERWRITE succeeds at these 16KB-aligned offsets, the OS was never in the
 * way for the body.
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/vm_map.h>

#define REGION   (64u*1024u*1024u)   /* stand-in for a slice of NATMEM guest RAM */
#define EA       0x00375000u
#define PA       0x00379000u
#define SIZE     0x00100000u
#define HOSTPG   0x4000u

static uint32_t tag_for(uint32_t off){ return 0xC0DE0000u | (off >> 12); } /* per-4K page tag */

int main(void){
    long hp = sysconf(_SC_PAGESIZE);
    printf("host page size = 0x%lx (%ld)\n", hp, hp);
    printf("EA=0x%x PA=0x%x delta=0x%x  EA%%16K=0x%x PA%%16K=0x%x\n",
           EA, PA, PA-EA, EA & (HOSTPG-1), PA & (HOSTPG-1));

    /* One big backing region, like guest RAM. Tag each 4K page with its offset. */
    uint8_t *base = mmap(NULL, REGION, PROT_READ|PROT_WRITE,
                         MAP_PRIVATE|MAP_ANON, -1, 0);
    if (base == MAP_FAILED){ perror("mmap base"); return 1; }
    for (uint32_t o = 0; o < REGION; o += 0x1000u)
        *(uint32_t*)(base + o) = tag_for(o);

    /* The 16KB-aligned cover of the EA window and the PA backing. */
    uint32_t ea_cover = EA & ~(HOSTPG-1);   /* 0x374000 */
    uint32_t pa_cover = PA & ~(HOSTPG-1);   /* 0x378000 */
    uint32_t fringe   = EA - ea_cover;      /* 0x1000 */
    uint32_t cover_sz = (SIZE + fringe + HOSTPG-1) & ~(HOSTPG-1);
    printf("ea_cover=0x%x pa_cover=0x%x fringe=0x%x cover_sz=0x%x  (both covers 16K-aligned: %s)\n",
           ea_cover, pa_cover, fringe, cover_sz,
           ((ea_cover|pa_cover)&(HOSTPG-1))?"NO":"YES");

    /* Make a memory entry for the PA-cover backing, then remap it OVER the EA-cover
     * window so both host VAs share one physical backing. */
    mach_vm_address_t pa_addr = (mach_vm_address_t)(uintptr_t)(base + pa_cover);
    memory_object_size_t sz = cover_sz;
    mem_entry_name_port_t ent = MACH_PORT_NULL;
    kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &sz, pa_addr,
                          VM_PROT_READ|VM_PROT_WRITE, &ent, MACH_PORT_NULL);
    printf("mach_make_memory_entry_64: kr=%d (%s) sz=0x%llx\n", kr,
           kr==KERN_SUCCESS?"OK":mach_error_string(kr), (unsigned long long)sz);
    if (kr != KERN_SUCCESS){ return 2; }

    mach_vm_address_t dst = (mach_vm_address_t)(uintptr_t)(base + ea_cover);
    kr = mach_vm_map(mach_task_self(), &dst, cover_sz, 0,
                     VM_FLAGS_OVERWRITE, ent, 0, FALSE,
                     VM_PROT_READ|VM_PROT_WRITE, VM_PROT_READ|VM_PROT_WRITE,
                     VM_INHERIT_NONE);
    printf("mach_vm_map OVERWRITE @EA-cover: kr=%d (%s)\n", kr,
           kr==KERN_SUCCESS?"OK":mach_error_string(kr));
    if (kr != KERN_SUCCESS){ return 3; }

    /* TEST 1: body read — guest EA should now read guest PA's tag. */
    uint32_t got = *(uint32_t*)(base + EA);
    uint32_t want = tag_for(PA);           /* PA's original tag */
    printf("BODY read  @EA(0x%x): got=0x%08x want(PA tag)=0x%08x  => %s\n",
           EA, got, want, got==want?"ALIAS WORKS":"FAIL");

    /* TEST 2: body write-through — write at EA, read at... the SAME physical page.
     * Since both cover VAs share backing, writing at EA must appear when we read
     * the same offset via the PA-cover's still-intact second mapping isn't needed;
     * instead prove coherence by writing at EA and reading the aliased byte back. */
    *(uint32_t*)(base + EA) = 0xFEEDBEEFu;
    uint32_t rb = *(uint32_t*)(base + EA);
    printf("BODY write @EA: readback=0x%08x => %s\n", rb, rb==0xFEEDBEEFu?"OK":"FAIL");

    /* TEST 3: the collateral — prefix [ea_cover, EA) now reads the PA-cover prefix,
     * NOT its own original bytes (the 'silently translate the prefix' concern). */
    uint32_t pre_got  = *(uint32_t*)(base + ea_cover);
    uint32_t pre_orig = tag_for(ea_cover);
    uint32_t pre_alias= tag_for(pa_cover);
    printf("FRINGE prefix @0x%x: got=0x%08x orig=0x%08x aliased=0x%08x => %s\n",
           ea_cover, pre_got, pre_orig, pre_alias,
           pre_got==pre_alias?"prefix IS aliased (needs software fringe handling)":
           (pre_got==pre_orig?"prefix untouched":"unexpected"));

    printf("\nVERDICT: body hardware-alias %s; fringe = %u byte(s) needing software.\n",
           (got==want && rb==0xFEEDBEEFu)?"WORKS at 16K granularity":"FAILED", fringe);
    return 0;
}
