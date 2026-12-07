# SPDX-License-Identifier: MIT
"""Exact host PID/start/argv checks. Darwin start token is opaque, not a clock.

API declarations mirrored from the actual installed SDK sys/resource.h RUSAGE0
and libproc.h; no fabricated header or guest memory/register access is involved.
"""
import ctypes,errno,os,signal,subprocess,time
class Refused(RuntimeError):pass
class TransientIdentity(Refused):pass
class Usage0(ctypes.Structure):
 _fields_=[('uuid',ctypes.c_ubyte*16)]+[(n,ctypes.c_uint64) for n in
  ('user','system','pkg_idle','interrupt','pageins','wired','resident','footprint','start','exit')]
assert ctypes.sizeof(Usage0)==96
lib=ctypes.CDLL('/usr/lib/libproc.dylib',use_errno=True)
lib.proc_pid_rusage.argtypes=[ctypes.c_int,ctypes.c_int,ctypes.c_void_p];lib.proc_pid_rusage.restype=ctypes.c_int
lib.proc_pidpath.argtypes=[ctypes.c_int,ctypes.c_void_p,ctypes.c_uint32];lib.proc_pidpath.restype=ctypes.c_int
lib.proc_listchildpids.argtypes=[ctypes.c_int,ctypes.c_void_p,ctypes.c_int];lib.proc_listchildpids.restype=ctypes.c_int

def snapshot(pid):
 if type(pid) is not int or pid<=1:raise Refused('positive non-system PID required')
 u=Usage0()
 ctypes.set_errno(0)
 if lib.proc_pid_rusage(pid,0,ctypes.byref(u))!=0:
  if ctypes.get_errno()==errno.ESRCH:return None
  raise Refused('kernel birth identity unavailable errno='+str(ctypes.get_errno()))
 buf=ctypes.create_string_buffer(4096)
 ctypes.set_errno(0)
 if lib.proc_pidpath(pid,buf,len(buf))<=0:
  if ctypes.get_errno()==errno.ESRCH:return None
  raise Refused('actual executable path unavailable errno='+str(ctypes.get_errno()))
 result=subprocess.run(['/bin/ps','-ww','-p',str(pid),'-o','uid=,ppid=,stat=,command='],capture_output=True,text=True,timeout=.5)
 if result.returncode or not result.stdout.strip():
  probe=Usage0();ctypes.set_errno(0)
  if lib.proc_pid_rusage(pid,0,ctypes.byref(probe))!=0 and ctypes.get_errno()==errno.ESRCH:return None
  raise Refused('actual ps identity unavailable; not evidence of death')
 after=Usage0()
 ctypes.set_errno(0)
 if lib.proc_pid_rusage(pid,0,ctypes.byref(after))!=0:
  if ctypes.get_errno()==errno.ESRCH:return None
  raise Refused('second kernel identity unavailable')
 # Rusage/path/ps are separate kernel reads: discard an exec-transition sample
 # rather than combining the parent's UUID with the child's final argv.
 if u.start!=after.start or bytes(u.uuid)!=bytes(after.uuid):raise TransientIdentity('exec crossed identity reads')
 fields=result.stdout.strip().split(None,3)
 if len(fields)!=4 or not u.start:raise Refused('incomplete actual PID identity')
 return {'pid':pid,'start_token':int(u.start),'executable_uuid':bytes(u.uuid).hex(),
         'executable_path':buf.value.decode(),'uid':int(fields[0]),'ppid':int(fields[1]),'state':fields[2],'argv':fields[3]}

def settled(pid,timeout=1,predicate=None):
 deadline=time.monotonic()+timeout;prior=None;u=Usage0()
 if lib.proc_pid_rusage(pid,0,ctypes.byref(u))!=0 or not u.start:raise Refused('initial kernel birth unavailable')
 birth=int(u.start)
 while time.monotonic()<deadline:
  try:actual=snapshot(pid)
  except TransientIdentity:actual=None
  if actual is not None:
   if birth is None:birth=actual['start_token']
   if actual['start_token']!=birth:raise Refused('birth changed during identity stabilization')
   keys=('pid','start_token','executable_uuid','executable_path','uid','argv')
   if prior and all(actual[k]==prior[k] for k in keys) and (predicate is None or predicate(actual)):return actual
   prior=actual
  time.sleep(.01)
 raise Refused('bounded initial PID identity stabilization failed')

def verify(expected,live=True):
 actual=snapshot(expected['pid'])
 if actual is None:return None
 for key in ('pid','start_token','executable_uuid','executable_path','uid'):
  if actual[key]!=expected[key]:raise Refused('PID reuse/identity mismatch: '+key)
 if not actual['state'].startswith('Z') and actual['argv']!=expected['argv']:raise Refused('actual PID argv changed')
 if actual['uid']!=os.getuid():raise Refused('PID owner mismatch')
 return None if live and actual['state'].startswith('Z') else actual

def children(parent):
 if verify(parent) is None:return []
 buf=(ctypes.c_int*512)();count=lib.proc_listchildpids(parent['pid'],buf,ctypes.sizeof(buf))
 if count<0 or count>=len(buf):raise Refused('child inventory unavailable/overflow')
 result=[]
 for pid in buf[:count]:
  if pid<=1:continue
  try:child=snapshot(pid)
  except TransientIdentity:continue
  if child is not None and child['ppid']==parent['pid'] and child['uid']==parent['uid']:
   # Revalidate parent birth after the query; ancestry is admitted only while
   # the exact parent is still ours. Later reparenting does not reset identity.
   if verify(parent) is None:raise Refused('parent vanished during child admission')
   result.append(child)
 return result

def send(expected,sig):
 if sig not in (signal.SIGTERM,signal.SIGKILL):raise Refused('only bounded TERM/KILL allowed')
 if verify(expected) is None:return False
 # The check immediately precedes the PID-specific syscall. Darwin has no
 # pidfd here; this is checked identity, not a claimed atomic check+signal API.
 os.kill(expected['pid'],sig);return True
