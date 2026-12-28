# Hybrid Applications Contract v1.0: Package Format

**Status:** Frozen stable contract (`1.0`, no legacy shims) | **Date:** 2026-12-27
**Scope:** Two-fork classic Mac OS 9 `APPL` container, explicit `'cfrg'` 0 bounds, canonical `'ShHM'` manifest (`1.0`) with optional feature bits `0x0001` (`HYBRID_FEAT_VIEWPORT_TILES`) and `0x0002` (`HYBRID_FEAT_STREAMS`), optional `SHSG` v1 ECDSA P-256 publisher signature block, publisher trust/revocation store schema, and broker kill-switch rules.

**Backward-compatibility guarantee:** Hybrid `1.0` is a frozen stable contract. Minor revisions (`1.x`) may only add backwards-compatible optional fields, optional feature bits, or additive policy controls; they must never alter existing `1.0` wire layouts, manifest offsets, `SHSG` v1 byte format, or core module exports. Pre-release `0.1..0.4` packages and envelopes are rejected with `HYBRID_ERR_BAD_VERSION`.

See also: [Guest protocol (`1.0`)](guest-protocol.md) and [Module ABI (`1.0`)](module-abi.md).
Constants mirror [`SheepShaver/src/include/hybrid_abi.h`](../../../../SheepShaver/src/include/hybrid_abi.h) and [`SheepShaver/src/include/hybrid_approval.h`](../../../../SheepShaver/src/include/hybrid_approval.h).

## 1. Container Layout

A Hybrid `1.0` application is a classic two-fork PowerPC `APPL` (`Finder type = 'APPL'`).
For interchange outside HFS/HFS+, encode both forks in a valid MacBinary II archive with a valid CRC-16/XMODEM header checksum.

### 1.1 Data Fork

| Segment | Offset | Length | Notes |
| --- | --- | --- | --- |
| PEF container | `0` (`pef_offset`) | `pef_length` (`> 0`) | Executable loaded by Mac OS 9 CFM |
| Alignment pad | `pef_length` | `0..7` bytes | All zero bytes (`0x00`), aligning `payload_offset` to an 8-byte boundary |
| Trailing Wasm module | `payload_offset` | `wasm_len` (`> 0`) | Embedded portable WebAssembly module |
| Optional `SHSG` v1 block | `sig_offset` (`payload_offset + wasm_len`) | `sig_length` (`0` or `83..225`) | Appended tightly inside the payload slice immediately after the `.wasm` bytes |

Invariants:
- `pef_offset == 0` and `pef_length > 0`.
- `payload_offset == ((pef_length + 7) / 8) * 8` (multiple of 8 bytes; all padding bytes between `pef_length` and `payload_offset` must be `0x00`).
- `payload_length > 0`.
- `payload_offset + payload_length == data_fork_len` (no trailing unindexed bytes and no overflow).
- Unsigned packages (`sig_length == 0`): `sig_offset` must be `0`, and `wasm_len == payload_length`.
- Signed packages (`sig_length > 0`): `sig_length` must be in `83..225`, `sig_offset > payload_offset` (`wasm_len = sig_offset - payload_offset > 0`), and `sig_offset + sig_length == payload_offset + payload_length` (zero gaps, zero trailing bytes).

Because the `SHSG` v1 block resides inside the payload slice uploaded via `OPEN_CHUNK (flags=1)`, no wire protocol change is required. The host broker verifies `SHSG` v1 before spawning the worker and passes only `payload[0..wasm_len)` to `sheepstation-hybrid-worker`.

### 1.2 Resource Fork

Required resources:
- **`'cfrg'` ID `0`:** Code Fragment resource describing the PowerPC fragment at offset `0` with an **explicit nonzero `length = pef_length`**. `kWholeFork` (`0`) is strictly forbidden and must be rejected so CFM does not map the trailing Wasm payload or signature block. Canonical `CFragResource` layout matches `0.4` (32-byte header + 42-byte fixed member fields + 4-byte-padded Pascal name).
- **`'ShHM'` ID `128`:** Canonical 220-byte big-endian binary manifest defined in Section 2.

Duplicate `'ShHM'` ID `128` entries or missing required forks/resources are rejected.

## 2. Canonical `'ShHM'` ID 128 Manifest (`220` bytes, big-endian)

`1.0` carries no legacy shims: manifests declaring `format_major != 1`, `format_minor != 0`, `module_abi_major != 1`, or `module_abi_minor != 0` (including `0.1..0.4`) are rejected with `HYBRID_ERR_BAD_VERSION`.

