# Synthetic host transfer-chain prototype

This isolated fixture tests a bounded inference rule: selected executed edges
must be consumed by actual arrivals before the same invocation can reach a
writer triplet. `HOST_CHAIN_ONLY` qualifies explicitly synthetic host evidence.
Runtime `caller_ready` is always false; `--require-caller` always refuses.
No shipping header, observer projection, packet/checker, CPU or JIT path imports
this prototype. Existing production observer semantics remain unchanged.

`chain_core.hpp` is a C++17 fixed-memory reducer (8 immutable registered block /
decode instances, 64 events), with sticky refusal, no allocation, and errno/input
preservation. Its invocation token is distinct from CPU/thread/depth/scope and
from compiled code identity. LR/SP equality and restoration supply no ancestry.
Each edge leaves a pending destination consumed once at a registered block entry.
Adjacent straight-line block crossings use explicit CONTINUE plus ARRIVAL;
midblock skips and selector bypasses refuse. Any gap, loss, owner/scope/depth or
invocation change, unregistered code instance, malformed identity, missing/wrong/
duplicate arrival or incomplete writer refuses. The immutable registry is copied;
it models executed compiled semantics, not event-time guest fetch/backing freshness.

The fixed synthetic edges are `00f0ff00 -> 00f10000`,
`00f10018 -> 00f104a8`, and `00f104a8 -> 00f10604`. The three targets are
fixture selectors, not authenticated runtime routine identities. The third edge
is an explicit direct branch; CONTINUE is reserved for contiguous block crossing.
I/B branch target arithmetic and XL form are checked locally; branch conditions,
CTR/LR target state and actual execution need B's independent native ledger and
the unchanged old packet checker. Selected callbacks alone never prove arrival.

Only the writer at `00f10604`, opcode `7d9903a6`, in the arrived writer instance
admits PRE/POST_ASSIGN/POST_NOTIFY. Packet `writer_helper` must equal
`synthetic-extracted-sdr1-prefix-7d9903a6`. This is a modeled declaration requiring
B's independent actual-helper audit; it does not cover general fallback. Unknown
fallback/exception/RFI/legacy runtime coverage is UNMEASURED, not silently admitted.
The labeled same-scope synthetic gap must refuse despite restored numerical state.

`check_chain.py` independently validates `ns-host-chain-v1` JSON and reduces all
rows without trusting the C++ verdict. Its `check(packet, expected)` requires
independently supplied exact nonce/run/cell/source/binary bindings. Bad bindings
and malformed types raise `ValueError`; structural refusals return a result with
`caller_ready=false`. The native runner binds those fields to actual snapshots,
process identity and independent execution ledger. A matching string alone is
not source/process attestation. The CLI rejects duplicate JSON keys and oversized
inputs; exit0 is HOST_CHAIN_ONLY, exit3 structural/runtime-caller refusal, exit4
harness identity or malformed input. Missing modeled-boundary declaration or
abnormal drain cannot qualify host evidence.

`test_chain_core.py` compiles an isolated UBSan driver and compares adversarial
vectors through both reducers, plus strict JSON/CLI controls. Every compilation,
input, stdout/stderr and numeric exit is retained under a printed private
`/tmp/ns-chain-core-*` root; sources/compiler/binary hashes are recorded before
execution. Missing compiler and compilation failure are nonzero UNMEASURED,
never passing skips. Test artifacts deliberately survive for evidence retention.

The native experiment uses real emitted host branches and extracted writer code,
with synthetic owner/memory and modeled boundaries. Independent controls must
verify actual arrivals/helper execution, equal original old packet bytes, fresh
per-cell invocation tokens, one frozen binary and interleaved positive/adversary
pairs. A host result establishes no guest boot, current v02.28 code/backing,
real exception/RFI coverage, native owner service, VM/File Mapping, game health,
observer cost or lifecycle acceptance.

Native integration in `test_native_chain.py` is mandatory on Darwin arm64. Only
that integration is skipped elsewhere, explicitly UNMEASURED; supported-host
compiler or execution failures remain failures. Direct `run_native.py` refuses
unsupported hosts with exit 3 and an UNMEASURED `REFUSAL.json`, before compiler
discovery or launch. Portable admission controls force Linux arm64 and Darwin
x86_64 at the real CLI boundary and tripwire compiler discovery/process launch.
The host-independent core, checker and admission controls still execute on Linux.
The core driver keeps its clang++ then c++ selection and strict warnings; each
receipt names the actual selected compiler, so one compiler does not qualify another.
