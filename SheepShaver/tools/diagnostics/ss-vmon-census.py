#!/usr/bin/env python3
"""ss-vmon-census.py -- score VM-on recipe runs and print a rate WITH its denominator.

WHAT THIS IS
------------
The mechanical form of the "gate-passing attempt" definition in
docs/newworld-boot/FINDER-VM-ON-RECIPE.md section 6.1.  Section 6 withdrew every earlier
success rate because nobody had written down which runs count.  This tool is that
definition, so that two readers of the same run directories count the same runs.

  classify <run-dir>          one run: admission verdict, outcome, and every reason
  census [--root D] [--since YYYY-MM-DD] [--tsv F]
                              every heavy-finder-v0227-vmon run under D, one row each,
                              then per-binary and pooled rate lines

WHY (technical).  Admission is decided ONLY from records written before the guest could
influence them (launch record, profile, env, cap, lease), plus the arm-time receipts that
section 1.4 already requires.  An outcome never decides admission: "drop the runs that
were censored" or "drop the runs on a busy host" after reading outcomes is how the
withdrawn "4 of 8" was built.  Outcomes are read from in-band guest witnesses
(`[SYSV]`, `[READY]`, `$AF0` transitions, `SIGSEGV`, the exit record), never from a
wall-clock band (#1608: phase arrival is invariant on the `$FE06` ordinal, not on time).

WHY (plain).  A rate with no written denominator can be made to say anything.  This
prints the denominator, lists every run it left out and why, and refuses to print a
rate at all when nothing is admitted.

DELIBERATE LIMITS (do not widen by accident)
--------------------------------------------
* Only profile `heavy-finder-v0227-vmon` is in the domain.  The same env on another
  profile is a different launch path and is not counted as a recipe run.
* The reference env is section 1.3 AS IT STANDS in the recipe file you point at.  A run
  that was zero-delta against an older section 1.3 is an env-delta run today.  That is
  intended: a rate names the section 1.3 it was computed against (`recipe_env_fp`).
* Any env key beyond profile + section 1.3 excludes the run, instruments included.
  Instruments change guest timing (HOW-WE-WORK), so an instrumented run is a different
  arm.  There is no allow-list, on purpose.
* Host load is RECORDED, never used to admit or exclude (HOW-WE-WORK "Boots": functional
  runs are load-recorded).  The only load-based exclusion is a bypassed gate
  (`accept_high=1`/`ACCEPTED-HIGH`), which HOW-WE-WORK forbids comparing with other runs.
* The mkdir boot-lock owner file is REPORTED, not required: it is retained as a sidecar in
  under 10% of historical runs, so requiring it retrospectively would empty the census.
  The launch record's `host_exclusive=acquired` (the slot `--exclusive` lease) IS required.
* A `$AF0` value is a transition sample, not a write log (CLAUDE.md section 4).  `0000`
  and `ffff` are not errors.  A bomb shape comes from the exit RAM dump's `$C74` saved SR
  (S bit 0x2000), as #1959 classified it; with no dump the shape is UNSHAPED, not guessed.
* This tool certifies what the retained files say.  It cannot tell whether a run that was
  never retained existed.  The census is over retained run directories only.
"""

from __future__ import annotations

import argparse
import datetime as _dt
import gzip
import hashlib
import json
import math
import os
import re
import sys
from collections import Counter, OrderedDict, defaultdict

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
DEFAULT_RECIPE = os.path.normpath(os.path.join(HERE, '..', '..', 'docs', 'newworld-boot',
                                               'FINDER-VM-ON-RECIPE.md'))
if HERE not in sys.path:
    sys.path.insert(0, HERE)
from sheeplib.dumps import dumps_root  # noqa: E402  (the one dumps-root resolver, #3646)

PROFILE = 'heavy-finder-v0227-vmon'
REQUIRED_TIMEOUT = 900                      # section 1.3's own --timeout
ROM_MD5 = '66210b4f71df8a580eb175f52b9d0f88'  # 9.0.1 v02.27 Trampoline source
# boot-signature prefs hash of visual-park-v0227.prefs, with the per-run RUNDIR tokenised
# out (ss-slot-boot.sh).  The raw prefs_file_md5 differs per run and is not an identity.
PREFS_MD5 = 'a39a5725904b29cb939349843c54c253'
# #3741: the same template launched with ss-slot-boot.sh --test-boot (ss-shortboot.py and the
# other agent launchers pass it) gains exactly one line, `noclipboard true`, which only keeps
# the host pasteboard out of the run. Measured by `--dry-run` of this profile with and without
# the flag: without it reproduces PREFS_MD5 above. Both are the recipe's prefs; any other
# hash is still a different arm.
PREFS_MD5_TEST_BOOT = 'd88f5f6db0b6019bac2b8486e60e8752'
ADMITTED_PREFS_MD5 = frozenset({PREFS_MD5, PREFS_MD5_TEST_BOOT})
MEDIUM_ASSET = 'disk-ata-921-photoshop'
MEDIUM_BASENAME = 'photoshop701-clean-benchmark-v2.dsk'
CANONICAL_MEDIUM = '/Users/Shared/macemu/' + MEDIUM_BASENAME

