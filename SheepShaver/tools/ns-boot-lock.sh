#!/bin/bash
# ns-boot-lock.sh -- shared/exclusive boot admission (parallel outcome-only boots).
#
# Usage:
#   ns-boot-lock.sh shared    [--purpose TEXT] [--wait SECONDS] [--refuse-rc N]
#                             [--status-lines] -- COMMAND...
#   ns-boot-lock.sh exclusive [--purpose TEXT] [--wait SECONDS] [--drain-wait SECONDS]
#                             [--refuse-rc N] [--measurement] -- COMMAND...
#   ns-boot-lock.sh status
#
# WHY (technical): every boot used to hold the one mkdir lock /tmp/ns-boot-lock, so
# the host ran one guest at a time although ss-slot-boot.sh isolates prefs, NVRAM,
# logs, VNC ports and (with a private disk copy) media per slot. That serialisation
# dates from when guest time was host time and host load changed outcomes (#1608);
# the clamp clock is the default since #2073. Plain terms: outcome-only boots ("did
# it reach Finder / crash / pass?") may now run NS_BOOT_SHARED_MAX (default 3) at a
# time, while a timing or benchmark run still gets the host to itself.
#
# HOW:
#   shared     takes one token directory $NS_BOOT_SHARED_ROOT/tokenK (atomic mkdir,
#              K < NS_BOOT_SHARED_MAX). It waits while the exclusive lock
#              ($NS_BOOT_LOCK_ROOT) or the machine-wide benchmark lease
#              ($NS_HOST_EXCLUSIVE_ROOT/lock) exists, and re-checks both after taking
#              its token so it can never overlap an exclusive holder that won a race.
#   exclusive  takes $NS_BOOT_LOCK_ROOT exactly as the hand-rolled `mkdir` protocol
#              does (same owner file), then waits for every live shared token to
#              drain before running COMMAND.
# Both run COMMAND as a child and release on every exit path. TERM, HUP, USR1 and USR2
# are FORWARDED to the child and the lock is released only after it exits (2026-11-08):
# `sheep boot` now runs ss-slot-boot.sh under a shared token, and the wrapper's own
# signal trap is what retains its [DUMP-DONE]-aware teardown. Exiting on TERM would
# orphan the emulator in a slot. INT is not re-sent: a terminal Ctrl-C already reaches
# the whole process group.
#
# Wait bounds (Ken, 2026-11-08: one bound): --wait defaults to NS_HOST_WAIT (7200 s).
# --drain-wait bounds the shared-boot drain separately (default: --wait), so the golden
# path can refuse an occupied exclusive lock at once (--wait 0) and still drain running
# shared boots. --refuse-rc sets the exit status of an admission timeout (default 3),
# so a caller can tell "not admitted" from the command's own status.
# --status-lines (shared only, opt-in; #2979) adds machine-readable [BOOT-ADMISSION] lines on
# stderr for a supervising app; see admission() below. Without it nothing printed changes.
# Reclaim follows README-slots "the /tmp/ns-boot-lock owner file": a LIVE owner pid
# is never reclaimed; a DEAD pid is reclaimed after a 60 s re-check; a lock with no
# pid is reclaimed only once older than 16 min. Every reclaim appends one line to
# /tmp/ns-boot-lock.reclaims.
#
# WHAT IT DOES NOT ESTABLISH: that concurrent boots are timing-comparable (they are
# not -- use `exclusive` plus the registered load gate for any timing claim); that a
# hand-rolled `mkdir /tmp/ns-boot-lock` waits for shared holders (it does not -- use
# `exclusive`); or media isolation (launch through ss-slot-boot.sh / sheep boot so
# each run has its own slot and disk copy). Launch shared runs WITHOUT
# ss-slot-boot.sh --exclusive: that flag drains every emulator on the host.
set -uo pipefail
ORIGINAL_ARGS=("$@")

LOCK_ROOT="${NS_BOOT_LOCK_ROOT:-/tmp/ns-boot-lock}"
SHARED_ROOT="${NS_BOOT_SHARED_ROOT:-/tmp/ns-boot-shared}"
HOSTX_ROOT="${NS_HOST_EXCLUSIVE_ROOT:-/tmp/ss-host-exclusive}"
SHARED_MAX="${NS_BOOT_SHARED_MAX:-3}"
GRACE_S="${NS_BOOT_LOCK_GRACE_S:-60}"
UNATTRIBUTED_S="${NS_BOOT_LOCK_UNATTRIBUTED_S:-960}"
POLL_S="${NS_BOOT_LOCK_POLL_S:-5}"
RECLAIMS="${NS_BOOT_LOCK_RECLAIMS:-/tmp/ns-boot-lock.reclaims}"

log() { printf 'ns-boot-lock: %s\n' "$*" >&2; }

# Machine-readable admission progress for a supervising app (#2979), printed ONLY with
# --status-lines. WHY (technical): the human lines above are prose a CLI user reads, and the
# shared waiter printed the same "waiting for a shared boot token" line whether the cap was
# full or an exclusive holder was draining the host, so an app could not say why, how long,
# or that the wait had ended in a refusal. Plain terms: SheepStation showed a Mac that looked
# hung for up to two hours. One line per state change, fixed `key=value` grammar:
#   [BOOT-ADMISSION] state=waiting reason=shared-cap|exclusive|stale bound_s=N max=N
#   [BOOT-ADMISSION] state=admitted waited_s=N [via=parent]
#   [BOOT-ADMISSION] state=timeout reason=... waited_s=N bound_s=N
# `stale` means a dead holder's token is in its reclaim grace re-check. Holder pids, paths
# and purposes are deliberately absent: an end user's app has no use for them. It does not
# establish who holds the tokens (an app Mac, a CLI boot or a gate's shared run all count).
STATUS_LINES=0
WAIT_REASON=""
admission() { [[ "$STATUS_LINES" == 1 ]] && printf '[BOOT-ADMISSION] %s\n' "$*" >&2; return 0; }
announce_wait() {  # $1 reason; once per change of reason
    [[ "$STATUS_LINES" == 1 && "$1" != "$WAIT_REASON" ]] || return 0
    WAIT_REASON="$1"
    admission "state=waiting reason=$1 bound_s=$wait_s max=$SHARED_MAX"
}

# Sleep so that a TERM or INT trap runs at once instead of after the sleep (#2979). A
# foreground `sleep` defers the trap, so an app's Cancel during a wait -- or during a dead
# holder's 60 s reclaim grace -- stalled until the sleep ended. The trap kills $NAP_PID.
NAP_PID=""
nap() { sleep "$1" & NAP_PID=$!; wait "$NAP_PID" 2>/dev/null; NAP_PID=""; }
# Python helpers run isolated: caller cwd, PYTHONPATH and site hooks must not execute
# code before admission; the guest command retains its original cwd and environment.
# Bounded admission already records integer epoch due/deadline values. Sleeping their
# difference from floor(now) adds the current fractional second to the wake-up. Compute the
# remaining fraction in the child WHEN it runs; do not change the recorded grace origin.
# A failed/interrupted waiter never authorizes removal; a backward clock step fails this pass.
ABSOLUTE_NAP_PY='import sys, time
try:
    deadline = int(sys.argv[1])
    remaining = deadline - time.time()
    if remaining > 0:
        time.sleep(remaining)
    if time.time() < deadline:
        sys.exit(1)
except (ValueError, OverflowError, OSError):
    sys.exit(1)'
nap_until() {
    local rc=0
    python3 -I -S -c "$ABSOLUTE_NAP_PY" "$1" & NAP_PID=$!
    wait "$NAP_PID" 2>/dev/null || rc=$?
    NAP_PID=""
    return "$rc"
}
die() { log "ERROR: $*"; exit 2; }
now() { date +%s; }
iso() { date -u +%Y-%m-%dT%H:%M:%SZ; }

