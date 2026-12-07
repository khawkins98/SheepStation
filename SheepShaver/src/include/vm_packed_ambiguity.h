#ifndef NS_VM_PACKED_AMBIGUITY_H
#define NS_VM_PACKED_AMBIGUITY_H

/* The packed-ambiguity band is the 256 MiB Core99 geometry that
 * NewWorldPhysicalGeometryFor() publishes: LO is geometry.nk_hole_start
 * (banks[0].size), while HI is geometry.logical_size (usable_size).  It is a
 * numeric interval only: it does not establish that an address is mapped.
 *
 * Keep this definition dependency-free.  Both VM-shadow routing and PPC
 * memory-realm policy need these bounds, and either header depending on the
 * other would widen a policy header's interface or create a cycle. */
#define NS_VM_PACKED_AMBIGUITY_LO 0x00f00000u
#define NS_VM_PACKED_AMBIGUITY_HI 0x0fc00000u

#endif
