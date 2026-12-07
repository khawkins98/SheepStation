# Schema-3 WP4 program-vector supplier experiment

This separate experiment leaves the schema-2 producer, checker, refusal and old
results unchanged. Do not load both producers into one QEMU process. It observes
one ordinary illegal or privileged stimulus with a fresh observer token. It is
not a source of guest writes, exception injection or a handler whitelist.

The producer requires the actual nonce copies, PR state, cause discontinuity to
physical `0x700`, SRR state and exact ordered vector instruction metadata at
`700, 708, 70c, 710, 714, 718, 71c, 720`. At `0x718` it latches the current
SPRG3 and r1 from uniquely bound `(name,feature)` four-byte registers, then
requires one actual big-endian non-I/O four-byte memory callback at EA=PA=
SPRG3+`0x1c`. That callback reads neither registers nor debug memory. The
following r1 and LR and the first outside-TB pre-boundary must agree with the
actual callback value and the outside LR must be `0x724`. A nonzero aligned
low-address bound limits the subject; it is **not** proof of RAM backing or of
handler ownership. Competing discontinuities, mismatches, duplicate/missing
loads, missing/ambiguous registers, unsupported modes and caps refuse.

For the exact first outside TB, a one-use callback records whether QEMU's
translation-time `qemu_plugin_insn_haddr` proxy was non-NULL. It never prints,
dereferences or treats that pointer as a guest physical address. QEMU 11.0.2's
[API implementation](https://github.com/qemu/qemu/blob/v11.0.2/plugins/api.c)
and [translator context](https://github.com/qemu/qemu/blob/v11.0.2/include/exec/translator.h)
show that the proxy derives from translation-time `host_addr` and is unavailable
for fake instructions or missing host backing; it is a proxy, not a current map
query or proof that the backing is RAM rather than ROM. The TB may have been
translated before its pre-boundary. QEMU's [mac99 source](https://github.com/qemu/qemu/blob/v11.0.2/hw/ppc/mac_newworld.c)
places machine RAM at zero and the PCI aperture high, but the plugin does not
establish the actual QEMU binary, machine configuration or runtime map. Those
need separate same-run custody. HMP `info mtree -f` uses a rendered FlatView;
two sampled maps do not prove there was no intermediate remap. A reviewed
collector must bind the actual binary/argv, PID/birth, map bytes, target and
sampling times, and explicitly resolve that temporal gap before any stronger
backing claim. Missing or unsupported proof stays unmeasured.

`qemu-wp4-program3.py` separately checks the schema-3 stream and the actual
same-run BEFORE receipt. Its structural source-to-first-boundary result is
available even while target backing remains unmeasured, but **all reported facts
also require independently authenticated same-run custody**. The checker leaves
overall status unmeasured rather than treating a structurally complete stream
as RAM, handler or full comparison qualification. Later distinct-TB and caller
return records are independent boundary witnesses; no handler completion,
return-MSR policy, guest health or cross-emulator equivalence follows. AFTER is
optional and only binds a complete, matching response. The existing schema-2
checker never parses this prefix, and this checker never parses schema-2 rows.

By default (`stop=return`, omitted), the producer stays armed until caller
return (`stub-return`) and refuses later discontinuities or `WP4_TB_BUDGET`
overflow. On Mac OS 9.2.2 `mode=illegal` runs, error-type-3 application
termination never returns to `stub-resumed`, so ordinary subsequent OS
interrupts or Finder execution would otherwise self-refuse the stream. Optional
plugin arguments `stop=outside` and `stop=continued` disarm observation
immediately after emitting `vector-target-translation-proxy` (`non_null: true`)
or `outside-next-distinct-tb`, respectively, recording `"stop"` on `armed` and
emitting `summary` with `status: "unmeasured"` and reason
`bounded-outside-observed` or `bounded-continued-observed` while ignoring
subsequent discontinuities, TBs, instructions and memory callbacks. Pre-stop
discontinuities, caps and mismatches still refuse unchanged. Check bounded-stop
streams with `qemu-wp4-program3.py --stop outside` or `--stop continued`;
mismatched `--stop` modes or supplying `--after` refuse. Bounded stops do **not**
establish target backing, handler completion, return-MSR policy, guest health,
or cross-emulator parity.

Offline producer controls compile the actual plugin source through the synthetic
QEMU API harness; they exercise both causes, current-SPRG3 lookup, 8 words,
actual callback value, target proxy and omission/order/register/shape mutants.
They are not actual QEMU or Mac OS execution. Before a live claim, use a fresh,
independently reviewed and preregistered packet with exact source, artifact,
QEMU and media identities, own PID and private nonalias media; preserve every
refusal and qualify the run separately. The 2026-11-23 parent schema-2 refused run
is not promoted by this work. This lane has not run in a live guest.

The host harness also exercises the real `0x700` branch as a separate TB and
`0x708..0x720` as one combined TB, as well as split blocks. Synthetic KDP+`0x360`
and KDP+`0x420` cases test arithmetic and callback custody only; they do not
establish additional live table regimes. A committed synthetic producer stream
keeps checker identity and refusal controls runnable without QEMU headers; the
actual-producer tests remain separately skipped when those headers are missing.