# ---- files under the lock roots are untrusted input (#3021) -------------------------------------
# WHY (technical): the roots live under /tmp (sticky, world-writable), so another local account
# can plant a symlink, fifo, hard link or directory at any path there, and write any text into
# an owner file it creates. Following a planted symlink turned our reclaim-log append into a
# write of attacker-chosen text into a file of the victim's (a shell start-up file, executed by
# the victim's next shell), and `chmod 1777` of a symlinked root changed the mode of a
# victim-owned directory; a planted fifo made a plain `cat` of an owner file hang past every
# bound. Plain terms: another user on the same Mac could make your next boot rewrite or unlock
# your own files. RULE: every open under a root goes through lockfs below: the directory and
# the file are opened O_NOFOLLOW (a symlink is refused, never followed), non-blocking (a fifo is
# refused, never waited on), and checked by fstat (a regular file; for an append also a link
# count of 1, so a hard link to someone's file is refused); creates are O_EXCL inside a
# directory opened by fd and owned by us; modes are set with fchmod on that fd, never by path.
# Text read back is data: bytes outside printable ASCII, tab and newline become '?', and at most
# LOCKFS_MAX bytes are read. Numeric fields are matched by strict regexes before any use.
# Root authority survives helper exits in inherited directory descriptors. Trusted ancestors
# are required; a foreign sticky endpoint is allowed but never grants full-path mutation.
# Its owner can still rename/clutter entries or replace the root (denial of service). Root
# replacement refuses publication/admission; cleanup retains the original claim identity.
# Recursive cleanup never traverses a replacement entry; a final empty-entry rmdir race
# remains possible. This is not cap enforcement against a malicious noncooperating account.
LOCKFS_MAX=4096
LOCKFS_PY='import fcntl, json, os, stat, subprocess, sys, time
# -I ignores PYTHONDONTWRITEBYTECODE; suppress __pycache__ writes without shifting argv (#3646).
sys.dont_write_bytecode = True
cmd, path = sys.argv[1], sys.argv[2]
MAX = int(sys.argv[4]) if cmd in ("read", "append") and len(sys.argv) > 4 else 4096
DIR = os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK | getattr(os, "O_DIRECTORY", 0)
def inode(st):
    return (st.st_dev, st.st_ino)
def trusted(st):
    return st.st_uid in (0, os.geteuid()) and (not st.st_mode & 0o022 or bool(st.st_mode & stat.S_ISVTX))
def ancestry(path):
    if ".." in path.split("/"):
        raise OSError("parent traversal is not supported; use an explicit trusted path")
    # Resolve aliases only while their containing directory and link owner are trusted.
    # A foreign shared endpoint is allowed below, never as an intermediate ancestor.
    todo = os.path.abspath(path).split("/")[1:]
    fd, links = os.open("/", DIR), 0
    while todo:
        name = todo.pop(0)
        if name in ("", "."):
            continue
        if name == "..":
            raise OSError("parent traversal is not supported")
        st = os.stat(name, dir_fd=fd, follow_symlinks=False)
        if stat.S_ISLNK(st.st_mode):
            links += 1
            if st.st_uid not in (0, os.geteuid()) or links > 40:
                raise OSError("untrusted directory alias")
            target = os.readlink(name, dir_fd=fd)
            if target.startswith("/"):
                os.close(fd)
                fd = os.open("/", DIR)
            todo = target.split("/") + todo
            continue
        child = os.open(name, DIR, dir_fd=fd)
        st = os.fstat(child)
        if not trusted(st):
            os.close(child)
            raise OSError("unsafe ancestor; choose a root under trusted directories")
        os.close(fd)
        fd = child
    return fd
def table():
    data = json.loads(os.environ.get("_NS_BOOT_ROOT_BINDINGS", "{}"))
    if not data:
        raise OSError("missing root bindings")
    for entry in data.values():
        st = os.fstat(entry["fd"])
        if not stat.S_ISDIR(st.st_mode) or inode(st) != tuple(entry["id"]):
            raise OSError("invalid root descriptor")
    return data
def root_current(entry):
    if "parent" in entry:
        return inode(os.stat(entry["name"], dir_fd=entry["parent"], follow_symlinks=False)) == tuple(entry["id"])
    return True
def location(path, stale=False):
    path = os.path.abspath(path)
    for base, entry in sorted(table().items(), key=lambda item: -len(item[0])):
        if path == base or os.path.dirname(path) == base:
            if not stale and not root_current(entry):
                raise OSError("accepted root changed")
            return entry["fd"], "." if path == base else os.path.basename(path)
    raise OSError("path has no retained root authority")
def bootstrap(script, shell, args):
    if not all(op in os.supports_dir_fd for op in (os.open, os.stat, os.mkdir, os.unlink, os.rmdir)) or os.listdir not in os.supports_fd:
        raise OSError("descriptor-relative directory operations are unavailable")
    if args and args[0] == "__slots":
        if ".." in args[1].split("/"):
            raise OSError("parent traversal is not supported; use an explicit trusted path")
        target = os.path.abspath(args[1])
        parent = ancestry(os.path.dirname(target))
        name = os.path.basename(target)
        try:
            os.mkdir(name, 0o755, dir_fd=parent)
        except FileExistsError:
            pass
        fd = os.open(name, DIR, dir_fd=parent)
        st = os.fstat(fd)
        if st.st_uid != os.geteuid() or st.st_mode & 0o022:
            raise OSError("slot root must be owned and private; use a new NS_SLOTS_ROOT")
        sys.exit(0)
    status = args and args[0] == "status"
    bindings = {}
    def parent(path):
        if ".." in path.split("/"):
            raise OSError("parent traversal is not supported; use an explicit trusted path")
        path = os.path.abspath(path)
        base, name = os.path.dirname(path), os.path.basename(path)
        if base in bindings and not trusted(os.fstat(bindings[base]["fd"])):
            raise OSError("foreign intermediate ancestor")
        if base not in bindings:
            fd = ancestry(base)
            bindings[base] = {"fd": fd, "id": inode(os.fstat(fd))}
        return bindings[base]["fd"], name
    def endpoint(path, create):
        if ".." in path.split("/"):
            raise OSError("parent traversal is not supported; use an explicit trusted path")
        path = os.path.abspath(path)
        try:
            pfd, name = parent(path)
        except FileNotFoundError:
            if status:
                return
            raise
        try:
            fd = os.open(name, DIR, dir_fd=pfd)
        except FileNotFoundError:
            if not create:
                return
            try:
                os.mkdir(name, 0o755, dir_fd=pfd)
            except FileExistsError:
                pass
            fd = os.open(name, DIR, dir_fd=pfd)
        st = os.fstat(fd)
        if st.st_uid == os.geteuid():
            if not status:
                os.fchmod(fd, 0o1777)
        elif st.st_uid != 0 and st.st_mode & 0o1777 != 0o1777:
            raise OSError("foreign root is not shared sticky1777")
        bindings[path] = {"fd": fd, "id": inode(st), "parent": pfd, "name": name}
    try:
        parent((os.environ.get("NS_BOOT_LOCK_ROOT") or "/tmp/ns-boot-lock"))
    except FileNotFoundError:
        if not status:
            raise
    endpoint((os.environ.get("NS_BOOT_SHARED_ROOT") or "/tmp/ns-boot-shared"), not status)
    endpoint((os.environ.get("NS_HOST_EXCLUSIVE_ROOT") or "/tmp/ss-host-exclusive"), not status)
    try:
        parent((os.environ.get("NS_BOOT_LOCK_RECLAIMS") or "/tmp/ns-boot-lock.reclaims"))
    except OSError:
        pass  # audit failure never grants authority through an unsafe parent
    if args and args[0] in ("__locked", "__lockfs"):
        target = args[1] if args[0] == "__locked" else args[2]
        if os.path.dirname(os.path.abspath(target)) not in bindings:
            parent(target)
    for fd in {number for entry in bindings.values() for number in (entry["fd"], entry.get("parent", entry["fd"]))}:
        os.set_inheritable(fd, True)
    os.environ["_NS_BOOT_ROOT_BINDINGS"] = json.dumps(bindings)
    os.execv(shell, [shell, script] + args)
def opendir(p, stale=False):
    parent, name = location(p, stale)
    fd = os.open(name, DIR, dir_fd=parent)
    if not stat.S_ISDIR(os.fstat(fd).st_mode):
        sys.exit(1)
    return fd
def root_guard(path):
    d = opendir(path)
    if not stat.S_ISDIR(os.fstat(d).st_mode):
        sys.exit(3)
    return d
def clean(data):
    return bytes(b if 32 <= b < 127 or b in (9, 10) else 63 for b in data)
def record(d, name, limit):
    try:
        fd = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=d)
        try:
            if not stat.S_ISREG(os.fstat(fd).st_mode):
                return None
            return clean(os.read(fd, limit))
        finally:
            os.close(fd)
    except OSError:
        return None
def owner_pid_from(owner):
    if owner is not None:
        for line in owner.decode("ascii").split("\n"):
            if line.startswith("pid="):
                candidate = line[4:]
                if candidate.isascii() and candidate.isdigit() and 1 <= len(candidate) <= 10 and candidate[0] != "0":
                    return candidate
                break
    return ""
