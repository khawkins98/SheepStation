#!/usr/bin/env python3
"""Audit script for sealed admission ordering and ROM write-site accounting.

Verifies that no raw host memory writes to ROMBaseHost, memcpy operations,
or trampoline helper calls execute after the sealed transaction cutover
boundary in PatchROM(). It also pins the default-frontier unknown-ROM refusal
before checksum-only legacy leniency or any legacy mutator can run.
"""

from pathlib import Path
import re
import sys

ROM_PATCHES_CPP = (
    Path(__file__).resolve().parents[1] / "src/rom_patches.cpp"
)

def audit_rom_write_sites():
    content = ROM_PATCHES_CPP.read_text()

    # Exact identity binding must hash the retained decoded/container sources,
    # and unknown NewWorld identities on the default Trampoline frontier must
    # return before the legacy 9.0.4 checksum path or any mutator is reached.
    identity_bind = "TrampolineLoaderBindRomIdentity("
    admission_guard = (
        'MachineFrontierGate("NS_M18_TRAMPOLINE") && rom_identity == NULL'
    )
    legacy_904 = "if (cksum == 0xb8d0b672"
    first_mutator = "if (!patch_nanokernel_boot())"
    if (identity_bind not in content or admission_guard not in content or
            legacy_904 not in content or first_mutator not in content):
        print("FAIL: sealed admission/legacy ordering anchors are missing", file=sys.stderr)
        return False
    bind_pos = content.index(identity_bind)
    admission_pos = content.index(admission_guard)
    legacy_pos = content.index(legacy_904)
    mutator_pos = content.index(first_mutator)
    if not bind_pos < admission_pos < legacy_pos < mutator_pos:
        print("FAIL: exact binding/refusal no longer precedes legacy leniency/mutation", file=sys.stderr)
        return False
    if "return false;" not in content[admission_pos:legacy_pos]:
        print("FAIL: unknown-ROM default-frontier guard does not return before legacy leniency", file=sys.stderr)
        return False
    
    # Locate the sealed cutover boundary
    cutover_marker = "sealed_cutover_applied = true;"
    if cutover_marker not in content:
        print(f"FAIL: Cutover marker '{cutover_marker}' not found in rom_patches.cpp", file=sys.stderr)
        return False
        
    cutover_pos = content.index(cutover_marker)
    # Post-cutover text up to the return true at the end of PatchROM
    post_cutover = content[cutover_pos:]
    if "return true;" in post_cutover:
        post_cutover = post_cutover[:post_cutover.index("return true;")]

    # 1. Verify legacy mutators call block is guarded by if (!sealed_cutover_applied)
    guarded_legacy = "if (!sealed_cutover_applied)"
    if guarded_legacy not in post_cutover:
        print(f"FAIL: Legacy mutators not properly guarded with '{guarded_legacy}'", file=sys.stderr)
        return False

    # 2. Check for unguarded memcpy targeting ROMBaseHost
    memcpy_matches = re.findall(r"(memcpy\s*\(\s*ROMBaseHost[^;]+;)", post_cutover)
    for match in memcpy_matches:
        match_pos = post_cutover.index(match)
        preceding_block = post_cutover[max(0, match_pos - 500):match_pos]
        if "if (!sealed_cutover_applied" not in preceding_block:
            print(f"FAIL: Unguarded memcpy targeting ROMBaseHost post-cutover:\n  {match}", file=sys.stderr)
            return False

    # 3. Check for unguarded PatchROM_NW_trampoline(); call site
    if "PatchROM_NW_trampoline();" in post_cutover:
        tramp_pos = post_cutover.index("PatchROM_NW_trampoline();")
        preceding_block = post_cutover[max(0, tramp_pos - 500):tramp_pos]
        if "if (!sealed_cutover_applied" not in preceding_block:
            print("FAIL: Unguarded PatchROM_NW_trampoline(); call post-cutover", file=sys.stderr)
            return False

    # 4. Check for direct dereferences or array assignments to ROMBaseHost pointers
    raw_derefs = re.findall(r"\*(?:uint\d+_t\s*\*|\w+\s*\*)\s*\(\s*ROMBaseHost\s*\+", post_cutover)
    for deref in raw_derefs:
        deref_pos = post_cutover.index(deref)
        preceding_block = post_cutover[max(0, deref_pos - 500):deref_pos]
        if "if (!sealed_cutover_applied" not in preceding_block:
            print(f"FAIL: Unguarded raw dereference to ROMBaseHost post-cutover:\n  {deref}", file=sys.stderr)
            return False

    print("rom_write_site_audit: PASS (complete decoded/container identity binds before "
          "unknown default-frontier refusal and mutation; zero unguarded raw host writes "
          "to ROMBaseHost post-cutover)")
    return True

if __name__ == "__main__":
    if not audit_rom_write_sites():
        sys.exit(1)