# `ss-slot-boot.sh --print-resolved --profile heavy-finder-v0227-vmon`, last refreshed for
# #2210 step 3 (#3378, which dropped NS_M18_VECTOR_LANE=0): env_defaults followed by env.  test_vmon_census.py re-resolves the profile and fails if
# this drifts, so a profile edit cannot silently change what "zero delta" means.
PROFILE_ENV = OrderedDict(
    kv.split('=', 1) for kv in (
        'NS_TERM_DUMP=1 NS_NW_TRAMPOLINE=1 NS_ROM_LENIENT=1 NS_TIME_SCALE=1 '
        'NS_THREAD_QOS=interactive '
        'NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 NS_M18_LIVE_KDP=1 '
        'NS_NW_PIC=1 NS_NW_HOST_IRQ=1 NS_NW_IRQ_CONSUME=1 NS_M18_DTBASE_PROPAGATE=1 '
        'NS_M18_UNIVTABLE_PROPAGATE=1 NS_M18_DEV_ATA=1 NS_M18_DISK_BOOTDEV=1 '
        'NS_M18_DISK_SERVE=1 NS_M18_KEYLARGO_ATA_PARCEL=1 NS_M18_DT_MIRROR_FULL=1 '
        'NS_M18_OFCI_AAPL_INTERRUPTS=0 NS_M18_OFCI_ESCC_TOPOLOGY=1 '
        'NS_M18_HWINFO_PUBLISH=1 NS_M18_LOWMEM_ALIAS=1 NS_M18_IRP_ALIAS=1 NS_M18_PIC_VWIN=1 '
        'NS_M18_IPL_MIRROR=1 NS_M18_SYNTH_PIC_TICK=0 '
        'NS_M18_OFCI_BOOTPATH=/pci/mac-io/ata-3/ata-disk@0:6 NS_M18_NW_DISK_AUTOMOUNT=1 '
        'NS_M18_GUEST_VM_OFF=0 NS_UI_AUTH=1').split())   # NS_M18_VECTOR_LANE=0 retired, #2210

# Per-run plumbing whose VALUE legitimately differs every run.  Present or absent, these
# never count as a delta; the medium keys are checked separately (A4).
PLUMBING = {'HOME', 'NS_JIT_DIAG_LOG', 'NS_JIT_RING_DUMP_PATH', 'NS_WINDOW_TITLE', 'NS_M18_ASSET',
            'NS_M18_ATA_IMAGE', 'NS_M18_DISK_ISO'}

# Retired variables the emulator no longer reads, with the one value historical runs of this
# profile carried.  #2210 deleted the research vector lane, and NS_M18_VECTOR_LANE=0 (its
# off switch, already the default) was dropped from the profile; runs taken before that still
# carry it.  Present at exactly that value, or absent, it is not a delta, so pre- and
# post-#3378 runs stay comparable.  Any other value (`=1` armed the lane) remains a delta,
# because those runs were a different arm.
RETIRED_NO_OP = {
    'NS_M18_VECTOR_LANE': '0',
    'NS_M18_ATA_AIM_RELOC_V2P': '1',
}

# Section 1.4's arm-time receipts.  `[DATA-TXN-HOST-APERTURE] ARMED` is deliberately NOT
# here: it is lazy (printed at the first aperture classification), and section 1.4 says a
# run must not be voided on its absence.  `[UI-AUTH] ARMED` is here because it arms the
# `$AF0` witness every bomb verdict below depends on.
ARM_RECEIPTS = [
    ('MEMRETRY-TOKEN', re.compile(r'^\[MEMRETRY-TOKEN\] ARMED\b', re.M)),
    ('EXT-BOUND-logical', re.compile(r'^\[ARENA-PAST-RAM-FAULT\] EXT-BOUND logical:', re.M)),
    ('UI-AUTH', re.compile(r'^\[UI-AUTH\] ARMED\b', re.M)),
]