def live_pids(pids):
    unique = sorted(set(pids))
    if not unique:
        return set()
    if len(unique) == 1:
        p = unique[0]
        return {p} if subprocess.call(["ps", "-p", p], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) == 0 else set()
    res = subprocess.run(["ps", "-p", ",".join(unique), "-o", "pid="], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if not res.stderr:
        if res.returncode == 0 and res.stdout.strip():
            return {tok.decode("ascii") for tok in res.stdout.split() if tok.isdigit()}
        if res.returncode == 1 and not res.stdout.strip():
            return set()
    return {p for p in unique if subprocess.call(["ps", "-p", p], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) == 0}
def snapshot(d):
    owner = record(d, "owner", 4096)
    pid = owner_pid_from(owner)
    checksum = ""
    if owner is not None:
        try:
            result = subprocess.run(["cksum"], input=owner, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
            if result.returncode == 0:
                checksum = b"".join(result.stdout.split()).decode("ascii")
        except OSError:
            pass
    # Bash read consumed only the first line, with the second field holding any rest.
    # Extra words or another line must not turn a malformed record into inherited grace.
    dead = (record(d, "dead-since", 64) or b"").split(b"\n", 1)[0].split()
    since, sid = dead if len(dead) == 2 else (b"", b"")
    # Only fixed scalar fields cross into Bash; arbitrary recorded text is never code.
    number = lambda v: v.decode("ascii") if v and v.isdigit() and len(v) <= 32 else ""
    fields = (pid, str(int(os.fstat(d).st_mtime)), checksum, number(since), number(sid))
    return fields
def write_record(d, name, data):
    if os.fstat(d).st_uid != os.geteuid():
        sys.exit(1)
    tmp = ".%s.%d.tmp" % (name, os.getpid())
    fd = os.open(tmp, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o644, dir_fd=d)
    try:
        os.fchmod(fd, 0o644)
        while data:
            data = data[os.write(fd, data):]
        os.close(fd)
        os.replace(tmp, name, src_dir_fd=d, dst_dir_fd=d)
    except OSError:
        os.unlink(tmp, dir_fd=d)
        raise
def append_record(path, data):
    parent, name = location(path)
    fd = os.open(name, os.O_WRONLY | os.O_APPEND | os.O_CREAT | os.O_NOFOLLOW | os.O_NONBLOCK, 0o600, dir_fd=parent)
    try:
        st = os.fstat(fd)
        if not stat.S_ISREG(st.st_mode) or st.st_nlink != 1:
            raise OSError("unsafe reclaim log")
        os.write(fd, data)
    finally:
        os.close(fd)
def same_directory(d, path):
    parent, name = location(path)
    held, current = os.fstat(d), os.stat(name, dir_fd=parent, follow_symlinks=False)
    return (held.st_dev, held.st_ino) == (current.st_dev, current.st_ino)
def classify_fields(fields, unattributed_s):
    pid, mtime = fields[:2]
    if pid:
        alive = subprocess.call(["ps", "-p", pid], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) == 0
        return "LIVE" if alive else "DEAD"
    return "UNATTRIBUTED-OLD" if int(time.time()) - int(mtime) > unattributed_s else "UNATTRIBUTED-FRESH"
def remove_contents(d, device):
    # Only the already-open directory grants recursion authority. A replacement entry is
    # never traversed, even if its name was the one observed moments earlier.
    for name in os.listdir(d):
        before = os.stat(name, dir_fd=d, follow_symlinks=False)
        if stat.S_ISDIR(before.st_mode):
            child = os.open(name, DIR, dir_fd=d)
            try:
                held = os.fstat(child)
                if inode(held) != inode(before) or held.st_dev != device:
                    raise OSError("changed or cross-device child")
                remove_contents(child, device)
                if inode(os.stat(name, dir_fd=d, follow_symlinks=False)) != inode(held):
                    raise OSError("changed child before rmdir")
                os.rmdir(name, dir_fd=d)
            finally:
                os.close(child)
        else:
            os.unlink(name, dir_fd=d)
def remove_directory(d, path, stale=False):
    parent, name = location(path, stale)
    held = os.fstat(d)
    if inode(os.stat(name, dir_fd=parent, follow_symlinks=False)) != inode(held):
        raise OSError("changed token")
    remove_contents(d, held.st_dev)
    if inode(os.stat(name, dir_fd=parent, follow_symlinks=False)) != inode(held):
        raise OSError("changed token before rmdir")
    # rmdir cannot recurse into a replacement. A last-instant empty replacement can be
    # removed; protecting its name atomically would require a different claim protocol.
    os.rmdir(name, dir_fd=parent)
def pause_before_remove():
    hook = os.environ.get("NS_BOOT_LOCK_TEST_PAUSE_DIR", "")
    if os.environ.get("NS_BOOT_LOCK_TEST_HOOKS") != "1" or not hook:
        return
    try:
        marker = os.path.join(hook, "paused.%d" % os.getpid())
        with open(marker, "w"):
            pass
    except OSError:
        return
    release = os.path.join(hook, "go.%d" % os.getpid())
    for _ in range(300):
        if os.path.exists(release):
            break
        time.sleep(0.1)
try:
    if cmd == "bootstrap":
        bootstrap(path, sys.argv[3], sys.argv[4:])
    elif cmd == "read":        # read DIR NAME [MAX]: a regular file in a real directory
        d = opendir(path)
        fd = os.open(sys.argv[3], os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK, dir_fd=d)
        if not stat.S_ISREG(os.fstat(fd).st_mode):
            sys.exit(1)
        sys.stdout.buffer.write(clean(os.read(fd, MAX)))
    elif cmd == "snapshot":  # one bounded token observation, not a reusable reclaim certificate
        d = opendir(path)
        print("|".join(snapshot(d)))
    elif cmd == "locked":
        action, expected, state, age, epoch, reclaims, by_pid = sys.argv[3:]
        if action not in ("mark-dead", "remove-cksum", "remove-owner"):
            sys.exit(1)
        d = opendir(path)
        fcntl.flock(d, fcntl.LOCK_EX | fcntl.LOCK_NB)
        if not same_directory(d, path):
            sys.exit(1)
        fields = snapshot(d)
        observed = (record(d, "owner", 4096) or b"").decode("ascii").rstrip("\n") if action == "remove-owner" else fields[2]
        if observed != expected or classify_fields(fields, int(age)) != state:
            sys.exit(1)
        if action == "mark-dead":
            if not same_directory(d, path):
                sys.exit(1)
            write_record(d, "dead-since", (epoch + " " + expected + "\n").encode("ascii"))
        else:
            pause_before_remove()
            if not same_directory(d, path):
                sys.exit(1)
            # Mutation is synchronous under THIS token FD/flock. No remover child can
            # outlive the lock holder. An in-flight syscall can still finish after death.
            try:
                remove_directory(d, path)
            except OSError:
                sys.exit(3 if same_directory(d, path) else 1)
            if action == "remove-owner":
                sys.exit(0)  # CLI caller owns its existing single audit record
            import datetime
            stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
            line = "%s reclaimed=%s state=%s by_pid=%s owner_cksum=%s" % (stamp, path, state, by_pid, fields[2])
            try:
                append_record(reclaims, clean(line.encode()).replace(b"\n", b" ")[:1023] + b"\n")
            except OSError:
                pass
    elif cmd == "write":     # write DIR NAME < data: replace NAME inside a directory we own
        d = opendir(path)
        expected = sys.argv[4] if len(sys.argv) > 4 else ""
        if expected and "%d:%d" % inode(os.fstat(d)) != expected:
            sys.exit(1)
        write_record(d, sys.argv[3], sys.stdin.buffer.read())
    elif cmd == "append":    # append FILE < line: a regular file with one link, never followed
        append_record(path, sys.stdin.buffer.read()[:MAX])
    elif cmd in ("mkdir", "claim"):
        if cmd == "claim":
            root_guard(sys.argv[3])  # same fatal predicate as the standalone guard, before mkdir
            # Drain stdin before os.mkdir so even a piped caller never hits EPIPE on EEXIST (17).
            owner_bytes = sys.stdin.buffer.read()
        parent, name = location(path)
        try:
            os.mkdir(name, 0o755, dir_fd=parent)
        except FileExistsError:
            sys.exit(17)
        d = os.open(name, DIR, dir_fd=parent)
        st = os.fstat(d)
        if st.st_uid != os.geteuid() or st.st_mode & 0o022 or os.listdir(d):
            sys.exit(1)
        identity = "%d:%d" % inode(st)
        if cmd == "claim":
            try:
                write_record(d, "owner", owner_bytes)
            except OSError:
                print(identity + " 0", flush=True)
                sys.exit(18)  # verified creator, publication failed: transfer exact cleanup only
            print(identity + " 1", flush=True)
        else:
            print(identity)
    elif cmd == "release":
        expected, pid, published = sys.argv[3:]
        d = opendir(path, stale=True)
        if "%d:%d" % inode(os.fstat(d)) != expected:
            sys.exit(1)
        fcntl.flock(d, fcntl.LOCK_EX | fcntl.LOCK_NB)
        owner = record(d, "owner", 4096)
        if owner is None:
            try:
                entry = os.stat("owner", dir_fd=d, follow_symlinks=False)
            except FileNotFoundError:
                entry = None
            if published == "1" or (entry is not None and not stat.S_ISDIR(entry.st_mode)):
                sys.exit(4)  # unreadable/unknown record is not proof of an unpublished claim
        elif next((line[4:] for line in owner.decode("ascii").split("\n") if line.startswith("pid=")), "") != pid:
            sys.exit(4)
        remove_directory(d, path, stale=True)
    elif cmd == "validate":
        for entry in table().values():
            if not root_current(entry):
                sys.exit(1)
        if len(sys.argv) > 3:
            d = opendir(path)
            if "%d:%d" % inode(os.fstat(d)) != sys.argv[3]:
                sys.exit(1)
            owner = record(d, "owner", 4096)
            lines = owner.decode("ascii").split("\n") if owner is not None else []
            pid = next((line[4:] for line in lines if line.startswith("pid=")), "")
            if pid != sys.argv[4] or not same_directory(d, path):
                sys.exit(1)
    elif cmd == "payload":
        data = table()
        for fd in {number for entry in data.values() for number in (entry["fd"], entry.get("parent", entry["fd"]))}:
            os.close(fd)
        os.environ.pop("_NS_BOOT_ROOT_BINDINGS", None)
        os.execvp(sys.argv[3], sys.argv[3:])
    elif cmd == "root":
        root_guard(path)
    elif cmd == "sweep":
        root = root_guard(path)
        try:
            shared_max, unattributed_s, now_epoch = int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
            entries, pids = [], []
            for k in range(shared_max):
                try:
                    d = os.open("token%d" % k, DIR, dir_fd=root)
                except FileNotFoundError:
                    entries.append((k, "ABSENT", "", 0))
                    continue
                except OSError:
                    continue
                try:
                    st = os.fstat(d)
                    if not stat.S_ISDIR(st.st_mode):
                        continue
                    pid = owner_pid_from(record(d, "owner", 4096))
                    entries.append((k, "OPEN", pid, int(st.st_mtime)))
                    if pid:
                        pids.append(pid)
                finally:
                    os.close(d)
            live = live_pids(pids)
            for k, kind, pid, mtime in entries:
                if kind == "ABSENT":
                    print("%d|ABSENT|" % k)
                    continue
                if pid:
                    if pid in live:
                        continue
                    state = "DEAD"
                else:
                    age_mtime = mtime if 0 <= mtime <= 999999999999 else 0
                    if now_epoch - age_mtime <= unattributed_s:
                        continue
                    state = "UNATTRIBUTED-OLD"
                try:
                    d = os.open("token%d" % k, DIR, dir_fd=root)
                except FileNotFoundError:
                    print("%d|ABSENT|" % k)
                    continue
                except OSError:
                    continue
                try:
                    if not stat.S_ISDIR(os.fstat(d).st_mode):
                        continue
                    snap = snapshot(d)
                finally:
                    os.close(d)
                if snap[0] and snap[0] != pid:
                    if snap[0] in live or snap[0] in live_pids([snap[0]]):
                        continue
                    state = "DEAD"
                elif not snap[0]:
                    age_mtime = int(snap[1]) if snap[1].isdigit() and len(snap[1]) <= 12 else 0
                    if now_epoch - age_mtime <= unattributed_s:
                        continue
                    state = "UNATTRIBUTED-OLD"
                print("%d|%s|%s" % (k, state, "|".join(snap)))
        finally:
            os.close(root)
    elif cmd == "reclaim-hostx":
        from pathlib import Path
        sys.path.insert(0, sys.argv[3])
        from ns_lease_reclaim import reclaim_dead_lease
        parent, _ = location(path)
        removed, owner = reclaim_dead_lease(
            Path(path), parent_fd=parent, current=lambda: location(path))
        if not removed:
            sys.exit(1)
        print(owner)
    else:
        sys.exit(1)
except (OSError, ValueError, KeyError) as error:
    if cmd == "bootstrap":
        print("ns-boot-lock: refusing lock root: %s" % error, file=sys.stderr)
        sys.exit(2)
    sys.exit(1)'
lockfs() { python3 -I -S -c "$LOCKFS_PY" "$@" 2>/dev/null; }
# A record file's text (empty when it is missing or not a regular file in a real directory).
read_record() { lockfs read "$1" "$2" "${3:-$LOCKFS_MAX}"; }
# One line for a log or a terminal: newlines to spaces, bounded.
one_line() { tr '\n' ' ' | cut -c1-"${1:-512}"; }
# Ensure a shared root (never chmod by path); refuse one we cannot trust.
ensure_root() {
    lockfs root "$1"
    [[ $? == 0 ]] || die "refusing the lock root $1: validation failed; use a real directory under trusted ancestors (foreign shared roots need sticky mode1777)"
    return 0
}
# Append one record line to the reclaim log; dropped (never redirected) when the path is unsafe.
append_reclaim() { printf '%s\n' "$1" | lockfs append "$RECLAIMS" "-" 1024 || true; }

owner_pid() {
    local pid
    pid="$(read_record "$1" owner | sed -n 's/^pid=//p' | head -1)"
    [[ "$pid" =~ ^[1-9][0-9]{0,9}$ ]] && printf '%s\n' "$pid"
    return 0
}

hostx_owner_pid() {
    local raw
    raw="$(read_record "$HOSTX_ROOT/lock" owner_pid 64 && printf x)" || raw=""
    raw="${raw%x}"
    # Strip only a single trailing newline (matching ns_lease_reclaim.py); malformed
    # or multi-line owner_pid records must fail closed.
    raw="${raw%$'\n'}"
    [[ "$raw" =~ ^[1-9][0-9]{0,9}$ ]] && printf '%s\n' "$raw"
    return 0
}

# Snapshot fields are read once per observation to avoid a Python start for each file. A
# snapshot is not authority to change a token: locked steps always obtain a NEW one after the
# flock. Reusing the caller observation there would let a changed holder inherit an old grace.
token_snapshot() { lockfs snapshot "$1"; }
classify_snapshot() {  # pid|directory-mtime|owner-checksum|dead-since|dead-owner-checksum
    local pid mtime unused
    IFS='|' read -r pid mtime unused <<< "$1"
    if [[ -n "$pid" ]]; then
        if ps -p "$pid" >/dev/null 2>&1; then echo LIVE; else echo DEAD; fi
        return
    fi
    [[ "$mtime" =~ ^[0-9]{1,12}$ ]] || mtime=0
    if (( $(now) - mtime > UNATTRIBUTED_S )); then echo UNATTRIBUTED-OLD; else echo UNATTRIBUTED-FRESH; fi
}

# Classify a lock directory: LIVE | DEAD | UNATTRIBUTED-FRESH | UNATTRIBUTED-OLD | ABSENT
classify() {
    local d="$1" pid mtime
    [[ -d "$d" ]] || { echo ABSENT; return; }
    pid="$(owner_pid "$d")"
    if [[ -n "$pid" ]]; then
        # ps, not kill -0: kill -0 fails with EPERM on another login's live pid and would
        # read it as DEAD (contradiction 6 in the host-concurrency design, 2026-11-07).
        if ps -p "$pid" >/dev/null 2>&1; then echo LIVE; else echo DEAD; fi
        return
    fi
    # GNU stat -f can print filesystem prose before failing. Discard that output
    # before trying -c, or the age calculation sees prose instead of an epoch.
    mtime="$(stat -f %m "$d" 2>/dev/null)" ||
        mtime="$(stat -c %Y "$d" 2>/dev/null)" || mtime=0
    [[ "$mtime" =~ ^[0-9]{1,12}$ ]] || mtime=0
    if (( $(now) - mtime > UNATTRIBUTED_S )); then echo UNATTRIBUTED-OLD; else echo UNATTRIBUTED-FRESH; fi
}

# ---- atomic reclaim: verify-then-remove while holding a lock on the directory itself ----------
# WHY (technical): a reclaim is check-then-act on a PATH. Two waiters that judged the same dead
# token wake together (the persisted dead-since makes them wake in the same second); A passes the
# re-verify, removes the dead token and mkdirs its own; B passed the same re-verify a moment
# earlier and its `rm -rf` then removed A's LIVE token, and B mkdirs again: two payloads under
# cap 1 (CI run 43671200460, peak 2; the CLI/gate path has had the window since #2216). A rename
# does not close this: it moves whatever is at the path, which may already be A's live token, and
# putting it back races a third claimant. Plain terms: two Macs could both decide the same crashed
# Mac's seat was free and both sit in it.
# The fix: every step that writes into or removes a directory we judged dead (the post-grace
# re-verify plus descriptor-relative cleanup, and the dead-since record) runs in a child that holds a non-blocking flock(2)
# on THAT directory's inode. Only reclaimers write into or remove a directory whose owner is
# dead (its holder is gone; release() removes only its own published claim), so while we hold
# the lock the cooperating re-verify cannot go stale before cleanup. A loser finds the lock busy, or after the
# winner finds the path gone or holding a different inode or owner, and re-evaluates next pass.
# The directory itself is locked, so no lock file is ever created in a shared sticky root (no
# symlink to follow, no foreign mode to trust). The helper opens it O_NOFOLLOW|O_DIRECTORY|
# O_NONBLOCK (a planted symlink, fifo or file is refused, never followed or blocked on) and
# requires the locked inode to still be the one at the path. The lock is the open file
# description's, so a reclaimer that dies drops it. Fails CLOSED: a busy lock, a python3 that
# cannot flock, or an unreadable directory (another account's 0700 token) means no reclaim this
# pass, never an unverified removal. It does NOT serialise free-slot claims (mkdir is already
# atomic) or cover another tool's own reclaim of /tmp/ns-boot-lock (run_newworld.py,
# ss-slot-boot.sh, the hand-rolled mkdir protocol).
SELF="${BASH_SOURCE[0]}"

# Run one locked step (see the __locked dispatch near the end) on directory $1 in a child that
# holds the flock for its whole life. Returns the step's status; 1 when not locked.
with_reclaim_lock() {
    local d="$1"
    lockfs locked "$d" "$2" "$3" "$4" "$UNATTRIBUTED_S" "${5-}" "$RECLAIMS" "$$"
    return $?
}

# Empty when the owner record cannot be read safely (pipefail carries the reader's failure).
owner_cksum() { local c; c="$(read_record "$1" owner | cksum 2>/dev/null)" || return 0; printf '%s' "$c" | tr -d ' \t'; }

# Locked steps. Each runs only in the child that holds the directory's flock.
locked_remove_if_owner_unchanged() {  # production mutation remains in the lock-owning helper
    with_reclaim_lock "$1" remove-owner "$2" "$3"
}

# Bounded steps run their fresh observation, revalidation and mutation inside the Python
# process that owns the flock. No startup is needed between the grace re-check and mutation,
# and no caller snapshot can authorize either action. CLI owner-text uses the same custody.
locked_remove_if_cksum_unchanged() {
    with_reclaim_lock "$1" remove-cksum "$2" "$3"
}
locked_mark_dead_since() {
    with_reclaim_lock "$1" mark-dead "$2" "$3" "$4"
}

# Reclaim a DEAD (after a grace re-check) or old UNATTRIBUTED lock. Returns 0 if removed.
reclaim_if_dead() {
    local d="$1" state before
    state="$(classify "$d")"
    case "$state" in
        DEAD|UNATTRIBUTED-OLD) ;;
        *) return 1 ;;
    esac
    before="$(read_record "$d" owner)"
    nap "$GRACE_S"
    with_reclaim_lock "$d" remove-owner "$before" "$state" || return 1
    append_reclaim "$(printf '%s reclaimed=%s state=%s by_pid=%s owner=[%s]' "$(iso)" "$d" "$state" "$$" \
        "$(printf '%s' "$before" | one_line)")"
    log "reclaimed $state lock $d"
    return 0
}

