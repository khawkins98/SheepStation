# VDE guest-recovery qualification

Issue [#891](https://github.com/khawkins98/NewSheep/issues/891) requires a real Mac OS guest to send and receive after VDE endpoint replacement,
without restarting SheepShaver. `vde-guest-peer.cpp` observes that at the switch boundary.
Host counters cannot prove that Mac OS loaded its driver and authored a frame.

Build the observer from `SheepShaver/`:

```sh
make build-vde-guest-peer
build/host-tests/vde_guest_peer /path/to/vde.sock 60
```

The timeout is 1–300 wall-clock seconds. Exit 0 observes the qualified AppleShare lookup; exit 4
does not. Exit 4 alone does not prove failed reconnect: first show that the same guest action sent
traffic before loss.

Only the measured 60-byte AppleTalk NBP lookup for `=:AFPServer@*` qualifies; other guest-MAC
traffic does not. `--first` exits after that lookup so a lifecycle runner can replace the endpoint.
`--echo-first` returns it from controlled peer `52:54:00:12:34:57`. With `NS_ETHER_RX_TRACE=1`,
`result=guest-driver-returned` proves the recovered inbound driver boundary, not AppleTalk-server
emulation.

The recovery runner uses the built peer and native shared-memory console.
It binds the console to the emulator PID after the first idle marker. The
8.6 guest can omit READY before Finder interaction, so navigation requires
three consecutive observations of the 800 by 600 Finder desktop with
File and Special menus. A slot label, run directory or PID change
invalidates permission to signal the guest.

## Qualification result (2026-08-11)

The initial controlled `timescale=1`, `network=vde` boots reached Finder but
correctly failed to qualify as traffic producers:

| Guest fixture | Observation | Guest-side liveness control |
|---|---|---|
| NewWorld Mac OS 9.2.1 (`heavy-finder`) | 70 s, 0 guest frames | READY reached; no `NS_ETHER_DLPI_TRACE` initialization or `NS_ETHER_TX_TRACE` transmit |
| OldWorld Mac OS 8.6 (`oracle-86-cfm-watch`) | 80 s, 0 guest frames | READY reached; no DLPI initialization or transmit |

VERIFIED: both fixtures booted but their providers were inactive, so neither zero-frame run tested
reconnect. The qualified gate activates the OldWorld provider through Mac OS.

`make test-vde-guest-recovery` activates Ethernet through the Mac OS 8.6 AppleTalk control panel
and selects AppleShare in Chooser. It:

1. observes a guest-authored NBP frame before loss;
2. replaces the private VDE 2.3.3 switch and requires a recovered connection;
3. repeats the same guest action and observes another guest-authored NBP frame;
4. returns that frame from the controlled peer and requires
   `result=guest-driver-returned` from the recovered inbound path; and
5. first runs `test-vde-reconnect`, whose two flaps plus explicit reset require
   exact `opens=4 closes=4 live=0` ownership.

The guest arm ends its private diagnostic boot with exact-PID SIGTERM because Chooser holds the
event loop during an unsuccessful NBP search. This is cleanup, not shutdown evidence; the
prerequisite lifecycle arm owns the balanced-teardown claim.

QEMU does not share SheepShaver's libvdeplug connection owner, so the real VDE switch and controlled
peer are the boundary oracle. `NS_ETHER_DLPI_TRACE` and `NS_ETHER_TX_TRACE` establish driver and
transmit liveness.

## Definition of done

On a disposable disk clone, activate networking through the Mac OS UI and record the guest action.
In one emulator lifetime, prove:

1. the peer receives guest-authored traffic before loss;
2. replacing the endpoint produces a bounded outage;
3. the same guest producer resumes after the reconnect generation changes;
4. a controlled peer frame returns from the guest-driver callback;
5. repeated replacement and shutdown preserve the descriptor/thread counters
   required by `test-vde-reconnect.sh`.

The composed target measures all five. It changes settings only through VNC/ADB and observes the
real switch; it never writes guest network state or manufactures guest transmit/protocol success.
The peer-authored inbound frame is an explicit boundary control.
