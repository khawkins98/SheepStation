# Inert QEMU callback-order control

This proposes a synthetic control. It is not a Mac OS run, schema-3 qualification,
RAM mapping test, handler witness or launch packet. Nothing here launches QEMU.
Independent source and packet review, fresh preregistration and host admission
are required before any execution. Never reuse another run's token or release.

`fixture.py` generates two open PPC reset ROMs. They execute the same five
instruction callback sites, with one difference: at offset `0x188`, split uses a
branch to the next instruction and combined uses a nop. Split therefore expects
3+2 instructions across two TBs; combined expects one five-instruction TB. Both
then branch to the same separate four-instruction TB, executed exactly twice by a bounded loop. The plugin records each TB's
actual count, instruction addresses and words. Unexpected shape or source refuses.

The passive single-vCPU plugin tests registration ordering and scoreboard state
in both TB-execution and instruction callbacks. At the first TB, an unconditional callback sets the scoreboard; a TB conditional
and the following instruction conditional must both observe the set value. At the
separate TB, one conditional registration on one translated instruction is
executed twice: the first visit is armed, the second is cleared. An unconditional
sentinel on each visit proves that both execution points were reached. At instruction `0x188` the plugin leaves the scoreboard set; the split
case's next TB callback and both cases' next instruction callbacks must observe
it. On the second visit, the registered negative callback must remain absent, with
another unconditional sentinel. The checker requires every ordered event and word. This
models selected conditional-scoreboard behavior; it does not execute the schema-3
producer, exercise memory callbacks or establish its full state machine.

`python3 -m unittest discover -s SheepShaver/tools/experimental/wp4-callback-order -p test_offline.py`
checks both fixture images and synthetic positive and negative output mutants. A
separate synthetic API harness compiles the actual plugin registrations and
rejects deletion/reordering mutants; it does not run QEMU or guest code.
With installed macOS QEMU headers, from this directory compile with
`cc -std=c11 -Wall -Wextra -Werror -fPIC -shared -undefined dynamic_lookup
-I/opt/homebrew/include $(pkg-config --cflags --libs glib-2.0) probe.c -o probe.dylib`.
Compilation and synthetic tests are not a QEMU result. Generate ROMs with
`python3 fixture.py --layout split OUTPUT` and `python3 fixture.py --layout combined OUTPUT`;
retain and independently check both digests. The CLI checker requires matching
`--run` and `--layout` inputs and emits structural information only.

A future separately reviewed execution packet must bind the exact checkout and
source hashes, QEMU binary and plugin hashes, each ROM and actual argv, PID/birth,
fresh per-run token and complete output, plus bounded owned-process cleanup.
Confirm the real QEMU plugin-output channel and that the chosen termination
invokes exit callbacks. Missing, duplicate or ambiguous translations, stale
identity, mismatched PCs/words, dropped output, missing witness or end, overflow,
unexpected callback, or missing negative control refuses. Checker input is not
proof of its own custody. End denotes host process termination, not guest
shutdown. Mapping stability, Mac OS execution, handler retirement and
cross-emulator comparison remain unmeasured.
