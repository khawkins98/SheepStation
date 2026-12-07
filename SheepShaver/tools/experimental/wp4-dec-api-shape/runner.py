# SPDX-License-Identifier: MIT
"""Frozen asset-free API-shape cell. --plan is inert; no automatic retries."""
import sys
if __name__ == '__main__' and not (sys.flags.isolated and sys.flags.no_site):
 raise RuntimeError('runner requires isolated python -I -S')
import argparse,hashlib,json,os,pathlib,subprocess,time,traceback,types
sys.dont_write_bytecode=True
# A packet may contain json.py or stale pyc files. Isolated CLI startup never
# puts that directory on sys.path; these helpers execute only manifest-matched
# source bytes rather than consulting Python's bytecode cache.
P=pathlib.Path(__file__).resolve().parent

def _unique_pairs(pairs):
 out={}
 for key,value in pairs:
  if key in out:raise RuntimeError('duplicate bootstrap JSON key: '+key)
  out[key]=value
 return out

def _packet_source(name,manifest):
 path=P/name
 if not path.is_file() or path.is_symlink() or name not in manifest:
  raise RuntimeError('bootstrap packet source missing or symlinked: '+name)
 data=path.read_bytes()
 if hashlib.sha256(data).hexdigest()!=manifest[name]:
  raise RuntimeError('bootstrap packet source changed: '+name)
 return data

_manifest_path=P/'artifact-sha256.json'
if not _manifest_path.is_file() or _manifest_path.is_symlink() or _manifest_path.stat().st_size>1048576:
 raise RuntimeError('bootstrap manifest missing, symlinked or oversized')
BOOTSTRAP_MANIFEST=json.loads(_manifest_path.read_text(),object_pairs_hook=_unique_pairs)
if not isinstance(BOOTSTRAP_MANIFEST,dict):raise RuntimeError('bootstrap manifest is not an object')
_packet_source('runner.py',BOOTSTRAP_MANIFEST)
CONFIG=json.loads(_packet_source('matrix.json',BOOTSTRAP_MANIFEST),object_pairs_hook=_unique_pairs)
ROOT=pathlib.Path(CONFIG['source_root'])
TOOLS=ROOT/'SheepShaver/tools'
BOOTSTRAP_HASH=hashlib.sha256(_manifest_path.read_bytes()).hexdigest()

def _bootstrap_json(path):
 path=pathlib.Path(path)
 if not path.is_absolute() or not path.is_file() or path.is_symlink() or path.stat().st_size>1048576:
  raise RuntimeError('bootstrap record missing, symlinked or oversized: '+str(path))
 return json.loads(path.read_text(),object_pairs_hook=_unique_pairs)

def _bootstrap_review(path,receipt_hash=None):
 path=pathlib.Path(path)
 review=_bootstrap_json(path)
 if receipt_hash is not None and hashlib.sha256(path.read_bytes()).hexdigest()!=receipt_hash:
  raise RuntimeError('bootstrap review receipt changed')
 cells=CONFIG.get('cells')
 if not isinstance(cells,list) or len(cells)!=1:raise RuntimeError('bootstrap cell invalid')
 run=cells[0]['run'];operator=CONFIG.get('operator_identity')
 if (review.get('verdict')!='APPROVED_INDEPENDENT' or review.get('input_manifest_sha256')!=BOOTSTRAP_HASH or
     review.get('run')!=run or not review.get('reviewer') or review['reviewer']==operator):
  raise RuntimeError('bootstrap review pin refused')
 report_path=pathlib.Path(review.get('report_path',''))
 report=_bootstrap_json(report_path)
 if hashlib.sha256(report_path.read_bytes()).hexdigest()!=review.get('report_sha256'):
  raise RuntimeError('bootstrap review report changed')
 if (report.get('verdict')!='APPROVED_INDEPENDENT' or report.get('reviewer')!=review['reviewer'] or
     report.get('input_manifest_sha256')!=BOOTSTRAP_HASH or report.get('run')!=run or
     report.get('completed_utc')!=review.get('completed_utc')):
  raise RuntimeError('bootstrap independent report refused')

