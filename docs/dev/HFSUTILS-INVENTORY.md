# hfsutils scope after writable-volume HFS+ migration

SheepStation Work Disks, managed Exchange Disks (`#3534`), writable Library copies, quick drop,
hand-over, put-back, and `sheep stage` use macOS-native exclusive HFS+ mounts through
`SheepShaver/tools/native-hfsplus.py`, not hfsutils. This product path is macOS-only.

Remaining hfsutils callers are out of scope for [#1018](https://github.com/khawkins98/NewSheep/issues/1018):

- diagnostic and oracle media preparation: `qemu-rig.sh`, `ss-rage128ps-game-census.py`,
  `run_newworld_workload.py`, and `run_modifier_fidelity.py`;
- benchmark/test-fixture preparation and inspection under `SheepShaver/e2e/` and `tools/test_*`;
- legacy HFS-only operator utilities: `install-hfs-tree.py` and
  `docs/dev/HOST-SIDE-MAC-SOFTWARE-INSTALL.md`.

These paths still explicitly use HFS Standard. hfsutils is not globally retired.
