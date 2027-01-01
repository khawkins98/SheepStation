# The Mac OS 9.2.2 installer: identity, sourcing and verification

> **Status:** Active · **Created:** 2026-10-19
> **Why this doc exists:** the supported path needs exactly one thing the project cannot ship, a
> universal Mac OS 9.2.2 installer image. This page says which image is accepted, how the tools
> check it, and where people usually get one.

SheepStation does not distribute Apple ROMs or Mac OS media, and this page links to no download.
You are responsible for having the right to use the software you supply.

The [OS 9.3 setup in development for Beta 2](../SheepStation/README.md#os-93-setup-in-development-for-beta-2)
requires the universal Mac OS 9.2.2 CD below, even when upgrading a copy of an existing
system disk. To use a 9.2.2 disk without a CD, choose **Use an existing Mac OS system disk**,
click **Continue**, then choose **Keep Mac OS 9.2.2 (Faithful)**.

## The accepted image

SheepStation, bare `sheep boot` and `make e2e` are built and CI-tested against one gold-standard
image, the logical asset `iso-922` in [`SheepShaver/tools/assets.toml`](../SheepShaver/tools/assets.toml):

| Property | Value |
|---|---|
| What it is | Bootable universal Mac OS 9.2.2 install CD image, Apple-partitioned (APM); one partition is named `Toast 5.2 HFS Builder`. Copies in circulation are commonly described as the "2002 edition". |
| Size | 607,023,104 bytes |
| MD5 | `2cfb856b1678336493301bec0a0ecdfa` |
| Staging name | `assets/macos-922-universal.iso` (repository root), or set `NS_SHEEP_ISO_922` |
| ROM inside | `Mac OS ROM`, NanoKernel v02.28 family: 2,782,462 bytes, MD5 `d69b40cf8fe0fa00c98c75dd41e888d4` (asset `rom-newworld-922`) |

**No separate ROM is needed.** The tools read the `v02.28` ROM from the installer. Other admitted
Mac OS 9.2 ROM variants — including Mac OS ROM `10.2.1` (`v02.28`, used by MacOS9Lives "Unsupported
G4s") and `v02.27` 9.2.2 discs (`9.0.1` / `8.8.1`, via `sheep boot --optical` or manual ROM
selection) — appear to work just as well for booting, though the universal 9.2.2 image above remains
the gold standard tested end-to-end (full `Mac OS Install`, native NVRAM, and VM-on). See
[`SUPPORTED-ROMS.md`](newworld-boot/SUPPORTED-ROMS.md) for the exact admitted ROM table.

### Localized and other Mac OS 9 installers (and the driver-update correction)

Localized Mac OS 9.2.2 installer discs (including Japanese Shift-JIS and Traditional Chinese Big5
volumes) are accepted automatically by SheepStation's Setup Assistant.

The emulator also corrects a timing bug in Apple's English installer that otherwise leaves many
installs stuck at "Updating Apple hard disk drivers"
([handbook](../SheepShaver/docs/USER-HANDBOOK.md#troubleshooting)). It recognises the installer by
its exact code, which is identical on the accepted image and the US Mac OS 9.0.4, 9.1 and 9.2.1
installers; only the accepted universal image has been installed with it. A localized or
machine-specific disc with a different installer binary gets no automatic correction and can pause
there — if it sticks past one minute, stop the Mac, start the installer again, open **Options…** on
the final **Install Macintosh Software** screen, and uncheck **Update Apple Hard Disk Drivers**
([coverage table](../SheepShaver/docs/DIAGNOSTICS.md#installer-psn-publish-ns_nw_installer_psn_fix-3245)).

## How the tools check it

There are two different checks.

- **`sheep doctor` checks the image file.** It resolves `iso-922` and compares the size. The MD5 is
  also compared under `sheep doctor --deep`, and always under `sheep doctor --require golden`
  (the golden journey's readiness check). A wrong file is reported with its remedy.
- **SheepStation and `sheep boot` check the ROM inside the media.** They read the `Mac OS ROM`
  file from the installer's HFS volume and admit it only if its size and MD5 match an admitted
  identity. Automatic selection admits only the v02.28 family above. A different image that
  carries the same ROM can therefore boot in the app while still failing doctor's file check.
  `sheep doctor` reports this ROM check as `media-rom`.

To check a candidate image yourself, from `SheepShaver/`:

```sh
md5 /path/to/candidate.iso                      # expect 2cfb856b1678336493301bec0a0ecdfa
tools/core/rom-from-media.py --media /path/to/candidate.iso --info   # reports the ROM's identity
```

## Where to get it

Apple released Mac OS 9.2.2 in December 2001 as a free update for Mac OS 9.2.1 and no longer
offers its installers.

Images described as the **Mac OS 9.2.2 Universal** install CD are commonly found on community
software-preservation archives, for example the
[Internet Archive](https://archive.org) and
[Macintosh Repository](https://www.macintoshrepository.org). The project has not verified any
particular download. Uploads of the same disc can differ byte for byte, so **check the MD5
above before use**, or at least confirm the ROM identity with `rom-from-media.py --info`.

Watch for compressed downloads and modified community builds:

- **Compressed archives (`.zip`, `.7z`, `.rar`, `.sit`, etc.):** Extract the archive first and
  select the `.iso`, `.toast`, `.cdr`, or `.dmg` image inside. SheepStation refuses compressed
  archives with a reminder to unpack them.
- **Modified community builds:** The **MacOS9Lives "Unsupported G4s"** 9.2.2 image carries Mac OS
  ROM `10.2.1` (MD5 `9dfbd3d5e43706ae44dfde03dd4ad6a0`), which shares the exact `v02.28` NanoKernel
  and is admitted for booting, **but** it installs via Drive Setup + Apple Software Restore rather
  than `Mac OS Install` and is not the pinned golden-path image. Other modified builds carrying
  unrecognized ROMs are refused by automatic ROM selection.

Whether a particular copy is licensed for your use depends on where it came from; that
judgement is yours. The project takes no position on any third-party site.

## Imaging your own CD

If you own a physical Mac OS 9.2.2 install CD, image it on the host:

```sh
diskutil list                                   # find the CD, e.g. /dev/disk4
diskutil unmountDisk /dev/disk4
hdiutil create -srcdevice /dev/disk4 -format UDTO -o ~/macos922   # writes ~/macos922.cdr
mv ~/macos922.cdr ~/macos922.iso
diskutil eject /dev/disk4
```

`UDTO` is a raw CD master, which is the layout the accepted image has. A disc other than the
universal installer, such as a machine-specific restore CD, will have a different MD5 and may
carry a different ROM. Run `rom-from-media.py --info` on the result and `sheep doctor` to see
whether it is admitted. An image that is not the accepted one is not a supported configuration,
even if it boots.

## Staging it

Copy or symlink the image to `assets/macos-922-universal.iso` at the repository root, or point
`NS_SHEEP_ISO_922` at it. Then run `make doctor` from `SheepShaver/`.
[`GETTING-STARTED.md`](GETTING-STARTED.md) continues from there for each tier.