# Planning performs no packet-module import. Execution and registration rendering
# first bind to the separately held review pin, before executing packet code.
_BOOTSTRAP_ARGS=sys.argv[1:]
_BOOTSTRAP_PLAN=__name__=='__main__' and _BOOTSTRAP_ARGS==['--plan']
if not _BOOTSTRAP_PLAN:
 if _BOOTSTRAP_ARGS and _BOOTSTRAP_ARGS[0]=='--registration-body' and len(_BOOTSTRAP_ARGS)==2:
  _bootstrap_review(_BOOTSTRAP_ARGS[1])
 else:
  release=_bootstrap_json(P/'root-release.json')
  if (release.get('status')!='AUTHORIZED' or type(release.get('authorized_executions')) is not int or
      release['authorized_executions']!=1 or release.get('packet_path')!=str(P) or
      release.get('input_manifest_sha256')!=BOOTSTRAP_HASH or
      release.get('run')!=CONFIG['cells'][0]['run'] or release.get('cell')!=CONFIG['cells'][0]['id']):
   raise RuntimeError('bootstrap release pin refused')
  _bootstrap_review(release.get('review_path',''),release.get('review_sha256'))
  if _BOOTSTRAP_ARGS==['--admitted']:
   latch=_bootstrap_json(P/'execute-once-latch.json')
   if latch.get('input_manifest_sha256')!=BOOTSTRAP_HASH or latch.get('release_sha256')!=hashlib.sha256((P/'root-release.json').read_bytes()).hexdigest():
    raise RuntimeError('bootstrap admission latch changed')

 # Packet hashes are self-supplied. Also match the reviewed helper source and
 # entrypoint to the exact tracked Git objects before executing any helper.
 import pwd
 git_env={'HOME':pwd.getpwuid(os.getuid()).pw_dir,'PATH':'/usr/bin:/bin','LC_ALL':'C'}
 head=CONFIG['helper_source_head']
 actual=subprocess.check_output(['/usr/bin/git','-C',str(ROOT),'rev-parse','HEAD'],env=git_env,text=True).strip()
 if actual!=head:raise RuntimeError('bootstrap checkout head changed')
 relative='SheepShaver/tools/experimental/wp4-dec-api-shape/'
 for filename in ('runner.py','check.py','admission_contract.py','load_contract.py',
                  'pid_identity.py','lease_custody.py','guard.py'):
  data=_packet_source(filename,BOOTSTRAP_MANIFEST)
  tracked=subprocess.check_output(['/usr/bin/git','-C',str(ROOT),'show',head+':'+relative+filename],env=git_env)
  if data!=tracked:raise RuntimeError('bootstrap tracked source changed: '+filename)

def packet_module(name):
 if name not in ('check','admission_contract','load_contract','pid_identity','lease_custody'):
  raise RuntimeError('unrecognized packet module')
 path=P/(name+'.py');data=_packet_source(name+'.py',BOOTSTRAP_MANIFEST)
 module=types.ModuleType(name);module.__file__=str(path);module.__package__=''
 sys.modules[name]=module
 try:exec(compile(data,str(path),'exec'),module.__dict__)
 except BaseException:
  sys.modules.pop(name,None);raise
 return module

if not _BOOTSTRAP_PLAN:
 check=packet_module('check').check
 _contract=packet_module('admission_contract')
 verify=_contract.verify;verify_inputs=_contract.verify_inputs
 registration_payload=_contract.registration_payload;fetch_registration=_contract.fetch_registration
 registration_target=_contract.registration_target;checked_target=_contract.checked_target
 claim_token=_contract.claim_token;trusted_gh=_contract.trusted_gh;REGISTRY=_contract.REGISTRY
 _load=packet_module('load_contract');load_samples=_load.samples;validate_load=_load.validate
# This study qualifies one known QEMU on the shared host. Packet-supplied
# path/hash pairs cannot establish that a synthetic producer is really QEMU.
TRUSTED_QEMU=pathlib.Path('/opt/homebrew/Cellar/qemu/11.0.2/bin/qemu-system-ppc')
TRUSTED_QEMU_SHA256='f35b3eda4e31d2e34844ecffdedf365decadeedc807f3c853193c3c6ee10abe2'

