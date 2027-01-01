# Development & Debugging Tools

## Index — every script in this directory

This is the **repo-root** `tools/`. The emulator-side diagnostic toolchain is a *different*
directory with its own index: [`../SheepShaver/tools/README.md`](../SheepShaver/tools/README.md).
**Qualify a repo-root tool as `<repo-root>/tools/<name>`** in prose — a bare `tools/…` is
ambiguous between the two directories and has repeatedly been reported as "this tool does not
exist". Nothing checks this any more (the checker was archived in the 2026-09 freeze); it is now
a convention you keep by hand.

### Gates and repo hygiene

| Tool | One-liner |
|---|---|
| `tools/gates.sh` | Run a gate tier (`docs`/`inner`/`task`/`full`) — one `GATE` summary line per gate + a final `GATES <tier>: PASS\|FAIL` verdict; failing gate's tail on FAIL; non-zero exit on any failure |
| `tools/check_addresses_tsv.py` | Validate address TSV, generated codex sections and embedding; compile and exercise the real C++ symbolizer. Repo-root `make -C SheepShaver check-addresses-tsv`; regression controls: `make -C SheepShaver test-addresses-tsv` (also tool CI). Restored from the freeze archive for [#1394](https://github.com/khawkins98/NewSheep/issues/1394); numeric labels do not authenticate live address identity. |
| `tools/check_doc_links.py` | Every Markdown link in an active (non-archive) doc must resolve **as rendered** |
| `tools/check_no_conflict_markers.py` | Merge-conflict markers (`<<<<<<< `, `=======`, `>>>>>>> `) in tracked text, after a set shipped. Length-guards `=======` so a setext underline is not a false hit, prints the scanned denominator before the verdict, and treats **zero scanned files** as a hard FAIL |
| `tools/check_test_references.py` | Every unittest module, `test_*.py` path and runner-backlog entry named by a Makefile, `tools/gates.sh` or a workflow must exist. A required public-export check ([#3646](https://github.com/khawkins98/NewSheep/issues/3646)); existence only, not that the tests pass |
| `tools/check_claim_references.py` | Check the finite owner list in `tools/claim-reference-registry.json` against falsification-ledger status markers. Its receipt covers tagged references only; untagged prose remains **UNMEASURED** |
| `tools/env_inventory.py` | `list` scans the live tree for every `NS_*` the source reads. Source-name discovery is not a semantic coverage gate. `check` verifies every in-scope control in production source has an owning record, and that every record's `source_anchor` and printer anchor resolve in their declared files (`check-anchors` runs only that half). Records carry no line numbers ([#2033](https://github.com/khawkins98/NewSheep/issues/2033)): `where NS_NAME` prints the current `file:line`, and `migrate-anchors` converts a legacy `path:LINE` pin (e.g. from a branch older than [#2033](https://github.com/khawkins98/NewSheep/issues/2033)); `check-generated` checks exact YAML/index rendering parity; both run through `make -C SheepShaver test-tools-ci`; after editing owning YAML, regenerate with `python3 tools/env_inventory.py emit > SheepShaver/docs/DIAGNOSTIC-INDEX.md` |
| `tools/public_export.py` | Export one commit minus `tools/public-export.toml`'s exclusions into a plain directory for the public import ([#3646](https://github.com/khawkins98/NewSheep/issues/3646)); rewrites links into excluded files as pinned private-archive links, qualifies bare `#N` in Markdown as private-archive references, filters the claim registry, ships `[[replace]]` files such as the release-only `tools/public/CHANGELOG.md` at their target path, and with `--check` runs the doc checkers inside the export. See [`../docs/dev/PUBLIC-EXPORT.md`](../docs/dev/PUBLIC-EXPORT.md) |

The remaining archived doc gates, their unit-test suites and the handbook claim/receipt machinery were
archived in the 2026-09 process freeze — see
[`../docs/archive/2026-09-freeze/README.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/README.md) for what they
were, why they went, and how to bring one back.

### Address and ROM analysis

| Tool | One-liner |
|---|---|
| `tools/addr.py` | Address-space converter + range classifier — use INSTEAD of mental base arithmetic (ROM / guest virtual / guest physical / low memory / KDP-relative / host NATMEM are not interchangeable) |
| `tools/kdp-layout.py` | Print the canonical NanoKernel KDP / ECB cell map for a given base — the base has two easily-confused values, so never hand-compute a cell |
| `tools/m68k-dis.py` | 68k disassembler that boundary-splits A/F-line + `0x0fff` words — use INSTEAD of capstone-M68K, which mis-decodes `fe1f`-style words |
| `tools/ring-walk.py` | Scripted trace-ring analysis (`--window START:END`, `--r24-flow`, `--find-pc`, `--regs-at`) — point it at a boot log, ring dump, or slot rundir; never read raw ring text by eye |
| `tools/rom-analysis/` | Offline decompressed-ROM scripts (`disasm_rom.py`, `search_rom.py`, `find_writes.py`, `find_clr.py`, `map_traps.py`, `traps.py`) — see [`rom-analysis/README.md`](rom-analysis/README.md) |
| `tools/dump-manifest.sh` | ROM-dump provenance check against `/Users/Shared/macemu/dumps/MANIFEST.txt` (`--check` before tagging [RAW-ROM]/[PATCH] evidence) |

### Host-side capture and platform

| Tool | One-liner |
|---|---|
| `tools/virtual-mac/throwaway-mac.sh` | Run a command in a throwaway copy of a clean macOS virtual Mac; `guest_screen.py` beside it takes pictures, clicks and types there. See [`../docs/dev/VIRTUAL-MAC.md`](../docs/dev/VIRTUAL-MAC.md) |
| `tools/screenshot.sh` | Capture the guest display to PNG via an lldb framebuffer dump (no Screen Recording permission needed) — see below |
| `tools/test-sheep-net-module.sh` | Linux-only: build, load, transmit through, and unload the `sheep_net` kernel module |

### Elsewhere (the two you will reach for most)

| Tool | One-liner |
|---|---|
| `SheepShaver/tools/ss-slot-boot.sh` | Parallel-boot slot protocol wrapper (leased per-slot prefs/logs/diag, SIGTERM capture); `--expect 'PAT;;…' [--absent 'PAT;;…']` adds boot-log assertions with a `BOOT-VERDICT: PASS\|FAIL` exit — full doc: `SheepShaver/tools/README-slots.md` |
| `SheepShaver/tools/ss-reap.sh` | Reap stale slot leases (never global `pkill`) |

Everything else emulator-side — trajectory diffs, oracles, profile gates, disk crafting — is
indexed in [`../SheepShaver/tools/README.md`](../SheepShaver/tools/README.md); the diagnostic-knob
reference is [`../SheepShaver/docs/DIAGNOSTIC-INDEX.md`](../SheepShaver/docs/DIAGNOSTIC-INDEX.md).

## screenshot.sh — capture the guest display

Captures what the emulated Mac is showing, **without** macOS Screen Recording
permission, by dumping the guest framebuffer from the running SheepShaver
process and converting it to PNG.

```bash
./tools/screenshot.sh                    # → /tmp/sheepshaver_screen.png
./tools/screenshot.sh /path/to/out.png   # → custom path
```

How it works: SheepShaver maps the guest framebuffer at a fixed host address
(`NATMEM_OFFSET + mac_frame_base` = `0x400050590000` for the standard
800×600×32bpp mode). The script attaches lldb to the running process, dumps
the raw pixels, detaches (the emulator pauses ~100 ms), and writes a PNG.

Overrides via environment: `NS_FB_WIDTH`, `NS_FB_HEIGHT`, `NS_FB_ADDR`.

## JIT debugging environment variables

| Variable | Effect |
|---|---|
| `NS_USE_JIT=0` | Force interpreter-only execution |
| `NS_JIT_TRACE=/path` | Log every block dispatch (`I <pc>`) and JIT execution (`J <from> <to> ...regs`) — flushed per line so traces survive crashes |
| `NS_JIT_DEBUG_PC=<hex>` | Print every compile decision for one PC (cache hit/miss, fetch failure, failing instruction) |
| `NS_JIT_NO_OE=1` | Bisect switch: fall back to interpreter for OE=1 arithmetic (addco/subfco/...) |
| `NS_JIT_NO_ROM=1` | Bisect switch: keep Mac ROM interpreter-only (no ROM block compilation) |

## Differential trace debugging recipe

The most effective way to find JIT correctness bugs is a pair of profile-backed boots with unique
trace files:

```sh
ns_jit_ref_trace="$(mktemp "${TMPDIR:-/tmp}/newsheep-jit-ref.XXXXXX")"
ns_jit_bug_trace="$(mktemp "${TMPDIR:-/tmp}/newsheep-jit-bug.XXXXXX")"
SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --label jit-ref \
  --env 'NS_USE_JIT=1 NS_JIT_NO_OE=1' --setenv "NS_JIT_TRACE=$ns_jit_ref_trace"
SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --label jit-suspect \
  --env 'NS_USE_JIT=1' --setenv "NS_JIT_TRACE=$ns_jit_bug_trace"
```

Diff the traces by guest-PC position (not line number — block granularity differs).
   The first divergence in control flow or register state localizes the bug to one block.

The Mac ROM's built-in 68k emulator uses r24=68k PC, r27=68k opcode, r29=handler
address — the trace logs these, so 68k-level execution can be followed directly.
