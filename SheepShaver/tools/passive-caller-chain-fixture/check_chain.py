#!/usr/bin/env python3
"""Independent structural reducer for synthetic host evidence, never runtime authority."""
import argparse
import json
from pathlib import Path
import re
import sys

OUTER, INTERNAL, WRITER = 0xf10000, 0xf104a8, 0xf10604
BINDINGS = ('nonce', 'run', 'cell', 'source_sha256', 'binary_sha256')
KINDS = {'EDGE', 'ARRIVAL', 'CONTINUE', 'PRE', 'POST_ASSIGN', 'POST_NOTIFY', 'GAP', 'LOSS'}


def need(ok, why):
    if not ok:
        raise ValueError(why)


def keys(obj, fields):
    need(type(obj) is dict and set(obj) == set(fields.split()), 'FATAL_HARNESS_IDENTITY malformed fields')


def number(value, bits=64, nonzero=False):
    need(type(value) is int and int(nonzero) <= value < 1 << bits, 'FATAL_HARNESS_IDENTITY malformed integer')


def owner(obj):
    keys(obj, 'cpu thread scope depth')
    for k in obj:
        number(obj[k], 32 if k == 'depth' else 64, True)
    need(obj['depth'] <= 64, 'FATAL_HARNESS_IDENTITY malformed depth')


def selected(e):
    if not e['taken'] or e['pc'] & 3 or e['target'] & 3:
        return False
    op, pc, target = e['opcode'], e['pc'], e['target']
    primary = op >> 26
    if primary in (16, 18):
        width = 26 if primary == 18 else 16
        disp = op & ((1 << width) - 4)
        if disp & (1 << (width - 1)):
            disp -= 1 << width
        return target == ((disp if op & 2 else pc + disp) & 0xffffffff)
    return primary == 19 and ((op >> 1) & 1023) in (16, 528) and not op & 0xe000 and (((op >> 1) & 1023) != 528 or bool((op >> 21) & 4))