def need(c,m):
 if not c:raise RuntimeError(m)
def sha(path):
 h=hashlib.sha256()
 with open(path,'rb') as f:
  for b in iter(lambda:f.read(4*1024*1024),b''):h.update(b)
 return h.hexdigest()
def save(path,value):
 with open(path,'x') as f:json.dump(value,f,indent=2);f.write('\n')
def cell_command(cell):
 out=P/'runs'/cell['id']
 return [CONFIG['qemu'],'-M','mac99','-cpu','7400','-smp','1','-accel','tcg,thread=single','-m','256','-bios',str(P/'fixture.rom'),'-display','none','-nic','none','-monitor','none','-qmp',f'unix:{out}/qmp.sock,server,nowait','-S','-d','plugin','-plugin',f"{P/'probe.dylib'},result={out/'producer.jsonl'},run={cell['run']}"]
def admission():return [sys.executable,'-I','-S',str(TOOLS/'ns-host-lease'),'shared','--purpose','i3256-dec-api-shape','--wait','600','--status-lines','--',sys.executable,'-I','-S',str(P/'runner.py'),'--admitted']
def run_cell(cell):
 # Only load code from the selected checkout after the admitted packet and
 # source-head checks; a changed matrix must not select code during the wait.
 QmpClient=load_qmp_client()
 out=P/'runs'/cell['id'];out.mkdir(parents=True,exist_ok=False)
 for file,digest in CONFIG['inputs'].items():need(sha(P/file)==digest,'input changed '+file)
 need(sha(CONFIG['qemu'])==CONFIG['qemu_sha256'],'installed QEMU changed')
 def load(*parts):
  cmd=[str(TOOLS/'ns-loadgate.sh'),*parts,'--log',str(out/'host-load.log')];query_start=time.time();r=subprocess.run(cmd,capture_output=True,text=True,timeout=5,env=child_environment());query_end=time.time()
  with open(out/'load-commands.jsonl','a') as f:f.write(json.dumps({'command':cmd,'query_start_epoch':query_start,'query_end_epoch':query_end,'exit':r.returncode,'stdout':r.stdout,'stderr':r.stderr})+'\n')
  need(r.returncode==0,'canonical load failed')
 load('sample','--phase','pre');load_samples((out/'host-load.log').read_text(),required=('pre',));monitor_log=open(out/'load-monitor.log','x')
 try:
  monitor=subprocess.Popen([str(TOOLS/'ns-loadgate.sh'),'monitor','--log',str(out/'host-load.log'),'--interval','2','--duration','30'],stdout=monitor_log,stderr=subprocess.STDOUT,env=child_environment())
 except BaseException:
  monitor_log.close();raise
 # Require a complete finite monitor sample BEFORE launching the bounded child.
 ready_deadline=time.monotonic()+5;monitor_started=time.time()
 try:
  while True:
   need(monitor.poll() is None,'canonical monitor exited before readiness')
   try:
    ready_rows=load_samples((out/'host-load.log').read_text(),required=('pre','during'));break
   except ValueError:
    need(time.monotonic()<ready_deadline,'canonical monitor readiness gap');time.sleep(.01)
  save(out/'monitor-ready.json',{'monitor_pid':monitor.pid,'monitor_start_observed_epoch':monitor_started,'ready_observed_epoch':time.time(),'samples':ready_rows,'context':'before QEMU launch; not evidence of overlap with fixed work'})
 except BaseException:
  if monitor.poll() is None:monitor.terminate()
  try:monitor.wait(timeout=5)
  except subprocess.TimeoutExpired:monitor.kill();monitor.wait(timeout=5)
  monitor_log.close();raise
 command=cell_command(cell);started=time.time();events=[]
 def event(name,context):events.append({'event':name,'epoch':time.time(),'monotonic':time.monotonic(),'context':context})
 guard_log=None
 try:
  guard_log=open(out/'guard.log','x')
  guard=subprocess.Popen([sys.executable,'-I','-S',str(P/'guard.py'),str(out),json.dumps(command)],stdin=subprocess.DEVNULL,stdout=guard_log,stderr=subprocess.STDOUT,start_new_session=True,env=child_environment())
 except BaseException:
  # This child was created by us; a failed guardian launch must not leave
  # the load monitor running after the packet has already refused.
  if monitor.poll() is None:monitor.terminate()
  try:monitor.wait(timeout=5)
  except subprocess.TimeoutExpired:monitor.kill();monitor.wait(timeout=5)
  monitor_log.close()
  if guard_log is not None:guard_log.close()
  raise
 process_pid=None;launch=None;client=None
 def custody():
  need(process_pid is not None and guard.poll() is None,'owned guard/QEMU exited')
  identity=subprocess.check_output(['/bin/ps','-ww','-p',str(process_pid),'-o','ppid=,command='],text=True).strip()
  fields=identity.split(None,1);need(len(fields)==2 and int(fields[0])==guard.pid and fields[1]==' '.join(command),'actual guard-child PID/argv custody')
  return identity
 result={'status':'UNMEASURED','cell':cell,'api_shape':None,'overhead':'UNMEASURED'}
 try:
  deadline=time.monotonic()+3
  while not (out/'launch.json').exists():
   need(guard.poll() is None and time.monotonic()<deadline,'owned launch publication bound');time.sleep(0.005)
  launch=json.loads((out/'launch.json').read_text());process_pid=launch['pid'];need(launch['guard_pid']==guard.pid and launch['command']==command,'actual launch identity')
  started=launch['epoch']
  while not (out/'qmp.sock').is_socket():custody();need(time.monotonic()<deadline,'QMP readiness bound');time.sleep(0.01)
  client=QmpClient(out/'qmp.sock',timeout=1).connect();ps=custody();event('query-status-request','startup paused expected');status=client.execute('query-status');event('query-status-reply','running='+str(status.get('running')));need(not status['running'],'must start paused')
  def complete_rows():
   producer=out/'producer.jsonl'
   if not producer.exists():return []
   need(producer.stat().st_size<=1048576,'producer record cap')
   return [json.loads(line) for line in producer.read_text().splitlines(keepends=True) if line.endswith('\n')]
  while True:
   prefix=complete_rows();custody();need(time.time()<started+6,'plugin armed readiness bound')
   if any(row.get('kind')=='refused' for row in prefix):raise RuntimeError('plugin refused before cont')
   if any(row.get('kind')=='armed' for row in prefix):break
   time.sleep(0.005)
  count=prefix[-1].get('inventory_count');need(isinstance(count,int) and 0<=count<=256,'inventory count bound')
  need([row.get('kind') for row in prefix]==['installed']+['inventory']*count+['descriptor']*44+['armed'],'exact installed/inventory/descriptors/armed prefix')
  need(prefix[-1].get('requested_registers')==44,'register request count')
  need(all(row.get('run')==cell['run'] for row in prefix),'precont producer identity')
  # Revalidate every reviewed input after startup/armed and immediately
  # before cont; the earlier admitted check alone misses setup-time changes.
  manifest_hash=precont_custody()
  ps=custody()
  need(monitor.poll() is None,'canonical monitor not live before cont');precont_load=load_samples((out/'host-load.log').read_text(),required=('pre','during'))
  need(0<=time.time()-precont_load[-1]['epoch_second']<=6,'stale canonical sample before cont')
  save(out/'precont.json',{'pid':process_pid,'live_ps':ps,'qmp_status':status,'ROM_sha256':sha(P/'fixture.rom'),'plugin_sha256':sha(P/'probe.dylib'),'input_manifest_sha256':manifest_hash,'inputs_rehashed_before_cont':True})
  event('cont-request','QMP paused confirmed; no claim load sample overlaps subsequent fixed work');client.execute('cont');event('cont-reply','guest may already be at park')
  while True:
   custody();need(time.time()<started+12,'fixed-work terminal not reached within12s; no retry')
   producer=out/'producer.jsonl'
   if producer.exists():
    need(producer.stat().st_size<=1048576,'producer record cap')
    rows=complete_rows()
    if any(r.get('kind')=='refused' for r in rows):raise RuntimeError('actual producer refused')
    if any(r.get('kind')=='first-park' for r in rows):break
   time.sleep(0.005)
  event('first-park-receipt-observed','pre-execution TB park boundary; not instruction retirement')
  result['terminal_receipt_seen_epoch']=time.time();result['measurement_phase_complete']=True
 except Exception as error:result.update(status='FATAL-HARNESS/refused fixture',error=str(error),traceback=traceback.format_exc())
 finally:
  final={'pid':process_pid,'reaped':False,'returncode':None,'watchdog_actions':[]}
  if process_pid is not None and guard.poll() is None:
   try:
    custody()
    if client is None:client=QmpClient(out/'qmp.sock',timeout=1).connect()
    event('quit-request','terminal park seen or error; bounded owned-child cleanup');client.execute('quit');event('quit-reply','QMP normal quit reply')
   except Exception as error:result['qmp_quit_close_or_error']=str(error)
   try:guard.wait(timeout=2)
   except subprocess.TimeoutExpired:
    save(out/'stop-request.json',{'reason':'normal QMP quit grace expired','epoch':time.time(),'request_to_owned_guard_only':True})
    try:guard.wait(timeout=3)
    except subprocess.TimeoutExpired:result['error']='guardian finalization not observed; owned watchdog remains responsible'
  elif guard.poll() is None:
   save(out/'stop-request.json',{'reason':'no authenticated launch','epoch':time.time()})
   try:guard.wait(timeout=3)
   except subprocess.TimeoutExpired:result['error']='guardian finalization not observed; owned watchdog remains responsible'
  if client is not None:
   save(out/'qmp-transcript.json',{'requests':client.requests,'transcript':client.transcript});client.close()
  guard_log.close()
  if (out/'finalization.json').exists():final=json.loads((out/'finalization.json').read_text())
  # Stop sample writer before final report so its denominator cannot race.
  monitor_alive=monitor.poll() is None
  if monitor_alive:monitor.terminate()
  try:monitor.wait(timeout=5)
  except subprocess.TimeoutExpired:monitor.kill();monitor.wait(timeout=5)
  monitor_log.close()
  try:
   need(monitor_alive,'canonical monitor exited unexpectedly')
   load('sample','--phase','post');load('report','--phase','during')
   save(out/'load-context.json',validate_load((out/'host-load.log').read_text()))
  except Exception as error:result['error']='canonical load evidence failed: '+str(error)
  save(out/'clock-events.json',{'events':events,'source':'host query/receipt observation times, not guest timing','sample_clock':'canonical t is second-resolution sample emission; iostat interval precedes emission','scope':'no claim host load measured inside tiny work loop'})
 try:
  need(result.get('measurement_phase_complete') is True and 'error' not in result,'measurement phase failed; retain partial producer only')
  need(final['reaped'] and final['returncode']==0 and final.get('elapsed_monotonic_s',999)<=20 and not final.get('watchdog_actions') and not final.get('guard_error'),'normal bounded finalization missing')
  for name in ('qemu.log',):need((out/name).exists() and (out/name).stat().st_size<2097152,'output missing/capped '+name)
  fixed=check((out/'producer.jsonl').read_text(),json.loads((P/'layout.json').read_text()),cell['run']);result.update(status='observed API shape only',api_shape=fixed)
 except Exception as error:result.update(status='FATAL-HARNESS/refused fixture',final_error=str(error))
 result.update(finalization=final,scope='asset-free API/codegen fixture; no product/performance/startup-cause qualification')
 save(out/'result.json',result)
 save(out/'artifact-sha256.json',{f.name:sha(f) for f in out.iterdir() if f.is_file() and f.name!='artifact-sha256.json'})
 return result