RE_SYSV = re.compile(r'^\[SYSV\] osVersion=(0x[0-9a-fA-F]+)', re.M)
RE_READY = re.compile(r"^\[READY\] desktop settled frontApp='Finder'.*?ticks=(\d+) \(([\d.]+)s\)", re.M)
RE_SEGV = re.compile(r'^SIGSEGV\s*$', re.M)
RE_SEGV_EA = re.compile(r'^SIGSEGV\s*\n\s+pc \S+\n\s+ea (0x[0-9a-fA-F]+)', re.M)
# Anchored at line start: the `[FATAL-EXIT-DUMPS] ARMED` banner contains the words
# "a [GUEST-DATA-MMU] FATAL runs ..." on every recipe run, and an unanchored grep scores
# every run as a FATAL (the #1959 census's FATAL column is Y on almost every row for that
# reason).
RE_FATAL = re.compile(r'^\[GUEST-DATA-MMU\] FATAL\b', re.M)
RE_AF0 = re.compile(r'^\[UI-AUTH\] BYTES field=candidate_AF0 .*?hex=([0-9a-fA-F]{4})', re.M)
RE_PHASE_POST = re.compile(r'^\[PHASE\] POST STREAM .*?last\{ms=\d+ call=(\d+).*?quiet_at_end_ms=(\d+)', re.M)
RE_TERM_DRAIN = re.compile(r'census tag=term-drain\b')
RE_LOADGATE = re.compile(r'\[LOADGATE\] verdict=(\S+) phase=during\b[^\n]*')
RE_EXIT = re.compile(r'EXIT=(\d+) TIMED_OUT=([01])')
RE_STAMP = re.compile(r'(\d{8})-(\d{6})(?:\.\d+)?')

NON_ERROR_AF0 = {'0000', 'ffff'}
# Wrapper-visible exits that mean something outside the guest ended the run.
OPERATOR_SIGNAL_EXITS = {129: 'SIGHUP', 130: 'SIGINT', 137: 'SIGKILL', 143: 'SIGTERM'}


# --------------------------------------------------------------------------- reading

def _read(path):
    try:
        if path.endswith('.gz'):
            with gzip.open(path, 'rt', errors='replace') as f:
                return f.read()
        with open(path, errors='replace') as f:
            return f.read()
    except OSError:
        return None


def parse_kv(text):
    """First value wins, as the launch record is written once per key."""
    d = {}
    for line in (text or '').splitlines():
        if '=' in line:
            k, v = line.split('=', 1)
            d.setdefault(k.strip(), v)
    return d


def parse_env(env_line):
    """Split the launch record's space-joined env.  Values may contain spaces (the ROM
    path, the window title), so split only where an UPPER_CASE key and '=' begin."""
    out = OrderedDict()
    for tok in re.split(r'\s+(?=[A-Z][A-Z0-9_]*=)', (env_line or '').strip()):
        if '=' in tok:
            k, v = tok.split('=', 1)
            out[k] = v
    return out


def recipe_env(recipe_path):
    """The `--env K=V` set of section 1.3's fenced command, in file order.
    A value containing `$` (e.g. NS_EXIT_RAMDUMP=$D/...) is a required key with a
    per-run value; it is returned as None, meaning "present, any value"."""
    text = _read(recipe_path)
    if text is None:
        raise SystemExit(f'ss-vmon-census: cannot read recipe {recipe_path}')
    m = re.search(r'^### 1\.3 The boot\b.*?^```bash\n(.*?)^```', text, re.S | re.M)
    if not m:
        raise SystemExit(f'ss-vmon-census: no section 1.3 bash block in {recipe_path}')
    env = OrderedDict()
    for k, v in re.findall(r'--env\s+([A-Z][A-Z0-9_]*)=(\S+)', m.group(1)):
        env[k] = None if '$' in v else v
    if not env:
        raise SystemExit(f'ss-vmon-census: section 1.3 in {recipe_path} has no --env lines')
    return env


def env_fingerprint(renv):
    blob = '\n'.join(f'{k}={"*" if v is None else v}' for k, v in sorted(renv.items()))
    return hashlib.sha1(blob.encode()).hexdigest()[:12]


def _sidecars(run_dir, word):
    """Files an agent left next to the run: `<base>-<word>*` in the parent (and, for a
    `.../X/rundir` copy, `X-<word>*` in the grandparent), plus `*<word>*` inside."""
    found = []
    d = os.path.abspath(run_dir)
    for parent, base in ((os.path.dirname(d), os.path.basename(d)),
                         (os.path.dirname(os.path.dirname(d)), os.path.basename(os.path.dirname(d)))):
        try:
            for n in sorted(os.listdir(parent)):
                if n.startswith(base + '-') and word in n:
                    found.append(os.path.join(parent, n))
        except OSError:
            pass
    try:
        for n in sorted(os.listdir(d)):
            if word in n and os.path.isfile(os.path.join(d, n)):
                found.append(os.path.join(d, n))
    except OSError:
        pass
    return found


