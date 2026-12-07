#include "vm_irp_aperture.h"

/* #2041: see vm_irp_aperture.h.  Zero = unpublished; only ns_m18_irp_alias writes it. */
extern "C" NsVmAliasCollateral ns_m18_irp_collateral = {};
extern "C" volatile uint64_t ns_m18_irp_collateral_routes[2] = {};
