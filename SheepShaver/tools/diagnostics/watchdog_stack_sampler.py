#!/usr/bin/env python3
"""Read-only host watchdog liveness sampler and PPC stack symbolizer (Spike 2 / G93-4).

Diagnostic instrumentation only: consumes `[dev_only]` RPCs
``RPC_METHOD_CPU_STATE_SNAPSHOT`` (44) and ``RPC_METHOD_READ_MEMORY`` (15)
alongside ``RPC_METHOD_UI_SNAPSHOT`` (17) and ``RPC_METHOD_SUBSCRIBE_EVENTS`` (48)
plus offline ``pef_traceback_scan.py`` tables.

Never imports MCP or cooperative Guest Agent channels, never writes guest state,
and NEVER recommends or triggers a forced guest-process kill.
"""
from __future__ import annotations

import json
import struct
import sys
import time
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Any, Callable, Sequence

DIAG_DIR = Path(__file__).resolve().parent
TOOLS_DIR = DIAG_DIR.parent
E2E_DIR = TOOLS_DIR.parent / "e2e"
for _p in (str(DIAG_DIR), str(E2E_DIR)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import pef_traceback_scan as pts  # noqa: E402
from sse2e import modal_alert, rpc, uidump  # noqa: E402
from sse2e._rpc_schema import METHOD_CPU_STATE_SNAPSHOT  # noqa: E402


@dataclass(frozen=True)
class TickViewSample:
    first: int
    second: int
    first_ok: bool
    second_ok: bool
    consistent: bool

    @classmethod
    def from_dict(cls, d: dict[str, Any] | None) -> "TickViewSample":
        if not isinstance(d, dict):
            return cls(0, 0, False, False, False)
        return cls(
            first=int(d.get("first", "0"), 16) if isinstance(d.get("first"), str) else 0,
            second=int(d.get("second", "0"), 16) if isinstance(d.get("second"), str) else 0,
            first_ok=bool(d.get("first_ok", False)),
            second_ok=bool(d.get("second_ok", False)),
            consistent=bool(d.get("consistent", False)),
        )


@dataclass(frozen=True)
class CpuSnapshot:
    status: str
    reason: str | None
    latency_ms: float
    request: int | None
    depth: int | None
    shadow: bool | None
    pc: int | None
    msr: int | None
    lr: int | None
    ctr: int | None
    sp: int | None
    gpr: tuple[int, ...]
    primary_ticks: TickViewSample
    emulator_ticks: TickViewSample
    pc_region: str
    msr_ee: bool | None
    msr_pr: bool | None
    mode: str

    def to_dict(self) -> dict[str, Any]:
        d = asdict(self)
        for key in ("pc", "msr", "lr", "ctr", "sp"):
            val = getattr(self, key)
            d[key + "_hex"] = f"0x{val:08x}" if val is not None else None
        d.pop("gpr", None)
        return d


@dataclass(frozen=True)
class StackFrame:
    index: int
    sp: int | None
    addr: int
    kind: str  # "pc", "lr", "backchain"
    region: str
    symbol: str | None
    offset: int | None
    symbol_source: str

    def to_dict(self) -> dict[str, Any]:
        return {
            "index": self.index,
            "sp": f"0x{self.sp:08x}" if self.sp is not None else None,
            "addr": f"0x{self.addr:08x}",
            "kind": self.kind,
            "region": self.region,
            "symbol": self.symbol,
            "offset": self.offset,
            "symbol_source": self.symbol_source,
        }


@dataclass(frozen=True)
class StackWalkResult:
    frames: tuple[StackFrame, ...]
    stop_reason: str
    uncertain: bool
    read_bytes: int
    read_calls: int
    walk_latency_ms: float

    def to_dict(self) -> dict[str, Any]:
        return {
            "frames": [f.to_dict() for f in self.frames],
            "stop_reason": self.stop_reason,
            "uncertain": self.uncertain,
            "read_bytes": self.read_bytes,
            "read_calls": self.read_calls,
            "walk_latency_ms": round(self.walk_latency_ms, 3),
        }


@dataclass(frozen=True)
class WatchdogSample:
    timestamp_s: float
    cpu: CpuSnapshot
    stack: StackWalkResult | None
    hang_state_active: bool
    modal_awaiting_input: bool
    modal_reason: str
    menu_open: bool
    ui_ticks: int | None
    ui_foreground: str | None
    ui_snapshot_ok: bool

    def to_dict(self) -> dict[str, Any]:
        return {
            "timestamp_s": round(self.timestamp_s, 3),
            "cpu": self.cpu.to_dict(),
            "stack": self.stack.to_dict() if self.stack is not None else None,
            "hang_state_active": self.hang_state_active,
            "modal_awaiting_input": self.modal_awaiting_input,
            "modal_reason": self.modal_reason,
            "menu_open": self.menu_open,
            "ui_ticks": self.ui_ticks,
            "ui_foreground": self.ui_foreground,
            "ui_snapshot_ok": self.ui_snapshot_ok,
        }


@dataclass(frozen=True)
class EpisodeVerdict:
    classification: str
    detail: str
    force_quit_recommended: bool
    uncertain: bool
    sample_count: int
    captured_count: int
    unavailable_count: int
    hang_state_seen: bool
    ticks_advanced: bool | None
    pc_changed: bool | None
    top_symbols: tuple[str, ...]
    mean_cpu_rpc_ms: float
    mean_stack_walk_ms: float

    def to_dict(self) -> dict[str, Any]:
        d = asdict(self)
        d["mean_cpu_rpc_ms"] = round(self.mean_cpu_rpc_ms, 3)
        d["mean_stack_walk_ms"] = round(self.mean_stack_walk_ms, 3)
        return d


def classify_code_addr(addr: int) -> str:
    """Classify a 32-bit PowerPC guest effective address by execution region."""
    if (0x68000000 <= addr < 0x68100000) or (0x50460000 <= addr < 0x50500000):
        return "68k_dr_arena"
    if (0x50300000 <= addr < 0x50400000) or (0x00F00000 <= addr < 0x01000000):
        return "nanokernel"
    if 0x50000000 <= addr < 0x50300000:
        return "rom_toolbox"
    if 0x00001000 <= addr < 0x40000000:
        return "ppc_ram_code"
    return "other_or_unmapped"


def parse_cpu_snapshot_json(payload: str, latency_ms: float) -> CpuSnapshot:
    """Parse JSON returned by ``RPC_METHOD_CPU_STATE_SNAPSHOT`` (44)."""
    data = json.loads(payload)
    if not isinstance(data, dict):
        raise ValueError(f"expected JSON object from CPU_STATE_SNAPSHOT, got {type(data).__name__}")
    status = str(data.get("status", "UNKNOWN"))
    reason = data.get("reason")
    if status != "CAPTURED":
        return CpuSnapshot(
            status=status,
            reason=str(reason) if reason is not None else None,
            latency_ms=latency_ms,
            request=data.get("request"),
            depth=None,
            shadow=None,
            pc=None,
            msr=None,
            lr=None,
            ctr=None,
            sp=None,
            gpr=(),
            primary_ticks=TickViewSample(0, 0, False, False, False),
            emulator_ticks=TickViewSample(0, 0, False, False, False),
            pc_region="unavailable",
            msr_ee=None,
            msr_pr=None,
            mode="unavailable",
        )
    pc = int(data["pc"], 16)
    msr = int(data["msr"], 16)
    lr = int(data["lr"], 16)
    ctr = int(data["ctr"], 16)
    gpr_raw = data.get("gpr", [])
    gpr = tuple(int(x, 16) for x in gpr_raw)
    sp = gpr[1] if len(gpr) > 1 else None
    msr_ee = bool(msr & 0x8000)
    msr_pr = bool(msr & 0x4000)
    region = classify_code_addr(pc)
    if region == "68k_dr_arena":
        mode = "68k_dr"
    elif msr_pr:
        mode = "ppc_user"
    else:
        mode = "ppc_supervisor"
    return CpuSnapshot(
        status=status,
        reason=None,
        latency_ms=latency_ms,
        request=int(data["request"]) if "request" in data else None,
        depth=int(data["depth"]) if "depth" in data else None,
        shadow=bool(data.get("shadow")) if "shadow" in data else None,
        pc=pc,
        msr=msr,
        lr=lr,
        ctr=ctr,
        sp=sp,
        gpr=gpr,
        primary_ticks=TickViewSample.from_dict(data.get("primary_ticks")),
        emulator_ticks=TickViewSample.from_dict(data.get("emulator_ticks")),
        pc_region=region,
        msr_ee=msr_ee,
        msr_pr=msr_pr,
        mode=mode,
    )


def sample_cpu_state(client: rpc.RpcClient) -> CpuSnapshot:
    """Invoke ``RPC_METHOD_CPU_STATE_SNAPSHOT`` once and measure RPC latency."""
    t0 = time.monotonic()
    payload = client.invoke_get_string(METHOD_CPU_STATE_SNAPSHOT)
    latency_ms = (time.monotonic() - t0) * 1000.0
    return parse_cpu_snapshot_json(payload, latency_ms)


def _read_guest_chunked(
    read_fn: Callable[[int, int], bytes],
    start_addr: int,
    total_len: int,
    *,
    chunk_size: int = 1024,
) -> tuple[int, bytes, int]:
    """Read up to ``total_len`` bytes across 1..1024-byte diagnostic reads.

    Skips unmapped leading chunks so callers scanning backwards before ``PC``
    recover the earliest readable contiguous suffix before ``PC``.
    Returns ``(actual_base, data_bytes, rpc_calls)``.
    """
    actual_base: int | None = None
    buf = bytearray()
    calls = 0
    pos = start_addr
    end = start_addr + total_len
    while pos < end:
        n = min(chunk_size, end - pos)
        calls += 1
        try:
            chunk = read_fn(pos, n)
        except (rpc.RpcUnavailableError, rpc.RpcRefusalError):
            if actual_base is None:
                pos += n
                continue
            break
        if actual_base is None:
            actual_base = pos
        buf.extend(chunk)
        pos += len(chunk)
    return (actual_base if actual_base is not None else start_addr), bytes(buf), calls


def symbolize_ppc_address(
    addr: int,
    read_fn: Callable[[int, int], bytes] | None,
    *,
    cache: dict[int, tuple[str | None, int | None, str]] | None = None,
    back_bytes: int = 2048,
    fwd_bytes: int = 4096,
) -> tuple[str | None, int | None, str, int, int]:
    """Symbolize a PowerPC address by scanning guest RAM for PowerOpen traceback tables.

    Returns ``(symbol_name, offset, source, bytes_read, read_calls)``.
    """
    region = classify_code_addr(addr)
    if cache is not None and (addr & ~3) in cache:
        sym, base, src = cache[addr & ~3]
        return sym, (addr - base if base is not None else None), src, 0, 0
    if region in ("68k_dr_arena", "nanokernel", "other_or_unmapped") or read_fn is None:
        return None, None, f"unsymbolized:{region}", 0, 0

    aligned = addr & ~3
    scan_start = max(0x1000, aligned - back_bytes)
    total_len = (aligned - scan_start) + fwd_bytes
    base, blob, calls = _read_guest_chunked(read_fn, scan_start, total_len)
    if not blob:
        return None, None, f"unreadable:{region}", 0, calls

    funcs = pts.scan_traceback_tables(blob, base_addr=base)
    if cache is not None:
        for fn in funcs:
            fn_start = fn.virtual_addr if fn.virtual_addr is not None else fn.func_offset
            fn_end = fn_start + (fn.tb_offset - fn.func_offset)
            for cursor in range(fn_start, fn_end, 4):
                cache[cursor] = (fn.name, fn_start, "live_ram_traceback")

    hit = pts.lookup_address(funcs, aligned)
    if hit is None:
        return None, None, f"no_traceback_table:{region}", len(blob), calls
    fn, rel = hit
    return fn.name, rel + (addr - aligned), "live_ram_traceback", len(blob), calls


def walk_ppc_stack(
    cpu: CpuSnapshot,
    read_fn: Callable[[int, int], bytes] | None,
    *,
    max_frames: int = 16,
    symbol_cache: dict[int, tuple[str | None, int | None, str]] | None = None,
) -> StackWalkResult:
    """Perform a read-only PowerOpen ABI stack backchain walk from ``cpu``.

    PowerOpen frames store ``next_sp = *(uint32_be*)sp`` and ``saved_lr = *(uint32_be*)(sp + 8)``.
    Stops cleanly and marks ``uncertain=True`` on unmapped memory, misaligned SP,
    non-increasing backchains, Mixed Mode / 68k transitions, or missing traceback tables.
    """
    t0 = time.monotonic()
    if cpu.status != "CAPTURED" or cpu.pc is None:
        return StackWalkResult(
            frames=(),
            stop_reason=f"cpu_not_captured:{cpu.status}:{cpu.reason or ''}",
            uncertain=True,
            read_bytes=0,
            read_calls=0,
            walk_latency_ms=(time.monotonic() - t0) * 1000.0,
        )

    frames: list[StackFrame] = []
    total_bytes = 0
    total_calls = 0
    uncertain = False

    def _add_frame(idx: int, sp_val: int | None, addr: int, kind: str) -> None:
        nonlocal total_bytes, total_calls, uncertain
        region = classify_code_addr(addr)
        sym, off, src, rbytes, rcalls = symbolize_ppc_address(
            addr, read_fn, cache=symbol_cache
        )
        total_bytes += rbytes
        total_calls += rcalls
        if sym is None:
            uncertain = True
        frames.append(
            StackFrame(
                index=idx,
                sp=sp_val,
                addr=addr,
                kind=kind,
                region=region,
                symbol=sym,
                offset=off,
                symbol_source=src,
            )
        )

    _add_frame(0, cpu.sp, cpu.pc, "pc")
    if cpu.pc_region in ("68k_dr_arena", "nanokernel"):
        return StackWalkResult(
            frames=tuple(frames),
            stop_reason=f"non_ppc_entry:{cpu.pc_region}",
            uncertain=True,
            read_bytes=total_bytes,
            read_calls=total_calls,
            walk_latency_ms=(time.monotonic() - t0) * 1000.0,
        )
    if cpu.lr is not None and cpu.lr != 0:
        _add_frame(1, cpu.sp, cpu.lr, "lr")

    sp = cpu.sp
    if read_fn is None or sp is None:
        return StackWalkResult(
            frames=tuple(frames),
            stop_reason="no_reader_or_sp",
            uncertain=True,
            read_bytes=total_bytes,
            read_calls=total_calls,
            walk_latency_ms=(time.monotonic() - t0) * 1000.0,
        )

    seen_sps: set[int] = set()
    stop_reason = "max_frames"
    frame_idx = len(frames)

    for _ in range(max_frames):
        if sp == 0:
            stop_reason = "stack_bottom_null"
            break
        if sp < 0x1000 or sp >= 0x40000000 or (sp & 3) != 0:
            stop_reason = "non_ppc_or_misaligned_sp"
            uncertain = True
            break
        if sp in seen_sps:
            stop_reason = "sp_cycle"
            uncertain = True
            break
        seen_sps.add(sp)

        total_calls += 1
        try:
            backchain_bytes = read_fn(sp, 4)
        except (rpc.RpcUnavailableError, rpc.RpcRefusalError):
            stop_reason = "sp_unmapped"
            uncertain = True
            break
        total_bytes += len(backchain_bytes)
        if len(backchain_bytes) < 4:
            stop_reason = "short_frame_read"
            uncertain = True
            break

        next_sp = struct.unpack(">I", backchain_bytes)[0]
        if next_sp == 0:
            stop_reason = "stack_bottom_null"
            break
        if next_sp <= sp or (next_sp - sp) > 0x100000 or (next_sp & 3) != 0 or next_sp >= 0x40000000:
            stop_reason = "mixed_mode_or_invalid_backchain"
            uncertain = True
            break

        # PowerOpen ABI: callee prolog stores caller's LR at caller_sp + 8
        # before decrementing SP, so [next_sp + 8] holds the return address
        # from next_sp into its caller.
        total_calls += 1
        try:
            caller_hdr = read_fn(next_sp, 12)
        except (rpc.RpcUnavailableError, rpc.RpcRefusalError):
            stop_reason = "caller_sp_unmapped"
            uncertain = True
            break
        total_bytes += len(caller_hdr)
        if len(caller_hdr) < 12:
            stop_reason = "short_caller_read"
            uncertain = True
            break

        saved_lr = struct.unpack(">I", caller_hdr[8:12])[0]
        if saved_lr != 0:
            _add_frame(frame_idx, next_sp, saved_lr, "backchain")
            frame_idx += 1
        sp = next_sp

    return StackWalkResult(
        frames=tuple(frames),
        stop_reason=stop_reason,
        uncertain=uncertain,
        read_bytes=total_bytes,
        read_calls=total_calls,
        walk_latency_ms=(time.monotonic() - t0) * 1000.0,
    )


def sample_watchdog_once(
    client: rpc.RpcClient,
    *,
    hang_state_active: bool = False,
    symbol_cache: dict[int, tuple[str | None, int | None, str]] | None = None,
    walk_stack: bool = True,
    ui_snapshot_enabled: bool = True,
) -> WatchdogSample:
    """Capture one correlated host watchdog sample across CPU, RAM stack, and UI."""
    now = time.monotonic()
    cpu = sample_cpu_state(client)

    def _read_fn(addr: int, length: int) -> bytes:
        return client.diagnostic_read(addr, length, deadline=time.monotonic() + 0.5)

    stack: StackWalkResult | None = None
    if walk_stack:
        stack = walk_ppc_stack(cpu, _read_fn, symbol_cache=symbol_cache)

    modal_awaiting = False
    modal_reason = "not-sampled"
    menu_open = False
    ui_ticks: int | None = None
    ui_fg: str | None = None
    ui_ok = False

    if ui_snapshot_enabled:
        try:
            raw_ui = client.ui_snapshot()
            snap = uidump.Snapshot(raw_ui)
            ui_ok = True
            ui_ticks = raw_ui.get("ticks") if isinstance(raw_ui.get("ticks"), int) else None
            fg = snap.foreground_process
            ui_fg = fg.name if fg is not None else None
            mv = modal_alert.classify(snap)
            modal_awaiting = mv.awaiting_input
            modal_reason = mv.reason
            # Open classic menu tracking suppresses normal event-loop idle and sets
            # menu tracking or exposes menu-bar open state / modal flag.
            menu_tracking = raw_ui.get("menuTracking")
            if isinstance(menu_tracking, bool):
                menu_open = menu_tracking
            elif snap.menu_bar is not None and bool(raw_ui.get("menuOpen")):
                menu_open = True
        except (rpc.RpcError, TimeoutError, OSError, ValueError) as exc:
            modal_reason = f"ui_snapshot_err:{type(exc).__name__}"

    return WatchdogSample(
        timestamp_s=now,
        cpu=cpu,
        stack=stack,
        hang_state_active=hang_state_active,
        modal_awaiting_input=modal_awaiting,
        modal_reason=modal_reason,
        menu_open=menu_open,
        ui_ticks=ui_ticks,
        ui_foreground=ui_fg,
        ui_snapshot_ok=ui_ok,
    )


def classify_episode(
    samples: Sequence[WatchdogSample],
    *,
    hang_events: Sequence[dict[str, Any]] = (),
    menu_tracking_observed: bool = False,
    missing_heartbeat: bool = False,
) -> EpisodeVerdict:
    """Classify a multi-sample observation episode without ever issuing a forced kill."""
    if not samples:
        return EpisodeVerdict(
            classification="UNKNOWN_NO_SAMPLES",
            detail="no watchdog samples collected",
            force_quit_recommended=False,
            uncertain=True,
            sample_count=0,
            captured_count=0,
            unavailable_count=0,
            hang_state_seen=False,
            ticks_advanced=None,
            pc_changed=None,
            top_symbols=(),
            mean_cpu_rpc_ms=0.0,
            mean_stack_walk_ms=0.0,
        )

    captured = [s for s in samples if s.cpu.status == "CAPTURED"]
    unavailable = [s for s in samples if s.cpu.status != "CAPTURED"]
    hang_seen = any(s.hang_state_active for s in samples) or any(
        bool(ev.get("hanging")) for ev in hang_events
    )

    ticks_vals: list[int] = []
    for s in samples:
        if s.ui_ticks is not None:
            ticks_vals.append(s.ui_ticks)
        elif (
            s.cpu.emulator_ticks.consistent
            and s.cpu.emulator_ticks.first_ok
            and s.cpu.emulator_ticks.first > 1
        ):
            ticks_vals.append(s.cpu.emulator_ticks.first)
        elif s.cpu.primary_ticks.consistent and s.cpu.primary_ticks.first_ok:
            ticks_vals.append(s.cpu.primary_ticks.first)
    ticks_advanced: bool | None = None
    if len(ticks_vals) >= 2:
        ticks_advanced = len(set(ticks_vals)) > 1 or ticks_vals[-1] > ticks_vals[0]

    pcs = [s.cpu.pc for s in captured if s.cpu.pc is not None]
    pc_changed: bool | None = (len(set(pcs)) > 1) if len(pcs) >= 2 else None

    syms: list[str] = []
    for s in captured:
        if s.stack is not None:
            for fr in s.stack.frames:
                if fr.symbol:
                    syms.append(fr.symbol)
    dedup_syms = tuple(dict.fromkeys(syms))

    mean_cpu_ms = sum(s.cpu.latency_ms for s in samples) / len(samples)
    walk_times = [s.stack.walk_latency_ms for s in samples if s.stack is not None]
    mean_walk_ms = (sum(walk_times) / len(walk_times)) if walk_times else 0.0

    modal_seen = any(s.modal_awaiting_input for s in samples)
    menu_seen = menu_tracking_observed or any(s.menu_open for s in samples)
    # NanoKernel itself runs briefly with MSR[EE]=0 during interrupt/scheduler dispatch;
    # require HangState OR >=2 non-NanoKernel MSR[EE]=0 samples to classify STALLED_MASKED_DEC.
    non_nk_ee_off = sum(
        1 for s in captured if s.cpu.msr_ee is False and s.cpu.pc_region != "nanokernel"
    )
    ee_off_sustained = non_nk_ee_off >= 2 or (len(captured) == 1 and non_nk_ee_off == 1)
    regions = {s.cpu.pc_region for s in captured}
    uncertain = len(unavailable) > 0 or any(
        s.stack is not None and s.stack.uncertain for s in captured
    )

    if hang_seen or ee_off_sustained:
        cls = "STALLED_MASKED_DEC"
        detail = "MSR[EE]=0 / masked DEC observed across CPU snapshots or HangState"
    elif modal_seen:
        cls = "MODAL_AWAITING_INPUT"
        detail = "frontmost modal dialog awaiting user action; not a hang"
    elif menu_seen:
        cls = "MENU_TRACKING"
        detail = "menu tracking active; intentional user pause, not a hang"
    elif len(captured) == 0 and len(unavailable) > 0:
        cls = "CPU_UNSERVICED_OR_DR_SPIN"
        detail = "CPU_STATE_SNAPSHOT timed out (e.g. tight 68k DR loop omitting spcflags poll)"
        uncertain = True
    elif missing_heartbeat and (ticks_advanced or pc_changed):
        cls = "HEALTHY_COMPUTE_MISSING_HEARTBEAT"
        detail = "app event-loop heartbeat absent, but guest Ticks/PC advancing with MSR[EE]=1"
    elif captured and all(
        s.cpu.pc_region == "nanokernel" and s.cpu.msr_ee is True for s in captured
    ) and any(s.cpu.msr is not None and bool(s.cpu.msr & 0x00040000) for s in captured):
        cls = "NANOKERNEL_IDLE_OR_WAIT"
        detail = "CPU in NanoKernel PwrIdle (MSR[POW]=1, MSR[EE]=1); guest sleeping in Toolbox/Delay/WNE"
    elif regions == {"68k_dr_arena"} and len(captured) >= 2 and pc_changed is False:
        cls = "SUSPECTED_68K_DR_SPIN"
        detail = "identical PC inside 68k DR arena with MSR[EE]=1 and zero PPC symbols; recommend wait/cancel, never force-kill"
        uncertain = True
    elif regions == {"68k_dr_arena"}:
        cls = "DR_68K_EXECUTION"
        detail = "guest executing inside 68k DR arena; mixed-mode/DR symbols unavailable without 68k symbol map"
        uncertain = True
    elif ticks_advanced is True and pc_changed is True:
        cls = "HEALTHY_COMPUTE"
        detail = "guest Ticks and PC both advancing cleanly with MSR[EE]=1 and no HangState"
    elif regions == {"rom_toolbox"} or (
        pc_changed is False
        and any(s.stack and any(fr.region == "rom_toolbox" for fr in s.stack.frames) for s in captured)
    ):
        cls = "MID_TOOLBOX_WAIT"
        detail = "CPU inside ROM/Toolbox with MSR[EE]=1; wait or cooperative cancel only"
    elif len(captured) >= 2 and pc_changed is False:
        cls = "SUSPECTED_PPC_SPIN"
        detail = "identical PC across snapshots with MSR[EE]=1; recommend cooperative cancel, never force-kill"
    elif ticks_advanced is True or pc_changed is True:
        cls = "HEALTHY_COMPUTE"
        detail = "guest Ticks/PC advancing cleanly with MSR[EE]=1 and no HangState"
    else:
        cls = "UNKNOWN_UNCERTAIN"
        detail = "insufficient progress evidence; never force-kill"
        uncertain = True

    return EpisodeVerdict(
        classification=cls,
        detail=detail,
        force_quit_recommended=False,
        uncertain=uncertain,
        sample_count=len(samples),
        captured_count=len(captured),
        unavailable_count=len(unavailable),
        hang_state_seen=hang_seen,
        ticks_advanced=ticks_advanced,
        pc_changed=pc_changed,
        top_symbols=dedup_syms[:8],
        mean_cpu_rpc_ms=mean_cpu_ms,
        mean_stack_walk_ms=mean_walk_ms,
    )
