# Live Shared-Folder CNID Preservation Invariant

Required invariant for live shared-folder management in `NewSheep#3735` (UX reference: Guilherme Rambo (`insidegui`), `insidegui/VirtualBuddy` `ff855c2808` live shared-folder configuration).

## Why Finder requires stable CNIDs

Classic Mac OS Finder, open file control blocks (`fcbFlNm`), working directory control blocks (`wdDirID`), and guest aliases identify directories and files on ExtFS volumes by their 32-bit Catalog Node ID (`FSItem::id`, starting at `fsUsrCNID = 16`). If live host configuration changes alter existing CNIDs, Finder windows silently jump or lose track of open selections, aliases break, and open files fail identity checks (such as `fs_delete()`'s CNID check).

## Invariants

1. **No CNID reset on live root add/remove.** Adding or removing a live shared-folder root MUST NEVER call `ExtFSResetForRestart()`, call `extfs_index_clear()`, or reset `next_cnid` back to `fsUsrCNID`. Only a guest-initiated System Restart (`ExtFSResetForRestart()`) clears the catalog and resets `next_cnid`.
2. **Surviving roots keep identical CNIDs.** Every `FSItem` under any surviving shared-folder root MUST keep its exact `FSItem::id`, `parent_id`, `parent` pointer, and `g_cnid_index` entry bit-for-bit across live additions, removals, renames, and moves.
3. **Scoped retirement with no CNID reuse.** Removing a live shared-folder root retires ONLY the `FSItem` subtree under that removed root (`retire_fsitem()` semantics). Retired CNIDs are tombstoned (removed from `g_cnid_index`) and MUST NEVER be reissued to new files or newly added roots (`next_cnid` stays strictly monotonic).
4. **Global collision-free allocation.** Newly added live shared-folder roots and entries inside them allocate from the shared monotonic `next_cnid` counter (or per-volume isolated CNID namespaces only if mounted on separate VCBs), guaranteeing no `FSItem::id` collision within a catalog.
5. **Snapshot round-trip.** `ss_extfs_save_cnids()` and `ss_extfs_load_cnids()` in [`SheepShaver/src/extfs.cpp`](../../SheepShaver/src/extfs.cpp) MUST preserve all surviving `FSItem` records and `next_cnid` across snapshot save/restore, clearing and repopulating `g_cnid_index` before inserting child entries so parent lookups remain valid regardless of restore order.

## Verification

Tested by `test_live_root_cnid_preservation` in [`SheepShaver/tools/tests/test_extfs_catalog.py`](../../SheepShaver/tools/tests/test_extfs_catalog.py), which verifies:

- Adding a second live root leaves all surviving CNIDs, `parent_id` links, and `kFSMGetCatInfo` lookups intact.
- Retiring the added root removes only its CNIDs while preserving every surviving CNID and leaving retired CNIDs unissued on subsequent creates (`next_cnid` monotonic).
- Serializing and restoring via `ss_extfs_save_cnids()` / `ss_extfs_load_cnids()` restores all surviving CNIDs and `next_cnid` identically.
