# The optical driver is loaded once, at boot, from the medium

> Measured 2026-08-15 on `feat/hle-disk-driver` while gating [#1012](https://github.com/khawkins98/NewSheep/issues/1012). Filed here
> because the next person will hit it from a different direction — a disc gate, a
> Software Library test, or an exchange-disk experiment — and the symptom looks
> like a broken insert rather than a missing driver.

## The finding

**A packet (ATAPI) device that is EMPTY when the guest boots never acquires a
drive queue element, and nothing polls it afterwards. A disc inserted into it at
runtime is therefore invisible to the guest, no matter how correctly the insert
applies at the device layer.**

The driver for the optical device is loaded **once, at boot, from the medium's
own partition map**. No medium at boot means no driver; no driver means no DQE,
no polling, and no mount.

This is the same shape [#1009](https://github.com/khawkins98/NewSheep/issues/1009)'s runtime-attach spike measured on ATA device 1
(`runtime-attach-spike.md`, run X: a medium arriving after boot was completely
invisible — 12 `diskEvt`s, 0 sectors read, `status_cmd=0`). It is not specific to
ATA, and it is not specific to that spike's driver.

## What was measured

`heavy-finder`, boot from the ATA hard disk, empty packet drive at device 1
(`NS_M18_ATAPI_DEVICE=1`), a `sheep stage` data disc inserted into the settled
guest through the shipped runtime path (`ns_runtime_optical_insert`, [#513](https://github.com/khawkins98/NewSheep/issues/513)).
`EXC-NK] FATAL = 0`. Runs `/tmp/ss-slots/slot0/runs/20260815-143244.83954` and
`…-144622.83954`.

The insert applied cleanly:

```
[ATAPI-MEDIA] inserted '…/…img' generation=1
RPC reply: {"ok":true,"present":true,"generation":1}
```

The guest never noticed. Device counters for the **whole run**:

```
[ATAPI-SHARED] packet=6 tur=2 inquiry=2 req_sense=2
               read_cap=0 read10=0 read12=0 read_toc=0 blocks_read=0
               present=1 status=0x50 sense=6/28/00
```

- `tur=2 inquiry=2` — two TEST UNIT READY and two INQUIRY, both at boot
  enumeration while the drive was empty.
- `read10=0 read12=0 read_toc=0 blocks_read=0` — **not one block read** for the
  rest of the run.
- `sense=6/28/00` — UNIT ATTENTION / not-ready-to-ready transition. The
  media-changed condition the device raised, **never collected**, because nothing
  ever asked again.

And in the guest's own drive queue, walked ten times over 180 s:

```
[DISK-CLASSIC] coexist9 dqe#0 drive=8 refnum=-54 …   Apple ATA boot disk
[DISK-CLASSIC] coexist9 dqe#1 drive=1 refnum=-63 …   ExtFS
[DISK-CLASSIC] coexist9 dqe#2 drive=2 refnum=-96 …   HLE .Disk volume
[DISK-CLASSIC] coexist9 dqe#3 drive=3 refnum=-96 …   HLE .Disk volume
```

**No entry for the optical device, before or after the insert.**

## The contrast that names the cause

Same profile, same emulator, same gate — but with a disc present **at launch**:

```
[DISK-CLASSIC] pre-install dqe#0 drive=4 refnum=-53 inPlace=8 blocks=1184661
```

A DQE appears and the disc mounts. The only difference is whether the drive had
a medium in it when the guest booted.

## Consequences

- **`heavy-finder` cannot mount a runtime-inserted disc.** Any gate that needs
  one must either put the disc in at launch (and accept that the ROM will try to
  boot from it) or boot a full install.
- **The shipped [#513](https://github.com/khawkins98/NewSheep/issues/513) runtime insert is not broken.** It works in the product's
  packaged VM, which is a full Mac OS 9.2.2 install whose System Folder carries
  Apple's CD driver — `run_siliconsheep_optical.py` opens the inserted disc's
  window in the Finder. The difference is the guest, not the insert.
- **An insert that "succeeds" proves nothing about the guest.**
  `{"ok":true,"present":true,"generation":N}` is a statement about the device
  model. Always confirm the mount from the guest's side — a VCB or a drive queue
  entry — before believing a disc arrived.
- **`AtaSetRemovableSlaveMedia`'s `MC` bit has no reader here** either, for the
  same reason ([#1009](https://github.com/khawkins98/NewSheep/issues/1009) Q2 measured `status_cmd=0` across five boots): the guest
  never sends `GET MEDIA STATUS`, so a media-change flag nothing polls changes
  nothing.

## The control: a full install mounts the same disc, inserted the same way

Run `/tmp/ss-slots/slot0/runs/20260815-150141.2786`, `EXC-NK] FATAL = 0`. Identical
gate, identical disc, identical runtime insert — the only change is the boot
volume, a full Mac OS 9.2.2 install booted as ATA device 0 via
`sheep boot --system`. The guest's VCB queue at one instant:

```
drive 8  refnum -54  'untitled'    the ATA boot disk (the install)
drive 1  refnum -63  'Unix'        ExtFS
drive 2  refnum -95  'NS1012A'     HLE .Disk volume
drive 3  refnum -95  'NS1012B'     HLE .Disk volume
drive 4  refnum -62  'NS1012CD'    THE RUNTIME-INSERTED DISC
```

**The disc mounts.** So the insert path, the disc fixture and the device model
were all fine the whole time; the minimal boot volume was the variable.

Note `refnum -62` for the optical device here against `-53` on `heavy-finder`'s
launch-time disc: a different driver owns it, which is consistent with a full
System Folder supplying its own CD driver rather than one coming off the medium.
That is corroboration, not proof — nobody has read the unit table to name the
driver on either side.

Note also `-95` for our `.Disk` volumes against `-96` on `heavy-finder`: the
chosen refnum is the highest free unit and **is not stable across
configurations** ([#1010](https://github.com/khawkins98/NewSheep/issues/1010) concern 1). Anything that needs to find this driver must
look it up, never hardcode.

## What is NOT established

- **Which driver the full install actually uses**, by name. The refnum differs,
  which says *a* different driver owns the device; nobody has walked the unit
  table to identify it.
- **Whether a driver-bearing disc inserted at runtime would mount** on a profile
  that had no driver at boot. Every runtime insert measured here used a
  driver-free `apm-hfs-data` disc.
- **Whether any guest-side nudge would work** on such a profile — no attempt was
  made to force a re-enumeration or a bus rescan.

Related: [#1009](https://github.com/khawkins98/NewSheep/issues/1009) (runtime attach spike), [#513](https://github.com/khawkins98/NewSheep/issues/513) (runtime optical insert), [#1012](https://github.com/khawkins98/NewSheep/issues/1012)
(writable volumes, whose disc-coexistence criterion this blocked on
`heavy-finder`).
