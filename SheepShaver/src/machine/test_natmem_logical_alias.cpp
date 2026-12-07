/* Standalone host-VM proof for the Core99 sparse physical banks and the
 * explicitly experimental #1834 128 MiB alias candidate. */
#include <stdint.h>
#include <stdio.h>
#include "machine_profile.h"

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
#include <mach/mach.h>
#include <mach/mach_vm.h>

static bool allocate_views(const NewWorldPhysicalGeometry &geometry,
                           mach_vm_address_t *physical,
                           mach_vm_address_t *logical)
{
	*physical = 0;
	*logical = 0;
	if (mach_vm_allocate(mach_task_self(), physical, geometry.physical_size,
	                     VM_FLAGS_ANYWHERE) != KERN_SUCCESS)
		return false;
	if (mach_vm_allocate(mach_task_self(), logical, geometry.logical_size,
	                     VM_FLAGS_ANYWHERE) != KERN_SUCCESS) {
		mach_vm_deallocate(mach_task_self(), *physical, geometry.physical_size);
		*physical = 0;
		return false;
	}
	return true;
}

/* Model main_unix.cpp's all-or-nothing alias publication. The injected second
 * remap failure is a host-only negative control: it proves a partial bank map
 * is torn down before the caller could publish a logical base. */
static bool map_views(const NewWorldPhysicalGeometry &geometry,
                      mach_vm_address_t physical, mach_vm_address_t logical,
                      bool inject_second_remap_failure, bool *published)
{
	*published = false;
	for (uint32_t i = 0; i < geometry.bank_count; ++i) {
		const NewWorldPhysicalBank &bank = geometry.banks[i];
		mach_vm_address_t dst = logical + bank.logical_start;
		vm_prot_t cur = 0, max = 0;
		const mach_port_t source_task = inject_second_remap_failure && i == 1
			? MACH_PORT_NULL : mach_task_self();
		if (mach_vm_remap(mach_task_self(), &dst, bank.size, 0,
		                  VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
		                  source_task, physical + bank.physical_start,
		                  FALSE, &cur, &max, VM_INHERIT_NONE) != KERN_SUCCESS) {
			mach_vm_deallocate(mach_task_self(), logical, geometry.logical_size);
			return false;
		}
	}
	*published = true;
	return true;
}

static bool test_core99_geometry(void)
{
	const NewWorldPhysicalGeometry g = NewWorldPhysicalGeometryFor(0, 0x10000000u);
	mach_vm_address_t physical = 0, logical = 0;
	bool published = false;
	if (!g.valid || !allocate_views(g, &physical, &logical) ||
	    !map_views(g, physical, logical, false, &published) || !published)
		return false;
	volatile uint32_t *bank0_end = (volatile uint32_t *)(physical + 0x00effffcu);
	volatile uint32_t *hole = (volatile uint32_t *)(physical + 0x00f00000u);
	volatile uint32_t *bank1_begin = (volatile uint32_t *)(physical + 0x01000000u);
	volatile uint32_t *bank1_end = (volatile uint32_t *)(physical + 0x0fcffffcu);
	*(volatile uint32_t *)(logical + 0x00effffcu) = 0x11510001u;
	*(volatile uint32_t *)(logical + 0x00f00000u) = 0x11510002u;
	*(volatile uint32_t *)(logical + 0x0fbffffcu) = 0x11510003u;
	const bool pass = *bank0_end == 0x11510001u && *hole == 0u &&
		*bank1_begin == 0x11510002u && *bank1_end == 0x11510003u;
	mach_vm_deallocate(mach_task_self(), logical, g.logical_size);
	mach_vm_deallocate(mach_task_self(), physical, g.physical_size);
	return pass;
}

static bool test_1834_candidate(void)
{
	NewWorldPhysicalGeometry g = {};
	mach_vm_address_t physical = 0, logical = 0;
	bool published = false;
	if (!NewWorldExperimental128AliasProbeGeometryFor("1", 0, 0x08000000u, &g) ||
	    !allocate_views(g, &physical, &logical) ||
	    !map_views(g, physical, logical, false, &published) || !published)
		return false;

	volatile uint32_t *bank0_end = (volatile uint32_t *)(physical + 0x00effffcu);
	volatile uint32_t *hole = (volatile uint32_t *)(physical + 0x00f00000u);
	volatile uint32_t *bank1_begin = (volatile uint32_t *)(physical + 0x01000000u);
	volatile uint32_t *bank1_end = (volatile uint32_t *)(physical + 0x07cffffcu);
	volatile uint32_t *reserve = (volatile uint32_t *)(physical + 0x07d00000u);
	*(volatile uint32_t *)(logical + 0x00effffcu) = 0x18340001u;
	*(volatile uint32_t *)(logical + 0x00f00000u) = 0x18340002u;
	*(volatile uint32_t *)(logical + 0x07bffffcu) = 0x18340003u;
	uint32_t converted = 0;
	const bool mappings = *bank0_end == 0x18340001u && *hole == 0u &&
		*bank1_begin == 0x18340002u && *bank1_end == 0x18340003u &&
		*reserve == 0u &&
		!NewWorldPhysicalToLogical(g, 0x00f00000u, 4, &converted) &&
		!NewWorldPhysicalToLogical(g, 0x07d00000u, 4, &converted);
	mach_vm_deallocate(mach_task_self(), logical, g.logical_size);
	mach_vm_deallocate(mach_task_self(), physical, g.physical_size);
	return mappings;
}

static bool test_1834_failure_cleanup(void)
{
	NewWorldPhysicalGeometry g = {};
	mach_vm_address_t physical = 0, logical = 0;
	bool published = true;
	if (!NewWorldExperimental128AliasProbeGeometryFor("1", 0, 0x08000000u, &g) ||
	    !allocate_views(g, &physical, &logical))
		return false;
	const bool failed = !map_views(g, physical, logical, true, &published);
	/* Fixed allocation without OVERWRITE succeeds only when map_views removed
	 * its bank0 mapping and the original logical reservation. */
	mach_vm_address_t probe = logical;
	const kern_return_t cleanup = mach_vm_allocate(mach_task_self(), &probe,
	                                                VM_PAGE_SIZE, VM_FLAGS_FIXED);
	if (cleanup == KERN_SUCCESS)
		mach_vm_deallocate(mach_task_self(), probe, VM_PAGE_SIZE);
	mach_vm_deallocate(mach_task_self(), physical, g.physical_size);
	return failed && !published && cleanup == KERN_SUCCESS && probe == logical;
}

int main()
{
	const bool core99 = test_core99_geometry();
	const bool candidate = test_1834_candidate();
	const bool cleanup = test_1834_failure_cleanup();
	const bool pass = core99 && candidate && cleanup;
	printf("%s: NATMEM_LOGICAL Core99 plus #1834 candidate/cleanup\n",
	       pass ? "PASS" : "FAIL");
	return pass ? 0 : 1;
}
#else
int main()
{
	puts("PASS: NATMEM_LOGICAL Mach alias test skipped off macOS arm64");
	return 0;
}
#endif