| Offset | Size | Field | Type / Constraint |
| --- | --- | --- | --- |
| `0` | `4` | `magic` | ASCII `"SHM1"` |
| `4` | `2` | `format_major` | `u16`, must be `1` |
| `6` | `2` | `format_minor` | `u16`, must be `0` |
| `8` | `2` | `header_len` | `u16`, must be `220` |
| `10` | `2` | `flags` | `u16`, must be `0` in `1.0` |
| `12` | `2` | `required_features` | `u16`, unknown bits rejected (`1.0` defines `0`) |
| `14` | `2` | `optional_features` | `u16`, bit `0` (`0x0001`) = `HYBRID_FEAT_VIEWPORT_TILES` (`sh_render_tile`), bit `1` (`0x0002`) = `HYBRID_FEAT_STREAMS` (`sh_stream_commit` + `sh_stream_export`); any bit outside `0x0003` is rejected pre-execution |
| `16` | `2` | `min_sdk_major` | `u16` |
| `18` | `2` | `min_sdk_minor` | `u16` |
| `20` | `2` | `min_runtime_major` | `u16` |
| `22` | `2` | `min_runtime_minor` | `u16` |
| `24` | `2` | `module_abi_major` | `u16`, must be `1` |
| `26` | `2` | `module_abi_minor` | `u16`, must be `0` |
| `28` | `4` | `pef_offset` | `u32`, must be `0` |
| `32` | `4` | `pef_length` | `u32`, must be `> 0` and match `'cfrg'` 0 length |
| `36` | `4` | `payload_offset` | `u32`, 8-byte aligned after `pef_length` |
| `40` | `4` | `payload_length` | `u32`, must be `> 0` (`wasm_len` if unsigned, `wasm_len + sig_length` if signed) |
| `44` | `4` | `requested_mem_mib` | `u32`, nonzero upper request bound |
| `48` | `4` | `requested_timeout_ms` | `u32`, nonzero per-operation timeout request |
| `52` | `32` | `pef_sha256` | SHA-256 of `data_fork[0 : pef_length]` |
| `84` | `32` | `payload_sha256` | SHA-256 of `data_fork[payload_offset : payload_offset + wasm_len]` (excludes optional `SHSG` v1 block) |
| `116` | `64` | `package_id` | NUL-padded ASCII matching `^[a-z0-9][a-z0-9._-]{0,63}$`; non-zero bytes after the first NUL are rejected |
| `180` | `32` | `app_version` | NUL-padded printable ASCII (`0x21..0x7E`), non-empty; non-zero bytes after the first NUL are rejected |
| `212` | `4` | `sig_offset` | `u32`, `0` if unsigned; `payload_offset + wasm_len` if signed |
| `216` | `4` | `sig_length` | `u32`, `0` if unsigned; exact `SHSG` v1 byte length (`83..225`) if signed |

## 3. Canonical Package Digest

To avoid any hash cycle between variable-length DER signatures and `payload_length`, the canonical digest uses `m212` with `m212[40..44] = wasm_len` (identical to `manifest[0..212]` for unsigned packages, and invariant across signing or re-signing for signed packages):

```text
wasm_len = payload_length                          if sig_length == 0
wasm_len = sig_offset - payload_offset             if sig_length > 0
m212 = manifest[0..212] with u32_be(m212[40..44]) = wasm_len
canonical_package_digest = SHA-256(m212 || pef_sha256 || payload_sha256)
```

Renaming or moving the icon preserves `canonical_package_digest`. Modifying any byte of the PEF container, Wasm module, or covered manifest header changes the digest and invalidates both digest approvals and `SHSG` v1 signatures.

## 4. Optional `SHSG` v1 Publisher Signature Block

When `sig_length > 0`, `data_fork[sig_offset : sig_offset + sig_length]` must be a valid `SHSG` v1 block with a fixed 16-byte big-endian header followed tightly by `publisher_id`, `pubkey`, and `der_sig`:

| Offset | Size | Field | Type / Constraint |
| --- | --- | --- | --- |
| `0` | `4` | `magic` | ASCII `"SHSG"` (`0x53485347`) |
| `4` | `2` | `version` | `u16` BE, must be `1` |
| `6` | `2` | `alg` | `u16` BE, must be `1` (ECDSA P-256 SHA-256 X9.62 DER) |
| `8` | `2` | `pub_id_len` | `u16` BE, `1..64` |
| `10` | `2` | `pubkey_len` | `u16` BE, exact `65` (uncompressed X9.63 `0x04 \|\| X \|\| Y`) |
| `12` | `2` | `sig_len` | `u16` BE, `1..80` (ASN.1 DER ECDSA signature) |
| `14` | `2` | `reserved` | `u16` BE, must be `0` |
| `16` | `pub_id_len` | `publisher_id` | ASCII bytes matching `^[a-zA-Z0-9._-]{1,64}$` |
| `16 + pub_id_len` | `65` | `pubkey` | Uncompressed P-256 public key starting with `0x04` |
| `81 + pub_id_len` | `sig_len` | `der_sig` | X9.62 ASN.1 DER ECDSA signature |

