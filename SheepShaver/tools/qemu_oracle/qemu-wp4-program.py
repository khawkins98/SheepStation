#!/usr/bin/env python3
"""Strict host checker for the bounded, read-only WP4 QEMU observer.

This consumes independently preserved guest receipts; it does not create them,
run a guest, infer PR from an opcode, or certify guest/lifecycle health.
"""
import argparse
import json
import pathlib
import re

PREFIX = '[WP4-PROGRAM-ORACLE] '
WORDS = ['7c651b78', '7c862378', '38e06a17', None, '7ce33b78', '4e800020']
CAUSE = {'benign': '60000000', 'illegal': '00000000', 'privileged': '7ce000a6'}
BEFORE = re.compile(
    r'WP4BEFOREv1 nonce=([0-9a-f]{16}) mode=(benign|illegal|privileged) '
    r'build=([0-9a-f]{16}) descriptor=([0-9a-f]{8}) toc=([0-9a-f]{8}) '
    r'entry=([0-9a-f]{8}) pc=([0-9a-f]{8}) word=([0-9a-f]{8}) '
    r'hi=([0-9a-f]{8}) lo=([0-9a-f]{8}) words=([0-9a-f,]{53})\r')
AFTER = re.compile(r'WP4AFTERv1 nonce=([0-9a-f]{16}) mode=(benign|illegal|privileged) '
                   r'build=([0-9a-f]{16}) returned=([0-9a-f]{8})\r')


INSTRUCTION_EVENTS = {'stub-entry-pre', 'nonce-high-copied', 'prefix-pre-marker',
                      'post-nop-boundary', 'stub-resumed', 'stub-result-pre-blr'}
TB_EVENTS = {'physical-vector-pre', 'handler-entry-pre', 'handler-continued-tb', 'stub-return'}


class Refused(ValueError):
    pass


def require(condition, reason):
    if not condition:
        raise Refused(reason)


def hexnum(event, key, digits=8):
    value = event.get(key)
    require(isinstance(value, str) and re.fullmatch('[0-9a-f]{%d}' % digits, value),
            'invalid ' + key)
    return int(value, 16)


def no_duplicates(pairs):
    row = {}
    for key, value in pairs:
        require(key not in row, 'duplicate JSON key')
        row[key] = value
    return row