def read_dump_words(path):
    """$AF0 (DSErrCode), $C70 (saved PC) and $C74 (saved SR) from an exit RAM dump.
    Reads 0x1000 bytes, never the whole 256 MiB."""
    for p in (path, path + '.gz'):
        if p and os.path.exists(p):
            try:
                opener = gzip.open if p.endswith('.gz') else open
                with opener(p, 'rb') as f:
                    head = f.read(0x1000)
            except OSError:
                return None
            if len(head) < 0xC76:
                return None
            be16 = lambda o: int.from_bytes(head[o:o + 2], 'big')
            be32 = lambda o: int.from_bytes(head[o:o + 4], 'big')
            return {'path': p, 'af0': f'{be16(0xAF0):04x}', 'c70': f'{be32(0xC70):08x}',
                    'c74': f'{be16(0xC74):04x}'}
    return None


# --------------------------------------------------------------------------- one run

def classify(run_dir, renv, extra_copies=()):
    """Return a dict: identity, admission (reasons), outcome, and descriptive columns.

    `extra_copies` are other directories holding copies of the SAME slot run (the
    capture copies a slot rundir into several places); exit and load evidence may be
    split across them."""
    copies = [run_dir] + [c for c in extra_copies if c != run_dir]
    r = OrderedDict(run_dir=os.path.abspath(run_dir))
    excl, void = [], []

    launch_text = _read(os.path.join(run_dir, 'launch'))
    if launch_text is None:
        r.update(admitted=False, status='VOID', reasons=['no-launch-record'], outcome='-')
        return r
    L = parse_kv(launch_text)
    env = parse_env(L.get('env', ''))
    slot_rundir = os.path.dirname(L.get('prefs', '')) or None
    r['slot_rundir'] = slot_rundir
    m = RE_STAMP.search(slot_rundir or run_dir)
    r['stamp'] = m.group(0) if m else '-'
    r['label'] = L.get('label', '')
    r['git_head'] = L.get('git_head', '')[:9]
    r['binary'] = (L['binary_build_id'] if L.get('binary_build_id')
                   else ('md5:' + L['binary_md5'][:12] if L.get('binary_md5') else 'UNRECORDED'))
    r['binary_key'] = 'binary_build_id' if L.get('binary_build_id') else 'binary_md5'
    r['timeout'] = L.get('timeout', '')

    # ---- A0 domain
    if L.get('profile') != PROFILE:
        r.update(admitted=False, status='OUT-OF-DOMAIN', reasons=[f'profile={L.get("profile")}'],
                 outcome='-')
        return r
    if L.get('dry_run', '0') != '0':
        excl.append('dry-run')

    # ---- A1 records present, and the records name ONE run (HOW-WE-WORK: the token that
    # proves which run the instrument read).  The slot rundir in `launch` must agree with
    # the RUNDIR the wrapper printed; a disagreement is FATAL-HARNESS, never a guest result.
    boot_log = None
    for c in copies:
        for n in ('boot.log', 'boot.log.gz'):
            p = os.path.join(c, n)
            if os.path.exists(p) and (boot_log is None or os.path.getsize(p) > os.path.getsize(boot_log)):
                boot_log = p
    log = _read(boot_log) if boot_log else None
    if log is None:
        void.append('no-boot-log')
        log = ''

    # A refusal-only cross-check, never a way to FIND a run (HOW-WE-WORK forbids log-scraping
    # for run identity): the emulator prints NS_JIT_DIAG_LOG, which the wrapper puts inside the
    # slot rundir.  If that names a different rundir, this boot.log belongs to another run.
    # Absent (older binaries), it proves nothing and is not required.
    jm = re.search(r'^\[JIT\] diagnostic log: (/\S+)/jit_diag\.log', log, re.M)
    if jm and slot_rundir and jm.group(1) != slot_rundir:
        r.update(admitted=False, status='FATAL-HARNESS',
                 reasons=[f'boot.log-rundir-mismatch launch={slot_rundir} boot.log={jm.group(1)}'],
                 outcome='-')
        return r

    exit_code, timed_out, exit_src = None, None, None
    for c in copies:
        lo = _read(os.path.join(c, 'launcher.out'))
        if lo:
            rm = re.search(r'RUNDIR=(\S+)', lo)
            if rm and slot_rundir and rm.group(1) != slot_rundir:
                r.update(admitted=False, status='FATAL-HARNESS',
                         reasons=[f'rundir-mismatch launch={slot_rundir} launcher.out={rm.group(1)}'],
                         outcome='-')
                return r
            em = RE_EXIT.search(lo)
            if em:
                exit_code, timed_out, exit_src = int(em.group(1)), em.group(2) == '1', 'launcher.out'
                break
    if exit_code is None:
        # ss-slot-boot.sh writes `exit=` into `verdict` and touches `.timeout-fired` when
        # its own timer ends the run.  A timeout exits 0, so `exit=0` without the sentinel
        # cannot be told from a clean guest exit: that stays unknown, not "timed out".
        for c in copies:
            vd = parse_kv(_read(os.path.join(c, 'verdict')))
            if 'exit' in vd and vd['exit'].strip().lstrip('-').isdigit():
                code = int(vd['exit'])
                fired = any(os.path.exists(os.path.join(cc, '.timeout-fired')) for cc in copies)
                if fired:
                    exit_code, timed_out, exit_src = code, True, 'verdict+sentinel'
                elif code != 0:
                    exit_code, timed_out, exit_src = code, False, 'verdict'
                if exit_code is not None:
                    break
    r['exit'] = '-' if exit_code is None else f'{exit_code}/{"cap" if timed_out else "self"}'
    r['exit_src'] = exit_src or '-'

    # ---- A2..A8 pre-launch identity
    if L.get('rom_md5') != ROM_MD5:
        excl.append(f'rom_md5={L.get("rom_md5", "UNRECORDED")[:8]}')
    if L.get('prefs_md5') not in ADMITTED_PREFS_MD5:
        excl.append(f'prefs_md5={L.get("prefs_md5", "UNRECORDED")[:8]}')
    ident = L.get('ata_identity', '')
    image = env.get('NS_M18_ATA_IMAGE', '')
    if f'asset={MEDIUM_ASSET}' not in ident or os.path.basename(image) != MEDIUM_BASENAME:
        excl.append('medium-not-photoshop701')
    elif os.path.abspath(image) == CANONICAL_MEDIUM:
        excl.append('medium-not-private-clone')
    if '9.0.1' not in env.get('NS_M18_ASSET', ''):
        excl.append('trampoline-asset-not-9.0.1')

    delta = []
    expected = OrderedDict(PROFILE_ENV)
    expected.update(renv)
    for k, v in expected.items():
        if k not in env:
            delta.append(f'-{k}')
        elif v is not None and env[k] != v:
            delta.append(f'{k}={env[k]}')
    for k in env:
        if k not in expected and k not in PLUMBING and RETIRED_NO_OP.get(k) != env[k]:
            delta.append(f'+{k}')
    r['env_delta'] = ' '.join(delta) or '0'
    if delta:
        excl.append('env-delta')

    try:
        cap = int(L.get('timeout', ''))
    except ValueError:
        cap = None
    if cap != REQUIRED_TIMEOUT:
        excl.append(f'cap={L.get("timeout", "UNRECORDED")}')
    if L.get('host_exclusive') != 'acquired':
        excl.append('no-exclusive-lease')
    if L.get('src_tree_dirty', 'UNRECORDED') != 'no':
        excl.append(f'src_tree_dirty={L.get("src_tree_dirty", "UNRECORDED")}')

    # ---- load: recorded, stratified, never an exclusion except a bypassed gate.
    load, load_detail, bypass = 'UNRECORDED', '', False
    texts = [log] + [_read(p) or '' for c in copies for p in _sidecars(c, 'loadgate')]
    for t in texts:
        for lm in RE_LOADGATE.finditer(t):
            load = lm.group(1)
            mean = re.search(r'\bmean=([\d.]+)', lm.group(0))
            mx = re.search(r'\bmax=([\d.]+)', lm.group(0))
            load_detail = f'mean={mean.group(1) if mean else "?"} max={mx.group(1) if mx else "?"}'
        if 'accept_high=1' in t or 'ACCEPTED-HIGH' in t:
            bypass = True
    r['load'] = load
    r['load_detail'] = load_detail
    if bypass:
        excl.append('load-gate-bypassed')
    lock = 'UNRECORDED'
    for c in copies:
        for p in _sidecars(c, 'lock'):
            kv = parse_kv(_read(p))
            if kv.get('pid') and kv.get('started'):
                lock = 'RECORDED' + ('+measurement' if kv.get('measurement') == '1' else '')
    r['lock'] = lock

    # ---- validity of the run itself (VOID): exit record, operator kill, arm receipts.
    if exit_code is None:
        void.append('no-exit-record')
    elif not timed_out and exit_code in OPERATOR_SIGNAL_EXITS and not RE_SEGV.search(log) \
            and not RE_FATAL.search(log):
        void.append(f'external-{OPERATOR_SIGNAL_EXITS[exit_code]}')
    elif not timed_out and exit_code == 0 and RE_TERM_DRAIN.search(log):
        void.append('external-SIGTERM(term-drain)')
    if log:
        missing = [n for n, rx in ARM_RECEIPTS if not rx.search(log)]
        if missing:
            void.append('missing-receipt:' + ','.join(missing))

    # ---- outcome, from in-band witnesses only.
    sysv = RE_SYSV.search(log)
    ready = RE_READY.search(log)
    segv = RE_SEGV.search(log)
    fatal = RE_FATAL.search(log)
    # $AF0 is keyed on its FINAL value, not on "any error sample".  Measured 2026-09-24 on
    # i1691-ctct-20260919/T1: $AF0 went 0000 -> 0003 -> 0000 within ~0.2 s, 460 s into a
    # run whose desktop was complete and alive to the 900 s cap.  Scoring that blip as a
    # SysError outcome would call a cap-surviving run a failure.  An excursion that did not
    # hold is kept as a flag (af0_excursion), never as the outcome.  The final value is the
    # UI-AUTH LAST_SAMPLED_STATE sample (recorded separately from the bounded transition
    # list, so an `overflow=` in that list does not lose it), else the exit RAM dump.
    kind, seq, last_sampled = None, [], None
    for line in log.splitlines():
        km = re.match(r'\[UI-AUTH\] RECORD phase=\d+ kind=(\w+)', line)
        if km:
            kind = km.group(1)
            continue
        am = RE_AF0.match(line)
        if am:
            v = am.group(1).lower()
            if kind == 'STATE':
                seq.append(v)
            elif kind == 'LAST_SAMPLED_STATE':
                last_sampled = v
    dump = read_dump_words(env.get('NS_EXIT_RAMDUMP', ''))
    if last_sampled or seq:
        af0_final, af0_src = (last_sampled or seq[-1]), 'ui-auth'
    elif dump:
        af0_final, af0_src = dump['af0'], 'dump'
    else:
        af0_final, af0_src = None, 'UNMEASURED'
    af0_final_err = af0_final is not None and af0_final not in NON_ERROR_AF0
    excursions = [v for v in OrderedDict.fromkeys(seq) if v not in NON_ERROR_AF0 and v != af0_final]
    r['af0_excursion'] = ','.join(excursions) or '-'
    r['af0_overflow'] = 'yes' if re.search(r'^\[UI-AUTH\] PHASE .*\boverflow=[1-9]', log, re.M) else 'no'
    r['sysv'] = sysv.group(1) if sysv else '-'
    r['ready_s'] = ready.group(2) if ready else '-'
    r['ticks_at_ready'] = ready.group(1) if ready else '-'
    if seq or last_sampled:
        # Consecutive repeats collapsed, order kept: 0000>ffff>0000>0003>0000 must not read
        # as 0000>ffff>0003, which hides that the error cleared.
        trail = [v for i, v in enumerate(seq) if i == 0 or v != seq[i - 1]]
        r['af0'] = '>'.join(trail) + (f' last={last_sampled}' if last_sampled else '')
    else:
        r['af0'] = f'dump:{dump["af0"]}' if dump else 'UNMEASURED'
    r['af0_final'] = af0_final or 'UNMEASURED'
    r['af0_src'] = af0_src
    pm = RE_PHASE_POST.search(log)
    r['fe06_last'] = pm.group(1) if pm else '-'
    sm = RE_SEGV_EA.search(log)
    died = ('SIGSEGV' + (f' ea {sm.group(1)}' if sm else '')) if segv else \
        ('GUEST-DATA-MMU FATAL' if fatal else
         (f'exit {exit_code}' if exit_code not in (None, 0) and not timed_out else None))

    where = '(post-SYSV)' if sysv else '(pre-SYSV)'
    if ready:
        if died:
            outcome = 'READY-THEN-DIED'
        elif af0_final_err:
            # The error code was still set when the run ended.  That is a SysError the
            # guest did not clear; whether the desktop still answered is NOT established.
            outcome = f'READY-THEN-AF0-HELD:{af0_final}'
        elif timed_out:
            outcome = 'READY-TO-CAP'
        else:
            outcome = 'READY-THEN-ENDED'     # clean self-exit or unknown end after READY
    elif af0_final_err:
        if sysv:
            outcome = f'BOMB-POST-SYSV:{af0_final}'
        else:
            shape = 'UNSHAPED'
            if dump and dump['af0'] not in NON_ERROR_AF0:
                # #1959 section 2: CFM NK code 0x12 bombs have S=1 in the saved SR; the
                # wild 68k transfers have S=0.  Nothing finer is inferred here.
                shape = 'CFM-S1' if int(dump['c74'], 16) & 0x2000 else 'WILD-S0'
            outcome = f'BOMB-PRE-SYSV:{shape}'
    elif died:
        outcome = 'DIED-PRE-READY' + where
    elif timed_out:
        # No READY, no held error, no death, and the cap ended it.  Only scorable if the
        # $AF0 witness was live: otherwise a half-drawn bomb and a stall are the same log.
        outcome = ('NO-READY-AT-CAP' + where) if af0_src != 'UNMEASURED' else 'UNSCORABLE'
    else:
        outcome = 'UNSCORABLE'
    if outcome == 'UNSCORABLE':
        void.append('outcome-unscorable(af0-unmeasured-or-end-unknown)')
    r['died'] = died or '-'
    r['outcome'] = outcome

    reasons = excl + void
    r['reasons'] = reasons
    r['admitted'] = not reasons
    r['status'] = 'ADMITTED' if not reasons else ('VOID' if void and not excl else 'EXCLUDED')
    return r


