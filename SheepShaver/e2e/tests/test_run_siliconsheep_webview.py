import subprocess
import sys

import run_siliconsheep_webview as webview


def test_webview_shares_only_its_non_install_stages(monkeypatch, tmp_path):
    commands = []

    def run(command, **_kwargs):
        commands.append(command)
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.setattr(webview.subprocess, "run", run)
    monkeypatch.setattr(webview, "read_manifest", lambda _library: [{"id": "mac-1"}])
    assert webview.main(["--work", str(tmp_path), "--iso", str(tmp_path / "media.iso")]) == 0
    create, install, reopen, shared = commands
    for command, stage in [(create, "create"), (reopen, "return"), (shared, "shared-folder")]:
        assert command[:5] == [str(webview.native.HOST_LEASE), "shared", "--purpose",
                               f"packaged WebView {stage}", "--"]
    assert install[:2] == [sys.executable, str(webview.HERE / "run_native_atapi_install.py")]
    assert "--existing-library" in install and "--existing-vm-id" in install


def test_webview_exports_one_claimed_webdriver_port_to_both_wdio_stages(monkeypatch, tmp_path):
    """#3683: both wdio stages (create, return) carry this run's claimed TAURI_WEBDRIVER_PORT."""
    from sse2e import ports

    envs = {}

    def run(command, **kwargs):
        if "wdio" in command:
            envs[kwargs["env"]["NS_SILICONSHEEP_UI_TEST_PHASE"]] = kwargs["env"]
        return subprocess.CompletedProcess(command, 0)

    monkeypatch.delenv("TAURI_WEBDRIVER_PORT", raising=False)
    monkeypatch.setattr(ports, "webdriver_port", lambda: 4466)
    monkeypatch.setattr(webview.subprocess, "run", run)
    monkeypatch.setattr(webview, "read_manifest", lambda _library: [{"id": "mac-1"}])
    assert webview.main(["--work", str(tmp_path), "--iso", str(tmp_path / "media.iso")]) == 0
    assert set(envs) == {"create", "return"}
    assert {env["TAURI_WEBDRIVER_PORT"] for env in envs.values()} == {"4466"}


def test_webview_without_a_port_is_unmeasured_not_a_traceback(monkeypatch, tmp_path, capsys):
    from sse2e import ports

    def unavailable():
        raise ports.PortUnavailable("FATAL-HARNESS: no free WebDriver port in 4450-4499")

    monkeypatch.delenv("TAURI_WEBDRIVER_PORT", raising=False)
    monkeypatch.setattr(ports, "webdriver_port", unavailable)
    monkeypatch.setattr(webview.subprocess, "run",
                        lambda *a, **k: (_ for _ in ()).throw(AssertionError("nothing may run")))
    assert webview.main(["--work", str(tmp_path), "--iso", str(tmp_path / "media.iso")]) == 2
    assert "UNMEASURED: FATAL-HARNESS" in capsys.readouterr().err
