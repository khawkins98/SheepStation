# Credits

SheepStation builds on decades of work by other people. This page lists who to thank and what
each of them gave us. If we missed you or got something wrong, please
[open an issue](https://github.com/khawkins98/SheepStation/issues).

In the [online version](https://github.com/khawkins98/SheepStation/blob/main/CREDITS.md), each name
links to the person's project. "Source" links go to the exact version of the file or change we used,
so they may stop working if a project moves. "Ours" links to the matching code here.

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

The code we inherited also includes work by Alexei Svitkine, David Ludwig (the SDL 2 port), Andrew
Tonner (rakslice; Windows, networking and CD-ROM fixes), Rob Hall (robxnano; color schemes),
Jean-Pierre Stierlin and Charles Srstka (macOS clipboard), Dave Vasilevsky (sparse disk images),
Daniel Sumorok (macOS networking), Michael Z. Sliczniak (macOS memory layout), Seth Polsley (the
first microphone support), and MSharq and Adam Sampson (VDE networking). Some of it came from
other projects: slirp networking by Danny Gasparovski, dyngen by Fabrice Bellard, the libsigsegv
fault handler by Bruno Haible, binutils disassembly by Ian Lance Taylor, CCG by Ian Piumarta and
TinyXML-2 by Lee Thomason. Each file names its own authors.

## Code we adapted

Since the fork in June 2026, we have copied or adapted code from these people and changed it to
fit. It is licensed GPL-2.0-or-later unless an entry says otherwise. [`COPYRIGHT`](COPYRIGHT)
carries the notices that must travel with it, and the [lineage
ledger](docs/UPSTREAM-LINEAGE-SYNC.md) records the review.

### From other macemu projects

- **Isaac Braud**, [SheepRazor](https://github.com/ibraud/SheepRazor)
  - The renderer and guest library behind the optional Hosted OpenGL Preview. We changed the
    renderer to work with Virtual Memory on, enabled and hardened SheepRazor's compiled vertex
    array (`glLockArraysEXT`/`glUnlockArraysEXT`) path
    ([CVA enablement](https://github.com/khawkins98/SheepStation/pull/248)), and ship the guest
    library unchanged.
    Source: [OpenGL](https://github.com/ibraud/SheepRazor/blob/781c3606810c3a98819b356e72b8605e73cb8994/SheepRazor/src/opengl/gl_context.cpp),
    [3D drawing](https://github.com/ibraud/SheepRazor/blob/781c3606810c3a98819b356e72b8605e73cb8994/SheepRazor/src/rave/rave_gpu.cpp),
    [guest library](https://github.com/ibraud/SheepRazor/blob/781c3606810c3a98819b356e72b8605e73cb8994/tools/gl/mkgllib.py).
    Ours: [`opengl_spike/`](SheepShaver/src/opengl_spike/).
  - The way Seamless Mode works out which parts of the desktop are Mac OS windows and menus.
    Source: [`seamless.cpp`](https://github.com/ibraud/SheepRazor/blob/781c3606810c3a98819b356e72b8605e73cb8994/SheepRazor/src/seamless/seamless.cpp).
    Ours: [`seamless_regions.cpp`](SheepShaver/src/seamless_regions.cpp).
  - Color cursors.
    Source: [`video.cpp`](https://github.com/ibraud/SheepRazor/blob/fc296c63c62ad8972c55c0967dd99c6918b864f2/SheepRazor/src/video.cpp#L441-L550).
    Ours: [`video.cpp`](SheepShaver/src/video.cpp).
  - An optional faster way to update the screen on macOS, off by default.
    Source: [`utils_macosx.mm`](https://github.com/ibraud/SheepRazor/blob/32bbdf4f9b9b5deaa928d070a5d328c2db598a38/BasiliskII/src/MacOSX/utils_macosx.mm#L316-L352).
    Ours: [`utils_macosx.mm`](SheepShaver/src/MacOSX/utils_macosx.mm).
  - Tests for floating-point arithmetic.
    Source: [`altivec_fp.py`](https://github.com/ibraud/SheepRazor/blob/310e219e918989f4e651f8db089a3a8a7084d595/tests/isa/altivec_fp.py),
    [`fp_estimate.py`](https://github.com/ibraud/SheepRazor/blob/e0509299ed7148fe8bd12c74b7971ad1d942bf01/tests/isa/fp_estimate.py).
    Ours: [`isa_fp_oracle.py`](SheepShaver/tools/diagnostics/isa_fp_oracle.py).
- **Alexei Svitkine**, [asvitkine/macemu](https://github.com/asvitkine/macemu); some of this work
  came through [cebix/macemu](https://github.com/cebix/macemu) and
  [kanjitalk755/macemu](https://github.com/kanjitalk755/macemu)
  - Shared-folder fixes for Mac OS 9 and APFS.
    Source: [File Manager fixes](https://github.com/kanjitalk755/macemu/commit/9107beb254f7137dc11af34a028c46d0030816d0),
    [resource forks](https://github.com/cebix/macemu/commit/32b0e8757aa945946d482ef747bcab4c5162460f),
    [Finder information](https://github.com/asvitkine/macemu/commit/01c0f9ba3e4f639a139b7cb1050e355dcb2ded13).
    Ours: [`extfs.cpp`](SheepShaver/src/extfs.cpp),
    [`extfs_macosx.cpp`](SheepShaver/src/MacOSX/extfs_macosx.cpp).
  - Fixes for preferences, Ethernet cleanup, timer shutdown and disc device names, and a
    compiler-safe pointer check.
    Source: [preferences](https://github.com/kanjitalk755/macemu/commit/052ed9c02f684ba0086a411d56b443abc9f5cea1),
    [Ethernet](https://github.com/asvitkine/macemu/commit/0ee8105d81a1fc8ec9d929a38cded24d21620a43),
    [timer](https://github.com/asvitkine/macemu/commit/92f6dd6a756e24be1d2a9d1c01964b6c99a8ed27),
    [devices](https://github.com/asvitkine/macemu/commit/202f4b49befa76b912ec1f0a776838235221eaba),
    [pointer check](https://github.com/asvitkine/macemu/commit/05e530d4dbeb28cafc060c147bee4ef914dacc82).
    Ours: [`prefs.cpp`](SheepShaver/src/prefs.cpp),
    [`ether_unix.cpp`](SheepShaver/src/Unix/ether_unix.cpp),
    [`timer.cpp`](SheepShaver/src/timer.cpp),
    [`sys_unix.cpp`](SheepShaver/src/Unix/sys_unix.cpp),
    [`macos_util.cpp`](SheepShaver/src/macos_util.cpp).
- **cat7**, [macemu-cat7](https://github.com/cat7/macemu-cat7)
  - The microphone driver, which stays off until you allow microphone access.
    Source: [driver and SDL3 capture](https://github.com/cat7/macemu-cat7/commit/fba7fde7e20f3a913913cc17a74cd2e1b05610c0),
    [later fixes](https://github.com/cat7/macemu-cat7/commit/2e99ca59a2b87055e3e65d901ee9610aeecd2f5b),
    [gain](https://github.com/cat7/macemu-cat7/commit/f180f531b59107448778660aacbcbde6c6469968).
    Ours: [`audio.cpp`](SheepShaver/src/audio.cpp),
    [`audio_sdl3.cpp`](SheepShaver/src/SDL/audio_sdl3.cpp).
  - Dates on files in shared folders.
    Source: [`macos_util.cpp`](https://github.com/cat7/macemu-cat7/blob/e4af3fa079421f7c2ab322612654671bfac5c901/SheepShaver/src/macos_util.cpp).
    Ours: [`macos_util.cpp`](SheepShaver/src/macos_util.cpp).
- **Mihai Parparita**, [mihaip/macemu](https://github.com/mihaip/macemu)
  - The file type that lets QuickTime and Audion recognize MP3s in shared folders.
    Source: [`extfs_unix.cpp`](https://github.com/mihaip/macemu/blob/8a0941a1c78929d0c9c1f2de4c38a554cc3ca6ce/BasiliskII/src/Unix/extfs_unix.cpp).
    Ours: [`extfs_macosx.cpp`](SheepShaver/src/MacOSX/extfs_macosx.cpp).
  - A fix to the PowerPC interpreter's `isync` instruction.
    Source: [`ppc-decode.cpp`](https://github.com/mihaip/macemu/blob/f44bedce698ff5bf600185a7b15c904b9c43758a/SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-decode.cpp).
    Ours: [`ppc-decode.cpp`](SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-decode.cpp).
- **Photosounder**, [Photosounder/macemu](https://github.com/Photosounder/macemu)
  - The size limit that keeps very large shared files safe for classic apps. Alexei Svitkine added
    a follow-up check.
    Source: [`extfs.cpp`](https://github.com/Photosounder/macemu/blob/6ee810156be26423c861ff320d105deb0db9dfa6/BasiliskII/src/extfs.cpp),
    [follow-up](https://github.com/kanjitalk755/macemu/commit/e6d6dd5187d8e62eb62e1e51f0f7e846bdd8d2bc).
    Ours: [`extfs.cpp`](SheepShaver/src/extfs.cpp).
  - Masked rotate instructions.
    Source: [`ppc-operations.hpp`](https://github.com/Photosounder/macemu/blob/3d20150d579e71c33680a9c9074974747ebe459b/SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-operations.hpp).
    Ours: [`ppc-operations.hpp`](SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-operations.hpp).
- **invariablyafk**, [invariablyafk/macemu](https://github.com/invariablyafk/macemu)
  - The macOS timer fix that wakes a timer when its deadline changes.
    Source: [`timer.cpp`](https://github.com/invariablyafk/macemu/blob/c338b1edab90fa0355134ab71d7f20de9f1819c3/BasiliskII/src/timer.cpp).
    Ours: [`timer.cpp`](SheepShaver/src/timer.cpp).
  - A TCP networking fix. QEMU had fixed the same problem earlier (Jan Kiszka).
    Source: [`tcp_input.c`](https://github.com/invariablyafk/macemu/blob/143db2951bffd6e425796d77f0ab71e1e48b824a/BasiliskII/src/slirp/tcp_input.c),
    [QEMU's fix](https://github.com/qemu/qemu/commit/144d192d33f031bced40012a114a15b6041c751e).
    Ours: [`tcp_input.c`](SheepShaver/src/slirp/tcp_input.c).
- **e-z-g**, [e-z-g/macemu](https://github.com/e-z-g/macemu)
  - The ARM64 lock that protects interrupt updates on Apple silicon.
    Source: [`sysdeps.h`](https://github.com/e-z-g/macemu/blob/2abc99f02eec6d90390c99ed62f15cb03f8b8876/SheepShaver/src/Unix/sysdeps.h).
    Ours: [`sysdeps.h`](SheepShaver/src/Unix/sysdeps.h).
- **Rob Hall (robxnano)**, [robxnano/macemu](https://github.com/robxnano/macemu)
  - Sending keyboard shortcuts to the Mac while it has the mouse.
    Source: [`video_sdl2.cpp`](https://github.com/robxnano/macemu/blob/e2a210ef3d7e6bf8d78323570f8c3b3ba4f8c037/BasiliskII/src/SDL/video_sdl2.cpp).
    Ours: [`video_sdl3.cpp`](SheepShaver/src/SDL/video_sdl3.cpp).
- **Jesús A. Álvarez**, [zydeco/macemu](https://github.com/zydeco/macemu)
  - Transparent window support on macOS. It reached us through kanjitalk755/macemu before the
    fork, and we have since reworked it.
    Source: [window setup](https://github.com/zydeco/macemu/blob/36195df44a442041185c729010a0c07bd7adead9/BasiliskII/src/MacOSX/utils_macosx.mm),
    [window level](https://github.com/zydeco/macemu/blob/68fcaa117bdcf543a85335b603cefbf5b9927f31/BasiliskII/src/MacOSX/utils_macosx.mm).
    Ours: [`utils_macosx.mm`](SheepShaver/src/MacOSX/utils_macosx.mm).
- **Rui Carmo**, [rcarmo/macemu-jit](https://github.com/rcarmo/macemu-jit)
  - Checks for floating-point status handling in the ARM64 translator.
    Source: [first](https://github.com/rcarmo/macemu-jit/commit/f4c2184432920ee3def8f0ee5f09cbc94a11c90b),
    [second](https://github.com/rcarmo/macemu-jit/commit/c76712abb9ae866871668738a233c4a249334831),
    [third](https://github.com/rcarmo/macemu-jit/commit/2912bb3782f29560e897605d9efd726abd86e359).
    Ours: [`ppc-jit.cpp`](SheepShaver/src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp).
- Through **[kanjitalk755/macemu](https://github.com/kanjitalk755/macemu)**
  - **kanjitalk755**: an SDL3 display fix.
    Source: [commit](https://github.com/kanjitalk755/macemu/commit/e596e21583e488d8997f71e3b8509eb51792977e).
    Ours: [`video_sdl3.cpp`](SheepShaver/src/SDL/video_sdl3.cpp).
  - **Quentin Smith**: VDE networking preferences and fixes.
    Source: [commit](https://github.com/kanjitalk755/macemu/commit/06d8bc02631b14a023ca29b1bd85bb1c129755db),
    [discussion](https://github.com/kanjitalk755/macemu/pull/298).
    Ours: [`ether_unix.cpp`](SheepShaver/src/Unix/ether_unix.cpp).
  - **Dave Vasilevsky**: Wayland detection.
    Source: [commit](https://github.com/kanjitalk755/macemu/commit/91d58b12f0fa9be1e670831df32a947d6e8b1a4d).
    Ours: [`main_unix.cpp`](SheepShaver/src/Unix/main_unix.cpp).
  - **matthewcroughan**: a `sheep_net` fix for newer Linux kernels.
    Source: [commit](https://github.com/kanjitalk755/macemu/commit/4ccfe16313ab4059287a0183f0821157e2749bfb).
    Ours: [`sheep_net.c`](SheepShaver/src/Unix/Linux/NetDriver/sheep_net.c).

### From other projects

- **[QEMU](https://www.qemu.org/)**: several models of the Mac's hardware closely follow QEMU's.
  The code files are MIT-licensed except for the Ethernet card.
  - Interrupt controller: Jocelyn Mayer and Alexander Graf.
    Source: [`openpic.c`](https://github.com/qemu/qemu/blob/e545d8bb9d63e9dd61542b88463183314cff9482/hw/intc/openpic.c).
    Ours: [`dev_openpic.cpp`](SheepShaver/src/machine/dev_openpic.cpp).
  - Cuda controller for the keyboard, mouse and power: Fabrice Bellard and Jocelyn Mayer, with
    later work by Mark Cave-Ayland.
    Source: [`cuda.c`](https://github.com/qemu/qemu/blob/e545d8bb9d63e9dd61542b88463183314cff9482/hw/misc/macio/cuda.c).
    Ours: [`dev_cuda.cpp`](SheepShaver/src/machine/dev_cuda.cpp).
  - Power manager: Benjamin Herrenschmidt, Mark Cave-Ayland, Fabrice Bellard and Jocelyn Mayer.
    The command names come from Paul Mackerras's header.
    Source: [`pmu.c`](https://github.com/qemu/qemu/blob/e545d8bb9d63e9dd61542b88463183314cff9482/hw/misc/macio/pmu.c),
    [`pmu.h`](https://github.com/qemu/qemu/blob/e545d8bb9d63e9dd61542b88463183314cff9482/include/hw/misc/macio/pmu.h).
    Ours: [`dev_pmu.cpp`](SheepShaver/src/machine/dev_pmu.cpp),
    [`dev_pmu.h`](SheepShaver/src/include/dev_pmu.h).
  - Hardware control lines (GPIO): Benjamin Herrenschmidt and Mark Cave-Ayland.
    Source: [`gpio.c`](https://github.com/qemu/qemu/blob/e545d8bb9d63e9dd61542b88463183314cff9482/hw/misc/macio/gpio.c).
    Ours: [`dev_keylargo_gpio.cpp`](SheepShaver/src/machine/dev_keylargo_gpio.cpp).
  - Direct memory access (DBDMA): Fabrice Bellard, Jocelyn Mayer, Laurent Vivier and Benjamin
    Herrenschmidt. QEMU's file credits parts to Paul Mackerras (Linux) and Samuel Rydh
    (Mac-on-Linux).
    Source: [`mac_dbdma.c`](https://github.com/qemu/qemu/blob/e545d8bb9d63e9dd61542b88463183314cff9482/hw/misc/macio/mac_dbdma.c).
    Ours: [`dev_dbdma.cpp`](SheepShaver/src/machine/dev_dbdma.cpp).
  - Keyboard and mouse bus commands (ADB): Fabrice Bellard.
    Source: [`adb-kbd.c`](https://github.com/qemu/qemu/blob/de5d8bfd6105d3dd3ae668df9762df244a6d1506/hw/input/adb-kbd.c).
    Ours: [`adb_stub.cpp`](SheepShaver/src/machine/adb_stub.cpp).
  - Ethernet card (GMAC): Benjamin Herrenschmidt and Mark Cave-Ayland. GPL-2.0-or-later.
    Source: [`sungem.c`](https://github.com/qemu/qemu/blob/e545d8bb9d63e9dd61542b88463183314cff9482/hw/net/sungem.c).
    Ours: [`dev_gmac.cpp`](SheepShaver/src/machine/dev_gmac.cpp).
- **R. Belmont**, [MAME](https://github.com/mamedev/mame) (BSD-3-Clause)
  - How the sound chip reports its status.
    Source: [`awacs_macrisc.cpp`](https://github.com/mamedev/mame/blob/55d4cd5fd1d7c63682d70281ddca29457c4e621b/src/mame/apple/awacs_macrisc.cpp).
    Ours: [`audio_awacs_dispatch.h`](SheepShaver/src/include/audio_awacs_dispatch.h),
    [`dev_awacs.cpp`](SheepShaver/src/machine/dev_awacs.cpp).
- **dadanobel**, [Ptolemy](https://github.com/dadanobel/ptolemy)
  - The timing arithmetic that slows old games without slowing the Mac's clock.
    Source: [`cpu_pace.h`](https://github.com/dadanobel/ptolemy/blob/0f2112f4686204bd01d5a381d0adaee706b013ab/include/cpu_pace.h).
    Ours: [`cpu_pace.h`](SheepShaver/src/include/cpu_pace.h).
  - Rules for keeping the Mac's pointer in step with yours.
    Source: [`input.c`](https://github.com/dadanobel/ptolemy/blob/0f2112f4686204bd01d5a381d0adaee706b013ab/src/input.c#L47-L97).
    Ours: [`usb_pointer_convergence.h`](SheepShaver/src/include/usb_pointer_convergence.h).
  - Rules for noticing when Mac OS has stopped responding.
    Source: [`classic_watch.h`](https://github.com/dadanobel/ptolemy/blob/0f2112f4686204bd01d5a381d0adaee706b013ab/include/classic_watch.h).
    Ours: [`classic_watch.h`](SheepShaver/src/include/classic_watch.h).
- **Marc-André Lureau and Samuel Thibault**,
  [libslirp](https://gitlab.freedesktop.org/slirp/libslirp) (BSD-3-Clause)
  - Part of a safety fix for reassembling network packets. **alollini** pointed us to it.
    Source: [commit](https://gitlab.freedesktop.org/slirp/libslirp/-/commit/9bd6c5913271eabcb7768a58197ed3301fe19f2d).
    Ours: [`ip_input.c`](SheepShaver/src/slirp/ip_input.c).
- **SamwiseMerriadoc**, [Copland-Revamped](https://github.com/SamwiseMerriadoc/Copland-Revamped)
  (MIT)
  - The scan that recovers function names from classic Mac programs, in a developer tool. Their
    work also informed our tests for system errors and Mac OS features.
    Source: [`tb_names.py`](https://github.com/SamwiseMerriadoc/Copland-Revamped/blob/cc3939ad8cfe134dd4cd41e0e78b808bfe432527/.claude/skills/pef-analysis/scripts/tb_names.py).
    Ours: [`pef_traceback_scan.py`](SheepShaver/tools/diagnostics/pef_traceback_scan.py).

## Ideas, tests and research

These people and projects taught us how something works, suggested an approach or gave us a test.
We wrote our own versions of what we used.

Tony Samaritano's [Doom CPU project](https://github.com/tonysamaritano/doom-cpu)
and [video](https://youtu.be/YTV8YVuc9YU) inspired the AArch64 JIT team's approach
to profiling instruction sequences and eliminating redundant work across them.

### Other emulators

- **[QEMU](https://www.qemu.org/)** and **[OpenBIOS](https://www.openbios.org/)**: a working Mac
  OS 9 boot to [compare against](docs/newworld-boot/BOOTSTATE-DIVERGENCE-PLAYBOOK.md) when ours
  stalled, and references for USB, PCI, saved settings and the Rage 128 (BALATON Zoltan). Mark
  Cave-Ayland's OpenBIOS work showed us how to describe the sound chip to Mac OS. QEMU's block
  chaining informed how we [measure the translator](docs/BENCHMARKS.md).
  Source: [Rage 128 drawing](https://github.com/qemu/qemu/blob/e545d8bb9d63e9dd61542b88463183314cff9482/hw/display/ati_2d.c),
  [sound chip](https://github.com/mcayland/openbios/blob/e1e703ac0ad615ab0d7edea54db600aaa629bf07/drivers/macio.c),
  [block chaining](https://www.qemu.org/docs/master/devel/tcg.html).
- **Austin McChord**, [ClassicMac](https://github.com/amcchord/ClassicMac) and
  [RetroBoot](https://github.com/amcchord/RetroBoot): the missing end marker that made Apple's
  sound software read too far, test cases for resetting fractional pointer motion and held inputs
  across capture changes and warm restarts
  ([our fix](https://github.com/khawkins98/SheepStation/pull/207),
  [live recapture and restart checks](https://github.com/khawkins98/SheepStation/pull/253)), and
  Guest Tools cleanup checks across warm restarts
  ([our tests](https://github.com/khawkins98/SheepStation/pull/208)).
  Source: [patch](https://github.com/amcchord/ClassicMac/blob/88e9c39b6d2463832f653c0ab407508c99ca6161/powermac/openbios-sound-objects-terminator.patch),
  [`test_pointer.c`](https://github.com/amcchord/RetroBoot/blob/6f2d153497bd4474f0c62d276344552a29583242/presenter/tests/test_pointer.c#L201-L287),
  [`MachineDownloadTests.swift`](https://github.com/amcchord/ClassicMac/blob/980eb68d488446e0c9ca05b80b48367bf3e62626/app/Tests/ClassicMacTests/MachineDownloadTests.swift#L1071-L1087).
- **[DingusPPC](https://github.com/dingusdev/dingusppc)** (Maxim Poliakovski, joevt and
  contributors): how the Mac's Cuda controller answers commands and holds an interrupt, how disks
  behave, and how to schedule hardware events. Mihai Parparita's disc fix there gave us a test,
  and Jason (BuilderGuy1)'s nonblocking serial work helped shape our serial backpressure tests
  ([our tests](https://github.com/khawkins98/SheepStation/pull/208)).
  Source: [Cuda](https://github.com/dingusdev/dingusppc/blob/92bb6d10549529f9f4031a85c2bc136149535bdc/devices/common/viacuda.cpp),
  [disc fix](https://github.com/dingusdev/dingusppc/commit/4055dd07c4d7f82d6ef3b07f2327da8e0875a4b1),
  [nonblocking serial](https://github.com/BuilderGuy1/dingusppc/commit/1d71da89f3fade9cc62742ef4538ec816346481c).
- **[PearPC](https://pearpc.sourceforge.net/about.html)**: a cross-check for reading disks and
  disk partitions.
  Source: [partitions](https://github.com/sebastianbiallas/pearpc/blob/2e27a1f545a582ecd7c1fad7900ddc46f8946c2a/src/io/prom/fs/part.cc),
  [disks](https://github.com/sebastianbiallas/pearpc/blob/2e27a1f545a582ecd7c1fad7900ddc46f8946c2a/src/io/ide/ide.cc).
- **[Dolphin](https://github.com/dolphin-emu/dolphin)**: mapping PowerPC memory, encoding ARM64
  constants and handling device access in translated code. Geotale and JosJuice showed where
  combined multiply and add needs care with rounding. comex, degasus and JosJuice developed faster
  returns from functions. dokslade and JosJuice guided our rotate-mask and CR0 branch checks, and
  Sintendo inspired our `addme`/`subfme` register-aliasing carry tests
  ([our tests](https://github.com/khawkins98/SheepStation/pull/214)).
  Source: [memory](https://github.com/dolphin-emu/dolphin/blob/144d19433aa734c19c34e5978a1b817d2aa12663/Source/Core/Core/HW/Memmap.cpp),
  [rounding](https://github.com/dolphin-emu/dolphin/commit/37f5ae4209548d85c6f1d9f9b34eb228ebbb5c31),
  [returns](https://github.com/dolphin-emu/dolphin/commit/b597ec3e081a289d9ac782586617a876535183d6),
  [returns on ARM64](https://github.com/dolphin-emu/dolphin/commit/384efb0cb204676dd53e6216aa8dcc537cc039e8),
  [rotate masks](https://github.com/dolphin-emu/dolphin/commit/be95d64ae89e4ae35610610660f3382ce3cdc66b),
  [carry aliases](https://github.com/dolphin-emu/dolphin/commit/da76ec1c8ff42acb1f58b961d01d5861082d9ec2).
- **AdmiralCurtiss** and **Leoetlino**, also at Dolphin: reusing code space and tracking block
  links, which shaped how we judge changes to our translator. JMC47 and MayImilae described the
  first in Dolphin's progress report. **SuperSamus** showed when a followed branch can be trusted.
  Source: [code space](https://github.com/dolphin-emu/dolphin/commit/306a5e69900a04d1cd55198022c07f24bf74d8b0),
  [block links](https://github.com/dolphin-emu/dolphin/commit/c812ab6a633b985f0c765428acf1062b4929a9c0),
  [report](https://dolphin-emu.org/blog/2020/10/05/dolphin-progress-report-july-and-august-2020/),
  [branches](https://github.com/dolphin-emu/dolphin/pull/14388).
- **dadanobel**, [Ptolemy](https://github.com/dadanobel/ptolemy) and its Epicycle CPU core:
  [trying Epicycle](docs/planning/EPICYCLE-DECISION.md) showed us where our own translator spent
  its time. Ptolemy also suggested quieter USB polling, a check for cut-off disc images, ideas for
  faster floating-point and vector code, and many tests.
  Source: [USB](https://github.com/dadanobel/ptolemy/blob/0f2112f4686204bd01d5a381d0adaee706b013ab/src/ohci.c),
  [translator](https://github.com/dadanobel/ptolemy/blob/0f2112f4686204bd01d5a381d0adaee706b013ab/epicycle/jit.c),
  [disc images](https://github.com/dadanobel/ptolemy/blob/0f2112f4686204bd01d5a381d0adaee706b013ab/product/InstallCore.swift).
- **Em Adespoton**, through Ptolemy: Dock icons that show which Mac OS is running, and opening a
  Mac from Finder.
  Source: [Dock icons](https://github.com/dadanobel/ptolemy/pull/29),
  [opening from Finder](https://github.com/dadanobel/ptolemy/pull/14).
- **Carl Björkman (carbjo)**, [PocketShaver](https://github.com/carbjo/PocketShaver): smooth
  trackpad scrolling.
  Source: [`GestureInputView.swift`](https://github.com/carbjo/PocketShaver/blob/761d66fcb19920e84c6ae604c8b1ed866337adc8/SheepShaver/src/MacOSX/PocketShaver/Swift/Overlay/GestureInputView.swift).
- **Sierra Burkhart**, [PocketShaver](https://github.com/sierra760/PocketShaver): tricky cases for
  copying rectangles in QuickDraw, sound format reporting, a startup check for translated code,
  and 3D fog. Cronocide, RandoOnSteam and Alexei Svitkine carried the fog work into other
  projects, where we found more cases to test.
  Source: [rectangles](https://github.com/carbjo/PocketShaver/blob/ab461cfa7cf763f9af57db32ce507ccb7e50a182/SheepShaver/src/gfxaccel/nqd_metal_renderer.mm),
  [sound](https://github.com/carbjo/PocketShaver/blob/89e8932167f2db9081589c0f33e26b7f52968756/BasiliskII/src/audio.cpp),
  [startup check](https://github.com/carbjo/PocketShaver/blob/b4290ecad7441b507c3bd858accd50a0a6666980/SheepShaver/src/kpx_cpu/src/cpu/jit/jit-cache.cpp),
  [fog](https://github.com/sierra760/PocketShaver/blob/3fe2e329999aaeaa1503edf6e838c8d7697c142f/SheepShaver/src/gfxaccel/rave_shaders.metal).
- **[OpenPowerMac](https://github.com/codingncaffeine/OpenPowerMac)**: transparency and fog tests
  for our [Rage 128 graphics](SheepShaver/src/MacOSX/ati_pm4_metal.mm).
  Source: [`test_r128_3d.cpp`](https://github.com/codingncaffeine/OpenPowerMac/blob/4cb55335d96fe53affd071783ca76873c5631717/tests/unit/test_r128_3d.cpp).
- **John-Michael Mulesa (jm2)**, [RetroBoot](https://github.com/amcchord/RetroBoot): a
  transparency case, which reached us through
  [ClassicMac](https://github.com/amcchord/ClassicMac).
  Source: [commit](https://github.com/amcchord/RetroBoot/commit/df8d7d3c724bc411bcf2045ccba7c8955ea2cff9).
- **The [Linux](https://www.kernel.org/) PowerMac developers**, including Paul Mackerras and
  Benjamin Herrenschmidt: what the PowerBook's power manager commands mean, and how the sound chip
  is laid out.
  Source: [`via-pmu.c`](https://github.com/torvalds/linux/blob/adc218676eef25575469234709c2d87185ca223a/drivers/macintosh/via-pmu.c),
  [`awacs.h`](https://github.com/torvalds/linux/blob/adc218676eef25575469234709c2d87185ca223a/sound/ppc/awacs.h).
- **The [X.Org](https://www.x.org/) and [Mesa](https://www.mesa3d.org/) Rage 128 driver authors**:
  what the graphics chip's registers mean.
  Source: [`r128_reg.h`](https://gitlab.freedesktop.org/xorg/driver/xf86-video-r128/-/blob/524f48c4f7c89564d9d041cf49cafcd07b657868/src/r128_reg.h).
- **Isaac Braud**, [SheepRazor](https://github.com/ibraud/SheepRazor): AltiVec rounding, gamepad
  mapping, removing timers safely, a 300-texture drawing test for our Hosted OpenGL checks
  ([our tests](https://github.com/khawkins98/SheepStation/pull/209),
  [texture-rebinding checks](https://github.com/khawkins98/SheepStation/pull/214)), per-call OpenGL
  benchmarking ideas (`9f54a5ce`) for our profiling docs
  ([our docs](https://github.com/khawkins98/SheepStation/pull/215)) and CVA benchmark methodology
  ([benchmark harness](https://github.com/khawkins98/SheepStation/pull/248); the adapted
  `gl_context.cpp` CVA code is credited under Code we adapted), checking guest PC reporting on
  invalid opcodes and selectors
  ([our tests](https://github.com/khawkins98/SheepStation/pull/212),
  [fail-stop PC reporting](https://github.com/khawkins98/SheepStation/pull/213)), and tracing
  Ethernet multicast joins, leaves, and post-restart delivery
  ([our tests](https://github.com/khawkins98/SheepStation/pull/231)).
  Source: [rounding](https://github.com/ibraud/SheepRazor/commit/c663492868910ba524aa1f35d540fa70de54a757),
  [gamepads](https://github.com/ibraud/SheepRazor/blob/a7bcfd80fbcd0c861a686dd68fd7f61980783181/SheepRazor/src/gamepad/gamepad.cpp),
  [timers](https://github.com/ibraud/SheepRazor/blob/df1152d2ad84f69de176cb1c8ce7af0482689ca9/PLAN.md#L4670-L4683),
  [texture test](https://github.com/ibraud/SheepRazor/blob/ef60a89cb1b90673e35f355e313008d4c5c50f94/tools/gl/gltest/gltest.cpp#L2989-L3025),
  [GL benchmark](https://github.com/ibraud/SheepRazor/commit/9f54a5ce03710475f21f6f7a63badfe2479f2034),
  [strict mode](https://github.com/ibraud/SheepRazor/commit/453cafc6867291ddb271f92ca3126c5fab1881fd),
  [multicast](https://github.com/ibraud/SheepRazor/commit/91f2a88eba905b1a2a0cb385230cde14ffc55374).
- **Benjamin Herrenschmidt**, [Snow](https://github.com/twvd/snow): keeping long shared-folder
  names distinct and following DNS changes when your Mac switches networks.
  Source: [names](https://github.com/twvd/snow/commit/a405e4ab05b2902f8c183d55f0c69056194913f6),
  [DNS](https://github.com/twvd/snow/commit/acb229d380b406a3ac17080e7d8e813aafcf3fd4).
- **Glenn Schmidt**, [Snow](https://github.com/twvd/snow): catching quick mouse clicks.
  Source: [commit](https://github.com/twvd/snow/commit/f23dda7d781b317460cc4611fca4a65522bb4b98).
- **Bill Cavalieri**, [sheepforce](https://github.com/billcavalieri/macemu/tree/sheepforce):
  keeping queued sound from running ahead, handling Pause and Stop safely, keeping the host's and
  the Mac's rounding modes apart, a stress test for programs that rewrite their own code, and
  reporting median absolute deviation (MAD) timing spread for QuickDraw work
  ([our tests](https://github.com/khawkins98/SheepStation/pull/225),
  [patterned-fill measurement](https://github.com/khawkins98/SheepStation/pull/257)).
  Source: [sound](https://github.com/billcavalieri/macemu/commit/cb4fa43758d0a6ac495f776cd8a94a377b306609),
  [rounding](https://github.com/billcavalieri/macemu/blob/31205ecfe9f48bf496c06638c25fe59edaee9685/SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-fp-environment.hpp),
  [stress test](https://github.com/billcavalieri/macemu/blob/6e90d26cde9eb59c268f1a6a7c650000ca02e186/guest/sheepbench/suite_mmu.c),
  [timing spread](https://github.com/billcavalieri/macemu/commit/6e90d26cde9eb59c268f1a6a7c650000ca02e186).
- **[xenia-canary](https://github.com/xenia-canary/xenia-canary)** (Herman S., Reality and
  Shuren81): faster vector arithmetic, and checking device access on both sides of a guest page
  boundary ([our tests](https://github.com/khawkins98/SheepStation/pull/208),
  [Mach MMIO checks](https://github.com/khawkins98/SheepStation/pull/256)).
  Source: [first commit](https://github.com/xenia-canary/xenia-canary/commit/3906ff11ef93bcfe4cb1784ace26144356df3051),
  [second](https://github.com/xenia-canary/xenia-canary/commit/84b05bd20ae7b707d35fc88b01f6ff66310809f9),
  [page boundary](https://github.com/xenia-canary/xenia-canary/commit/7db37093dae81e91c60b7198d779d23b75d14631).
- **Ryan Houdek (Sonicadvance1)**, [FEX-Emu](https://github.com/FEX-Emu/FEX): counting the
  instructions a translator produces.
  Source: [`InstructionCountParser.py`](https://github.com/FEX-Emu/FEX/blob/6fa382e582db374b49bcc3b348fbb125d098c602/Scripts/InstructionCountParser.py).
- **ptitSeb and Yang Liu (ksco)**, [Box64](https://github.com/ptitSeb/box64): faster returns from
  functions in translated code, and deferring base-register updates across faulting stores behind
  our `stwu`/`stwux` guest PTE-repair retry tests
  ([our tests](https://github.com/khawkins98/SheepStation/pull/214),
  [write-count checks](https://github.com/khawkins98/SheepStation/pull/256)).
  Source: [`dynarec_arm64_00.c`](https://github.com/ptitSeb/box64/blob/909383569757d3fcac67df4b38ee9888f08ef5bf/src/dynarec/arm64/dynarec_arm64_00.c#L4524-L4544),
  [faulting store update](https://github.com/ptitSeb/box64/commit/663211c1e70ab33d7afde0139dd49b7b70c2a5ed).
- **[oaknut](https://github.com/merryhime/oaknut)** (Merry): a cross-check for encoding ARM64
  constants.
  Source: [`imm.hpp`](https://github.com/merryhime/oaknut/blob/94c726ce0338b054eb8cb5ea91de8fe6c19f4392/include/oaknut/impl/imm.hpp).
- **alollini**, [ShapeShiftShaver](https://github.com/alollini/ShapeShiftShaver) and
  [Ptolemy-Ports](https://github.com/alollini/Ptolemy-Ports): checking AltiVec rounding, a lead on
  a network packet overflow, refilling executable pages through aliases
  ([our tests](https://github.com/khawkins98/SheepStation/pull/208)), and dismissing a guest modal
  alert while a foreground app owns mouse capture
  ([our tests](https://github.com/khawkins98/SheepStation/pull/253),
  [live Cocoa focus-steal checks](https://github.com/khawkins98/SheepStation/pull/263)).
  Source: [rounding test](https://github.com/alollini/ShapeShiftShaver/blob/dffd84475b99ec3fe6cd4babce20bd9625d842a1/tools/probe/gen_cases.py),
  [overflow](https://github.com/alollini/ShapeShiftShaver/commit/fa0870f04fae8be8b5824ecbec7acef5dd65b320),
  [page reuse](https://github.com/alollini/Ptolemy-Ports/commit/0e039d5857a650c73e1c208723cde78626ab1c11),
  [`alertcheck.c`](https://github.com/alollini/ShapeShiftShaver/blob/608e906b371c4c9f79dd98fac5a5944d15531cdf/tools/lab/alertcheck/alertcheck.c).
- **[Unicorn Engine](https://github.com/unicorn-engine/unicorn)**: a second PowerPC to check our
  translator against.
- **nerdistmonk**, [basilisk68k](https://github.com/nerdistmonk/basilisk68k): the correct serial
  parity settings.
  Source: [`serial_unix.cpp`](https://github.com/nerdistmonk/basilisk68k/blob/f33c6a9b99bb6456a695e1527d66e21806be657b/src/Unix/serial_unix.cpp).
- **[Cronocide](https://github.com/Cronocide/macemu)**: a separate, earlier fix for the same ARM64
  lock.
  Source: [`sysdeps.h`](https://github.com/Cronocide/macemu/blob/ad80ac805bf0935e156684f69ed123a85af44ea2/SheepShaver/src/Unix/sysdeps.h).
- **fas-devbot**, [SavantEnvs/macemu](https://github.com/SavantEnvs/macemu): the approach behind
  our network fuzz test.
  Source: [`slirp_input_fuzz.c`](https://github.com/SavantEnvs/macemu/blob/274123c42cc5069fef65ecc100960e5a54ff3621/mayhem/slirp/slirp_input_fuzz.c).
- **Korkman**, [Korkman/macemu](https://github.com/Korkman/macemu): releasing held modifier keys
  across window focus changes, which led to our focus-loss fix and keyboard tests
  ([our fix](https://github.com/khawkins98/SheepStation/pull/207)), and an x86 precedent behind
  our ARM64 host-register preservation tests
  ([our tests](https://github.com/khawkins98/SheepStation/pull/208)).
  Source: [focus keys](https://github.com/Korkman/macemu/commit/3799defafac9e13146532430ef906c28959afe63),
  [host registers](https://github.com/Korkman/macemu/commit/58ec3ce67d8575ed9f608cd2830a3fabbc5bbc3e).
- **cafe-megabyte**, [MacQuadra](https://github.com/cafe-megabyte/MacQuadra): keeping left and
  right Control distinct when one is released while the other stays held
  ([our tests](https://github.com/khawkins98/SheepStation/pull/207)).
  Source: [`B2MacKeyboard.mm`](https://github.com/cafe-megabyte/MacQuadra/blob/80238bce0d4f2a8eff603f5ffdb89c8ea10e61b2/BasiliskII/src/iOS/Mac/B2MacKeyboard.mm#L17-L56).
- **R. Belmont**, [MAME](https://github.com/mamedev/mame): executable page refill and remap tests
  for translated code ([our tests](https://github.com/khawkins98/SheepStation/pull/208)).
  Source: [PPC page exits](https://github.com/mamedev/mame/commit/01736f8a33935e622a89fa073b455311a28a3340).
- **Eckhart Köppen (ekoeppen)**, [kanjitalk755/macemu](https://github.com/kanjitalk755/macemu):
  cancelling one serial direction under backpressure
  ([our tests](https://github.com/khawkins98/SheepStation/pull/208)).
  Source: [commit](https://github.com/kanjitalk755/macemu/commit/0d5cd71541a80d322b09051102a324d823d909c2).
- **Brian Peat**, [beige-box](https://github.com/peatlabs/beige-box): dual-port MIDI pacing behind
  our two-PTY serial isolation and reopen tests
  ([our tests](https://github.com/khawkins98/SheepStation/pull/208)).
  Source: [dual-port MIDI](https://github.com/peatlabs/beige-box/commit/5c3bf3748fa6677301944ab5ca6cb361ecafdd53).
- **Terence Ordona**, [tordona/macemu](https://github.com/tordona/macemu): checking that different
  path spellings of the same machine bundle still enforce a single writable owner
  ([our tests](https://github.com/khawkins98/SheepStation/pull/208)).
  Source: [commit](https://github.com/tordona/macemu/commit/8c1a1b12d529d567425352c3391868f656fdd35d).
- **Arnaud Verhille (habib256)**, [POM68K](https://github.com/habib256/pom68k): sweeping synthetic
  interrupts across permitted JIT loop exits and catching skipped polls
  ([our tests](https://github.com/khawkins98/SheepStation/pull/212)).
  Source: [deadline sweep](https://github.com/habib256/pom68k/commit/0246e50c5714914c78fd545e7f029d5845b5685e).

### The app and Guest Tools

- **Mihai Parparita**, [Infinite Mac](https://github.com/mihaip/infinite-mac): the idea behind
  Insert Software, structured resource views, and reading resource type and ID from the reference
  list rather than a stale `D3` register
  ([our tests](https://github.com/khawkins98/SheepStation/pull/211)).
  Source: [structured resource views](https://github.com/mihaip/infinite-mac/commit/196077b5cf0eb533fab7e4e7b759c8a12568ad96),
  [resource identity](https://github.com/mihaip/macemu/commit/678e5ca152943940ed11b83a7d873eb5949163fe).
- **cat7**, [macemu-cat7](https://github.com/cat7/macemu-cat7): floppy format geometry checks
  across 400, 800, 720, and 1,440 KiB images
  ([our tests](https://github.com/khawkins98/SheepStation/pull/211)).
  Source: [floppy geometry](https://github.com/cat7/macemu-cat7/commit/8649ba7d0e8a2b2ae3cf81dd66dd2dd4bc2118f9).
- **Jonathan Pepin**, [Okapia](https://github.com/jpep-in/okapia): separating bad extents, damaged
  catalogs, and unavailable or silent disk checkers across HFS Standard and HFS+
  ([our tests](https://github.com/khawkins98/SheepStation/pull/211)).
  Source: [HFS checker](https://github.com/jpep-in/okapia/commit/a5405af47f23e53ff1f8427fb0879c8b966cc849).
- **Eric Butler**, [AfterTalk](https://github.com/codebutler/AfterTalk): dual-fork and Finder
  metadata round-trip checks with truncated resource-map rejection
  ([our tests](https://github.com/khawkins98/SheepStation/pull/211),
  [File Manager pilot](https://github.com/khawkins98/SheepStation/pull/265)).
  Source: [archive and HFS support](https://github.com/codebutler/AfterTalk/commit/892527c93de30d3e9072981535b4bd9f554e5c28).
- **jarreboum**, [Retro68](https://github.com/jarreboum/Retro68): `Rez` nested-include dependency
  tracking contracts ([our tests](https://github.com/khawkins98/SheepStation/pull/211)) and live
  Retro68 `Rez` incremental rebuild verification for icon-only and menu-only edits
  ([live verification](https://github.com/khawkins98/SheepStation/pull/261)).
  Source: [`--depfile`](https://github.com/jarreboum/Retro68/commit/3213b554eab795435e7223ec35edef5f64fdad6f).
- **Guilherme Rambo** and **Sash Zats**, [VirtualBuddy](https://github.com/insidegui/VirtualBuddy):
  checking the version of Guest Tools, noticing changes to shared folders, and cancelling or
  retargeting a file drop before import
  ([our tests](https://github.com/khawkins98/SheepStation/pull/208),
  [live hdiutil file-drop checks](https://github.com/khawkins98/SheepStation/pull/263)).
  Source: [Guest Tools](https://github.com/insidegui/VirtualBuddy/blob/62822904bf5cbccadca719518281eff3efc67781/VirtualCore/Source/GuestSupport/GuestAdditionsDiskImage.swift),
  [shared folders](https://github.com/insidegui/VirtualBuddy/commit/ff855c2808ab4252f285e30db8db12a73298db7d),
  [file drop](https://github.com/zats/VirtualBuddy/commit/09df6a6df8242d171630cb1a5fda0e98fac46995).
- **George Böhnisch**, [Sprout](https://github.com/georgebohnisch/sprout): the ideas of limiting the
  width of screenshots for AI clients, skipping unchanged ones, waiting for a window,
  describing only the front window, reading files in pages, decoding static script dictionaries
  without launching an application, running AppleScript under a shared deadline with
  structured error stages (`compile`, `run`, `display`), and (from Sprout 0.5.7) MCP tool
  annotations with `openWorldHint`, optional post-action views (`then`) that preserve action
  success on follow-up capture failure, partial character counts on interrupted `type_text`, and
  per-argument schema descriptions. No code was used.
  Source: [`capture.c`](https://github.com/georgebohnisch/sprout/blob/38063041fd2735612a2c358583b0f1c710563fbf/native/classic/capture.c),
  [`dictionary.c`](https://github.com/georgebohnisch/sprout/blob/38063041fd2735612a2c358583b0f1c710563fbf/native/classic/dictionary.c),
  [`files.c`](https://github.com/georgebohnisch/sprout/blob/38063041fd2735612a2c358583b0f1c710563fbf/guest/files.c),
  [`script.c`](https://github.com/georgebohnisch/sprout/blob/38063041fd2735612a2c358583b0f1c710563fbf/native/classic/script.c),
  [`schema.c`](https://github.com/georgebohnisch/sprout/blob/ecbcc8d76582de853ef70304bc29fb57fa4b8f76/native/kit/schema.c),
  [`glue.c`](https://github.com/georgebohnisch/sprout/blob/ecbcc8d76582de853ef70304bc29fb57fa4b8f76/native/kit/glue.c),
  [`controls.c`](https://github.com/georgebohnisch/sprout/blob/ecbcc8d76582de853ef70304bc29fb57fa4b8f76/guest/controls.c),
  [native extensions](https://github.com/georgebohnisch/sprout/blob/ecbcc8d76582de853ef70304bc29fb57fa4b8f76/docs/native-extensions.md).
- **[UTM](https://github.com/utmapp/UTM)** (including **Steve Shreeve**) and
  **[OpenEmu](https://github.com/OpenEmu/OpenEmu)** (including **LorenzoRD2003**): design
  references for the library and app windows, separating DMA writes after code from overlapping
  writes, and double-launch lifecycle checks
  ([our tests](https://github.com/khawkins98/SheepStation/pull/208)).
  Source: [UTM](https://github.com/utmapp/UTM/blob/3d4b8d8cb1ce93a8b1a9610695c12487685f0c15/Platform/macOS/VMWizardView.swift),
  [OpenEmu](https://github.com/OpenEmu/OpenEmu/blob/1d205104640d8410659d321809889cbfd06b99a9/OpenEmu/LibraryController.swift),
  [DMA invalidation](https://github.com/shreeve/UTM/commit/d7e95cfe3b75e5761c11c40b07bd28aaad6dde1b),
  [double launch](https://github.com/LorenzoRD2003/OpenEmu/commit/cbe4ae34f30bb9682a03061e4871bd9943a264d6).
- **Connectix Virtual PC 6**: the inspiration for the Mac List.
- **Christian Bauer**, [Frodo](https://github.com/cebix/frodo4): opening settings files as
  documents, and a way for tests to report their result.
  Source: [`main.cpp`](https://github.com/cebix/frodo4/blob/b84b65ab703da91e3967a496d92a005bcb948993/src/main.cpp).
- **Alexei Svitkine**: the `.sheepvm` bundle that SheepStation can open.
  Source: [commit](https://github.com/cebix/macemu/commit/5b958defa7656e4d0134e0edd80ea3d2adca5539).
- **Tim McBride**, [Blue](https://github.com/mcbridet/Blue), and **Adam Lawson**,
  [Zac-OS-9](https://github.com/chromasystemprofessional/Zac-OS-9): design references for Seamless
  Mode, and Zac-OS-9's stale-frame probe checks behind our Hosted OpenGL frame-identity tests
  ([our tests](https://github.com/khawkins98/SheepStation/pull/209),
  [window-identity checks](https://github.com/khawkins98/SheepStation/pull/214)).
  Source: [Blue](https://github.com/mcbridet/Blue/commit/80bb5a81fcd90806182b0c9aa9de1e6173ccc7ce),
  [Zac-OS-9](https://github.com/chromasystemprofessional/Zac-OS-9/blob/a54809ce693927d5398482e48d589f2382aa97c9/tests/emulation/test_classic_probe.py#L91-L217).
- **DieHard and macTron**, [Mac OS 9 Lives](http://forums.macos9lives.com/): the recommendations
  behind System Preset.
  Source: [forum thread](http://forums.macos9lives.com/index.php?topic=570.0).
- **Edward Mendelson**: printing from Mac OS 9 to macOS, and VoiceOver notes.
  Source: [guide](https://mendelson.org/macos9osx.html).

### Research and tests

- **Elliot Nunn**: [NanoKernel](https://github.com/elliotnunn/NanoKernel),
  [OldKern](https://github.com/elliotnunn/OldKern),
  [powermac-rom](https://github.com/elliotnunn/powermac-rom),
  [tbxi](https://github.com/elliotnunn/tbxi) and
  [newworld-rom](https://github.com/elliotnunn/newworld-rom) explain how Apple's ROM starts a Mac.
  Our [boot sources](docs/newworld-boot/glossary-and-sources.md#published-sources) list what to
  read. [machfs](https://github.com/elliotnunn/machfs) builds disks for our tests.
- **The [68kMLA](https://68kmla.org/) community**: leads on the contents of the New World ROM.
  Source: [discussion](https://68kmla.org/bb/threads/picking-apart-the-newworld-rom.4101/).
- **Nikolai Vavilov (seishun)**: work on Japanese filenames, which led us to a bug where ア and ヂ
  opened the same file ([our fix](https://github.com/khawkins98/SheepStation/pull/142)). Mihai
  Parparita's follow-up helped too.
  Source: [patch](https://github.com/mihaip/macemu/pull/1),
  [follow-up](https://github.com/mihaip/macemu/commit/b7b5cb4a102c3cd9054f2667a6e4e71194a569d3).
- **Mathieu Tozer**, [classic-sdk](https://github.com/mathieutozer/classic-sdk): a test that
  Finder opens the right app from a shared folder.
  Source: [Beige Link protocol](https://github.com/mathieutozer/classic-sdk/blob/96da8abfb813b0a7795904da242f70b2dea5b753/Link/PROTOCOL.md).
- **Pit Förster**, [AppleBridge](https://github.com/LoetLuemmel/AppleBridge),
  [LoetLuemmel/macemu](https://github.com/LoetLuemmel/macemu), and
  [PocketBasilisk](https://github.com/LoetLuemmel/PocketBasilisk): timing mouse clicks inside Mac
  OS, inspiring our bounded guest-timed native pointer gesture RPC, clean-room Retro68 probe, and
  consent-gated MCP tool without guest software
  ([native gestures](https://github.com/khawkins98/SheepStation/pull/269)), separating keyboard
  layout mapping from key-hold duration (with discussion from Carl Björkman) for our keyboard tests
  ([our tests](https://github.com/khawkins98/SheepStation/pull/207),
  [live 9.2.2 German KCHR tests](https://github.com/khawkins98/SheepStation/pull/262)), splitting or coalescing
  binary RPC replies across byte boundaries
  ([our tests](https://github.com/khawkins98/SheepStation/pull/208)), verifying clean Ethernet
  state and zero stale callbacks across guest restarts
  ([our tests](https://github.com/khawkins98/SheepStation/pull/231)), and exercising Command-period
  cancellation during blocked guest operations with modifier release and non-polling timeout
  controls ([our tests](https://github.com/khawkins98/SheepStation/pull/253),
  [live OS takeover checks](https://github.com/khawkins98/SheepStation/pull/263)).
  Source: [article](https://td5.390er.de/applebridge/virtual-mouse-power-mac-g4-illustrator-8/),
  [German layout](https://github.com/LoetLuemmel/macemu/commit/22353535b3d399fe11b98100d44f7e6fbfff965c),
  [key timing](https://github.com/LoetLuemmel/macemu/commit/c7007bea092d13d009c17167f071b53cc6755410),
  [RPC framing](https://github.com/LoetLuemmel/AppleBridge/commit/941631d9ec78267ab55982c6d37b08d7b32a7ced),
  [ether reset](https://github.com/LoetLuemmel/macemu/commit/6674442ee9fef49cc7fdf302351f540303c56128),
  [PocketBasilisk](https://github.com/LoetLuemmel/PocketBasilisk/commit/0fdd94f7d4ab10995cfd8fef27ce92b63dde3e7d).
- **Joshua Liebowitz**, [taquitos/macemu](https://github.com/taquitos/macemu): measuring idle vs.
  animated desktop cursor update latency across pointer modes with a visible presentation witness
  ([our tests](https://github.com/khawkins98/SheepStation/pull/253)).
  Source: [cursor presentation](https://github.com/taquitos/macemu/commit/d718d1d0602ad98432f31b689d6249da6bcc22b2).
- **nfzerox**, [VirtualIntelMacOnAppleSilicon](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon),
  and **[touchHLE](https://github.com/touchHLE/touchHLE)**: OpenGL pointer-size checks,
  surface-ownership boundaries and typed guest call checks behind our Hosted OpenGL readback and
  bridge tests ([our tests](https://github.com/khawkins98/SheepStation/pull/209)).
  Source: [generator](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon/blob/25e336022d565c20c42aba18724ac9bb5e10f621/Source/scripts/generate-passthrough-opengl.py#L556-L571),
  [VRAM target](https://github.com/nfzerox/VirtualIntelMacOnAppleSilicon/blob/25e336022d565c20c42aba18724ac9bb5e10f621/Source/PassthroughOpenGL/direct-vram-render-target-host.c#L1-L21),
  [`abi.rs`](https://github.com/touchHLE/touchHLE/blob/ca1de89c578e79746f33c1332e28efd106c334ba/src/abi.rs#L258-L326).
- **Jackson Dam**, [32Silicon](https://github.com/JacksonDam/32Silicon): leaf-call and
  direct-readback notes that led to our vector-read page-touch and readback tests
  ([our tests](https://github.com/khawkins98/SheepStation/pull/209)), ATI record verification
  checks ([our tests](https://github.com/khawkins98/SheepStation/pull/214)), plus bridge boundary
  design and recorded-reference compatibility comparison methods that shaped our
  [Native Services architecture](docs/dev/NATIVE-SERVICES-ARCHITECTURE.md)
  ([architecture](https://github.com/khawkins98/SheepStation/pull/227),
  [overview diagram and website](https://github.com/khawkins98/SheepStation/pull/251)) and
  compatibility-suite design
  ([pilot](https://github.com/khawkins98/SheepStation/pull/235),
  [strict checks and Anchor B](https://github.com/khawkins98/SheepStation/pull/250),
  [Sound Manager pilot](https://github.com/khawkins98/SheepStation/pull/254),
  [File Manager pilot](https://github.com/khawkins98/SheepStation/pull/265),
  [OpenGL pilot](https://github.com/khawkins98/SheepStation/pull/267),
  [Event Manager pilot](https://github.com/khawkins98/SheepStation/pull/266)).
  Source: [`jit_leaf.h`](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/src/interp/jit_leaf.h),
  [`metal-gl.md`](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/docs/metal-gl.md#L145-L147),
  [`check_lion.py`](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/tests/check_lion.py),
  [`lion.md`](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/docs/lion.md),
  [`bridges.md`](https://github.com/JacksonDam/32Silicon/blob/c32c949ccf7595e0be7e7d2ee8a721cbffeffe29/docs/bridges.md).
- **[Darling](https://github.com/darlinghq/darling)** (Lubos Dolezel, Cristian Magherusan-Stanciu
  and contributors) and **Ben Letchford and contributors**,
  [Systemless](https://github.com/benletchford/systemless): Mixed Mode callback checks verifying
  argument order, callback globals (`r2`) and restored caller state
  ([our tests](https://github.com/khawkins98/SheepStation/pull/209),
  [live 9.2.2 probe](https://github.com/khawkins98/SheepStation/pull/250)), plus colored `srcXor`
  and `notSrcXor` QuickDraw fallback checks inspired by Sam's test
  ([our tests](https://github.com/khawkins98/SheepStation/pull/225)).
  Source: [`cfm_mm68k.c`](https://github.com/darlinghq/darling/blob/250f227f091b75bc6061dbea259346bfaa37a04c/src/frameworks/Carbon/LaunchCFMApp/cfm_mm68k.c#L358-L468),
  [`check_mixedmode.c`](https://github.com/darlinghq/darling/blob/250f227f091b75bc6061dbea259346bfaa37a04c/tests/ppc-cfm/check_mixedmode.c),
  [`mixed_mode.rs`](https://github.com/benletchford/systemless/blob/4364fa24d72260c537f0ac5c38a86228176f86eb/src/systems/macintosh/loader/ppc/tests/mixed_mode.rs#L1407-L1478),
  [colored XOR](https://github.com/benletchford/systemless/commit/cc3e4553a8611d0bc582c5a43c212478e8d51fb2).
- **startergo**, [startergo/ptolemy](https://github.com/startergo/ptolemy) (distinct from
  dadanobel's Ptolemy): odd-left-edge textured triangle clipping checks with untouched guard
  borders and FIFO marker progression
  ([our tests](https://github.com/khawkins98/SheepStation/pull/225)). Clean-room Rage128 tests only;
  proprietary assets excluded.
  Source: [odd-left-edge clipping](https://github.com/startergo/ptolemy/commit/cdfe4f3df0ee5af9a11ce8792d860402afabf9b7).
- **The [Granny Smith](https://github.com/pappadf/granny-smith) team**: notes that helped us test
  AppleTalk printing.
  Source: [LaserWriter notes](https://github.com/pappadf/granny-smith/blob/e1570d4804613fc8acea85ff3747095f884cdd5c/docs/reference/protocols/laserwriter-session.md).
- **pappadf**, [powerpc-sail](https://github.com/pappadf/powerpc-sail) and
  [powerpc-test](https://github.com/pappadf/powerpc-test): checking pending floating-point
  exceptions with `FEX` already set across `mtmsr` and `rfi`
  ([our tests](https://github.com/khawkins98/SheepStation/pull/212)).
  Source: [`feenable.S`](https://github.com/pappadf/powerpc-sail/blob/4c1778b0f3dc2e54e709b938090ca9ba38965641/test/feenable.S),
  [smoke vectors](https://github.com/pappadf/powerpc-test/tree/2b771c5b4821c7ae0178614a2bc004a79c90c9cd/vectors/smoke).
- **Jamie Honnaker**, [jhonnaker1/macemu](https://github.com/jhonnaker1/macemu): instruction-level
  expected-value controls behind our extended carry-chain Python model
  ([our tests](https://github.com/khawkins98/SheepStation/pull/214)).
  Source: [UAE instruction tests](https://github.com/jhonnaker1/macemu/commit/d2e43981de07b33cfa85e397c22aded7a9684872).
- **rickgcn**, [RustyPPC](https://github.com/rickgcn/rustyppc): deterministic timebase rollover
  checks for split and paired clock reads
  ([our tests](https://github.com/khawkins98/SheepStation/pull/214),
  [generated-PPC retry checks](https://github.com/khawkins98/SheepStation/pull/256)).
  Source: [delay loop](https://github.com/rickgcn/rustyppc/commit/bc03fd2e84d5500f07537e626b0a262f1c781faf).
- **Rithul Kamesh**, [dcompile](https://github.com/rithulkamesh/dcompile): perturbing supposedly
  dead incoming condition bits in differential JIT tests behind our CR0 live and dead controls
  ([our tests](https://github.com/khawkins98/SheepStation/pull/214)).
  Source: [`difftest.h`](https://github.com/rithulkamesh/dcompile/blob/baea95565ccfd7d18c5999dbbb29d5e0eab1257f/src/jit/difftest.h#L23-L142).
- **sirmick**, [mac-phoenix](https://github.com/sirmick/mac-phoenix): comparing synchronous and
  asynchronous guest Open Transport TCP echo with exact nonce and single-completion checks
  ([our tests](https://github.com/khawkins98/SheepStation/pull/231)).
  Source: [G3 TCP reproducer](https://github.com/sirmick/mac-phoenix/commit/35fc366f961fceac96525321b8a930788405c3da).
- **ryaxnb**, [Snow](https://github.com/ryaxnb/snow): testing live guest network recovery across
  isolated VDE link loss without rebooting
  ([our tests](https://github.com/khawkins98/SheepStation/pull/231)).
  Source: [VDE branch](https://github.com/ryaxnb/snow/commit/55283e1cac791f328c3fc80629fdf1533f15dd0f).
- **[Macintosh Garden](https://macintoshgarden.org/) volunteers**: preserving the applications and
  games in the [Software Library](https://khawkins98.github.io/SheepStation/software.html#library).

## Software that ships with SheepStation

- **Wolfgang Thaller and the [Retro68](https://github.com/autc04/Retro68) contributors** made the
  compiler we use to build Guest Tools and `SheepBatchImage`. The
  [Guest Tools notice](SheepShaver/tools/guest-tools-launcher/NOTICE.txt) covers the programs built
  here; the
  [SheepStation-Apps notice](https://github.com/khawkins98/SheepStation-Apps/blob/main/guest-tools/NOTICE.txt)
  covers the rest of that disc, and the Upgrade Disc bundles its own `NOTICE.txt` for
  `SheepBatchImage` (from `SheepStation-Apps`, GPL-2.0-or-later).
- The app includes many open-source libraries. Choose **Help → Third-Party Acknowledgements…** to
  see their names and licenses, or read the
  [bundled component list](SheepStation/DEVELOPMENT.md#bundled-component-licence-closure).
- The website lists [credits for its artwork](https://khawkins98.github.io/SheepStation/story.html#credits).

[`COPYRIGHT`](COPYRIGHT) holds the legal notices and [`COPYING`](COPYING) the license.
