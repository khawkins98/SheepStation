# `reg-traj` — forward CFM registration-trajectory capture ([#101](https://github.com/khawkins98/NewSheep/issues/101) WS-A)

Captures the FORWARD registration-trajectory from the healthy QEMU boot: watch the CFM
locator-registry / "store S" region, emit ORDERED events per the FROZEN plate-order schema.
Companion to `ss-trajdiff` (control-flow) and the trace-DB (`ss-tracedb`, state). Where trajdiff
answers "where does the path first diverge" and the trace-DB answers "what value differs",
`reg-traj` answers **"in what ORDER does the healthy boot register/connect/prepare the CFM
fragments"** — the dependency graph WS-C diffs against HEAVY to name the missing plate-SET.

Plan: `docs/archive/2026-07/2026-07-02-s101-forward-plate-order-plan.md`.

## Frozen event schema (PINNED INTERFACE #1)

```json
{"seq": <int>, "kind": "register|connect|prepare", "cell": "0x...", "value": "0x...",
 "frag_name": "<ascii or null>", "pc_virt": "0x...", "pc_ss": "0x..."}
```

- `kind` — classified by the TARGET cell via the cell map (`register` = locator-registry / list-node
  write, `connect` = connection/import binding, `prepare` = prepared-PEF body pointer / installed RD).
- `cell` / `value` — the 4-byte store target and its new value.
- `pc_virt` → `pc_ss` — the writer PC, QEMU-virtual and rebased to the shared SS space:
  ROM `0xffcXXXXX` → `0x500XXXXX` (delta `0xafc00000`); System-RAM/arena addrs are identity.
- `frag_name` — decoded fragment name, or `null`. Truth-protocol: a name we did not OBSERVE is
  `null`, never fabricated (see the pointer-following limitation — the fixed-cell capture does not
  read the record bytes, so `frag_name` is currently always `null`).

## Composition

- **Plugin:** `qemu-memwatch-traj-plugin.c` (unchanged) — its `addrs=` multi-range mode already emits
  `[MEMWATCH-TRAJ] seq=N st addr=0x.. old=0x.. new=0x.. pc=0x.. sz=S`, which is exactly the raw
  trajectory. `reg-traj.py` classifies + rebases + decodes on top; no plugin change was needed.
- **`reg-traj.py`:** the fold/boot driver + classifier. Reuses the `ss-tracedb-capture-qemu.py`
  boot+poll+reap pattern.

## Usage

```bash
# Fold an existing qemu.log (fast path, no boot):
python3 reg-traj.py --fold /tmp/reg-traj-run1/qemu.log --json

# Capture fresh over the default store-S watch-list (drives qemu-rig.sh, reaps QEMU):
python3 reg-traj.py --boot --timeout 90 --rundir /tmp/reg-traj-run1 \
    --out /tmp/reg-traj.jsonl --json

# Plug in WS-B's cell map + an explicit watch-list once the store-S map lands:
python3 reg-traj.py --boot --cell-map docs/planning/newsheep/store-s-cell-map.json \
    --watch 0x1da4,0x10053510,0x100538d0:0x100538ff --json
```

- `--out` writes the event list as `.jsonl` (one schema object per line — the WS-C input).
- `--json` prints the full result object (positive-control verdict + events) to stdout.
- Default watch-list = cell-map keys + the `0x1da4` positive-control cell (always included).

## Positive control (self-check — a miss flags the capture UNTRUSTED)

The capture MUST reproduce the known `$ABE9`-install event: a store to `[0x1da4]` → `0x000c677c`
~0.7s into the healthy boot. `reg-traj.py` reports `trusted` / `positive_control.reproduced`; a
capture that misses it is flagged UNTRUSTED and (in `--boot`) exits non-zero on ZERO stores rather
than emit a fake-empty result. Verified reproduced on a live QEMU boot (2026-07-02): `[0x1da4]`
walks `0x00000000 → 0xffffffff → 0xffc0e12e → 0x000c677c` (matches the plugin-header ladder).

## Cell map (PINNED INTERFACE #2)

Until WS-B lands `docs/planning/newsheep/2026-07-02-store-s-cell-map.md`, `reg-traj.py` uses a
built-in DEFAULT map of the statically-nameable anchors (`0x1da4`, `0x10053510`, `0x100538d0`).
WS-B's map plugs in via `--cell-map <json>` where the JSON is `{cell_or_range: {kind, name,
name_off}}` (a flat object or a `{"cells": {...}}` wrapper). A store to a cell NOT in the map is
classified `register` by default and flagged `_unmapped` so it is surfaced, never silently dropped.

## LIMITATION — no pointer-following (fixed-cell version)

"Store S" is reached at runtime via `*(*(0x10053510))+0x24` then a `+0x1c` linked list — a pointer
chain whose LIVE node addresses are only known during the boot. The in-band QEMU plugin watches a
FIXED cell/range set, so this tool delivers the **fixed-cell version**: it watches the anchors we can
name statically (`0x10053510`, the `$ABE9` slot `0x1da4`) plus any concrete cells WS-B pins. On the
sample boot below the store-S root cells received NO writes in-window (they are pointer-anchors read,
not written, during the capture), so only the terminal `prepare` ladder at `[0x1da4]` was captured.

To capture the live `register`/`connect` list nodes, a follow-up is needed:
1. **Two-pass capture** — read the head pointer via the QEMU monitor after boot start, then re-arm
   `addrs=` at the resolved node addresses (no plugin change; `reg-traj.py` orchestrates two boots).
2. **Deref-in-plugin** — extend `qemu-memwatch-traj-plugin.c` to dereference the head cell inside the
   mem_cb and dynamically arm the node range. Heavier; keep in-band (no gdbstub).

Either is a v1.1 increment; the fixed-cell version + WS-B's map cover the statically-nameable plates.

## Sample capture (one QEMU boot, 2026-07-02, default watch-list, positive control REPRODUCED)

```
trusted=True  positive-control(0x1da4->0x000c677c) reproduced=True
  [0x1da4] -> 0x000c677c observed
watch-list: 0x1da4,0x10053510,0x100538d0   store_count=4  unmapped=0

seq  kind      cell        value       pc_ss       frag_name  [cell_label]
  0  prepare   0x00001da4  0x00000000  0x50302564  None  [$ABE9-NameRegistry-trap]   (ROM zeroes the slot)
  1  prepare   0x00001da4  0xffffffff  0x68061414  None  [$ABE9-NameRegistry-trap]   (arena stub)
  2  prepare   0x00001da4  0xffc0e12e  0x68061474  None  [$ABE9-NameRegistry-trap]   (ROM default stub)
  3  prepare   0x00001da4  0x000c677c  0x68061074  None  [$ABE9-NameRegistry-trap]   ($ABE9 INSTALLED)
```

`pc_ss` shows the rebase: seq 0's writer `0xfff02564` (ROM) → `0x50302564`; the arena writers
`0x68061xxx` are identity. All four are `[0x1da4]` transitions — the store-S `register`/`connect`
nodes are pointer-followed and out of the fixed watch-list (see LIMITATION). This capture is
**trusted** (positive control reproduced); WS-C consumes the `--out` `.jsonl`.
```