# ---- bounded app admission (--status-lines; #2979 and its two reviews) ------------------------
# The CLI and bounded loops retain their separate wait policy, sharing anchored helpers. The app's
# bounded wait needs three things that path does not give, each found in review:
#   1. Free tokens are tried before any dead one is touched: a crashed Mac's token in slot 0
#      must not cost a 60 s grace while slots 1 and 2 are free.
#   2. The grace that proves a holder dead is counted from when this token was FIRST seen dead,
#      persisted next to its owner file (dead-since). With grace == bound (60 s / 60 s) a grace
#      started inside one start can never finish inside it; the persisted start lets the same
#      start finish at the deadline, or the next start (a Retry) finish it at once. Plain terms:
#      after a crash the first start may wait up to a minute, and Retry always makes progress.
#   3. A dead token we failed to remove (another login's, in the sticky root) is remembered for
#      this run, so later passes do not re-spend the grace on it.
# Safety of dead-since: written atomically (temp file + mv inside the token directory); bound to
# the owner file's checksum, so a new holder of the slot never inherits it; consulted only while
# classify still says DEAD/UNATTRIBUTED-OLD (a live pid, including one reused after a reboot, is
# never reclaimed); removed with the token; written only under the directory's reclaim lock. If it
# cannot be written (a token we do not own, or the lock is busy), the start time is kept in memory
# for this run only. Nothing here is shown to users.
UNREMOVABLE=" "
DEAD_SEEN=" "        # in-memory fallback: " <dir>=<epoch>:<owner-cksum> ..."

