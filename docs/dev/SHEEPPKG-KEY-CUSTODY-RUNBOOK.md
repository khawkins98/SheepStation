# SheepPkg v2 Key Custody and Operator Recovery Runbook

> **Status:** Active (Beta 1 default: release-pinned SHA-256; ECDSA P-256 signing optional)
> **Scope:** Default release-pinned SHA-256 Upgrade Disc verification for OS 9.3 Beta 1, plus optional operational procedures for ECDSA P-256 package signing keys and the persisted `"sheepstation-sheeppkg-trust/1"` trust store (`#333`, `#361`).

## 0. Release-Pinned SHA-256 (Default for OS 9.3 Beta 1)

For **OS 9.3 Beta 1**, SheepStation verifies Upgrade Discs using **release-pinned SHA-256 digests** embedded in each SheepStation release (zero private keys to generate, store, or rotate):

- `verify_and_pin_pinned_upgrade_disc` (`SheepStation/core/src/sheeppkg_v2.rs`) verifies the catalog JSON bytes against an exact 64-character lowercase SHA-256 digest (`key_id = "release-pinned-sha256"`), then runs the exact same checks as the signed path: `enhanced` profile admission, forward-only OS version check, full media image SHA-256 check, offline data/resource fork and Finder metadata verification, dependency checks, and TOCTOU-free immutable pinning.
- This keeps authenticity tied to the SheepStation release itself (the same lightweight model used for Guest Tools v14 via `guest-apps.lock.json`) while preserving full fork-integrity and downgrade protections.

The ECDSA P-256 signing and persistent trust-store sections below remain implemented and tested, and are **optional (deferred until/unless standalone out-of-band Upgrade Discs are distributed independently of SheepStation releases)**.

## 1. Optional ECDSA P-256 Custody Boundary and Key Ownership

SheepPkg v2 separates **out-of-band root trust authority** from **package signing keys**:

- **Production private key ceremony is strictly maintainer-owned.** Generating, storing, backing up, and signing with production ECDSA P-256 private keys (both the out-of-band root trust authority key and package signing keys) happens outside this repository under maintainer hardware/offline custody. Never commit production private keys, Keychain exports, or private signing automation into git, and never fabricate production key custody in tests or CI.
- **Automated tests use `EphemeralTestKeypair` only.** All automated rehearsals in `SheepStation/core/src/sheeppkg_v2.rs` generate non-persistent in-memory P-256 keys via `SecKeyCreateRandomKey` (`kSecAttrIsPermanent = false`) solely to verify the trust-store state machine and fail-closed controls.
- **Strict domain separation:**
  - Package manifests (`"sheepstation-sheeppkg-v2/1"`) verify under context `"SSPKG-V2-MANIFEST"`.
  - Trust-store updates (`"sheepstation-sheeppkg-trust/1"`) verify under context `"SSPKG-V2-TRUST-STORE-UPDATE"` against the out-of-band root authority only.
  - A package signing key (retiring, active, or compromised) and a package disc manifest have **zero** authority to add, replace, or un-revoke trust-store entries.

## 2. Persistent Trust Store Format (`"sheepstation-sheeppkg-trust/1"`)

Defined in `SheepStation/core/src/sheeppkg_v2.rs` and inventoried in [`PERSISTENT-FORMATS.md`](PERSISTENT-FORMATS.md):

- **Fields (`#[serde(deny_unknown_fields)]`):**
  - `schema`: `"sheepstation-sheeppkg-trust/1"`
  - `epoch`: `u64` monotonically non-decreasing rollback counter
  - `keys`: array of `PersistedTrustedKey` (`key_id`, `pubkey_x963_hex` [130 lowercase hex chars, `04` uncompressed X9.63 prefix], optional `allowed_packages`, `added_epoch <= epoch`)
  - `revoked_key_ids`: array of explicitly revoked `key_id` strings (retained cumulatively across updates)
- **Atomic persistence:** Writes to a new `0o600` temp file in the same directory, calls `fsync` on the file, renames over the target path, and calls `fsync` on the parent directory. Refuses symlinks, non-regular files, unknown fields, unknown schemas, duplicate `key_id` values, uppercase or malformed public keys, and `epoch < current_epoch`.
- **Fail-closed verification:** Packages signed by any key in `revoked_key_ids` (or omitted from `keys`) are rejected in both `verify_and_pin_package_media` and `PackageAdmission` (`admit_package_with_trust`), **including media previously cached or pinned on disk**.

## 3. Operator Playbooks

