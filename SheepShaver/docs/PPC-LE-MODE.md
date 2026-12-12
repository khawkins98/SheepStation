# PowerPC little-endian mode (MSR[LE]=1)

Virtual PC 6.1 uses `MSR[LE]=1` for its x86 engine. A G4 keeps the bus big-endian in that mode.
It *munges* the effective address and keeps moving data big-endian. This page states the
rules the emulator follows, says what is implemented and tested, and lists what is still
unverified. The address math is in [`src/include/ppc_le_mode.h`](../src/include/ppc_le_mode.h).
The interpreter model is in
[`ppc-le-mode.inc`](../src/kpx_cpu/src/cpu/ppc/ppc-le-mode.inc).

## Selecting the model

| `NS_PPC_LE_MODEL` | Behaviour |
|---|---|
| unset or empty | The emulated G4 (MPC7400) uses `munge`. Other CPUs use `stop`. |
| `stop` | The first instruction fetch with `MSR[LE]=1` stops the process with `[PPC-LE] STOP reason=le-fetch-under-stop-model`. Before this model existed, the engine silently ran the big-endian word at PC. |
| `munge` | The interpreter runs LE code as described below. The JIT never runs LE code. |
| anything else | `[PPC-LE] REFUSED NS_PPC_LE_MODEL=...`, then behaves as `stop`. |

## Rules (G4: MPC7400/7450; the 750 matches)

Sources:

