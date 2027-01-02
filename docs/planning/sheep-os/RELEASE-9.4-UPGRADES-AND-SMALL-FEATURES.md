# SheepStation OS 9.4: Upgrades and Small Features

> **Status:** Decided by the maintainer on 31 December 2026: the release after 9.3 is called 9.4, and it is
> more than a repair release. The feature list below is **proposed**, except where a row says
> the maintainer chose it.
> **Parent:** [`README.md`](README.md)

## 1. Purpose

9.4 does two jobs. It makes a 9.3 Mac easy to keep up to date, and it collects small features that were
meant for 9.3 but were not ready, and that do not need to wait for 9.5.

It ships on one CPU. It has no new engine, JIT or memory-protection work.

**Rule for the list.** The repairs in section 2 must all land. Each feature in section 3 ships only when its own
check passes, and the release does not wait for any one of them.

## 2. Repairs that define the release

| What you can do | Today | Check |
|---|---|---|
| Move from 9.3 Beta 1 to 9.3, 9.4 and later, and skip a release | An equal version is refused, and the app knows no later version | Upgrade each pair on private copies. Refuse a downgrade before any write. |
| Update an app that is already installed | Refused | Update `SheepBatchImage`, keep user files, restart, use it and remove it |
| Upgrade after editing the Read Me or adding a label | The whole upgrade stops | Keep the edited file and finish the upgrade |
| Restore a disk backup or snapshot and see the right OS version | A restored disk can show the wrong version | Read the version from the restored disk's own record |
| Restore a backup or snapshot at any point of an install | Not covered by a test | Interrupt each step, restore and start the Mac |
| Read why a Mac did not start when its disk is in use | A draft is in [#402](https://github.com/khawkins98/SheepStation/pull/402) | Start a second Mac on one disk. The first keeps running and the message names the cause. |
| Use the MCP tools with a Mac you resumed or restored from a snapshot | Refused until the Mac is shut down. Fixed after rc.5. | Save and restore a Mac, then read its status and its screen through MCP |
| Convert a folder of pictures when a worker is lost | `SheepBatchImage` can stay busy until relaunch | Lose a worker on purpose. The app reports one failed file and carries on. |

## 3. Features

Most of these come from the 9.3 plan and from its two finished spikes.

| Feature | Evidence so far | Still needed |
|---|---|---|
| **Why CPU can read above 100%.** An info icon beside the reading in the library explains that 100% is one processor core. Chosen by the maintainer. | Written in [#404](https://github.com/khawkins98/SheepStation/pull/404), with unit tests | Land after rc.5. Settle a conflict with the upgrade hint, and pass `product-smoke`. |
| **Every Mac has NVRAM.** New Macs have it already. An older Mac that can have it gets it at its next start, unless its user chose **Off**. The clock then stays right while Mac OS sleeps, and OS 9.3 can be installed. Chosen by the maintainer on 2 January 2027. | Written, with unit and launch tests. In Mac OS 9.2.2 an older Mac got it at its first start and showed the right time asleep, and a Mac with **Off** kept its **Off**. The cause of the 12:00 AM clock was measured for [#439](https://github.com/khawkins98/SheepStation/pull/439). [How it behaves](../../newworld-boot/NVRAM.md#product-states-siliconsheep) | The clock asleep on the laptop machine type, and the notice seen in the running app |
| **Busy or stuck?** The host shows the last progress it saw and offers to wait or cancel. It never forces a quit. | [Spike 2](RISKS-AND-RED-TEAM-LEDGER.md#5-mandatory-pre-commitment-spikes) passed | A design in the app, and the idle cost |
| **What was it doing?** Keep the last few read-only reports of a stalled app on the host | Stack sampling worked in Spike 2 | A place to read them, and a limit on what they contain |
| **Install without swapping discs.** Attach the read-only app disk to a running Mac | [Spike 3](RISKS-AND-RED-TEAM-LEDGER.md#5-mandatory-pre-commitment-spikes) passed | Two waits, or guards, for the hangs that spike found |
| **One SheepStation CD.** Combine Guest Tools, SheepStation Apps, and versioned OS installers (9.3 to 9.6) on one read-only disc ([#434](https://github.com/khawkins98/SheepStation/issues/434)). | Separate builders and verifiers exist today; [#409](https://github.com/khawkins98/SheepStation/issues/409) and Spike 3 proved read-only companion attachment. | Unified schema and builder, decoupled host CA/time-zone delivery, faithful/enhanced gating, and optional Classic Finder layout polish (post-Beta-2). |
| **Bring one file back from a Spare Mac** | None. A Spare Mac refuses every host file path found except inserting a disc | A design. 9.6 document exchange also needs it. |
| **Memory advice before launch.** Read-only | None (**UNMEASURED**) | One app whose advice prevents a real failure |

### Small fixes noted while testing rc.5

Seen once each on a clean virtual Mac on 31 December 2026 (**VERIFIED**). All six were fixed on 1 January 2027,
after rc.5.

| What was wrong in rc.5 | Now |
|---|---|
| The orange quarantine banner said a downloaded engine usually will not start. It does start. | It says the built-in engine starts anyway, and when to use **Clear Quarantine** |
| macOS asks about the local network the first time a Mac starts from its own disk, and Mac OS 9 waits. No page said so. | In the release notes, FAQ, app guide and setup page |
| macOS wants **Open Anyway** again after every update. The release notes did not say so. | In the release notes, FAQ, app guide and download page |
| **Duplicate** in the Machine menu named the copy "Copy (Copy)" | The copy is named after its Mac |
| A suspended Mac was listed as "Stopped" until it was selected | The Library reads every Mac's snapshots when it opens |
| The third card of the New Mac assistant and the **Install** button of the 9.3 upgrade were partly out of view | Both are in view at the default window sizes |

**Left out on purpose:** contained modules and NativePhoto (9.5), a second CPU (its own schedule), `SheepNet`
(deferred until an app needs it), the media helper and shared windows (9.6).

## 4. Before release

- Run the 9.3 checks [G93-1, G93-2 and G93-6](RELEASE-9.3-RESILIENCE-AND-FOUNDATION.md#4-verification--acceptance-criteria-host-observed-witnesses) again.
- Test the download and the upgrade on a clean Mac that has never run SheepStation.
- Name the supported upgrade pairs in the release notes. Refuse the rest.