poll_step() {  # whole seconds of one poll, at least 1
    local whole="${POLL_S%%.*}"
    [[ "$whole" =~ ^[0-9]+$ ]] || whole=0
    [[ "$POLL_S" == *.* ]] && whole=$((whole + 1))
    (( whole < 1 )) && whole=1
    echo "$whole"
}

# Returns 0 if the dead token $1 was removed; 1 otherwise (alive, changed, not due inside the
# bound $2, or not removable). Never sleeps past bound + one poll step.
reclaim_dead_bounded() {
    local d="$1" deadline="$2" snapshot="$3" state="${4:-}" id since="" sid="" due entry pid mtime
    [[ "$UNREMOVABLE" == *" $d "* ]] && return 1
    [[ -n "$state" ]] || state="$(classify_snapshot "$snapshot")"
    case "$state" in
        DEAD|UNATTRIBUTED-OLD) ;;
        *) return 1 ;;
    esac
    IFS='|' read -r pid mtime id since sid <<< "$snapshot"
    # Fail closed: an owner file that yields no checksum (cksum missing or unreadable) would make
    # every later owner "unchanged", so the holder-changed re-verify could never fire.
    [[ -n "$id" || ! -e "$d/owner" ]] || return 1
    [[ "$since" =~ ^[0-9]{1,12}$ ]] || since=""
    # A record from the future (written before the clock stepped back) would hold the slot
    # until the clock caught up; count it from now instead.
    [[ "$since" =~ ^[0-9]+$ ]] && (( since > $(now) )) && since="$(now)"
    if [[ "$sid" != "$id" || ! "$since" =~ ^[0-9]+$ ]]; then
        entry="$(printf '%s' "$DEAD_SEEN" | tr ' ' '\n' | sed -n "s|^$d=\([0-9]*\):$id\$|\1|p" | head -1)"
        if [[ "$entry" =~ ^[0-9]+$ ]]; then
            since="$entry"
        else
            since="$(now)"
            DEAD_SEEN+="$d=$since:$id "
            # Only a DEAD holder's grace is recorded. An ownerless token is judged by its
            # directory's age, and writing the record into it would make it look fresh, so the
            # bounded path could never reclaim it (found adding the #3020 review's test).
            [[ "$state" == DEAD ]] && { with_reclaim_lock "$d" mark-dead "$id" "$state" "$since" || true; }
        fi
    fi
    due=$(( since + GRACE_S ))
    if (( due > deadline + $(poll_step) )); then
        # The grace cannot complete inside this start: wait out the bound and leave the token.
        (( deadline > $(now) )) && nap_until "$deadline"
        return 1
    fi
    if (( due > $(now) )); then
        nap_until "$due" || return 1
    fi
    # Re-verify after the grace. RULE: the grace proves THIS owner dead. If the owner file
    # changed while we slept (another holder took the slot, dead or alive), do not reclaim on
    # this pass; the new owner gets its own grace, keyed by its own checksum, on a later pass.
    # The re-verify and the removal are one step under the reclaim lock (see with_reclaim_lock).
    with_reclaim_lock "$d" remove-cksum "$id" "$state"
    case $? in
        0) ;;
        3) UNREMOVABLE+="$d "; return 1 ;;
        *) return 1 ;;
    esac
    log "reclaimed $state lock $d"
    return 0
}

# Claim token $1 (index $2) for purpose $3. 0 admitted, 1 taken (EEXIST: another starter won
# the slot), 4 stepped aside for an exclusive holder that appeared. Dies only on a
# non-contention error. Shared by the CLI and bounded loops, so a fix lands in both.
# The status MUST be captured in the else branch: after `if cmd; then ..; fi` with no else,
# `$?` is the if statement's 0, which turned every lost race into a fatal "status 0" exit
# (third review of PR 2996).
claim_token() {
    local t="$1" owner_body claim_rc receipt identity published pattern="^([0-9]+:[0-9]+) ([01])$"
    # Materialize owner_body before lockfs: a pipeline lets an EEXIST (17) loser exit before
    # reading stdin, racing $(iso)/printf in owner_record into a Broken pipe stderr leak.
    owner_body="$(owner_record shared "$3" 0)" || die "cannot format shared token owner record"
    receipt="$(lockfs claim "$t" "$SHARED_ROOT" <<<"$owner_body")"; claim_rc=$?
    if (( claim_rc == 17 )); then
        [[ -z "$receipt" ]] || die "malformed shared claim contention receipt"
        return 1
    fi
    # stdout is authority only for these two exact status/state pairs. Unknown or malformed
    # replies cannot authorize cleanup; an interrupted transfer may leave a safe dead claim.
    [[ "$receipt" =~ $pattern ]] || die "invalid shared claim receipt (status $claim_rc)"
    identity="${receipt% *}"; published="${receipt##* }"
    [[ ( "$claim_rc" == 0 && "$published" == 1 ) || ( "$claim_rc" == 18 && "$published" == 0 ) ]] ||
        die "invalid shared claim status/state"
    HELD="$t"; HELD_ID="$identity"; HELD_PUBLISHED="$published"
    (( claim_rc == 18 )) && die "cannot publish shared token owner at $t; check directory permissions"
    # A completed transfer is registered before step-aside/EXIT cleanup. This is not atomic
    # against death before registration; no pid/nonce-only recovery authority is inferred.
    if exclusive_present; then release; return 4; fi
    log "shared token $2 of $SHARED_MAX acquired ($3)"
    return 0
}

