# WP4 program-exception guest stimulus

Part of [#3256](https://github.com/khawkins98/NewSheep/issues/3256). This is an ordinary
PowerPC `APPL` that makes one application assembly call. The same prepared application forks
can run on NewSheep and QEMU mac99/7400. It installs no handler, changes no MSR/PR or kernel
state, and uses no NewSheep-only host execution injection.

## Prepared artifact and build

`build.py` uses the cached, pinned Retro68 image
`ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b`,
with no network and read-only guest source. It requires a new caller-owned output directory;
existing paths and dangling symlinks are refused. Its manifest records the SDK image, source
hashes and a 16-hex build token. The token identifies that manifest; the separate full data/resource
fork hashes identify the particular prepared binary.

Parameterized build command (executed with the packet path below):

```sh
python3 tools/experimental/wp4-program-stimulus/build.py --output /path/to/new-owned-output
```

The successful 2026-11-23 build is retained at
`/Users/Shared/macemu/dumps/i3256-native-context-20261123.db8HddOc/program-stimulus/sdk-final/`.
It has `APPL`/`WP4P` identity, PowerPC PEF code, `SIZE` flags `0080`, preferred heap 2 MiB and
minimum heap 1 MiB. `artifact.json` records both fork hashes, the code-fragment resource hash,
and one exact aligned code sequence for each stub. XCOFF disassembly and symbols are retained.
This verifies prepared bytes, not loading, application residency or execution.

The SDK creates MacBinary, AppleDouble and disk packaging outputs. Use the MacBinary app with
the [maintained fresh HFS/private-system deployment contract](../newworld-ram/README.md#workload-parameters-and-media);
the generated SDK disk is not a registered boot medium. Do not commit SDK contents or build outputs.

## Single-shot input and file records

Place `WP4ProgramProbe` and `WP4 Probe Input` together on fresh ordinary HFS data media, with
no old `WP4 Probe Before`, `WP4 Probe After` or `WP4 Probe Failure`. Graft it into each emulator's
own private system copy, positively authenticate its mounted Finder volume window, then issue
one ordinary application Open. Inspect forks/files only after the guest and writable-media
custody have ended. A second launch is not an authorized replacement of a scored attempt.

The input is exact ASCII ending in one carriage return, at most 96 bytes:

```text
WP4INPUTv1 nonce=<16 lowercase hex digits> mode=<benign|illegal|privileged><CR>
```

The all-zero nonce, uppercase hex, missing/extra bytes, embedded NULs and unknown modes are
refused. `receipt.py --nonce ... --mode ... --output ...` produces these bytes using exclusive
file creation. Lexical validity cannot establish nonce freshness; the experiment owns that
and its lease/media identity. The application derives sibling paths from its actual Process
Manager application `FSSpec`, rather than assuming the current directory.

Before the assembly call, the app decodes its CFM function descriptor and reads/validates all
six actual code words. Its `WP4BEFOREv1` record carries nonce, mode, build token, descriptor/TOC,
code entry, cause PC, cause word, nonce high/low words and all six code words. It requires a full
write, successful close and successful `FlushVol` before making the call. Existing BEFORE or
AFTER files refuse the call. Invalid input and preparation failures return without executing a
stub and attempt a `WP4FAILv1` record; a filesystem failure may prevent even that error record.

A `WP4AFTERv1` record is written only if the assembly call returns. It carries the same
nonce/mode/build token and the observed return value. Neither a file nor its parser proves
its own close, a program exception, handler execution, process completion or guest health.
Absence of AFTER is likewise not proof of an exception.

## Exact code and live proof obligations

All three stubs have the same six-word shape:

| Offset | Word | Meaning |
|---|---|---|
| `+0` | `7c651b78` | Copy nonce high from r3 to volatile r5 |
| `+4` | `7c862378` | Copy nonce low from r4 to volatile r6 |
| `+8` | `38e06a17` | Set volatile r7 to the diagnostic marker `6a17` |
| `+12` | mode-dependent | Benign `60000000` (NOP), illegal `00000000`, privileged `7ce000a6` (`mfmsr r7`) |
| `+16` | `7ce33b78` | Return the observed r7 value in r3 |
| `+20` | `4e800020` | Ordinary leaf-function return |

The verified Retro68 ABI uses function descriptors, not direct C code pointers. The cause PC is
the descriptor's code entry plus 12 only after runtime code-word validation. Relocation means
the entry need not agree between emulators. Trace the actual cause word and nonce registers;
do not use a static link address as a portable runtime identity.

Live PR, exception entry and NanoKernel response are **UNMEASURED**. Privileged qualification
requires PR=`1` in the actual incoming MSR; app residency does not prove it. At PR=`0`, executing
`mfmsr` does not establish privileged-instruction delivery. The NanoKernel may emulate the word,
so the AFTER parser preserves its observed value instead of imposing a bare-metal return value.

The existing NewSheep `[WP4-PROGRAM] DELIVER` row precedes entry commit and resolves a NanoKernel
handler; it does not prove physical `0x700` execution or the handler running. A registered live
comparison needs independent committed-entry/first-handler-instruction and continuation/error
witnesses on each emulator, bound to the nonce and authentic run. No particular error or recovery
is predicted by this tool. Benign control and both cause modes need their own registered cells.

## Offline controls

Executed command:

```sh
cd SheepShaver/tools
python3 -m unittest -v test_wp4_program_stimulus
```

Seven test methods passed, including eight killed application/parser/order mutants. The fixture
compiles the actual C app against inert File Manager and code-image boundaries: it checks all
three modes, invalid input, stale output, short reads/writes, failed close/flush, code-identity
refusal and a non-returning callback. A `longjmp` checks ordering only; it is not a PowerPC
exception. Parser controls check the actual C formatter's records and reject contradictory or
partial custody fields. Prepared-byte controls reject wrong instruction forms, duplicate or
misaligned stubs, wrong APPL/SIZE identity and missing code-fragment resources.

The module is in `test-tools-ci`'s automatic list. Runner inventory passed 22 controls. Full gate
and live qualification remain with the lead; no emulator route or default is changed here.

## Bounded NewSheep program-entry witness

`NS_WP4_PROGRAM_WITNESS=<fresh nonzero 16-lowercase-hex nonce>` observes one attempt
with exactly one `NS_WP4_PROGRAM_EXC` cause (`illegal` or `privileged`). It requires
empty/unset `NS_WP3`, exact v02.28, finalized Coherent Memory and guest VM off. The
installed 9.2.2 medium and private app/disk/run identity remain external custody.
It adds no stimulus, interpreter range, poll or delivery route.

`[WP4-PROGRAM-WITNESS]` separates actual cause registers from postcommit entry
readback and compares observed PC/MSR/SRR0/1/SPRG1/2 with the existing live-KDP route
plan. The old `DELIVER` row remains a pre-apply plan (`planned_only=1`). A
`handler-before` row proves only a boundary. `handler-executed` requires an actual
return from the native C call or interpreter instruction, labelled separately;
the bounded join also needs the next distinct observed boundary. Native direct
chains hide their interiors. Eight observed boundaries and sixteen bounded rows
are the limits; competing entry, nesting/owner/TLS scope/depth changes, unexpected
first target and missing/stale pairs close the recorder. Detected sink failure closes
the recorder; complete retained output and run custody must be authenticated externally.
Authenticated partial rows remain evidence of only their own stages.

Use `receipt.match_ss_cause()` with the authentic `WP4BEFOREv1` bytes and the actual
SS cause fields. It reuses this module's parser to bind nonce/mode/build, runtime
code entry plus 12, opcode, nonce registers and marker (plus PR=1 for privileged).
The caller must authenticate app fork/build, media, receipt freshness and run identity.
Cause registers do not prove the preceding prefix retired, nor a caller edge or
return. A native returned C interval is neither a QEMU TB nor a retirement count.
Physical 0x700 execution, complete handler execution, continuous coverage, app
AFTER/error/lifecycle and guest health remain unmeasured or external. Missing AFTER
must never be converted into an exception verdict.

The source/producer controls run with
`python3 SheepShaver/tools/tests/test_wp4_program_witness.py`; they extract the production
cause producer and common applier, including omitted real entry-write mutants.
They do not execute a guest application or qualify a live program exception.
