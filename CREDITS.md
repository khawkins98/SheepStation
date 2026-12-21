# Credits

SheepStation builds on decades of work by other people. This page lists who to thank and what
each of them gave us. If we missed you or got something wrong, please
[open an issue](https://github.com/khawkins98/SheepStation/issues).

[Foundations](#foundations) · [Code we adapted](#code-we-adapted) ·
[Ideas, tests and research](#ideas-tests-and-research) · [Software that ships with SheepStation](#software-that-ships-with-sheepstation)

## Foundations

SheepStation is a fork of SheepShaver. Its code passed through these projects:
[cebix/macemu](https://github.com/cebix/macemu), then
[kanjitalk755/macemu](https://github.com/kanjitalk755/macemu), then
[rcarmo/macemu-jit](https://github.com/rcarmo/macemu-jit).

- **Christian Bauer, Marc Hellwig and the macemu contributors** created Basilisk II and
  SheepShaver.
- **Gwenolé Beauchesne** wrote Kheperix, the PowerPC CPU core, and recorded
  [test results](SheepShaver/src/kpx_cpu/src/test/RESULTS-FILE-PROVENANCE.md) on real PowerPC
  hardware that we still check against.
- **kanjitalk755** and the community contributors kept SheepShaver working on modern systems.
- **Rui Carmo and the macemu-jit contributors** started the ARM64 translator on Linux.

The code we inherited also includes work by Alexei Svitkine, Danny Gasparovski (slirp networking),
Fabrice Bellard (dyngen), Daniel Sumorok (macOS sound and networking), Jean-Pierre Stierlin and
Charles Srstka (macOS clipboard), Dave Vasilevsky (sparse disk images), Michael Z. Sliczniak
(macOS memory layout), Geoffrey Brown (CD images), Rob Hall (color schemes), robxnano (keyboard
grab) and David Ludwig (SDL 2 fixes). Each file names its own authors.

## Code we adapted

Since the fork in June 2026, we have copied or adapted code from these people. It is licensed
GPL-2.0-or-later unless an entry says otherwise, and we have changed it to fit. Comments beside
the code give the exact source, and the [lineage ledger](docs/UPSTREAM-LINEAGE-SYNC.md) records
the review.

- **Isaac Braud**, [SheepRazor](https://github.com/ibraud/SheepRazor)
  - The renderer and guest library behind the optional
    [Hosted OpenGL Preview](docs/dev/SHEEPRAZOR-OPENGL-SPIKE.md#renderer-provenance). We changed
    it to work with Virtual Memory on.
  - The way [Seamless Mode](SheepShaver/src/seamless_regions.cpp) works out which parts of the
    desktop are Mac OS windows and menus.
  - Faster screen updates on macOS, color cursors, AltiVec rounding, and tests for
    floating-point arithmetic.
  - Ideas for gamepad mapping and for removing timers safely.
- **Alexei Svitkine**, [asvitkine/macemu](https://github.com/asvitkine/macemu)
  - Shared-folder fixes for Mac OS 9 and APFS, including how classic apps see very large files.
  - Fixes for preferences, Ethernet cleanup, timer shutdown, and compiler and safety problems.
    Some came to us through [cebix/macemu](https://github.com/cebix/macemu) and
    [kanjitalk755/macemu](https://github.com/kanjitalk755/macemu).
- **cat7**, [macemu-cat7](https://github.com/cat7/macemu-cat7)
  - The [microphone driver](shared/audio.cpp), which stays off until you allow microphone access.
  - Dates on files in shared folders.
- **Mihai Parparita**, [mihaip/macemu](https://github.com/mihaip/macemu)
  - The file type that lets QuickTime and Audion recognize MP3s in shared folders.
  - A fix to the PowerPC interpreter's `isync` instruction.
- **Photosounder**, [Photosounder/macemu](https://github.com/Photosounder/macemu)
  - Masked rotate instructions, and the size limit for very large shared files.
- **invariablyafk**, [invariablyafk/macemu](https://github.com/invariablyafk/macemu)
  - The macOS timer fix that wakes a timer when its deadline changes, and a TCP networking fix.
- **e-z-g**, [e-z-g/macemu](https://github.com/e-z-g/macemu)
  - The [ARM64 lock](SheepShaver/src/Unix/sysdeps.h) that protects interrupt updates on Apple
    silicon.
- **Jesús A. Álvarez**, [zydeco/macemu](https://github.com/zydeco/macemu/tree/rootless)
  - Transparent window support on macOS.
- **dadanobel**, [Ptolemy](https://github.com/dadanobel/ptolemy)
  - The timing arithmetic that [slows old games](SheepShaver/src/include/cpu_pace.h) without
    slowing the Mac's clock.
- **The Copland OS Research Contributors**,
  [Copland-Revamped](https://github.com/SamwiseMerriadoc/Copland-Revamped) (MIT)
  - The scan that recovers function names from classic Mac programs, in a
    [developer tool](SheepShaver/tools/pef_traceback_scan.py). Their work also informed our tests
    for system errors and Mac OS features.
- **Rui Carmo**, [rcarmo/macemu-jit](https://github.com/rcarmo/macemu-jit)
  - Checks for floating-point status handling in the ARM64 translator.
- **kanjitalk755, Quentin Smith, Dave Vasilevsky and matthewcroughan**, through
  [kanjitalk755/macemu](https://github.com/kanjitalk755/macemu)
  - An SDL3 display fix (kanjitalk755), VDE networking (Quentin Smith), Wayland detection
    (Dave Vasilevsky) and a `sheep_net` fix for newer Linux kernels (matthewcroughan).

## Ideas, tests and research

These people and projects taught us how something works, suggested an approach or gave us a test.
We wrote our own versions of what we used.

### Other emulators

- **[QEMU](https://www.qemu.org/) and OpenBIOS**: a working Mac OS 9 boot to
  [compare against](docs/newworld-boot/BOOTSTATE-DIVERGENCE-PLAYBOOK.md) when ours stalled. The
  Ethernet card model by Benjamin Herrenschmidt and Mark Cave-Ayland was the reference for
  [ours](SheepShaver/src/include/dev_gmac.h). OpenBIOS, along with
  **[MAME](https://www.mamedev.org/)** and the Linux sound driver, helped us model the
  [sound chip](SheepShaver/src/include/dev_awacs.h). QEMU's direct block chaining informed how we
  [measure the translator](docs/BENCHMARKS.md).
- **[DingusPPC](https://github.com/dingusdev/dingusppc)**: how Mac hardware
  [holds an interrupt](SheepShaver/src/machine/test_dev_cuda.cpp) and schedules events.
- **[PearPC](https://pearpc.sourceforge.net/about.html)**: with DingusPPC, a cross-check for our
  [disk partition](SheepShaver/src/machine/disk_partmap.cpp) and
  [ATA](SheepShaver/src/machine/dev_ata.cpp) code.
- **[Dolphin](https://github.com/dolphin-emu/dolphin)**: mapping PowerPC memory,
  [encoding ARM64 constants](SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-logical-imm.hpp) and
  handling device access in translated code. Geotale and JosJuice worked out accurate rounding for
  combined multiply and add, and JosJuice a faster way to return from functions. AdmiralCurtiss's work on
  [reusing code space](https://dolphin-emu.org/blog/2020/10/05/dolphin-progress-report-july-and-august-2020/)
  (described by JMC47 and MayImilae) and Leoetlino's on
  [block links](https://dolphin-emu.org/blog/2021/06/06/dolphin-progress-report-april-and-may-2021/)
  shaped how we judge changes to our translator.
- **dadanobel**, [Ptolemy](https://github.com/dadanobel/ptolemy) and its Epicycle CPU core:
  [trying Epicycle](docs/planning/EPICYCLE-DECISION.md) showed us where our own translator spent
  its time. Ptolemy also suggested quieter USB polling, and several measurements and tests.
- **Em Adespoton**, through Ptolemy: Dock icon badges, and opening a Mac from Finder without
  starting it.
- **carbjo (Carl Björkman) and Sierra Burkhart**,
  [PocketShaver](https://github.com/carbjo/PocketShaver): smooth trackpad scrolling, sound format
  reporting, a startup check for translated code, and tricky cases for copying rectangles in QuickDraw.
- **Benjamin Herrenschmidt and Glenn Schmidt**, [Snow](https://github.com/twvd/snow): keeping
  [long shared-folder names](shared/extfs.cpp) distinct and following
  [DNS changes](shared/slirp/slirp.c) when your Mac switches networks (Benjamin Herrenschmidt), and
  catching [quick mouse clicks](shared/include/mouse_button_queue.h) (Glenn Schmidt).
- **Bill Cavalieri**, [sheepforce](https://github.com/billcavalieri/macemu/tree/sheepforce):
  clearing queued [audio](shared/SDL/audio_sdl3.cpp) on pause, keeping the host's and the Mac's
  rounding modes apart, and a stress test for programs that
  rewrite their own code.
- **[xenia-canary](https://github.com/xenia-canary/xenia-canary)** and
  **[FEX-Emu](https://github.com/FEX-Emu/FEX)** (Sonicadvance1 and contributors): faster vector
  arithmetic, and counting the instructions our translator produces.
- **[Box64](https://github.com/ptitSeb/box64)** (ptitSeb and ksco): faster returns from functions in
  translated code.
- **[oaknut](https://github.com/merryhime/oaknut)**: a cross-check for encoding ARM64 constants.
- **[OpenPowerMac](https://github.com/codingncaffeine/OpenPowerMac)** and
  **amcchord**'s [ClassicMac](https://github.com/amcchord/ClassicMac): transparency and fog tests
  for our [Rage 128 graphics](SheepShaver/src/MacOSX/ati_pm4_metal.mm). **RandoOnSteam**,
  Cronocide, Alexei Svitkine and Sierra Burkhart also suggested fog tests.
- **alollini**, [ShapeShiftShaver](https://github.com/alollini/ShapeShiftShaver): checking
  AltiVec rounding, and a lead on a network packet overflow.
- **nerdistmonk**, [basilisk68k](https://github.com/nerdistmonk/basilisk68k): the correct
  [serial parity](shared/Unix/serial_unix.cpp) settings.
- **[Cronocide](https://github.com/Cronocide/macemu)**: a separate fix for the same ARM64 lock.
- **fas-devbot**, [SavantEnvs/macemu](https://github.com/SavantEnvs/macemu): the approach behind
  our network [fuzz test](SheepShaver/tools/fuzz/fuzz_slirp_input.cpp).

### The app and Guest Tools

- **Mihai Parparita**, [Infinite Mac](https://github.com/mihaip/infinite-mac): the idea behind
  Insert Software, and a precedent for Guest Tools.
- **[UTM](https://github.com/utmapp/UTM)**, **Guilherme Rambo**'s
  [VirtualBuddy](https://github.com/insidegui/VirtualBuddy) and
  **[OpenEmu](https://github.com/OpenEmu/OpenEmu)**: ideas for the library, window controls and
  Guest Tools version checks. VirtualBuddy also informed how we protect the emulator's control
  connection.
- **Connectix Virtual PC 6**: the inspiration for the Mac List.
- **Christian Bauer**, Frodo and SheepShaver: precedents for opening settings files as documents.
- **[Blue](https://github.com/mcbridet/Blue)** and
  **[Zac-OS-9](https://github.com/chromasystemprofessional/Zac-OS-9)**: design references for
  Seamless Mode.
- **DieHard and macTron**, [Mac OS 9 Lives](http://forums.macos9lives.com/index.php?topic=570.0):
  the recommendations behind System Preset.

### Research and tests

- **Elliot Nunn**: [NanoKernel](https://github.com/elliotnunn/NanoKernel),
  [OldKern](https://github.com/elliotnunn/OldKern), [tbxi](https://github.com/elliotnunn/tbxi) and
  [newworld-rom](https://github.com/elliotnunn/newworld-rom) explain how Apple's ROM starts a Mac.
  Our [boot sources](docs/newworld-boot/glossary-and-sources.md#published-sources) list what to
  read.
- **The [68kMLA](https://68kmla.org/bb/threads/picking-apart-the-newworld-rom.4101/) community**:
  leads on the contents of the New World ROM.
- **Nikolai Vavilov (seishun)**: [work on Japanese filenames](https://github.com/mihaip/macemu/pull/1),
  which led us to a bug where ア and ヂ opened the same file
  ([fix](https://github.com/khawkins98/SheepStation/pull/142)).
- **Mathieu Tozer**, [Beige Link](https://github.com/mathieutozer/classic-sdk/blob/96da8abfb813b0a7795904da242f70b2dea5b753/Link/PROTOCOL.md):
  a test that Finder opens the right app from a shared folder.
- **Pit**, [AppleBridge](https://td5.390er.de/applebridge/virtual-mouse-power-mac-g4-illustrator-8/):
  timing mouse clicks inside Mac OS.
- **The Granny Smith team**: [LaserWriter notes](https://github.com/pappadf/granny-smith/blob/e1570d4804613fc8acea85ff3747095f884cdd5c/docs/reference/protocols/laserwriter-session.md)
  that helped us test AppleTalk printing.
- **[Macintosh Garden](https://macintoshgarden.org/) volunteers**: preserving the applications and
  games in the [Software Library](https://khawkins98.github.io/SheepStation/software.html#library).

## Software that ships with SheepStation

- **Wolfgang Thaller and the [Retro68](https://github.com/autc04/Retro68) contributors** made the
  compiler we use to build Guest Tools. The [Guest Tools notice](SheepShaver/tools/guest-tools-launcher/NOTICE.txt)
  covers the code on that disc.
- The app includes many open-source libraries. Choose **Help → Third-Party Acknowledgements…** to
  see their names and licenses, or read the
  [bundled component list](SheepStation/DEVELOPMENT.md#bundled-component-licence-closure).
- The website lists [credits for its artwork](https://khawkins98.github.io/SheepStation/story.html#credits).

[`COPYRIGHT`](COPYRIGHT) holds the legal notices and [`COPYING`](COPYING) the license.