# --------------------------------------------------------------------------- census

def discover(root, since):
    """Every `launch` under root whose run stamp (or mtime, if no stamp) is on or after
    `since`, grouped by the slot rundir it names, so that copies of one run count once."""
    groups = defaultdict(list)
    since_key = since.replace('-', '')
    for dirpath, dirnames, filenames in os.walk(root, followlinks=False):
        if 'launch' not in filenames:
            continue
        lp = os.path.join(dirpath, 'launch')
        L = parse_kv(_read(lp))
        if L.get('profile') != PROFILE:
            continue
        key = os.path.dirname(L.get('prefs', '')) or dirpath
        m = RE_STAMP.search(key)
        day = m.group(1) if m else _dt.datetime.fromtimestamp(os.path.getmtime(lp)).strftime('%Y%m%d')
        if day < since_key:
            continue
        groups[key].append(dirpath)
    return groups


def _primary(copies):
    def score(c):
        lo = _read(os.path.join(c, 'launcher.out')) or ''
        return (bool(RE_EXIT.search(lo)), os.path.exists(os.path.join(c, 'boot.log')),
                len(os.listdir(c)))
    return sorted(copies, key=score, reverse=True)[0]


def wilson(k, n, z=1.96):
    if n == 0:
        return None
    p = k / n
    d = 1 + z * z / n
    c = p + z * z / (2 * n)
    h = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n))
    return max(0.0, (c - h) / d), min(1.0, (c + h) / d)


