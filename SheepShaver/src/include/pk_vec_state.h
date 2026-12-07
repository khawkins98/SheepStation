/*
 * pk_vec_state.h - Host-side AltiVec context save/restore for New Classic (#2851).
 *
 * WHY: New Classic's ProcessorInfo advertises a 7400-class G4 with AltiVec, but
 * the guest ContextBlock span validated by RunAlternateContext is 0x300 bytes
 * (GPR/FPR/SPRs only); writing past +0x300 could clobber adjacent guest heap
 * data. Keeping v0-v31, vscr, and vrsave in a bounded host-side store keyed by
 * guest ContextBlock address (plus per-PkTask storage for MP task switches)
 * preserves vector state across pk_alt_preempt, MixedMode CB switches, and MP
 * task switches without assuming an extended guest CB layout.
 *
 * Deliberate bounds:
 *   - Capped at `max_entries` distinct ContextBlocks (default 4096), evicting
 *     an inactive entry while never evicting `ecb_addr`, `active_cb`, or `cb`.
 *   - Does not implement lazy MSR[VEC] fault traps or expose guest-readable
 *     vector fields inside the guest ContextBlock struct.
 */

#ifndef PK_VEC_STATE_H
#define PK_VEC_STATE_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>

struct PkVecState {
	uint64_t vr[32][2];
	uint32_t vscr;
	uint32_t vrsave;
};

struct PkVecStats {
	uint64_t cb_saves;
	uint64_t cb_restores;
	uint64_t cb_misses;
	uint64_t cb_evictions;
	uint64_t task_saves;
	uint64_t task_restores;
	uint64_t nonzero_vrsave;
	uint64_t nonzero_vr;
};

static inline bool pk_vec_save_env_enabled(const char *val)
{
	return !(val && std::strcmp(val, "0") == 0);
}

static inline void pk_vec_capture_raw(PkVecState &dst, const void *vr_bytes,
                                      uint32_t vscr, uint32_t vrsave,
                                      PkVecStats *stats)
{
	std::memcpy(dst.vr, vr_bytes, sizeof dst.vr);
	dst.vscr = vscr;
	dst.vrsave = vrsave;
	if (!stats)
		return;
	if (vrsave)
		stats->nonzero_vrsave++;
	for (int n = 0; n < 32; n++) {
		if (dst.vr[n][0] | dst.vr[n][1]) {
			stats->nonzero_vr++;
			break;
		}
	}
}

static inline void pk_vec_restore_raw(const PkVecState &src, void *vr_bytes,
                                      uint32_t *vscr_out, uint32_t *vrsave_out)
{
	std::memcpy(vr_bytes, src.vr, sizeof src.vr);
	*vscr_out = src.vscr;
	*vrsave_out = src.vrsave;
}

class PkCbVecStore {
public:
	explicit PkCbVecStore(std::size_t max_entries = 4096)
		: max_entries_(max_entries ? max_entries : 1) {}

	void save(uint32_t cb, uint32_t ecb_addr, uint32_t active_cb,
	          const void *vr_bytes, uint32_t vscr, uint32_t vrsave,
	          PkVecStats *stats)
	{
		if (entries_.size() >= max_entries_ && entries_.find(cb) == entries_.end()) {
			for (std::map<uint32_t, PkVecState>::iterator it = entries_.begin();
			     it != entries_.end(); ++it) {
				if (it->first != ecb_addr && it->first != active_cb && it->first != cb) {
					entries_.erase(it);
					if (stats)
						stats->cb_evictions++;
					break;
				}
			}
		}
		pk_vec_capture_raw(entries_[cb], vr_bytes, vscr, vrsave, stats);
		if (stats)
			stats->cb_saves++;
	}

	bool load(uint32_t cb, void *vr_bytes, uint32_t *vscr_out,
	          uint32_t *vrsave_out, PkVecStats *stats) const
	{
		std::map<uint32_t, PkVecState>::const_iterator it = entries_.find(cb);
		if (it != entries_.end()) {
			pk_vec_restore_raw(it->second, vr_bytes, vscr_out, vrsave_out);
			if (stats)
				stats->cb_restores++;
			return true;
		}
		std::memset(vr_bytes, 0, sizeof(uint64_t) * 64);
		*vscr_out = 0;
		*vrsave_out = 0;
		if (stats)
			stats->cb_misses++;
		return false;
	}

	std::size_t size() const { return entries_.size(); }
	bool contains(uint32_t cb) const { return entries_.find(cb) != entries_.end(); }

private:
	std::size_t max_entries_;
	std::map<uint32_t, PkVecState> entries_;
};

#endif /* PK_VEC_STATE_H */
