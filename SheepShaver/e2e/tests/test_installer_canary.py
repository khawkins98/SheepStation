import json

import pytest

import run_installer_canary as canary
import run_siliconsheep_install as installer


def test_canary_clock_overlays_are_opt_in(monkeypatch, tmp_path):
    monkeypatch.setenv("NS_TIME_MODE", "host")
    monkeypatch.delenv(installer.INSTALLER_CANARY_ENV, raising=False)
    assert "NS_TIME_MODE" not in installer.launch_overlays(tmp_path)
    monkeypatch.setenv(installer.INSTALLER_CANARY_ENV, "1")
    overlays = installer.launch_overlays(tmp_path)
    assert overlays["NS_TIME_MODE"] == "deterministic"
    assert overlays["NS_VIRT_TICK_UNITS"] == "400000"
    assert overlays["NS_GUEST_CLOCK"] == "host"


@pytest.mark.parametrize("patched, result, status, rc", [
    (False, "DRIVER-UPDATE-STALL", "EXPECTED-OFF", 3),
    (True, "PASS", "OK", 0),
])
def test_canary_requires_named_result_and_runtime_receipts(tmp_path, patched, result, status, rc):
    log = tmp_path / "installer-boot.log"
    clock = "[VIRT-TICK] ARMED mode=icount units_per_tick=400000"
    boot_text = "\n".join([
        "[TIME-MODE] preset=deterministic", clock,
        "[VIRT-CLOCK] ARMED mode=icount", "[VIRT-EVENTS] ARMED mode=cpu",
        "[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=on",
        "[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) "
        "(#1897, #3451)",
        "[SYSV] osVersion=0x0922", "[JIT-FASTPATH] when=exit state=LIVE",
    ])
    log.write_text(boot_text)
    evidence = tmp_path / canary.native.INSTALLER_RUN_EVIDENCE
    receipt = {
        "installerPatchReceipt": {"verdict": status, "summarySource": "exit"},
        "copyStageVerdict": {"verdict": result, "facts": {"dsErr": {"status": "clean"}}},
    }
    evidence.write_text(json.dumps(receipt))
    (tmp_path / "copy-phase.json").write_text(json.dumps({"verdict": result}))
    assert canary.check_arm(tmp_path, rc, patched=patched) == result
    # #3451: a disagreeing or missing VM policy receipt refuses the arm.
    log.write_text(boot_text.replace("vm=on", "vm=off"))
    with pytest.raises(ValueError, match="VM receipts disagree"):
        canary.check_arm(tmp_path, rc, patched=patched)
    log.write_text(boot_text)
    with pytest.raises(ValueError, match=r"\(rc=1\)$"):
        canary.check_arm(tmp_path, 1, patched=patched)
    if not patched:
        receipt["copyStageVerdict"]["verdict"] = "COPY-TIMEOUT"
        evidence.write_text(json.dumps(receipt))
        with pytest.raises(ValueError, match="got COPY-TIMEOUT"):
            canary.check_arm(tmp_path, rc, patched=patched)
        receipt["copyStageVerdict"]["verdict"] = result
        for facts in ({}, {"dsErr": {"status": "unmeasured"}}):
            receipt["copyStageVerdict"]["facts"] = facts
            evidence.write_text(json.dumps(receipt))
            with pytest.raises(ValueError, match="requires measured clean DSErrCode"):
                canary.check_arm(tmp_path, rc, patched=patched)
        receipt["copyStageVerdict"]["facts"] = {"dsErr": {"status": "clean"}}

    receipt["installerPatchReceipt"]["summarySource"] = "ready"
    evidence.write_text(json.dumps(receipt))
    with pytest.raises(ValueError, match="expected exit patch receipt"):
        canary.check_arm(tmp_path, rc, patched=patched)
    log.write_text(boot_text.replace(clock, clock.replace("400000", "100000")))
    with pytest.raises(ValueError, match="missing installer boot witness"):
        canary.check_arm(tmp_path, rc, patched=patched)
