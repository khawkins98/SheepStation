#!/usr/bin/env bash
# Historical rung labels over recognized producer records, not a whole-boot verdict.
# Contract and source owners: docs/newworld-boot/BOOT-PROGRESS-LADDER.md (#1257).
# Python 3 is required; a missing parser fails before any verdict.
set -euo pipefail
LOG="${1:?usage: boot-progress.sh <boot.log>}"
[ -f "$LOG" ] || { echo "boot-progress: no such log: $LOG" >&2; exit 2; }
exec python3 - "$LOG" <<'PY'
import re
import sys

# Match complete records, not quoted markers or arbitrary dr68k/dec_expiries text.
# These are observations at different sites; missing earlier rungs are not implied.
patterns = {
    'tramp': r"\[S2B-LOADER\] placed [0-9]+ PT_LOAD from '.+' \(family=[^ ]+ entry=0x[0-9a-f]+ image-top=0x[0-9a-f]+, bytes=[0-9]+\)",
    'dr68k': r'\[DR68K\] first instruction: r24=0x[0-9a-f]{8} ppc_block=0x[0-9a-f]{8} — 68k DR emulator started',
    'dr_summary': r'\[NW-PROG dr68k\] +dr68k=([01]) +(OK|NONE) +68k DR emulator entered; 0=never started',
    'sched': r'\[NW-PROG sched\] +dec_expiries=([0-9]+) +(PARK|OK|DONE) +scheduler liveness: 5-6=long-park, >=40=baseline-healthy, >=200=milestone-done',
    'mount': r'\[(?:ATA|ATAPI)-ACCEPT\] boot-vcb=PASS ptr=[0-9a-f]{8} sig=[0-9a-f]{4} drive=-?[0-9]+ refnum=-?[0-9]+',
    'sysv': r'\[SYSV\] osVersion=0x[0-9A-F]{4} \([0-9]+\.[0-9]+\.[0-9]+\)',
    'finder': r"\[APP\] frontApp='Finder' modal=[01] win=0x[0-9a-f]+ title='[^']*' ticks=[0-9]+",
    'idle_finder': r"\[BOOT\] idle frontApp='Finder' modal=[01] win=0x[0-9a-f]+ title='[^']*' menubar=[0-9]+ ticks=[0-9]+ \([0-9]+\.[0-9]s\)",
    'ready': r"\[READY\] desktop settled frontApp='[^']*' menubar=[0-9]+ modal=0 ticks=[0-9]+ \([0-9]+\.[0-9]s\)",
}
patterns = {key: re.compile(value) for key, value in patterns.items()}
hits = dict.fromkeys(patterns, 0)
lines = accepted = dec = dr_summary = 0
park = alarms = 0
try:
    with open(sys.argv[1], encoding='utf-8', errors='replace') as log:
        for raw in log:
            lines += 1
            line = raw.rstrip('\r\n')
            for key, pattern in patterns.items():
                match = pattern.fullmatch(line)
                if match:
                    hits[key] += 1
                    accepted += 1
                    if key == 'sched':
                        dec = max(dec, int(match[1]))
                    if key == 'dr_summary':
                        dr_summary = max(dr_summary, int(match[1]))
            # Sampling hints only. Neither these nor a SysError string establishes a rung.
            park += bool(re.fullmatch(r'\[JIT [0-9]+\.[0-9]s\] HOT-PC pc=68067ed4 sampled [0-9]+ consecutive heartbeats \(may be sampling artifact\)', line))
            alarms += bool(re.fullmatch(r'\[STALL\] still wedged at [0-9]+\.[0-9]s \(no new blocks for [0-9]+s, [0-9]+M/s, pre-idle\)', line))
            alarms += bool(re.fullmatch(r"\[ALARM\] boot stalled at [0-9]+\.[0-9]s: no new blocks for [0-9]+s, guest NOT idle, still spinning [0-9]+M/s -> pre-idle busy loop \(cause unclassified\)\. (?:Front window/dialog title='|WindowManager not up; capture the pre-System screen and measure the blocked task's real wait\.)", line))
except OSError as error:
    print(f'boot-progress: cannot read log: {error}', file=sys.stderr)
    sys.exit(2)

print(f'  coverage: lines_inspected={lines} recognized_records={accepted} complete_boot=UNMEASURED')
if not accepted:
    print('BOOT-PROGRESS: INCONCLUSIVE — no recognized progress records')
    sys.exit(1)

tramp = int(bool(hits['tramp']))
dr = int(bool(hits['dr68k'] or dr_summary))
mount, sysv, ready = (int(bool(hits[key])) for key in ('mount', 'sysv', 'ready'))
finder = int(bool(hits['finder'] or hits['idle_finder']))
rung, name = 0, 'recognized summary only; no higher milestone observed'
if tramp or dec >= 40:
    rung, name = 1, 'payload placement or cumulative scheduler threshold observed'
if dr:
    rung, name = 2, '68k world starts (DR entry observed)'
if mount:
    rung, name = 4, 'boot VCB acceptance observed'
if sysv:
    rung, name = 6, 'low-memory System version observed at idle'
if finder:
    rung, name = 7, 'Finder frontApp observation (not desktop completion)'
if ready:
    rung, name = 7, 'READY heuristic observed (not pixel or current-Finder proof)'
print(f'BOOT-PROGRESS: L{rung} — {name}')
print(f'  evidence: tramp={tramp} dr68k={dr} dec_expiries={dec} mount={mount} sysv={sysv} finder={finder} ready={ready}')
print('  limits: missing rungs unmeasured; scheduler maximum is process-cumulative, not a generation delta')
if park or alarms:
    print(f'  hints: #101-park-hits={park} alarm/stall={alarms} (producer sampling/watchdog hints, not diagnosed walls)')
print(f'  log: {sys.argv[1]}')
PY