acquire_shared_bounded() {  # $1 purpose, $2 deadline
    local k j t rc reason state snapshot sweep_out now_s announced=0
    while :; do
        # The reason reported is the one that blocked this pass, by precedence
        # exclusive > stale (a dead token not yet reclaimed) > shared-cap.
        reason=shared-cap
        if exclusive_present; then
            ensure_root "$SHARED_ROOT"
            reason=exclusive
            announce_wait exclusive
            [[ -d "$LOCK_ROOT" ]] && [[ "$(classify "$LOCK_ROOT")" =~ ^(DEAD|UNATTRIBUTED-OLD)$ ]] && reclaim_if_dead "$LOCK_ROOT"
            reclaim_hostx_if_dead || true
            lock_owner_is_ancestor && return 5
            now_s="$(now)"
        else
            # Sweep 1: free slots, no waiting at all.
            for ((k = 0; k < SHARED_MAX; k++)); do
                t="$SHARED_ROOT/token$k"
                [[ -d "$t" ]] && continue
                claim_token "$t" "$k" "$1"; rc=$?
                (( rc == 0 )) && return 0
                (( rc == 4 )) && { reason=exclusive; break; }
            done
            # No free claim succeeded (including exclusive step-aside). Validate before any
            # observation/reclaim/wait/timeout, so root failures never masquerade as contention.
            if [[ "$reason" != exclusive ]]; then
                now_s="$(now)"
                # Sweep 2: root validation + token scan + deduplicated live-PID check in one call.
                sweep_out="$(lockfs sweep "$SHARED_ROOT" "$SHARED_MAX" "$UNATTRIBUTED_S" "$now_s")"; rc=$?
                (( rc == 0 )) || die "refusing the lock root $SHARED_ROOT: validation failed; use a real directory under trusted ancestors (foreign shared roots need sticky mode1777)"
                if [[ -n "$sweep_out" ]]; then
                    while IFS='|' read -r k state snapshot; do
                        t="$SHARED_ROOT/token$k"
                        if [[ "$state" == DEAD || "$state" == UNATTRIBUTED-OLD ]]; then
                            reason=stale
                            announce_wait stale
                            reclaim_dead_bounded "$t" "$2" "$snapshot" "$state" >/dev/null 2>&1 || true
                        fi
                        if [[ ! -d "$t" ]]; then
                            claim_token "$t" "$k" "$1"; rc=$?
                            (( rc == 0 )) && return 0
                            (( rc == 4 )) && { reason=exclusive; now_s="$(now)"; break; }
                        fi
                        now_s="$(now)"
                        (( now_s < $2 )) || break
                        if [[ "$state" == DEAD || "$state" == UNATTRIBUTED-OLD ]]; then
                            # A sibling slot may have freed during the dead-holder grace wait.
                            for ((j = 0; j < SHARED_MAX; j++)); do
                                [[ -d "$SHARED_ROOT/token$j" ]] && continue
                                claim_token "$SHARED_ROOT/token$j" "$j" "$1"; rc=$?
                                (( rc == 0 )) && return 0
                                (( rc == 4 )) && { reason=exclusive; now_s="$(now)"; break 2; }
                            done
                        fi
                    done <<< "$sweep_out"
                fi
            else
                ensure_root "$SHARED_ROOT"
                now_s="$(now)"
            fi
        fi
        if (( now_s >= $2 )); then
            # Protocol: a timeout is always preceded by a waiting line with its reason.
            announce_wait "$reason"
            admission "state=timeout reason=$reason waited_s=$(( now_s - STARTED )) bound_s=$wait_s"
            log "timed out waiting for a shared boot token"; status >&2; return 3
        fi
        announce_wait "$reason"
        [[ $announced -eq 1 ]] || { log "waiting for a shared boot token (max $SHARED_MAX)"; announced=1; }
        nap "$POLL_S"
    done
}

# Reclaim a dead machine-wide benchmark lease ($HOSTX_ROOT/lock). Returns 0 if removed.
# WHY (technical): that lease is owned by ss-slot-boot.sh --exclusive or run_newworld.py's
# HostExclusiveLease, not by us, and only ss-slot-boot.sh's waiter used to reclaim it. A
# leaked lease (owner_pid dead) therefore blocked every shared and exclusive admission
# here until some slot-wrapper waiter happened by -- ~50 min on 2026-10-02 (#2307), with
# a measurement cell queued behind it. Plain terms: a crashed run's "do not disturb"
# sign could keep the whole machine idle. The rule is ss-slot-boot.sh
# wait_for_host_exclusive()'s, deliberately identical (README-slots): a dead owner_pid,
# or an empty lock at least 5 s old (the owner's mkdir-then-write gap),
# AND no SheepShaver/QEMU running. Never by age alone. It does not establish that the
# dead owner's emulator released its media; it only proves no emulator process remains.
# The re-check, exact-name emulator census and removal take place under one flock
# on the retained lease directory (#3022). Two waiters cannot both remove the same
# dead lease and mistake the next owner for the old one.
reclaim_hostx_if_dead() {
    local lock="$HOSTX_ROOT/lock" owner
    [[ -d "$lock" ]] || return 1
    owner="$(lockfs reclaim-hostx "$lock" "$(dirname "${BASH_SOURCE[0]}")")" || return 1
    append_reclaim "$(printf '%s reclaimed=%s state=HOSTX-DEAD-OWNER by_pid=%s owner_pid=[%s]' "$(iso)" "$lock" \
        "$$" "${owner:-missing}")"
    log "reclaimed dead machine-wide benchmark lease $lock (owner_pid=${owner:-missing}, no emulator running)"
    return 0
}

owner_record() {  # unchanged bytes for shared fused claims and exclusive publication
    printf 'pid=%s\nstarted=%s\npurpose=%s\nmode=%s\n' "$$" "$(iso)" "$2" "$1" || return 1
    if [[ "$3" == 1 ]]; then printf 'measurement=1\n' || return 1; fi
    return 0
}
write_owner() {  # $1 dir, $2 mode, $3 purpose, $4 measurement(0/1)
    local owner_body
    # Materialize owner_body outside a pipeline so $(iso)/printf cannot hit EPIPE if lockfs exits early.
    owner_body="$(owner_record "$2" "$3" "$4")" || return 1
    lockfs write "$1" owner "${HELD_ID:-}" <<<"$owner_body"
}

# A lock claim must succeed only for the process that actually creates the dir.
# uutils mkdir 0.10.0 can report success to two concurrent non-recursive callers
# (#2356), letting both overwrite one owner and run beyond the shared cap. Use the
# syscall contract instead: EEXIST contends; every other error refuses admission.
# This covers our shared/exclusive claims, not other launchers' directory locks.
strict_mkdir() {
    local helper_rc
    HELD_ID="$(lockfs mkdir "$1")"; helper_rc=$?
    [[ $helper_rc == 17 ]] && return 1
    [[ $helper_rc == 0 && -n "$HELD_ID" ]] && return 0
    return 2
}

exclusive_present() {  # the exclusive lock or the machine-wide benchmark lease
    [[ -d "$LOCK_ROOT" || -d "$HOSTX_ROOT/lock" ]]
}

live_shared_count() {
    local n=0 t
    for t in "$SHARED_ROOT"/token*; do
        [[ -d "$t" ]] || continue
        case "$(classify "$t")" in
            LIVE|UNATTRIBUTED-FRESH) n=$((n+1)) ;;
            *) reclaim_if_dead "$t" || n=$((n+1)) ;;
        esac
    done
    echo "$n"
}

linux_parent_from_status() {  # $1 expected PID, $2 caller's result variable; status on stdin
    local expected="$1" output="$2" key value extra status_pid="" status_ppid=""
    while IFS=$' \t' read -r key value extra; do
        case "$key" in
            Pid:)
                [[ -z "$status_pid" && -z "$extra" && "$value" =~ ^[1-9][0-9]{0,9}$ ]] || return 1
                status_pid="$value" ;;
            PPid:)
                [[ -z "$status_ppid" && -z "$extra" && "$value" =~ ^(0|[1-9][0-9]{0,9})$ ]] || return 1
                status_ppid="$value" ;;
        esac
    done
    [[ "$status_pid" == "$expected" && -n "$status_ppid" && "$status_ppid" != "$status_pid" ]] || return 1
    printf -v "$output" '%s' "$status_ppid"
}

