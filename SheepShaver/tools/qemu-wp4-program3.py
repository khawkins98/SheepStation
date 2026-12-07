#!/usr/bin/env python3
"""Schema-3 bounded vector-supplier checker; not a guest-health oracle."""
import argparse,importlib.util,json,pathlib,re
HERE=pathlib.Path(__file__).resolve().parent
spec=importlib.util.spec_from_file_location('frozen_wp4_schema2',HERE/'qemu-wp4-program.py')
old=importlib.util.module_from_spec(spec);spec.loader.exec_module(old)
PREFIX='[WP4-PROGRAM-ORACLE3] '
class Refused(ValueError): pass
def need(c,m):
 if not c:raise Refused(m)
def hx(r,k,n=8):
 v=r.get(k);need(isinstance(v,str) and re.fullmatch('[0-9a-f]{%d}'%n,v) is not None,'invalid '+k);return int(v,16)
def pairs(p):
 d={}
 for k,v in p:need(k not in d,'duplicate key');d[k]=v
 return d
PCS=[0x700,0x708,0x70c,0x710,0x714,0x718,0x71c,0x720]
WORDS=[0x48000008,0x7c3143a6,0x7c2802a6,0x7c3243a6,0x7c3342a6,0x8021001c,0x7c2803a6,0x4e800021]
def check(log,before,*,nonce,mode,run,build,after=None,stop='return'):
 need(stop in ('return','outside','continued'),'stop')
 need(re.fullmatch('[0-9a-f]{16}',nonce or '') and int(nonce,16),'nonce')
 need(mode in ('illegal','privileged') and re.fullmatch('[0-9a-f]{32}',run or '') and re.fullmatch('[0-9a-f]{16}',build or ''),'identity')
 b=old.BEFORE.fullmatch(before);need(b is not None,'BEFORE grammar')
 n,m,build0,descriptor,toc,entry,pc,word,hi,lo,words=b.groups();expected=list(old.WORDS);expected[3]=old.CAUSE[mode]
 need((n,m,build0)==(nonce,mode,build) and hi+lo==nonce and word==expected[3] and words.split(',')==expected,'BEFORE identity')
 entry=int(entry,16);pc=int(pc,16);need(entry and entry%4==0 and entry<=0xffffffe7 and pc==entry+12 and int(descriptor,16) and int(descriptor,16)%4==0,'BEFORE call')
 need(len(log.encode())<=1048576,'log cap');rows=[]
 for line in log.splitlines():
  if line.startswith(PREFIX):
   try:r=json.loads(line[len(PREFIX):],object_pairs_hook=pairs)
   except (ValueError,TypeError) as e:raise Refused('row JSON') from e
   need(isinstance(r,dict),'row shape');rows.append(r)
  else:need('[WP4-PROGRAM-ORACLE3]' not in line,'malformed row')
 need(2<=len(rows)<=128,'row count')
 for i,r in enumerate(rows,1):need(r.get('schema')==3 and type(r.get('seq')) is int and r['seq']==i and (r.get('run'),r.get('nonce'),r.get('mode'))==(run,nonce,mode),'row identity')
 summary=rows[-1];need(summary.get('kind')=='summary' and summary.get('records')==len(rows) and summary.get('overflow')==0 and summary.get('register_failures')==0 and type(summary.get('active_tbs')) is int and 0<=summary['active_tbs']<=4096 and type(summary.get('code_rejects')) is int and summary['code_rejects']>=0 and summary.get('guest_error')=='external-unmeasured','summary')
 need(summary.get('status') in ('observed','unmeasured'),'producer refused')
 expected_kinds=['armed','stub-entry-pre','nonce-high-copied','prefix-pre-marker','discontinuity','physical-vector-pre']+['vector-instruction-pre']*6+['vector-supplier-read']+['vector-instruction-pre']*2+['vector-outside-pre','vector-target-translation-proxy','outside-next-distinct-tb','stub-resumed','stub-result-pre-blr','stub-return']
 if stop=='outside':expected_kinds=expected_kinds[:expected_kinds.index('vector-target-translation-proxy')+1]
 elif stop=='continued':expected_kinds=expected_kinds[:expected_kinds.index('outside-next-distinct-tb')+1]
 kinds=[r.get('kind') for r in rows[:-1]];need(kinds==expected_kinds[:len(kinds)],'event order')
 arm=rows[0];need((arm.get('vcpu'),arm.get('registers'),arm.get('record_cap'),arm.get('tb_budget'))==(0,13,128,4096),'arm')
 need((stop=='return' and 'stop' not in arm) or (stop!='return' and arm.get('stop')==stop),'stop mode')
 for r in rows[:-1]:
  kind=r['kind']
  if kind in ('stub-entry-pre','nonce-high-copied','prefix-pre-marker','vector-instruction-pre','stub-resumed','stub-result-pre-blr'):
   need(r.get('callback')=='instruction-exec-pre','instruction callback');hx(r,'raw_nip')
  elif kind in ('physical-vector-pre','vector-outside-pre','outside-next-distinct-tb','stub-return'):
   need(r.get('callback')=='tb-exec-pre','TB callback');hx(r,'raw_nip')
 if len(kinds)>1:
  r=rows[1];initial=hx(r,'msr');sp=hx(r,'sp');lr=hx(r,'lr');need(hx(r,'callback_pc')==hx(r,'entry')==entry and hx(r,'cause_pc')==pc and hx(r,'word')==int(word,16) and initial&0x4000 and sp and not sp%4 and lr and not lr%4,'entry')
 if len(kinds)>2:need(hx(rows[2],'callback_pc')==entry+4 and hx(rows[2],'r5')==int(hi,16),'high nonce')
 if len(kinds)>3:need(hx(rows[3],'callback_pc')==entry+8 and hx(rows[3],'r5')==int(hi,16) and hx(rows[3],'r6')==int(lo,16) and hx(rows[3],'cause_pc')==pc and hx(rows[3],'msr')==initial,'prefix')
 if len(kinds)>4:need(rows[4].get('callback')=='discontinuity' and rows[4].get('type')==2 and hx(rows[4],'from',16)==pc and hx(rows[4],'to',16)==0x700,'transition')
 if len(kinds)>5:
  r=rows[5];sprg=hx(r,'sprg3');slot=hx(r,'slot');need(hx(r,'callback_pc')==0x700 and hx(r,'word')==WORDS[0] and not hx(r,'msr')&0xc031 and hx(r,'srr0')==pc and hx(r,'srr1')==((initial&0x0200ffff)|(0x80000 if mode=='illegal' else 0x40000)) and hx(r,'r5')==int(hi,16) and hx(r,'r6')==int(lo,16) and hx(r,'r7')==0x6a17 and sprg and not sprg%4 and sprg<=0x10000000-0x20 and slot==sprg+0x1c,'vector state')
  hx(r,'kdp')
 steps=[r for r in rows[:-1] if r['kind']=='vector-instruction-pre'];need(len(steps)<=8,'step cap')
 for i,r in enumerate(steps):need(r.get('ordinal')==i+1 and hx(r,'callback_pc')==PCS[i] and hx(r,'word')==WORDS[i] and hx(r,'sprg3')==sprg and (i!=5 or hx(r,'r1')==sprg),'vector instruction');hx(r,'r1');hx(r,'lr')
 supplier=next((r for r in rows if r['kind']=='vector-supplier-read'),None)
 if supplier:
  target=hx(supplier,'value');need(supplier.get('callback')=='memory-read' and hx(supplier,'callback_pc')==0x718 and hx(supplier,'ea')==hx(supplier,'pa')==slot and supplier.get('width')==4 and supplier.get('big_endian') is True and supplier.get('producer')=='actual-memory-read' and hx(supplier,'sprg3')==hx(supplier,'r1')==sprg and hx(supplier,'lr')==hx(steps[5],'lr') and target and target%4==0 and target<=0x10000000-4,'supplier')
 if len(steps)>6:need(supplier is not None and hx(steps[6],'r1')==target,'loaded r1')
 if len(steps)>7:need(supplier is not None and hx(steps[7],'lr')==target,'loaded LR')
 outside=next((r for r in rows if r['kind']=='vector-outside-pre'),None)
 if outside:need(supplier is not None and len(steps)==8 and hx(outside,'callback_pc')==target and hx(outside,'lr')==0x724 and not hx(outside,'msr')&0xc031 and hx(outside,'word')>=0,'outside')
 proxy=next((r for r in rows if r['kind']=='vector-target-translation-proxy'),None)
 if proxy:need(outside is not None and proxy.get('callback')=='tb-exec-pre' and hx(proxy,'callback_pc')==target and proxy.get('non_null') is True and proxy.get('scope')=='translation-time-opaque-not-pa','target proxy')
 continued=next((r for r in rows if r['kind']=='outside-next-distinct-tb'),None)
 if continued:need(proxy is not None and hx(continued,'from')==target and hx(continued,'callback_pc')!=target and continued.get('boundary')=='next-distinct-tb-no-discontinuity','continued');[hx(continued,k) for k in ('sp','lr','r3','r7','msr')]
 resumed=next((r for r in rows if r['kind']=='stub-resumed'),None)
 if resumed:need(continued is not None and hx(resumed,'callback_pc')==entry+16 and hx(resumed,'sp')==sp and hx(resumed,'msr')>=0,'resumed');value=hx(resumed,'r7')
 blr=next((r for r in rows if r['kind']=='stub-result-pre-blr'),None)
 if blr:need(resumed is not None and hx(blr,'callback_pc')==entry+20 and hx(blr,'r3')==value and hx(blr,'lr')==lr,'result')
 ret=next((r for r in rows if r['kind']=='stub-return'),None)
 if ret:need(blr is not None and hx(ret,'callback_pc')==lr and hx(ret,'sp')==sp and hx(ret,'r3')==value and hx(ret,'msr')>=0 and ret.get('boundary')=='caller-tb-after-blr','return')
 returned=ret is not None
 if stop=='return':
  need((summary['status']=='observed')==returned and summary.get('reason')==('stub-return-observed' if returned else 'not-reached' if kinds==['armed'] else 'incomplete-sequence'),'summary status')
 else:
  bounded=proxy is not None if stop=='outside' else continued is not None
  bounded_reason='bounded-outside-observed' if stop=='outside' else 'bounded-continued-observed'
  need(summary['status']=='unmeasured' and summary.get('reason')==(bounded_reason if bounded else 'not-reached' if kinds==['armed'] else 'incomplete-sequence'),'summary status')
 if after is not None:
  m=old.AFTER.fullmatch(after);need(m is not None and m.groups()[:3]==(nonce,mode,build) and returned and int(m[4],16)==value,'AFTER')
 return {'status':'unmeasured','reason':'target-backing-unmeasured' if proxy is not None else 'source-to-boundary-incomplete','structural_source_to_first_boundary':proxy is not None,'structural_vector_outside_pre':outside is not None,'structural_outside_next_distinct_tb':continued is not None,'structural_stub_returned':returned,'after_bound':after is not None,'target_backing':'unmeasured','qualification_requires':'same-run custody and independently validated target mapping','handler_ownership':'unmeasured','handler_completion':'unmeasured','return_msr_policy':'unmeasured','guest_health':'unmeasured','cross_emulator_match':'unmeasured'}
def main():
 p=argparse.ArgumentParser(description=__doc__)
 for key in ('log','before','nonce','mode','run','build'):p.add_argument('--'+key,required=True)
 p.add_argument('--after');p.add_argument('--stop',choices=('return','outside','continued'),default='return');a=p.parse_args()
 try:r=check(pathlib.Path(a.log).read_text(),pathlib.Path(a.before).read_bytes().decode('ascii'),nonce=a.nonce,mode=a.mode,run=a.run,build=a.build,after=pathlib.Path(a.after).read_bytes().decode('ascii') if a.after else None,stop=a.stop)
 except (OSError,UnicodeError,ValueError,TypeError,KeyError,IndexError) as e:print(json.dumps({'status':'refused','reason':str(e)}));return 2
 print(json.dumps(r,sort_keys=True));return 0 if r['status']=='observed' else 1
if __name__=='__main__':raise SystemExit(main())
