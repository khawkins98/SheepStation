#!/usr/bin/env python3
"""Actual production compile-only fixture supervisor; never executes guest stores.

Requires an explicitly pinned worker binary and source manifest. Compiler/body
coverage is taken from owned BOUNDv1 receipts, not extracted-loop simulations.
The static interception must separately be reviewed in the pinned source.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import signal
import subprocess
import time

FIELDS={'stage','route','shape','case','base','actual_size','logical_end','prefix','initial_wp','code_start','source_pc',
        'wp','reserve','n','bytes','end_pc','status','finalize','canary',
        'flush_before','flush_after','native_calls','epilogue_valid','epilogue_pc',
        'logging','routing','limit','primary_regions','prehistory_regions',
        'byte_limit','iteration_bound','compiled_opcode','probe_calls','last_probe_pc','byte_stopped'}
IDENTITY={'identity_first','identity_second','identity_first_bytes','identity_second_bytes',
          'identity_first_n','identity_second_n','identity_equal'}
TEXT={'stage','route','shape','case'}
OPCODES={'scalar':0x90900000,'vector':0x7c4119ce,'arithmetic':0x38c60001,
         'lmw':0xb8007ffc,'stmw':0xbc107ffc,'lswi31':0x7c10fcaa,'stswi31':0x7c10fdaa,
         'lswi32':0x7c1004aa,'stswi32':0x7c1005aa,
         'lvx':0x7c4118ce,'lvxl':0x7c411ace,'stvxl':0x7c411bce}
DENSE=tuple(name for name in OPCODES if name not in ('scalar','vector','arithmetic'))

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def parse(raw):
    rows=[line for line in raw.splitlines() if 'BOUNDv1' in line]
    if len(rows)!=1: raise ValueError('exactly one raw BOUNDv1 marker required')
    tokens=rows[0].split()
    if not tokens or tokens[0]!='BOUNDv1': raise ValueError('malformed marker')
    values={}
    for token in tokens[1:]:
        if token.count('=')!=1: raise ValueError('malformed field')
        key,value=token.split('=')
        if not key or key in values or not value: raise ValueError('duplicate/empty field')
        values[key]=value
    wanted=FIELDS|IDENTITY if values.get('case')=='identity' else FIELDS
    if set(values)!=wanted: raise ValueError('field set drift')
    for key in wanted-TEXT:
        if not re.fullmatch(r'(0x[0-9a-fA-F]+|[0-9]+)',values[key]):
            raise ValueError('invalid integer '+key)
        values[key]=int(values[key],16 if values[key].startswith('0x') else 10)
    return values

def check(row,route,shape,case,gate,terminal,config='primary'):
    errors=[]
    def need(condition,what):
        if not condition: errors.append(what)
    need(terminal==0,'child terminal')
    need(row['stage']=='compile-only','compile-only route receipt')
    need((row['route'],row['shape'],row['case'])==(route,shape,case),'case identity')
    if route=='canonical': need(row['source_pc']==0x10012120,'owned canonical source PC')
    need(row['native_calls']==0,'forbidden native call')
    need(row['canary']==1,'canary')
    base,size,end,wp=row['base'],row['actual_size'],row['logical_end'],row['wp']
    need(size>0 and base<=end and end+256<=base+size,'actual allocation plus owned canary bounds')
    need(all(value%4==0 for value in (base,end,wp,row['initial_wp'],row['code_start'])),'word alignment')
    need(base<=wp<=end,'final write pointer containment')
    need(0<=row['prefix']<=size,'thunk prefix')
    # All original matrix cases enable the existing primary TraceDB logger.
    # The first failure against256KiB is immutable; revised policy accounts
    # for baseline logging before adding the optional routing bank allowance.
    reserve=(512+64*int(config!='off')+128*int(gate=='1'))*1024
    limit=512 if config=='off' else 16
    need(row['logging']==int(config!='off'),'actual logger arm state')
    need(row['routing']==int(gate=='1'),'actual routing arm state')
    need(row['limit']==limit,'actual resolved instruction limit')
    need(row['primary_regions']==(0 if config in ('off','prehistory') else 4 if config=='maxboth' else 2),'actual primary region count')
    need(row['prehistory_regions']==(8 if config in ('prehistory','maxboth','routinghistory') else 0),'actual prehistory region count')
    need(row['reserve']==reserve,'resolved reserve')
    need(row['iteration_bound']==106364,'certified iteration bound')
    need(row['byte_limit']==(2048 if case=='byte' else reserve-106364-256),'resolved byte limit')
    need(row['compiled_opcode']==OPCODES[shape],'declared exact source word')
    if route=='legacy':
        need(row['probe_calls']==row['last_probe_pc']==row['byte_stopped']==0,'canonical-only probe fields')
    else:
        need(row['probe_calls']==max(1,row['n']),'actual probe count, no successor lookahead')
        need(row['last_probe_pc']==row['source_pc']+4*(max(1,row['n'])-1),'last actual probe PC')
        need(row['byte_stopped']==int(case=='byte'),'actual canonical byte stop')
    need(row['flush_after']>=row['flush_before'],'flush monotonicity')
    if case=='short':
        need(end-base==row['prefix']+reserve-4,'post-prefix insufficient fixture')
        need(row['flush_after']>row['flush_before'],'insufficient capacity rechecked after actual flush')
        need(row['n']==0 and row['bytes']==0,'refusal emitted source/body')
        need(row['status']==0 if route=='legacy' else row['status'] not in (1,2),'refusal status')
        if route=='canonical': need(row['finalize']==0xffffffff,'refusal finalized')
    else:
        need(row['status']==1 if route=='legacy' else row['status'] in (1,2),'compile status')
        if route=='canonical': need(row['finalize']==1,'canonical finalize Ready')
        need(0<row['n']<=limit,'instruction bound')
        if route=='legacy' and shape not in DENSE: need(row['n']==limit,'legacy original coverage')
        if shape=='arithmetic' and case!='byte': need(row['n']==limit,'canonical limit coverage')
        if case=='byte' or (config=='off' and shape in ('lmw','stmw')):
            need(row['n']<limit and row['bytes']>=row['byte_limit'],'actual byte-triggered prefix')
        if route=='legacy' and shape in DENSE and row['n']<limit:
            need(row['bytes']>=row['byte_limit'],'dense prefix has reached byte threshold')
        need(base<=row['code_start']<=wp<=end,'body pointer range')
        need(row['bytes']==wp-row['code_start'] and row['bytes']>0,'body accounting')
        need(row['bytes']<=reserve,'whole block reserve')
        if case=='near': need(row['flush_after']>row['flush_before'],'near tail flush')
        need(row['end_pc']==row['source_pc']+4*row['n'],'continuation PC')
        need(row['epilogue_valid']==1 and row['epilogue_pc']==row['end_pc'],'emitted PC-store decoder')
    need(base<=row['initial_wp']<=end,'initial wp containment')
    if case=='exact': need(end-row['initial_wp']==reserve,'exact tail placement')
    if case=='near': need(end-row['initial_wp']==4,'near tail placement')
    if case in ('fresh','byte','continuation'): need(row['initial_wp']==base+row['prefix'],'fresh prefix placement')
    if case=='identity':
        need(row['identity_first']==row['identity_second']==row['code_start'],'same actual code address')
        need(row['identity_first_bytes']==row['identity_second_bytes']==row['bytes'],'same actual body size')
        need(row['identity_first_n']==row['identity_second_n']==row['n'],'same actual source count')
        need(row['identity_equal']==1,'actual memcmp equality')
        need(row['flush_after']>row['flush_before'],'identity actual flush')
    return errors

def check_continuation(raw,first,case):
    lines=[line for line in raw.splitlines() if 'BOUND-CONT' in line]
    if case!='continuation':
        return [] if not lines else ['unexpected continuation evidence']
    def row(line,marker,fields):
        tokens=line.split()
        if not tokens or tokens[0]!=marker: raise ValueError('malformed continuation marker')
        values={}
        for token in tokens[1:]:
            if token.count('=')!=1: raise ValueError('malformed continuation field')
            key,value=token.split('=')
            if key in values or not re.fullmatch(r'(0x[0-9a-fA-F]+|[0-9]+)',value):
                raise ValueError('duplicate/invalid continuation field')
            values[key]=int(value,16 if value.startswith('0x') else 10)
        if set(values)!=set(fields.split()): raise ValueError('continuation field drift')
        return values
    total=first['n'];cursor=first['end_pc'];blocks=1
    if not lines: return ['missing continuation rows']
    for line in lines[:-1]:
        part=row(line,'BOUND-CONTv1','block source_pc end_pc n bytes epilogue_valid epilogue_pc canary valid')
        if not (part['block']==blocks and part['source_pc']==cursor and
                0<part['n']<=512-total and part['end_pc']==cursor+4*part['n'] and
                part['epilogue_valid']==part['canary']==part['valid']==1 and
                part['epilogue_pc']==part['end_pc'] and 0<part['bytes']<=first['reserve']):
            return ['invalid sequential compiled prefix']
        total+=part['n'];cursor=part['end_pc'];blocks+=1
    final=row(lines[-1],'BOUND-CONT-ENDv1','blocks total end_pc valid native_calls')
    if not (blocks>1 and final['blocks']==blocks and final['total']==total==512 and
            final['end_pc']==cursor==first['source_pc']+2048 and final['valid']==1 and final['native_calls']==0):
        return ['incomplete/contradictory continuation summary']
    return []

def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--binary',type=Path,required=True)
    parser.add_argument('--binary-sha256',required=True)
    parser.add_argument('--source-manifest',type=Path,required=True,
                        help='JSON object of absolute source paths to SHA256')
    parser.add_argument('--output',type=Path,required=True,help='new private directory only')
    parser.add_argument('--timeout',type=int,default=30)
    args=parser.parse_args()
    binary=args.binary.resolve(); args.output=args.output.resolve()
    expected=json.loads(args.source_manifest.read_text())
    if args.timeout<=0: raise SystemExit('timeout must be positive')
    if digest(binary)!=args.binary_sha256: raise SystemExit('binary drift before launch')
    if not expected or any(not Path(p).is_absolute() or digest(Path(p))!=h for p,h in expected.items()):
        raise SystemExit('missing/drifted source manifest')
    args.output.mkdir(mode=0o700,parents=False,exist_ok=False)
    controls=[]
    # Fixed finite set; each case gets a fresh process to avoid gate/cache carryover.
    cases=[(gate,route,shape,case,None,'primary') for gate in ('unset','0','1')
           for route in ('legacy','canonical') for shape in ('scalar','vector')
           for case in ('exact','short','near','fresh')]
    cases += [(gate,'canonical','arithmetic','fresh',None,'primary') for gate in ('unset','0','1')]
    cases += [('1','legacy','scalar','fresh',selector,'primary') for selector in
              ('bogus:scalar:fresh','legacy:bogus:fresh','legacy:scalar:bogus','legacy:scalar:fresh:extra')]
    cases += [(gate,'legacy','vector',case,None,config)
              for config,gate in (('prehistory','unset'),('maxboth','unset'),('routinghistory','1'))
              for case in ('fresh','short')]
    cases += [('unset','legacy',shape,'fresh',None,'off') for shape in ('scalar','vector')]
    cases += [('unset','canonical','arithmetic','fresh',None,'off')]
    cases += [('unset','legacy',shape,'identity',None,config)
              for config in ('off','primary') for shape in ('scalar','vector')]
    # Original68 remain in their original order; new approved controls follow.
    cases += [('unset','legacy',shape,case,None,'off') for shape in DENSE
              for case in ('fresh','short','near','exact')]
    cases += [(gate,'legacy',shape,'fresh',None,config)
              for config,gate in (('maxboth','unset'),('routinghistory','1')) for shape in DENSE]
    cases += [('unset','legacy',shape,'continuation',None,'off') for shape in ('lmw','stmw')]
    cases += [('unset','canonical','arithmetic','byte',None,'off')]
    assert len(cases)==125
    for index,(gate,route,shape,case,rejected_selector,config) in enumerate(cases):
            owned=args.output/f'{index:02d}-{gate}-{route}-{shape}-{case}-{config}'; owned.mkdir()
            (owned/'tmp').mkdir()
            prefs=owned/'prefs'
            prefs.write_text('nogui true\nnosound true\nnocdrom true\nnoclipconversion true\nramsize 16777216\n')
            # The reviewed early NS_TEST_HEX branch returns before PrefsInit,
            # media/PRAM/startup threads. --prefs names explicit fixture custody
            # but is not a claim that early mode initializes preferences.
            # Never redirect HOME or borrow the user's preference environment.
            env={'TMPDIR':str(owned/'tmp'),
                 'PATH':'/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin','LANG':'C',
                 'NS_USE_JIT':'1','NS_TEST_JIT':'1',
                 'NS_TEST_HEX':'38a50001 18000001' if route=='canonical' else '60000000',
                 'NS_TEST_ROUTING_BOUND':rejected_selector or f'{route}:{shape}:{case}',
                 'NS_M18_TRACEDB_JIT':str(owned/'native.trace'),
                 'NS_M18_TRACEDB_REGIONS':'f20:10,68fecf20:10','NS_M18_TRACEDB_JIT_CAP':'1000'}
            if gate!='unset':env['NS_M18_TRACEDB_ROUTING']=gate
            if config in ('off','prehistory'):
                del env['NS_M18_TRACEDB_JIT'];del env['NS_M18_TRACEDB_REGIONS'];del env['NS_M18_TRACEDB_JIT_CAP']
            if config in ('prehistory','maxboth','routinghistory'):
                env.update({'NS_M18_TRACEDB_JIT_PREHISTORY':str(owned/'prehistory.trace'),
                            'NS_M18_TRACEDB_JIT_PREHISTORY_CAP':'1000',
                            'NS_M18_TRACEDB_JIT_PREHISTORY_REGIONS':
                                'f20:10,68fecf20:10,11110f20:10,22220f20:10,33330f20:10,44440f20:10,55550f20:10,66660f20:10'})
            if config=='maxboth':env['NS_M18_TRACEDB_REGIONS']+=',11110f20:10,22220f20:10'
            if route=='canonical':
                env.update({'NS_TEST_INSTRUCTION_MMU':'translated-success',
                            'NS_TEST_INSTRUCTION_MMU_OUT':str(owned/'instruction.json'),
                            'NS_GUEST_INSTRUCTION_MMU':'1','NS_GUEST_INSTRUCTION_A64':'1'})
            command=[str(binary),'--prefs',str(prefs)]
            record={'command':command,'env':env,'config':config,'start_ns':time.time_ns(),'signals':[]}
            with (owned/'stdout.log').open('wb') as out,(owned/'stderr.log').open('wb') as err:
                child=subprocess.Popen(command,env=env,stdout=out,stderr=err)
                record['pid']=child.pid
                print('child',child.pid,gate,route,shape,case,flush=True)
                try: terminal=child.wait(timeout=args.timeout)
                except subprocess.TimeoutExpired:
                    record['timeout']=True
                    child.send_signal(signal.SIGKILL);record['signals'].append('SIGKILL')
                    terminal=child.wait(timeout=10)
            record['terminal']=terminal;record['end_ns']=time.time_ns()
            raw=(owned/'stderr.log').read_text(errors='replace')+'\n'+(owned/'stdout.log').read_text(errors='replace')
            try:
                if rejected_selector:
                    markers=[line for line in raw.splitlines() if 'BOUNDv1' in line]
                    record['errors']=[] if terminal==4 and markers==['BOUNDv1 REJECT native_calls=0'] else ['malformed selector not explicitly rejected']
                else:
                    row=parse(raw);record['receipt']=row
                    record['errors']=check(row,route,shape,case,gate,terminal,config)
                    record['errors']+=check_continuation(raw,row,case)
            except ValueError as exc:record['errors']=[str(exc)]
            if record.get('timeout'):record['errors'].append('supervisor timeout')
            record['binary_after']=digest(binary)
            if record['binary_after']!=args.binary_sha256:record['errors'].append('binary drift')
            if any(digest(Path(p))!=h for p,h in expected.items()):record['errors'].append('source drift')
            record['stdout_sha256']=digest(owned/'stdout.log');record['stderr_sha256']=digest(owned/'stderr.log')
            (owned/'result.json').write_text(json.dumps(record,indent=2)+'\n');controls.append(record)
            (args.output/'results.json').write_text(json.dumps(controls,indent=2)+'\n')
            if record['errors']: raise SystemExit('FAIL '+str(owned)+': '+repr(record['errors']))
    print('PASS 125 finite compiler/configuration/identity/rejection/byte-prefix controls; no guest/native execution',flush=True)
    print('No ASLR byte identity inferred; epilogue evidence is decoded immediate PC-store, not native execution',flush=True)

if __name__=='__main__':main()