def rate_line(tag, rows, fp):
    n = len(rows)
    if n == 0:
        return (f'RATE {tag}: REFUSED -- admitted=0.  No gate-passing attempt is in scope, so '
                f'there is no rate; this is NOT a rate of 0.')
    oc = Counter(r['outcome'] for r in rows)
    k = sum(c for o, c in oc.items() if o.startswith('READY'))
    lo, hi = wilson(k, n)
    loads = Counter(r['load'] for r in rows)
    bins = sorted({r['binary'] for r in rows})
    parts = ' '.join(f'{o}={c}' for o, c in sorted(oc.items()))
    return (f'RATE {tag}: READY {k}/{n} admitted (Wilson95 {lo:.2f}-{hi:.2f}); '
            f'outcomes {{{parts}}}; load {{{" ".join(f"{a}={b}" for a, b in sorted(loads.items()))}}}; '
            f'binaries={len(bins)}; recipe_env_fp={fp}')


COLUMNS = ['stamp', 'status', 'outcome', 'binary', 'git_head', 'label', 'timeout', 'exit',
           'sysv', 'ready_s', 'ticks_at_ready', 'af0', 'af0_final', 'af0_src', 'af0_excursion', 'af0_overflow', 'died', 'fe06_last', 'load', 'lock',
           'env_delta', 'reasons', 'run_dir']


