/*
 *  clip_import_queue.h - #3741 host-side staged list for the clipboard import.
 *
 *  WHY. The host -> guest clipboard import used to call ZeroScrap/PutScrap as
 *  nested Execute68k calls inside the GetScrap EmulOp, where DEC and external
 *  interrupts stay deferred (execute depth 2); a large PutScrap waited on one
 *  of them and the guest froze, with guest VM on and off. Now the EmulOp only converts the host
 *  pasteboard into this list, and the GetScrap ROM stub
 *  (SheepShaver/src/include/scrap_import_stub_bytes.hpp) replays it with
 *  ordinary depth-1 guest calls.
 *
 *  ECHO GUARD. PutScrap is itself patched to export guest -> host. The replay's
 *  own PutScrap must not be exported back (that would bump the host
 *  changeCount and re-import forever). expect_put() arms a single-shot
 *  expectation for exactly the (type, length) the stub is about to put;
 *  consume_put() swallows only a PutScrap that matches it. Any other PutScrap,
 *  including a guest app's own copy, still exports. This replaces the old
 *  `we_put_this_data` flag, which swallowed the next PutScrap of any type.
 *
 *  BOUNDS. Pure C++11, no AppKit and no guest access, so it is unit-tested
 *  offline (SheepShaver/tools/test_clip_import_queue.py). It does not decide
 *  what to stage (clip_macosx64.mm) or copy bytes into guest memory
 *  (emul_op.cpp OP_GET_SCRAP).
 */
#ifndef CLIP_IMPORT_QUEUE_H
#define CLIP_IMPORT_QUEUE_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace clip_import {

struct Item {
	uint32_t type;
	std::vector<uint8_t> bytes;
};

struct Stats {
	unsigned put_ok = 0, put_failed = 0, skipped_alloc = 0, skipped_fill = 0;
	unsigned swallowed = 0;
};

class Queue {
public:
	// Largest item the guest is offered: PutScrap takes a signed 32-bit length.
	static constexpr size_t kMaxItemBytes = 0x7fffffffu;

	void clear() { items_.clear(); cursor_ = 0; expect_ = false; stats_ = Stats(); }

	/* Stage one flavour. The classic Scrap Manager holds one entry per type, so
	 * a repeated type keeps the first; empty or oversized data is not staged. */
	bool add(uint32_t type, const void *bytes, size_t length) {
		if (bytes == nullptr || length == 0 || length > kMaxItemBytes)
			return false;
		for (const Item &it : items_)
			if (it.type == type)
				return false;
		const uint8_t *p = static_cast<const uint8_t *>(bytes);
		items_.push_back(Item{type, std::vector<uint8_t>(p, p + length)});
		return true;
	}

	size_t size() const { return items_.size(); }
	bool has_type(uint32_t type) const {
		for (const Item &it : items_)
			if (it.type == type)
				return true;
		return false;
	}

	/* Replay cursor. */
	const Item *current() const { return cursor_ < items_.size() ? &items_[cursor_] : nullptr; }
	uint32_t next_length() const {
		const Item *it = current();
		return it ? (uint32_t)it->bytes.size() : 0;
	}
	/* FILL outcome for current(): `copied` arms the echo guard for exactly this
	 * item; a skip records why. Either way the cursor moves on. */
	void filled(bool copied, bool allocated) {
		const Item *it = current();
		if (it == nullptr)
			return;
		if (copied) {
			expect_ = true;
			expect_type_ = it->type;
			expect_len_ = (uint32_t)it->bytes.size();
		} else if (!allocated) {
			stats_.skipped_alloc++;
		} else {
			stats_.skipped_fill++;
		}
		++cursor_;
	}
	/* DONE: the replayed PutScrap returned `err`; the expectation ends here
	 * whether or not the patched PutScrap was reached. */
	void put_result(int32_t err) {
		if (err == 0) stats_.put_ok++; else stats_.put_failed++;
		expect_ = false;
	}

	/* Patched PutScrap entry: true when this call is the replay's own put and
	 * must not be exported to the host. Single-shot. */
	bool consume_put(uint32_t type, int32_t length) {
		if (!expect_ || type != expect_type_ || length < 0 || (uint32_t)length != expect_len_)
			return false;
		expect_ = false;
		stats_.swallowed++;
		return true;
	}
	bool expecting() const { return expect_; }

	const Stats &stats() const { return stats_; }
	const std::vector<Item> &items() const { return items_; }

private:
	std::vector<Item> items_;
	size_t cursor_ = 0;
	bool expect_ = false;
	uint32_t expect_type_ = 0, expect_len_ = 0;
	Stats stats_;
};

/* STAGE while an import is still in flight (#3748 review). The replay can be
 * abandoned without reaching FINISH: a Force Quit or a system error inside the
 * stub's PutScrap unwinds the stub frame, and the host never hears about it.
 * Refusing every later STAGE would then skip imports for the rest of the
 * session. So STAGE names who is asking: the guest's CurrentA5 ($904, per
 * process) and A7 at STAGE (inside the stub's frame; 68k stacks grow down).
 *   - same process, a deeper A7, and within kNestedWindowTicks of the first
 *     STAGE: GetScrap was called from inside the replay (the Scrap Manager does
 *     not do this; a third-party patch could). Refuse; resetting would corrupt
 *     the outer replay.
 *   - anything else: the earlier replay's frame is gone (another process, or
 *     the same process at or above the old frame), or it has been in flight
 *     far longer than any replay takes. It can never finish; reset.
 * The time bound covers a new process that reuses the abandoned one's A5 with
 * a deeper stack, which would otherwise read as nested for ever. 60 s of guest
 * Ticks is far above a replay (the 58,000-byte lane import returns within the
 * lane's per-step receipt wait) and far below a session.
 * Bound: this only decides whether stale state is dropped. It does not prove
 * why the replay was abandoned, and A7 is compared only within one process. */
static constexpr uint32_t kNestedWindowTicks = 60 * 60;
struct Owner {
	uint32_t a5, sp, ticks;	// aggregate (C++11): no default member initialisers
};
enum class StageVerdict { start, nested, stale };
inline StageVerdict stage_verdict(bool in_flight, const Owner &owner, const Owner &now) {
	if (!in_flight)
		return StageVerdict::start;
	// Unsigned difference: correct across a Ticks wrap.
	if (now.a5 == owner.a5 && now.sp < owner.sp &&
	    (uint32_t)(now.ticks - owner.ticks) <= kNestedWindowTicks)
		return StageVerdict::nested;
	return StageVerdict::stale;
}

}  // namespace clip_import

#endif