def admission_environment(admitted):
 # A forged parent marker can skip ns-boot-lock acquisition. A copied lock
 # root or load test hook can likewise give a convincing but unrelated lease.
 # Refuse these before consuming a token and again inside the real lease.
 prefixes=('NS_BOOT_','NS_HOST_','NS_GATES_','NS_LOADGATE_',
           'NS_MEASUREMENT_','_NS_BOOT_','QEMU_','GIT_','DYLD_','LD_')
 exact={'PYTHONPATH','PYTHONHOME','BASH_ENV','ENV'}
 allowed={'NS_BOOT_ADMITTED'} if admitted else set()
 for key in os.environ:
  need(key in allowed or (key not in exact and not key.startswith(prefixes)),
       'unreviewed admission environment: '+key)
 if admitted:need(os.environ.get('NS_BOOT_ADMITTED')=='shared','shared admission marker missing')

def child_environment():
 import pwd
 env={'HOME':pwd.getpwuid(os.getuid()).pw_dir,
      'PATH':'/opt/homebrew/bin:/usr/bin:/bin:/usr/sbin:/sbin','LC_ALL':'C',
      'PYTHONDONTWRITEBYTECODE':'1'}
 if os.environ.get('NS_BOOT_ADMITTED')=='shared':env['NS_BOOT_ADMITTED']='shared'
 return env