def census(root, since, recipe_path, tsv=None, out=sys.stdout):
    renv = recipe_env(recipe_path)
    fp = env_fingerprint(renv)
    groups = discover(root, since)
    rows = []
    for key, copies in groups.items():
        primary = _primary(copies)
        r = classify(primary, renv, extra_copies=copies)
        r['copies'] = len(copies)
        rows.append(r)
    rows.sort(key=lambda r: r.get('stamp', ''))

    print(f'# ss-vmon-census root={root} since={since} profile={PROFILE}', file=out)
    print(f'# reference: profile env ({len(PROFILE_ENV)} keys) + section 1.3 of {recipe_path} '
          f'({len(renv)} keys), recipe_env_fp={fp}; cap={REQUIRED_TIMEOUT}s', file=out)
    print(f'# candidates={len(rows)} (distinct slot runs; '
          f'{sum(len(c) for c in groups.values())} retained copies)', file=out)
    if tsv:
        with open(tsv, 'w') as f:
            f.write('\t'.join(COLUMNS) + '\n')
            for r in rows:
                f.write('\t'.join(str(r.get(c, '-')) if c != 'reasons' else ','.join(r['reasons'])
                                  for c in COLUMNS) + '\n')
        print(f'# rows -> {tsv}', file=out)

    status = Counter(r['status'] for r in rows)
    print('\n## Admission', file=out)
    for s in ('ADMITTED', 'EXCLUDED', 'VOID', 'FATAL-HARNESS', 'OUT-OF-DOMAIN'):
        print(f'{s:15s} {status.get(s, 0)}', file=out)
    reasons = Counter()
    for r in rows:
        for x in r.get('reasons', []):
            reasons[re.sub(r'=.*', '=*', x) if x.startswith(('cap=', 'rom_md5', 'prefs_md5', 'src_tree'))
                    else x.split(':')[0]] += 1
    print('\n## Exclusions and voids, itemised (a run may carry several reasons)', file=out)
    for x, c in reasons.most_common():
        print(f'  {c:4d}  {x}', file=out)
    deltas = Counter()
    for r in rows:
        if r.get('env_delta', '0') != '0':
            for d in r['env_delta'].split():
                deltas[d.split('=')[0] if not d.startswith(('+', '-')) else d] += 1
    if deltas:
        print('\n## env deltas vs profile + section 1.3 (runs carrying each)', file=out)
        for d, c in deltas.most_common():
            print(f'  {c:4d}  {d}', file=out)

    adm = [r for r in rows if r['admitted']]
    print('\n## Admitted runs', file=out)
    for r in adm:
        print(f'  {r["stamp"]:24s} {r["binary"]:26s} {r["git_head"]:9s} {r["outcome"]:26s} '
              f'READY={r["ready_s"]:>6s} ticks={r["ticks_at_ready"]:>6s} af0_final={r["af0_final"]}({r["af0_src"]}) '
              f'excursion={r["af0_excursion"]:5s} died={r["died"]:30s} '
              f'load={r["load"]:10s} lock={r["lock"]:10s} {os.path.relpath(r["run_dir"], root)}',
              file=out)
    print('\n## Rates', file=out)
    by_bin = defaultdict(list)
    for r in adm:
        by_bin[(r['binary'], r['git_head'])].append(r)
    for (b, g), rs in sorted(by_bin.items(), key=lambda kv: kv[1][0]['stamp']):
        print(rate_line(f'binary {b} ({g})', rs, fp), file=out)
    pooled = rate_line(f'POOLED over {len(by_bin)} binaries -- NOT a single-binary rate', adm, fp)
    print(pooled, file=out)
    return rows, (0 if adm else 3)


