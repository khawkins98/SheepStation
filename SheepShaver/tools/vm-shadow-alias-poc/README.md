# VM-shadow 16 KiB/4 KiB alias feasibility PoC

Standalone, on-device proof that macOS Apple Silicon (16 KiB host pages) **can**
hardware-alias the NewWorld VM-shadow region even though the guest works in 4 KiB
pages — because the guest's published `pa - ea` is *exactly one host page*
(`0x4000`). This is the evidence behind the "the constraint is surmountable, but
we don't currently need to" conclusion in
`docs/archive/2026-11/newworld-boot/I1151-VM-ON-FINDER-INVESTIGATION.md` §1c (Spike 4).

## What each program proves

- **`01-full-cover-alias.c`** — aliases the *down-rounded* 16 KiB cover of the
  real geometry (`ea=0x375000 pa=0x379000 size=0x100000`). Shows the Mach alias
  mechanism itself works (`mach_make_memory_entry_64` + `mach_vm_map`
  `VM_FLAGS_OVERWRITE`, both `kr=0`), guest-EA reads return guest-PA bytes,
  writes alias through — and that rounding *down* collaterally aliases the
  `0x1000` prefix (the "silently translate the prefix" hazard the shipping code
  refuses).
- **`02-interior-alias-clean.c`** — the production-correct decomposition: alias
  only the *up-rounded* 16 KiB **interior** `[0x378000,0x474000)`. Interior
  reads/writes alias with **zero collateral**; the head fringe and below-EA guest
  memory keep their own identity (uncorrupted). Only **1.56%** of the 1 MiB
  region (the ≤2-page head+tail fringe) needs software handling.

## Build & run

```sh
cc -O2 -o 01 01-full-cover-alias.c && ./01
cc -O2 -o 02 02-interior-alias-clean.c && ./02
```

Both are self-contained (Mach VM APIs only) and print a VERDICT line.

## Status / when to use

The interior host-alias these validate is a **validated but currently
UNWARRANTED** optimization: a runtime probe (`NS_M18_SHADOW_JIT_PROBE`) showed no
JIT-compiled block ever accesses the VM shadow window under DR during the [#1151](https://github.com/khawkins98/NewSheep/issues/1151)
park, so the slow software "subpage" route it would replace is never on a hot
JIT path today, and the page mismatch is neither the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park cause nor a live
correctness bug. Revisit this PoC as the blueprint for a fast VM-on lane **when**
VM-on 9.2.x actually reaches Finder and its performance becomes a measured cost
(FMAP1 / general usability). A general software-TLB in the JIT (a `ea>>12` delta
array) is the alternative that future-proofs any guest VM map, not just this one.
