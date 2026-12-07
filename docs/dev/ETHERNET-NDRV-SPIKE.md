# Host-call Ethernet feasibility on Mac OS 9.2.2

**Live result, 2026-12-03.** Mac OS 9.2.2 installed a PCI interrupt handler
on the injected Ethernet device, received DHCP replies, reached Finder, and
completed token-verified TCP/HTTP fetches through slirp and an AppleTalk
Echo exchange through VDE, all with zero GMAC register accesses. The driver is opt-in under **Mac Settings → Networking → Ethernet adapter** for
Coherent Mac OS 9.2.2 Macs with separate storage and automatic ROM v02.28. Existing Macs use GMAC unless the adapter selection is changed.
The spike measurements below used base `c96ea3218`. Existing GMAC/VDE
acceptance has a separate issue. [#2853](https://github.com/khawkins98/NewSheep/issues/2853#issuecomment-7370915158)
· [#3580](https://github.com/khawkins98/NewSheep/issues/3580)

## PCI interrupt delivery and guest TCP

D3 repeated the legacy receive path with IRQ/PIC tracing. The run recorded
two host assertion edges consumed, zero deassertions, a still-set Ethernet
flag and zero native EtherIRQ entries. Those aggregate edges cannot be
attributed to individual Ethernet frames. E1 instead had the full PEF ask
Name Registry for the actual Ethernet node's `driver-ist` property, save and
replace its handler through DriverServices, and enable the returned set/member.
This required no fabricated interrupt tuple, GMAC registers or ROM patch.

A backend frame now asserts the device's PCI INTA wired to OpenPIC source
0x1c. The guest's handler claims the frame into private guest memory, calls
the PEF's receive dispatch between the guest-resolved OT interrupt functions,
and acknowledges on return. Unclaimed interrupts go to the saved handler
when present. The guest terminator disables the source and restores the old
tuple. Same-process Restart and faulted teardown are unqualified.

E1 on the installer ISO observed a guest-produced set `000e7af0`, member 1,
two 590-byte receives with completed guest dispatch, a subsequent guest DHCP
transmit and Finder READY. The first attempted publication, E, had invalid
buffer lifetime and was excluded. E1 retained the PEF for the lifetime of
the OF tree. [Guest wrapper](../../SheepShaver/tools/ether-ndrv/irq.s)
· [OF publisher](../../SheepShaver/src/machine/openfirmware_ci.cpp)
· [PCI device callback](../../SheepShaver/src/Unix/main_unix.cpp)

On a private copy of `macos922-productivity-photoshop701-appleworks62.dsk`,
v02.28, 256 MiB Coherent VM-on (guest policy, VM started), slirp and native
NVRAM wire off, IE5 requested `/fetch-60976953`. The local server completed
the 145-byte response with the matching token, the guest UI displayed its
title, DSErr stayed clean and authentic shutdown completed. Final GMAC
counters were 0 reads and 0 writes. The receipt is
`/Users/Shared/macemu/dumps/i2853-http-q0PZQt/pci/result.json`. This functional run used shared admission.

### Matched installed-disk runs

All four shared-admission runs used the same binary, installed image, slot,
Coherent VM-on arm, slirp backend and production native NVRAM on private
clones. All reached Finder, fetched their unique HTTP payload and shut down
cleanly. The B browser titles displayed the returned token. The control BAR
reads and writes certify that the observer was live. Receipts and emulator
logs are under `/Users/Shared/macemu/dumps/i2853-matrix-4jzlhD/functional-*`.

| Run | Driver | HTTP token | GMAC reads | GMAC writes |
| --- | --- | --- | ---: | ---: |
| A1 | GMAC | 91638185 | 83 | 229 |
| B1 | Injected | 17105037 | 0 | 0 |
| B2 | Injected | 33863325 | 0 | 0 |
| A2 | GMAC | 96373136 | 83 | 229 |

These runs used the 12,916-byte PCI PEF with SHA-256
`1bb5c62d5aa99406086bacc2db565daa1af9e11ec801426084640fedaa931957`.
The revised 12,964-byte PEF validates the guest dispatch vectors before
installation and rolls the guest IRQ registration back if native init
refuses. Its SHA-256 is
`a51e61133ccd21340e2c5bdfe4e487d3b9a4ed31599f790bbda374979be9788d`.

### Qualified Finder READY timing

The revised PEF passed the pre-registered 2+2 ABBA no-regression criterion.
Two GMAC calibration boots reached READY in 17.0 and 17.1 seconds. The
declared rule used the larger of that spread and 0.2 seconds, giving a
0.2-second allowance. All six boots used the same binary and source image,
guest-controlled VM started, native NVRAM on, slot 5, an exclusive measurement
lease, three quiet pre-run samples and a QUIET during-run load report.

| Run | Driver | READY wall seconds | HTTP token | Final GMAC reads / writes |
| --- | --- | ---: | --- | ---: |
| A1 | GMAC | 16.9 | 75175439 | 83 / 229 |
| B1 | Injected | 16.5 | 42225010 | 0 / 0 |
| B2 | Injected | 16.6 | 49115612 | 0 / 0 |
| A2 | GMAC | 17.7 | 22272448 | 83 / 227 |

The paired differences were −0.4 and −1.1 seconds. Both injected runs
displayed their response titles and completed guest interrupt dispatch.
All four fetched their run-specific response, recorded clean DSErr and
shut down cleanly. The control scoring required the completed HTTP response.
These two pairs establish the bounded no-regression result on this medium.
The criteria, admissions, per-run results and scoring script are in
`/Users/Shared/macemu/dumps/i2853-ready-uzWaPs/`.

### AppleTalk over an isolated VDE switch

The revised driver booted the same installed image with guest-controlled VM.
The first VDE run yielded only IPv4 traffic in the observation window. On a
fresh clone, opening the AppleTalk control panel displayed Ethernet and
elicited guest AARP and DDP traffic. A private peer learned guest address
65280.128, sent an Echo request from 65280.203 socket 221 to guest socket 4,
and received Echo reply function 2 with all 16 challenge bytes intact. The
captured reply carries the guest source MAC, both DDP addresses and both
socket numbers. The emulator recorded five completed guest interrupt
dispatches, zero GMAC reads and writes, and exited cleanly. The exchange
qualifies AppleTalk Echo on this isolated cable. AFP and same-process
Restart remain unmeasured.

To repeat the wire check, start a private VDE switch, run
`python3 SheepShaver/tools/ether-ndrv/aep_peer.py SOCKET ARTIFACT_DIRECTORY`,
and attach the PCI guest to the same switch through its VDE backend. Open
AppleTalk from the Apple menu's Control Panels submenu. The peer records
its random challenge before observing traffic and emits the reply frame
as hex on success. Artifacts from the measured exchange are under
`/Users/Shared/macemu/dumps/i2853-at-panel-CZLYpa/`.
[AppleTalk peer](../../SheepShaver/tools/ether-ndrv/aep_peer.py)

### Reproduce the PCI arm

The generator uses LLVM's PowerPC assembler, object reader and object copier
and checks the original PEF digest and absence of unresolved assembly
relocations. The classic driver still supplies CFM imports, OT exports and
DLPI. The extension adds code and zero-filled space for the handler and
aligned receive buffer.

```sh
trial_dir=$(mktemp -d)
python3 SheepShaver/tools/ether-ndrv/build.py "$trial_dir/ethernet.pef"
make -C SheepShaver e2e-net-fetch-922 SYSTEM=/path/to/installed-922.dsk \
  E2E_NET_FETCH_ARGS="--ether-pci-pef $trial_dir/ethernet.pef"
```

For installer discovery add `--env NS_2853_PCI_PEF=/absolute/path/to/ethernet.pef`
and `--env NS_2853_GUEST_IMPORTS=1` to the B command below. The following
sections' experimental bounds are historical results from the preceding arms.

## Guest-resolved imports and the first receive interrupt

D and D2 used the same installer, Coherent VM-on architecture, guest-controlled
VM policy, 256 MiB private prefs, slirp and 100-second observation window as
the discovery runs below. In both, the guest reported its own OT initialization
success and supplied the dispatch, OTEnterInterrupt and OTLeaveInterrupt
TVectors. The host accepted those vectors, and the exported InitStreamModule
returned 1 to its guest caller. The controls scored the same success boundary
from opposite directions. C4 on D's binary refused the unresolved legacy
lookup and returned host init failure. A5 on D2's binary used stock GMAC and
reached Finder. These are shared-lease outcome checks.

**First unserved event.** D2 recorded a 371-byte guest UDP frame from port
68 to 67 with BOOTP transaction ID `e736dcb8`. Slirp wrote a 590-byte reply
from port 67 to 68 with the same ID into the receive pipe. The receiver
observed readable data and posted `INTFLAG_ETHER`. The GMAC reporter sampled
the bit set. The native-op exit census counted zero EtherIRQ entries. Neither
guest import run acknowledged the receive offer or reached Finder READY
in 100 seconds. Both recorded clean live DSErr and zero GMAC reads/writes.
This narrows the receive failure to the interval between a posted host
Ethernet interrupt and guest service. Its causal relation to the Finder wait
is unmeasured.

**How the vectors cross the boundary.** The pinned full PEF's guest init
resolves the OT symbols and checks each result. At its call to the native
wrapper, r31 holds guest success and r3 holds the receive dispatch TVector.
The opt-in wrapper loads the two interrupt vectors from the guest TOC into
r4/r5, passes guest success in r6, and executes the existing native init
selector. A trace-only return after the outer guest function combines its
results witnesses what OT actually received. The host IRQ bracket requires
both interrupt vectors. STREAMS/DLPI remains guest-owned. The trial transmit
copy walks at most 64 mblks, resolves each guest span, and refuses frames
that exceed the host buffer. [Guest initializer](../../SheepShaver/src/EthernetDriver/ether.cpp)
· [Host bridge](../../SheepShaver/src/ether.cpp) · [Receive path](../../shared/Unix/ether_unix.cpp)

Reproduce D by adding `--env NS_2853_GUEST_IMPORTS=1 --env NS_ETHER_RX_TRACE=1`
to the B command below. The earlier discovery controls retain their original
meaning. For a subsequent delivery experiment the required witnesses are a
real guest interrupt entry, OT bracket, matching frame passed to the guest,
and a returned acknowledgment. The source has EtherIRQ dispatch in the
legacy level-1 handlers. Which guest interrupt handler actually owns this
event on the product arm remains unmeasured. The general QEMU trajectory
ladder returned UNDETERMINED for D. [Interrupt handlers](../../SheepShaver/src/emul_op.cpp)

| Same-build pair | Build ID prefix | Retained run directories under `/Users/Shared/macemu/dumps/` |
| --- | --- | --- |
| D/C4 | `9f70f674c4dd` | `i2853-D-933C4686-2EA6-477A-9BCC-45A58F676B12`<br>`i2853-C4-38879125-06B6-46EA-BA8D-81167BEB6484` |
| D2/A5 | `e39ef02bbbc1` | `i2853-D2-37128564-7D9B-4FF1-AA4B-380B62904059`<br>`i2853-A5-256ABF17-B1AB-4903-A540-508A5B466FCD` |

D2's evidence directory includes the instrumented diff and the four run
summaries. The remaining sections record the earlier discovery experiment.

## Guest discovery and failure control

All runs used the universal 9.2.2 installer ISO on read-only ATAPI,
`newworld-native-product-v0228`, its 256 MiB private prefs, slirp, and Coherent
Memory with the default guest-controlled VM policy. The launch logs identify
architecture `rom=v02.28 vm=on` and System `0x0922`. These are functional
boots on shared leases. Each had a 100-second watchdog, a unique label
matched against the launch record, `NS_UI_AUTH=1`, `NS_ETHER_DLPI_TRACE=1`
and `NS_TERM_DUMP=1`. The GMAC PCI function and BAR counters were live in all
arms. The trial changed the Ethernet node, gave the OT driver receive
ownership, and used two additional trace-only returns in the PEF to witness
the discovery calls. SHA-256 of the eight-word instrumented PEF reconstructed
from source is `ed48a8d2deab38333e0eaf41a5788dbbacc6f8b3809ec311399630b0c2633e76`.
No ROM changes were needed.

| Arm | Guest observation | GMAC reads / writes | Finder READY | DSErrCode |
| --- | --- | ---: | --- | --- |
| A, A2, stock GMAC | Control reached Finder on both builds | 39 / 137 each | Both | Clean |
| B, B2, B3, injected OT driver | ValidateHardware returned 0, GetOTInstallInfo returned a table, host init received the guest dispatch TVector | 0 / 0 each | 0 of 3 | 0x000a in all three |
| C, refuse null CFM vectors | Host lookup returned 0, DLPI reported init result 0 | 0 / 0 | Yes | Clean |

In B2 and B3 the host's first lookup was `OTKernelLib::allocb`. Both
`gsl_tvect` (GetSharedLibrary) and `fs_tvect` (FindSymbol) were zero.
The recorded run mode was 0, so FindLibSymbol took the PPC path (the
68k emulation-operation branch requires 2). The legacy guard compares the
wrapper **functions** to null. The compiler warns that both comparisons
are always false. The PPC call helper then reads the entry and TOC through
the supplied TVector. The first illegal-opcode receipt followed at
`pc=ffc10000`. The live DSErr sample caught 0x000a even though it later
cleared to zero. The current QEMU trajectory ladder returned UNDETERMINED
and has no landmark for this provider. [CFM lookup](../../SheepShaver/src/macos_util.cpp)
· [PPC call helper](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)

The C arm returned an ordinary lookup failure before making the nested call.
This control reached Finder with the driver closed. A viable implementation
still needs authentic guest-resolved OT function vectors, successful module
initialization, and a guest receive acknowledgment. Counted zero GMAC accesses
already distinguish the candidate from the stock control during boot. The
failed READY criterion stopped the experiment before network acceptance or
an exclusive timing ABBA.

### Retained evidence

On the maintainer host, each directory below lives under
`/Users/Shared/macemu/dumps/`. Its timestamped child holds the launch record,
private prefs, host conditions, watchdog verdict and full boot log. Match
the full UUID in `expected-label` to `launch.label` before scoring.
The C directory also contains the final instrumented source diff
(`experiment.patch`) and the B trajectory diagnostic. Build IDs are the common `macho-loaded-v1` digest prefixes of each pair.

| Pair and build ID | Retained run directories |
| --- | --- |
| A/B · `a04a14153bc3` | `i2853-A-BD5086BC-E7C0-40E2-84AC-92957DD570FB`<br>`i2853-B-DEA1F533-8AA9-4730-8906-91EEC94775B6` |
| A2/B2 · `34020879d43e` | `i2853-A2-897B89EE-E4CC-4349-8C91-00D850018AAA`<br>`i2853-B2-65D30983-1922-4913-AFAC-7F19465BA49B` |
| B3/C · `b2954edc1caa` | `i2853-B3-B7A6177A-4A35-4F11-82B1-DFF09D4B7036`<br>`i2853-C-E477EFDB-BFEA-4CAC-A564-2674EEF260DA` |

The standalone `test_dev_gmac` and `test_openfirmware_ci` executables both
passed on the final instrumented tree.

### Reproduce the discovery run

Build the research worktree with `make -C SheepShaver build-ss`. Use the
following for B, substituting a freshly generated label and a new retention
directory each time. For A omit the trial flag. For C also pass
`--env NS_2853_REFUSE_NULL_CFM=1`.

```sh
retention_dir=$(mktemp -d)
SheepShaver/tools/ns-boot-lock.sh shared --purpose "#2853 discovery" -- \
  SheepShaver/tools/sheep boot --profile newworld-native-product-v0228 \
  --optical "$(SheepShaver/tools/sheep resolve iso-922)" --timeout 100 \
  --label "i2853-$(uuidgen)" --env NS_ETHER_DLPI_TRACE=1 --env NS_UI_AUTH=1 \
  --env NS_TERM_DUMP=1 --env NS_2853_ETHER_NDRV=1 -- --retain-to "$retention_dir"
```

## Offline toolchain trial

The Unix build selects `USE_ETHER_FULL_DRIVER`. Its 11,780-byte
`EthernetDriverFull.i` decodes byte-for-byte to the checked-in
`EthernetDriver/ethernet.ndrv`. The 682-byte stub shares its export names
but puts the STREAMS implementation on the host. The full module keeps DLPI,
queue operations and protocol binding in guest code. Its service description
advertises `otan`, and its exports are `TheDriverDescription`,
`ValidateHardware`, `GetOTInstallInfo`, `InitStreamModule` and
`TerminateStreamModule`. This is a different entry contract from the video
driver's `DoDriverIO`. [Driver source](../../SheepShaver/src/EthernetDriver/Ethernet.cpp)
· [Unix selection](../../SheepShaver/src/Unix/sysdeps.h)

Run the following from the repository root with Python 3. It builds the
candidate in memory. The digest pins the historical CodeWarrior image and
the entry checks pin both the instruction boundaries and the original XLM
target at each site. Each replacement returns through the caller's LR before
the wrapper touches the stack or changes the guest TOC. The selector numbers
and FN=1 return convention are specific to this source revision.
[Selector order](../../SheepShaver/src/include/thunks.h)
· [Opcode encoder](../../SheepShaver/src/thunks.cpp)
· [EXEC_NATIVE dispatch](../../SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp)

```python
from hashlib import sha256
from pathlib import Path
import re
import struct

src = Path("SheepShaver/src")
original = (src / "EthernetDriver/ethernet.ndrv").read_bytes()
full = (src / "EthernetDriverFull.i").read_text()
assert original == bytes(int(x, 16) for x in re.findall(r"0x([0-9a-fA-F]{2})", full))
assert sha256(original).hexdigest() == "2f785f7e73a92c25b01ca2a0e403c99bf103d0abbaff48dcc1d416cebbc0f144"
candidate = bytearray(original)
# (PEF file offset, XLM target, native selector)
entries = [(0x240, 0x28c0, 9), (0x290, 0x28c4, 10),  # init, term
           (0x2e0, 0x28b0, 4), (0x330, 0x28b4, 5),   # MAC, add multicast
           (0x380, 0x28b8, 6), (0x3d0, 0x28bc, 7)]   # del multicast, send
for offset, xlm, selector in entries:
    assert struct.unpack_from(">I", original, offset)[0] == 0x7c0802a6
    assert struct.unpack_from(">II", original, offset + 24) == (0x80000000 | xlm, 0x80402808)
    struct.pack_into(">I", candidate, offset, 0x18001002 | (selector << 6))
assert len(candidate) == 11780
print(sha256(candidate).hexdigest())
```

Candidate SHA-256: `e52067a627c9308a113a5a83bcb6c5fac4513a18a0e3c106d212211c9073891f`. Only six code
words change. The loader, packed data, relocations and exports retain their
original bytes. This sizes the packaging work for a fixed artifact. A source
change to the guest module would need a separate reproducible build.

## Original discovery criteria

1. **Discovery.** The product builds `/pci@f2000000/ethernet@d` with
   `compatible=gmac`, which matches the ROM's `lanLib,AAPL,MacOS,PowerPC`
   parcel. Historical SheepShaver publishes its OT PEF under
   `driver,AAPL,MacOS,PowerPC` on a network node. In B, change only that
   Ethernet node's match identity and publish the candidate using the
   historical property. Keep the PCI topology and an instrumented GMAC BAR
   present to catch an unexpected Apple driver. Count guest entry at
   ValidateHardware/GetOTInstallInfo and successful InitStreamModule.
   Publication alone cannot establish that OT selected this module.
   [OF tree](../../SheepShaver/src/machine/openfirmware_ci.cpp)
   · [Historical registration](../../SheepShaver/src/name_registry.cpp)
2. **Initialization.** The full driver passes a guest receive dispatch TVector
   to native init. The host resolves OTKernelLib and OTKernelUtilLib symbols
   with FindLibSymbol. Record init entry, lookup result and successful return
   separately. Early nested CFM calls are a known concern in the video
   generator. If init stalls, localize the lookup before changing the PEF.
   [Host init](../../SheepShaver/src/ether.cpp) · [Video precedent](../../SheepShaver/tools/gen_video_ndrv.py)
3. **Receive ownership.** A attaches gmac_host_rx before EtherInit. B must
   select one receive owner. On the legacy path the receiver sets INTFLAG_ETHER
   and waits for int_ack. EtherIRQ enters OT interrupt context, dispatches
   guest packets and acknowledges the receiver. Trace the flag, guest-side IRQ
   service, dispatch TVector and acknowledgment for the same frame. A working
   transmit selector alone could leave the receiver blocked on its first frame.
   [Bridge attachment](../../SheepShaver/src/Unix/main_unix.cpp)
   · [Receive thread](../../shared/Unix/ether_unix.cpp)
   · [Legacy interrupt service](../../SheepShaver/src/emul_op.cpp)

## Original installed-disk acceptance criteria

Start with discovery on universal Mac OS 9.2.2, v02.28, Coherent Memory,
product profile, 256 MiB and per-run private media/prefs. Record the medium
identity, effective VM policy and guest state. Keep A and B on one fresh
binary, with the research switch unset in A. Count *all* accesses to the
GMAC BAR from before boot through network verification in both arms. Positive
reads and writes in A certify the counter. Missing coverage makes B unmeasured.

For acceptance, use the same bootable installed 9.2.2 medium with the test
browser for all four runs in A-B-B-A order. Pin the VM arm and backend, verify
launch identity, and pre-register the allowed READY timing noise from matched
controls before running B. Require READY and clean DSErr in each run, B's
successful OT init, zero B GMAC reads/writes and a run-specific HTTP request
and response. Reuse the local fixture, and require the guest browser to show
the returned token as well. The starting harness required GMAC-specific packet
receipts and treated GMAC-off as disconnected. Give B its own positive driver
receipts. TCP on slirp establishes only that protocol/backend pair. AppleTalk
needs a separate VDE peer exchange with guest-visible payload verification.
[Network fixture and scoring](../../SheepShaver/e2e/run_net_fetch_922.py)

Stop the swap if it requires a patch in 0x310000–0x330000, fabricated OF
properties outside the Ethernet node, or READY regresses beyond the declared
bound. A loader or IRQ failure is a localized research result. The installed-disk runs and installer discovery runs are identified above.
