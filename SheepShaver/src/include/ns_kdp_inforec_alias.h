/*
 *  ns_kdp_inforec_alias.h -- Coherent VM-on (#2871) live-KDP InfoRecord alias.
 *
 *  WHY: Mac OS 9 reads the NanoKernel ConfigInfo pointer table at logical
 *  0x68ffefc0..0x68ffeffc (forge KDP page 0x68ffe000), while the live NanoKernel
 *  maintains its dynamic InfoRecords in physical [live_kdp-0x1000, live_kdp+0x1000)
 *  (e.g. 0x0fdfd000..0x0fdfefff on 256 MiB RAM).
 *
 *  Legacy Routed Memory (and VM-off) rebased 0x68ffxxxx pointers in ConfigInfo to
 *  raw physical addresses (0x0fdfxxxx).  That worked only while 0x0fdfxxxx sat
 *  above VMLogicalPages (0x0fa23000) and hit the flat nk-private-above-usable
 *  fallback.  Under Coherent VM-on, StartVM grows VMLogicalPages to 0x3ff00
 *  (1 GiB), reclaiming 0x0fdfxxxx as normal paged VM logical RAM: every Mac OS 9
 *  consumer dereferencing [0x68ffefd8] (NKProcessorInfo -> TimebaseFrequency and
 *  CurrentDriftPPB, read by Mac OS 9's 'accu' timebase-calibration MP task at
 *  t~123s) or [0x68ffefe0] (NKNanoKernelInfo) reads random VM heap memory instead
 *  of the live NanoKernel records, causing timebase drift storms and an infinite
 *  NK TimerDispatch loop at 0x00f23544.
 *
 *  FIX: Under Coherent VM-on, reserve the unused 2-page window [0x68ff2000,
 *  0x68ff4000) inside the forge-kdp-edp aperture to alias the live physical
 *  [live_kdp-0x1000, live_kdp+0x1000) pages:
 *    [0x68ff2000, 0x68ff3000) -> live_kdp - 0x1000  (NKProcessorState, NKDiagInfo)
 *    [0x68ff3000, 0x68ff4000) -> live_kdp           (NKNanoKernelInfo, NKProcessorInfo)
 *  [CFGINFO-MIRROR] rebases [0x68ffd000, 0x68fff000) pointers into [0x68ff2000,
 *  0x68ff4000) (offset -0xb000), while keeping +0xfc0 as self-pointer 0x68ffefc0
 *  so walkers following NKConfigurationInfo still read the coherent forge table
 *  (including +0xfd0 = 0x68ff4f00 Hnfo and +0xff0 = 0x5fffedc0 HTAB NKSystemInfo).
 */
#ifndef NS_KDP_INFOREC_ALIAS_H
#define NS_KDP_INFOREC_ALIAS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
	NS_KDP_INFOREC_ALIAS_BASE  = 0x68ff2000u,
	NS_KDP_INFOREC_ALIAS_SIZE  = 0x00002000u,
	NS_KDP_INFOREC_SRC_BASE    = 0x68ffd000u,
	NS_KDP_INFOREC_SRC_SIZE    = 0x00002000u,
	NS_KDP_INFOREC_ALIAS_DELTA = NS_KDP_INFOREC_SRC_BASE - NS_KDP_INFOREC_ALIAS_BASE /* 0xb000 */
};

/* True only after ns_architecture_finalize() confirms finalized Coherent Memory
 * with guest VM-on (default ON unless NS_M18_COHERENT_VM_ON=0) under the published
 * guest VM policy (ns_guest_vm.h, #3451: explicit NS_M18_GUEST_VM_OFF=0 or the scoped
 * default). Stays false on hybrid (VM-off) Coherent and on every Routed run (including a
 * demoted run outside exact v02.28). */
extern bool ns_coherent_vmon_active;

/* Active live KDP physical base for the [0x68ff2000, 0x68ff4000) alias; 0 when
 * inactive (always 0 on default VM-off Coherent and every Routed run). */
extern uint32_t ns_kdp_inforec_alias_live_kdp;

/* Rebase one ConfigInfo slot at KDP offset `off` (0xfc0..0xffc) from live_kdp
 * into forge_kdp.  When `use_alias` is false, preserves the exact legacy
 * Routed/VM-off behavior (0x68ffxxxx -> physical live_kdp + offset).  When
 * `use_alias` is true (Coherent VM-on), rebases [0x68ffd000, 0x68fff000) into
 * [0x68ff2000, 0x68ff4000), except +0xfc0 (NKConfigurationInfo self-pointer)
 * which stays 0x68ffefc0 so callers stay on the coherent forge table. */
static inline uint32_t ns_kdp_inforec_rebase_ptr(uint32_t off, uint32_t val,
                                                 uint32_t live_kdp, uint32_t forge_kdp,
                                                 bool use_alias)
{
	if (!use_alias) {
		if (val >= 0x68ff0000u && val < 0x69000000u)
			return val + (uint32_t)((int32_t)live_kdp - (int32_t)forge_kdp);
		return val;
	}
	if (off == 0xfc0u)
		return val;
	if (val >= NS_KDP_INFOREC_SRC_BASE &&
	    val < NS_KDP_INFOREC_SRC_BASE + NS_KDP_INFOREC_SRC_SIZE)
		return val - NS_KDP_INFOREC_ALIAS_DELTA;
	return val;
}

/* Map an access [ea, ea+span) wholly inside [0x68ff2000, 0x68ff4000) to its
 * physical address in [live_kdp-0x1000, live_kdp+0x1000).  width==0 maps the
 * start byte (bare pointer).  Returns false if inactive, outside the window,
 * or straddling past 0x68ff4000. */
static inline bool ns_kdp_inforec_alias_map(uint32_t live_kdp, uint32_t ea,
                                            uint32_t width, uint32_t *out_pa)
{
	if (live_kdp < 0x1000u || ea < NS_KDP_INFOREC_ALIAS_BASE)
		return false;
	const uint64_t off = (uint64_t)(ea - NS_KDP_INFOREC_ALIAS_BASE);
	const uint64_t span = width ? (uint64_t)width : 1ull;
	if (off >= NS_KDP_INFOREC_ALIAS_SIZE || off + span > NS_KDP_INFOREC_ALIAS_SIZE)
		return false;
	if (out_pa)
		*out_pa = (live_kdp - 0x1000u) + (uint32_t)off;
	return true;
}

#ifdef __cplusplus
}
#endif

#endif /* NS_KDP_INFOREC_ALIAS_H */
