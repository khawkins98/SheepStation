# The Mac OS 9.2.2 installer: identity, sourcing and verification

> **Status:** Active · **Created:** 2026-10-19 · **Owner issue:** [#2527](https://github.com/khawkins98/NewSheep/issues/2527)
> **Why this doc exists:** the supported path needs exactly one thing the project cannot ship, a
> universal Mac OS 9.2.2 installer image. This page says which image is accepted, how the tools
> check it, and where people usually get one.

SheepStation does not distribute Apple ROMs or Mac OS media, and this page links to no download.
You are responsible for having the right to use the software you supply.

## The accepted image

The supported path, the default for SheepStation, bare `sheep boot` and `make e2e`, is built and
tested against one image, the logical asset `iso-922` in
[`SheepShaver/tools/assets.toml`](../SheepShaver/tools/assets.toml):

| Property | Value |
|---|---|
| What it is | Bootable universal Mac OS 9.2.2 install CD image, Apple-partitioned (APM); one partition is named `Toast 5.2 HFS Builder`. Copies in circulation are commonly described as the "2002 edition". |
| Size | 607,023,104 bytes |
| MD5 | `2cfb856b1678336493301bec0a0ecdfa` |
| Staging name | `assets/macos-922-universal.iso` (repository root), or set `NS_SHEEP_ISO_922` |
| ROM inside | `Mac OS ROM`, NanoKernel v02.28 family: 2,782,462 bytes, MD5 `d69b40cf8fe0fa00c98c75dd41e888d4` (asset `rom-newworld-922`) |

**No separate ROM is needed.** The tools read the v02.28 ROM from the installer. Do not go
looking for a ROM file for the supported path.

### Other Mac OS 9 installers and the driver-update correction

The emulator corrects a timing bug in Apple's installer that otherwise leaves many
installs stuck at "Updating Apple hard disk drivers" ([#3245](https://github.com/khawkins98/NewSheep/issues/3245);
user-facing notes in the [handbook](../SheepShaver/docs/USER-HANDBOOK.md#troubleshooting)). It
recognises the installer by its exact code. That code is identical on the accepted image and on
the US Mac OS 9.0.4, 9.1 and 9.2.1 installers; only the accepted image has been installed with it.
A translated or machine-specific disc whose installer differs gets no correction and can hang
there. The coverage table is in
[`DIAGNOSTICS.md`](../SheepShaver/docs/DIAGNOSTICS.md#installer-psn-publish-ns_nw_installer_psn_fix-3245).

## How the tools check it

There are two checks, and they answer different questions.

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
tools/rom-from-media.py --media /path/to/candidate.iso --info   # reports the ROM's identity
```

## Where to get it

Apple released Mac OS 9.2.2 in December 2001 as a free update for Mac OS 9.2.1. Apple does not
offer Mac OS 9.2.2 installers today.

Images described as the **Mac OS 9.2.2 Universal** install CD are commonly found on community
software-preservation archives, for example the
[Internet Archive](https://archive.org) and
[Macintosh Repository](https://www.macintoshrepository.org). The project has not verified any
particular download. Uploads of the same disc can differ byte for byte, so **check the MD5
above before use**, or at least confirm the ROM identity with `rom-from-media.py --info`.

Watch for modified community builds. The **2013 "MacOS9Lives" edition** of the 9.2.2 Universal
disc carries a different, later Mac OS ROM and is not the accepted image. Automatic ROM selection
refuses it.

Whether a particular copy is licensed for your use depends on where it came from. That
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
