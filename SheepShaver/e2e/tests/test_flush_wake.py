"""#2967 deferred JIT flush wake receipt at READY: parsed, reported, never scored."""
from sse2e import flush_wake

# Shape of the 2026-11-13 boots (lead-20261113-jit-flush-wake, w1): READY receipt.
CLEAN = ("[JIT-FLUSH-WAKE] phase=ready requests{vm_shadow=0 s1a=1 xl_arm=1 xl_alias=1279 xl_mmio=0 "
         "nks=0 vec_gate=0 fl=0} under_jit=1280 wake_seen=272006 kept=270725 pending_mask=0x00")
STUCK = CLEAN.replace("pending_mask=0x00", "pending_mask=0x18")
EXIT_ONLY = CLEAN.replace("phase=ready", "phase=exit").replace("pending_mask=0x00", "pending_mask=0x10")
OLD = CLEAN.replace(" wake_seen=272006 kept=270725 pending_mask=0x00", " wake_returns=1 kept=1 pending_now=0")


def test_clean_ready_receipt():
    w = flush_wake.read(CLEAN)
    assert w["status"] == "measured" and w["anomaly"] is False and w["pending"] == []
    assert w["requests"]["xl_alias"] == 1279 and w["kept"] == 270725
    assert flush_wake.summary(w) == "flush_wake=clean"


def test_pending_latch_at_ready_is_an_anomaly_naming_the_latches():
    w = flush_wake.read(STUCK)
    assert w["anomaly"] is True and w["pending"] == ["xl_alias", "xl_mmio"]
    assert flush_wake.summary(w) == "flush_wake=ANOMALY(pending=xl_alias,xl_mmio)"


def test_exit_receipt_alone_is_not_read():
    # A teardown request (the NVRAM checkpoint's MMIO unbind) may leave a latch at exit.
    assert flush_wake.summary(flush_wake.read(EXIT_ONLY)) == "flush_wake=unmeasured"


def test_binary_without_the_receipt_or_the_mask_is_unmeasured():
    assert flush_wake.summary(flush_wake.read("[READY] desktop settled\n")) == "flush_wake=unmeasured"
    assert flush_wake.read(OLD)["status"] == "unmeasured"
