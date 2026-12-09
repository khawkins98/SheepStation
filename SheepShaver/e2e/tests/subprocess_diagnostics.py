"""Timeout evidence for private, offline admission subprocesses only."""

import os
import select
import subprocess
import sys
import threading
from contextlib import contextmanager


TAIL_BYTES = 16 * 1024


@contextmanager
def _shell_trace(env):
    child_env = env.copy()
    if sys.platform != "linux":
        # macOS /bin/bash 3.2 lacks BASH_XTRACEFD; xtrace there would pollute stderr.
        yield child_env, (), lambda: b""
        return
    read_fd, write_fd = os.pipe()
    os.set_blocking(read_fd, False)
    stop = threading.Event()
    lock = threading.Lock()
    tail = bytearray()

    def drain_ready():
        # Keep draining after reaching the cap: blocking the trace pipe would change
        # the admission command's behavior. Only the most recent bytes are retained.
        with lock:
            for _ in range(64):
                try:
                    chunk = os.read(read_fd, 8192)
                except BlockingIOError:
                    break
                if not chunk:
                    break
                tail.extend(chunk)
                del tail[:-TAIL_BYTES]

    def drain():
        try:
            while not stop.is_set():
                if select.select([read_fd], [], [], 0.05)[0]:
                    drain_ready()
        finally:
            os.close(read_fd)

    def snapshot():
        drain_ready()
        with lock:
            return bytes(tail)

    reader = threading.Thread(target=drain, daemon=True)
    reader.start()
    child_env["SHELLOPTS"] = ":".join(filter(None, [env.get("SHELLOPTS", ""), "xtrace"]))
    child_env["BASH_XTRACEFD"] = str(write_fd)
    child_env["PS4"] = "+${EPOCHREALTIME} pid=${BASHPID} ${BASH_SOURCE}:${LINENO}: "
    try:
        yield child_env, (write_fd,), snapshot
    finally:
        stop.set()
        os.close(write_fd)
        reader.join(timeout=1)


def _process_tree(pid):
    # No command arguments: a shared host's unrelated process arguments are not evidence.
    try:
        census = subprocess.run(
            ["ps", "-axo", "pid=,ppid=,stat=,etime=,comm="],
            capture_output=True, text=True, timeout=2,
        )
    except (OSError, subprocess.TimeoutExpired) as error:
        return f"process census unavailable: {type(error).__name__}\n"
    if census.returncode:
        return f"process census failed: rc={census.returncode}\n"
    rows = {}
    for line in census.stdout.splitlines():
        fields = line.split(None, 2)
        if len(fields) == 3 and fields[0].isdigit() and fields[1].isdigit():
            rows[int(fields[0])] = (int(fields[1]), line)
    descendants = {pid}
    while True:
        added = {child for child, (parent, _) in rows.items() if parent in descendants}
        if added <= descendants:
            break
        descendants.update(added)
    related = set(descendants)
    cursor = pid
    while cursor in rows:
        parent = rows[cursor][0]
        if parent in related:
            break
        related.add(parent)
        cursor = parent
    lines = [rows[key][1] for key in sorted(related) if key in rows]
    return "PID PPID STAT ELAPSED COMM\n" + "\n".join(lines[:128]) + "\n"


def run_with_timeout_diagnostics(command, *, cwd, env, timeout, artifacts):
    """Keep the caller's result/deadline; attach bounded evidence to the same timeout."""
    trace_path = artifacts / "admission-shell.trace"
    process_path = artifacts / "admission-processes.txt"
    with _shell_trace(env) as (child_env, pass_fds, trace_tail):
        child = subprocess.Popen(
            command, cwd=cwd, env=child_env, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE, text=True, pass_fds=pass_fds,
        )
        try:
            stdout, stderr = child.communicate(timeout=timeout)
        except subprocess.TimeoutExpired as error:
            try:
                # Sample before killing the owned child; subprocess.run has already
                # killed it when its caller sees TimeoutExpired, losing the stuck helper.
                processes = _process_tree(child.pid)
                process_path.write_text(processes[:TAIL_BYTES])
                tail = trace_tail()
                trace_path.write_bytes(tail)
                error.add_note(
                    f"admission timeout evidence: pid={child.pid}\n"
                    f"processes={process_path}\n{processes[:TAIL_BYTES]}"
                    f"trace={trace_path} (last {TAIL_BYTES} bytes)\n"
                    f"{tail.decode('utf-8', errors='replace')}"
                )
            except OSError as diagnostic_error:
                error.add_note(f"admission timeout evidence unavailable: {diagnostic_error}")
            finally:
                child.kill()
                try:
                    child.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    error.add_note("owned admission child did not reap within 5s after SIGKILL")
            raise
        finally:
            child.stdout.close()
            child.stderr.close()
        try:
            trace_path.write_bytes(trace_tail())
        except OSError:
            pass  # Successful command results must not depend on diagnostic storage.
        return subprocess.CompletedProcess(command, child.returncode, stdout, stderr)
