---
name: Bug report
about: Report a problem running SheepStation or Mac OS 9.2.2
title: "bug: "
labels: bug
---

<!-- If you are filing an internal engineering task or chore, use "Development work" instead.
     Before reporting a Mac OS 9.2.2 setup issue, you may also want to check:
     - Known issues: docs/RELEASE-NOTES.md
     - Common questions: docs/FAQ.md
     - Supported installer image: docs/INSTALLER-MEDIA.md -->

> **Quick tip (SheepStation):** Choose **Help -> Create Bug Report...** (or **Actions -> Create Bug Report...** on the Mac) to generate a `bug-report-<timestamp>.zip` inside the VM folder (**Show VM Files**). It bundles environment, profile, prefs, log, graphics and inspector diagnostics plus available screenshots. SheepStation masks recognized host paths in the exported text. Review the entire ZIP, including screenshots, for personal information before attaching it.

## Environment

<!-- SheepStation: **Actions -> Copy Summary** copies the macOS and SheepStation versions plus this Mac's graphics and memory settings; paste it here, then add your Mac model and launch path. -->

- **Mac model & Apple Silicon chip:** <!-- e.g., MacBook Pro M2 Pro, Mac mini M1 -->
- **macOS version:** <!-- e.g., macOS 26.2 (About This Mac or `sw_vers`) -->
- **SheepStation version / build SHA:** <!-- e.g., v1.0.0-rc.4 release zip, or `git rev-parse --short HEAD` if built from source; recorded in `environment.txt` -->
- **Launch path:**
  - [ ] SheepStation release app (built-in engine)
  - [ ] SheepStation development build (`pnpm dev` / `pnpm build`)
  - [ ] Standalone `SheepShaver/tools/sheep boot` or `./SheepShaver`

## Mac OS 9.2.2 medium & configuration

- **Mac OS medium:**
  - [ ] Universal Mac OS 9.2.2 installer ISO (see [INSTALLER-MEDIA.md](../../docs/INSTALLER-MEDIA.md))
  - [ ] Fresh Mac OS 9.2.2 install created in SheepStation (disk size: `2 / 4 / 8 / 16 / 32 GiB`)
  - [ ] Imported Mac OS 9.2.2 system disk
  - [ ] Older Mac OS release (System 7.5-9.0.4 / OldWorld — name OS version and ROM)
- **Additional attached media (if any):** <!-- Work Disk, Exchange Disk, Shared Folder, CD/ISO -->
- **Mac Memory (RAM):** <!-- e.g., 64 / 128 / 256 / 512 / 768 / 1024 MB -->
- **Virtual Memory setting** (**Mac Settings -> Mac Memory -> Virtual Memory**):
  - [ ] Follow Mac OS (default)
  - [ ] On
  - [ ] Off
  - **Guest Memory control panel** (if booted): <!-- On / Off / N/A -->
- **Non-default settings (if changed):**
  - **Display:** <!-- SheepStation Display (default; say if Hosted OpenGL Preview is on) / Standard Display / ATI Rage 128 Pro / ATI Radeon R100 -->
  - **Networking:** <!-- Internet (NAT, default) / VDE Bridge / None -->
  - **System architecture:** <!-- Coherent Memory (default) / New Classic (experimental) -->

<details><summary>Prefs file (`prefs.txt`, VM `prefs`, or `~/.sheepshaver_prefs`)</summary>

```text
<!-- Paste prefs here, removing any personal paths if desired -->
```

</details>

## What happened

**Expected behavior:**

**Actual behavior:**
<!-- Describe what went wrong and include any exact alert, crash, or Mac OS bomb message. See docs/FAQ.md or docs/RELEASE-NOTES.md for known issues. -->

## Steps to reproduce

1.
2.
3.

**Reproducibility:** <!-- Always / Intermittent (e.g., 1 in 3 runs) -->

## `boot.log` attachment checklist

Prefer the **Create Bug Report...** ZIP or its exported `last_run.log`. The app
masks recognized host paths in the export. **Show VM Files** and `sheep boot` run
directories contain the original, unredacted logs. Review every attachment and
pasted excerpt for personal information before sharing it. If needed, remove
those details from the copy you share and include the diagnostic lines below.

- [ ] Attached a reviewed `bug-report-*.zip`, log, or relevant excerpts
- [ ] Included `[ARCHITECTURE]` line from the log (shows memory architecture, ROM family, and `vm=on|off`)
- [ ] Included `[VM-STATE]` lines (`policy=...` and `state=...`)
- [ ] Included `[SYSV]` line (e.g., `osVersion=0x0922`)
- [ ] Included `CONFIG-FP`, `[JIT-FASTPATH]`, `[RPC]`, `[SDL3]`, `DSErr`, or error lines near the end of the log (if present)

<details><summary>Key `boot.log` lines (if not attaching the full file)</summary>

```text
<!-- Paste the [ARCHITECTURE], [VM-STATE], [SYSV], CONFIG-FP, and trailing error lines here -->
```

</details>