Total length invariant: `sig_length == 16 + pub_id_len + pubkey_len + sig_len` (zero trailing bytes).

Verification rule:
- Signed message: exact 32-byte raw binary `canonical_package_digest`.
- macOS `Security.framework` verification: `SecKeyCreateWithData` (EC P-256 public key) + `SecKeyVerifySignature` with `kSecKeyAlgorithmECDSASignatureDigestX962SHA256` directly on the 32-byte raw `canonical_package_digest` (exact SHA-256 parity with `openssl dgst -sha256` and Python `cryptography` `Prehashed(SHA256)`).
- `pubkey_sha256` is the lowercase 64-char hex SHA-256 of the 65-byte uncompressed `pubkey`.

Malformed `SHSG` framing is rejected with `HYBRID_ERR_MALFORMED`. Cryptographically invalid signatures are rejected with `HYBRID_ERR_UNAPPROVED`.

## 5. Approval Store, Revocation, and Kill-Switch

The host approval store (`hybrid-approvals.json`, reloaded live on file stat change) contains zero compiled-in digest or publisher allowlists. Trust tiers grant sandboxed compute instantiation only (never filesystem, clipboard, or network authority).

Optional root JSON keys (unknown keys rejected, fail-closed on parse/stat error):
- `"kill_switch"`: boolean (default `false`). When `true` (or when `NS_HYBRID_KILL_SWITCH=1` or any unrecognized non-empty env value is set), all new launches are blocked immediately with `HYBRID_ERR_DISABLED`.
- `"entries"`: array of per-digest approval objects (`package_digest`, `package_id`, `status` in `approved|revoked|pending`, `trust_tier` in `official|third_party|local_dev`, `max_mem_mib` `1..4096`, `max_timeout_ms` `1..300000`, `allow_tiles` bool).
- `"trusted_publishers"`: array of publisher policy objects (`publisher_id`, `pubkey_sha256`, `trust_tier`, `max_mem_mib`, `max_timeout_ms`, `allow_tiles`). Both `publisher_id` and `pubkey_sha256` must match.
- `"revoked_publishers"`: array of strings (`publisher_id` or 64-hex `pubkey_sha256`, case-insensitive hex normalized to lowercase).

`OPEN_COMMIT` evaluation precedence:
1. Kill switch active (`NS_HYBRID_KILL_SWITCH` env or JSON `"kill_switch": true`) -> `HYBRID_ERR_DISABLED`.
2. If `SHSG` v1 is present: validate structure (malformed -> `HYBRID_ERR_MALFORMED`), verify signature over `canonical_package_digest` (invalid -> `HYBRID_ERR_UNAPPROVED`), compute `pubkey_sha256`. Check `revoked_publishers` (match `publisher_id` or `pubkey_sha256` -> `HYBRID_ERR_REVOKED`). Revocation always overrides both `trusted_publishers` and digest `entries`.
3. If per-digest `entries` has an explicit entry: `revoked` -> `HYBRID_ERR_REVOKED`, `package_id` mismatch -> `HYBRID_ERR_UNAPPROVED`, `pending` -> `HYBRID_ERR_PENDING_APPROVAL`, `approved` -> enforce entry limits.
4. Else if valid `SHSG` v1 matches `trusted_publishers` (`publisher_id` and `pubkey_sha256`) -> approved using publisher policy.
5. Else -> `HYBRID_ERR_UNAPPROVED`.

## 6. Frozen `1.0` Payload and Streaming Budgets

- Streaming chunk size: `32768` bytes (`32 KiB`).
- Streaming metadata cap (`NS_HYBRID_MAX_STREAM_META_BYTES`): `4096` bytes (`4 KiB`).
- Default production upload cap: `33554432` bytes (`32 MiB`).
- Explicit stress-policy override cap: `134217728` bytes (`128 MiB`).

## 7. Conformance Fixtures

Deterministic fixtures live under [`SheepShaver/tools/hybrid/fixtures/v1.0/package/`](../../../../SheepShaver/tools/hybrid/fixtures/v1.0/package/) and are indexed with SHA-256 digests in `contracts_v1_0.json`.
They are validated offline by `SheepShaver/tools/tests/test_hybrid_contracts_v10.py`.