def source_preflight():
 # The lease's optional reclaim helper must execute tracked source, not an
 # ignored pyc from an earlier run. Never delete a receipt-pinned cache.
 cache_sets=((TOOLS/'__pycache__',('ns_lease_reclaim',)),)
 for cache,names in cache_sets:
  need(not cache.is_symlink(),'symlinked helper cache refused')
  for name in names:
   need(not any(cache.glob(name+'.*.pyc')),'unsealed helper bytecode cache: '+name)
 need(CONFIG.get('qemu')==str(TRUSTED_QEMU) and CONFIG.get('qemu_sha256')==TRUSTED_QEMU_SHA256,
      'packet-selected QEMU does not match reviewed host binary')
 for path in (pathlib.Path(sys.executable),pathlib.Path(CONFIG['qemu']),
              TOOLS/'ns-host-lease',TOOLS/'ns-loadgate.sh'):
  need(path.is_file() and os.access(path,os.R_OK|os.X_OK),'required executable unavailable: '+str(path))
 need(sha(CONFIG['qemu'])==CONFIG['qemu_sha256'],'installed QEMU changed before admission')
 trusted_gh()
 need(subprocess.check_output(['/usr/bin/git','-C',str(ROOT),'rev-parse','HEAD'],text=True,env=child_environment()).strip()==CONFIG['helper_source_head'],'shared helper source changed')
 need(not subprocess.check_output(['/usr/bin/git','-C',str(ROOT),'status','--porcelain'],text=True,env=child_environment()).strip(),'shared helper checkout dirty')