pid_is_ancestor() {
    local owner="$1" cursor="$$" parent
    [[ "$owner" =~ ^[1-9][0-9]{0,9}$ ]] || return 1
    while [[ "$cursor" =~ ^[1-9][0-9]*$ && "$cursor" != 1 ]]; do
        [[ "$cursor" == "$owner" ]] && return 0
        if [[ "$OSTYPE" == linux* ]]; then
            # /proc/PID/status exposes Pid and PPid (kernel proc documentation).
            # CI measured seconds per ps query before admission's clock even starts.
            # Builtin reads avoid a process census/fork per edge; unreadable or
            # malformed status denies exemption, never falls back to guessed ancestry.
            # Keep the path fixed and do not cache across owner checks: locks can change.
            linux_parent_from_status "$cursor" parent 2>/dev/null <"/proc/$cursor/status" || return 1
        else
            parent="$(ps -o ppid= -p "$cursor" 2>/dev/null | tr -d '[:space:]')"
        fi
        [[ -n "$parent" && "$parent" != "$cursor" ]] || return 1
        cursor="$parent"
    done
    return 1
}

# Already admitted: a parent ran us under ns-boot-lock (NS_BOOT_ADMITTED=<mode>, exported to
# every child below), or every present exclusive lock ($LOCK_ROOT and/or $HOSTX_ROOT/lock)
# belongs to an ancestor of this process (e.g. an agent's hand-rolled `mkdir /tmp/ns-boot-lock`
# wrapping `make e2e`, or a runner holding HostExclusiveLease / `ss-slot-boot.sh --exclusive`
# wrapping packaged `sheep boot --admission-wait`, #3679).
#
# Invariant: returns 0 iff at least one of $LOCK_ROOT or $HOSTX_ROOT/lock exists and every
# present directory among them reads via lockfs (O_NOFOLLOW) a live ancestor PID. A foreign,
# dead, unattributed, or unreadable $LOCK_ROOT still blocks even when $HOSTX_ROOT/lock belongs
# to an ancestor (never grant admitted=exclusive over a foreign $LOCK_ROOT), and vice versa.
#
# What this does NOT establish: that an ancestor holding HostExclusiveLease(admit_busy=True)
# drained pre-existing shared boots or took a gate-hold, protection from a launcher that honours
# neither lock, or immunity against an un-admitted lock created after this check.
lock_owner_is_ancestor() {
    local any=0 owner
    if [[ -d "$LOCK_ROOT" ]]; then
        any=1
        owner="$(owner_pid "$LOCK_ROOT")"
        pid_is_ancestor "$owner" || return 1
    fi
    if [[ -d "$HOSTX_ROOT/lock" ]]; then
        any=1
        owner="$(hostx_owner_pid)"
        pid_is_ancestor "$owner" || return 1
    fi
    (( any == 1 ))
}

exec_parent_admitted() {  # $1 admitted mode, $2 waited_s, $3.. command
    local parent_admitted="$1" waited="$2"
    shift 2
    lockfs validate "$SHARED_ROOT" || die "accepted parent admission root changed"
    log "already admitted $parent_admitted by a parent; running $mode command directly"
    admission "state=admitted waited_s=$waited via=parent"
    exec python3 -I -S -c "$LOCKFS_PY" payload - "$@"
}

# Release removes our claim only while its owner record is still ours. WHY: release works by
# path, and on main a holder whose token had been wrongly reclaimed and re-claimed (the race
# above) removed the NEW holder's token, which then ran tokenless where neither the cap nor an
# exclusive drain could see it. Before the owner is published (write_owner failed) the
# directory is our bare mkdir and is removed as before. This does not establish that nothing
# else removed our token; it only keeps us from removing someone else's.
HELD=""
HELD_ID=""
HELD_PUBLISHED=0
release() {
    [[ -n "$HELD" ]] || return 0
    local released=0
    lockfs release "$HELD" "$HELD_ID" "$$" "$HELD_PUBLISHED" || released=$?
    case "$released" in
        0) ;;
        4) log "left $HELD in place: its owner record is no longer this process's" ;;
        *) log "left $HELD in place: its exact claim could not be verified or removed" ;;
    esac
    HELD=""
    HELD_ID=""
    HELD_PUBLISHED=0
}

acquire_shared() {  # $1 purpose, $2 deadline
    local k t claim_rc announced=0
    ensure_root "$SHARED_ROOT"
    while :; do
        if exclusive_present; then
            [[ -d "$LOCK_ROOT" ]] && [[ "$(classify "$LOCK_ROOT")" =~ ^(DEAD|UNATTRIBUTED-OLD)$ ]] && reclaim_if_dead "$LOCK_ROOT"
            reclaim_hostx_if_dead || true
            lock_owner_is_ancestor && return 5
        else
            for ((k = 0; k < SHARED_MAX; k++)); do
                t="$SHARED_ROOT/token$k"
                [[ -d "$t" ]] && reclaim_if_dead "$t" >/dev/null 2>&1
                claim_token "$t" "$k" "$1"; claim_rc=$?
                (( claim_rc == 0 )) && return 0
                (( claim_rc == 4 )) && break
            done
        fi
        (( $(now) < $2 )) || { log "timed out waiting for a shared boot token"; status >&2; return 3; }
        [[ $announced -eq 1 ]] || { log "waiting for a shared boot token (max $SHARED_MAX)"; announced=1; }
        nap "$POLL_S"
    done
}

acquire_exclusive() {  # $1 purpose, $2 deadline, $3 measurement
    local announced claim_rc
    while :; do
        announced=0
        # The machine-wide benchmark lease outranks us too; waiting here (not inside
        # ss-slot-boot's own 30-min wait) keeps the whole wait under our --wait bound.
        while [[ -d "$HOSTX_ROOT/lock" ]]; do
            reclaim_hostx_if_dead && continue
            (( $(now) < $2 )) || { log "timed out waiting for the machine-wide benchmark lease"; status >&2; return 3; }
            [[ $announced -eq 1 ]] || { log "waiting for the machine-wide benchmark lease $HOSTX_ROOT/lock"; announced=1; }
            nap "$POLL_S"
        done
        announced=0
        while :; do
            strict_mkdir "$LOCK_ROOT" && break
            claim_rc=$?
            [[ $claim_rc == 1 ]] || die "strict mkdir failed for exclusive lock $LOCK_ROOT (status $claim_rc); check Python 3 and directory permissions"
            reclaim_if_dead "$LOCK_ROOT" && continue
            (( $(now) < $2 )) || { log "timed out waiting for $LOCK_ROOT"; status >&2; return 3; }
            [[ $announced -eq 1 ]] || { log "waiting for $LOCK_ROOT (held: $(read_record "$LOCK_ROOT" owner | one_line))"; announced=1; }
            nap "$POLL_S"
        done
        HELD="$LOCK_ROOT"
        # As for shared claims, our own directory must be retired on publication failure.
        # measurement=1 is published only AFTER gate runs drain (below): published first, a
        # running gate's build would wait on it while we wait on that gate.
        write_owner "$LOCK_ROOT" exclusive "$1" 0 || die "cannot publish exclusive lock owner at $LOCK_ROOT; check directory permissions"
        HELD_PUBLISHED=1
        announced=0
        while (( $(live_shared_count) > 0 )) && [[ ! -d "$HOSTX_ROOT/lock" ]]; do
            (( $(now) < drain_deadline )) || { log "timed out draining shared boots"; status >&2; return 3; }
            [[ $announced -eq 1 ]] || { log "exclusive lock held; draining $(live_shared_count) shared boot(s)"; announced=1; }
            nap "$POLL_S"
        done
        # Re-check the machine-wide lease AFTER the drain. WHY (technical): the drain can
        # last minutes, and `ss-slot-boot.sh --exclusive` takes only $HOSTX_ROOT/lock, never
        # $LOCK_ROOT, so it can claim the host while we wait; the e2e runners launch the
        # emulator directly and never consult that lease themselves. Plain terms: without
        # this, a benchmark and a slot-wrapper exclusive boot could both start the moment
        # the shared boots exit, and both would believe they had the host. Step aside and
        # queue behind it. A lease taker that arrives AFTER this check waits on our lock
        # itself (it reads `mode=exclusive` in our owner file): ss-slot-boot.sh --exclusive
        # and run_newworld.py's HostExclusiveLease both do, so the window up to our
        # emulator's start is covered for them. What this does NOT establish: exclusion from
        # any other lease taker, or from a launcher that honours neither protocol.
        if [[ -d "$HOSTX_ROOT/lock" ]]; then
            log "machine-wide benchmark lease appeared while draining; releasing $LOCK_ROOT and re-queueing"
            release
            continue
        fi
        if [[ "$3" == 1 ]]; then
            # Ken's decision 3 (2026-11-08): running gate runs finish, then none is admitted
            # until this measurement ends or the gate-hold cap (45 min) passes; see
            # ns-host-lease gate-hold. A drain that does not finish refuses the measurement.
            if ! "$(dirname "${BASH_SOURCE[0]}")/ns-host-lease" gate-hold --owner-pid "$$" \
                    --purpose "$1" --wait "$(( $2 - $(now) > 0 ? $2 - $(now) : 0 ))"; then
                log "gate runs did not drain in time; measurement not admitted"
                return 3
            fi
            write_owner "$LOCK_ROOT" exclusive "$1" 1 || die "cannot publish measurement owner at $LOCK_ROOT"
        fi
        log "exclusive boot lock acquired ($1)"
        return 0
    done
}

