#!/usr/bin/env python3
"""Read the guest's Virtual Memory on/off record off a Mac OS 9 boot medium (read-only).

Mac OS 9.2.1 stores the Memory control panel's Virtual Memory decision ON THE BOOT VOLUME,
not in PRAM: `System Folder:Preferences:System Preferences`, resource fork, resource
`'vm  '` id 0, 38 bytes:

    +0  word   0
    +2  word   flags     bit0 = VM ON, bit1 = size-was-set (observed 0x0001 on / 0x0002 off)
    +4  long   VM size in bytes (0 = default, physical + 1 MB)
    +8  byte   (unknown, 0 observed)
    +9  Str27  backing volume name

(Receipt: #1151 ADVISOR FABLE-E, QEMU mac99 + the same 9.2.1 System, Memory panel Off vs On,
guest Shut Down, `cmp -l` of the clone vs source -- docs/newworld-boot/I1151-VM-MEDIUM-SEPARATION.md.)
The record is what trap A074 #$10/#$11 reads and writes and what ptch 420's StartVM consults.

This tool NEVER mounts or writes the image (hmount writes the wrapper MDB even for a listing).
It parses the APM, the HFS wrapper MDB, the embedded HFS+ volume header and catalog B-tree, and
prints the record if present. A missing record (or a zero-filled fork, as on a dirty medium) means
the guest will take its default -- VM ON -- and the tool says so explicitly rather than guessing.

Usage:
    python3 SheepShaver/tools/vm-pref-record.py IMAGE.dsk [--json]
Exit 0 = record read; 3 = no record (default applies); 2 = not an APM/HFS+-in-wrapper image.
"""
import json
import struct
import sys


def rd(f, off, n):
    f.seek(off)
    return f.read(n)


def fork(b):
    lsz, = struct.unpack('>Q', b[:8])
    ext = [struct.unpack('>II', b[16 + i * 8:24 + i * 8]) for i in range(8)]
    return lsz, [e for e in ext if e[1]]


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    path = argv[1]
    as_json = '--json' in argv
    f = open(path, 'rb')
    # APM: find the first Apple_HFS partition
    pstart = None
    for i in range(1, 64):
        pm = rd(f, i * 512, 512)
        if pm[:2] != b'PM':
            break
        typ = pm[48:80].split(b'\0')[0]
        if typ in (b'Apple_HFS', b'Apple_HFSX'):
            pstart = struct.unpack('>I', pm[8:12])[0]
            break
    if pstart is None:
        print('not an APM image with an Apple_HFS partition', file=sys.stderr)
        return 2
    mdb = rd(f, pstart * 512 + 1024, 512)
    if mdb[:2] == b'BD' and mdb[0x7c:0x7e] == b'H+':
        al_blk = struct.unpack('>I', mdb[20:24])[0]
        al_st = struct.unpack('>H', mdb[28:30])[0]
        es = struct.unpack('>H', mdb[0x7e:0x80])[0]
        embed_sec = pstart + al_st + (es * al_blk) // 512
    elif mdb[:2] == b'H+':
        embed_sec = pstart
    else:
        print('volume is not HFS+ (plain HFS media are not handled by this tool)', file=sys.stderr)
        return 2
    vh = rd(f, embed_sec * 512 + 1024, 512)
    bs = struct.unpack('>I', vh[40:44])[0]
    spb = bs // 512
    cat = fork(vh[272:352])

    def blk2sec(b):
        return embed_sec + b * spb

    catdata = b''.join(rd(f, blk2sec(st) * 512, cnt * bs) for st, cnt in cat[1])
    nodesize = struct.unpack('>H', catdata[32:34])[0]
    folders = {}
    files = []
    for n in range(len(catdata) // nodesize):
        node = catdata[n * nodesize:(n + 1) * nodesize]
        if node[8] != 0xff:
            continue
        nrec = struct.unpack('>H', node[10:12])[0]
        offs = [struct.unpack('>H', node[nodesize - 2 * (i + 1):nodesize - 2 * i])[0] for i in range(nrec + 1)]
        for i in range(nrec):
            r = node[offs[i]:offs[i + 1]]
            kl = struct.unpack('>H', r[:2])[0]
            parent = struct.unpack('>I', r[2:6])[0]
            nl = struct.unpack('>H', r[6:8])[0]
            name = r[8:8 + nl * 2].decode('utf-16-be', 'replace')
            data = r[2 + kl:]
            rt = struct.unpack('>H', data[:2])[0]
            if rt == 1:
                folders[struct.unpack('>I', data[8:12])[0]] = (parent, name)
            elif rt == 2:
                files.append((parent, name, fork(data[168:248])))

    def path_of(parent, name):
        p = [name]
        while parent in folders and parent != 1:
            parent, nm = folders[parent]
            p.append(nm)
        return ':'.join(reversed(p))

    hits = [(path_of(pa, nm), rf) for pa, nm, rf in files
            if nm == 'System Preferences' and path_of(pa, nm).endswith(':System Folder:Preferences:System Preferences')]
    if not hits:
        print('no System Folder:Preferences:System Preferences on the volume -> guest default (VM ON)')
        return 3
    p, rf = hits[0]
    raw = b''.join(rd(f, blk2sec(st) * 512, cnt * bs) for st, cnt in rf[1])[:rf[0]]
    out = {'image': path, 'file': p, 'rsrc_len': rf[0]}
    try:
        dataoff, mapoff, datalen, maplen = struct.unpack('>IIII', raw[:16])
        m = raw[mapoff:mapoff + maplen]
        tlo = struct.unpack('>H', m[24:26])[0]
        tl = m[tlo:]
        nt = struct.unpack('>H', tl[:2])[0] + 1
        rec = None
        for i in range(nt):
            e = tl[2 + i * 8:2 + i * 8 + 8]
            t = e[:4]
            n = struct.unpack('>H', e[4:6])[0] + 1
            ro = struct.unpack('>H', e[6:8])[0]
            for j in range(n):
                r = m[tlo + ro + j * 12:tlo + ro + j * 12 + 12]
                rid = struct.unpack('>h', r[:2])[0]
                do = struct.unpack('>I', b'\0' + r[5:8])[0]
                ln = struct.unpack('>I', raw[dataoff + do:dataoff + do + 4])[0]
                if t == b'vm  ' and rid == 0:
                    rec = raw[dataoff + do + 4:dataoff + do + 4 + ln]
    except Exception as exc:  # zero-filled or truncated fork
        rec = None
        out['note'] = f'resource fork has no parseable map ({exc}); the guest sees NO record'
    if rec is None or len(rec) < 10:
        out.update({'vm_record': None, 'vm_on': None,
                    'verdict': 'NO RECORD -> guest default applies (VM ON when the System has ptch 420)'})
        print(json.dumps(out) if as_json else out['verdict'] + f"  [{p}, rsrc {rf[0]} B]" + ('  ' + out.get('note', '')))
        return 3
    flags = struct.unpack('>H', rec[2:4])[0]
    size = struct.unpack('>I', rec[4:8])[0]
    name = rec[10:10 + rec[9]].decode('mac-roman', 'replace')
    out.update({'vm_record': rec.hex(), 'flags': flags, 'vm_on': bool(flags & 1),
                'size_bytes': size, 'backing_volume': name,
                'verdict': f"VM {'ON' if flags & 1 else 'OFF'} (flags=0x{flags:04x}, size={size} = {'default' if size == 0 else str(size // 2**20) + ' MB'}, volume='{name}')"})
    print(json.dumps(out) if as_json else out['verdict'] + f"  [{p}]")
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