- PEM: 32-bit Programming Environments Manual Rev 2,
  [bitsavers](https://ftp.mirrorservice.org/sites/www.bitsavers.org/components/motorola/PowerPC/2001_MPCFPE32B_PowerPC_Programming_Environments_Manual_Rev_2.pdf).
- 7400UM: Rev 0,
  [archive](https://web.archive.org/web/20260103065932id_/https://www.nxp.com/docs/en/reference-manual/MPC7400UM.pdf).
- 7450UM: Rev 3.1,
  [bitsavers](https://ftp.mirrorservice.org/sites/www.bitsavers.org/components/motorola/PowerPC/2004_MPC7450UM_MPC7450_RISC_Microprocessor_Family_Users_Manual_Rev_3.1.pdf).
- AltiVec PEM: Rev 3,
  [archive](https://web.archive.org/web/20260902161450id_/https://www.nxp.com/docs/en/reference-manual/ALTIVECPEM.pdf).

| Rule | Source |
|---|---|
| XOR EA bits 29..31 by access size: 8 bytes 0, 4 bytes `0b100`, 2 bytes `0b110`, 1 byte `0b111`. Data then moves big-endian. | PEM 3.1.4.1, Table 3-2 |
| The munge happens in the core, before translation, the caches and the bus. The bus stays big-endian. | 7400UM 9.3.2; 7450UM 9.3.2 |
| Instruction fetch is a word access at `PC ^ 4`. PC, LR, SRR0 and branch targets stay unmunged. | PEM 3.1.4.4 |
| A misaligned access behaves as if each byte were accessed separately (`EA ^ 7`). Inside one doubleword that is one contiguous BE access at `(EA&~7)+8-(EA&7)-size`. Across a doubleword the bytes are not contiguous. | PEM 3.1.4.2 (a word at 5 lands on bytes 2, 1, 0 and 0x0F) |
| Byte-reverse loads and stores are munged by size, then reversed. | PEM 3.1.4 |
| `lmw`, `stmw`, `lswi`, `lswx`, `stswi`, `stswx` always take an alignment interrupt (0x600). | 7400UM 4.6.6; 7450UM 4.6.6 |
| Misaligned integer accesses do not trap, including ones that cross a doubleword. | 7400UM/7450UM Table 6-1 |
| FP loads and stores trap only when the EA is not word-aligned. | same |
| `lwarx`/`stwcx.` trap when the EA is misaligned, in either byte order. | same |
| Alignment DSISR uses the standard opcode fields. There is no LE-specific encoding. DAR is the EA the instruction computed, which is the unmunged EA. | PEM Table 6-14; 7450UM Table 4-12 |
| `lvx`/`stvx`: `EA &= ~15`, then `vD = MEM(EA+8,8) \|\| MEM(EA,8)`. Element forms munge by size and use the mirrored slot: byte `15-m`, half `7-m`, word `3-m`. `lvsl`/`lvsr` do not depend on byte order. | AltiVec PEM 3.1.4 |
| `dcbz` is not munged. It works on a whole cache block. | PEM |
| Page-table walks stay physical and big-endian. | 7400UM 9.3.2 |

QEMU models ppc32 LE by byte-swapping, not munging
([issue 2661](https://gitlab.com/qemu-project/qemu/-/work_items/2661)). Code that only reads
its own LE data gets the same values, but the physical image differs: every doubleword is
reversed, and misaligned accesses are contiguous. That breaks memory shared between BE and
LE views, such as Virtual PC's host side, ILE handlers and DMA. So QEMU is not an oracle for
the image here. On a G4 the munged image is the true little-endian image with each aligned
doubleword byte-reversed; the unit test pins this identity.

## What is implemented (`munge`, interpreter only)

- **Dispatch.** Every dispatcher edge that could reach a PC-keyed cache tests `MSR[LE]`
  first. These are the decode cache, the legacy AArch64 JIT, the canonical A64 lane and the
  ijit translation cache. An LE edge sends the CPU to the uncached `do_interpret` loop and
  counts it in `diverts=`. That loop rejoins the cached dispatcher only once LE is 0.
  Compiled code cannot cross an LE transition. No compiled instruction writes the MSR
  mid-block, because `mtmsr`, `rfi`, `sc` and taken traps all exit the block, so a chained
  block always runs under the MSR it was entered with. The `NS_TEST_JIT` harness driver
  refuses LE too. Decode-cache blocks containing `mtmsr` use a loop that checks LE
  after each instruction. An LE transition discards the decoded tail before the next
  fetch. An ordinary BE write keeps the existing interrupt poll boundary.
- **Fetch.** All three `do_interpret` fetch paths read the word at `PC ^ 4`: the XLATE
  ITLB fetch, the canonical ISI transaction and the raw/S1 physical fetch. The canonical
  path authenticates a single transaction at the address selected by the live PC and
  MSR. Its witness and fault address name that word. An ISI saves the architectural
  PC in SRR0 so the handler can retry it with `rfi`.
- **Data.** `do_interpret` gives each LE-fetched instruction to `execute_le_memory()` first.
  That function owns every data-memory class: integer loads and stores of all sizes,
  including update and indexed forms; byte-reverse forms; FP including `stfiwx`;
  `lwarx`/`stwcx.`; `lmw`/`stmw` and the string forms; AltiVec `lvx`/`lvxl`/`stvx`/`stvxl`
  and the element forms. `eciwx`/`ecowx` stop. Every other instruction runs its normal
  handler.
- **Routing.** Accesses take the munged address through the same canonical-DR1 or flat
  routing as big-endian code. The routing is handed the MSR with LE masked, so it sees a
  plain BE access.
- **Alignment interrupt.** It is raised before any register or memory effect. SRR0 is the
  instruction. SRR1 is the masked MSR, so `rfi` returns to LE. The handler MSR comes from ILE.
  DAR is the unmunged EA and DSISR comes from `ExcAlignmentSyndrome`. The target is the
  architectural physical vector, `0x600` or `0xfff00600` (IP). Foreign delivery validates the installed
  0x600 stub and its table slot before entry. It refuses IP=1 or ILE=1.
  `exc_core` gained `EXC_ALIGNMENT` and `alignment_entry`, appended last.
- **DSI from LE code.** The delivery plan is unchanged except that DAR is rewritten to the
  unmunged EA of the faulting (sub)access.
- **Reservation.** The reservation is kept on the architectural EA, as `execute_lwarx` does.
  Both instructions use XOR 4, so the munged and unmunged comparisons give the same result.
- **MMIO.** A flat-route LE access to MMIO is dispatched at the munged address and printed
  as `[PPC-LE] MMIO`. A split access to EA-classified MMIO stops.
- **Fail-closed.** In `munge`, a data access that reaches `ppc_data_needs_canonical_dr1`
  with `MSR[LE]=1` stops (`le-data-access-outside-le-executor` or
  `le-data-access-without-le-fetch`). The exception is a cache-block-sized access by the
  instruction just fetched in LE. Under `stop`, data accesses keep their old big-endian
  behaviour until the fetch stop.
- **The 604e string guard** (`little-endian-outside-domain`, `ppc-execute.cpp`) is
  unchanged. Under `munge`, LE string instructions become alignment interrupts before
  reaching it, so it can only fire under `stop`.

### Receipts

| Line | When |
|---|---|
| `[PPC-LE] ARMED model=` | `NS_PPC_LE_MODEL` explicitly selects `munge` or `stop` |
| `[PPC-LE] EDGE #n be->le\|le->be pc= old= new= site=` | the first 16 MSR[LE] changes (mtmsr, rfi, exception entry) |
| `[PPC-LE] FETCH #n` | the first 4 LE fetches |
| `[PPC-LE] ALIGN #n` | the first 16 alignment interrupts |
| `[PPC-LE] DSI #n` | the first 16 DSIs from LE code |
| `[PPC-LE] MMIO #n` | the first 16 LE flat MMIO accesses |
| `[PPC-LE] SUMMARY model= fetches= memops= aligned= misaligned_contiguous= split= align_irq= dsi= mmio= edges= block_ops= diverts=` | at exit, after any LE event |

`ARMED` reports configuration even when no LE instruction executes. With the variable
unset, a run without LE events prints none of these lines. Under `stop`, the first LE
fetch ends the run before the instruction executes.

## Tests

- `make -C SheepShaver test-ppc-le-mode` runs three checks:
  - The unit test [`ppc_le_mode_test.cpp`](../src/ppc_le_mode_test.cpp) checks the Table 3-2
    XORs, fetch `^4`, the PEM 3.1.4.2 misaligned example, per-byte against contiguous
    placement, the PEM struct example as the doubleword-reversed true-LE image, and the model
    spellings.
  - `test_exc_core` checks the alignment vector, the transition and the DSISR. The DSISR
    values are cross-checked against Linux's `aligninfo` index.
  - The harness lane [`run-le-mode.py`](../jit-test/run-le-mode.py) checks LE fetch
    after `rfi` and `mtmsr` and compares the interpreter and JIT driver register dumps
    for the flat-memory programs. Coverage includes word, halfword and byte loads and stores
    (`word`, `halfbyte`); in-doubleword misaligned (`misaligned`); doubleword-crossing split
    (`split`); byte-reverse forms (`brx`); FP (`fp`); `lwarx`/`stwcx.` (`reserve`); AltiVec
    (`altivec`); and nine alignment arms (lmw, stmw, lswi, lswx, stswi, stswx, lfd, lwarx,
    stwcx.). The alignment arms check DAR, DSISR, SRR0, SRR1 and the handler MSR, check that
    the trapping instruction had no effect, and resume in LE after the BE handler's `rfi`,
    which covers the LE to BE to LE exception round trip. The G3 default, explicit `stop` and invalid-model
    controls verify the PC at the first refused LE fetch. A separate interpreter
    fixture (`le-protection-rfi`) uses the synthetic instruction MMU to fault on a
    protected LE fetch. It verifies SRR0, SRR1, one BE repair handler entry and a
    successful LE retry that executes the word at `PC ^ 4`. The foreign variant
    requires the physical 0x400 stub and zero kernel handler entries.
    `foreign-align` checks the physical 0x600 stub, handler registers and LE resume.
- Mutation check: six mutants, each of which turned the lane red. They removed the fetch
  XOR, removed the data munge, treated a split as contiguous, removed the dispatcher
  diverts, removed the string alignment interrupt, and dropped the `lvx` half swap.
- `make -C SheepShaver test-jit-ea-wrap` checks both policies. The synthetic
  `le1_stswx` case in `lswx_xlate` deliberately invokes compiled code with LE set,
  bypassing the dispatcher and instruction fetch. The runner uses `stop` to check
  the original slow exit and untouched translated frame. On the G4 default, direct
  invocation of that case (including via `NS_TEST_JIT_EA_WRAP=all`) must abort
  with `le-data-access-without-le-fetch`. The runner verifies the exact fault.
- Stock `MSR[LE]=0` behaviour: plain `make -C SheepShaver test-jit`.

## Guest measurement

On 2026-12-12, `657c3919` ran Virtual PC 6.1 on `newworld-native-product-v0228`
with `NS_PPC_LE_MODEL` unset (G4, 256 MiB, VM on, installed productivity disk).
FreeDOS 1.2 booted from the floppy image. After declining installation, `ver`
reported FreeCOM 0.84-pre2 and returned to the prompt. The run recorded 439,109
foreign vector entries, including 39,553 data faults, and zero refusals.

On 2026-12-12, `ea8e1934` ran Virtual PC 6.1 inside Mac OS 9.2.2
(`newworld-native-product-v0228`, G4, 256 MiB, guest VM on, productivity disk
with VPC installed, `NS_PPC_LE_MODEL=munge`). After the ISI at `ee001b50`,
the first LE fetch used `ee001b54`. The kernel regained its SDR1. The run
recorded 39,571 LE DSIs and as many physical DSI entries, zero refused foreign
vectors and zero alignment interrupts. A captured FreeDOS 1.2 floppy booted
to setup. Returning to DOS and running `ver` printed FreeCOM 0.84-pre2 and
returned to the prompt. This exercised floppy boot and command input.
Hard disk installation and sustained workloads remain unmeasured.

## Unverified, unmeasured, limits

- **UNVERIFIED on silicon:**
  - DAR for an alignment interrupt in LE.
  - DAR for a hardware-tablewalk DSI in LE. The manual's software walk de-munges with
    `xori 7`, which is exact only for bytes.
  - 7450UM Rev 5, which could not be fetched: no LE-related HID bit was seen in Rev 3.1.
- **UNMEASURED:**
  - LE fetch on the XLATE and live real-mode bootstrap paths.
  - MMIO from LE code.
  - Alignment delivery in a booted guest. The synthetic fixtures run without guest media.
- **Partial stores.** A doubleword-crossing split store that takes a DSI on its second page
  leaves the bytes before the fault stored. The restarted instruction stores them again.
- **Performance.** LE throughput and the cost to BE execution are unmeasured. LE code
  runs in the uncached interpreter. BE dispatch checks the LE bit and blocks containing
  `mtmsr` may use a more precise execution loop.