status() {
    printf 'exclusive %s: %s\n' "$LOCK_ROOT" "$(classify "$LOCK_ROOT")"
    [[ -f "$LOCK_ROOT/owner" ]] && read_record "$LOCK_ROOT" owner | sed 's/^/    /'
    printf 'host-exclusive lease %s: %s\n' "$HOSTX_ROOT/lock" "$([[ -d $HOSTX_ROOT/lock ]] && echo HELD || echo ABSENT)"
    local t k
    for ((k = 0; k < SHARED_MAX; k++)); do
        t="$SHARED_ROOT/token$k"
        printf 'shared token%s: %s' "$k" "$(classify "$t")"
        [[ -f "$t/owner" ]] && printf ' %s' "$(read_record "$t" owner | tr '\n' ' ')"
        printf '\n'
    done
}

# Retain directory authority only after validating user arguments, or for a named internal
# helper. Help/usage and rejected arguments must not create or normalize shared roots.
bootstrap_roots() {
    if [[ -z "${_NS_BOOT_ROOT_BINDINGS:-}" ]]; then
        command -v python3 >/dev/null 2>&1 || die "Python 3 is required for atomic boot admission"
        # A broken interpreter is a fatal setup error, not a contention/timeout status.
        python3 -I -S -c pass || die "root bootstrap failed before admission"
        exec python3 -I -S -c "$LOCKFS_PY" bootstrap "$SELF" "$BASH" "${ORIGINAL_ARGS[@]}"
    fi
}
case "${1:-}" in __locked|__lockfs|__slots) bootstrap_roots ;; esac
if [[ "${1:-}" == __lockfs ]]; then
    shift
    lockfs "$@"
    exit $?
fi

# Internal: one locked reclaim step, run by with_reclaim_lock's child while it holds the
# directory's flock. Not a user mode; anything else after __locked does nothing.
if [[ "${1:-}" == __locked ]]; then
    case "${3:-}" in
        remove-owner) locked_remove_if_owner_unchanged "$2" "${4-}" "${5-}"; exit $? ;;
        remove-cksum) locked_remove_if_cksum_unchanged "$2" "${4-}" "${5-}"; exit $? ;;
        mark-dead) locked_mark_dead_since "$2" "${4-}" "${5-}" "${6-}"; exit $? ;;
        *) exit 1 ;;
    esac
fi

mode="${1:-}"; shift || true
purpose="unnamed boot"; wait_s="${NS_HOST_WAIT:-7200}"; drain_s=""; refuse_rc=3; measurement=0
while [[ $# -gt 0 ]]; do
    case "$1" in
        --purpose) purpose="${2:?}"; shift 2 ;;
        --wait) wait_s="${2:?}"; shift 2 ;;
        --drain-wait) drain_s="${2:?}"; shift 2 ;;
        --refuse-rc) refuse_rc="${2:?}"; shift 2 ;;
        --measurement) measurement=1; shift ;;
        --status-lines) STATUS_LINES=1; shift ;;
        --) shift; break ;;
        *) die "unknown option $1 (use -- before the command)" ;;
    esac
done
[[ "$SHARED_MAX" =~ ^[1-9][0-9]*$ ]] || die "NS_BOOT_SHARED_MAX must be a positive integer"
[[ "$wait_s" =~ ^[0-9]+$ ]] || die "--wait / NS_HOST_WAIT must be whole seconds"
[[ -z "$drain_s" || "$drain_s" =~ ^[0-9]+$ ]] || die "--drain-wait must be whole seconds"
[[ "$refuse_rc" =~ ^[0-9]+$ && "$refuse_rc" -le 255 ]] || die "--refuse-rc must be 0-255"

case "$mode" in
    status) bootstrap_roots; status; exit 0 ;;
    shared|exclusive) ;;
    *) die "usage: ns-boot-lock.sh shared|exclusive [--purpose T] [--wait S] -- CMD... | status" ;;
esac
[[ $# -gt 0 ]] || die "no command given after --"
[[ "$mode" != shared && "$STATUS_LINES" == 1 ]] &&
    die "--status-lines is for shared admission only (a supervising app's boot)"
[[ "$mode" == shared && $measurement == 1 ]] && die "--measurement needs exclusive mode (a clean timing cell cannot share the host)"
bootstrap_roots

# Pass through only when the parent's admission is at least as strong as this request.
# WHY (technical): NS_BOOT_ADMITTED used to be a bare "1" for both modes, so an
# `exclusive --measurement` child of a SHARED holder ran with no drain while up to
# NS_BOOT_SHARED_MAX-1 other boots shared the host. Plain terms: a timing run started from
# inside an outcome-only boot would have been labelled exclusive without being exclusive.
# The value is now the admitting mode; a legacy "1" is read as shared (the weaker claim).
# An exclusive request under a shared parent is refused rather than queued: it would
# wait on its own parent's token until --wait expired.
admitted="${NS_BOOT_ADMITTED:-}"
[[ "$admitted" == 1 ]] && admitted=shared
if [[ -z "$admitted" ]] && lock_owner_is_ancestor; then admitted=exclusive; fi
if [[ "$admitted" == exclusive || ( "$admitted" == shared && "$mode" == shared ) ]]; then
    exec_parent_admitted "$admitted" 0 "$@"
fi
[[ "$admitted" == shared ]] &&
    die "exclusive requested under a SHARED admission (NS_BOOT_ADMITTED=shared); run the parent under 'ns-boot-lock.sh exclusive' instead"
command -v python3 >/dev/null 2>&1 || die "Python 3 is required for atomic boot admission; install python3 and add it to PATH"
orig_admitted="${NS_BOOT_ADMITTED-}"
had_admitted="${NS_BOOT_ADMITTED+1}"
export NS_BOOT_ADMITTED="$mode"
trap 'release' EXIT
trap 'release; [[ -n "$NAP_PID" ]] && kill "$NAP_PID" 2>/dev/null; exit 130' INT TERM
STARTED=$(now)
if [[ "$mode" == shared && "$STATUS_LINES" == 1 ]]; then
    # Bounded receipts measure from STARTED. A second epoch sample can cross a second and
    # grant an extra budget invisible to that elapsed count; use its already-recorded origin.
    deadline=$(( STARTED + wait_s ))
else
    deadline=$(( $(now) + wait_s ))
fi
drain_deadline=$(( $(now) + ${drain_s:-$wait_s} ))
if [[ "$mode" == shared ]]; then
    if [[ "$STATUS_LINES" == 1 ]]; then
        acquire_shared_bounded "$purpose" "$deadline"; arc=$?
    else
        acquire_shared "$purpose" "$deadline"; arc=$?
    fi
else
    acquire_exclusive "$purpose" "$deadline" "$measurement"; arc=$?
fi
if [[ $arc -eq 5 ]]; then
    if [[ -n "$had_admitted" ]]; then
        export NS_BOOT_ADMITTED="$orig_admitted"
    else
        unset NS_BOOT_ADMITTED
    fi
    exec_parent_admitted exclusive "$(( $(now) - STARTED ))" "$@"
fi
if [[ $arc -ne 0 ]]; then
    [[ $arc -eq 3 ]] && exit "$refuse_rc"
    exit $arc
fi
# Run the command as a child and forward termination signals to it (see header).
# `0<&0`: a non-interactive shell would otherwise give an async command /dev/null as stdin.
# These are observed guard points, not atomic enforcement across exec against a malicious
# root owner. Authenticate this published claim before telling the app admission succeeded.
lockfs validate "$HELD" "$HELD_ID" "$$" || die "accepted admission root or claim changed before launch"
admission "state=admitted waited_s=$(( $(now) - STARTED ))"
python3 -I -S -c "$LOCKFS_PY" payload - "$@" 0<&0 &
child=$!
forward() { kill "-$1" "$child" 2>/dev/null; }
trap 'forward TERM' TERM
trap 'forward HUP' HUP
trap 'forward USR1' USR1
trap 'forward USR2' USR2
trap ':' INT
rc=0
while :; do
    wait "$child"; rc=$?
    # wait returns >128 when a trapped signal interrupts it; keep waiting while the
    # child lives, so its teardown completes before the lock is released.
    kill -0 "$child" 2>/dev/null || break
done
release
exit $rc
