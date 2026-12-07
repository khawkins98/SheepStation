#!/usr/bin/env python3
"""Score the #1621 S1a C,T,C,T pair from four slot run directories.

This is a refusal-first reader of the retained launch and boot receipts. It does
not start guests and cannot turn a missing lane witness into a zero count.
"""
import argparse
import re
from pathlib import Path


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def env_tokens(launch):
    # The launch's instr_env is already sorted and excludes incidental slot paths.
    return dict(token.split('=', 1) for token in launch['instr_env'].split(' ')
                if '=' in token)


LOW12_ROW = re.compile(
    r'^\[FLATMAP-CENSUS\] LOW12 lane=(?P<lane>\S+) phase=(?P<phase>\S+) '
    r's1_alias=(?P<alias>[01]) classified_dr1=(?P<classified>\d+) '
    r'unclassified=(?P<unclassified>\d+) '
    r'anchors\{page0=(?P<page0>\d+/\d+) low_shift=(?P<shift>\d+/\d+)\} '
    r'REMAP=(?P<remap>\S+) REMAP-served\{at_pa=(?P<at_pa>\S+) '
    r'BLIND-REMAP=(?P<blind>\S+) unknown=(?P<unknown>\d+)\} '
    r'verdict=(?P<verdict>\S+) frame_control=(?P<frame>\S+)', re.M)


def low12_rows(log, expected, problems):
    """Only a covered, stable post-publish row can score the S1a range."""
    if '[FLATMAP-CENSUS] LOW12 range=[00000000,00c00000)' not in log:
        problems.append('exact LOW12 range header absent')
    alias = '1' if expected == 'low' else '0'
    rows = {}
    for match in LOW12_ROW.finditer(log):
        row = match.groupdict()
        if row['phase'] != 'post-publish' or row['alias'] != alias:
            continue
        lane = row['lane']
        if lane in rows:
            problems.append(f'{lane}: duplicate post-publish s1_alias={alias} LOW12 row')
            continue
        if int(row['unclassified']):
            problems.append(f'{lane}: LOW12 unclassified accesses')
        if int(row['classified']) == 0:
            # The printer emits idle lane/phase combinations as UNMEASURED;
            # they cannot be treated as measured zeroes.
            continue
        rows[lane] = row
        anchors = [tuple(map(int, row[key].split('/'))) for key in ('page0', 'shift')]
        if not any(agree for agree, _ in anchors) or any(contra for _, contra in anchors):
            problems.append(f'{lane}: no contradiction-free in-window LOW12 anchor')
        if row['verdict'] != 'MEASURED' or row['frame'] != 'PASS':
            problems.append(f'{lane}: LOW12 verdict/frame control not measured PASS')
        try:
            remap, at_pa, blind = (int(row[key]) for key in ('remap', 'at_pa', 'blind'))
        except ValueError:
            problems.append(f'{lane}: LOW12 REMAP or served count UNMEASURED')
            continue
        if not remap or remap != at_pa + blind + int(row['unknown']):
            problems.append(f'{lane}: LOW12 REMAP coverage absent or inconsistent')
        if int(row['unknown']):
            problems.append(f'{lane}: LOW12 served frame unknown')
        if expected == 'low' and blind:
            problems.append(f'{lane}: active S1a LOW12 BLIND-REMAP={blind}')
    if not rows:
        problems.append(f'no covered post-publish s1_alias={alias} LOW12 lane row')
    if expected == 'off' and not any(row['blind'].isdigit() and int(row['blind']) > 0
                                     for row in rows.values()):
        problems.append('off-arm positive LOW12 BLIND-REMAP control absent')
    return rows