def recorded_target(latch):
 # The admitted re-exec runs under child_environment(), which drops
 # NS_ADMISSION_REPO/NS_ADMISSION_ISSUE. Re-resolving there could pick a
 # different repository (the checkout's origin) after the one-use token is
 # spent, so it reads the target --execute-once resolved and recorded.
 need('registration_target' in latch,'latch lacks the registration target')
 return checked_target(latch['registration_target'])

def registration_proof(manifest_hash,config,target):
 release=json.loads((P/'root-release.json').read_text())
 body=registration_payload(P,config,release,manifest_hash)
 comment=fetch_registration(config,release,body,target)
 stable={k:comment[k] for k in ('id','html_url','issue_url','created_at','updated_at','body')}
 stable['author']=comment['user']['login']
 return stable

def load_qmp_client():
 # Load the e2e package and its offline tripwire from exact tracked source
 # bytes. This keeps the tripwire while excluding unchecked pyc and packet
 # import-path shadows; a changed checkout source is a refusal.
 def tracked(name,relative,module=None):
  path=ROOT/relative
  actual=path.read_bytes()
  expected=subprocess.check_output(['/usr/bin/git','-C',str(ROOT),'show',
                                    CONFIG['helper_source_head']+':'+relative],env=child_environment())
  need(actual==expected,'tracked QMP source changed: '+relative)
  module=module or types.ModuleType(name)
  module.__file__=str(path)
  module.__package__='sse2e' if name.startswith('sse2e.') or name=='sse2e' else ''
  sys.modules[name]=module
  exec(compile(actual,str(path),'exec'),module.__dict__)
  return module
 pkg=types.ModuleType('sse2e');pkg.__path__=[];pkg.__package__='sse2e';sys.modules['sse2e']=pkg
 offline=tracked('sse2e.offline_guard','SheepShaver/e2e/sse2e/offline_guard.py')
 pkg.offline_guard=offline
 tracked('sse2e','SheepShaver/e2e/sse2e/__init__.py',pkg)
 return tracked('sse2e.qemu_ui','SheepShaver/e2e/sse2e/qemu_ui.py').QmpClient

