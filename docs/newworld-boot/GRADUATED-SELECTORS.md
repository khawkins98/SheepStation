# Graduated selector policy

This is the active inventory for environment selectors that have graduated to
NewWorld-default behavior. Their user-visible purpose is simple: a normal NewWorld launch
gets the accepted behavior without a long list of `=1` flags, while an explicit `=0` still
provides a real recovery or differential arm. Paravirtual remains default-off.

`MachineFrontierGate()` is authoritative for every selector in the table. Its pure contract is:

| Profile | absent | empty | `0` / `off` / `false` / `no` (any case) | `1` / other non-empty |
|---|---:|---:|---:|---:|
| NewWorld | 1 | 1 | 0 | 1 |
| paravirtual | 0 | 0 | 0 | 1 |

The off spellings are one set (`MachineEnvValueIsOff`), so `=off` can never silently arm a
default-on selector.

Production code must not independently call `getenv()` or `MachineEnvFlag()` for a listed
selector. `CONFIG-FP resolved=...` reports every row after this policy is applied. Diagnostic
and boot-profile A/Bs must set explicit `0` and `1` arms and verify that the resolved values
differ before interpreting an outcome.

Token-set minimizers are a separate construct: removing `NAME=1` produces a smaller launch
*delta*, not an off arm. `fleet-boot.py` therefore labels that candidate semantics explicitly,
requires the emulator-produced resolved fingerprint for every candidate, and publishes the
full resolved policy in its verdict. To minimize an actual on/off cut set, construct explicit
`NAME=0` and `NAME=1` candidates instead of relying on deletion.

## Ordinary graduated selectors

All rows use `MachineFrontierGate`, have NewWorld-only absent/empty default-on scope, use `0`
as explicit off, accept any other non-empty value as explicit on, and have no legacy precedence.
The individual rows are intentionally mechanical so the offline source audit can compare this
published inventory byte-for-byte with the C++ catalog.

| Selector | Resolver | Scope/default | Explicit off | Legacy precedence |
|---|---|---|---|---|
| `NS_CUDA_SR_TIMER` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_EXTFS_DISK_UNIT62` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_GDM_SPAN_ONCE` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_IJIT_CACHE` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_IJIT_JOIN_SCALAR` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_JIT_MMIO_SITE_BINARY_SEARCH` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_JIT_MMIO_SITE_DIRECT` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_LOWMEM_ZERO_CANONICAL` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_ADB_HLE_BRIDGE` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_CFGINFO_MIRROR` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_DEV_AWACS` | `MachineDevAwacsEnabled` → `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_DEV_USB` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_DISPLAY_DEVICE` | `MachineNativeDisplayEnabled` → `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_DTBASE_PROPAGATE` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_LIVE_KDP` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_MMCB_MAP` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_NK_KDP_LIVE` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_NK_MEM_CARVE` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_NK_SUPERVISOR` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_NW_DISK_AUTOMOUNT` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_NW_NO_CLASSIC_VIAINT` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_OFCI_AAPL_INTERRUPTS` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_OFCI_ADB` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_OFCI_CHOSEN_IHANDLES` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_OFCI_COMPAT` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_OFCI_CPU_PROPS` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_OFCI_IC_CELLS2` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_OFCI_IC_PHANDLE` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_OFCI_INTERRUPTS` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_OFCI_MACHINE_ID` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_OFCI_MACIO_ADDR` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_OFCI_MACIO_CELLS` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_PAGED_MMU` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_POWERMGR_PARCEL` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_TRAMPOLINE` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_M18_USB_HID_MOUSE` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_MMIO_SPAN_FAST` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_MMIO_SPAN_HULL` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_NW_DEC_PUBLISHED` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_NW_DR_R0_INVARIANT` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_NW_EE_RISER` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_NW_FE1F_SURFACE` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_NW_HOST_IRQ` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_NW_MM_POOL` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_NW_MM_SWITCH` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_NW_SC_SURFACE` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_NW_TM_TRAPS` | `MachineFrontierGate` | NewWorld on; paravirtual off | `0` | none |
| `NS_RAGE128_MONO_INVERT32` | `MachineFrontierGate` | NewWorld on; Ps execution sink only; paravirtual off | `0` | none |

`NS_LOWMEM_ZERO_CANONICAL` ([#1858](https://github.com/khawkins98/NewSheep/issues/1858)) is resolved like every row above, then cleared in
`MachineConfigResolve` whenever `NS_EXTFS_DISK_UNIT62` resolves off: with ExtFS's unit 62 empty,
the Shut Down `.EDisk` drive-queue walk reads through `[$0]` as a pointer and crashed 3/3 with the
hardware word there ([#1909](https://github.com/khawkins98/NewSheep/issues/1909), PR [#2062](https://github.com/khawkins98/NewSheep/issues/2062)). `CONFIG-FP resolved=` therefore prints the effective
value, and the emulator prints `[LOWMEM-ZERO] off: ... follows NS_EXTFS_DISK_UNIT62` once.

The executable inventory contains 47 gates. The Ps mono selector admits only the
exact `f2550610`, alignment-zero patterned XOR sink after complete packet, scissor
and extent validation. It does not establish CPU/DMA backing coherence or golden
journey acceptance.

## Special selector

| Selector | Resolver | Scope/default | Explicit off | Legacy precedence |
|---|---|---|---|---|
| `NS_M18_HEAVY_68K` | `MachineHeavy68kEnabled` | NewWorld HEAVY; paravirtual off | `NS_M18_HEAVY_68K=0` | On NewWorld only, legacy `NS_M18_LIGHT_68K=0` force-HEAVY wins even when HEAVY is `0`; `NS_M18_LIGHT_68K=1` does not force HEAVY. |

## Deliberate exclusions

- `NS_NW_PIC` and `NS_NW_IRQ_CONSUME` remain default-off opt-ins.
- `NS_M18_BAT_ARENA` defaults on only inside its already-selected paged-MMU substrate; it is
  not a profile-default selector.
- `NS_M18_PROGRESS_HWM` is a default-on read-only observer, not a graduated behavior selector.
- `NS_M18_NO_*` and `NS_NW_NO_*` names are inverse opt-outs. Their primary selector is the
  disable request itself, so they do not share the `0 = explicit off` contract above.

No guest value, outcome, identity, address, or success result is changed or forged by this
policy consolidation. It changes how host configuration is resolved and reported only.
