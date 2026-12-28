# Passive Finder selection experiment (#289)

**Current use.** Passive Finder inspection and the memory reader are the
same feature. [Guarded Finder Opens](../../SheepShaver/e2e/AGENT-API.md#compare-a-passive-finder-read-with-independent-evidence)
sample the highlighted items by default in eligible developer sessions.
Set `NS_E2E_FINDER_SHADOW=0` to skip automatic reads. The explicit
`--passive` flag below belongs to the controlled experiment. A matching
name cannot prove the intended item opened.

## Original experiment

**A passive, per-item highlight signal is feasible on this fixture.**
On Mac OS 9.2.2, v02.28, guest VM started, private clones of
`disk-apps-922`, a Finder-private object carried both a catalog ID
and a bit that changed with the visible highlight. The strongest
candidate follows an [indirect route](#testing-an-indirect-route).
Both the QuickDraw pen and a fixed object-array offset failed controls.
This is diagnostic evidence only. Do not authorize Open or infer
keyboard focus from it. The [cooperative query](FINDER-SELECTION-SPIKE.md)
was never issued. No guest patch or Agent executable was needed.

## Follow-up stress tests and scope of use

Two additional private boots on the same ROM, profile and system medium
tested a relocated object array. Run 183852.79818 started VM and
184306.1554 declined VM. Both powered down cleanly. The private probe
compared child names, parent IDs and catalog IDs with the stopped HFS
fixture. The 12 usable VM-on frames contained 72 child observations and
the 11 VM-off frames contained 67. All 139 matched. A post-close read
on the first arm failed and supplied no selection evidence.

* Alpha/Twin and Beta/Twin had child IDs 17 and 19 under parents 16 and
  18. The two ordinary files had IDs 41 and 42 under parent 40. Finder
  reused the window and refCon addresses across directories. Never cache
  identity by window address.
* The two size fields agreed for 0, 1, 2, 5 and 18 items. In Many the
  highlight count moved from zero to one to 18. Only nine icons were
  visible for independent pixel verification. Catalog checks cannot
  validate invisible highlights.
* The [decoder](../../SheepShaver/e2e/sse2e/finder_memory.py) accepts
  1 to 96 entries with consistent sizes, backlinks, identities, names
  and highlight evidence. It rejects empty arrays. A complete nonempty
  array with zero highlighted children is different from an unreadable
  directory. Two passes use at most 396 reads of at most 388 bytes each.
  Equality cannot detect a change that reverted between samples.
* The [two E2E pilots](../../SheepShaver/e2e/AGENT-API.md#compare-a-passive-finder-read-with-independent-evidence)
  retain physical input and independent outcomes. Memory neither causes
  a retry nor substitutes for missing evidence. The alternative visual
  control compares exact changed-pixel counts within known fixture regions
  before and after each observation. It cannot identify arbitrary icons.
  The two-second read budget is also capped at half the remaining action
  budget. Lease verification can overrun it. A fresh focus check and the
  original action deadline still apply.

## Larger directories and VM receipts

The next two 9.2.2, v02.28 boots used private disk-apps-922 clones and
an optical fixture with Amber, Blue and Coral containing 33, 64 and
96 numbered folders. The private probe captured initial state, Box01
and Select All in each directory. It compared identities against the
stopped catalog. Only nine icons per directory were visible. Their
highlight regions changed by 1,137 grayscale pixels per selected icon.
The remaining selection bits lack independent visual confirmation.

| Children | T+12 | L capacity | L+4 | VM started (195920.56609) | VM declined (200219.74728) |
|---|---|---|---|---|---|
| 33 | 132 | 192 | 144 | 0, 1, 33 | 0, 1, 33 |
| 64 | 256 | 448 | 268 | 0, 1, 64 | 0, 1, 64 |
| 96 | 384 | 448 | 396 | 0, 1, unknown | 0, 1, 96 |

Eight complete VM-on samples matched 483 child identities. All nine
VM-off samples matched 579. The private probe reread the anchors and
highlight flags, not every byte. Both guests shut down cleanly. One RPC
refused a 400-byte child read during Coral Select All. Discarding all
95 other records was essential. Replaying a static capture tests decoding
only. Live dispatch rereads every record, with a shared deadline and
a maximum of 82,840 payload bytes across both passes. The deadline and
the rejection of partial arrays apply at every size.

On VM-off the original low address band missed large arrays. The additional
observed bands have 64 KiB boundaries. No read can span an unsampled gap.
They apply only after a hybrid state, an explicit VM decline and a 256 MiB
physical-memory receipt. On VM-on the reader requires current StartVM
evidence. The VDE pilot can also use its existing matching-generation
Gestalt parser after Restart. A reset in progress or inconsistent receipts
leave selection unknown. No configuration is chosen by trying pointers.

The opposite view pairings on `9cd6482c8` also matched 12/12 VM-on list
and 12/12 VM-off icon comparisons over two cycles each. Before and after
frames are now retained separately and compared pixel by pixel within
the regions. The median observation times were 206 and 328 ms respectively,
excluding the bracketing UI snapshots. Timing varied with host contention.

## Method and scope

Reproduce the setup on `b3e7d437c` with a fresh diagnostics build,
profile `newworld-native-product-v0228`, `NS_M18_GUEST_VM_OFF=0`,
native shared-memory console, foreground-qualified snapshots and the
normal shared boot lock. Use the private-clone setup in
[the observation harness](../../SheepShaver/tools/diagnostics/finder-observation.py)
with `--disabled` and no agent binary. For the passive experiment, omit
the initial inspector selection request and sample after opening Zprobe.
The optical fixture contains Alpha, Alpine and Beta, each containing Twin.
Use the owning GuestSession and its exact live lease. No TCP, debugger,
new memory API, Guest Tools package change or app permission is needed.

1. Require Finder, front active Zprobe and the same WindowPtr before and
   after each sample. Capture the guest framebuffer separately and compare
   the window content crop. Samples are sequential. Foreground
   qualification itself uses host-initiated guest calls. Only the memory
   observation here is passive.
2. On the existing lease-bound diagnostic Unix RPC connection use method
   15 (`READ_MEMORY`, two UINT32s) for the front WindowPtr. Require a CHAR
   array of the exact requested length. Treat empty or refused replies as
   unknown. See `src/Unix/rpc_server.cpp` and `rpc_mem_guard.h` under
   SheepShaver. Use guest logical addresses and big-endian fields. Keep
   data private. No memory dumps, guest images or frames belong in git.
3. For each of icon and list view, type Alpha, Beta, Alpine, Alpha,
   Select All, Beta, Alpine, Select All, Alpha with at least 1.4 seconds
   between selections. Use Cmd-A for Select All. Compare equal-length
   1024-byte spans at WindowPtr for changes. This bound includes adjacent
   memory and makes no assumption that the record occupies 1024 bytes.

## QuickDraw counterexamples

Run `20261228-175820.85503` (28 December 2026) completed with acknowledged
powerdown and exit 0. Window kind 20, WindowPtr and the field at +0x98
(refCon) stayed fixed over all 18 observations. Within each view, the
only changing bytes in the sampled window span were +0x32 and +0x33.

| Comparison | QuickDraw pen (vertical, horizontal) | Independent pixels |
|---|---|---|
| Icons, Alpine then first Select All | (67, 175) both | One highlighted icon vs three |
| Icons, second Select All then Alpha | (67, 45) both | Three highlighted icons vs one |
| List, Beta and both Select All samples | (92, 63) throughout | Two additional rows highlighted for Select All |
| List, first and repeated Alpha | (67, 45) then (54, 69) | Identical content crop |

The pen can retain state from an earlier drawing operation. Even if a
fixture maps those coordinates to names, that cannot distinguish the
last redraw from the current set of selected items.

## Following Finder-private state

A fresh boot (`20261228-180105.7310`) changed WindowPtr and refCon.
Interpret refCon provisionally as a logical pointer R. R pointed into high guest VM. R+0x8c contained
the original WindowPtr across all 12 samples, including the initial
window before any input. The handle type and ABI remain unknown. Do not mask off high address bits or assume physical
RAM bounds are guest virtual bounds.

For this icon trial, type Alpha, Beta, Alpine, then click Alpha, Select
All, click blank space, click Beta, click Alpine, Select All, click blank
space, click Alpha. Check actual highlights against the initial frame.
On this fixture the local icon centers were (31,39), (160,39) and
(288,39) and the blank point was (190,150). Both blank samples matched
the initial content and each single selection changed only its icon
and label. Clicks and typing gave the same highlight regions.

* Read 1024 bytes at R. Inspect even-aligned big-endian pointer
  candidates within 1 MiB of R to a depth of three, limiting follow-up
  spans to 512 bytes and all sampled addresses to 64 per observation.
  Recheck refCon after reading. Compare bytes by address within one
  boot, ignoring inaccessible spans. This is exploratory. The bounded
  spans may cross allocation boundaries, particularly beyond R+0x8c.
* A permutation of three addresses at R+0x24c, +0x250 and +0x254 was
  mirrored starting at R+0x378. The last address distinguished the three
  single highlights across typing and clicking. But the entire triple
  was unchanged from Alpha to Select All to blank, and again from Alpine
  to Select All to blank. The order may reflect redraw or stacking.
* For P read at R+0x40, bytes at P+7 and P+0x164 were (6,75) on the
  initial frame and both blank clicks, (7,67) on all seven singles and
  both multiple selections. This is a candidate for some-vs-none only.
  Neither bit distinguishes a specific selection from Select All.

## Candidate per-item highlight

On `20261228-180330.19049` repeat the icon trial. Look only in the same
1024-byte R span for adjacent triples of aligned pointer values within
1 MiB of R whose sorted spacings are 320 to 1100 bytes, the range chosen
around the previous triple. Read at most six such groups, 640 bytes per
candidate and at most 42 addresses total. Only the R+0x378 triple recurred. **R+0x24c failed on
the new boot.** The sampled layout is not a general traversal algorithm.

On that boot the following hypothesis fit this three-folder fixture.
Offsets are bytes. Pointer and ID fields are big-endian 32-bit words.

| Read | Candidate meaning or check |
|---|---|
| R = word(WindowPtr+0x98) | Require word(R+0x8c) == WindowPtr |
| P = word(R+0x40) | Parent, ID 2 at P+0x44 |
| J = word(R+0x378+4i), i = 0,1,2 | Three distinct objects, require word(J+0x28) == P |
| word(J+0x24) | Pointer to a Pascal name, here Alpha, Alpine or Beta |
| word(J+0x44), word(J+0x180) | Both matched the folder's catalog ID, respectively 16, 18 or 20 |
| byte(J+0x164) & 8 | Set when highlighted. Byte was 43 vs 35 in decimal |

An independent read of the generated optical image after shutdown using
`tools/core/apm.py` and `tools/sheeplib/hfs.py` (`HfsVolume.catalog_records`)
confirmed names, parent and IDs. Compare grayscale guest frames against
the initial blank state in 50 by 49 pixel regions with top 72 and left
19, 148 and 276. All 36 item observations across 12 frames matched.
When set, Alpha differed by 1072 pixels, Alpine 1124 and Beta 994.
Otherwise each had zero changed pixels. A tempting alternative at J+7
failed. For instance, its low bit was set for unhighlighted Beta on the
initial frame and clear for clicked Alpha.

## Held-out boot and disproof of the fixed offset

On `20261228-180612.27934`, freeze the above offsets and refuse any J
without the parent link and an expected Pascal name. In each view click
blank space, Alpha, Shift-click Alpine, Select All, click Beta, click
blank space. In list view the three tested row points were at content
x=42 and y=50,70,89. The pixel changes showed zero, one, two, three,
**still three** and zero highlights. Clicking the already selected Beta
did not establish a single selection.

The fixed R+0x378 route returned **no validated triple in any of the 13
frames** including the initial window. Different unrelated pointer values
occupied that location. Treat this as unavailable, never empty. P+0x164
bit 3 still tracked the absence of highlighted children. In list view
the full byte was 123 or 115, different from icon view.

## Testing an indirect route

Reviewing the third boot's saved observations suggested another path.
Let T = word(P+0x2c), L = word(T+8). In all 12 third-boot frames L+12
coincided with R+0x378. The first three words at L were 64, 24 and 0,
and words at T+12 and T+32 were 12. No literal item count of three was found in the header.

For `20261228-180900.36540`, freeze J[i] = word(L+12+4i) for exactly
three children and repeat the previous trial, swapping the final blank
and Beta clicks. Read 64 bytes each at T and L, 512 bytes per J and
32 bytes per name. Recheck refCon, the link at P+0x2c and the first 24
bytes at L. T moved from below R to more than 2 MiB above R, so the
earlier 1 MiB discovery bound would have missed it. L was again at
R+0x36c. The indirect path has not been tested on the fourth boot's
relocated array. T+32 became 44 in list view with the same three
children, ruling it out as a count.

Across the initial frame plus six frames per view the indirect path
matched **39 of 39 item observations**, including the two highlighted
children after Shift-click. In list view compare 67 by 19 pixel boxes
at x=33 and y=88,107,126 against the first blank list frame. The three
highlighted rows changed 566, 618 and 488 grayscale pixels respectively.
Unhighlighted rows showed zero change.

## Four-folder control and limits

For `20261228-181118.44878`, add Delta with a Twin after Beta and
read exactly four entries at L+12 through L+24 before and after Cmd-A.
The indirect path again placed L at R+0x36c. All four parent links
matched. Both ID fields agreed with the stopped image's catalog
(16, 18, 20, 22) and all four highlight bits changed from clear to set.
The extra icon region (left 19, top 136, size 50 by 49) changed by
1046 grayscale pixels. **The read was partial.** The fourth name
pointer fell outside the probe's 1 MiB neighborhood of R. Delta is
identified by the independent fixture catalog, not by a decoded name.

| Layout | word(T+12) | word(T+32) | word(L+4) |
|---|---|---|---|
| Three icons | 12 | 12 | 24 |
| Three list rows | 12 | 44 | 24 |
| Four icons | 16 | 12 | 28 |

At this stage T+12 and L+4 fit 4n and 12+4n on only two sizes.
These two samples alone could not justify a read length. The safe bound here came from the
fixture. Before any automation use, test a relocated L, varying counts
including empty and scrolling views, files and aliases, duplicate
names under different parents, other volumes, VM-off, focus changes,
stale snapshots and concurrent redraw. Verify allocation boundaries,
mount identity and a coherent sample. A missing link, unexpected name,
partial array or changed pointer must leave selection unknown.
No input delivery, query cost or general Finder compatibility is
established by these observations.

The original six private runs used loaded build
`macho-loaded-v1:a268a23c1127009e857f8e15400fd870c4a47517babf222e41c7732b09ed1297`
and ended with acknowledged powerdown and exit 0. No production code,
RPC authority or gate verdict changed.
