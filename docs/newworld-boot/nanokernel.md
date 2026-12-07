# The NanoKernel — Runtime Model, Contexts, and Handoff

This document describes the runtime model of the Apple NewWorld NanoKernel, its thread context architecture, and how it initiates the guest operating system execution.

## Thread Contexts and Task Priorities

The NanoKernel manages execution in the primary task (the **blue task**) by swapping context blocks and the vector base register (`SPRG3`) without changing paging structures (`SDR1` / segment registers) during task switches.

| Context | Purpose | Priority | Identifiers / States |
|---------|---------|----------|----------------------|
| **System ("blue")** | Executes the 68k emulator / Mac OS Toolbox | 2 | ECB (Emulator Control Block) state |
| **Alternate** | Executes native PowerPC code (dynamic libraries) | — | Alternates with the System context |
| **Idle** | Executed when no other tasks are ready | 3 | CPU-low-power loop |

## KDP (Kernel Data Page) Resolution

The NanoKernel relocates its Kernel Data Page base dynamically depending on RAM configuration:

* **Dynamic Base Formula**: `KDP = (HTAB_base & ~0xFFFF) - 0x2000`.
* **Configurations**:
  * In a standard 256MB RAM layout, this evaluates to `0x1fdfe000`.
  * The KDP base address is dynamically published in `SPRG0`.
  * The paravirtual/forge KDP base is `0x68ffe000`.

## CPU Emulation and JIT Compiler Fallbacks

To ensure consistency between the JIT-compiled code and the NanoKernel's supervisor state:

* **Non-Register State Fallbacks**: Force compilation fallbacks to the interpreter (by returning `false` from `compile_one()`) for any instruction that depends on CPU-object or supervisor state. This includes:
  * `lwarx` / `stwcx.` (atomic reservation state)
  * `mftb` / `mftbu` (Time Base reads)
  * `bcctr` (conditional branches via CTR)

## Interrupts and Execution Dispatch

For native-mode excursions and emulator entries:
* Task dispatch routines read the current executing context block at `[KDP-8]`.
* Register conventions inside the NanoKernel dispatch loops dictate that `r28` holds the 68k Vector Base Register (VBR) base, `r29` holds the 68k dispatch-table base, `r24` holds the 68k PC, and `r31` points to the Emulator Data Page.
