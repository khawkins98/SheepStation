---
name: Compatibility report
about: Report guest software or game compatibility on SheepStation / Mac OS 9.2.2
title: "compat: "
labels: compatibility
---

<!-- Five-tier verdict model (`Perfect` / `Playable` / `Ingame` / `Intro` / `Nothing`)
     follows the established emulator compatibility taxonomy used by
     `dolphin-emu/dolphin` and `wiki.rpcs3.net`.
     Do NOT upload or attach proprietary Mac OS ROMs, installers, or software images. -->

## Compatibility verdict

Select **one** tier (`Perfect` / `Playable` / `Ingame` / `Intro` / `Nothing`):

- [ ] **Perfect** — Boots, runs, renders, plays audio, saves, and quits/shuts down without regressions
- [ ] **Playable** — Completes primary functionality/gameplay with only minor visual, audio, or timing glitches
- [ ] **Ingame** — Reaches interactive UI or gameplay, but crashes, hangs, or has major defects blocking normal use
- [ ] **Intro** — Launches to splash, title screen, or menus, then fails before interactive use
- [ ] **Nothing** — Fails to launch, freezes on launch, or crashes before any intro/UI appears

## Pinned host & emulator build

- **Mac model & Apple Silicon chip:** <!-- e.g., MacBook Pro M2 Pro, Mac mini M1 -->
- **macOS version:** <!-- e.g., macOS 26.2 (`sw_vers`) -->
- **SheepStation version / build SHA:** <!-- pinned release version or `git rev-parse --short HEAD` -->
- **Launch path:**
  - [ ] SheepStation release app
  - [ ] SheepStation development build (`pnpm dev` / `pnpm build`)
  - [ ] Standalone `SheepShaver/tools/sheep boot` or `./SheepShaver`

## Guest machine configuration

- **ROM:** <!-- `v02.28` (Universal Mac OS 9.2.2, default) — note explicitly if non-default -->
- **Mac OS version:** <!-- e.g., Mac OS 9.2.2 (`osVersion=0x0922`) -->
- **Mac Memory (RAM):** <!-- e.g., 64 / 128 / 256 / 512 / 768 / 1024 MB -->
- **Virtual Memory (VM) state:**
  - [ ] Guest-controlled (`Follow Mac OS`, `NS_M18_GUEST_VM_OFF=0` / default) — guest VM **On** / **Off**
  - [ ] Hybrid / VM Off (`NS_M18_GUEST_VM_OFF=1`)
- **GPU mode:**
  - [ ] SheepStation Display (default), Hosted OpenGL Preview off
  - [ ] SheepStation Display with Hosted OpenGL Preview on
  - [ ] ATI Rage 128 Pro Ps (PM4 — Metal / Automatic)
  - [ ] ATI Rage 128 Pro Ps (PM4 — CPU-only host renderer)
  - [ ] Standard Display (SW)
  - [ ] ATI Radeon R100
- **Audio backend:**
  - [ ] SDL3 (default)
  - [ ] Disabled (`nosound true`)
  - **Audio diagnostic flags (if any):** <!-- e.g., `NS_M18_AUDIO_REFILL=0`, `NS_M18_AUDIO_NATIVE_PASSTHROUGH=1` -->
- **Networking / other non-default prefs:** <!-- e.g., `ether slirp`, `ether vde`, `fastappletalk false`, `New Classic` -->

## Guest media identity

> **Never upload proprietary media, disk images, or Apple ROMs.** Provide identifying metadata only.

- **Title & version:** <!-- e.g., App / Game Name 1.2.3 -->
- **Publisher / developer & year:**
- **Media format & origin:** <!-- e.g., read-only 2048-byte ISO, installed HFS+ disk, StuffIt archive (name format/edition; do not attach copyrighted files) -->
- **SHA-256 / size / catalogue ID (if known):**

## Observed behavior & reproduction

- **What works:**
- **What fails (exact symptom, crash, hang, or visual/audio defect):**
- **Steps to reproduce:**
  1.
  2.
  3.

## Diagnostics (`[POWER-RECEIPT]`, `$AF0`, console snippets)

Include relevant diagnostic lines from `last_run.log` / `boot.log` (review for personal paths before sharing):

- [ ] `[ARCHITECTURE]` and `[VM-STATE]` (`policy=...`, `state=...`)
- [ ] `[SYSV]` (e.g., `osVersion=0x0922`)
- [ ] `$AF0` (`DSErrCode`, e.g., `000a` `dsLineFErr`, `0002` `dsAddressErr`) or `[UI-AUTH]` sample
- [ ] `[POWER-RECEIPT]` lines (if shutdown or MicroBug stall occurred)
- [ ] Console / trailing emulator log snippets (`[AUDIO-OUT]`, `[ATI-*]`, `[SHEEPSSL]`, etc.)

```text
<!-- Paste [ARCHITECTURE], [VM-STATE], [SYSV], $AF0, [POWER-RECEIPT], and trailing console snippets here -->
```