def check(packet, expected):
    keys(packet, 'schema provenance nonce run cell source_sha256 binary_sha256 owner invocation codes events loss normal_drain modeled_boundaries caller_ready writer_helper')
    keys(expected, 'nonce run cell source_sha256 binary_sha256')
    for key in BINDINGS:
        pattern = r'[0-9a-f]{32}' if key == 'nonce' else r'[0-9a-f]{64}' if key.endswith('sha256') else r'[A-Za-z0-9_.:-]{1,80}'
        need(type(packet[key]) is str and re.fullmatch(pattern, packet[key]) and packet[key] == expected[key], 'FATAL_HARNESS_IDENTITY ' + key)
    need(packet['schema'] == 'ns-host-chain-v1' and packet['provenance'] == 'synthetic-host-modeled-boundaries', 'FATAL_HARNESS_IDENTITY schema/provenance')
    need(packet['caller_ready'] is False, 'FATAL_HARNESS_IDENTITY runtime readiness claim')
    need(packet['writer_helper'] == 'synthetic-extracted-sdr1-prefix-7d9903a6', 'FATAL_HARNESS_IDENTITY writer helper provenance')
    owner(packet['owner'])
    number(packet['invocation'], nonzero=True)
    number(packet['loss'])
    need(type(packet['normal_drain']) is bool and type(packet['modeled_boundaries']) is bool, 'FATAL_HARNESS_IDENTITY coverage type')
    need(type(packet['codes']) is list and type(packet['events']) is list, 'FATAL_HARNESS_IDENTITY arrays')
    # Validate all rows before reduction; an early poison event cannot hide a
    # trailing forged identity or malformed row behind a favorable null result.
    for c in packet['codes']:
        keys(c, 'instance decode begin end')
        for k in c:
            number(c[k], 32 if k in ('begin', 'end') else 64, k in ('instance', 'decode'))
    for e in packet['events']:
        keys(e, 'kind owner invocation instance decode epoch pc opcode target taken')
        owner(e['owner'])
        need(type(e['kind']) is str and e['kind'] in KINDS and type(e['taken']) is bool, 'FATAL_HARNESS_IDENTITY event kind/taken')
        for k in ('invocation', 'instance', 'decode', 'epoch', 'pc', 'opcode', 'target'):
            number(e[k], 32 if k in ('pc', 'opcode', 'target') else 64)

    def result(verdict):
        return {'verdict': verdict, 'caller_ready': False, 'host_chain_only': verdict == 'HOST_CHAIN_ONLY'}

    codes = packet['codes']
    if not 1 <= len(codes) <= 8:
        return result('REFUSED_CODE_INSTANCE')
    for i, c in enumerate(codes):
        if not c['instance'] or not c['decode'] or c['begin'] >= c['end'] or c['begin'] & 3 or c['end'] & 3:
            return result('REFUSED_CODE_INSTANCE')
        if any(c['instance'] == p['instance'] or c['decode'] == p['decode'] or c['begin'] < p['end'] and p['begin'] < c['end'] for p in codes[:i]):
            return result('REFUSED_CODE_INSTANCE')
    if packet['loss'] or len(packet['events']) > 64:
        return result('REFUSED_LOSS')
    pending, current, position, edge, phase, writer_op = None, None, 0, 0, 0, None
    for e in packet['events']:
        if e['owner'] != packet['owner'] or e['invocation'] != packet['invocation']:
            return result('REFUSED_IDENTITY')
        kind = e['kind']
        if kind == 'LOSS':
            return result('REFUSED_LOSS')
        if kind == 'GAP' or e['epoch']:
            return result('REFUSED_TRANSFER_GAP')
        if phase == 3:
            return result('REFUSED_ARRIVAL')
        c = next((c for c in codes if (c['instance'], c['decode']) == (e['instance'], e['decode']) and c['begin'] <= e['pc'] < c['end']), None)
        if c is None:
            return result('REFUSED_CODE_INSTANCE')
        if kind == 'ARRIVAL':
            if pending is None or e['pc'] != pending or e['pc'] != c['begin']:
                return result('REFUSED_ARRIVAL')
            pending, current, position = None, c['instance'], e['pc']
            continue
        if pending is not None:
            return result('REFUSED_ARRIVAL')
        if current is not None and (current != c['instance'] or e['pc'] < position):
            return result('REFUSED_CODE_INSTANCE')
        if kind == 'EDGE':
            if phase or edge >= 3 or e['target'] != (OUTER, INTERNAL, WRITER)[edge] or e['pc'] != (0xf0ff00, 0xf10018, INTERNAL)[edge] or not selected(e):
                return result('REFUSED_EDGE')
            pending, edge = e['target'], edge + 1
        elif kind == 'CONTINUE':
            if current is None or phase or e['pc'] != c['end'] - 4 or e['target'] != c['end'] or e['target'] in (OUTER, INTERNAL, WRITER):
                return result('REFUSED_ARRIVAL')
            if not any(c['begin'] == e['target'] for c in codes):
                return result('REFUSED_CODE_INSTANCE')
            pending = e['target']
        else:
            if edge != 3 or current is None or e['pc'] != WRITER or kind != ('PRE', 'POST_ASSIGN', 'POST_NOTIFY')[phase]:
                return result('REFUSED_ARRIVAL')
            if not phase:
                if e['opcode'] != 0x7d9903a6:
                    return result('REFUSED_COVERAGE')
                writer_op = e['opcode']
            elif e['opcode'] != writer_op:
                return result('REFUSED_CODE_INSTANCE')
            phase += 1
    if not packet['normal_drain'] or not packet['modeled_boundaries']:
        return result('REFUSED_COVERAGE')
    return result('HOST_CHAIN_ONLY' if phase == 3 and pending is None else 'REFUSED_COVERAGE')


def unique_pairs(pairs):
    result = {}
    for key, value in pairs:
        need(key not in result, 'FATAL_HARNESS_IDENTITY duplicate JSON key')
        result[key] = value
    return result


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('packet', type=Path)
    for key in BINDINGS:
        p.add_argument('--' + key.replace('_', '-'), required=True)
    p.add_argument('--require-caller', action='store_true')
    a = p.parse_args()
    try:
        need(a.packet.stat().st_size <= 262144, 'FATAL_HARNESS_IDENTITY oversized packet')
        packet = json.loads(a.packet.read_text(), object_pairs_hook=unique_pairs)
        answer = check(packet, {k: getattr(a, k) for k in BINDINGS})
        if a.require_caller:
            answer = {'verdict': 'REFUSED_RUNTIME_CALLER', 'caller_ready': False, 'host_chain_only': False}
        print(json.dumps(answer, sort_keys=True))
        return 0 if answer['host_chain_only'] else 3
    except (ValueError, OSError, TypeError, RecursionError) as error:
        print(json.dumps({'verdict': str(error), 'caller_ready': False, 'host_chain_only': False}, sort_keys=True))
        return 4


if __name__ == '__main__':
    sys.exit(main())
