# Guest mouse event order on Mac OS 9.2.2

December 26, 2026 follow-up to [issue 205](https://github.com/khawkins98/SheepStation/issues/205)
and the [prototype results](ISSUE-205-WAVES.md). The recommendation is to keep
the USB changes experimental. A device can preserve every button position in
its report stream while Mac OS still posts a mouse event at an old location.

## What the guest saw

Each standard run used eight immediate taps after a relative move of 300 by
200, four drags over that distance, one small tap, a click after a 400 ms
settling period and two stationary holds. Every trial began with an absolute
reset. Two standard runs per strategy are aggregated where available.

| Strategy | Tap at destination | Drag ending at destination | Median drag release in ms per timed run |
|---|---:|---:|---|
| Baseline | 0/16 | 0/8 | 2.7 to 5.8 |
| Queue only, timed control | 0/8 | 0/4 | 29.2 to 31.9 |
| Queue plus 34 ms hold | 16/16 | 8/8 | 55.4 to 58.4 and 63.4 to 66.0 |
| Queue plus cursor observation | 16/16 | 6/8 | 61.7 to 65.0 and 55.0 to 58.1 |

The baseline passed the stationary and deliberately delayed controls. The
first queue-only pilot got 6/8 taps and 2/4 drags right. The timed rerun
missed all twelve, so the queue alone is unreliable. The 34 ms setting
delays the button after movement drains. Its cost includes delivering the
movement and the next guest poll. In the adaptive arm, MTemp and RawMouse
had to agree on a changed position for 16 ms, subject to a 50 ms deadline.
On the repeat all 13 waits reported settling, yet two releases arrived early.

The larger test sent two 300 by 200 deltas in one burst. It also checked a
160 by 96 move, tap and immediate reversal. The reversal check requires
coincident button events beyond both the starting and returning coordinates
on each axis. The accelerated outbound destination is unknown.

| Strategy | Large taps | Large drags | Reversals | Median drag release in ms |
|---|---:|---:|---:|---:|
| Baseline | 0/3 | 0/3 | 0/6 | 5.2 to 8.5 |
| Queue plus 34 ms hold | 3/3 | 3/3 | 6/6 | 76.4 to 80.6 |
| Queue plus cursor observation | 3/3 | 3/3 | 6/6 | 68.9 to 72.9 |

The larger move can hit the 800 by 600 screen boundary. The adaptive arm
hit its deadline three times during this run. Clipping can conceal position
errors, which is why the unclipped 300 by 200 trials drive the decision.

## How to interpret the measurements

- Private clones of the W4 quake-control disk ran Mac OS 9.2.2, ROM
  v02.28, SheepStation Display, guest-controlled VM started, shared-memory
  console, USB configured and no button overflow. The runner checked the
  foreground process, DSErr and powerdown. Each run recorded 34 USB
  transitions including the initial Finder click. Use these results only
  for this medium and configuration.
- The guest app records the actual mouseDown and mouseUp EventRecord.where
  coordinates. Compare them with the same trial's final guest cursor, sampled
  twice. For drags also require the starting position and a held Button and
  StillDown. A quick tap can be released before its first event is dequeued.
- In timed runs, poll guest MBState after a confirmed hold. Bound the delay
  from issuing the host release to observing the up state using the last
  down and first up samples. The ranges above bracket the median of those
  intervals, rounded outwards. They include RPC and scheduling overhead.
  The holds run inside the USB experiment. They do not measure display
  latency or a physical mouse. Several isolated guests and a test gate ran
  concurrently. Small timing differences are inconclusive.
- The harness checked a single session lease around each burst. Checking it
  separately between movement and press let motion drain in a pilot. Two
  pilot sessions invalidated a console connection and one later run lost
  lease verification during teardown. Those runs were excluded. All runs
  in the tables completed the guest journal and shutdown checks.

## Shorter holds

Each shorter setting had at least one miss in the standard sequence. A
single run at each setting cannot identify a minimum safe delay.

| Hold | Taps | Drags | Median release in ms |
|---|---:|---:|---:|
| 24 ms | 6/8 | 2/4 | 39.8 to 42.9 |
| 28 ms | 8/8 | 3/4 | 50.0 to 53.0 |
| 30 ms | 7/8 | 4/4 | 52.9 to 55.6 |

The last confirmation ran one test guest alongside the ongoing regression
gate. The 34 ms hold again passed 8/8 taps and 4/4 drags with a median
release interval of 60.0 to 63.2 ms. Across the two earlier standard runs
and this confirmation the total is **24/24 immediate taps and 12/12 drags**.
The small samples and scheduling dependence do not establish that this
delay always works.

## Local review references

- Regression series at `c815a1276` on `review/205-regressions`.
- USB experiments at `ab6e30313` on `spike/205-settle`. The timing builds
  used binary SHA-256 prefixes `5bfdcc8256f7` and `205af1773763`, the latter
  after adding the shorter settings. The unmodified input build used
  `85d5d1b474db`. All used the same guest probe `38e1414aeace`.
- The review kit includes 224 trials across 14 measured runs. Two of
  these runs used the unmodified input path on the standard sequence.
  The ordered queue alone is a separate control. Pilot runs and the
  exploratory pre-click delay sweep are excluded from the CSV.
- The legacy ADB experiment is independent at `c25ecf844`.

## Reproduce

The local branch `spike/205-settle` contains both the experiments and the
guest probe. Build the emulator and the Retro68 `PointerOrder_APPL` target.
Use a prepared 9.2.2 system disk with VM enabled. The script creates a
private system clone and requires a fresh artifacts directory.

```sh
# From SheepShaver in the experimental tree
tools/ns-boot-lock.sh shared -- e2e/.venv/bin/python e2e/run_pointer_order.py \
  --system "$PREPARED_922_DISK" --probe "$POINTER_ORDER_BIN" \
  --artifacts-dir "$NEW_RUN_DIRECTORY" --time-release --delay-ms 34
```

Add `--stress` for the larger movement and reversal sequence. Choose
`--delay-ms adaptive` to test cursor agreement or `--delay-ms 0` for the
ordered queue alone. Zero still changes the input path. For baseline use
the probe and runner with an unmodified emulator and omit the delay
argument. The optional MBState measurement requires diagnostics. The
runner returns a nonzero exit on a position miss. Distinguish that outcome
from an incomplete journal, unconfirmed state or failed shutdown.

Do not ship the timing control on this evidence. The fixed hold applies
only when an edge is queued at the last movement report. Test a late press,
real captured pointer input at game frame rates, movement near screen
boundaries, button queue overflow and save/restore before revisiting it.
The adaptive state can mistake a stable intermediate point for the final
one. The experiment does not persist its transient timers in snapshots.

## Polling interval and late presses

On the separate `spike/205-poll` branch, start with the command above and
replace `--delay-ms 34` with `--delay-ms bridge --poll-ms 2`. Repeat with
`--stress` for two successive 300 by 200 moves and the reversal controls.
The diagnostic changes the advertised full-speed mouse interrupt interval.
The OHCI frame gaps between movement reports clustered at 8, 4, 2 and 1
frames for requests of 10, 4, 2 and 1 ms respectively. The 10 ms control
uses the experimental queue and hold too.

The initial pilot at `b00bf9a00` missed the small click at 1 ms. The guest
could consume the final movement report before the host queued the button.
At `c88f4f96` the bridge keeps the remainder of the same 34 ms window
available to a late button. A press cannot restart the timer. The late
path fired once in each of the four 1 ms runs.

Each row includes two standard and two stress runs on private W4
quake-control clones, Mac OS 9.2.2, ROM v02.28, guest-controlled VM
started, relative USB via RPC. We alternated 10 and 1 ms first, then 4
and 2 ms. Each cell gives the lower and upper bounds of the two per-run
median drag release times in milliseconds. Empty polls are whole-run OHCI
NAKs, including startup and idle time.

| Requested | Standard (4 drags each) | Stress (3 drags each) | OHCI NAKs per run |
|---|---|---|---:|
| 10 ms | 60.4 to 63.6, 54.0 to 56.8 | 76.8 to 79.9, 73.4 to 76.5 | 821 to 2,130 |
| 4 ms | 45.4 to 48.3, 45.0 to 48.1 | 50.4 to 53.7, 52.5 to 55.1 | 2,202 to 2,444 |
| 2 ms | 38.8 to 41.9, 42.1 to 45.0 | 42.3 to 45.1, 41.2 to 43.7 | 4,991 to 5,976 |
| 1 ms | 36.9 to 40.1, 35.3 to 38.0 | 36.4 to 39.4, 36.8 to 40.1 | 10,448 to 11,260 |

Each interval passed 64/64 positions in the four complete runs, including
22 immediate taps, 14 drags, 12 reversals and 16 controls. We retained an
additional failed 4 ms stress run (ms4b, 15/16). Trial 9 began at (352,599)
instead of (320,260). At the lower screen edge the reversal cannot show a
larger y coordinate. The scorer at `6b023479` rejects that setup on replay.
The replacement ms4c passed 16/16. The reset failure remains unexplained.
Stress endpoints can clip even with a correct reset.

Use 2 ms as the next physical capture candidate. It roughly halved the
empty polls observed at 1 ms while keeping both stress medians below 46 ms.
These counts cannot establish CPU cost. Measure CPU time per second at
idle and under matched motion, button timing in a game and actual hardware
capture before considering a default. The late window remains experimental
and shares the snapshot limitation above.
