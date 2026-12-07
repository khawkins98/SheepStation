"""#3451: the shared guest VM receipt reader (sse2e/vm_policy.py)."""
from sse2e import vm_policy

DEFAULT_ON = "\n".join([
    "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=on xlate=requested",
    "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) "
    "(#1897, #3451)",
    "[VM-STATE] state=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897)",
    "[XLATE] VM-SHADOW DECLINED ea=00000000 pa=00000000 pages=00000001 -- x",
])
HYBRID_64 = "\n".join([
    "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=off xlate=requested",
    "[VM-STATE] policy=hybrid source=default(out-of-scope: 64MiB) (#1897, #3451)",
    "[VM-STATE] decision=declined disk-asked-for-VM (#1897)",
    "[VM-STATE] state=hybrid source=default(out-of-scope: 64MiB) (disk setting decides; ON is "
    "declined) (#1897)",
])
PINNED = "\n".join([
    "[VM-STATE] policy=hybrid source=NS_M18_GUEST_VM_OFF=1 "
    "default_here=guest-controlled (#1897, #3451)",
    "[VM-STATE] decision=declined disk-asked-for-VM (#1897)",
    "[VM-STATE] state=hybrid source=NS_M18_GUEST_VM_OFF=1 (disk setting decides; ON is declined) "
    "(#1897)",
])


def test_reads_default_guest_controlled():
    ev = vm_policy.read(DEFAULT_ON)
    assert ev.policy == "guest-controlled" and ev.by_default and ev.state == "guest-controlled"
    assert ev.vm_started and not ev.declined and ev.architecture_vm == "on"
    assert ev.label() == "vm-on(guest-controlled, started)"
    assert vm_policy.policy_failures(DEFAULT_ON, disk_asks_for_vm=True) == []


def test_reads_out_of_scope_hybrid_and_explicit_pin():
    ev = vm_policy.read(HYBRID_64)
    assert ev.policy == "hybrid" and ev.policy_source == "default(out-of-scope: 64MiB)"
    assert vm_policy.policy_failures(HYBRID_64, disk_asks_for_vm=True) == []
    ev = vm_policy.read(PINNED)
    assert ev.policy == "hybrid" and ev.policy_source == "NS_M18_GUEST_VM_OFF=1"
    assert not ev.by_default
    assert vm_policy.policy_failures(PINNED, expect="hybrid", disk_asks_for_vm=True) == []


def test_expect_mismatch_fails():
    assert any("expected policy=hybrid" in r
               for r in vm_policy.policy_failures(DEFAULT_ON, expect="hybrid"))
    assert any("expected policy=guest-controlled" in r
               for r in vm_policy.policy_failures(HYBRID_64, expect="guest-controlled"))


def test_witness_must_match_the_policy():
    # A guest-controlled run cannot pass on a decline, nor a hybrid run on a VM start.
    assert vm_policy.policy_failures(DEFAULT_ON + "\n[VM-STATE] decision=declined x\n")
    no_start = DEFAULT_ON.replace("[XLATE] VM-SHADOW DECLINED", "[XLATE] other")
    assert any("VM-shadow" in r for r in vm_policy.policy_failures(no_start, disk_asks_for_vm=True))
    assert vm_policy.policy_failures(no_start, disk_asks_for_vm=False) == []
    no_decline = HYBRID_64.replace("[VM-STATE] decision=declined", "[VM-STATE] other")
    assert any("decision=declined" in r
               for r in vm_policy.policy_failures(no_decline, disk_asks_for_vm=True))
    assert vm_policy.policy_failures(no_decline, disk_asks_for_vm=False) == []
    # The [ARCHITECTURE] vm= field must agree with the policy.
    assert vm_policy.policy_failures(DEFAULT_ON.replace("vm=on", "vm=off"))
    assert vm_policy.policy_failures(HYBRID_64.replace("vm=off", "vm=on"))


def test_fallback_states_and_missing_policy_fail_closed():
    assert any("forced-zero" in r for r in vm_policy.policy_failures(
        HYBRID_64 + "\n[VM-STATE] state=forced-zero source=x (#1897)\n"))
    switched = HYBRID_64.replace("state=hybrid", "state=switched-off")
    assert any("hybrid fallback" in r for r in vm_policy.policy_failures(switched))
    legacy = "[VM-STATE] state=hybrid\n[VM-STATE] decision=declined\n"
    assert any("policy=" in r for r in vm_policy.policy_failures(legacy))
    assert vm_policy.read("").label() == "vm-unmeasured"


def test_pin_constants():
    assert vm_policy.PIN_HYBRID_ENV == {"NS_M18_GUEST_VM_OFF": "1"}
    assert vm_policy.PIN_HYBRID_ASSIGNMENT == "NS_M18_GUEST_VM_OFF=1"


def test_forced_zero_with_trailing_text_is_read():
    # A state line whose tail is not ` source=...` must still be read (red team on #3677).
    log = DEFAULT_ON + "\n[VM-STATE] state=forced-zero (failed VM; StartVM gave up) (#1897)\n"
    assert vm_policy.read(log).state == "forced-zero"
    assert any("forced-zero" in r for r in vm_policy.policy_failures(log))
    # The usual `source=` form keeps its source text.
    assert vm_policy.read(DEFAULT_ON).states[-1][1] == "default(scope=exact-v02.28/coherent/256MiB)"