def one_run(path, expected):
    try:
        launch = fields(path / 'launch')
        lease = fields(path / 'lease.snapshot')
        log = (path / 'boot.log').read_text(errors='replace')
    except OSError as exc:
        return {}, {}, None, [f'launch, lease or boot receipt unreadable: {exc}'], [], {}
    env = env_tokens(launch) if 'instr_env' in launch else {}
    problems = []
    fatal = []
    # The wrapper's lease is per-slot and may be overwritten by the next run.
    # The caller must retain a snapshot before releasing that slot. A copied
    # boot.log without this exact PID/start/run token must never get a verdict.
    for key in ('wrapper_pid', 'emu_pid', 'start'):
        if not lease.get(key, '').isdigit():
            fatal.append(f'lease {key} absent or nonnumeric')
    if lease.get('rundir') != str(path) or Path(launch.get('prefs', '')).parent != path:
        fatal.append('lease/launch run directory differs from input')
    for key in ('label', 'binary', 'host_exclusive'):
        if not lease.get(key) or lease.get(key) != launch.get(key):
            fatal.append(f'lease/launch {key} differs or absent')
    if lease.get('host_exclusive') != 'acquired':
        fatal.append('exact lease was not exclusive')
    if lease.get('end', '').isdigit() and lease.get('start', '').isdigit():
        if int(lease['end']) < int(lease['start']):
            fatal.append('lease end precedes start')
    else:
        fatal.append('completed lease end absent')
    token = (lease.get('wrapper_pid'), lease.get('emu_pid'), lease.get('start'),
             lease.get('rundir'))
    if not env:
        problems.append('instrument env absent')
    if env.get('NS_M18_BLUE_VIEW') != expected:
        problems.append('blue-view launch env differs from ordered arm')
    for key, value in {'NS_M18_FLATMAP_CENSUS': '1',
                       'NS_M18_FLATMAP_CENSUS_OPEN_MS': '0',
                       'NS_M18_FLATMAP_CENSUS_LANES': 'all'}.items():
        if env.get(key) != value:
            problems.append(f'{key} missing or wrong')
    if launch.get('host_exclusive') != 'acquired':
        problems.append('exclusive lease absent')
    if launch.get('binary_build_id', '').startswith('macho-loaded-v1:') is False:
        problems.append('loaded binary identity absent')
    if '[FLATMAP-CENSUS] LANES END' not in log:
        problems.append('census end absent')
    if '[FLATMAP-CENSUS] LANES DECODER data(page0->00004000)=PASS' not in log:
        problems.append('page-zero decoder control absent')
    if not re.search(r'LANES RECONCILE do_interpret cpu-thread snapshots=[1-9]\d* mismatches=0 .* MATCH', log):
        problems.append('CPU-thread do_interpret reconciliation absent')
    if not re.search(r'LANES RECONCILE per-array cpu-thread checks=[1-9]\d* mismatches=0 MATCH', log):
        problems.append('CPU-thread per-array reconciliation absent')
    if '[S1-LOWMEM] FAIL-STOP' in log:
        problems.append('S1 fail-stop fired')
    if '[READY]' not in log:
        problems.append('Finder READY absent')
    if '[CUDA] authentic guest POWERDOWN' not in log:
        problems.append('authentic shutdown absent')
    if expected == 'low':
        for marker in ('[S1-LOWMEM] ARMED ', '[S1-LOWMEM] INTERLOCK lanes=',
                       '[S1-LOWMEM] ACTIVE ', '[S1-LOWMEM] REPORT activation{active=1',
                       '[S1-LOWMEM] REPORT vector_f20{',
                       '[S1-LOWMEM] REPORT exec_return_0x284c{'):
            if marker not in log:
                problems.append(f'missing {marker}')
        if not re.search(r'\[S1-LOWMEM\] ACTIVE .*verify=PASS pages=3068', log):
            problems.append('low-map verification absent')
        if not re.search(r'\[S1-LOWMEM\] INTERLOCK lanes=\d+ verdict=ADMIT', log):
            problems.append('lane interlock did not admit')
        if not re.search(r'LANES SPLIT pages_split=\d+[^\n]*verdict=MEASURED', log):
            problems.append('measured split summary absent')
        if not re.search(r'LANES PHYS-LOW dr1_writes_to_phys\[0,3000\)=0\b', log):
            problems.append('physical-low DR1 write zero absent')
        if not re.search(r'REPORT vector_f20\{[^\n]*matches_stub=1', log):
            problems.append('physical vector witness absent')
        if not re.search(r'REPORT exec_return_0x284c\{fetches=[1-9]\d*[^\n]*bad=0', log):
            problems.append('exec-return witness absent')
        if not re.search(r'REPORT resume_redirect_words01\{[^\n]*to_phys_0_4=0\b', log):
            problems.append('resume redirect physical-zero absent')
        if not re.search(r'REPORT interp_route\{dr1_alias=[1-9]\d*', log):
            problems.append('interpreted DR1 alias positive control absent')
        if not re.search(r'REPORT fetch\{[^\n]*alias_fetch_words=[1-9]\d*', log):
            problems.append('IR1 alias-fetch positive control absent')
    else:
        if '[S1-LOWMEM] OFF source=' not in log:
            problems.append('off-arm receipt absent')

    rows = low12_rows(log, expected, problems)
    return launch, env, token, fatal, problems, rows


def score(paths):
    expected = ('off', 'low', 'off', 'low')
    runs = [one_run(path, arm) for path, arm in zip(paths, expected)]
    for control, treatment in ((0, 1), (2, 3)):
        control_rows = runs[control][5]
        treatment_rows = runs[treatment][5]
        for lane, row in control_rows.items():
            if row['blind'].isdigit() and int(row['blind']) > 0 and lane not in treatment_rows:
                runs[treatment][4].append(f'{lane}: treatment lacks covered LOW12 lane from control')
    base, base_env, _, _, _, _ = runs[0]
    identity = ('binary_build_id', 'rom_md5', 'ata_identity', 'profile')
    tokens = [run[2] for run in runs]
    for i, (launch, env, token, fatal, problems, rows) in enumerate(runs):
        if token is None or tokens.count(token) != 1:
            fatal.append('exact lease PID/start/run token absent or reused')
        for key in identity:
            if not base.get(key) or launch.get(key) != base[key]:
                fatal.append(f'{key} differs or absent')
        # The wrapper replaces the private writable image path in each run.
        # Source media identity is checked above via ata_identity.
        incidental = {'NS_M18_BLUE_VIEW', 'NS_M18_ATA_IMAGE', 'NS_M18_DISK_ISO'}
        left = {k: v for k, v in base_env.items() if k not in incidental}
        right = {k: v for k, v in env.items() if k not in incidental}
        if left != right:
            fatal.append('instrument env differs beyond NS_M18_BLUE_VIEW')
        verdict = 'FATAL-HARNESS' if fatal else ('UNMEASURED' if problems else 'PASS')
        print(f'S1A run={i + 1} arm={expected[i]} verdict={verdict} '
              f'run_dir={paths[i]} reasons={"; ".join(fatal + problems) if fatal or problems else "none"}')
    n = sum(not fatal and not problems for _, _, _, fatal, problems, _ in runs)
    overall = ('FATAL-HARNESS' if any(fatal for _, _, _, fatal, _, _ in runs)
               else ('PASS' if n == 4 else 'UNMEASURED'))
    print(f'S1A PAIR verdict={overall} admitted={n}/4 order=C,T,C,T')
    return 0 if n == 4 else 2


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('runs', nargs=4, type=Path, help='ordered C T C T slot run dirs')
    args = p.parse_args()
    raise SystemExit(score(args.runs))


if __name__ == '__main__':
    main()
