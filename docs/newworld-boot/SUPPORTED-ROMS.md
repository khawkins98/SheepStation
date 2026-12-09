# Supported NewWorld ROMs

**Scope:** exact ROM identities admitted by NewSheep's sealed NewWorld compatibility path.
The [product boot matrix](BOOT-PAIRING-MATRIX.md#product-boot-support) distinguishes
supported boots from best-effort configurations. The runtime manifest in
`SheepShaver/src/include/trampoline_loader.h` remains the executable authority.

Mac OS 9.2.2 is the product and optimization target. Other Classic Mac OS releases are
[softly deprecated](BOOT-PAIRING-MATRIX.md#soft-deprecation-policy), including releases paired
with an admitted ROM. Existing compatibility and diagnostic identities remain available; soft
deprecation changes development priority, not the runtime admission checks.

NewSheep currently admits five exact source containers across three product NanoKernel families
(`v02.24`, `v02.27`, `v02.28`). Universal Mac OS 9.2.2 with its media-supplied `v02.28` ROM remains
the gold standard and primary CI-tested product path; other admitted Mac OS 9.2 ROMs (`10.2.1`
`v02.28` on MacOS9Lives Unsupported G4s, and `9.0.1`/`8.8.1` `v02.27`) boot cleanly too (with
`v02.27` running best-effort without native NVRAM or guest-controlled VM-on). The `v02.xx` value is
the embedded NanoKernel schema, not the Finder System version and not always the visible Mac OS ROM
file version.

| NanoKernel | ROM file / release context | Approximate period | Container bytes | Source-container MD5 | Decoded ROM SHA-256 |
|---|---|---|---:|---|---|
| `v02.24` | Mac OS ROM 8.4, dated 2001-07-30; also extracted from Mac OS 9.2.1 media | mid-2001 | 2552522 | `f97d43821fea307578697a64b1705f8b` | `8f38dceae5a81e307995ef33f9cfa435661eac5b13b6c9b5797a5d9f75880496` |
| `v02.27` | Mac OS ROM 9.0.1, dated 2001-12-19 | late 2001 | 2763530 | `66210b4f71df8a580eb175f52b9d0f88` | `0bc7a4a443a4780c4e9f13561301d881770e036684a8bb55dfdc1cd7546d59d8` |
| `v02.27` | Mac OS ROM 8.8.1 (CPU Software 4.3, Mac OS 9.2.2 media) | late 2001 | 2762586 | `fed4f785146d859d3c1b7fca42c07d9a` | `5a4a92ebc0d2fb65a9ff450f9a3e13fb7c6162eadf5fc873c85c83ad4d0227ee` |
| `v02.28` | Mac OS ROM from universal Mac OS 9.2.2 media; exact file date not independently pinned | 2001-era | 2782462 | `d69b40cf8fe0fa00c98c75dd41e888d4` | `7d40a03654aadaec731e98ae797b219f613284cb54ac7722b6c03aaa3f9f6fb7` |
| `v02.28` | Mac OS ROM 10.2.1 (MacOS9Lives 9.2.2 Unsupported G4s media; identical decoded NanoKernel to universal `v02.28`) | 2002-era / community | 2796822 | `9dfbd3d5e43706ae44dfde03dd4ad6a0` | `ec75f96093f4643b354879ac59ae75ab8b4e6956d1f6306e310932f49e1f0305` |

The MD5 identifies the exact source container and is the most convenient value for users to check.
Runtime admission also decodes the container and requires the complete SHA-256 shown above, the
family header label, and the matching Trampoline payload identity. A filename, file version,
approximate date, file size, or first 32-bit header word is not sufficient by itself.

## Check a ROM

From a checkout:

```bash
cd SheepShaver/rom-inspect
make
python3 ../tools/rom_variant_classifier.py "/path/to/Mac OS ROM"
```

An exact admitted container reports 88/88, `ADMITTED`, and exits 0. A valid but unsupported ROM
reports `UN-ADMITTED` and exits 5; malformed or undecodable input uses a different nonzero code.
SheepShaver performs the same complete-identity admission before mutation or guest launch.

`--compat-plan` checks the private transaction, which is not sufficient to test
the separate production postimage pin. After changing ROM patch bytes or the
EmulOp catalog, run the owned-ROM acceptance regression for every affected
admitted identity:

```bash
make -C SheepShaver/rom-inspect test-cutover-manifests ROMS='"/path/to/Mac OS ROM"'
```

This uses the production mirror-manifest guard, checks private apply, and rejects
stale pins, corrupted mirrors and mismatched source identities. For exact v02.27
it also checks the existing experimental 128 MiB profile; exact v02.28 checks
Coherent 64/128/512 MiB through the existing canonical normalization. These checks
do not establish guest boot or lifecycle acceptance. The appended mount EmulOp
changed the high-ROM dispatcher row and required regenerated postimage pins;
source identity and admission scope remain unchanged. Runtime publications remain
nine; the current v02.28 default plan has 88 sites and 1,637 writes.

## ⚠ Support is a ROM x SYSTEM x VM-STATE pairing, not a ROM property

**Read [`BOOT-PAIRING-MATRIX.md`](BOOT-PAIRING-MATRIX.md) before writing "ROM X boots" or "ROM X
does not boot".** Nothing in the table above is, on its own, a statement about whether a boot
reaches Finder. Two asymmetries in this list are load-bearing and have each cost a lane time:

**1. The baseline pairs a 9.2.1 System with a 9.0.1 ROM — a pairing no real machine produces.**
A 9.2.1 install medium's own native Mac OS ROM is the `v02.24` container. But the managed
`newworld-e2e` baseline, `heavy-finder-v0227`, and the whole [#1151](https://github.com/khawkins98/NewSheep/issues/1151) investigation pin `v02.27`
(from 9.0.1 media) against 9.2.1 System media. That is deliberate and reproducible, and it is
**not** what a NewWorld Power Mac shipped. Consequences: loaded-System addresses are not
comparable with a v02.24 oracle (measurement [#974](https://github.com/khawkins98/NewSheep/issues/974), 6 runs, found a v02.27 arm and a v02.13 arm
share 0.0% of their loaded-System PCs, because the ROM family decides where the System's code
lands), and any argument of the form "a real 9.2.1 machine does Y here" needs the matched
`newworld-e2e-v0224` profile, not the baseline.

**2. This table does not distinguish VM-on from VM-off support, and the difference is real.**
Admission is an identity check on the ROM container; it says nothing about the guest's own VM.
Concretely, the live guest-DSI route is allowlisted to `v02.27`/`v02.28` ONLY
(`guest_dsi_live_route_authorized()` in `SheepShaver/src/kpx_cpu/guest_dsi_live.cpp`), and the
path it gates exists only after `[NW-VM-SHADOW] INSTALLED`. So an admitted, Finder-reaching
`v02.24` boot still takes an unconditional `abort()` — `[GUEST-DATA-MMU] FATAL ... status=1
reject=1` — the moment the guest turns its VM on. Both facts are true of the same ROM.

| ROM family | Admitted | Reaches Finder, VM OFF | Guest DSI route / VM-on prerequisites |
|---|---|---|---|
| `v02.24` | yes | yes (measured 2026-09-02, `[READY] frontApp='Finder'`) | **refused by our allowlist -> abort()** |
| `v02.27` | yes | yes (the managed baseline) | authorized |
| `v02.28` | yes | yes (`newworld-e2e-v0228`) | DSI authorized; one named Photoshop-v2 graft/JIT1/ATI0 VM-on run passes Speedometer CPU warmup+3, four exports, clock checks, Quit and authentic shutdown (see limits below) |

Closing the `v02.24` VM-on gap is an authorization change, not another boot demonstration.

The DSI allowlist is only one prerequisite. Before the measured v02.28
page-coordination row, Photoshop VM-on boots explicitly refused page coordination
and bombed with error226 before shadow publication. ROM admission did not make that
combination usable. The row preserves the existing full-window and mapping checks;
its presence alone does not establish Finder or application acceptance. See the
[measured v02.28 row and bounded live result](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/V0228-PAGE-COORD-RECIPE.md) and the
[historical divergence](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1300-V0228-PAGE-COORD-DIVERGENCE.md).

The managed `newworld-e2e` diagnostic baseline remains pinned to `v02.27`. Ordinary
SiliconSheep and standalone native/compatibility launches select exact v02.24/v02.27/v02.28
identities from boot media unless a validated explicit override is set. Mac OS 9.2.2 with
its own exact v02.28 ROM is supported. v02.24/v02.27 are best effort: their install,
restore, graphics and lifecycle qualification is incomplete, and a natural matched-media
v02.27 pairing remains unestablished. These limits do not block the supported extraction
path or establish new pairings. Manual overrides retain the admitted identities. The matching
`newworld-native-product-v02xx` or `newworld-legacy-product-v02xx` contract
preserves storage topology. Existing implicit selections become automatic on launch; explicit
overrides remain. [SiliconSheep's task guide](../../SheepStation/README.md#automatic-newworld-rom-selection)
owns the selection, migration and override controls.

Media discovery records the selected one-based APM entry and its outer byte offset/size in
`partition_index`, `partition_offset_bytes` and `partition_size_bytes`; bare volumes record
no APM index and the whole source span. Manual ROM files and historical records leave these
fields unrecorded. These fields distinguish source volumes even when both contain identical
ROM bytes and share a cache entry. They identify where extraction read, not which partition
the guest booted. Discovery requires in-file, nonempty HFS/map spans and rejects their overlap with any declared
nonempty partition. Other partition payloads are opaque: empty entries, metadata aliases and
trailing free-space overhang are accepted when they do not overlap HFS/map authorities. This
does not establish whole-map or storage consistency. An
unselected map with multiple `Apple_HFS` entries still refuses. Native product boots do not
gain a partition selector from this provenance. Managed legacy combined disks use their
recorded active entry; guest boot selection still requires the actual device/bootpath witness.
A live automatic launch with a historical receipt lacking geometry must Restart and rediscover
before external disc insertion. Manual launch receipts remain eligible under the existing exact
ROM/cache/live-lease checks; their missing source geometry is never inferred from a ROM hash.

The primary product journey remains universal Mac OS 9.2.2/v02.28 with Coherent Memory, where
guest Virtual Memory follows Mac OS's own setting ([#3451](https://github.com/khawkins98/NewSheep/issues/3451)). Automatic selection does not admit
arbitrary or research identities, establish new OS/ROM pairings, or qualify full lifecycle or
VM-on support on any other identity.

**`v02.24` admission — explicit, best effort.** The `v02.24` container (Mac OS ROM "8.4", 2001-07-30 — the ROM the
9.2.1 install media itself carries) is an **admitted, best-effort** identity: its `newworld-e2e-v0224`
profile boots to a settled Finder (`[SYSV] osVersion=0x0921`, `[READY]`), and its Trampoline payload
is auto-extracted from the container at boot (it is **byte-identical** to the `v02.27` payload —
md5 `1300a95e…`, FNV `d48d6ab1…` — so no per-family staging is needed; verify/extract offline with
`tools/extract-trampoline-elf.py`, details in
[`../planning/newsheep/V0224-TRAMPOLINE-EXTRACTION.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/V0224-TRAMPOLINE-EXTRACTION.md)).
On the HEAVY/diagnostic path it can be substituted for the default `v02.27` via
`ss-slot-boot.sh … --setenv 'NS_SLOT_ROM=<v02.24 rom path>'` — VERIFIED 2026-09-01 to load (`[ROMPATCH]
ROM type detected: 5 NewWorld`) and run the full NK+68k boot (`program_max=8`, `dr68k=1`). (⚠ **CORRECTED 2026-09-02.** An earlier revision said "the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) installed-VM-on park reproduces
on **both** `v02.27` and `v02.24`, confirming that boot wall is ROM-family-independent". The
measured matrix does not support that: on the park disk with VM on, `v02.27` parks for the full
147 s with BootDrive `$210` stuck at `0x0008`, while `v02.24` flips `$210` to `0x8023` at t~14 s
and is in live guest paging when **our own allowlist** aborts it ~3 s later. Same wall region,
different arms, and only one of them is the park. See
[`BOOT-PAIRING-MATRIX.md`](BOOT-PAIRING-MATRIX.md).)

## Default-off compatibility witness — not supported

One exact ROM sourced from Mac OS 9.0.4 media decodes to NanoKernel `v02.13` (`0x02130009`); the
visible Mac OS ROM file version is not independently established. The exact source MD5 is
`97fae52ee255e1dc98d50ed77042804c` and the decoded SHA-256 is
`6aaa3be0f4783c70b2690e6621e54d4eef5e0068598bd27e32f1c466dca2fcbb`. PR [#438](https://github.com/khawkins98/NewSheep/issues/438) implements exact 87/87
planner and manifest recognition for this identity. **Its authentic matched pairing — v02.13 with
its own Mac OS 9.0.4 System — reaches a settled Finder** (VERIFIED 2026-08-14, [#974](https://github.com/khawkins98/NewSheep/issues/974)/PR [#987](https://github.com/khawkins98/NewSheep/issues/987): four
private-clone timescale-1 runs, 11/11 profile markers, `[SYSV] osVersion=0x0904`, Finder `[READY]`,
plus an independent reviewer build reproducing 11/11 from a clean checkout). Reaching a Finder is
**not** support: this stays default-off. Production launch refuses it before ROM mutation unless the
operator explicitly opts into the research checkpoint with `NS_M18_V0213_EXPERIMENTAL=1`. No supported or default
profile sets that gate; the research profiles below exist only to reproduce the witness.

The classifier's `ADMITTED` result means the complete identity-bound patch plan is coherent; it is
not a user-support claim and does not override the runtime research gate. **Registering an asset is
likewise not support.** `assets.toml` now carries the 9.0.4 ROM, its install medium (`iso-904`) and
the wrapped ATA form (`disk-ata-904`) so the witness is reproducible from media you own, plus the
Mac OS 9.1 ROM (`rom-newworld-91-v0221`, see below). Neither a 9.0.4 nor a 9.1 configuration is
supported. Use a committed profile so the exact ROM, prefs, gates, and writable-clone ATA medium
stay one reproducible unit:

```bash
cd SheepShaver
tools/sheep boot --profile heavy-ata-aim-addbus-v0213 --timeout 115      # v02.13 ROM + 9.2.1 System
tools/sheep boot --profile heavy-ata-aim-addbus-v0213-904 --timeout 115  # v02.13 ROM + its own 9.0.4 System
```

These are reproduction interfaces, not supported configurations. A bare `ss-slot-boot.sh` launch
does not materialize `ATA_IMAGE`; its no-medium result cannot establish a guest ATA or mount wall.

**Measured state — CURRENT (VERIFIED 2026-08-14, [#974](https://github.com/khawkins98/NewSheep/issues/974)/PR [#987](https://github.com/khawkins98/NewSheep/issues/987)).** The authentic **v02.13 + 9.0.4**
pairing boots to a **settled Finder** (`osVersion=0x0904`, `[READY]`, 11/11 markers, four runs). The
mismatched **v02.13 + 9.2.1** pairing still fails — it mounts but never reaches `[SYSV]`/Finder —
and [#436](https://github.com/khawkins98/NewSheep/issues/436) closed that combination as *not planned*. v02.13 with **9.1 or 9.2.2 has never been tried**.

> **SUPERSEDED (was: VERIFIED 2026-08-13, 6 runs).** The paragraph below concluded that *both*
> pairings stop at the same interrupt-handler wall. That is **no longer true of the 9.0.4 pairing**,
> which now boots to Finder; it is retained because the wall description still documents the
> mismatched-System pairing and the reasoning that retired the earlier ROM/System-mismatch
> explanation. Do not cite it as the current state of the matched pair.

Both pairings — including the authentic 9.0.4-System one a real machine would have — cross the boot
volume mount and then stop in the same place: the 68k level-1 autovector `[0x64]` still holds the
ROM stub `0x50017208` at teardown, where an admitted family on the same binary, disk and System
installs a RAM handler. The wall is the System's interrupt-handler installation pass, and it is
ROM-family-dependent rather than System-dependent, so the earlier ROM/System-mismatch explanation
is refuted. Earlier framings of this witness — a `_SysError($63)` fragment audit and a 68k arena
"busy loop" — are retired. The citable record is
[the rung-5→6 boundary](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-13-974-rung5-boundary.md); its evidence trail
and the earlier interrupt/ATA reconstruction are in
[the v02.13 differential](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-13-436-v0213-rom-differential.md) and
[`ADDRESS-CODEX.md`](ADDRESS-CODEX.md). The default-off MotherBoardHAL interrupt reconstruction is
retained. This remains a default-off witness, not support.

## Admitted research witness — NanoKernel v02.21 (Mac OS 9.1), not supported

The Mac OS ROM from Mac OS 9.1 media decodes to NanoKernel `v02.21` (`0x0221000b`); source
container MD5 `5e9a959067e1261d19427f983dd10162`, decoded SHA-256
`30015cda600dcb387ff6a87a226885dafc3b2f22ee90e8958443c115a3b76cf7`. It now classifies **88 of
88 sites, `ADMITTED`, exit 0** and has an exact Trampoline manifest row. Admission closed the two
former refusals without enumerating unsafe preimages:

- `nk-ee-riser-space` derives a unique largest PPC-NOP reservation that is skipped by the
  immediately preceding unconditional branch and has no direct branch target inside it. The
  resulting v02.21 window is `0x3150c4..0x315400`; the old `0x318000` live-code overwrite is gone
  from every family.
- `patch68k-run-diags` validates the complete early startup shape and its instruction boundaries.
  Both v02.13 and v02.21 use `lea return,a6; bra.l setup; bra.l RunDiags; moveq; push a6`; the
  branch displacements vary, so neither displacement nor a fixed `alternate - 8` span is treated
  as identity.

**Admission remains distinct from support.** The matched **9.1 / v02.21** pairing now reaches
native ATA, **`[SYSV] osVersion=0x0910`, and a settled Finder `[READY]`** once the compatibility
closure is complete (VERIFIED 2026-08-13, [#974](https://github.com/khawkins98/NewSheep/issues/974)). It retains Cuda's ROM-installed direct callback
while enabling the two installed ATA endpoints; the measured QEMU-equivalent System-owned Cuda
endpoint remains a documented **fidelity gap**, which is why this is still a research profile and
not a support claim. The baseline stays blocked by [#974](https://github.com/khawkins98/NewSheep/issues/974) and this identity is not added to the
supported table.

> **SUPERSEDED.** An earlier revision recorded the *first* matched run as reaching only NanoKernel
> `program_max=3` with zero NativeATAMgr calls, no `[SYSV]` and no `[READY]`. That was the first
> boot, before the closure landed, and must not be cited as the current state. Two notes from it
> still stand: the hot `0x68067ed4` PPC dispatcher address is a known sampling sink and was never
> the named cause, and the QEMU trajectory comparison was `UNDETERMINED` because the required
> upstream landmarks were not recorded. Full evidence and the next
measurement are in [the admission and first-boot record](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-13-974-v0221-admission-and-first-boot.md).

```bash
cd SheepShaver
tools/sheep boot --profile heavy-ata-aim-addbus-v0221-91 --timeout 115
```

## Add another ROM

Do not add a hash alias to this table alone. A new ROM needs its own measured decoded SHA-256,
source-container MD5, Trampoline size/FNV and launch geometry, complete 87-site compatibility plan,
post-plan mirror FNV, exact-one signature/refusal controls, and qualifying Finder/input/Cuda shutdown
lifecycle.

**Most locator sites no longer need a per-family offset at all.** Since
[#980](https://github.com/khawkins98/NewSheep/issues/980) each locator declares a *selection
policy* and the per-family constant is a cross-check rather than a gate:

| Policy | Meaning | Derivation |
|---|---|---|
| `IMAGE_UNIQUE` | the signature matches exactly once in the whole 4 MiB image in every ROM measured, so the declared window is a reading aid | admitted at production's own selection |
| `WINDOW_UNIQUE` | the signature repeats image-wide and only the window separates the intended one | admitted only when the window holds exactly one match; a match that exists **only outside** the window is refused |
| `PRODUCTION_FIRST` | the signature is not selective at all (`patch68k-reset` is a bare two-byte 68k `RESET`) | nothing can be derived; the offset stays load-bearing |

Admission always uses production's own selection, so the sealed plan can never disagree with the
mutating search. `WINDOW_UNIQUE` is what refuses the `cafpm-call-1` hazard shape — a literal whose
only match lies outside its window, where a live mutator would write into unrelated 68k ROM — which
uniqueness alone would have accepted. Weak signatures that cannot be selected either way are
resolved by *corroboration* instead (`patch68k-ext-cache` is the one candidate whose two PC-relative
words resolve to the measured cache-control prologues). What still needs per-identity data is the
content-schema layer: exact preimages, versioned instruction schemas, ELF `PT_LOAD` geometry and the
whole-vector coherence check that stops a cross-family collage claiming completeness. The current derivation example and no-forge boundary are recorded in
[PR #435](https://github.com/khawkins98/NewSheep/pull/435),
[Slice 14](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-07-28-391-rom-compat-plan-slice14.md), and
[Slice 16](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-07-28-391-rom-compat-plan-slice16.md).

Since [#979](https://github.com/khawkins98/NewSheep/issues/979) the acceptance harness derives the
System a pass must show from the boot profile's own `EXPECT=` declaration instead of a hardcoded
9.2.x table, so a new ROM/System pair needs a committed profile rather than a harness edit. That
removes a blocker; it does not lower the evidence bar above, which must still be measured on the
exact pair being claimed.

The live compatibility work is tracked in
[#974](https://github.com/khawkins98/NewSheep/issues/974) (non-9.2.x ROM/System pairs, including the
v02.13 witness above) and [#980](https://github.com/khawkins98/NewSheep/issues/980) (selecting
compatibility sites by declared policy rather than per-family offsets — the per-site ROM-coupling
accounting). [#436](https://github.com/khawkins98/NewSheep/issues/436) is closed; its trail is
retained there.

NewSheep does not distribute Apple ROMs. Use a ROM extracted from hardware or installation media
you own.

## W3 ownership markers
<!-- W3:OWNER fact=SUPPORTED-ROMS key=rom:djAyLjI0 -->
<!-- W3:OWNER fact=SUPPORTED-ROMS key=rom:djAyLjI3 -->
<!-- W3:OWNER fact=SUPPORTED-ROMS key=rom:djAyLjI4 -->
