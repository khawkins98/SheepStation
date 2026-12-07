# SPDX-License-Identifier: MIT
"""Check synthetic callback-order data; process and output custody are external."""
import json
import re
PREFIX = '[WP4-CALLBACK-ORDER] '
FIRST = 'fff00180'
SECOND = 'fff001c0'

def expected(layout):
    head = [('tb-sentinel', FIRST,0), ('set', FIRST,0), ('tb-conditional', FIRST,0),
            ('negative-witness', FIRST,0), ('sentinel', FIRST,0),
            ('conditional', FIRST,0), ('clear', FIRST,0), ('sentinel', FIRST,0),
            ('sentinel', 'fff00184',0), ('set', 'fff00188',0),
            ('conditional', 'fff00188',0), ('sentinel', 'fff00188',0)]
    if layout == 'split': head += [('tb-sentinel', 'fff0018c',0), ('tb-conditional', 'fff0018c',0)]
    return head + [('conditional','fff0018c',0), ('clear','fff0018c',0), ('sentinel','fff0018c',0),
                   ('tb-sentinel',SECOND,0), ('visit-set',SECOND,1), ('negative-witness',SECOND,0),
                   ('clear',SECOND,0), ('sentinel',SECOND,0),
                   ('tb-sentinel',SECOND,0), ('visit-cleared',SECOND,2), ('clear',SECOND,0), ('sentinel',SECOND,0)]

def blocks(layout):
    first = [(FIRST, 0x3be00000), ('fff00184', 0x60000000),
             ('fff00188', 0x48000004 if layout=='split' else 0x60000000),
             ('fff0018c', 0x60000000), ('fff00190', 0x48000030)]
    second = [(SECOND,0x60000000),('fff001c4',0x3bff0001),('fff001c8',0x2c1f0002),('fff001cc',0x4180fff4)]
    if layout == 'split': return {FIRST:first[:3], 'fff0018c':first[3:], SECOND:second}
    return {FIRST:first, SECOND:second}

def check(text, run, layout):
    if not re.fullmatch(r'[0-9a-f]{32}', run) or layout not in ('split','combined'): raise ValueError('identity')
    if len(text.encode()) > 65536: raise ValueError('output cap')
    def unique(pairs):
        result = {}
        for k,v in pairs:
            if k in result: raise ValueError('duplicate key')
            result[k]=v
        return result
    rows=[]
    for line in text.splitlines():
        if line.startswith(PREFIX): rows.append(json.loads(line[len(PREFIX):],object_pairs_hook=unique))
        elif '[WP4-CALLBACK-ORDER]' in line: raise ValueError('malformed prefix')
    if not rows or len(rows)>128: raise ValueError('row count')
    for i,r in enumerate(rows,1):
        if not isinstance(r,dict) or set(r)!={'run','seq','kind','pc','value'} or r['run']!=run or type(r['seq']) is not int or r['seq']!=i or type(r['value']) is not int:
            raise ValueError('row identity')
    if (rows[-1]['kind'],rows[-1]['pc'],rows[-1]['value']) != ('end','00000000',0): raise ValueError('missing completion')
    expected_blocks=blocks(layout); seen={}; execution=[]; index=0
    while index<len(rows)-1:
        row=rows[index]; index+=1
        if row['kind']=='translation':
            pc=row['pc']; target=expected_blocks.get(pc)
            if target is None or pc in seen or row['value']!=len(target): raise ValueError('translation shape')
            observed=[]
            for _ in target:
                if index>=len(rows)-1: raise ValueError('truncated translation')
                word=rows[index]; index+=1
                if word['kind']!='word': raise ValueError('translation word missing')
                observed.append((word['pc'],word['value']))
            if observed!=target: raise ValueError('translation instruction mismatch')
            seen[pc]=True
        else:
            if row['kind']=='word': raise ValueError('unexpected callback')
            if row['kind']=='tb-sentinel' and row['pc'] not in seen: raise ValueError('untranslated TB')
            execution.append((row['kind'],row['pc'],row['value']))
    if set(seen)!=set(expected_blocks) or execution!=expected(layout): raise ValueError('callback order')
    return {'structural_callback_order':'observed','scope':'synthetic-fixture-only',
            'same_run_custody':'external-unmeasured','map_backing':'unmeasured','macos_handler':'unmeasured'}

if __name__=='__main__':
    import argparse
    from pathlib import Path
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('output',type=Path)
    p.add_argument('--run',required=True);p.add_argument('--layout',required=True,choices=('split','combined'))
    a=p.parse_args()
    try: print(json.dumps(check(a.output.read_text(),a.run,a.layout),sort_keys=True))
    except (OSError,UnicodeError,ValueError,KeyError,TypeError) as e:
        print(json.dumps({'status':'refused','reason':str(e)}));raise SystemExit(2)