def claimant_identity():
 return packet_module('pid_identity').settled(os.getpid())

def shared_lease(latch,config):
 lease_custody=packet_module('lease_custody')
 pid_identity=packet_module('pid_identity')
 claimant=latch.get('claim_owner_identity')
 need(isinstance(claimant,dict) and claimant.get('pid')==latch.get('claim_owner_pid'),
      'claimant PID/birth identity missing')
 need(latch.get('run')==config['cells'][0]['run'],'latch run identity mismatch')
 return lease_custody.inspect(lease_custody.ROOT,os.getpid(),claimant,latch['run'],
                              TOOLS/'ns-boot-lock.sh',pid_identity.snapshot)

def precont_custody():
 latch=json.loads((P/'execute-once-latch.json').read_text())
 expected=latch.get('input_manifest_sha256')
 need(isinstance(expected,str) and len(expected)==64,'latch lacks original manifest identity')
 need(latch.get('release_sha256')==sha(P/'root-release.json'),'release changed before cont')
 target=recorded_target(latch)
 manifest_hash,config=verify(P,expected,target)
 need(config==CONFIG,'matrix changed before cont')
 source_preflight()
 need(sha(P/'registration-proof.json')==latch.get('registration_proof_sha256'),'registration proof changed before cont')
 proof=json.loads((P/'registration-proof.json').read_text())
 release=json.loads((P/'root-release.json').read_text())
 need(proof.get('body')==registration_payload(P,config,release,manifest_hash),'review or preregistration changed before cont')
 recorded=json.loads((P/'shared-lease.json').read_text())
 need(shared_lease(latch,config)==recorded,'canonical shared lease changed before cont')
 registry_path=REGISTRY/(config['cells'][0]['run']+'.json')
 need(registry_path.is_file() and not registry_path.is_symlink(),'one-use claim missing before cont')
 record=json.loads(registry_path.read_text())
 need(record.get('run')==config['cells'][0]['run'] and record.get('packet')==str(P) and
      record.get('manifest_sha256')==manifest_hash and record.get('pid')==latch.get('claim_owner_pid') and
      record.get('registration_target')==target,
      'one-use registry custody changed before cont')
 return manifest_hash

def require_isolated():
 need(sys.flags.isolated and sys.flags.no_site,'runner requires isolated python -I -S')

