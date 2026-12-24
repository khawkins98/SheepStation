# Optional guest disk service

This experimental macOS core interface is available to the entire running guest. Keep it off for untrusted media. Access is off by default.

## Mac Settings

Private media insertion rechecks persisted primary and additional shared roots under the same per-Mac storage lease used by live root additions. Eject a private disc before adding a root, even a read-only one. Ejection does not require disconnected roots. The blocking worker reads and validates the selected image before taking the lease. It borrows the live RPC client and releases the global running map before staging, syncing and inserting. Failed insertions remove the staged copy.

With an installed, separate-disk Mac OS 9.2.2 profile, disconnect Shared Folders before startup. Open **Mac Settings → Guest Services**. The Settings list shows the latest mode while the window is open. An unsupported profile has no controls. An older engine can stay at “Waiting for engine” because it never announces protocol 1.

- **Off** leaves local SheepDisk commands available.
- **Disk info** lets SheepDisk (Command-I) and SheepShell (station) query primary disk capacity and write mode.
- **Info and reports** also lets SheepDisk send a text report with Command-H. Choose **Save Report…** on the host and select a folder. An existing SheepDisk.txt stays untouched. Select another folder to retry.

The picker chooses a destination for one report. It grants the guest no directory access. The inbox holds one pending report even after turning access off. Save before quitting. After shutdown, recover an unsaved file manually under `~/Library/Application Support/SheepStation/Guest Reports/Run-*/SheepDisk.txt`. Treat report contents as untrusted.

The wrapper creates a fresh private directory for each process, discards inherited inbox overrides, and waits for the engine receipt before enabling actions. It removes the grant on normal teardown and on observing a same-process restart receipt. Warm reset immediately cancels the emulator transaction and discards buffered rows. Revoking the grant for new requests still depends on the asynchronous host log reader. A crash may leave files behind. Later processes use new directories. Only use this with trusted guests.

## Isolated command-line runs

The host chooses a private directory on a local filesystem supporting hard links. For an isolated slot, set NS_STATION_INBOX to its absolute path at launch, with ExtFS disabled (the tests used /dev/null). Use a new directory owned by the emulator user with mode 0700, outside any guest-visible tree. Never expose the grant directory through another channel.

The host controls access through a regular file called `allow` in that directory. It must have a single link, be owned by the emulator user and have no group or other write bits. No file means no permission. In that private directory, use `(umask 077; printf 'info\n' > allow)` to expose capacity and write mode, or `(umask 077; printf 'info+export\n' > allow)` to also receive a report. Move allow out of the directory to revoke before the next request. Operator changes do not recall previously delivered information or interrupt a final write already admitted.

The fixed destination is `SheepDisk.txt`. Move it aside before another export. Exclusive staging and a same-directory hard link prevent overwrites. A crash may leave .SheepDisk.partial and block later sends. Review leftovers before reusing a directory. No power-loss guarantee. File operations run synchronously on the emulation thread. Avoid remote storage. Treat text, counts and names as untrusted guest input. The host verifies row framing and agreement of totals, not the underlying guest files. No authentication of individual guest apps is possible with this interface.

## Version one

[The dispatcher](../../SheepShaver/src/emul_op.cpp) reserves the Pascal-string prefix `[SHEEPSTATION-SETTINGS]disk1:` within the existing register-return channel. Older settings parsers reject the unknown subcommand. Clients must verify both host signatures before every call, probe with I and require D0 = 0x53440101. Neither absent signatures nor unknown replies authorize export. No new ROM patch, guest address field or host address is involved. [The service](../../SheepShaver/src/include/station_disk.h) uses unsigned big-endian integers and the existing length field, including for embedded zeros.

| Body after prefix | Response |
| --- | --- |
| I | D1 bits 0, 1, 2 mean information granted, export granted, ATA backend writable. D2 and D3 hold capacity high and low words. |
| B, 2-byte row count, 8-byte data total, 8-byte resource total | D1 = 16 and D2 = nonzero transaction ID on acceptance |
| R, 4-byte ID, 2-byte zero-based ordinal, 1-byte kind (0 file, 1 folder), two 8-byte lengths, 1 to 63 MacRoman name bytes | D1 = 16 on acceptance |
| E, 4-byte ID | D1 = 16 only after publication |

D1 = 0 denies access, 8 indicates rate limiting and 32 signals a failed transaction. The per-process service bounds work to 512 requests per second, one transaction at a time, ten seconds and 256 rows. It rechecks access for each message. A new begin replaces previous staging. The counter identifies a transfer within a guest, without proving identity. The report uses printable ASCII, escaping backslashes and other bytes as hex. The ATA 0 result comes from the attached primary backend's sector count and unit size. It conveys neither a host pathname nor a volume-to-image binding.

Run `make -C SheepShaver station-disk-unit-test guest-settings-unit-test`. For integration testing, use disposable copies of the 9.2.2 volume, eject the Apps installer, and compare the rows against MacBinary fork lengths. Try a second export from another folder without moving the first file. Verify byte preservation, then move it and repeat. Revoke permission and check that local saving still works. Boot the unmodified core with the same installed apps to exercise older dispatch behavior.

## Offering a software disc

Guest Services tracks disk permissions and the offered Sheep Depot independently.
Leave disk access Off for software delivery. In a running, disconnected Mac with
an empty optical drive, use Insert Depot to select a trusted Sheep Depot image
from the apps project's tools/depot.py. The wrapper checks the size, HFS label
and SHA-256 filename on a private copy before requesting read-only insertion.
The filename detects damage. Anyone can rename a modified image, so only use
images from trusted sources. No guest URL or host folder is exposed.

Use Eject Depot to withdraw the disc. Files already copied by the guest remain.
A guest restart can retain the optical medium. Stop the VM to end the session.
Test with a changed byte under the original filename, then offer the intact
image and check that disk permissions stay Off through insertion and ejection.