# --------------------------------------------------------------------------- CLI

def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[1])
    ap.add_argument('--recipe', default=DEFAULT_RECIPE, help='FINDER-VM-ON-RECIPE.md to take section 1.3 from')
    sub = ap.add_subparsers(dest='cmd', required=True)
    c1 = sub.add_parser('classify', help='score one run directory')
    c1.add_argument('run_dir')
    c1.add_argument('--json', action='store_true')
    c2 = sub.add_parser('census', help='score every recipe-profile run under a root')
    c2.add_argument('--root', default=None,
                    help='runs root (default: the resolved dumps root, sheeplib/dumps.py)')
    c2.add_argument('--since', default='2026-09-16')
    c2.add_argument('--tsv')
    a = ap.parse_args(argv)
    if a.cmd == 'classify':
        r = classify(a.run_dir, recipe_env(a.recipe))
        if a.json:
            print(json.dumps(r, indent=1))
        else:
            for k, v in r.items():
                print(f'{k}: {",".join(v) if isinstance(v, list) else v}')
        return 0 if r.get('admitted') else 1
    if a.root is None:
        a.root = str(dumps_root())
    if not os.path.isdir(a.root):
        print(f'ss-vmon-census: root {a.root} is not a directory', file=sys.stderr)
        return 2
    _, rc = census(a.root, a.since, a.recipe, a.tsv)
    return rc


if __name__ == '__main__':
    sys.exit(main())