def main():
 require_isolated()
 parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('--plan',action='store_true');parser.add_argument('--execute-once',action='store_true');parser.add_argument('--admitted',action='store_true',help=argparse.SUPPRESS);parser.add_argument('--registration-body',metavar='REVIEW_RECEIPT')
 args=parser.parse_args();need(sum((bool(args.plan),bool(args.execute_once),bool(args.admitted),bool(args.registration_body)))==1,'select explicit mode')
 if args.registration_body:
  manifest_hash,config=verify_inputs(P)
  print(registration_payload(P,config,{'review_path':args.registration_body},manifest_hash),end='')
  return 0
 if args.plan:
  print(json.dumps({'status':'PREPARED NOT LAUNCHED','admission':admission(),'cells':[{'cell':c,'command':cell_command(c)} for c in CONFIG['cells']],'cap':'each process<=20s,normal target12s; no retry; stop matrix at first failure','scope':'API shape only; no timing, DEC, Mac OS or no-flush guarantee'},indent=2));return 0
 if args.execute_once:
  admission_environment(False)
  # Resolve the registration target once, before any token is spent.
  target=registration_target(CONFIG.get('source_root'))
  manifest_hash,config=verify(P,target=target)
  need(config==CONFIG,'matrix changed during initial validation')
  source_preflight()
  proof=registration_proof(manifest_hash,config,target)
  claimant=claimant_identity()
  # This registry is single-host and assumes cooperative operators. The
  # exclusive create is never removed on any failure, so no consumed token
  # can become another run merely by copying the packet or losing its latch.
  claim_token(REGISTRY,config['cells'][0]['run'],P,manifest_hash,target)
  save(P/'registration-proof.json',proof)
  proof_hash=sha(P/'registration-proof.json')
  with open(P/'execute-once-latch.json','x') as f:json.dump({'epoch':time.time(),'admission':admission(),'input_manifest_sha256':manifest_hash,'release_sha256':sha(P/'root-release.json'),'registration_proof_sha256':proof_hash,'claim_owner_pid':os.getpid(),'claim_owner_identity':claimant,'run':config['cells'][0]['run'],'registration_target':target},f,indent=2);f.write('\n')
  with open(P/'admission.log','x') as f:r=subprocess.run(admission(),stdout=f,stderr=subprocess.STDOUT,env=child_environment())
  save(P/'admission-exit.json',{'exit':r.returncode,'epoch':time.time()});return r.returncode
 admission_environment(True)
 need((P/'execute-once-latch.json').is_file(),'shared admission/latch missing')
 latch=json.loads((P/'execute-once-latch.json').read_text())
 need(isinstance(latch.get('input_manifest_sha256'),str) and len(latch['input_manifest_sha256'])==64,'latch lacks original manifest identity')
 need(latch.get('release_sha256')==sha(P/'root-release.json'),'release changed during admission')
 target=recorded_target(latch)
 _,config=verify(P,latch['input_manifest_sha256'],target)
 need(config==CONFIG,'matrix changed after admission')
 source_preflight()
 lease=shared_lease(latch,config)
 save(P/'shared-lease.json',lease)
 need(sha(P/'registration-proof.json')==latch.get('registration_proof_sha256'),'registration proof changed')
 original=json.loads((P/'registration-proof.json').read_text())
 current=registration_proof(latch['input_manifest_sha256'],config,target)
 need(current==original,'registration changed during admission')
 registry_path=REGISTRY/(config['cells'][0]['run']+'.json')
 need(registry_path.is_file() and not registry_path.is_symlink(),'one-use registry record missing or symlinked')
 registry_record=json.loads(registry_path.read_text())
 need(registry_record.get('run')==config['cells'][0]['run'] and registry_record.get('packet')==str(P) and registry_record.get('manifest_sha256')==latch['input_manifest_sha256'] and registry_record.get('pid')==latch.get('claim_owner_pid') and registry_record.get('registration_target')==target,'one-use registry custody')
 save(P/'registration-proof-admitted.json',current)
 need(not (P/'runs').exists(),'no reused cells')
 for name in ('NS_GATES_SKIP_HOST_LOCK','NS_GATES_IGNORE_MEASUREMENT','NS_LOADGATE_ACCEPT_HIGH'):need(os.environ.get(name)!='1','no lock/load bypass '+name)
 for name in ('NS_LOADGATE_LOADAVG_CMD','NS_LOADGATE_CPUIDLE_CMD'):need(name not in os.environ,'no canonical load test hook')
 results=[]
 for cell in CONFIG['cells']:
  result=run_cell(cell);results.append(result)
  if result['status']!='observed API shape only':break
 save(P/'matrix-result.json',{'results':results,'complete_cells':len(results),'expected_cells':len(CONFIG['cells']),'scope':'no Mac OS/performance qualification; actual code path adjudication separate'})
 return 0 if len(results)==len(CONFIG['cells']) and all(r['status']=='observed API shape only' for r in results) else 2
if __name__=='__main__':raise SystemExit(main())
