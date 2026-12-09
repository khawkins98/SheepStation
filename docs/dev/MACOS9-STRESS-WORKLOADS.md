# Demanding Mac OS 9 / PowerPC software — a stress-test catalog (with sources)

> **Status:** 📗 Reference catalogue — stable, not actively curated ·
> **Created:** 2026-06-06 · **Updated:** 2026-12-08
>
> This is a stable reference catalogue, not a tracked worklist. It lists period-correct PowerPC
> Mac OS 9 software for the AltiVec/FP-under-real-software gap in [`TESTING.md`](../TESTING.md),
> prioritizing AltiVec use, CPU-bound execution without special hardware, and availability.
>
> The capability matrix includes unavailable 3D/OpenGL, FireWire, and 9.2.x targets as frontier
> markers. Record how far each gets — black screen → splash → menu → rendered frame → crash PC —
> rather than a pass/fail verdict. See
> [Capability matrix & stretch goals](#capability-matrix--stretch-goals-where-we-are-vs-where-we-could-go).
> _Markers: ✅ done · 🟡 in progress · ⏸ deferred · ☐ todo. Sources are community abandonware archives;
> software licensing is the user's call (same grey area as ROMs)._

## How to use this

Run each workload once with `NS_JIT_VERIFY=1`, the interpreter/JIT differential oracle, to catch
VR/FPR codegen bugs the harness misses. Prioritize AltiVec titles and run them under the B1 profiler
for hot-routine/HLE data.

### Hard emulator caveats (gate everything)
- **No 3D acceleration** (no RAVE/QuickDraw3D/OpenGL hardware) → OpenGL-only games are non-starters;
  software-renderer games and *offline* 3D render are fine.
- **No FireWire/DV capture** → video *capture* paths don't work, but *render/export from existing
  clips* does (camera-free).
- **No GPU video decode existed in this era** → all codec decode is CPU-bound, so all of it is valid.
- Several apps **need serial numbers** (flagged); distributed-compute clients **want internet** (flagged).

---

## ★ Best AltiVec picks (start here — these actually exercise the vector emit paths)

| Rank | Title / version | Why it's the pick | Download | Caveat |
|---|---|---|---|---|
| 1 | **AltiVec Fractal Carbon 1.3** (Dauger Research) | **Purpose-built AltiVec** Mandelbrot; **falls back to scalar on non-G4 → built-in A/B oracle.** No license, no network, no source media. The cleanest possible vector torture test. **Already installed + boot-validated** (renders live; CarbonLib 1.6 baked into the workload disk). | [daugerresearch.com/fractals/altivecfractalcarbon.shtml](https://daugerresearch.com/fractals/altivecfractalcarbon.shtml) | Needs a window (not headless); OS 8.5+/CarbonLib 1.2+. **Zero-friction.** |
| 1b | **Power Fractal 1.4.1, Carbon CFM** (Dauger Research) | Fractal Carbon's heavier sibling — numerically-intensive parallel fractal that **self-reports GigaFlops**, giving an **absolute throughput metric with real-PowerPC-hardware anchors** (G4/450 ≈ 1.5 GFLOPS, DPG5/2GHz ≈ 13.5 GFLOPS single-machine). Uses AltiVec when present, **computes correctly on single-CPU / non-vector** → runs on our 1-core guest. So "our JIT achieves N GFLOPS vs a real G4/450's 1.5" becomes a concrete, citable number. The **Carbon CFM** build runs on **OS 8.5+ with CarbonLib 1.2+** (we have 1.6). | [daugerresearch.com/fractals/powerfractal.shtml](https://daugerresearch.com/fractals/powerfractal.shtml) (160 kB) | MPI/cluster features irrelevant single-node; just needs the single-machine compute. Same install path as Fractal Carbon (host-side onto the apps disk). |
| 2 | **SoundJam MP Plus 2.5.x** / **iTunes 1.x** | **Confirmed AltiVec MP3 encode** ("Velocity Engine"); the app `TESTING.md` already names as the gold standard. Batch-encode = sustained vector DSP. | [Macintosh Garden](https://macintoshgarden.org/apps/soundjam) · [Macintosh Repository](https://www.macintoshrepository.org/2545-soundjam-mp) · [archive.org](https://archive.org/details/sound-jam-mp-plus-cd) | Needs a source audio file to encode. **Zero-friction otherwise.** iTunes 1.x inherited the same encoder. |
| 3 | **Photoshop 5.5 + Adobe "AltiVecCore" plug-in** | The historically famous AltiVec **"bake-off"**: Gaussian Blur (+48%), Lighting Effects (+187%) on G4. Big-radius blur on a large image = the canonical AltiVec stress action. | Plug-in: [Adobe ftpID=1028](https://supportdownloads.adobe.com/detail.jsp?ftpID=1028) · PS 5.x: [Macintosh Repository](https://www.macintoshrepository.org/117-adobe-photoshop-5-0-x) | **Needs serial** + the **separate AltiVecCore plug-in installed**. ⚠️ **PS 6.0 removed AltiVec**; PS 7 has it but needs OS 9.1+. |
| 4 | **Sorenson Video 3 encode** (via QuickTime 5.0.2 Pro / Cleaner 5) | **AltiVec video encode** — the heaviest sustained vector+FP workload of the era. | [Macintosh Repository – SV3](https://www.macintoshrepository.org/16443-sorenson-video-3) | QuickTime **Pro / Cleaner need a key**; needs a source `.mov`/`.dv` clip (no camera). |
| 5 | **LightWave 3D 7b render** (NewTek) | **7b explicitly added AltiVec render** (Macworld: up to ~87% faster). Renders to file = unattended. | [Macintosh Repository](https://www.macintoshrepository.org) (search "LightWave 7") | Dongle/serial historically; check the abandonware build. Render is CPU-only. |
| 6 | **distributed.net `dnetc` (classic Mac OS, AltiVec RC5)** | *The* OS 9 AltiVec distributed-compute icon — a hand-written AltiVec inner loop that runs flat-out indefinitely. Ideal infinite stress kernel. | ⚠️ **Hunt the archive** — the [official page](https://www.distributed.net/Download_clients) now serves only an OS X PPC build; the **classic OS 9 GUI client** must be found on archive.org / Mac Garden / Repository. | Wants internet to fetch/flush blocks (can buffer offline). **Highest value *if* the OS 9 binary is located.** |

---

## Scalar-FP backups (no AltiVec, but CPU-bound and easy to run)

| Title / version | Why | Download | Caveat |
|---|---|---|---|
| **POV-Ray 3.5 / 3.6 (Mac PPC)** | The classic FP raytracer; ships `benchmark.pov`; deterministic, **renders to file unattended.** Cleanest scalar-FP torture. | [Macintosh Repository](https://www.macintoshrepository.org/550-pov-ray-3-x) | **Stock Mac build is NOT AltiVec** (AltiVec was unofficial MegaPOV patches). Pure scalar FP. |
| **Mathematica 4.x** | Arbitrary-precision + dense linear algebra = brutal scalar FP; trivially scriptable to spin CPU. | [Macintosh Repository](https://www.macintoshrepository.org/705-mathematica-4) · [Macintosh Garden](https://macintoshgarden.org/apps/mathematica-4) | Needs activation/license. No AltiVec. |
| **N2MP3 / LAME (Mac) MP3 encode** | LAME-based scalar MP3 encode — heavy integer/FP. | [RareWares](https://www.rarewares.org/rrw/n2mp3.php) · [lame.sourceforge.io](https://lame.sourceforge.io/) | Scalar (no committed classic-era AltiVec LAME). |
| **GraphicConverter (4.x / 6.5 Classic)** | Batch-convert/filter large image sets = sustained scalar load. | [Macintosh Garden 6.5 Classic](https://macintoshgarden.org/apps/graphicconverter-65-classic) (free reg code on page) | Not AltiVec-marketed. |

---

## Media decode (all CPU-bound — no GPU decode existed)

| Title | Why | Download | Caveat |
|---|---|---|---|
| **QuickTime 5/6** + **Sorenson Video 3** / **MPEG-1** / **3ivx-DivX** clips | Software codec decode = steady FP/integer load; SV3 and MPEG-4 ASP (3ivx) are the heaviest. QT6 added some AltiVec decode paths. | QuickTime 6 on [Macintosh Repository](https://www.macintoshrepository.org); 3ivx/DivX components on [Macintosh Garden](https://macintoshgarden.org) | Verify OS 9 (not OS X) QuickTime components. Cinepak is *light* (baseline). |

## Video editing render (camera-free export = valid stress)

| Title | Why | Download | Caveat |
|---|---|---|---|
| **iMovie 2** (OS 9) | Effect/transition render + **"Export to QuickTime" is pure CPU** — confirmed to work **without a DV camera**. Apple cited iMovie as an early AltiVec adopter (partial). | [Macintosh Repository / Garden](https://www.macintoshrepository.org) (search "iMovie 2") | *Capture* needs FireWire (skip); render/export is the test. |
| **Final Cut Pro 1.2 / 2.0** (OS 9) | Timeline effects render-to-disk from existing clips = sustained FP/int (some AltiVec in 2.x). | [Macintosh Repository](https://www.macintoshrepository.org) ("Final Cut Pro 2") | **Needs serial**; capture needs FireWire (render path doesn't). |

## Games (software-renderer only — additions to the existing Marathon/Quake1 set)

| Title | Runs? | Why | Download |
|---|---|---|---|
| **Myth II: Soulblighter** | ✅ software renderer | large unit sim + terrain = CPU/FP, full-stack | [Macintosh Garden](https://macintoshgarden.org) ("Myth II") |
| **Tomb Raider 1 / 2** (Aspyr) | ✅ software mode | affine texture + transform/lighting on CPU | [Macintosh Garden](https://macintoshgarden.org/games/tomb-raider) (TR3 reportedly crashes SheepShaver — use TR1/TR2) |
| **Unreal Tournament (GOTY)** | ⚠️ verify | useful *only if* the Mac port ships the software renderer | [Macintosh Garden](https://macintoshgarden.org) |
| **Quake III, Tony Hawk, Oni** | 🌑 stretch | OpenGL/3D-HW oriented — can't run *today* (no 3D accel), but kept as **stretch-goal frontier markers** — see [Capability matrix & stretch goals](#capability-matrix--stretch-goals-where-we-are-vs-where-we-could-go) | [Macintosh Garden](https://macintoshgarden.org) |

## Benchmarks / diagnostics (repeatable scoring across JIT changes)

| Title | Use | Download |
|---|---|---|
| **MacBench 5.0** (Ziff-Davis) | CPU/FP/memory micro-suite (use the **processor/FP** subtests) | [Macintosh Repository](https://www.macintoshrepository.org/2337-macbench-5-0) |
| **Speedometer 4.0.2** | classic PPC CPU/FP benchmark (CPU/FP tests are the useful ones) | [Macintosh Repository](https://www.macintoshrepository.org/12926-speedometer-4-x) |
| **Photoshop 5.5 + AltiVecCore — Gaussian Blur / Lighting Effects** | the canonical repeatable **AltiVec** measurement | see AltiVec picks #3 above |

---

## Accuracy hedges (don't over-claim)
- **Official SETI@home = NO AltiVec** (architecture-agnostic; AltiVec SETI clients were OS X). Use only as a *scalar FP* load.
- **Panic Audion 3.0.2 Classic = scalar PPC on both encode and playback** (`default` and `MP3 - PMLAME` encode paths observed under `NS_JIT_SKIP_OPC=4` and true scalar `NS_CPU_MODEL=g3` vs. G4 AltiVec under `NS_ALTIVEC_FALLBACK_CENSUS=1` emit bit-identical MP3 and decoded PCM bytes (`max_abs_diff=0`), with zero G3 AltiVec hits after boot ready (`delta ready->shutdown altivec_total=0`) and G4 opcode-4 hits coming only from Mac OS 9 libraries/NK; keep SoundJam MP Plus 2.5.x / iTunes 2.0.4 for app-code AltiVec MP3 encode coverage).
- **POV-Ray stock Mac = NO AltiVec.** **Photoshop 6.0 = AltiVec removed** (5.5+plug-in and 7 have it).
- **Confirmed AltiVec renderers:** LightWave 7b. **Unconfirmed for their OS 9 builds (don't assume):**
  Cinema 4D, Carrara, Bryce, Strata, Infini-D.
- **Could not pin a live OS 9 download:** classic-Mac `dnetc` AltiVec client, classic-Mac MATLAB,
  classic Folding@home — flag for manual archive-hunting.
- Archive URLs drift — if a direct link rots, search the site (Macintosh Garden / Repository / archive.org).

## The three to actually try first (zero-friction)
1. **AltiVec Fractal Carbon** — AltiVec, built-in scalar oracle, no license/network/media.
2. **SoundJam MP** — AltiVec MP3 encode (just needs a source audio file).
3. **POV-Ray 3.6** — scalar-FP, ships its own benchmark scene, renders unattended.

## Capability matrix & stretch goals (where we are vs. where we could go)

These unavailable titles are frontier markers. Record reach with the e2e exit, heartbeat
(`jNK/jDR/jRAM`), HOT-PC/trace-ring crash PC, and `NS_JIT_VERIFY` divergence result.

**Frontier legend (record the best reached, with date + build):**
`🌑 won't launch` → `🌒 launches, immediate quit` → `🌓 splash/menu` → `🌔 runs, one frame/op` →
`🌕 playable/usable` (graduates out of this section into the runnable tables above).

| Aspirational target | Blocked by (today) | Current frontier — *measure & record* | What would unlock it |
|---|---|---|---|
| **Quake III Arena** | No synthetic guest-OpenGL bridge (the bounded host OpenGL PM4 sink still requires stock ATI PM4 input) | ⏸ **[#888](https://github.com/khawkins98/NewSheep/issues/888) deferred, not run:** synthetic API HLE is a separate future-mode decision, so an OpenGL-only result would not qualify the authentic PM4 route. | A distinct guest-3D bridge mode with its own engine identity, selector, disabled-route proof, and workload gates; or software GL. |
| **Tony Hawk Pro Skater, Oni** | Same — HW-3D oriented | ❓ untested — likely 🌒 | Same 3D bridge. |
| **Unreal Tournament (Mac)** | *Maybe* runnable — needs verification the Mac port ships a software renderer | ❓ untested — if software-render exists → could be 🌕 (graduates up); if OpenGL-only → 🌑 | Confirm the renderer; if software, it joins the runnable games. |
| **iMovie / FCP — *capture* path** | No FireWire/DV hardware | 🌓 app runs, capture greyed/errors (render/export already works — see above) | A **virtual DV source** (feed a `.dv` clip as if from a camera). Niche; render path already covers the CPU stress. |
| **9.2.x-only software** (latest QuickTime, newer apps) | Exact-ROM/media support boundary | One verified 9.2.1 baseline; additional exact identities are admitted | Recheck against [`newworld-boot/SUPPORTED-ROMS.md`](../newworld-boot/SUPPORTED-ROMS.md) and record the application boundary. |
| **DVD Player / MPEG-2** | No DVD drive/decoder modeled | 🌑 | DVD device + MPEG-2 decode path. Low priority. |
| **G5 / 64-bit-heavy AltiVec apps** | JIT 64-bit RA coherence gap (P1a) + no G5 machine profile; G5 ran OS 9 only in Classic anyway | 🌑 / N/A | The PPC64 path (P1a fix) — mostly moot for OS 9. |

**Broader 3D reach:** host Metal/OpenGL renderers sit below the authentic Rage128Ps PM4 decoder;
they do not provide guest OpenGL/RAVE. OpenGL-only titles remain 🌑/🌒. [#888](https://github.com/khawkins98/NewSheep/issues/888) defers that separate
product mode pending its own identity, lifecycle, and workload evidence; do not use Quake III to
grade the PM4 hybrid.

Runnable AltiVec/FP titles measure correctness now; frontier rows measure reach over time. Update
each run with `(date, build, how-far, crash-PC)`.

## Measured Mac OS 9.2.2 workloads

### Panic Audion 3.0.2 Classic (`#3536`)

Automated scalar/CFM MP3 encoding workload built over `GuestSession` + `UiDriver` + `JourneyRunner` in `SheepShaver/e2e/run_audion_workload.py` (profile `newworld-e2e-v0228`, extracting and host-decoding the guest MP3 via HFS+ + `afinfo` / `afconvert`).

- **Staged proprietary media (local `/Users/Shared/macemu/workloads/audion/`):**
  - `Audion_3.0.2_9.sit.bin`: `2,283,648` B, `sha256=8e17da25a8e43372b074659392d12a050f61e9a3407e5aaa8d6e6a682e037264`
  - `audion-302-disc.img`: `13,604,864` B, `sha256=81ba115fb81fd63227c0d5af9b37ec63ce28063f73557e2e19583c5c638faf20`
  - `audion-fixture-30s.aiff`: `5,292,054` B, `sha256=ad32163b8c6d4881831ada077713611b8b763e1a4a9fec88e5bc9594874ee908`
- **How to run:**
  ```sh
  SheepShaver/tools/ns-boot-lock.sh shared -- SheepShaver/e2e/.venv/bin/python \
    SheepShaver/e2e/run_audion_workload.py --encoder default --altivec on
  ```
  - Pass `--cpu-model g3` (`NS_CPU_MODEL=g3`, requires `#3626` / `#3638`) for true scalar G3 execution on `v02.28` (`[CPU-MODEL] model=g3 pvr=0x00080000 of_node=/cpus/PowerPC,750@0`); `--altivec off` alone only toggles OldWorld `'ppcf'` Gestalt injection.
  - Pass `--skip-opc4` for the opcode-4 C++ interpreter differential oracle (`NS_JIT_SKIP_OPC=4`).
  - Pass `--encoder pmlame` to select `Tools -> Console -> Encoders… -> MP3 - PMLAME`.
  - Pass `--verify-playback` to relaunch Audion cleanly after encoding (avoiding Audion's upstream `Encoding Progress` `qd.thePort` dangling-port Error Type 3 bug, reproduced identically under QEMU `mac99`) and stream/score both `audion-fixture-30s.aiff` and the freshly encoded MP3 via `[AUDIO-OUT]`.
- **Measured arms on `6c6a934ca` (2026-12-01, encode-only, after PR `#3572` `read_popup_live` unmapped CDEF containment):**
  - **Default NEON JIT** (`--encoder default --altivec on`, `emu_pid=48396`, `start=1796098927`): `PASS (exit=0)`, `encode_wall_s=5.101s` (`298` ticks), MP3 `480,697` B (`sha256=8f273caea0f07c72cebdb075057c6ca3857b4ed680a4b5ffe7f20734c1904c16`), decoded WAV `5,303,296` B (`sha256=bde65e8115b3d46a4a4c75dc386c53b0f927eb3542a7c3704310dbdee0009528`), `dserr=clean`, `powerdown=True`, `[ALTIVEC-CENSUS]` delta ready->shutdown `altivec_total=175140` (`unknown_op4=0`, 12 OS-library `first_pc`s).
  - **Default `--skip-opc4` oracle** (`--encoder default --skip-opc4`, `emu_pid=49673`, `start=1796099010`): `PASS (exit=0)`, `encode_wall_s=6.304s` (`373` ticks), bit-identical MP3 and decoded WAV SHA-256s, `dserr=clean`, `powerdown=True`, `[ALTIVEC-CENSUS]` delta ready->shutdown `altivec_total=3663745` (`33` distinct forms, `unknown_op4=0`, all `first_pc`s in OS libraries).
  - **PMLAME NEON JIT** (`--encoder pmlame --altivec on`, `emu_pid=50995`, `start=1796099099`): `PASS (exit=0)`, `encode_wall_s=6.528s` (`383` ticks), MP3 `481,114` B (`sha256=be5cdd99ec139d0d7a68228d69ea55bc40e2ab348390bd60daf098d625516cc8`), decoded WAV `5,303,296` B (`sha256=3c082ca85e36b88f031aa2647d78c49944dec0dac859588ef9d852bb0f61ba1a`), `dserr=clean`, `powerdown=True`, `[ALTIVEC-CENSUS]` delta ready->shutdown `altivec_total=297011` (`unknown_op4=0`).
- **Measured `--verify-playback` arms (`#3573`, `2026-12-02`, AWACS `completionRtn` `'NSAC'` refill/re-wrap + post-encode relaunch + `Control` menu boundary fix; retained under `/Users/Shared/macemu/dumps/awacs-mp3-final-*-20261202/`):**
  - **Default NEON JIT** (`--verify-playback`, `emu_pid=68573`, `start=1796183504`): `PASS (exit=0)`, `encode_wall_s=7.474s` (`443` ticks), MP3 `480,697` B (`sha256=8480e1a892bc1308ba32c68467c85312391016ac3878ef294c5793809e59b34c`), WAV `5,303,296` B (`sha256=45cfc52a205456fb24e35d2585d864fd6f60760ae37b819348e9cef2c6081f1b`), `aiff_audio_receipt=PASS` (`burst=1`, `src_frames=770902`, `peak=26757`), `audio_receipt=PASS` (`burst=2`, `src_frames=817816`, `peak=26673`), `[AUDIO-AWACS-REFILL] wrappers=1 wrapped=5 yielded=295 empty=0 completion_wrapped=5 completion_calls=298`, `dserr=clean`, `vm-on(guest-controlled, started)`, `[JIT-FASTPATH] state=LIVE`, `powerdown=True`.
  - **Default `--skip-opc4` oracle** (`--verify-playback --skip-opc4`, `emu_pid=81497`, `start=1796183709`): `PASS (exit=0)`, `encode_wall_s=6.66s` (`393` ticks), MP3 `480,697` B (`sha256=8f273caea0f07c72cebdb075057c6ca3857b4ed680a4b5ffe7f20734c1904c16`), WAV `5,303,296` B (`sha256=bde65e8115b3d46a4a4c75dc386c53b0f927eb3542a7c3704310dbdee0009528`), `aiff_audio_receipt=PASS` (`burst=1`, `src_frames=770902`, `peak=26757`), `audio_receipt=PASS` (`burst=2`, `src_frames=812303`, `peak=26673`), `[AUDIO-AWACS-REFILL] wrappers=1 wrapped=5 yielded=294 empty=0 completion_wrapped=5 completion_calls=297`, `dserr=clean`, `[JIT-FASTPATH] state=LIVE`, `powerdown=True`.
  - **PMLAME NEON JIT** (`--encoder pmlame --verify-playback`, `emu_pid=94908`, `start=1796183896`): `PASS (exit=0)`, `encode_wall_s=7.072s` (`417` ticks), MP3 `481,114` B (`sha256=be5cdd99ec139d0d7a68228d69ea55bc40e2ab348390bd60daf098d625516cc8`), WAV `5,303,296` B (`sha256=3c082ca85e36b88f031aa2647d78c49944dec0dac859588ef9d852bb0f61ba1a`), `aiff_audio_receipt=PASS` (`burst=1`, `src_frames=770902`, `peak=26757`), `audio_receipt=PASS` (`burst=2`, `src_frames=814042`, `peak=26755`), `[AUDIO-AWACS-REFILL] wrappers=1 wrapped=5 yielded=295 empty=0 completion_wrapped=5 completion_calls=298`, `dserr=clean`, `[JIT-FASTPATH] state=LIVE`, `powerdown=True`.
- **Measured `#3536` Phase 2 G3 scalar (`--cpu-model g3`) vs. G4 AltiVec (`--cpu-model g4`) oracle on `a21afa50f0` (`2026-12-02`, `--verify-playback` + `SDL_AUDIODRIVER=disk`; binary `sha256=f34b7c976569e67be82f3637431389ec0ad0dd532e01332349b5ccdc1a9426ed`, `macho-loaded-v1:065cd07a371be89e56a0e83ade9e6d88a52048abcc31ba0d7b18764eafab0af7`; retained under `/Users/Shared/macemu/dumps/i3536-audion-oracle-20261202/`):**
  - **Default G4 AltiVec (`--encoder default --cpu-model g4`):** `emu_pid=10904`, `start=1796213730`, `rundir=/tmp/ss-slots/slot1/runs/20261202-131530.10464`, `PASS (exit=0)`, `dserr=clean`, `powerdown=True`, `[JIT-FASTPATH] state=LIVE`, `[CPU-MODEL] model=g4 pvr=0x000c0000 of_node=/cpus/PowerPC,G4@0`, `[FORCE_AV] features=0x0000003b vectorBit(0x10)=SET`, `encode_wall_s=7.495s` (`443` ticks), MP3 `480,697` B (`sha256=8f273caea0f07c72cebdb075057c6ca3857b4ed680a4b5ffe7f20734c1904c16`), decoded WAV `5,303,296` B (`sha256=bde65e8115b3d46a4a4c75dc386c53b0f927eb3542a7c3704310dbdee0009528`, `wav_nonzero_frames=1,323,598`, top FFT peaks `[110, 164, 221, 277, 328]` Hz matching `audion-fixture-30s.aiff`), `[ALTIVEC-CENSUS]` delta ready->shutdown `altivec_total=414,244` (`unknown_op4=0`, 13 OS-library/NK forms), `aiff_audio_receipt=PASS` (`burst=1`, `src_frames=770,902`, `peak=26757`), `audio_receipt=PASS` (`burst=2`, `src_frames=817,815`, `peak=26673`), `[AUDIO-AWACS-REFILL] wrappers=1 wrapped=5 dropped=0 yielded=295 empty=0 completion_wrapped=5 completion_calls=298`, `[AUDIO-OUT] when=exit frames=7,584,768 out_nonsilent=1,598,851 bursts=3 audible_bursts=3 driver=sdl3`, `audio.pcm` `1,599,899` nonzero frames (`nonzero_rms=6643.77`).
  - **Default G3 scalar (`--encoder default --cpu-model g3`):** `2/2` (`1/2` `arm2` passed `encode_aiff` at `6.967s`/`412` ticks before failing `verify_aiff_playback` with `[CUDA-STALL] transport wedged`; `2/2` `arm2b` `emu_pid=30846`, `start=1796213926`, `rundir=/tmp/ss-slots/slot0/runs/20261202-131846.30530` `PASS (exit=0)`), `dserr=clean`, `powerdown=True`, `[JIT-FASTPATH] state=LIVE`, `[CPU-MODEL] model=g3 pvr=0x00080000 of_node=/cpus/PowerPC,750@0`, `[FORCE_AV] features=0x00000003 vectorBit(0x10)=clear`, `encode_wall_s=7.365s` (`429` ticks), **bit-identical** MP3 (`sha256=8f273caea0f07c72cebdb075057c6ca3857b4ed680a4b5ffe7f20734c1904c16`) and decoded WAV (`sha256=bde65e8115b3d46a4a4c75dc386c53b0f927eb3542a7c3704310dbdee0009528`, `max_abs_diff=0`, `rms_diff=0.0`), `[ALTIVEC-CENSUS]` `ready=2`/`shutdown=2`/`exit=2` (`delta ready->shutdown altivec_total=0`, `unknown_op4=0`; `[EXC] PROGRAM` #1/#2 only on NK `lvewx`/`stvewx` probe `00f113dc`/`00f113e4`), `aiff_audio_receipt=PASS` (`burst=1`, `src_frames=770,902`, `peak=26757`), `audio_receipt=PASS` (`burst=2`, `src_frames=839,859`, `peak=26673`), `[AUDIO-AWACS-REFILL] wrappers=1 wrapped=5 dropped=0 yielded=299 empty=0 completion_wrapped=5 completion_calls=302`, `[AUDIO-OUT] when=exit frames=7,550,976 out_nonsilent=1,620,895 peak=26757 bursts=3 audible_bursts=3 driver=sdl3`, `audio.pcm` `1,621,947` nonzero frames (`nonzero_rms=6657.12`).
  - **PMLAME G4 AltiVec (`--encoder pmlame --cpu-model g4`):** `emu_pid=47211`, `start=1796214130`, `rundir=/tmp/ss-slots/slot0/runs/20261202-132210.46898`, `PASS (exit=0)`, `dserr=clean`, `powerdown=True`, `[JIT-FASTPATH] state=LIVE`, `[CPU-MODEL] model=g4 pvr=0x000c0000 of_node=/cpus/PowerPC,G4@0`, `[FORCE_AV] features=0x0000003b vectorBit(0x10)=SET`, `encode_wall_s=7.122s` (`418` ticks), MP3 `481,114` B (`sha256=be5cdd99ec139d0d7a68228d69ea55bc40e2ab348390bd60daf098d625516cc8`), decoded WAV `5,303,296` B (`sha256=3c082ca85e36b88f031aa2647d78c49944dec0dac859588ef9d852bb0f61ba1a`, `wav_nonzero_frames=1,323,020`, top FFT peaks `[110, 164, 221, 277, 328]` Hz), `[ALTIVEC-CENSUS]` delta ready->shutdown `altivec_total=536,768` (`unknown_op4=0`, 15 OS-library/NK forms), `aiff_audio_receipt=PASS` (`burst=1`, `src_frames=770,902`, `peak=26757`), `audio_receipt=PASS` (`burst=2`, `src_frames=842,748`, `peak=26755`), `[AUDIO-AWACS-REFILL] wrappers=1 wrapped=5 dropped=0 yielded=300 empty=0 completion_wrapped=5 completion_calls=303`, `[AUDIO-OUT] when=exit frames=9,388,032 out_nonsilent=1,623,784 peak=26757 bursts=3 audible_bursts=3 driver=sdl3`, `audio.pcm` `1,624,768` nonzero frames (`nonzero_rms=6661.09`).
  - **PMLAME G3 scalar (`--encoder pmlame --cpu-model g3`):** `2/2` (`1/2` `arm4` `emu_pid=65313`, `start=1796214367` produced bit-identical MP3/WAV at `7.592s`/`448` ticks with `delta altivec_total=0`, `dserr=clean`, `powerdown=True`, and audible AIFF+MP3 playback `bursts=2` `out_nonsilent=2,371,353`, exiting `1` because AIFF burst 1 played all `1,322,101` frames past `play_end_line=6259`; `2/2` `arm4b` `emu_pid=90794`, `start=1796214677`, `rundir=/tmp/ss-slots/slot1/runs/20261202-133117.90531` `PASS (exit=0)`), `dserr=clean`, `powerdown=True`, `[JIT-FASTPATH] state=LIVE`, `[CPU-MODEL] model=g3 pvr=0x00080000 of_node=/cpus/PowerPC,750@0`, `[FORCE_AV] features=0x00000003 vectorBit(0x10)=clear`, `encode_wall_s=7.692s` (`452` ticks), **bit-identical** MP3 (`sha256=be5cdd99ec139d0d7a68228d69ea55bc40e2ab348390bd60daf098d625516cc8`) and decoded WAV (`sha256=3c082ca85e36b88f031aa2647d78c49944dec0dac859588ef9d852bb0f61ba1a`, `max_abs_diff=0`, `rms_diff=0.0`), `[ALTIVEC-CENSUS]` `ready=2`/`shutdown=2`/`exit=2` (`delta ready->shutdown altivec_total=0`, `unknown_op4=0`), `aiff_audio_receipt=PASS` (`burst=1`, `src_frames=770,902`, `peak=26757`), `audio_receipt=PASS` (`burst=2`, `src_frames=838,389`, `peak=26755`), `[AUDIO-AWACS-REFILL] wrappers=1 wrapped=5 dropped=0 yielded=299 empty=0 completion_wrapped=5 completion_calls=302`, `[AUDIO-OUT] when=exit frames=9,509,888 out_nonsilent=1,619,425 peak=26757 bursts=3 audible_bursts=3 driver=sdl3`, `audio.pcm` `1,620,408` nonzero frames (`nonzero_rms=6662.49`).
  - **Phase 2 conclusion:** SoundJam MP Plus 2.5.x / iTunes 2.0.4 (Mac OS 9) remain the target for app-code AltiVec MP3 encoding (`#3536` Phase 2 confirmed Panic Audion 3.0.2 Classic is scalar-only on both encode and playback; proceeding with iTunes 2.0.4 / SoundJam MP Plus 2.5.x next is warranted).

### AltiVec Fractal Carbon 1.3 + CarbonLib 1.6 (`#3579`)

Genuine application-code AltiVec + CarbonLib 1.6 + `RPC_METHOD_UI_SNAPSHOT` (`id=17`) + Wave 2c region OCR (`sse2e.ocr`) workload built over `sse2e/app_runner.py` in [`SheepShaver/e2e/run_fractal_carbon_workload.py`](../../SheepShaver/e2e/run_fractal_carbon_workload.py) (profile `newworld-e2e-v0228`, host-staging `altivecfractalcarbon.hqx` into a `FractalCarbon` ATAPI `.img` and upgrading `System Folder/Extensions/CarbonLib` on the private `disk-apps-922` clone to `1.6.0` before boot).

- **Local assets verified:**
  - `altivecfractalcarbon.hqx` -> `AltiVec Fractal Carbon 1.3` (`106,539` B, `sha256=ad1cb5b22eb8d9c2549e5b1d3f9d87fec1887285380c0148786316b7fcd0f6c5`; unpacked binary `503` opcode-4 words)
  - `CarbonLib_1.6_extension.bin` -> `CarbonLib 1.6.0` (`INIT/cbon`, data fork `3,521,150` B `sha256=839c4b7a1c0796caf87834e23f880a692ff64c4fcb01fc34f8dace6d407bd7d6`, rsrc fork `602,351` B)
- **How to run:**
  ```sh
  SheepShaver/tools/ns-boot-lock.sh shared -- SheepShaver/e2e/.venv/bin/python \
    SheepShaver/e2e/run_fractal_carbon_workload.py --shared-slot
  ```
  - Pass `--skip-opc4` for the opcode-4 C++ interpreter oracle (`NS_JIT_SKIP_OPC=4`).
  - Pass `--cpu-model g3` (`NS_CPU_MODEL=g3`, requires `#3599`) for the G3 scalar arm.
- **Measured `v02.28` arms (`2026-12-02`, retained under `/Users/Shared/macemu/dumps/v0228-fractal-carbon-20261202/`):**
  - **Arm 1 — Default G4 NEON JIT** (`emu_pid=52602`, `start=1796179128`): `PASS (exit=0)`, `Elapsed Time: 11.0 seconds - Achieving 1221.6 MegaFlops` (`render_wall_s=17.201s`), fractal canvas `(4, 42, 636, 440)` `sha256=bcbc5cad5ee391e01240ead3ecff49eaf6b4e24748a46d16ab1e2f29b43fc098`, `rpcCensus` `COMPLETE` (`5` processes including `AltiVec Fractal Carbon` `64645046`), `aboutDialogText` `COMPLETE` (`Parallel Fractal Code Demonstration` / `by Dean Dauger` / `http://daugerresearch.com/`), Wave 2c OCR title & About `confirmed=True`, `[VM-STATE] vm-on(guest-controlled, started)`, `[JIT-FASTPATH] state=LIVE`, `[ALTIVEC-CENSUS]` delta ready->shutdown `altivec_total=438366101` (`explicit=438328598`, `unknown_op4=0`; app PCs `0f75d418` `vnmsubfp`, `0f75d464` `vcmpgtfp`, `0f75daf0` `vlogefp`).
  - **Arm 2 — G4 `NS_JIT_SKIP_OPC=4` C++ interpreter oracle** (`emu_pid=54177`, `start=1796179196`): `PASS (exit=0)`, `Elapsed Time: 90.8 seconds - Achieving 148.6 MegaFlops` (`render_wall_s=97.139s`), **bit-identical fractal canvas** `sha256=bcbc5cad5ee391e01240ead3ecff49eaf6b4e24748a46d16ab1e2f29b43fc098` (**8.25x** guest-reported AltiVec NEON JIT speedup over opcode-4 interpreter), `rpcCensus` & `aboutDialogText` & Wave 2c OCR `COMPLETE`/`confirmed=True`, `[ALTIVEC-CENSUS]` delta ready->shutdown `altivec_total=2968897783` (`explicit=439013800`, `native_forced=2529814856`, `unknown_op4=0`; app PCs `0f75d0dc` `vmaddfp`, `0f75d418` `vnmsubfp`, `0f75d1f0` `vsubfp`, `0f75d2a4` `vcmpgtfp`).
  - **Arm 3 — `--cpu-model g3` (`NS_CPU_MODEL=g3`, paired on `#3599` commit `1f4730c6`, `emu_pid=60730`, `start=1796179472`):** `PASS (exit=0)`, `Elapsed Time: 336.6 seconds - Achieving 42.3 MegaFlops` (`render_wall_s=236.329s`, **30.6x** guest-elapsed / **28.9x** MegaFlops speedup for G4 NEON JIT over G3 scalar), fractal canvas `sha256=1825b3eec542d5035ac498bf875f71a6435534e6bc5340f2e678a0483df0a86b` (visually equivalent Mandelbrot render via IEEE-754 double scalar FPU loop vs float32 `vlogefp`/`vnmsubfp` AltiVec smooth coloring), `[CPU-MODEL] model=g3 pvr=0x00080000 of_node=/cpus/PowerPC,750@0`, `[EXC] PROGRAM delivered #1: srr0=00f113dc word=7c00488e -> entry=00f14b80`, `[FORCE_AV] features=0x00000003 vectorBit(0x10)=clear`, `rpcCensus` & `aboutDialogText` & Wave 2c OCR `COMPLETE`/`confirmed=True`, `[ALTIVEC-CENSUS]` `ready=2`/`shutdown=2`/`exit=2` (`delta=0`, `unknown_op4=0`), clean `POWERDOWN`.

### Initial G4 `vnmsubfp` qualification

The ARM64 JIT lowers VA XO 47 with one fused binary32 difference and a separate sign
inversion. It shares the ternary VSCR[NJ] and input-NaN handling with `vmaddfp`.
`make -C SheepShaver test-vnmsubfp-fused` checks all four output lanes and the VSCR
in paired native and forced-interpreter runs. Its dispatch witness checks the emitted
fused sequence at the target PC and an executed interpreter bridge in the control.
Both routes inherit host rounding changes from scalar FPSCR writes. This is
interpreter parity, with a known difference from the manual's fixed nearest
rounding. The focused gate exercises all four rounding modes and both NJ modes,
including ties, exact cancellation and directed overflow and underflow.

The initial results below are precommit qualification for `1ae7bdd62df3` on
base `8ac82dc5d97a`, loaded build
`macho-loaded-v1:fc188ecde21e204de673829647a62296926107e8b5cf0919a471409466a3ea81`.
The original order was control 1, native 1, native 2, control 2, then the
opcode-4 oracle. This matrix isolates VA XO 47 before the two additional lowerings.

**VERIFIED, iTunes 2.0.4.** Two exclusive pairs used the same G4 JIT build based on
`8ac82dc5d97a`, Mac OS 9.2.2 ROM v02.28, 256 MiB Coherent Memory, guest VM started,
and private clones of the same installed `disk-apps-922` seed. iTunes encoded the
30-second Audion fixture at 160 kbps. Both pairs used the lightweight phase ledger
with the fast path live. The control set only `NS_JIT_SKIP_VAO=47`. A separate
`NS_JIT_SKIP_OPC=4` run provided the interpreter oracle.

| Encode window | Pair 1, control → native | Pair 2, control → native |
|---|---:|---:|
| `vnmsubfp` interpreter bridges | 46,250,207 → 0 | 46,250,191 → 0 |
| `vrsqrtefp` interpreter bridges | 25,789,356 → 25,789,357 | 25,789,345 → 25,789,353 |
| `vrefp` interpreter bridges | 267,032 → 267,032 | 267,032 → 267,032 |
| Observed total interpreter bridge decrease | 46,337,769 | 46,274,718 |
| Host instructions retired | 181.69B → 146.17B | 181.48B → 146.71B |
| Encode wall time | 8.67 s → 7.50 s | 9.00 s → 8.15 s |

Both pairs and the interpreter oracle emitted identical MP3 and decoded WAV files,
with clean DSErr and powerdown. One-minute host load ranged from 1.95 to 2.65
and five-minute load from 2.65 to 3.12 across the paired phase endpoints.
The completion poll took roughly 0.6 s per
sample, which limits the precision of the observed 0.85–1.16 s latency differences.
The maintainer-local receipts are under `/Users/Shared/macemu/dumps/vnmsubfp-3828-VoEh1M/`.

**VERIFIED, AltiVec Fractal Carbon 1.3.** Two exclusive pairs used the same build,
ROM v02.28, 256 MiB Coherent Memory, guest VM started, and private clones of the
installed `disk-apps-922` seed with CarbonLib 1.6. The phase ledger measured
from the app launch request through the first completed render title.

| Render window | Pair 1, control → native | Pair 2, control → native |
|---|---:|---:|
| `vnmsubfp` interpreter bridges | 218,952,720 → 0 | 218,952,705 → 0 |
| `vcmpgtfp` interpreter bridges | 218,753,493 → 218,753,479 | 218,753,475 → 218,753,481 |
| `vlogefp` interpreter bridges | 337,812 → 337,814 | 337,812 → 337,812 |
| Observed total interpreter bridge decrease | 218,968,371 | 219,510,475 |
| Host instructions retired | 376.98B → 213.58B | 376.97B → 212.81B |
| Driver launch-to-return wall time | 17.57 s → 13.51 s | 17.53 s → 12.40 s |
| Guest-reported render time | 10.6 s → 5.8 s | 10.6 s → 5.8 s |

Both pairs and the forced opcode-4 oracle produced canvas SHA-256
`bcbc5cad5ee391e01240ead3ecff49eaf6b4e24748a46d16ab1e2f29b43fc098` with clean
DSErr and powerdown. One-minute host load ranged from 2.20 to 2.97 and
five-minute load from 2.60 to 2.77 across the paired phase endpoints. The driver
wall interval includes Finder/UI activity, polling and the phase start/stop RPCs
and receipt writes. The guest title values are independent. The render-title poll
was scheduled every 0.5 s.

### Expanded G4 vector FP lowering

The expanded build adds non-record `vcmpgtfp` (VX XO 710) and `vrsqrtefp`
(VX XO 330). The comparison applies the shared VSCR[NJ] source flush before A
lanes are compared with B lanes by `FCMGT`. Unordered or equal lanes produce zero,
and `vcmpgtfp.` still runs through the interpreter for its CR6 update.
`vrsqrtefp` follows the interpreter's binary32 square root and binary32 division,
including the rounded intermediate. Its NJ source flush retains the sign of
zero and the finite nonzero reciprocal roots stay in the normal range.
Run `make -C SheepShaver test-vnmsubfp-fused test-vcmpgtfp-native test-vrsqrtefp-native`
for independent exact-result and executed-route checks. The expanded exact-route
receipts are from Apple M5 on macOS. Their FPSCR readback covers the seeded
rounding mode and zero initial exception flags.

Both expanded workloads ran on an Apple M5 with macOS 27.0 using loaded build
`macho-loaded-v1:207dca3679896461ff047c70330f68d1c6f58bc849e061cc88ac3328c0aaa0d1`
from base `1ae7bdd62df3`. Both used the lightweight phase ledger, ROM v02.28,
256 MiB Coherent Memory and Mac OS 9.2.2 with guest VM started. Exclusive order
for each workload was control 1, native 1, control 2, native 2, then the
`vnmsubfp`-only work-count sample and the forced opcode-4 correctness oracle.

**VERIFIED, expanded iTunes 2.0.4.** Each arm used a private clone of the
same installed seed and encoded the same 30-second Audion fixture at 160 kbps.

| Encode window | Pair 1, all three off → on | Pair 2, all three off → on |
|---|---:|---:|
| `vnmsubfp` bridges | 46,250,182 → 0 | 46,250,197 → 0 |
| `vrsqrtefp` bridges | 25,789,346 → 0 | 25,789,353 → 0 |
| Observed total bridge decrease | 72,131,130 | 72,110,127 |
| Host instructions retired | 181.36B → 130.13B | 181.58B → 130.45B |
| Choose-to-completion wall time | 9.15 s → 7.69 s | 8.89 s → 7.51 s |

Across paired phase endpoints, one-minute load ranged from 1.89 to 3.48
and five-minute load from 2.29 to 2.86. Median completion-poll intervals
ranged from 0.60 s to 0.63 s across the four paired arms.
The `vnmsubfp`-only arm had 25,789,360 reciprocal square root bridges and
retired 146.25B host instructions. All six arms used the live fast path and
produced the same MP3 and decoded WAV as the original qualification, including
the forced opcode-4 oracle. DSErr and powerdown were clean.

**VERIFIED, expanded Fractal Carbon 1.3.** Each arm used a private clone of the
same installed CarbonLib 1.6 seed.

| Render window | Pair 1, all three off → on | Pair 2, all three off → on |
|---|---:|---:|
| `vnmsubfp` bridges | 218,952,720 → 0 | 218,952,728 → 0 |
| Non-record `vcmpgtfp` bridges | 218,753,522 → 0 | 218,753,507 → 0 |
| Observed total bridge decrease | 438,267,138 | 437,661,043 |
| Host instructions retired | 378.16B → 89.66B | 377.26B → 88.48B |
| Host wall time from applied start to title | 17.48 s → 8.45 s | 17.29 s → 8.34 s |
| Driver launch-to-return wall time | 18.15 s → 9.12 s | 17.96 s → 9.01 s |
| Guest-reported render time | 10.9 s → 2.3 s | 11.0 s → 2.3 s |

The `vnmsubfp`-only arm had 218,753,482 comparison bridges and retired 213.34B
host instructions. All six arms used the live fast path and produced the same
canvas as the original qualification, including the forced opcode-4 oracle.
DSErr and powerdown were clean. Across the paired endpoints, one-minute load
ranged from 3.02 to 3.79 and five-minute load from 3.19 to 3.39. The host
wall window ends before the stop RPC and its receipt writes. The title
poll was scheduled every 0.5 s.

The maintainer-local expanded receipts and per-arm summaries are under
`/Users/Shared/macemu/dumps/altivec-fp-3828-rn0fB6/`.

#### Running equivalent phase measurements

Use the `newworld-e2e-v0228` profile, G4, 256 MiB Coherent Memory, and an
installed Mac OS 9.2.2 seed with guest VM started. Keep each writable image
private and start each arm from a fresh clone of the same stopped seed. Match the
loaded build ID from the slot launch receipt and bind each driver's live
emulator PID, start and run directory to the boot and shutdown receipts.
Use `ns-boot-lock.sh exclusive --measurement` with `NS_JIT_PHASE_LEDGER=1` and
`NS_ALTIVEC_FALLBACK_CENSUS=1`. Require the fast path's `LIVE` exit receipt.

- **iTunes 2.0.4:** Use the installed app and the same 30-second Audion AIFF.
  At 160 kbps MP3, start the phase immediately before Choose. Require a live
  conversion banner and stop at the first observation of the completed second
  song, with a 1:00 total time and the conversion banner cleared. Check the
  extracted MP3 and its non-silent decoded WAV.
- **AltiVec Fractal Carbon 1.3:** Use the same app disc, CarbonLib 1.6 and the
  installed system seed. Start before the Finder launch action and stop at the
  first elapsed-time/MegaFlops title. Hash the raw RGB canvas cropped to
  `(4, 42, 636, 440)`. Keep the title-reported time distinct from host timestamps.
- **Routes and scoring:** The expanded control sets `NS_JIT_SKIP_VAO=47` and
  `NS_JIT_SKIP_VXO=330,710`. The expanded native arm uses the default routes.
  For the single `vnmsubfp`-only work-count sample, set `NS_JIT_SKIP_VXO=330,710`
  and leave `NS_JIT_SKIP_VAO` unset. A separate `NS_JIT_SKIP_OPC=4` run checks
  output parity. Join census samples to
  the CPU-applied profile START and STOP epochs, require valid host retired
  instruction samples and reconcile complete ranked counts before treating
  an absent form as zero. Require exact output parity, clean DSErr and Cuda
  powerdown. Compare elapsed time within the same load and sampling context.

| Input or output identity | SHA-256 |
|---|---|
| iTunes stopped installed seed | `a871ff4d643418cce5d7a3a04aa1cc3168b377689d7418066797960bf88bd73f` |
| iTunes staged ATAPI disc | `56edebc459459f1882d7ab8066f2f3b1594e30cb5b6408ee90f68f457c54bf50` |
| Audion AIFF fixture | `ad32163b8c6d4881831ada077713611b8b763e1a4a9fec88e5bc9594874ee908` |
| iTunes MP3 output | `d8d3cbd0e53aa4b3951c18e09e2759a8c001af6c7ccd46332d7c9971171d9682` |
| iTunes decoded WAV | `0fca44df7196a92878e2ce80edaec080fa176d653486deaf3f2e684098304d81` |
| Fractal stopped CarbonLib 1.6 seed | `634509be4ca51a684e560ddf5d79ee84a91e18868a4cf3e58e357a104fdf5a9b` |
| Fractal staged ATAPI disc | `5fbab0fb7c21fd123e96e21fdea597ab2750327fd2e3b115c95c46f5efb0f577` |
| Fractal RGB canvas output | `bcbc5cad5ee391e01240ead3ecff49eaf6b4e24748a46d16ab1e2f29b43fc098` |

### iMovie 2.0.1 signed halfword AltiVec

The iMovie 2.0.1 workload uses a five-second, 149-frame NTSC DV fixture on a
single-clip timeline. Import the raw DV stream, then choose File → Export
Movie → QuickTime → CD-ROM Movie, Medium. The installed app requires a display
of at least 800 × 600. The runs used 1024 × 768. A playback profile matched the
hot signed halfword instructions to QuickTime Authoring. This supplies the
fixed-input video workload for [#3828](https://github.com/khawkins98/NewSheep/issues/3828).

The ARM64 JIT lowers `vmhraddshs`, `vsubshs`, and `vaddshs` with sticky
VSCR[SAT] preserved. For `vmhraddshs`, it rounds the widened product, adds
the accumulator and then clamps. The existing arithmetic matrices verify
the lanes, rounding ties, aliases, VSCR and CR through the native and forced
interpreter routes.

The Apple M5 measurements used the working diff on `78ec70c0`, loaded build
`macho-loaded-v1:8a53540cb349b6cadf80edf0047f49a7b4dfbee79adb7f1e744d0279fcb9375e`,
the G4 model, Mac OS 9.2.2, ROM `v02.28`, 256 MiB Coherent Memory, and guest
VM started. Each arm used a private clone of the same installed disk with
the saved project. The run order was control, native, native, control, then
the forced opcode-4 oracle.

| Pair | Target interpreter calls, control → native | CPU-thread host instructions retired, decrease | Save to visible completion, control → native |
|---|---:|---:|---:|
| 1 | 36,848,424 → 10 | 21.15 billion | 7.81 s → 7.16 s |
| 2 | 36,848,706 → 2 | 21.80 billion | 7.93 s → 7.40 s |

For the targeted control, set `NS_JIT_SKIP_VXO=832,1856` and
`NS_JIT_SKIP_VAO=33`. The reference run sets `NS_JIT_SKIP_OPC=4`.
Use the native defaults for the other arms. Capture retired instructions and
fallback deltas from the acknowledged START and STOP epochs with
`NS_JIT_PHASE_LEDGER=1` and `NS_ALTIVEC_FALLBACK_CENSUS=1`. Record Save and
the first visible return to the timeline after the export screen. The
completion polling brackets were 0.64–0.70 s. The retired instruction window
also includes the completion checks before the stop request.

All five arms powered down with clean DSErrCode. The 75 encoded H.263 video
frames and stereo IMA ADPCM packets matched the forced opcode-4 reference.
Decoded video and audio hashes also matched after a complete decode.
The synthetic source SHA-256 is
`a4e23e9b9d536d9b1a67f47067843a207a31c997598ec64d91a39ab1f4b64026`.
The maintainer-local receipts, launch records, and exact action and scoring
scripts are under `/Users/Shared/macemu/dumps/imovie-sat.mDkrH4/`.

#### Cross-emulator parity and `clock-frequency` (`--cpuclock`)

SheepStation previously defaulted to `CPUClockSpeed = 100 MHz` in the Open
Firmware device tree (`SheepShaver/src/Unix/main_unix.cpp`), whereas QEMU 11.0.2
(`-M mac99 -cpu G4`) advertises a faster G4 clock. On the same byte-for-byte
saved iMovie project (`seed` SHA-256
`fa17eb592566ef763a1604363f88a53fd8796a74b12e139e8d0de558311ac75e`), QuickTime
downgraded horizontal DV/export quality at 100 MHz on both G4 (`361,848` bytes)
and G3 (`359,320` bytes, `altivec_total=2` boot probes only, `53.62 dB` PSNR vs
100 MHz G4 vs `25.71 dB` vs QEMU). Setting `--cpuclock 400` or `--cpuclock 900`
eliminated the horizontal ringing and produced a **396,520-byte** QuickTime
movie whose encoded H.263 video stream (`d1c755a6eb848217c6b1f1d61e7d47d60981b76e7b06bdfb5a4af76c99833228`),
decoded video (`936139d107869cb9dfc53019c7750fc2a3500e048d44d3e4018e30f383669aab`),
and decoded audio (`4a3cc0df47a5752b051d8130b380fc68aac35492955ee756e8a47797e73badca`)
matched QEMU 11.0.2 byte-for-byte across native JIT, targeted control, and the
forced opcode-4 oracle (Mac OS 9.2.2 `v02.28`, 256 MiB Coherent Memory, guest VM
started, `1024 × 768`, clean `DSErrCode` and powerdown).

SheepStation now defaults `CPUClockSpeed` to **900 MHz** while keeping the
`PowerMac3,1` `100 MHz` system bus and `25 MHz` timebase fixed (including across
manual `cpuclock` / `--cpuclock` overrides clamped to `100–2000 MHz`, also
configurable in SheepStation → Mac Settings → Advanced → Processor). Re-testing
with `TimebaseSpeed` held constant at `25 MHz` confirmed `CPUClockSpeed` alone
is the switch: default 900 MHz (`default-900-tb25`, `6.41 s / 7.06 s`) matched
QEMU 11.0.2 byte-for-byte (`396,520` bytes, `d1c755a6eb848217`), while manual
`--cpuclock 100` (`manual-100-tb25`, `6.33 s / 6.98 s`) reproduced the legacy
100 MHz output (`361,848` bytes, `073a9b7c3d225fbd`).

| Arm (`--cpuclock` / emulator) | Target fallbacks | CPU-thread host instructions retired | Save to last dark / first bright | 5-minute load before / after | Encoded H.263 SHA-256 (prefix) |
|---|---:|---:|---:|---:|---|
| QEMU 11.0.2 (`-M mac99 -cpu G4`) | n/a | unmeasured | 6.20 s / 6.64 s | 2.25 / 2.24 | `d1c755a6eb848217` |
| SheepStation G4 native (`--cpuclock 900`) | 5 | 167.85 billion | 6.54 s / 7.20 s | 2.08 / 2.07 | `d1c755a6eb848217` |
| SheepStation G4 native (`--cpuclock 400`) | 4 | 165.93 billion | 6.87 s / 7.55 s | 1.85 / 1.90 | `d1c755a6eb848217` |
| SheepStation G4 control (`--cpuclock 900`, `NS_JIT_SKIP_VXO=832,1856 NS_JIT_SKIP_VAO=33`) | 36,848,751 | 186.49 billion | 7.80 s / 8.50 s | 2.12 / 2.21 | `d1c755a6eb848217` |
| SheepStation G4 oracle (`--cpuclock 900`, `NS_JIT_SKIP_OPC=4`) | 36,856,806 | 530.07 billion | 23.21 s / 23.91 s | 2.31 / 2.37 | `d1c755a6eb848217` |

These single-run clock-matched checks live under `/Users/Shared/macemu/dumps/imovie-diag-diff/`
and pair with the QEMU run under `/Users/Shared/macemu/dumps/imovie-qemu.Ixi4Nb/`.
QEMU's guest VM state was unmeasured, and completion polling used VNC on QEMU
vs native shared-memory capture (~0.66–0.70 s cadence) on SheepStation.

#### QEMU 11.0.2 vs. SheepStation iTunes 2.0.4 (160 kbps MP3)

Running QEMU 11.0.2 (`qemu-system-ppc -M mac99 -m 256 -cpu G4 -g 640x480x32`) on
a private clone of the stopped installed iTunes 2.0.4 seed
(`a871ff4d643418cce5d7a3a04aa1cc3168b377689d7418066797960bf88bd73f`) plus the
staged ATAPI fixture disc
(`56edebc459459f1882d7ab8066f2f3b1594e30cb5b6408ee90f68f457c54bf50`) under
`ns-boot-lock.sh exclusive --measurement` produced a `603,433`-byte MP3 file
(`mp3_sha256`: `dc44a68c8b2b8f369ddd9d660c292e2dbc521f74c605f3dbbdb684b6841b7dfe`;
decoded 16-bit WAV `5,307,904` bytes, `wav_sha256`:
`895b09ad71500b5942d8adeee80f30bb12de75c806a8fb90190e5c379ff1df1f`).

| Arm / emulator | MP3 size (B) | Last converting / complete | Poll bracket | 1m / 5m host load (start → stop) | Container / PCM vs SheepStation (`d8d3cbd0...`) |
|---|---:|---:|---:|---:|---|
| QEMU 11.0.2 (`-M mac99 -cpu G4`) | 603,433 | 11.342 s / 11.656 s | 0.314 s | `2.03/2.42` → `2.02/2.41` | Exact size, ID3 `0..2094` & `2094..2561` match; diverges at byte `2562`, decoded PCM `SNR = 55.27 dB`, max abs diff `89/32767` (root cause unverified) |
| SheepStation Stage 2 G4 native (Track 1+2 mean of 2) | 603,433 | 3.743 s / 4.323 s | 0.580 s | `1.67/1.82` → `1.78/1.89` | Byte-identical across all SheepStation native, control, and forced-interpreter oracle arms (`d8d3cbd0...` / `0fca44df...`) |

All SheepStation arms (Stage 1, Stage 2, controls, and forced scalar-FP oracle
`NS_JIT_SKIP_OPC=59,63`) matched `d8d3cbd0e53aa4b3951c18e09e2759a8c001af6c7ccd46332d7c9971171d9682`
(MP3) and `0fca44df7196a92878e2ce80edaec080fa176d653486deaf3f2e684098304d81` (WAV)
byte-for-byte. The QEMU timing and container/PCM comparison receipts live under
`/Users/Shared/macemu/dumps/pr8-campaign/itunes-qemu/`.

### Native scalar FP and RAM indirect dispatch / VR register caching

Two follow-up tracks landed on `khawkins98/altivec-vnmsubfp` (`G4`, 900 MHz
default / 25 MHz TB, Mac OS 9.2.2 `v02.28`, 256 MiB Coherent Memory, guest VM
started, `NS_JIT_PHASE_LEDGER=1` and `NS_ALTIVEC_FALLBACK_CENSUS=1` under
`ns-boot-lock.sh exclusive --measurement`):

- **Stage 1 — Track 1 (`6c5c8926`, binary SHA-256 `42d30ecf9e6c94d36a40866f26480dc150c2330410412aede977a317306a6f24`, loaded build `macho-loaded-v1:6e4018ac2599aa9438b4348ccddddeae592618186b1bdf914ae29d37aa32be16`):**
  Native ARM64 lowering for non-record scalar FP (`Rc==0`, opcodes 59 & 63)
  with cold-path `ns_jit_fp_slow_tramp` (`NS_JIT_SCALAR_FP=0` opts out;
  `NS_JIT_SKIP_OPC=59,63` provides the forced-interpreter oracle).
- **Stage 2 — Track 1 + Track 2 (`d34d18c2`, binary SHA-256 `4f479902a6c5ec1b0691c932b2438c5d8a926d77ce0567f847510d0900d37035`, loaded build `macho-loaded-v1:a0da909f44c37a6d3bf8df7a640ed1eaebae41ac009ce88bd95fecbac469ce3b`):**
  Adds RAM-target `bcctr` jump-cache lowering (`NS_JIT_JUMP_CACHE_RAM_BCCTR=0`
  opts out) and intra-block 8-slot LRU VR register allocation on `V24..V31`
  (`NS_JIT_VR_RA=0` opts out).

**VERIFIED, iMovie 2.0.1 (`1024 × 768`, 5 s NTSC DV → CD-ROM Movie Medium H.263, Stage 1 & Stage 2):**
Every arm below powered down cleanly with `DSErrCode` clean, live fast path
(`state=LIVE`), and byte-for-byte parity with QEMU 11.0.2 (`396,520` B, raw
H.263 `d1c755a6eb848217...`, decoded video `936139d1...`, decoded audio `4a3cc0df...`).

| Stage & arm | Env toggles | Interpreter bridges | Host insns retired | Save → last dark / first bright (black-screen) | 1m / 5m load (before → after) |
|---|---|---:|---:|---:|---|
| Stage 1 `control-1` | `NS_JIT_SCALAR_FP=0` | 88,288,004 | 184.44B | 10.119 s / 10.837 s (6.872 s) | `2.66/2.65` → `3.12/2.75` |
| Stage 1 `native-1` | default | 15,540,622 | 110.42B | 6.171 s / 6.909 s (3.784 s) | `2.54/2.65` → `2.68/2.67` |
| Stage 1 `control-2` | `NS_JIT_SCALAR_FP=0` | 88,975,105 | 155.44B | 8.378 s / 9.088 s (5.247 s) | `2.85/2.71` → `2.88/2.72` |
| Stage 1 `native-2` | default | 15,257,415 | 108.20B | 6.268 s / 7.111 s (3.906 s) | `2.35/2.60` → `2.24/2.57` |
| Stage 1 `oracle` | `NS_JIT_SKIP_OPC=59,63` | 90,482,633 | 162.56B | 7.599 s / 8.289 s (5.056 s) | `2.35/2.57` → `2.37/2.57` |
| Stage 2 `control-all` | `NS_JIT_SCALAR_FP=0`, `RAM_BCCTR=0`, `VR_RA=0` | 89,924,001 | 159.23B | 7.413 s / 8.062 s (4.707 s) | `1.80/1.99` → `1.90/2.01` |
| Stage 2 `control-t2-1` | `RAM_BCCTR=0`, `VR_RA=0` | 16,291,476 | 109.39B | 4.438 s / 5.086 s (2.539 s) | `2.77/2.29` → `2.71/2.28` |
| Stage 2 `native-1` | default (Track 1+2) | 12,055,683 | 110.71B | 4.415 s / 5.041 s (2.532 s) | `1.87/2.13` → `1.80/2.11` |
| Stage 2 `control-t2-2` | `RAM_BCCTR=0`, `VR_RA=0` | 18,279,065 | 114.54B | 5.032 s / 5.655 s (3.143 s) | `1.77/2.06` → `2.10/2.13` |
| Stage 2 `native-2` | default (Track 1+2) | 12,190,983 | 107.38B | 4.625 s / 5.248 s (2.717 s) | `1.79/2.03` → `1.80/2.03` |
| Stage 2 `oracle` | `NS_JIT_SKIP_OPC=59,63` | 87,727,266 | 165.34B | 7.331 s / 7.980 s (4.725 s) | `1.47/1.88` → `1.70/1.92` |

In Stage 2 native iMovie runs, `[JIT-ILOOKUP]` `miss_range` dropped from `47.98M` /
`49.79M` (`control-t2-1/2`) to `4.79M` / `4.85M`, while `[JIT-ILOOKUP-RAM]` `hits`
rose from `223.19M` / `227.01M` to `300.42M` / `301.24M`.

**VERIFIED, iTunes 2.0.4 (30 s AIFF → 160 kbps MP3, Stage 1 & Stage 2):**
Every arm powered down cleanly with `DSErrCode` clean, live fast path (`state=LIVE`),
and byte-identical MP3 (`d8d3cbd0...`) and WAV (`0fca44df...`).

| Stage & arm | Env toggles | Interpreter bridges | Host insns retired | Last converting / complete (poll) | 1m / 5m load (start → stop) |
|---|---|---:|---:|---:|---|
| Stage 1 `control-1` | `NS_JIT_SCALAR_FP=0` | 117,278,226 | 129.99B | 6.756 s / 7.333 s (0.577 s) | `1.83/2.34` → `1.77/2.32` |
| Stage 1 `native-1` | default | 2,638,025 | 59.39B | 3.761 s / 4.361 s (0.600 s) | `2.73/2.64` → `2.59/2.61` |
| Stage 1 `control-2` | `NS_JIT_SCALAR_FP=0` | 117,289,232 | 130.29B | 6.779 s / 7.361 s (0.582 s) | `2.23/2.51` → `2.83/2.62` |
| Stage 1 `native-2` | default | 2,644,776 | 59.45B | 3.722 s / 4.312 s (0.590 s) | `1.81/2.37` → `1.91/2.38` |
| Stage 1 `oracle` | `NS_JIT_SKIP_OPC=59,63` | 121,220,063 | 132.36B | 6.709 s / 7.295 s (0.586 s) | `1.78/2.22` → `1.80/2.22` |
| Stage 2 `control-all` | `NS_JIT_SCALAR_FP=0`, `RAM_BCCTR=0`, `VR_RA=0` | 117,293,226 | 130.32B | 6.746 s / 7.322 s (0.576 s) | `1.20/1.68` → `1.19/1.66` |
| Stage 2 `control-t2-1` | `RAM_BCCTR=0`, `VR_RA=0` | 2,650,405 | 59.36B | 3.834 s / 4.428 s (0.594 s) | `1.87/1.87` → `1.96/1.89` |
| Stage 2 `native-1` | default (Track 1+2) | 2,070,252 | 62.56B | 3.721 s / 4.312 s (0.591 s) | `1.67/1.82` → `1.61/1.81` |
| Stage 2 `control-t2-2` | `RAM_BCCTR=0`, `VR_RA=0` | 2,641,883 | 59.70B | 3.731 s / 4.318 s (0.587 s) | `1.44/1.73` → `1.32/1.70` |
| Stage 2 `native-2` | default (Track 1+2) | 1,981,608 | 60.48B | 3.764 s / 4.333 s (0.569 s) | `1.84/1.90` → `1.78/1.89` |
| Stage 2 `oracle` | `NS_JIT_SKIP_OPC=59,63` | 120,514,106 | 132.83B | 6.733 s / 7.324 s (0.590 s) | `2.56/1.95` → `3.17/2.10` |

**VERIFIED, AltiVec Fractal Carbon 1.3 (Stage 2 `native-1`):**
Spot-check on combined build `4f479902...` (`macho-loaded-v1:a0da909f...`) reported
`Elapsed Time: 2.3 seconds - Achieving 5744.2 MegaFlops`, driver window
`8.233 s` (`renderWallS = 8.827 s`), `94,629,258,818` retired instructions,
`2,492,547` interpreter bridges, exact canvas SHA-256 `bcbc5cad...`, clean `DSErr`,
clean powerdown, `state=LIVE` (load1 `1.91 → 1.93`, load5 `1.87 → 1.87`).

Campaign scripts and receipts live under `/Users/Shared/macemu/dumps/pr8-campaign/`
(`stage1-imovie`, `stage1-itunes`, `stage2-imovie`, `stage2-itunes`, `stage2-fractal`,
`itunes-qemu`), invoked with `NS_SLOT_BINARY=.../SheepShaver/src/Unix/SheepShaver`
via `imovie_bench.py`, `itunes_bench.py`, and `fractal_bench.py` under
`ns-boot-lock.sh exclusive --measurement`.

### Stage 3 & Stage 4: Remaining H.263 AltiVec Ops, MMIO/Dispatch Trims, and Opt-In Fixed-Disk ATA MWDMA

Three further commits landed on `khawkins98/altivec-vnmsubfp`:

- **Stage 3 (`b7d19f6f` + `f0602384`, binary SHA-256 `0c4425c05d7781145c127118cf56da13724a17e0c4e7f7b9cfcb541b9abe1f41`):**
  1. Lowered the top 8 remaining iMovie 2.0.1 H.263 AltiVec ops to ARM64 NEON with exact sticky `VSCR[SAT]` and VR RA compatibility: `vmsumshs` (`4/41`), `vmhaddshs` (`4/32`), `vmladduhm` (`4/34`), `vpkshus` (`4/270`), `vpkswss` (`4/462`), `vavgub` (`4/1026`), `vsum4shs` (`4/1608`), and `vsum2sws` (`4/1672`).
  2. Trimmed steady-state 16-bit ATA PIO and dispatch overhead surfaced by a passive Mach cycle profile of Stage 2 iMovie (`/Users/Shared/macemu/dumps/ata-pio-cycle-profile-20261209-000438/REPORT.md`): refcount-gated `MMIOAccessPC` push/pop on the 16-bit direct-guarded path, added inline call-site guards on `ns_vm_selector_census_observe` while preserving its `static inline` signature, split slow diagnostic paths out of `ata_bus_read`/`ata_bus_write`, made `AtaRead`'s mid-sector FIFO hit a frameless leaf, and skipped `idle_streak` writes in `region_read` when `read_is_idle == NULL`.
- **Stage 4 (`8b24206e`, binary SHA-256 `39e798bd1c769697182085cf5c1eb8d201ca0fc49a19e8edd12262bdd3355912`):**
  Fixed the Apple DBDMA `reqCount == 0` (65,536-byte) decoding bug in `dev_dbdma.cpp` and added opt-in fixed-disk KeyLargo ATA MWDMA (`NS_M18_ATA_DISK_DMA=1`, default OFF `0`): `IDENTIFY` MWDMA0–2 advertisement, `SET FEATURES` `0x20..0x22`, `READ DMA` (`0xC8`/`0xC9`), `WRITE DMA` (`0xCA`/`0xCB`) with atomic 128 KiB staged write commits, shared-bus ATA+ATAPI DMA coexistence, and 181 unit checks in `test_dev_ata_disk_dma`.

**VERIFIED, Stage 3 & Stage 4 iMovie 2.0.1 (`1024 × 768`, 5 s NTSC DV → CD-ROM Movie Medium H.263):**
Every arm below powered down cleanly (`exit_code=0`, `DSErrCode` clean, `vm_started=true`, `state=LIVE`, zero `[ATA-ERR]` / `[ATA-DBDMA]` failures) and matched QEMU 11.0.2 byte-for-byte (`396,520` B, raw H.263 `d1c755a6eb848217...`). Offline `ns_hfs_disk_receipt.py` confirmed clean HFS+ volume structure after both Stage 4 MWDMA runs.

| Stage & arm | Binary / toggles | Bridges (AltiVec) | Host insns retired (CPU) | Save → last dark / first bright (black-screen) | ATA MMIO reads / KCalls |
|---|---|---:|---:|---:|---:|
| Stage 3 `control-no8av` | `0c4425c0`, skip 8 new AV ops | 12,819,578 (5,567,769) | 111.07B (`5.38 s`) | 4.293 s / 4.899 s (2.458 s) | 9,993,162 / 1,635,839 |
| Stage 3 `native-1` | `0c4425c0`, default (PIO) | 7,876,647 (35,783) | 111.61B (`5.49 s`) | 4.318 s / 4.952 s (2.465 s) | 9,993,162 / 1,795,096 |
| Stage 3 `native-2` | `0c4425c0`, default (PIO) | 7,464,139 (35,283) | 108.32B (`5.34 s`) | 4.302 s / 4.920 s (2.464 s) | 9,993,120 / 1,678,781 |
| Disk-DMA proto `pio-control` | `abe2871f`, `NS_M18_ATA_DISK_DMA=0` | 11,481,020 (5,566,580) | 112.86B (`5.41 s`) | 4.298 s / 4.934 s (2.455 s) | 9,976,693 / 1,658,086 |
| Disk-DMA proto `mwdma-1` | `abe2871f`, `NS_M18_ATA_DISK_DMA=1` (load `1.72`) | 11,076,204 (5,566,464) | 91.27B (`4.24 s`) | **3.091 s / 3.722 s (1.246 s)** | **1,918 / 1,082,987** |
| Disk-DMA proto `mwdma-2` | `abe2871f`, `NS_M18_ATA_DISK_DMA=1` (load `3.10`) | 11,077,039 (5,566,527) | 95.79B (`5.35 s`) | 4.095 s / 4.787 s (2.014 s) | 1,956 / 1,195,681 |
| Stage 4 `pio-1` | `39e798bd`, `NS_M18_ATA_DISK_DMA=0` | 6,872,518 (36,411) | 105.82B (`5.84 s`) | 4.655 s / 5.297 s (2.634 s) | 9,993,160 / 1,521,731 |
| Stage 4 `mwdma-1` | `39e798bd`, `NS_M18_ATA_DISK_DMA=1` | **5,261,307 (36,903)** | **89.62B** (`5.96 s`) | 4.689 s / 5.390 s (2.314 s) | **1,966 / 1,123,248** |
| Stage 4 `mwdma-2` | `39e798bd`, `NS_M18_ATA_DISK_DMA=1` | **5,229,220 (35,819)** | **90.06B** (`5.87 s`) | 4.619 s / 5.351 s (2.393 s) | **1,966 / 1,111,746** |

Why fixed-disk MWDMA cut retired instructions by **~15–21B (-15% to -19%)** even though direct ATA PIO (`c.mmio_ata_non_io` + `gen.ata_pio_loop` + `gen.sync_io_trampoline` + `stub.mmio_thunk`) was only `4.96%` of active Mach-sampled cycles: PIO raised one OpenPIC IRQ per 512-byte sector (~39.3k IRQs during export), cascading into **~400k–575k extra NanoKernel KCalls (-27% to -35%)** and 68k Deferred Task work that landed in `gen.nk_kcall` (`13.63%`) and `gen.68k_arena` (`13.52%`).

**VERIFIED, Stage 3 & Stage 4 iTunes 2.0.4 (30 s AIFF → 160 kbps MP3) & Fractal Carbon 1.3:**
- **Stage 3 iTunes (`0c4425c0`, PIO disk + ATAPI DMA):** `native-1` `59.65B` (`2.51 s` CPU, `1.94M` bridges, `3.735 s / 4.305 s` wall); `native-2` `60.19B` (`2.56 s` CPU, `1.98M` bridges, `3.732 s / 4.306 s` wall); both exact MP3 (`d8d3cbd0...`) and WAV (`0fca44df...`) parity.
- **Stage 4 iTunes shared-bus coexistence (`39e798bd`, `NS_M18_ATA_DISK_DMA=1` + `NS_M18_ATAPI_DMA=1`):** `58.85B` retired insns (`2.58 s` CPU, `1.81M` bridges, `3.793 s / 4.373 s` wall), `read_dma=7471`, `write_dma=445`, `63.9 MB` across `33,495` DBDMA descriptors with `0` errors/failures, exact MP3 & WAV parity.
- **Stage 3 Fractal Carbon 1.3 (`0c4425c0`) vs. QEMU 11.0.2 (`-M mac99 -m 256 -cpu G4`):** SheepStation `Elapsed Time: 2.2 seconds - Achieving 6089.7 MegaFlops` (`renderWallS = 8.969 s`, exact canvas SHA-256 `bcbc5cad...`) vs. QEMU 11.0.2 `Elapsed Time: 34.8 seconds - Achieving 387.7 MegaFlops` (`/Users/Shared/macemu/dumps/pr8-campaign/fractal-qemu-1/render-134.png`, **`~15.8×` faster**, 100% pixel-identical across all 251,441 non-cursor canvas pixels).

**VERIFIED, Mac OS 9.2.2 Clean Install + Same-PID Restart + Installed-Target VM-On Qualification (`7a52c22a`, binary SHA-256 `244aace9...`, receipts under `/Users/Shared/macemu/dumps/pr8-disk-dma-qual/run-20261209-081803/`):**
- Full Mac OS 9.2.2 Universal clean install onto fresh 2 GiB Drive Setup-preformatted targets (`sheep media create --preformat-from`), Startup Disk selection, same-PID Restart (`gen1_same_pid=true`), Setup Assistant quit, and clean CUDA Powerdown (`rc=0`, `JIT-FASTPATH LIVE`, `0` `[ATA-ERR]` / `berr` / `disk_dma_aborts` / DBDMA failures):
  - **PIO (`NS_M18_ATA_DISK_DMA=0`):** copy phase `81.97 s` (`46.62 s` CPU), Gen 1 boot `16.28 s` (`1060` ticks), total `1,289.66 B` retired insns (`77.75 s` CPU), `110.10 M` bridges, `1,452,513` KCalls, `1,895,386` external IRQs, `199.89 M` Gen 0 / `31.74 M` Gen 1 ATA MMIO ops, `337,948,160` bytes written.
  - **MWDMA (`NS_M18_ATA_DISK_DMA=1`):** copy phase **`69.65 s` (`32.76 s` CPU, `-15.0%` wall / `-29.7%` CPU)**, Gen 1 boot **`14.52 s` (`904` ticks, `-10.8%` wall)**, total **`954.51 B` retired insns (`-26.0%`, `63.34 s` CPU)**, **`62.83 M` bridges (`-42.9%`)**, **`609,876` KCalls (`-58.0%`)**, **`244,696` external IRQs (`-87.1%`)**, **`959.6 k` Gen 0 / `215.7 k` Gen 1 ATA MMIO ops (`-99.5%`)**, exact **`337,948,160` bytes written**.
  - **Offline HFS+ comparison (`ns_hfs_disk_receipt.py`):** `volumeCounterDelta` all `0` (`fileCount`, `folderCount`, `freeBlocks`, `nextAllocation`, `nextCatalogID`), `VM Storage` (`278,921,216 B` at block `103998`) unchanged, `99.93%` of 657,313 written sectors identical (only 472 timestamp/catalog/prefs sectors differ).
  - **Default-ON promotion:** Following clean install + same-PID Restart + installed-target VM-on verification (`run_installed_target_check.py`, `vm-on(guest-controlled, started)`), `NS_M18_ATA_DISK_DMA` (`ATA_DISK_DMA_DEFAULT`) is promoted to **default ON** (`NS_M18_ATA_DISK_DMA=0` or **Mac Settings → Advanced → Storage bus** selects PIO rollback). Images initialized with Apple Drive Setup (`Apple_Driver_ATA`) negotiate MWDMA2 automatically; synthetic disks carrying `SheepShaver/tools/ata-driver/atadisk.s` remain on PIO (`0x20`/`0x30`) until `atadisk.s` is taught DMA.

## Roadmap ties
- **A2/A3** (AltiVec correctness + "AltiVec under real software"): the AltiVec picks are the in-the-wild
  validation path — run under `NS_JIT_VERIFY`.
- **A5-V** (`NS_JIT_VERIFY`-under-E2E): these are the workloads to drive in that nightly gate.
- **B1 profiler / HLE**: same workloads under the profiler surface hot AltiVec/FP routines (HLE candidates).
- **Concurrency** (`SheepShaver/docs/CONCURRENCY-MODEL.md`): the multicore-fragile titles (Royal Flush,
  The Dig, A-Train — see `TESTING.md`) are a *separate* list for the thread-safety empirical test.
