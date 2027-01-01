"""The two-disc proof must distinguish the Apple CD desktop from the target desktop."""
import pytest

from run_os93_guest_install import verify_boot
from sse2e import session

BOTH = """[ARCHITECTURE] architecture=coherent rom=v02.28
[NVRAM-NATIVE-WIRE] OWNER admitted generation=1
[UI-AUTH] AF0-LIVE t_ms=0 phase=0 from=none to=0000
[DISK-BOOTDEV] /chosen bootpath '/pci/mac-io/ata-3/atapi-disk@0:8'
[SYSV] osVersion=0x0922
[READY] desktop settled
"""
RESTART = f"""{session.CUDA_UNWIND_MARKER}
{session.NVRAM_RESTART_RETAINED_MARKER}
{session.RESTART_REBIND_MARKER}
[OF-BOOTDEV] /chosen bootpath from NVRAM common boot-device='target' -> '/pci/mac-io/ata-3/ata-disk@1:6'
[UI-AUTH] AF0-LIVE t_ms=30 phase=0 from=ffff to=0000
[SYSV] osVersion=0x0922
[READY] desktop settled
[ATAPI-MEDIA] guest-ejected
"""
STOP = session.POWERDOWN_ACK_MARKER


def test_install_and_media_free_boot_have_different_evidence():
    assert verify_boot(BOTH + RESTART + STOP, cold=False)["guest_resets"] == 1
    cold = BOTH.replace("atapi-disk@0:8", "ata-disk@0:6") + STOP
    assert verify_boot(cold, cold=True)["guest_resets"] == 0
    with pytest.raises(RuntimeError, match="standalone"):
        verify_boot(BOTH + STOP, cold=True)
    with pytest.raises(RuntimeError, match="standalone"):
        verify_boot(cold + "\n[DISK-CLASSIC] MOUNTED", cold=True)


@pytest.mark.parametrize("missing", [
    session.CUDA_UNWIND_MARKER, session.NVRAM_RESTART_RETAINED_MARKER, session.RESTART_REBIND_MARKER,
    "[SYSV]", "[READY]", "ata-disk@1:6", "[ATAPI-MEDIA] guest-ejected", "[UI-AUTH]",
])
def test_pre_restart_receipts_cannot_satisfy_restart(missing):
    with pytest.raises(RuntimeError):
        verify_boot(BOTH + RESTART.replace(missing, "") + STOP, cold=False)


def test_extra_boot_or_unhealthy_guest_is_rejected():
    with pytest.raises(RuntimeError, match="reset count"):
        verify_boot(BOTH + RESTART + RESTART + STOP, cold=False)
    with pytest.raises(RuntimeError, match="shutdown"):
        verify_boot(BOTH + RESTART, cold=False)
    with pytest.raises(RuntimeError, match="post-restart shutdown"):
        verify_boot(BOTH + STOP + "\n" + RESTART, cold=False)
    with pytest.raises(RuntimeError, match="unhealthy"):
        verify_boot(BOTH + RESTART + "[UI-AUTH] AF0-LIVE t_ms=8 phase=0 from=0000 to=000b\n" + STOP,
                    cold=False)