### 3.1 Planned Key Rotation (Dual-Key Overlap)

Use planned rotation when replacing a healthy signing key on a scheduled cadence:

1. **Pre-rotation overlap (`epoch = N + 1`):** Maintainer issues an out-of-band root-signed `"sheepstation-sheeppkg-trust/1"` update adding the new `key_id` (`added_epoch: N + 1`) while retaining the outgoing `key_id` in `keys`. Both old and new signed Upgrade Discs verify cleanly while users transition.
2. **Cutover signing:** Sign new Upgrade Discs with the new private key. Keep the outgoing key ID out of `revoked_key_ids` if it was not compromised.
3. **Retirement (`epoch = N + 2`):** Once the overlap window closes, maintainer issues an out-of-band root-signed update removing the outgoing `key_id` from `keys` (`revoked_key_ids` unchanged). New discs signed with the retired key are rejected as untrusted, while existing installed host receipts from the healthy period are preserved.

### 3.2 Lost Signing Key Recovery (Unavailable Private Key)

Use lost-key recovery when a signing private key is lost or destroyed without suspected exposure:

1. **Allocate a fresh `key_id`:** Never reuse or overwrite an existing `key_id` with different public key bytes (`validate_successor_of` refuses in-place public key mutation under an existing `key_id`).
2. **Issue replacement store (`epoch = N + 1`):** Maintainer signs a new `"sheepstation-sheeppkg-trust/1"` update adding the replacement `key_id` (`added_epoch: N + 1`) and retiring the lost `key_id` from `keys`. Add the lost `key_id` to `revoked_key_ids` too if unavailability could mask unauthorized possession.
3. **Re-sign active media:** Maintainer re-signs current Upgrade Disc manifests using the replacement key. Hosts refuse rollback to `epoch <= N`.

### 3.3 Suspected Compromise and Emergency Revocation

Use emergency revocation immediately whenever a package signing private key may have been exposed, stolen, or used outside maintainer custody:

1. **Freeze distribution:** Halt publication of discs signed by the suspect `key_id`.
2. **Issue revocation update (`epoch = N + 1`):** Maintainer issues an out-of-band root-signed `"sheepstation-sheeppkg-trust/1"` update that removes the compromised `key_id` from `keys`, appends it permanently to `revoked_key_ids`, and (when ready) adds a fresh replacement `key_id` generated under clean maintainer custody.
3. **Verify fail-closed enforcement:**
   - Any disc or manifest signed by the compromised `key_id` is rejected as revoked, even if a copy of the media was previously verified and pinned in a Mac's `sealed/` cache.
   - Any attempt by an affected package disc or by the compromised key itself to install a replacement key is rejected (`TrustUpdateSource::PackageDisc` and `TrustUpdateSource::PackageSigningKey` are always refused, and root-context signatures using a package key fail key-separation checks).
   - `revoked_key_ids` is strictly monotonic: subsequent trust updates cannot remove a previously revoked `key_id`.

## 4. Offline-Host Detection Limits and Stop Conditions

SheepStation does not assume continuous internet connectivity. Operators and users must understand what an offline Mac can and cannot enforce:

- **What an offline Mac cannot detect:** An air-gapped or offline Mac holding `epoch = N` cannot learn that a signing key was revoked at `epoch = N + 1` until an authorized higher-epoch `"sheepstation-sheeppkg-trust/1"` update reaches that host. Until then, a disc signed by the old key before revocation still validates against the Mac's stale local `epoch = N` store.
- **Returning stale offline Macs:** When an offline Mac reconnects and receives the latest root-signed store (`epoch = M > N`), `update_persisted_trust_store` advances atomically from `N` to `M`, imports all cumulative `revoked_key_ids`, immediately blocks cached/pinned and new media signed by any revoked key, and preserves all installed user documents and prior valid host receipts.
- **When operators and hosts MUST stop installation immediately:**
  1. Trust-store load fails due to truncated/corrupt JSON, unknown schema, unknown fields, duplicate `key_id`, malformed hex key, or symlink path (never bypass or delete and recreate a corrupt store silently).
  2. Incoming trust update has `epoch < current_epoch`, drops a previously recorded `revoked_key_ids` entry, attempts to mutate an existing `key_id` in place, or originates from a package disc or non-root key.
  3. Package verification fails with an untrusted key, revoked key, wrong signing context, or fork/Finder-metadata mismatch.
  4. Post-crash recovery encounters an unresolved package install journal (`PHASE_UNRESOLVED`), in which case the host must refuse guest launch and package mutation until inspected.
