# SPDX-License-Identifier: MIT
"""Own/reap exactly one QEMU child, independently of the supervising runner."""
import json,pathlib,resource,subprocess,sys,time,traceback
out=pathlib.Path(sys.argv[1]);command=json.loads(sys.argv[2]);process=None;started=time.time();origin=time.monotonic();actions=[];method='launch-failed';error=None

def save(name,value):
 path=out/name;temporary=path.with_suffix(path.suffix+'.tmp')
 with open(temporary,'x') as f:json.dump(value,f,indent=2);f.write('\n');f.flush()
 temporary.replace(path)
def limits():
 # Asset-free only: no writable disks. This is forbidden for media boots.
 resource.setrlimit(resource.RLIMIT_FSIZE,(2097152,2097152))
try:
 with open(out/'qemu.log','x') as log:
  process=subprocess.Popen(command,stdin=subprocess.DEVNULL,stdout=log,stderr=subprocess.STDOUT,preexec_fn=limits)
  method='normal-child-exit'
  save('launch.json',{'command':command,'pid':process.pid,'guard_pid':__import__('os').getpid(),'epoch':started,'source':'guard owns the Popen child; no PID-file signal authority','output_limit_bytes_per_file':2097152})
  while process.poll() is None and time.monotonic()-origin<18 and not (out/'stop-request.json').exists():time.sleep(0.005)
  if process.poll() is None:
   method='requested-TERM' if (out/'stop-request.json').exists() else 'deadline-TERM'
   actions.append({'action':'TERM exact Popen child','epoch':time.time()});process.terminate()
   try:process.wait(timeout=1)
   except subprocess.TimeoutExpired:
    method='deadline-KILL';actions.append({'action':'KILL exact Popen child','epoch':time.time()});process.kill();process.wait(timeout=1)
  else:process.wait()
except BaseException as caught:
 error={'error':str(caught),'traceback':traceback.format_exc()}
finally:
 if process is not None and process.poll() is None:
  method='guard-error-TERM';actions.append({'action':'TERM exact Popen child','epoch':time.time()});process.terminate()
  try:process.wait(timeout=1)
  except subprocess.TimeoutExpired:method='guard-error-KILL';actions.append({'action':'KILL exact Popen child','epoch':time.time()});process.kill();process.wait(timeout=1)
 save('finalization.json',{'pid':process.pid if process else None,'guard_pid':__import__('os').getpid(),'method':method,'reaped':process is not None and process.poll() is not None,'returncode':process.returncode if process else None,'epoch':time.time(),'elapsed_monotonic_s':time.monotonic()-origin,'watchdog_actions':actions,'guard_error':error})
