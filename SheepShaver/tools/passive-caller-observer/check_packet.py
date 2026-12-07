#!/usr/bin/env python3
"""Strict passive writer structure checker; never certifies ownership/serving."""
import argparse
import json
import re

SCHEMA = 'ns-passive-caller-v1'

def check(rows, nonce, writer_pc, require_caller=False):
    def need(condition, reason):
        if not condition:
            raise ValueError(reason)
    need(re.fullmatch(r'[A-Za-z0-9_-]{16,64}', nonce) is not None, 'invalid intended nonce')
    need(bool(rows), 'empty packet')
    need(all(r.get('schema') == SCHEMA and r.get('nonce') == nonce for r in rows), 'schema/nonce mismatch; v1 register packet insufficient')
    need(rows[0].get('kind') == 'coverage' and rows[-1].get('kind') == 'end', 'missing boundaries')
    need(rows[0].get('caller_ready') is False and rows[-1].get('caller_ready') is False, 'unsupported caller-ready claim')
    need(rows[0].get('writer_pc') == writer_pc, 'wrong registered writer window')
    need(rows[-1].get('io_failed') is False, 'sink failure')
    need(rows[-1].get('dropped') == 0, 'dropped events')
    need(rows[-1].get('reason') == 'bounded-window', 'recorder refusal')
    events = rows[1:-1]
    need(rows[-1].get('events') == len(events), 'event count mismatch')
    identity = None
    writer = None
    completed = 0
    for index, row in enumerate(events, 1):
        need(row.get('ordinal') == index and row.get('available') is True, 'sequence/state unavailable')
        ident = tuple(row.get(k) for k in ('cpu', 'thread', 'scope', 'depth'))
        need(all(v is not None for v in ident) and row['scope'] > 0 and row['depth'] > 0, 'missing CPU scope')
        if identity is None:
            identity = ident
        need(ident == identity, 'foreign CPU/thread/scope/depth')
        need(len(row.get('gpr', [])) == 32 and len(row.get('sr', [])) == 16 and len(row.get('bat', [])) == 16, 'incomplete initialized registers')
        op = row['opcode']
        kind = row['kind']
        if kind == 'BRANCH':
            need(writer is None, 'branch inside writer transaction')
            need(row.get('lane') in ('architectural-helper', 'native-a64'), 'unknown execution lane')
            expected = 'compiled-word' if row['lane'] == 'native-a64' else 'already-fetched-helper-word'
            need(row.get('opcode_provenance') == expected, 'opcode provenance mismatch')
            major, xo, bo, bi = op >> 26, (op >> 1) & 1023, (op >> 21) & 31, (op >> 16) & 31
            need(major in (16, 18) or (major == 19 and xo in (16, 528)), 'wrong branch opcode')
            need(not (major == 19 and xo == 528 and not bo & 4), 'unsupported bcctr form')
            taken = major == 18 or ((bo & 4 or ((row['ctr'] == 0) == bool(bo & 2))) and (bo & 16 or (bool(row['cr'] & (1 << (31-bi))) == bool(bo & 8))))
            need(row['taken'] is bool(taken), 'wrong branch decision')
            if major in (16, 18):
                bits = 26 if major == 18 else 16
                disp = op & ((1 << bits)-4)
                if disp & (1 << (bits-1)):
                    disp -= 1 << bits
                target = ((0 if op & 2 else row['site']) + disp) & 0xffffffff
            else:
                target = (row['lr_before'] if xo == 16 else row['ctr']) & ~3
            if not taken:
                target = (row['site'] + 4) & 0xffffffff
            need(row.get('execution_pc_valid') in (True, False), 'missing PC availability')
            need(row['lane'] == 'native-a64' or row['execution_pc_valid'] is True, 'helper PC unavailable')
            need(row['target'] == target and (not row['execution_pc_valid'] or row['pc'] == target), 'wrong executed target')
            need(row['lr'] == ((row['site'] + 4) & 0xffffffff if op & 1 else row['lr_before']), 'LR clobber')
            continue
        need(op >> 26 == 31 and (op >> 1) & 1023 == 467 and not op & 1 and (((op >> 16) & 31) | ((op >> 6) & 992)) == 25, 'wrong writer opcode')
        need(row['pc'] == writer_pc and row['site'] == writer_pc, 'wrong writer PC')
        need(row['source'] == row['gpr'][(op >> 21) & 31], 'source GPR mismatch')
        if kind == 'PRE_ASSIGN':
            need(writer is None, 'nested writer')
            writer = [row]
        else:
            need(writer is not None, 'missing pre assignment')
            need(kind == ('POST_ASSIGN' if len(writer) == 1 else 'POST_NOTIFY'), 'wrong phase order')
            pre = writer[0]
            need(all(row[k] == pre[k] for k in ('opcode', 'pc', 'site', 'source', 'gpr', 'lr', 'ctr', 'cr', 'sp', 'msr', 'sr', 'bat')), 'writer state changed')
            need(row['sdr1'] == row['source'], 'assignment mismatch')
            writer.append(row)
            if kind == 'POST_NOTIFY':
                need(row.get('notified') is True and row.get('pml_available') is True and row.get('pml_equal') is True, 'notification/PML unavailable or mismatch')
                completed += 1
                writer = None
    need(writer is None and completed > 0, 'incomplete/missing writer')
    need(not require_caller, 'caller sufficiency REFUSED: code backing and complete native edge window unmeasured')
    return {'verdict': 'HOST_STRUCTURE_ONLY', 'writers': completed, 'caller_ready': False, 'ownership': 'UNMEASURED', 'runtime': 'UNMEASURED'}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('packet')
    parser.add_argument('--nonce', required=True)
    parser.add_argument('--writer-pc', type=lambda s: int(s, 0), required=True)
    parser.add_argument('--require-caller', action='store_true')
    args = parser.parse_args()
    try:
        with open(args.packet) as stream:
            result = check([json.loads(line.removeprefix('[NATIVE-TRANSITION] ')) for line in stream if line.strip()], args.nonce, args.writer_pc, args.require_caller)
    except (ValueError, KeyError, TypeError, OSError) as exc:
        print(json.dumps({'verdict': 'REFUSED', 'reason': str(exc)}))
        return 2
    print(json.dumps(result))
    return 0

if __name__ == '__main__':
    raise SystemExit(main())