### Sheep Updates

[Finish Installation and Guest Services](../../SheepStation/README.md#recommended-applications)
use the same private session and runtime optical preflight as Sheep Depot. A new
9.2.2 target needs an empty private inbox at launch so the engine can signal
readiness. The wrapper withholds its token and actions until the installed role
is confirmed. No disk permission is granted by preparing a session or choosing
a disc. The first-start request expires on stop or a different launch. A changed
session invalidates an open picker. A busy drive is never automatically emptied.

Choose a trusted regular file named `Sheep Updates.dsk` or
`Sheep Updates-<64 lowercase hex digits>.dsk`. The suffix identifies the feed
catalog. The private builder verifies the catalog pin. It is not a disc checksum.
The wrapper reads a bounded snapshot and checks the current 8 MiB HFS volume
plus 32 KiB partition map, volume and folder names, both Sheep Update and SheepPkg
application types, creators, alias flags and nonempty forks, and four expected
package entries under Packages. Older discs without SheepPkg are rejected.
The four filenames are intentional compatibility witnesses for this media layout. Package versions and contents can change independently under those names. A new layout should have a separate versioned validator and fixtures before removing these checks. An empty Installed folder is compatible. A changed catalog
layout needs a matching wrapper check. Structural checks cannot authenticate code.
The guest updater checks package contents. Preserve the original managed folder
and receipts when trying another release set.

#### Private full-disc channel

With no channel configured, Guest Services offers the local file picker.
To ship a trusted channel in a release build, set
`SHEEPSTATION_BUNDLED_UPDATES_URL` and `SHEEPSTATION_BUNDLED_UPDATES_SHA256`
when building the host application. Use an approved, versioned HTTPS URL
and the SHA-256 of the final disc. Users of that build can download without
setting environment variables. Leave both unset for builds with no hosted disc.

For a private trial, launch the wrapper with both host environment variables
below to replace the bundled URL and pin together.

* `SHEEPSTATION_UPDATES_URL` is a direct HTTPS URL for the final partitioned
  disc. Do not use credentials or secrets in this URL.
* `SHEEPSTATION_UPDATES_SHA256` is the lowercase 64-digit SHA-256 of those
  exact bytes from a trusted independent source. Pin after building the final
  image. Rebuilding the HFS volume can change timestamps.

Choosing recommended applications in Finish Installation also uses the configured
channel after the confirmed Finder startup. When the channel is absent, setup
opens the trusted local disc picker. If the first-start download or insertion
fails, retry from Guest Services after the system disk is idle. A verified
cached copy can be inserted there without repeating the download.

On an existing Mac, **Software Library → Apps & Utilities → Sheep Apps** uses
the same Guest Services download and insertion path. Without a configured
channel, the entry opens Guest Services for the trusted local disc picker.

**Download and Insert Sheep Apps** uses the host's curl, rejects redirects, bounds
the transfer and verifies both the digest and HFS structure before replacing
the private cache. **Insert Cached Copy** repeats both checks offline. The
cache is `SheepStation/Sheep Updates/Current.dsk` in Application Support.
Changing the pin also disallows an older cache. A failed transfer preserves
the previous file. A successful refresh can survive a subsequent insertion
failure. The normal session and drive checks still apply. The local picker
remains a separate manual trust decision. There is no automatic check.

The Apps feed builder still owns catalog and package verification. Only
the resulting image crosses this boundary. No build environment is needed
on the end user's machine.

Run `python3 SheepStation/test/private-update-cache.py` from the checkout
with `SHEEP_UPDATES_IMAGE` pointing to the private image. It uses OpenSSL,
an ephemeral test certificate and a loopback server. The CA override is
compiled only for tests. The test checks redirects, truncated and oversized
bodies, a wrong digest and an HTTP failure, reusing the good cache each time.

To check a locally built image without launching a Mac, run from
`SheepStation/src-tauri` with its absolute path in `SHEEP_UPDATES_IMAGE`.

```sh
cargo test --offline -p sheepstation-core --lib check_local_updates_image -- --ignored
```

This checks acceptance and damaged copies in memory. Guest copying, Update Now,
installation and rollback require separate guest verification. See
[SheepStation Software Update](SOFTWARE-UPDATE.md) for the design and earlier trials.

### Private runtime installers

The [optional English 9.2.2 path](../../SheepStation/README.md#optional-runtime-installers-for-english-mac-os-922)
uses the same session token, launch check, private snapshot, empty drive and
read-only optical insertion as Sheep Updates. The stock choice stays selected.
The user confirms the guest language and selects a trusted local `.dsk` file.
The wrapper neither runs an installer nor writes the guest system disk.

Use private output from the Apps project's `tools/system_profile.py` built from
the owner's local archives. The filename is user chosen. The wrapper checks
a 32 KiB APM prefix and the following HFS layouts.

| Volume | HFS size | Location of SystemProfile and payloads |
| --- | --- | --- |
| System Profile | 16 MiB | Volume root |
| Sheep Workshop, standard or extended | 32 MiB | System Updates |

The catalog must contain SystemProfile, RuntimeLab, Identity, CarbonLib and
AppleScript 1.8.3.smi with expected Finder types, creators and nonempty forks.
These checks identify the layout only. The private builder and guest helper
own payload verification. Do not redistribute the resulting image.

To exercise the wrapper checker with each edition, set `SHEEP_RUNTIME_IMAGE`
to its absolute path and run from `SheepStation/src-tauri`.

```sh
cargo test --offline -p sheepstation-core --lib check_local_runtime_image -- --ignored
```

This reads the source and damages catalog records in memory for rejection
tests. It does not measure live insertion, Apple installer behavior or restart.
