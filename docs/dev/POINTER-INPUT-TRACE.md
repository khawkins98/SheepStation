# Native absolute pointer trace

`NS_NATIVE_POINTER_TRACE=1` enables a bounded diagnostic for native absolute SDL
input delivered to a configured NewWorld USB mouse. The new flag is independent
of `NS_HOST_INPUT_TRACE`; enabling that older flag does not enable this capture. This diagnostic changes
no coordinates, gain, button timing, report bytes, DMA, or return values.

Each ordinary native SDL absolute dispatch carries a scoped thread-local token:
sequence, SDL event timestamp, window and device. The USB route consumes that token
once during the same synchronous call. Coordinates and timestamps are never used
to guess which source delivered an event. RPC/VNC input, relative mode, ADB
fallback, controller/port reset and Restart invalidate attribution. Same-target
native duplicates annotate the current trial without extending its time window.

A fixed capture sink is separate from the staged HID report object. The sampler
records the RawMouse value the normal correction path already read, including
unreadable and unchanged samples. OHCI records a report only after the complete
report-buffer DMA succeeds; a staged report, NAK or partial failed DMA records no
commit. A subsequent real sampler invocation records `post_commit=1`, even when
RawMouse is unchanged. `post_motion=1` additionally means a motion-bearing report
was committed since the previous sampler invocation. A later button-only report
cannot erase that pending motion observation.

`[NATIVE-POINTER]` rows include native/target sequence, window/device, event time,
`transport_generation` (OHCI/port reset, not guest boot or disk-owner generation),
architectural USB frame and elapsed frames, observation
ordinal, RawMouse validity/coordinates, pending/remainder motion, the three or five actual
report bytes and their signed dx/dy, latest report ordinal and last motion-bearing
report ordinal. Row order is a monotonic capture ordinal; the 16-bit frame counter
may wrap. A reset is explicit, rather than inferred from a frame-number decrease.
Packet attribution to a target window is **not proof that each packet was caused
only by that target**, nor proof of guest application click handling.

The process admits eight targets, each lasting at most 500 architectural USB
frames. Per target it reserves 16 motion commits, four other commits, 16
post-motion samples, four other post-commit samples, 16 changed samples, 34 periodic
samples, four unreadable samples, four duplicate notes, one target row and one
final row. The total is at most 800 rows. Motion and post-motion reserves cannot be
spent by idle/button-only traffic. Capture exhaustion increments explicit dropped
motion/other/sample/target counts; it never becomes a zero-motion claim. If a lane
is exhausted, periodic observations and the final row retain their own space.

Normal capture and snapshots use the existing OHCI region lock. Cold construction
precedes HostMouseBind and SDL service. A diagnostic-enabled warm USB reset uses
the existing injected region lock for the entire reset, including HID zero/rebind,
because the RPC input pthread remains active during Restart. Its final frame is
sampled before clearing the old OHCI clock. A refused locked callback still
performs the required device reset exactly once, marks the trace unavailable and
permanently stops attribution; it is not measured success. An accepted powered
port reset preserves the initialized sink binding while clearing HID guest state.
Ignored port-reset/disable requests do not create fake transport generations. DMA/exception paths only append fixed records: no allocation or stdio. Periodic SDL service
uses an exact OHCI lock pinned during cold registration, before HostMouseBind/SDL
publication. OHCI stays registered through observer exit; unrelated NVRAM region
append/remove does not change the pin. Polling reads no registry entries, count or
generation and never falls back to lookup. `MMIOBusTryPinnedRegion` returns
immediately for an absent or busy pin without
calling the observer. It copies at most 32 rows under that try-lock, releases it,
then prints, so it cannot block the SDL frontend behind CPU/DMA work. Exit also drains
remaining rows, so no additional input event is required. An unavailable exit
snapshot prints `UNMEASURED`, not success.

Final reasons are `window`, `superseded`, `untagged`, `mode`, `fallback`, `reset`,
`port`, `shutdown` or `reset-unavailable`. `raw_valid=0`, absent motion commits, dropped rows, or a
nonadvancing USB clock cannot establish lack of guest progress. A no-progress
comparison needs a positive actual motion commit, fresh subsequent valid samples
and an advancing observation window. No such live verdict is established here.

Focused offline checks are `test_native_pointer_trace` and `test_dev_usb_ohci` in
`SheepShaver/src/machine`, plus
`python3 SheepShaver/tools/tests/test_native_pointer_trace.py`. They cover actual route
sampling and deferred logging, one-use native provenance, unchanged/unreadable
post-commit samples, duplicate/source changes, independent budgets, exact DMA
failure/retry and noninterference with report bytes and guest mouse state. Live
native/SDL/guest acceptance and observer timing cost, including inactive branch
cost and enabled logger overhead, remain unmeasured until a fresh owned
trial records them. This is diagnostic work, not a pointer behavior fix.

Validation of this initial implementation: the native provenance/budget fixture,
actual OHCI report DMA tests (376 checks), unchanged HID tests (146 checks), host
input tests, NewWorld reset tests, MMIO pinned-lock lifetime/absence/busy tests (123 checks), and the actual
Unix route/sampler/deferred-logger fixture passed. The ordinary emulator linked
successfully as dirty-worktree compile feedback. That binary was not booted and
is not an accepted runtime candidate. The later reviewed `dbbea755` package was
built, hash-verified and used for the informed GUI J trial. Native trace data was
collected there. Analysis found that the first Unix click sent its button-down
while RawMouse was still at the previous target. A later successful motion
report left a five-pixel horizontal residual without another correction. A
second stationary click selected Unix. A completed USB report is not proof of
the coordinate at which the guest consumed its button event, and there was no
move-only counterfactual. Observer timing cost remains unmeasured. See the
[follow-up report](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md#informed-gui-save-trial-j).
No pointer behavior fix is included.

The later private `8f37d33e` candidate improved two first-click cases, but failed
two actual title-bar drags and is blocked for promotion. Its eight-target trace
budget exhausted during the first drag; per-row zero drop counts do not make
that gesture's final reports measured. Source review separately identified a
queued Down → Up-with-motion sequence without an intervening held-motion report.
See [trial M](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md#informed-combined-package-trial-m).
The candidate is not integrated, and neither its initial button guard nor a
successful USB transfer establishes the guest's consumed click coordinate.


The subsequent private `0b8f66f8` candidate added an intervening physical-held
motion report. Trial P still moved only 10 by 6 pixels without prepositioning,
and 147 by 80 after prepositioning, compared with BF5's calibrated 189 by 99.
A later document double-click also failed. Both owned guests shut down normally.
These are observed partial movements, not proof of correct guest-consumed event
positions. The candidate is rejected for promotion; all these pointer behavior
experiments remain outside the PR. See the [final wrap-up](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md#final-wrap-up-default-saved-vm-off-and-rejected-mouse-retest).