def check(log, before, *, nonce, mode, run, build, after=None):
    require(re.fullmatch('[0-9a-f]{16}', nonce) and int(nonce, 16), 'invalid nonce')
    require(mode in CAUSE and re.fullmatch('[0-9a-f]{32}', run), 'invalid run/mode')
    require(re.fullmatch('[0-9a-f]{16}', build), 'invalid build')
    match = BEFORE.fullmatch(before)
    require(match, 'invalid BEFORE grammar')
    n, m, b, descriptor, toc, entry, pc, word, hi, lo, words = match.groups()
    expected = WORDS.copy()
    expected[3] = CAUSE[mode]
    require((n, m, b) == (nonce, mode, build), 'BEFORE identity')
    require(hi + lo == nonce and word == CAUSE[mode] and words.split(',') == expected,
            'BEFORE words/nonce')
    entry, pc = int(entry, 16), int(pc, 16)
    require(entry and not entry % 4 and entry <= 0xffffffe7 and pc == entry + 12,
            'BEFORE entry/cause')
    require(int(descriptor, 16) and not int(descriptor, 16) % 4, 'BEFORE descriptor')
    require(len(log.encode()) <= 1024 * 1024, 'log byte cap')
    rows = []
    for line in log.splitlines():
        if not line.startswith(PREFIX):
            require('[WP4-PROGRAM-ORACLE]' not in line, 'malformed observer line')
            continue
        try:
            row = json.loads(line[len(PREFIX):], object_pairs_hook=no_duplicates)
        except (ValueError, TypeError) as exc:
            raise Refused('invalid observer JSON') from exc
        require(isinstance(row, dict), 'observer row shape')
        rows.append(row)
    require(2 <= len(rows) <= 128, 'missing/overflow observer records')
    for seq, row in enumerate(rows, 1):
        require(row.get('schema') == 2 and type(row.get('seq')) is int and row['seq'] == seq,
                'schema/sequence gap')
        require((row.get('nonce'), row.get('mode'), row.get('run')) == (nonce, mode, run),
                'observer identity')
    for row in rows:
        # Schema 2 never reinterprets schema 1's ambiguous PC field. Callback
        # metadata supplies the site; raw_nip is a mandatory available sample,
        # with no equality or temporal-currentness inference.
        require('pc' not in row, 'legacy ambiguous pc field')
        kind = row.get('kind')
        if kind in INSTRUCTION_EVENTS | TB_EVENTS | {'handler-pointer-load'}:
            expected_callback = ('instruction-exec-pre' if kind in INSTRUCTION_EVENTS else
                                 'tb-exec-pre' if kind in TB_EVENTS else 'memory-read')
            require(row.get('callback') == expected_callback, 'callback provenance')
            site = hexnum(row, 'callback_pc')
            require(site and not site % 4, 'callback metadata alignment')
            if kind in INSTRUCTION_EVENTS | TB_EVENTS:
                hexnum(row, 'raw_nip')
            else:
                require('raw_nip' not in row, 'memory callback has no register-read provenance')
        elif kind == 'discontinuity':
            require(row.get('callback') == 'discontinuity' and 'callback_pc' not in row
                    and 'raw_nip' not in row, 'discontinuity provenance')
        else:
            require('callback_pc' not in row and 'raw_nip' not in row
                    and 'callback' not in row, 'non-boundary row has no PC provenance')
    summary = rows[-1]
    require(summary.get('kind') == 'summary' and summary.get('records') == len(rows),
            'missing/incorrect summary')
    require(summary.get('overflow') == 0 and summary.get('register_failures') == 0,
            'overflow/unavailable registers')
    require(type(summary.get('active_tbs')) is int and 0 <= summary['active_tbs'] <= 4096,
            'active TB cap')
    require(type(summary.get('code_rejects')) is int and summary['code_rejects'] >= 0,
            'invalid source rejection count')
    require(summary.get('guest_error') == 'external-unmeasured', 'guest-health overclaim')
    require(summary.get('status') in ('observed', 'unmeasured'), 'producer refused')
    kinds = [r.get('kind') for r in rows[:-1]]
    sequence = ['armed', 'stub-entry-pre', 'nonce-high-copied', 'prefix-pre-marker']
    if mode != 'benign':
        sequence += ['discontinuity', 'physical-vector-pre', 'handler-pointer-load',
                     'handler-entry-pre', 'handler-continued-tb', 'stub-resumed']
    else:
        sequence += ['post-nop-boundary']
    sequence += ['stub-result-pre-blr', 'stub-return']
    require(kinds == sequence[:len(kinds)] and len(kinds) <= len(sequence), 'event order/producer gap')
    require(kinds and kinds[0] == 'armed', 'missing armed producer')
    armed = rows[0]
    require((armed.get('vcpu'), armed.get('registers'), armed.get('record_cap'), armed.get('tb_budget'))
            == (0, 13, 128, 4096), 'observer admission')
    events = {row['kind']: row for row in rows[:-1]}
    initial = events.get('stub-entry-pre')
    initial_msr = stack = link = result = None
    if initial:
        require(hexnum(initial, 'entry') == entry and hexnum(initial, 'callback_pc') == entry and
                hexnum(initial, 'cause_pc') == pc and hexnum(initial, 'word') == int(word, 16),
                'entry receipt mismatch')
        initial_msr, stack, link = (hexnum(initial, k) for k in ('msr', 'sp', 'lr'))
        require(initial_msr & 0x4000 and stack and link and not stack % 4 and not link % 4,
                'incoming call/user boundary')
    for kind, offset in [('nonce-high-copied', 4), ('prefix-pre-marker', 8),
                         ('post-nop-boundary', 16), ('stub-resumed', 16),
                         ('stub-result-pre-blr', 20)]:
        if kind in events:
            require(hexnum(events[kind], 'callback_pc') == entry + offset, 'stub PC')
    if 'nonce-high-copied' in events:
        require(hexnum(events['nonce-high-copied'], 'r5') == int(hi, 16), 'high nonce copy')
    if 'prefix-pre-marker' in events:
        r = events['prefix-pre-marker']
        require(hexnum(r, 'r5') == int(hi, 16) and hexnum(r, 'r6') == int(lo, 16)
                and hexnum(r, 'cause_pc') == pc and hexnum(r, 'msr') == initial_msr,
                'prefix nonce/MSR')
    if 'discontinuity' in events:
        r = events['discontinuity']
        require(r.get('type') == 2 and hexnum(r, 'from', 16) == pc and
                hexnum(r, 'to', 16) == 0x700, 'actual exception transition')
    if 'physical-vector-pre' in events:
        r = events['physical-vector-pre']
        kdp, slot = hexnum(r, 'kdp'), hexnum(r, 'slot')
        require(hexnum(r, 'callback_pc') == 0x700 and not hexnum(r, 'msr') & 0xc031,
                'physical vector boundary')
        hexnum(r, 'word')
        cause = 0x80000 if mode == 'illegal' else 0x40000
        require(hexnum(r, 'srr0') == pc and hexnum(r, 'srr1') ==
                ((initial_msr & 0x0200ffff) | cause), 'SRR0/cause/MSR binding')
        require(hexnum(r, 'r5') == int(hi, 16) and hexnum(r, 'r6') == int(lo, 16)
                and hexnum(r, 'r7') == 0x6a17, 'vector nonce/marker')
        require(kdp and not kdp % 4 and kdp <= 0x10000000 - 0x380 and
                hexnum(r, 'sprg3') == kdp + 0x360 and slot == kdp + 0x37c,
                'active vector table regime')
    if 'handler-pointer-load' in events:
        r = events['handler-pointer-load']
        handler = hexnum(r, 'handler')
        require(0x700 <= hexnum(r, 'callback_pc') < 0x800 and hexnum(r, 'ea') == slot and
                hexnum(r, 'pa') == slot and r.get('width') == 4 and
                r.get('producer') == 'actual-memory-read', 'actual handler read supplier')
        require(0xf10000 <= handler < 0xf30000 and not handler % 4, 'handler family band')
    if 'handler-entry-pre' in events:
        r = events['handler-entry-pre']
        require(hexnum(r, 'callback_pc') == handler and not hexnum(r, 'msr') & 0xc031,
                'resolved handler entry')
        hexnum(r, 'word')
    if 'handler-continued-tb' in events:
        r = events['handler-continued-tb']
        require(hexnum(r, 'from') == handler and hexnum(r, 'callback_pc') != handler and
                r.get('boundary') == 'next-distinct-tb-no-discontinuity', 'handler continuation boundary')
    response = events.get('post-nop-boundary') or events.get('stub-resumed')
    if response:
        result = hexnum(response, 'r7')
        require(hexnum(response, 'sp') == stack, 'resumed stack')
        hexnum(response, 'msr')
        require(mode != 'benign' or result == 0x6a17, 'benign positive result')
    if 'stub-result-pre-blr' in events:
        r = events['stub-result-pre-blr']
        require(hexnum(r, 'r3') == result and hexnum(r, 'lr') == link, 'result/return link')
    complete = kinds == sequence
    if complete:
        r = events['stub-return']
        require(hexnum(r, 'callback_pc') == link and hexnum(r, 'sp') == stack and
                hexnum(r, 'r3') == result and r.get('boundary') == 'caller-tb-after-blr',
                'caller continuation')
        hexnum(r, 'msr')
    require((summary['status'] == 'observed') == complete, 'summary overclaim/inconsistency')
    require(summary.get('reason') == ('stub-return-observed' if complete else
            'not-reached' if kinds == ['armed'] else 'incomplete-sequence'), 'summary reason')
    if after is not None:
        match = AFTER.fullmatch(after)
        require(match and match.groups()[:3] == (nonce, mode, build), 'AFTER identity/grammar')
        require(complete and int(match[4], 16) == result, 'AFTER lacks matching continuation')
    return {'status': 'observed' if complete else 'unmeasured', 'mode': mode,
            'last_boundary': kinds[-1], 'handler_continued': 'handler-continued-tb' in events,
            'stub_returned': complete, 'after_bound': after is not None,
            'guest_health': 'unmeasured', 'cross_emulator_match': 'unmeasured'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('log', 'before', 'nonce', 'mode', 'run', 'build'):
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--after')
    args = parser.parse_args()
    try:
        # read_bytes preserves the receipt's mandatory CR; text newline conversion does not.
        result = check(pathlib.Path(args.log).read_text(),
                       pathlib.Path(args.before).read_bytes().decode('ascii'),
                       nonce=args.nonce, mode=args.mode, run=args.run, build=args.build,
                       after=pathlib.Path(args.after).read_bytes().decode('ascii') if args.after else None)
    except (OSError, UnicodeError, ValueError) as exc:
        print(json.dumps({'status': 'refused', 'reason': str(exc)}))
        return 2
    print(json.dumps(result, sort_keys=True))
    return 0 if result['status'] == 'observed' else 1


if __name__ == '__main__':
    raise SystemExit(main())
