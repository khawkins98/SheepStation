# SPDX-License-Identifier: MIT
"""Bind a canonical shared lease to the live runner ancestry on one host.

The lease owner format has no run nonce. The nonce is bound separately to the
one-use latch and claimant; this module binds the actual token inode/owner and
kernel birth identities in that claimant's ancestry. It never acquires a lease.
"""
import hashlib
import os
from pathlib import Path
import shlex
import stat

ROOT = Path('/tmp/ns-boot-shared')
PURPOSE = 'i3256-dec-api-shape'
IDENTITY_KEYS = ('pid', 'start_token', 'executable_uuid', 'executable_path', 'uid', 'argv')

def need(condition, message):
    if not condition:
        raise ValueError(message)

def read_token(root_fd, name):
    flags = os.O_RDONLY | getattr(os, 'O_DIRECTORY', 0) | getattr(os, 'O_NOFOLLOW', 0)
    try:
        token_fd = os.open(name, flags, dir_fd=root_fd)
    except FileNotFoundError:
        return None
    try:
        token = os.fstat(token_fd)
        need(stat.S_ISDIR(token.st_mode), 'shared token is not a directory')
        owner_fd = os.open('owner', os.O_RDONLY | getattr(os, 'O_NOFOLLOW', 0), dir_fd=token_fd)
        try:
            owner = os.fstat(owner_fd)
            need(stat.S_ISREG(owner.st_mode) and owner.st_size <= 4096, 'bad shared owner file')
            raw = os.read(owner_fd, 4097)
            need(len(raw) == owner.st_size, 'shared owner short read')
            path_owner = os.stat('owner', dir_fd=token_fd, follow_symlinks=False)
            need((owner.st_dev,owner.st_ino)==(path_owner.st_dev,path_owner.st_ino), 'shared owner replaced')
        finally:
            os.close(owner_fd)
        path_token = os.stat(name, dir_fd=root_fd, follow_symlinks=False)
        need((token.st_dev,token.st_ino)==(path_token.st_dev,path_token.st_ino), 'shared token replaced')
        fields = {}
        for line in raw.decode('ascii').splitlines():
            key, value = line.split('=', 1)
            need(key not in fields, 'duplicate shared owner field')
            fields[key] = value
        return {'path': name, 'device': token.st_dev, 'inode': token.st_ino,
                'owner_device': owner.st_dev, 'owner_inode': owner.st_ino,
                'owner_sha256': hashlib.sha256(raw).hexdigest(), 'fields': fields}
    finally:
        os.close(token_fd)

def inspect(root, current_pid, claimant, run, script, snapshot):
    """Pure custody logic with injectable snapshots for offline tests only."""
    need(isinstance(claimant,dict) and claimant.get('pid',0)>1, 'claimant identity missing')
    chain=[];seen=set();pid=current_pid
    for _ in range(64):
        need(pid>1 and pid not in seen, 'claimant not in bounded live ancestry')
        seen.add(pid);item=snapshot(pid)
        need(item is not None and item.get('uid')==os.getuid() and
             item.get('start_token') and not item.get('state','Z').startswith('Z'),
             'ancestor identity unavailable')
        chain.append(item)
        if pid == claimant['pid']:break
        pid=item['ppid']
    need(chain[-1]['pid']==claimant['pid'], 'claimant is not ancestor')
    need(all(chain[-1].get(k)==claimant.get(k) for k in IDENTITY_KEYS), 'claimant birth or executable changed')
    root_fd=os.open(root,os.O_RDONLY | getattr(os,'O_DIRECTORY',0) | getattr(os,'O_NOFOLLOW',0))
    try:
        root_stat=os.fstat(root_fd)
        candidates=[]
        for i in range(3):
            token=read_token(root_fd,'token'+str(i))
            if token is None:continue
            fields=token['fields']
            if fields.get('mode')!='shared' or fields.get('purpose')!=PURPOSE:continue
            try:owner=int(fields.get('pid',''))
            except ValueError:continue
            matches=[(index,item) for index,item in enumerate(chain) if item['pid']==owner]
            if not matches:continue
            index,item=matches[0]
            need(0<index<len(chain)-1, 'lease owner must lie between child and claimant')
            argv=shlex.split(item['argv'])
            need(str(script) in argv and 'shared' in argv and PURPOSE in argv,
                 'lease ancestor is not the canonical shared command')
            need(bool(fields.get('started')), 'shared owner start missing')
            token['owner_identity']={key:item[key] for key in IDENTITY_KEYS}
            token['owner_identity']['ppid']=item['ppid']
            candidates.append(token)
        need(len(candidates)==1, 'no unique canonical shared lease ancestor')
        root_now=os.stat(root,follow_symlinks=False)
        need((root_stat.st_dev,root_stat.st_ino)==(root_now.st_dev,root_now.st_ino),'shared root replaced')
    finally:
        os.close(root_fd)
    # Re-read every ancestor to avoid stitching together a departed/reused PID
    # with a different observed parent. No atomic pidfd guarantee is claimed.
    for old in chain:
        now=snapshot(old['pid'])
        need(now is not None and not now.get('state','Z').startswith('Z') and
             all(now.get(k)==old.get(k) for k in IDENTITY_KEYS+('ppid',)), 'ancestor changed during lease read')
    result=candidates[0]
    result['root_device']=root_stat.st_dev;result['root_inode']=root_stat.st_ino
    result['run']=run;result['claimant']={k:claimant[k] for k in IDENTITY_KEYS}
    return result
