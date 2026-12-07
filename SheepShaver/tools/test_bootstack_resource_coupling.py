#!/usr/bin/env python3
"""Source-derived controls for the three production #1575 seams."""

from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1]


def validate(files: dict[str, str]) -> str | None:
    resource = files["resource"]
    glue = files["glue"]
    handler = files["handler"]
    runtime = files["runtime"]
    reader = files["reader"]
    writer = resource.find("NsBootStackResourceWriter(type, id,")
    patch = resource.find("p[2] = htons(M68K_EMUL_OP_FIX_BOOTSTACK);", writer)
    if writer < 0 or patch < 0 or writer > patch:
        return "writer-before-patch"
    producer = resource[writer:patch]
    if ("resource_ea" not in producer or "handle_ea" not in producer or
            "resource_start" not in producer or "header_size" not in producer):
        return "original-ea-offset-capture"
    if "CheckLoad(type, id, p, size, declared_size, adr, r->a[0], vm_load.attempt);" not in handler:
        return "emulop-handle-ea"
    if not re.search(r"CheckLoad\(type, id, .*size, p, h, vm_attempt\);", resource):
        return "native-handle-ea"
    if "is_mmio(opaque, ea)" not in reader or "const uintptr_t host = resolve(opaque, ea);" not in reader:
        return "legacy-view-order"
    if "return vm_is_mmio(ea);" not in glue or "vm_do_get_real_address(ea)" not in glue:
        return "production-reader-adapter"
    if "mach_vm_read_overwrite" not in glue or "copied == size" not in glue:
        return "checked-handle-read"
    if "NsBootStackResourceHandleSlot(measured, value, fault_pc);" not in glue:
        return "handle-slot-consumer"
    if not re.search(r"NsBootStackResourceObserve\(fault_pc, opc,\s*ns_m18_vm_shadow_active_flag != 0\)", glue):
        return "actual-fetched-consumer"
    if "NsBootStackResourceHandle(pc, RAMBase, RAMSize, &r->a[1], &r->a[7]);" not in handler:
        return "actual-handler-call"
    treatment = runtime.find("const int treatment =")
    enter = runtime.find("NsBootStackResourceEnter(", treatment)
    apply = runtime.find("NsBootStackApplyTreatment((NsBootStackMode)treatment,", enter)
    leave = runtime.find("NsBootStackResourceLeave(*a1, *a7);", apply)
    if min(enter, treatment, apply, leave) < 0 or not treatment < enter < apply < leave:
        return "handler-order-and-semantics"
    return None


def main() -> int:
    baseline = {
        "resource": (ROOT / "src/rsrc_patches.cpp").read_text(),
        "glue": (ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text(),
        "handler": (ROOT / "src/emul_op.cpp").read_text(),
        "runtime": (ROOT / "src/ns_bootstack_resource_runtime.cpp").read_text(),
        "reader": (ROOT / "src/include/ns_bootstack_handle_slot_read.h").read_text(),
    }
    cases = [("baseline", baseline, None)]
    mutations = [
        ("missing-writer", "resource", "NsBootStackResourceWriter(type, id,", "NsBootStackResourceWriter_REMOVED(type, id,"),
        ("missing-emulop-handle", "handler", "CheckLoad(type, id, p, size, declared_size, adr, r->a[0], vm_load.attempt);", "CheckLoad(type, id, p, size, declared_size, adr, 0, vm_load.attempt);"),
        ("missing-native-handle", "resource", "size, p, h, vm_attempt);", "size, p, 0, vm_attempt);"),
        ("missing-mmio-precheck", "reader", "is_mmio(opaque, ea)", "false"),
        ("missing-checked-read", "glue", "mach_vm_read_overwrite", "mach_vm_read_REMOVED"),
        ("missing-slot-feed", "glue", "NsBootStackResourceHandleSlot(measured, value, fault_pc);", "NsBootStackResourceHandleSlot_REMOVED(measured, value, fault_pc);"),
        ("missing-original-ea", "resource", "ns_cl_host2mac((uint8 *)&p[2]), resource_ea,", "ns_cl_host2mac((uint8 *)&p[2]), 0u,"),
        ("guessed-opcode", "glue", "fault_pc, opc, ns_m18_vm_shadow_active_flag", "fault_pc, M68K_EMUL_OP_FIX_BOOTSTACK, ns_m18_vm_shadow_active_flag"),
        ("missing-enter", "runtime", "const int treatment = NsBootStackResourceEnter(", "const int treatment = NsBootStackResourceEnter_REMOVED("),
        ("pure-noop", "runtime", "NsBootStackApplyTreatment((NsBootStackMode)treatment,", "NsBootStackApplyTreatment_REMOVED((NsBootStackMode)treatment,"),
        ("missing-leave", "runtime", "NsBootStackResourceLeave(*a1, *a7);", "NsBootStackResourceLeave_REMOVED(*a1, *a7);"),
    ]
    for name, key, old, new in mutations:
        changed = dict(baseline)
        if changed[key].count(old) != 1:
            print(f"FAIL {name}: mutation anchor count={changed[key].count(old)}", file=sys.stderr)
            return 1
        changed[key] = changed[key].replace(old, new)
        cases.append((name, changed, "killed"))
    for name, files, expected in cases:
        result = validate(files)
        if (expected is None and result is not None) or (expected == "killed" and result is None):
            print(f"FAIL {name}: result={result}", file=sys.stderr)
            return 1
    print(f"PASS bootstack-resource-coupling cases={len(cases)} mutations={len(mutations)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
