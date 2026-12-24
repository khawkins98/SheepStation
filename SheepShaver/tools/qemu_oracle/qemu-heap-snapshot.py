#!/usr/bin/env python3
# qemu-heap-snapshot.py -- QEMU-reference half of the HEAVY<->QEMU MemMgr differential harness.
#
# Captures the Memory-Manager / heap low-mem state of a real QEMU 9.0.1 boot at two kinds of
# landmark, and emits the structured snapshot the comparator (tools/heap-diff.py, spec S1) diffs
# against HEAVY. Spec: docs/archive/2026-07/planning/newsheep/2026-07-09-heavy-qemu-differential-harness-spec.md.
#
# WHY TWO CAPTURE MODES (and NOT a breakpoint on InitZone 0x50000674):
#   The InitZone/StartBoot landmarks (0x5000xxxx) are 68k ROM instructions. On QEMU they execute
#   inside the ROM's software 68k emulator (PPC code); the PPC CPU never fetches 0xffc00674 as an
#   instruction, so a gdbstub hardware breakpoint there NEVER fires. Substitutes:
#     --monitor SOCK          : CPU-halted memory snapshot (monitor 'stop' first for coherence --
#                               reads of a RUNNING target flap). Gives the steady/post-boot zone.
#     --gdb [PC_hex]          : gdbstub breakpoint on a PPC ROM landmark (default the pre-mount CFM
#                               connect worker 0xffce2544 = SS 0x500e2544) -> a coherent PRE-MOUNT read.
#
# LAUNCH (monitor + gdbstub):
#   qemu-system-ppc -M mac99 -m 512 -drive file=/tmp/qemu-rig-cd_test_901.iso,format=raw,media=cdrom \
#     -boot d -display none -monitor unix:/tmp/qr.sock,server,nowait -s [-S] &
#   python3 qemu-heap-snapshot.py --monitor /tmp/qr.sock          # after ~8s boot
#   python3 qemu-heap-snapshot.py --gdb 0xffce2544                # fresh -S boot, pre-mount read
#
# Zone header offset map (confirmed on 9.0.1 SysZone @0x2800):
#   +0x00 bkLim  +0x08 alloc/hFstFree  +0x0c zcbFree  +0x10 gzProc  +0x20 free-list head
import sys, subprocess, re, socket, json

LOWMEM = {"SysZone":0x2a6,"TheZone":0x118,"MemTop":0x10c,"ApplZone":0x2aa,
          "UTableBase":0x11c,"LineF":0x120,"GZRootHnd":0x114,"ApplLimit":0x130,"Ticks":0x16a}
ZONE_OFF = {0x0:"bkLim",0x8:"alloc/hFstFree",0xc:"zcbFree",0x10:"gzProc",
            0x14:"+0x14",0x18:"+0x18",0x1c:"+0x1c",0x20:"free-head",0x24:"+0x24"}

# ---- monitor backend ----
def mon_read(sock, addr, mon="SheepShaver/tools/qemu-mon.py"):
    out = subprocess.run(["python3", mon, "--sock", sock, "x /1wx 0x%x"%addr],
                         capture_output=True, text=True, timeout=30).stdout
    for line in out.splitlines():
        if ':' in line:
            m = re.findall(r'0x([0-9a-fA-F]{8})', line.split(':',1)[1])
            if m: return int(m[0],16)
    return None

def mon_stop(sock, mon="SheepShaver/tools/qemu-mon.py"):
    subprocess.run(["python3", mon, "--sock", sock, "stop"], capture_output=True, timeout=30)
def mon_cont(sock, mon="SheepShaver/tools/qemu-mon.py"):
    subprocess.run(["python3", mon, "--sock", sock, "cont"], capture_output=True, timeout=30)

# ---- gdbstub (RSP) backend ----
class RSP:
    def __init__(s,host='127.0.0.1',port=1234):
        s.s=socket.create_connection((host,port),timeout=30); s.s.settimeout(30)
    def _ck(s,d): return sum(d.encode())&0xff
    def send(s,c):
        p='$%s#%02x'%(c,s._ck(c)); s.s.sendall(p.encode())
        while True:
            ch=s.s.recv(1)
            if ch==b'+':break
            if ch==b'-':s.s.sendall(p.encode())
            if ch==b'':raise EOFError
    def recv(s):
        b=b''
        while True:
            c=s.s.recv(4096)
            if c==b'':raise EOFError
            b+=c
            if b'#' in b and len(b)>=b.index(b'#')+3:break
        s.s.sendall(b'+'); st=b.index(b'$'); en=b.index(b'#',st)
        return b[st+1:en].decode(errors='replace')
    def cmd(s,c): s.send(c); return s.recv()
def rsp_read(r, addr):
    resp=r.cmd("m%x,4"%addr)
    try: return int.from_bytes(bytes.fromhex(resp),'big')
    except: return None

def snapshot(reader):
    snap={"lowmem":{}, "syszone_header":{}}
    for nm,a in LOWMEM.items():
        v=reader(a); snap["lowmem"][nm]="0x%08x"%v if v is not None else None
    sz=reader(0x2a6)
    if sz and 0<sz<0x40000000:
        snap["syszone_ptr"]="0x%08x"%sz
        for off,nm in sorted(ZONE_OFF.items()):
            v=reader(sz+off); snap["syszone_header"]["+0x%02x %s"%(off,nm)]="0x%08x"%v if v is not None else None
    return snap

if __name__=="__main__":
    if "--gdb" in sys.argv:
        i=sys.argv.index("--gdb")
        pc=int(sys.argv[i+1],16) if len(sys.argv)>i+1 and sys.argv[i+1].startswith("0x") else 0xffce2544
        r=RSP(); r.cmd("qSupported:multiprocess+"); r.cmd("Z1,%x,4"%pc)
        r.s.settimeout(120); r.cmd("c")
        print("# gdbstub halt at pc=0x%08x (pre-mount PPC landmark)"%pc)
        print(json.dumps(snapshot(lambda a: rsp_read(r,a)), indent=2))
    elif "--monitor" in sys.argv:
        i=sys.argv.index("--monitor"); sock=sys.argv[i+1]
        mon_stop(sock)
        print("# monitor snapshot (CPU stopped) via %s"%sock)
        try: print(json.dumps(snapshot(lambda a: mon_read(sock,a)), indent=2))
        finally: mon_cont(sock)
    else:
        print(__doc__)
