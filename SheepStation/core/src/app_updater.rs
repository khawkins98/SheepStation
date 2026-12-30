//! Offline Ed25519 release-manifest verifier and snapshot-invalidation guard (`M3-11`).
//!
//! Design inspiration: VirtualBuddy (`BSD-2-Clause`), OpenEmu (`BSD-3-Clause`),
//! and `dolphin-emu/dolphin` (`UpdaterCommon.cpp`, `GPL-2.0-or-later`). Original
//! implementation for SheepStation using only `sha2`, `serde`, `serde_json`,
//! and Rust `std` (network fetching stays disabled until `M3-4` notarised
//! releases exist).

use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256, Sha512};
use std::collections::HashMap;
use std::fmt;
use std::fs;
use std::path::Path;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum UpdaterError {
    InvalidSignatureFormat(String),
    NonCanonicalPoint,
    NonCanonicalScalar,
    InvalidCurvePoint,
    SmallOrderPoint,
    SignatureVerificationFailed,
    InvalidManifestUtf8,
    MalformedManifestJson(String),
    UnsupportedSchema(u32),
    InvalidVersion(String),
    VersionNotNewer { current: String, candidate: String },
    InsecureUrl(String),
    InvalidSha256(String),
    PayloadSha256Mismatch { expected: String, actual: String },
}

impl fmt::Display for UpdaterError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::InvalidSignatureFormat(msg) => write!(f, "Invalid signature format: {msg}"),
            Self::NonCanonicalPoint => write!(f, "Non-canonical Ed25519 point encoding."),
            Self::NonCanonicalScalar => write!(f, "Non-canonical Ed25519 signature scalar."),
            Self::InvalidCurvePoint => write!(f, "Invalid Ed25519 curve point."),
            Self::SmallOrderPoint => write!(f, "Small-order Ed25519 point rejected."),
            Self::SignatureVerificationFailed => {
                write!(f, "Release manifest Ed25519 signature verification failed.")
            }
            Self::InvalidManifestUtf8 => write!(f, "Release manifest is not valid UTF-8."),
            Self::MalformedManifestJson(msg) => write!(f, "Malformed release manifest JSON: {msg}"),
            Self::UnsupportedSchema(v) => write!(f, "Unsupported release manifest schema {v}."),
            Self::InvalidVersion(v) => write!(f, "Invalid semantic version '{v}'."),
            Self::VersionNotNewer { current, candidate } => {
                write!(
                    f,
                    "Release version '{candidate}' is not newer than current '{current}'."
                )
            }
            Self::InsecureUrl(url) => write!(f, "Release URL must use HTTPS: '{url}'."),
            Self::InvalidSha256(digest) => write!(f, "Invalid SHA-256 digest '{digest}'."),
            Self::PayloadSha256Mismatch { expected, actual } => {
                write!(f, "Payload SHA-256 mismatch: expected {expected}, got {actual}.")
            }
        }
    }
}

impl std::error::Error for UpdaterError {}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ReleaseManifest {
    pub schema: u32,
    pub version: String,
    pub url: String,
    pub sha256: String,
    #[serde(default, alias = "build_id")]
    pub build_id: Option<String>,
    #[serde(default)]
    pub notes: Option<String>,
    #[serde(default, alias = "size_bytes")]
    pub size_bytes: Option<u64>,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct AffectedVmSnapshots {
    pub vm_id: String,
    pub vm_name: String,
    pub snapshot_count: usize,
    pub has_suspended_state: bool,
    pub mismatched_build_ids: Vec<String>,
    pub unreadable_count: usize,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct UpdateSnapshotImpact {
    pub blocking_warning_required: bool,
    pub affected_vms: Vec<AffectedVmSnapshots>,
    pub total_snapshots: usize,
    pub unreadable_manifests: usize,
}

// ---------------------------------------------------------------------------
// Pure-Rust RFC 8032 Ed25519 verification over GF(2^255 - 19)
// ---------------------------------------------------------------------------

const MASK51: u64 = (1u64 << 51) - 1;
const MASK51_U128: u128 = MASK51 as u128;

// p = 2^255 - 19 in 51-bit limbs.
const P_LIMBS: [u64; 5] = [
    0x7ffffffffffed,
    0x7ffffffffffff,
    0x7ffffffffffff,
    0x7ffffffffffff,
    0x7ffffffffffff,
];

// Group order L = 2^252 + 27742317777372353535851937790883648493 in 64-bit little-endian limbs.
const L_U64: [u64; 4] = [
    0x5812631a5cf5d3ed,
    0x14def9dea2f79cd6,
    0x0000000000000000,
    0x1000000000000000,
];

// d = -121665 / 121666 mod p
const FE_D: Fe = Fe([
    0x34dca135978a3,
    0x1a8283b156ebd,
    0x5e7a26001c029,
    0x739c663a03cbb,
    0x52036cee2b6ff,
]);
// 2*d mod p
const FE_TWO_D: Fe = Fe([
    0x69b9426b2f159,
    0x35050762add7a,
    0x3cf44c0038052,
    0x6738cc7407977,
    0x2406d9dc56dff,
]);
// sqrt(-1) = 2^((p - 1) / 4) mod p
const FE_SQRT_M1: Fe = Fe([
    0x61b274a0ea0b0,
    0x0d5a5fc8f189d,
    0x7ef5e9cbd0c60,
    0x78595a6804c9e,
    0x2b8324804fc1d,
]);
const FE_BX: Fe = Fe([
    0x62d608f25d51a,
    0x412a4b4f6592a,
    0x75b7171a4b31d,
    0x1ff60527118fe,
    0x216936d3cd6e5,
]);
const FE_BY: Fe = Fe([
    0x6666666666658,
    0x4cccccccccccc,
    0x1999999999999,
    0x3333333333333,
    0x6666666666666,
]);
const FE_BT: Fe = Fe([
    0x68ab3a5b7dda3,
    0x00eea2a5eadbb,
    0x2af8df483c27e,
    0x332b375274732,
    0x67875f0fd78b7,
]);

#[derive(Clone, Copy)]
struct Fe([u64; 5]);

impl Fe {
    const ZERO: Self = Self([0, 0, 0, 0, 0]);
    const ONE: Self = Self([1, 0, 0, 0, 0]);

    fn carry_reduce(mut h: [u128; 5]) -> Self {
        for _ in 0..2 {
            let c0 = h[0] >> 51;
            h[0] &= MASK51_U128;
            h[1] += c0;
            let c1 = h[1] >> 51;
            h[1] &= MASK51_U128;
            h[2] += c1;
            let c2 = h[2] >> 51;
            h[2] &= MASK51_U128;
            h[3] += c2;
            let c3 = h[3] >> 51;
            h[3] &= MASK51_U128;
            h[4] += c3;
            let c4 = h[4] >> 51;
            h[4] &= MASK51_U128;
            h[0] += c4 * 19;
        }
        Self([
            h[0] as u64,
            h[1] as u64,
            h[2] as u64,
            h[3] as u64,
            h[4] as u64,
        ])
    }

    fn add(self, rhs: Self) -> Self {
        Self::carry_reduce([
            self.0[0] as u128 + rhs.0[0] as u128,
            self.0[1] as u128 + rhs.0[1] as u128,
            self.0[2] as u128 + rhs.0[2] as u128,
            self.0[3] as u128 + rhs.0[3] as u128,
            self.0[4] as u128 + rhs.0[4] as u128,
        ])
    }

    fn sub(self, rhs: Self) -> Self {
        // Adding 4*p guarantees every limb stays non-negative for any reduced rhs (< 2^52).
        Self::carry_reduce([
            (self.0[0] as u128 + 4 * P_LIMBS[0] as u128) - rhs.0[0] as u128,
            (self.0[1] as u128 + 4 * P_LIMBS[1] as u128) - rhs.0[1] as u128,
            (self.0[2] as u128 + 4 * P_LIMBS[2] as u128) - rhs.0[2] as u128,
            (self.0[3] as u128 + 4 * P_LIMBS[3] as u128) - rhs.0[3] as u128,
            (self.0[4] as u128 + 4 * P_LIMBS[4] as u128) - rhs.0[4] as u128,
        ])
    }

    fn neg(self) -> Self {
        Self::ZERO.sub(self)
    }

    fn mul(self, rhs: Self) -> Self {
        let a = self.0;
        let b = rhs.0;
        let b1_19 = (b[1] as u128) * 19;
        let b2_19 = (b[2] as u128) * 19;
        let b3_19 = (b[3] as u128) * 19;
        let b4_19 = (b[4] as u128) * 19;

        let h0 = (a[0] as u128) * (b[0] as u128)
            + (a[1] as u128) * b4_19
            + (a[2] as u128) * b3_19
            + (a[3] as u128) * b2_19
            + (a[4] as u128) * b1_19;
        let h1 = (a[0] as u128) * (b[1] as u128)
            + (a[1] as u128) * (b[0] as u128)
            + (a[2] as u128) * b4_19
            + (a[3] as u128) * b3_19
            + (a[4] as u128) * b2_19;
        let h2 = (a[0] as u128) * (b[2] as u128)
            + (a[1] as u128) * (b[1] as u128)
            + (a[2] as u128) * (b[0] as u128)
            + (a[3] as u128) * b4_19
            + (a[4] as u128) * b3_19;
        let h3 = (a[0] as u128) * (b[3] as u128)
            + (a[1] as u128) * (b[2] as u128)
            + (a[2] as u128) * (b[1] as u128)
            + (a[3] as u128) * (b[0] as u128)
            + (a[4] as u128) * b4_19;
        let h4 = (a[0] as u128) * (b[4] as u128)
            + (a[1] as u128) * (b[3] as u128)
            + (a[2] as u128) * (b[2] as u128)
            + (a[3] as u128) * (b[1] as u128)
            + (a[4] as u128) * (b[0] as u128);

        Self::carry_reduce([h0, h1, h2, h3, h4])
    }

    fn sq(self) -> Self {
        self.mul(self)
    }

    fn pow_p_minus_5_div_8(self) -> Self {
        // Compute self^((p - 5) / 8) = self^(2^252 - 3) via standard addition chain.
        let z2 = self.sq();
        let z9 = z2.sq().sq().mul(self);
        let z11 = z9.mul(z2);
        let z2_5_0 = z11.sq().mul(z9);

        let mut t = z2_5_0.sq();
        for _ in 1..5 {
            t = t.sq();
        }
        let z2_10_0 = t.mul(z2_5_0);

        t = z2_10_0.sq();
        for _ in 1..10 {
            t = t.sq();
        }
        let z2_20_0 = t.mul(z2_10_0);

        t = z2_20_0.sq();
        for _ in 1..20 {
            t = t.sq();
        }
        t = t.mul(z2_20_0);

        for _ in 0..10 {
            t = t.sq();
        }
        let z2_50_0 = t.mul(z2_10_0);

        t = z2_50_0.sq();
        for _ in 1..50 {
            t = t.sq();
        }
        let z2_100_0 = t.mul(z2_50_0);

        t = z2_100_0.sq();
        for _ in 1..100 {
            t = t.sq();
        }
        t = t.mul(z2_100_0);

        for _ in 0..50 {
            t = t.sq();
        }
        t = t.mul(z2_50_0);

        t = t.sq().sq();
        t.mul(self)
    }

    fn to_bytes(self) -> [u8; 32] {
        let mut h = self.0;
        let c0 = h[0] >> 51;
        h[0] &= MASK51;
        h[1] += c0;
        let c1 = h[1] >> 51;
        h[1] &= MASK51;
        h[2] += c1;
        let c2 = h[2] >> 51;
        h[2] &= MASK51;
        h[3] += c2;
        let c3 = h[3] >> 51;
        h[3] &= MASK51;
        h[4] += c3;

        // Canonical reduction mod p = 2^255 - 19: q = h + 19; if q >= 2^255 then h - p = q - 2^255.
        let mut q = [0u64; 5];
        let mut carry = 19u64;
        for i in 0..5 {
            let sum = h[i] + carry;
            q[i] = sum & MASK51;
            carry = sum >> 51;
        }
        let use_q = (carry != 0) as u64;
        let mask = 0u64.wrapping_sub(use_q);
        let mut r = [0u64; 5];
        for i in 0..5 {
            r[i] = (h[i] & !mask) | (q[i] & mask);
        }

        let mut b = [0u8; 32];
        let w0 = r[0] | (r[1] << 51);
        let w1 = (r[1] >> 13) | (r[2] << 38);
        let w2 = (r[2] >> 26) | (r[3] << 25);
        let w3 = (r[3] >> 39) | (r[4] << 12);
        b[0..8].copy_from_slice(&w0.to_le_bytes());
        b[8..16].copy_from_slice(&w1.to_le_bytes());
        b[16..24].copy_from_slice(&w2.to_le_bytes());
        b[24..32].copy_from_slice(&w3.to_le_bytes());
        b
    }

    fn eq_ct(self, rhs: Self) -> bool {
        let a = self.to_bytes();
        let b = rhs.to_bytes();
        let mut diff = 0u8;
        for i in 0..32 {
            diff |= a[i] ^ b[i];
        }
        diff == 0
    }

    fn is_zero(self) -> bool {
        self.eq_ct(Self::ZERO)
    }

    fn is_odd(self) -> u8 {
        self.to_bytes()[0] & 1
    }

    fn from_bytes_strict_canonical(bytes: &[u8; 32]) -> Result<(Self, u8), UpdaterError> {
        let x_sign = (bytes[31] >> 7) & 1;
        let w0 = u64::from_le_bytes(bytes[0..8].try_into().map_err(|_| UpdaterError::NonCanonicalPoint)?);
        let w1 = u64::from_le_bytes(bytes[8..16].try_into().map_err(|_| UpdaterError::NonCanonicalPoint)?);
        let w2 = u64::from_le_bytes(bytes[16..24].try_into().map_err(|_| UpdaterError::NonCanonicalPoint)?);
        let mut last8 = [0u8; 8];
        last8.copy_from_slice(&bytes[24..32]);
        last8[7] &= 0x7f;
        let w3 = u64::from_le_bytes(last8);

        let l0 = w0 & MASK51;
        let l1 = ((w0 >> 51) | (w1 << 13)) & MASK51;
        let l2 = ((w1 >> 38) | (w2 << 26)) & MASK51;
        let l3 = ((w2 >> 25) | (w3 << 39)) & MASK51;
        let l4 = (w3 >> 12) & MASK51;

        let non_canonical = l4 == P_LIMBS[4]
            && l3 == P_LIMBS[3]
            && l2 == P_LIMBS[2]
            && l1 == P_LIMBS[1]
            && l0 >= P_LIMBS[0];
        if non_canonical {
            return Err(UpdaterError::NonCanonicalPoint);
        }

        Ok((Self([l0, l1, l2, l3, l4]), x_sign))
    }
}

/// Extended twisted Edwards point `(X, Y, Z, T)` with `x = X/Z`, `y = Y/Z`, `x*y = T/Z`.
#[derive(Clone, Copy)]
struct ExtPoint {
    x: Fe,
    y: Fe,
    z: Fe,
    t: Fe,
}

impl ExtPoint {
    const IDENTITY: Self = Self {
        x: Fe::ZERO,
        y: Fe::ONE,
        z: Fe::ONE,
        t: Fe::ZERO,
    };

    fn basepoint() -> Self {
        Self {
            x: FE_BX,
            y: FE_BY,
            z: Fe::ONE,
            t: FE_BT,
        }
    }

    // Complete unified addition on Ed25519 (a = -1, non-square d).
    fn add(self, rhs: Self) -> Self {
        let a = (self.y.sub(self.x)).mul(rhs.y.sub(rhs.x));
        let b = (self.y.add(self.x)).mul(rhs.y.add(rhs.x));
        let c = self.t.mul(rhs.t).mul(FE_TWO_D);
        let d = (self.z.mul(rhs.z)).add(self.z.mul(rhs.z));
        let e = b.sub(a);
        let f = d.sub(c);
        let g = d.add(c);
        let h = b.add(a);
        Self {
            x: e.mul(f),
            y: g.mul(h),
            z: f.mul(g),
            t: e.mul(h),
        }
    }

    fn double(self) -> Self {
        self.add(self)
    }

    fn is_identity(self) -> bool {
        !self.z.is_zero() && self.x.is_zero() && self.y.eq_ct(self.z)
    }

    fn eq_projective(self, rhs: Self) -> bool {
        if self.z.is_zero() || rhs.z.is_zero() {
            return false;
        }
        let x1z2 = self.x.mul(rhs.z);
        let x2z1 = rhs.x.mul(self.z);
        let y1z2 = self.y.mul(rhs.z);
        let y2z1 = rhs.y.mul(self.z);
        x1z2.eq_ct(x2z1) && y1z2.eq_ct(y2z1)
    }

    fn cond_select(a: Self, b: Self, choice: u8) -> Self {
        let mask = 0u64.wrapping_sub((choice & 1) as u64);
        let sel = |u: Fe, v: Fe| {
            Fe([
                (u.0[0] & !mask) | (v.0[0] & mask),
                (u.0[1] & !mask) | (v.0[1] & mask),
                (u.0[2] & !mask) | (v.0[2] & mask),
                (u.0[3] & !mask) | (v.0[3] & mask),
                (u.0[4] & !mask) | (v.0[4] & mask),
            ])
        };
        Self {
            x: sel(a.x, b.x),
            y: sel(a.y, b.y),
            z: sel(a.z, b.z),
            t: sel(a.t, b.t),
        }
    }

    fn scalar_mul(self, scalar_le: &[u64; 4]) -> Self {
        let mut acc = Self::IDENTITY;
        let mut base = self;
        for limb in scalar_le {
            for bit in 0..64 {
                let take = ((limb >> bit) & 1) as u8;
                let sum = acc.add(base);
                acc = Self::cond_select(acc, sum, take);
                base = base.double();
            }
        }
        acc
    }

    fn decode_strict(bytes: &[u8; 32]) -> Result<Self, UpdaterError> {
        let (y, x_sign) = Fe::from_bytes_strict_canonical(bytes)?;
        let y2 = y.sq();
        let u = y2.sub(Fe::ONE);
        let v = y2.mul(FE_D).add(Fe::ONE);
        let v3 = v.sq().mul(v);
        let v7 = v3.sq().mul(v);
        let uv7 = u.mul(v7);
        let mut x = u.mul(v3).mul(uv7.pow_p_minus_5_div_8());

        let vx2 = v.mul(x.sq());
        if !vx2.eq_ct(u) {
            x = x.mul(FE_SQRT_M1);
            if !v.mul(x.sq()).eq_ct(u) {
                return Err(UpdaterError::InvalidCurvePoint);
            }
        }

        if x.is_zero() && x_sign == 1 {
            return Err(UpdaterError::InvalidCurvePoint);
        }
        if x.is_odd() != x_sign {
            x = x.neg();
        }

        let pt = Self {
            x,
            y,
            z: Fe::ONE,
            t: x.mul(y),
        };
        // Reject every 8-torsion / small-order point ([8]P == O).
        if pt.double().double().double().is_identity() {
            return Err(UpdaterError::SmallOrderPoint);
        }
        Ok(pt)
    }
}

fn scalar_ge(a: &[u64; 4], b: &[u64; 4]) -> bool {
    for i in (0..4).rev() {
        if a[i] > b[i] {
            return true;
        }
        if a[i] < b[i] {
            return false;
        }
    }
    true
}

fn scalar_sub_l(a: [u64; 4]) -> [u64; 4] {
    let mut out = [0u64; 4];
    let mut borrow = 0u128;
    for i in 0..4 {
        let lhs = a[i] as u128;
        let rhs = L_U64[i] as u128 + borrow;
        if lhs >= rhs {
            out[i] = (lhs - rhs) as u64;
            borrow = 0;
        } else {
            out[i] = ((1u128 << 64) + lhs - rhs) as u64;
            borrow = 1;
        }
    }
    out
}

fn decode_scalar_strict(bytes: &[u8; 32]) -> Result<[u64; 4], UpdaterError> {
    let s = [
        u64::from_le_bytes(bytes[0..8].try_into().map_err(|_| UpdaterError::NonCanonicalScalar)?),
        u64::from_le_bytes(bytes[8..16].try_into().map_err(|_| UpdaterError::NonCanonicalScalar)?),
        u64::from_le_bytes(bytes[16..24].try_into().map_err(|_| UpdaterError::NonCanonicalScalar)?),
        u64::from_le_bytes(bytes[24..32].try_into().map_err(|_| UpdaterError::NonCanonicalScalar)?),
    ];
    if scalar_ge(&s, &L_U64) {
        return Err(UpdaterError::NonCanonicalScalar);
    }
    Ok(s)
}

fn reduce_scalar_512(digest: &[u8; 64]) -> [u64; 4] {
    let mut acc = [0u64; 4];
    for &byte in digest.iter().rev() {
        for bit in (0..8).rev() {
            let carry0 = acc[0] >> 63;
            let carry1 = acc[1] >> 63;
            let carry2 = acc[2] >> 63;
            acc[0] = (acc[0] << 1) | ((byte as u64 >> bit) & 1);
            acc[1] = (acc[1] << 1) | carry0;
            acc[2] = (acc[2] << 1) | carry1;
            acc[3] = (acc[3] << 1) | carry2;
            if scalar_ge(&acc, &L_U64) {
                acc = scalar_sub_l(acc);
            }
        }
    }
    acc
}

/// Strictly verifies an RFC 8032 Ed25519 signature (`64` bytes) over `message`
/// using `public_key` (`32` bytes), rejecting non-canonical `R.y >= p`,
/// non-canonical `S >= L`, off-curve points, and small-order points.
pub fn ed25519_verify(
    public_key: &[u8; 32],
    message: &[u8],
    signature: &[u8; 64],
) -> Result<(), UpdaterError> {
    let r_bytes: [u8; 32] = signature[0..32]
        .try_into()
        .map_err(|_| UpdaterError::InvalidSignatureFormat("expected 64-byte signature".into()))?;
    let s_bytes: [u8; 32] = signature[32..64]
        .try_into()
        .map_err(|_| UpdaterError::InvalidSignatureFormat("expected 64-byte signature".into()))?;

    let a_pt = ExtPoint::decode_strict(public_key)?;
    let r_pt = ExtPoint::decode_strict(&r_bytes)?;
    let s_scalar = decode_scalar_strict(&s_bytes)?;

    let mut hasher = Sha512::new();
    hasher.update(r_bytes);
    hasher.update(public_key);
    hasher.update(message);
    let digest: [u8; 64] = hasher.finalize().into();
    let k_scalar = reduce_scalar_512(&digest);

    let lhs = ExtPoint::basepoint().scalar_mul(&s_scalar);
    let rhs = r_pt.add(a_pt.scalar_mul(&k_scalar));
    if lhs.eq_projective(rhs) {
        Ok(())
    } else {
        Err(UpdaterError::SignatureVerificationFailed)
    }
}

// ---------------------------------------------------------------------------
// Release manifest verification (offline / fail-closed)
// ---------------------------------------------------------------------------

fn decode_hex_bytes(input: &str) -> Option<Vec<u8>> {
    if !input.len().is_multiple_of(2) {
        return None;
    }
    let mut out = Vec::with_capacity(input.len() / 2);
    let bytes = input.as_bytes();
    for pair in bytes.chunks_exact(2) {
        let hi = (pair[0] as char).to_digit(16)?;
        let lo = (pair[1] as char).to_digit(16)?;
        out.push(((hi << 4) | lo) as u8);
    }
    Some(out)
}

fn decode_base64_64(input: &str) -> Option<[u8; 64]> {
    let val_of = |b: u8| -> Option<u32> {
        match b {
            b'A'..=b'Z' => Some((b - b'A') as u32),
            b'a'..=b'z' => Some((b - b'a' + 26) as u32),
            b'0'..=b'9' => Some((b - b'0' + 52) as u32),
            b'+' | b'-' => Some(62),
            b'/' | b'_' => Some(63),
            _ => None,
        }
    };
    let s = input.trim();
    if s.len() != 86 && s.len() != 88 {
        return None;
    }
    let raw = s.as_bytes();
    if raw.len() == 88 && (raw[86] != b'=' || raw[87] != b'=') {
        return None;
    }
    let body = &raw[..86];
    let uses_std = body.iter().any(|&b| b == b'+' || b == b'/');
    let uses_url = body.iter().any(|&b| b == b'-' || b == b'_');
    // Reject mixed standard (+/) and URL-safe (-_) Base64 alphabets in one signature.
    if uses_std && uses_url {
        return None;
    }
    let mut out = [0u8; 64];
    let mut idx = 0usize;
    for chunk in body[..84].chunks_exact(4) {
        let a = val_of(chunk[0])?;
        let b = val_of(chunk[1])?;
        let c = val_of(chunk[2])?;
        let d = val_of(chunk[3])?;
        let n = (a << 18) | (b << 12) | (c << 6) | d;
        out[idx] = (n >> 16) as u8;
        out[idx + 1] = (n >> 8) as u8;
        out[idx + 2] = n as u8;
        idx += 3;
    }
    let a = val_of(body[84])?;
    let b = val_of(body[85])?;
    if (b & 0x0f) != 0 {
        return None;
    }
    out[63] = ((a << 2) | (b >> 4)) as u8;
    Some(out)
}

fn parse_signature_64(signature_b64_or_hex: &str) -> Result<[u8; 64], UpdaterError> {
    let trimmed = signature_b64_or_hex.trim();
    if trimmed.len() == 128 && trimmed.bytes().all(|b| b.is_ascii_hexdigit()) {
        let bytes = decode_hex_bytes(trimmed)
            .ok_or_else(|| UpdaterError::InvalidSignatureFormat("invalid hex".into()))?;
        return bytes
            .try_into()
            .map_err(|_| UpdaterError::InvalidSignatureFormat("expected 64 bytes".into()));
    }
    decode_base64_64(trimmed).ok_or_else(|| {
        UpdaterError::InvalidSignatureFormat(
            "expected 128-character hex or 64-byte base64 Ed25519 signature".into(),
        )
    })
}

#[derive(Debug, Clone, PartialEq, Eq)]
enum PreId {
    Num(u64),
    Alpha(String),
}

impl Ord for PreId {
    fn cmp(&self, other: &Self) -> std::cmp::Ordering {
        match (self, other) {
            (Self::Num(a), Self::Num(b)) => a.cmp(b),
            (Self::Num(_), Self::Alpha(_)) => std::cmp::Ordering::Less,
            (Self::Alpha(_), Self::Num(_)) => std::cmp::Ordering::Greater,
            (Self::Alpha(a), Self::Alpha(b)) => a.cmp(b),
        }
    }
}

impl PartialOrd for PreId {
    fn partial_cmp(&self, other: &Self) -> Option<std::cmp::Ordering> {
        Some(self.cmp(other))
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
struct SemVer {
    major: u64,
    minor: u64,
    patch: u64,
    pre: Option<Vec<PreId>>,
}

impl Ord for SemVer {
    fn cmp(&self, other: &Self) -> std::cmp::Ordering {
        self.major
            .cmp(&other.major)
            .then_with(|| self.minor.cmp(&other.minor))
            .then_with(|| self.patch.cmp(&other.patch))
            .then_with(|| match (&self.pre, &other.pre) {
                (None, None) => std::cmp::Ordering::Equal,
                (None, Some(_)) => std::cmp::Ordering::Greater,
                (Some(_), None) => std::cmp::Ordering::Less,
                (Some(a), Some(b)) => a.cmp(b),
            })
    }
}

impl PartialOrd for SemVer {
    fn partial_cmp(&self, other: &Self) -> Option<std::cmp::Ordering> {
        Some(self.cmp(other))
    }
}

fn parse_numeric_part(part: &str, raw: &str) -> Result<u64, UpdaterError> {
    if part.is_empty()
        || !part.bytes().all(|b| b.is_ascii_digit())
        || (part.len() > 1 && part.starts_with('0'))
    {
        return Err(UpdaterError::InvalidVersion(raw.to_string()));
    }
    part.parse::<u64>()
        .map_err(|_| UpdaterError::InvalidVersion(raw.to_string()))
}

fn parse_semver(raw: &str) -> Result<SemVer, UpdaterError> {
    let trimmed = raw.trim();
    if trimmed.is_empty() || trimmed != raw {
        return Err(UpdaterError::InvalidVersion(raw.to_string()));
    }
    let (without_build, build_ok) = match trimmed.split_once('+') {
        Some((core, build)) => (
            core,
            !build.is_empty()
                && build.split('.').all(|seg| {
                    !seg.is_empty() && seg.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-')
                }),
        ),
        None => (trimmed, true),
    };
    if !build_ok {
        return Err(UpdaterError::InvalidVersion(raw.to_string()));
    }
    let (core, pre) = match without_build.split_once('-') {
        Some((core, pre_str)) => {
            if pre_str.is_empty() {
                return Err(UpdaterError::InvalidVersion(raw.to_string()));
            }
            let mut ids = Vec::new();
            for seg in pre_str.split('.') {
                if seg.is_empty() || !seg.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-') {
                    return Err(UpdaterError::InvalidVersion(raw.to_string()));
                }
                if seg.bytes().all(|b| b.is_ascii_digit()) {
                    if seg.len() > 1 && seg.starts_with('0') {
                        return Err(UpdaterError::InvalidVersion(raw.to_string()));
                    }
                    let n = seg
                        .parse::<u64>()
                        .map_err(|_| UpdaterError::InvalidVersion(raw.to_string()))?;
                    ids.push(PreId::Num(n));
                } else {
                    ids.push(PreId::Alpha(seg.to_string()));
                }
            }
            (core, Some(ids))
        }
        None => (without_build, None),
    };
    let parts: Vec<&str> = core.split('.').collect();
    if parts.len() != 3 {
        return Err(UpdaterError::InvalidVersion(raw.to_string()));
    }
    Ok(SemVer {
        major: parse_numeric_part(parts[0], raw)?,
        minor: parse_numeric_part(parts[1], raw)?,
        patch: parse_numeric_part(parts[2], raw)?,
        pre,
    })
}

pub(crate) fn validate_semver(raw: &str) -> Result<(), String> {
    parse_semver(raw).map(|_| ()).map_err(|e| e.to_string())
}

pub(crate) fn compare_semver(lhs: &str, rhs: &str) -> Result<std::cmp::Ordering, String> {
    let a = parse_semver(lhs).map_err(|e| e.to_string())?;
    let b = parse_semver(rhs).map_err(|e| e.to_string())?;
    Ok(a.cmp(&b))
}

fn is_lower_hex_sha256(s: &str) -> bool {
    s.len() == 64
        && s.bytes()
            .all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
}

fn validate_https_url(url: &str) -> Result<(), UpdaterError> {
    if url.is_empty()
        || !url.is_ascii()
        || url.bytes().any(|b| b <= 0x20 || b == 0x7f || b == b'\\')
        || !url.starts_with("https://")
    {
        return Err(UpdaterError::InsecureUrl(url.to_string()));
    }
    let rest = &url["https://".len()..];
    let authority = rest.split(['/', '?', '#']).next().unwrap_or("");
    if authority.is_empty()
        || authority.contains('@')
        || authority.starts_with('.')
        || authority.starts_with(':')
        || authority.ends_with(':')
    {
        return Err(UpdaterError::InsecureUrl(url.to_string()));
    }
    if let Some(after_bracket) = authority.strip_prefix('[') {
        let Some((host, port_part)) = after_bracket.split_once(']') else {
            return Err(UpdaterError::InsecureUrl(url.to_string()));
        };
        if host.is_empty() {
            return Err(UpdaterError::InsecureUrl(url.to_string()));
        }
        if !port_part.is_empty() {
            let Some(port) = port_part.strip_prefix(':') else {
                return Err(UpdaterError::InsecureUrl(url.to_string()));
            };
            if port.is_empty() || !port.bytes().all(|b| b.is_ascii_digit()) {
                return Err(UpdaterError::InsecureUrl(url.to_string()));
            }
        }
    } else if let Some((host, port)) = authority.split_once(':') {
        if host.is_empty() || port.is_empty() || !port.bytes().all(|b| b.is_ascii_digit()) {
            return Err(UpdaterError::InsecureUrl(url.to_string()));
        }
    }
    Ok(())
}

/// Computes lowercase hex SHA-256 for an arbitrary offline payload buffer.
pub fn sha256_hex(bytes: &[u8]) -> String {
    Sha256::digest(bytes)
        .iter()
        .map(|b| format!("{b:02x}"))
        .collect()
}

/// Verifies an offline signed release manifest, failing closed on bad signatures,
/// unsupported schemas, malformed or downgraded versions, non-HTTPS URLs, invalid
/// SHA-256 digests, or optional artifact digest mismatches.
pub fn verify_release_manifest(
    manifest_bytes: &[u8],
    signature_b64_or_hex: &str,
    pubkey: &[u8; 32],
    current_version: &str,
    payload_sha256: Option<&str>,
) -> Result<ReleaseManifest, UpdaterError> {
    let sig = parse_signature_64(signature_b64_or_hex)?;
    ed25519_verify(pubkey, manifest_bytes, &sig)?;

    let text = std::str::from_utf8(manifest_bytes).map_err(|_| UpdaterError::InvalidManifestUtf8)?;
    let manifest: ReleaseManifest =
        serde_json::from_str(text).map_err(|e| UpdaterError::MalformedManifestJson(e.to_string()))?;

    if manifest.schema != 1 {
        return Err(UpdaterError::UnsupportedSchema(manifest.schema));
    }

    let current = parse_semver(current_version)?;
    let candidate = parse_semver(&manifest.version)?;
    if candidate <= current {
        return Err(UpdaterError::VersionNotNewer {
            current: current_version.to_string(),
            candidate: manifest.version,
        });
    }

    validate_https_url(&manifest.url)?;

    if !is_lower_hex_sha256(&manifest.sha256) {
        return Err(UpdaterError::InvalidSha256(manifest.sha256));
    }

    if let Some(actual) = payload_sha256 {
        if !is_lower_hex_sha256(actual) || actual != manifest.sha256 {
            return Err(UpdaterError::PayloadSha256Mismatch {
                expected: manifest.sha256,
                actual: actual.to_string(),
            });
        }
    }

    Ok(manifest)
}

// ---------------------------------------------------------------------------
// Snapshot invalidation guard
// ---------------------------------------------------------------------------

fn load_vm_names(library_root: &Path) -> HashMap<String, String> {
    let manifest = library_root.join("vms.json");
    let Ok(snapshot) = crate::manifest_store::load::<crate::vm::VmProfile>(&manifest) else {
        return HashMap::new();
    };
    snapshot
        .into_profiles()
        .into_iter()
        .map(|p| (p.id, p.name))
        .collect()
}

fn load_snapshot_labels(snapshots_dir: &Path) -> HashMap<String, String> {
    let path = snapshots_dir.join(".labels.json");
    fs::read_to_string(path)
        .ok()
        .and_then(|raw| serde_json::from_str::<HashMap<String, String>>(&raw).ok())
        .unwrap_or_default()
}

fn unreadable_vm_entry(vm_id: String, vm_names: &HashMap<String, String>) -> AffectedVmSnapshots {
    let vm_name = vm_names.get(&vm_id).cloned().unwrap_or_else(|| vm_id.clone());
    AffectedVmSnapshots {
        vm_id,
        vm_name,
        snapshot_count: 0,
        has_suspended_state: false,
        mismatched_build_ids: Vec::new(),
        unreadable_count: 1,
    }
}

/// Scans `library_root` for Mac bundles containing `snapshots/*/manifest.json`
/// and fails safe on saved snapshots, hibernation state, or unreadable manifests.
pub fn assess_snapshot_update_risk(
    library_root: &Path,
    current_build_id: Option<&str>,
) -> Result<UpdateSnapshotImpact, String> {
    if !library_root.exists() {
        return Ok(UpdateSnapshotImpact {
            blocking_warning_required: false,
            affected_vms: Vec::new(),
            total_snapshots: 0,
            unreadable_manifests: 0,
        });
    }

    let vm_names = load_vm_names(library_root);
    let mut vm_entries: Vec<(String, std::path::PathBuf)> = Vec::new();
    let mut affected_vms = Vec::new();
    let mut total_snapshots = 0usize;
    let mut unreadable_manifests = 0usize;

    let dir_iter = fs::read_dir(library_root).map_err(|e| {
        format!(
            "Could not scan Mac library '{}': {}",
            library_root.display(),
            e
        )
    })?;
    for entry in dir_iter {
        let Ok(entry) = entry else { continue };
        let file_name = entry.file_name();
        let Some(id) = file_name.to_str() else {
            continue;
        };
        if id.starts_with('.') {
            continue;
        }
        let path = entry.path();
        match fs::symlink_metadata(&path) {
            Ok(meta) if meta.is_dir() => vm_entries.push((id.to_string(), path)),
            Ok(meta) if !meta.file_type().is_symlink() => {}
            Ok(_) | Err(_) => {
                // Fail safe on symlinked or un-stat-able VM bundles instead of skipping.
                unreadable_manifests += 1;
                affected_vms.push(unreadable_vm_entry(id.to_string(), &vm_names));
            }
        }
    }
    vm_entries.sort_by(|a, b| a.0.cmp(&b.0));

    for (vm_id, vm_dir) in vm_entries {
        let snaps_dir = vm_dir.join(crate::snapshots::SNAPSHOTS_DIR_NAME);
        let snaps_meta = match fs::symlink_metadata(&snaps_dir) {
            Ok(meta) => meta,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => continue,
            Err(_) => {
                unreadable_manifests += 1;
                affected_vms.push(unreadable_vm_entry(vm_id, &vm_names));
                continue;
            }
        };
        if !snaps_meta.is_dir() {
            unreadable_manifests += 1;
            affected_vms.push(unreadable_vm_entry(vm_id, &vm_names));
            continue;
        }

        let labels = load_snapshot_labels(&snaps_dir);
        let Ok(snap_iter) = fs::read_dir(&snaps_dir) else {
            unreadable_manifests += 1;
            affected_vms.push(unreadable_vm_entry(vm_id, &vm_names));
            continue;
        };

        let mut snap_entries: Vec<(String, std::path::PathBuf)> = Vec::new();
        let mut snapshot_count = 0usize;
        let mut unreadable_count = 0usize;
        for entry in snap_iter {
            let Ok(entry) = entry else { continue };
            let file_name = entry.file_name();
            let Some(snap_id) = file_name.to_str() else {
                continue;
            };
            if snap_id.starts_with('.') {
                continue;
            }
            let path = entry.path();
            match fs::symlink_metadata(&path) {
                Ok(meta) if meta.is_dir() => snap_entries.push((snap_id.to_string(), path)),
                Ok(meta) if !meta.file_type().is_symlink() => {}
                Ok(_) | Err(_) => {
                    // Fail safe on symlinked or un-stat-able snapshot entries.
                    unreadable_count += 1;
                    unreadable_manifests += 1;
                }
            }
        }
        snap_entries.sort_by(|a, b| a.0.cmp(&b.0));

        let mut has_suspended_state = false;
        let mut mismatched_build_ids: Vec<String> = Vec::new();

        for (snap_id, snap_dir) in snap_entries {
            match crate::snapshots::load_manifest(&snap_dir) {
                Ok(manifest) => {
                    snapshot_count += 1;
                    total_snapshots += 1;
                    if labels
                        .get(&snap_id)
                        .is_some_and(|l| l.trim() == crate::snapshots::SUSPENDED_SNAPSHOT_NAME)
                    {
                        has_suspended_state = true;
                    }
                    let build_matches = current_build_id
                        .is_some_and(|cur| !cur.is_empty() && manifest.build_id == cur);
                    if !build_matches && !mismatched_build_ids.contains(&manifest.build_id) {
                        mismatched_build_ids.push(manifest.build_id);
                    }
                }
                Err(_) => {
                    unreadable_count += 1;
                    unreadable_manifests += 1;
                }
            }
        }

        if snapshot_count > 0 || unreadable_count > 0 {
            let vm_name = vm_names.get(&vm_id).cloned().unwrap_or_else(|| vm_id.clone());
            affected_vms.push(AffectedVmSnapshots {
                vm_id,
                vm_name,
                snapshot_count,
                has_suspended_state,
                mismatched_build_ids,
                unreadable_count,
            });
        }
    }

    affected_vms.sort_by(|a, b| a.vm_id.cmp(&b.vm_id));
    let blocking_warning_required =
        total_snapshots > 0 || unreadable_manifests > 0 || !affected_vms.is_empty();

    Ok(UpdateSnapshotImpact {
        blocking_warning_required,
        affected_vms,
        total_snapshots,
        unreadable_manifests,
    })
}

#[cfg(test)]
fn encode_point_for_test(pt: ExtPoint) -> [u8; 32] {
    // Invert Z via Fermat's little theorem: Z^(p - 2) = Z^((p-5)/8 * 8 + 3) ...
    // Actually compute Z^(p - 2) directly with square-and-multiply in test code.
    let mut z_inv = Fe::ONE;
    let mut base = pt.z;
    // p - 2 = 2^255 - 21 = (2^255 - 32) + 0b01011: bits 2 and 4 are 0, all other bits 0..254 are 1.
    for bit in 0..255u32 {
        let is_one = !matches!(bit, 2 | 4);
        if is_one {
            z_inv = z_inv.mul(base);
        }
        base = base.sq();
    }
    let x = pt.x.mul(z_inv);
    let y = pt.y.mul(z_inv);
    let mut out = y.to_bytes();
    out[31] |= (x.is_odd() & 1) << 7;
    out
}

#[cfg(test)]
fn test_sign_rfc8032_seed(seed: &[u8; 32], message: &[u8]) -> [u8; 64] {
    let h: [u8; 64] = Sha512::digest(seed).into();
    let mut a_bytes = [0u8; 32];
    a_bytes.copy_from_slice(&h[..32]);
    a_bytes[0] &= 248;
    a_bytes[31] &= 127;
    a_bytes[31] |= 64;
    let a = [
        u64::from_le_bytes(a_bytes[0..8].try_into().unwrap()),
        u64::from_le_bytes(a_bytes[8..16].try_into().unwrap()),
        u64::from_le_bytes(a_bytes[16..24].try_into().unwrap()),
        u64::from_le_bytes(a_bytes[24..32].try_into().unwrap()),
    ];
    let pk = encode_point_for_test(ExtPoint::basepoint().scalar_mul(&a));

    let mut r_hasher = Sha512::new();
    r_hasher.update(&h[32..64]);
    r_hasher.update(message);
    let r_digest: [u8; 64] = r_hasher.finalize().into();
    let r = reduce_scalar_512(&r_digest);
    let r_enc = encode_point_for_test(ExtPoint::basepoint().scalar_mul(&r));

    let mut k_hasher = Sha512::new();
    k_hasher.update(r_enc);
    k_hasher.update(pk);
    k_hasher.update(message);
    let k_digest: [u8; 64] = k_hasher.finalize().into();
    let k = reduce_scalar_512(&k_digest);

    // Compute S = (r + k * a) mod L using 512-bit schoolbook multiply + reduce_scalar_512.
    let mut prod = [0u64; 8];
    for i in 0..4 {
        let mut carry = 0u128;
        for j in 0..4 {
            let sum = (prod[i + j] as u128) + (k[i] as u128) * (a[j] as u128) + carry;
            prod[i + j] = sum as u64;
            carry = sum >> 64;
        }
        prod[i + 4] += carry as u64;
    }
    let mut carry = 0u128;
    for i in 0..4 {
        let sum = (prod[i] as u128) + (r[i] as u128) + carry;
        prod[i] = sum as u64;
        carry = sum >> 64;
    }
    for i in 4..8 {
        let sum = (prod[i] as u128) + carry;
        prod[i] = sum as u64;
        carry = sum >> 64;
    }
    let mut wide = [0u8; 64];
    for i in 0..8 {
        wide[i * 8..(i + 1) * 8].copy_from_slice(&prod[i].to_le_bytes());
    }
    let s = reduce_scalar_512(&wide);

    let mut sig = [0u8; 64];
    sig[0..32].copy_from_slice(&r_enc);
    for i in 0..4 {
        sig[32 + i * 8..32 + (i + 1) * 8].copy_from_slice(&s[i].to_le_bytes());
    }
    sig
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::snapshots::{
        ClockPolicy, NetworkConfig, RamLayout, RegionDescriptor, SnapshotDisk, SnapshotManifest,
        VramDescriptor, MANIFEST_FILENAME, SNAPSHOTS_DIR_NAME, SNAPSHOT_FORMAT_VERSION,
        SUSPENDED_SNAPSHOT_NAME,
    };
    use std::fs;
    use std::path::PathBuf;
    use std::sync::atomic::{AtomicU64, Ordering};

    static TEST_NONCE: AtomicU64 = AtomicU64::new(1);

    struct TempDir {
        path: PathBuf,
    }

    impl TempDir {
        fn new(prefix: &str) -> Self {
            let n = TEST_NONCE.fetch_add(1, Ordering::Relaxed);
            let path = std::env::temp_dir().join(format!(
                "sheepstation-{prefix}-{}-{n}",
                std::process::id()
            ));
            fs::create_dir_all(&path).unwrap();
            Self { path }
        }
    }

    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.path);
        }
    }

    fn decode_hex<const N: usize>(hex: &str) -> [u8; N] {
        assert_eq!(hex.len(), N * 2);
        let mut out = [0u8; N];
        for (i, byte) in out.iter_mut().enumerate() {
            *byte = u8::from_str_radix(&hex[i * 2..i * 2 + 2], 16).unwrap();
        }
        out
    }

    fn encode_hex(bytes: &[u8]) -> String {
        bytes.iter().map(|b| format!("{b:02x}")).collect()
    }

    fn encode_b64(bytes: &[u8]) -> String {
        const TABLE: &[u8; 64] =
            b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        let mut out = String::new();
        for chunk in bytes.chunks(3) {
            let b0 = chunk[0] as u32;
            let b1 = chunk.get(1).copied().unwrap_or(0) as u32;
            let b2 = chunk.get(2).copied().unwrap_or(0) as u32;
            let n = (b0 << 16) | (b1 << 8) | b2;
            out.push(TABLE[((n >> 18) & 0x3f) as usize] as char);
            out.push(TABLE[((n >> 12) & 0x3f) as usize] as char);
            out.push(if chunk.len() > 1 {
                TABLE[((n >> 6) & 0x3f) as usize] as char
            } else {
                '='
            });
            out.push(if chunk.len() > 2 {
                TABLE[(n & 0x3f) as usize] as char
            } else {
                '='
            });
        }
        out
    }

    fn sample_snapshot_manifest(uuid: &str, build_id: &str) -> SnapshotManifest {
        let zero_sha = "0".repeat(64);
        SnapshotManifest {
            format_version: SNAPSHOT_FORMAT_VERSION,
            snapshot_uuid: uuid.to_string(),
            created_unix_ms: 1_796_214_130_000,
            build_id: build_id.to_string(),
            profile: "newworld-native-product".to_string(),
            rom_digest_sha256: zero_sha.clone(),
            rom_version: "v02.28".to_string(),
            machine_form_factor: "desktop".to_string(),
            machine_capability: None,
            pvr: 0x000c_0000,
            graphics_adapter: None,
            graphics_capability_version: None,
            ram_size_bytes: 256 * 1024 * 1024,
            ram_page_size: 4096,
            ram_offset: 0,
            ram_layout: RamLayout {
                ram: RegionDescriptor {
                    filename: "ram.bin".to_string(),
                    size_bytes: 256 * 1024 * 1024,
                    payload_bytes: 256 * 1024 * 1024,
                    sha256: zero_sha.clone(),
                },
                emu_lowmem: RegionDescriptor {
                    filename: "lowmem.bin".to_string(),
                    size_bytes: 4096,
                    payload_bytes: 4096,
                    sha256: zero_sha.clone(),
                },
                vram: VramDescriptor {
                    filename: "vram.bin".to_string(),
                    size_bytes: 4096,
                    sha256: zero_sha.clone(),
                    width: 800,
                    height: 600,
                    depth: 32,
                    bytes_per_row: 3200,
                },
                nvram: RegionDescriptor {
                    filename: "nvram.bin".to_string(),
                    size_bytes: 8192,
                    payload_bytes: 8192,
                    sha256: zero_sha.clone(),
                },
                state: RegionDescriptor {
                    filename: "state.bin".to_string(),
                    size_bytes: 4096,
                    payload_bytes: 4096,
                    sha256: zero_sha.clone(),
                },
            },
            disks: vec![SnapshotDisk {
                role: "system".to_string(),
                path: "system.dsk".to_string(),
                size_bytes: 1024 * 1024,
                sha256: zero_sha.clone(),
                read_only: false,
                mounted: true,
            }],
            clock_policy: ClockPolicy {
                mode: "host".to_string(),
                ticks_16a: 100,
                mac_time_20c: 200,
                tb_raw: 300,
            },
            network: NetworkConfig {
                mac_address: "52:54:00:12:34:56".to_string(),
                mode: "slirp".to_string(),
            },
            snapshot_digest: zero_sha,
        }
    }

    #[test]
    fn rfc8032_section_7_1_vectors_1_to_3_pass() {
        // RFC 8032 §7.1 Vector 1: empty message
        let pk1: [u8; 32] =
            decode_hex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
        let sig1: [u8; 64] = decode_hex(
            "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155\
             5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
        );
        assert_eq!(ed25519_verify(&pk1, b"", &sig1), Ok(()));

        // RFC 8032 §7.1 Vector 2: 1-byte message 0x72
        let pk2: [u8; 32] =
            decode_hex("3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c");
        let sig2: [u8; 64] = decode_hex(
            "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da\
             085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00",
        );
        assert_eq!(ed25519_verify(&pk2, &[0x72], &sig2), Ok(()));

        // RFC 8032 §7.1 Vector 3: 2-byte message 0xaf82
        let pk3: [u8; 32] =
            decode_hex("fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025");
        let sig3: [u8; 64] = decode_hex(
            "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac\
             18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a",
        );
        assert_eq!(ed25519_verify(&pk3, &[0xaf, 0x82], &sig3), Ok(()));
    }

    #[test]
    fn ed25519_rejects_tampering_non_canonical_and_small_order() {
        let pk1: [u8; 32] =
            decode_hex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
        let sig1: [u8; 64] = decode_hex(
            "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e06522490155\
             5fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b",
        );

        // Tampered message
        assert_eq!(
            ed25519_verify(&pk1, b"x", &sig1),
            Err(UpdaterError::SignatureVerificationFailed)
        );

        // Tampered signature byte
        let mut bad_sig = sig1;
        bad_sig[0] ^= 0x01;
        assert!(ed25519_verify(&pk1, b"", &bad_sig).is_err());

        // Tampered pubkey byte
        let mut bad_pk = pk1;
        bad_pk[31] ^= 0x01;
        assert!(ed25519_verify(&bad_pk, b"", &sig1).is_err());

        // Non-canonical S == L (malleability)
        let l_le: [u8; 32] = decode_hex(
            "edd3f55c1a631258d69cf7a2def9de1400000000000000000000000000000010",
        );
        let mut sig_s_eq_l = sig1;
        sig_s_eq_l[32..64].copy_from_slice(&l_le);
        assert_eq!(
            ed25519_verify(&pk1, b"", &sig_s_eq_l),
            Err(UpdaterError::NonCanonicalScalar)
        );

        // Non-canonical S > L (L + 1)
        let mut sig_s_gt_l = sig_s_eq_l;
        sig_s_gt_l[32] = sig_s_gt_l[32].wrapping_add(1);
        assert_eq!(
            ed25519_verify(&pk1, b"", &sig_s_gt_l),
            Err(UpdaterError::NonCanonicalScalar)
        );

        // Non-canonical R.y == p (2^255 - 19 = 0x7fff...ffed in LE: ed ff ... 7f)
        let mut sig_non_canon_r = sig1;
        sig_non_canon_r[0..32].fill(0xff);
        sig_non_canon_r[0] = 0xed;
        sig_non_canon_r[31] = 0x7f;
        assert_eq!(
            ed25519_verify(&pk1, b"", &sig_non_canon_r),
            Err(UpdaterError::NonCanonicalPoint)
        );

        // x = 0 with sign bit 1 (y = 1, MSB set) is invalid per RFC 8032 §5.1.3 step 4
        let mut zero_neg_x = [0u8; 32];
        zero_neg_x[0] = 0x01;
        zero_neg_x[31] = 0x80;
        assert_eq!(
            ed25519_verify(&zero_neg_x, b"", &sig1),
            Err(UpdaterError::InvalidCurvePoint)
        );

        // Small-order identity point A = (0, 1)
        let mut identity_pt = [0u8; 32];
        identity_pt[0] = 0x01;
        let mut zero_sig = [0u8; 64];
        zero_sig[0] = 0x01;
        assert_eq!(
            ed25519_verify(&identity_pt, b"", &zero_sig),
            Err(UpdaterError::SmallOrderPoint)
        );

        // Small-order torsion points: order 2 (0, p - 1) and order 4 (sqrt(-1), 0)
        let order2: [u8; 32] =
            decode_hex("ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f");
        assert_eq!(
            ed25519_verify(&order2, b"", &sig1),
            Err(UpdaterError::SmallOrderPoint)
        );
        let order4: [u8; 32] =
            decode_hex("0000000000000000000000000000000000000000000000000000000000000000");
        assert_eq!(
            ed25519_verify(&order4, b"", &sig1),
            Err(UpdaterError::SmallOrderPoint)
        );
    }

    #[test]
    fn verify_release_manifest_accepts_valid_and_rejects_downgrade_http_schema_and_sha256() {
        let seed: [u8; 32] =
            decode_hex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
        let pk: [u8; 32] =
            decode_hex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");
        let payload = b"synthetic-notarized-dmg-payload";
        let payload_sha = sha256_hex(payload);

        let manifest_json = serde_json::json!({
            "schema": 1,
            "version": "1.2.0",
            "url": "https://github.com/khawkins98/sheepstation/releases/download/v1.2.0/SheepStation_1.2.0_aarch64.dmg",
            "sha256": payload_sha,
            "buildId": "release-1.2.0"
        });
        let manifest_bytes = serde_json::to_vec(&manifest_json).unwrap();
        let sig = test_sign_rfc8032_seed(&seed, &manifest_bytes);
        let sig_hex = encode_hex(&sig);
        let sig_b64 = encode_b64(&sig);

        // Valid hex signature & matching payload SHA-256
        let parsed = verify_release_manifest(
            &manifest_bytes,
            &sig_hex,
            &pk,
            "1.0.0",
            Some(&payload_sha),
        )
        .unwrap();
        assert_eq!(parsed.version, "1.2.0");

        // Valid base64 signature without payload check yet
        let parsed_b64 =
            verify_release_manifest(&manifest_bytes, &sig_b64, &pk, "1.1.9", None).unwrap();
        assert_eq!(parsed_b64.sha256, payload_sha);

        // Same version no-op rejected
        assert!(matches!(
            verify_release_manifest(&manifest_bytes, &sig_hex, &pk, "1.2.0", None),
            Err(UpdaterError::VersionNotNewer { .. })
        ));

        // Downgrade rejected (including numeric 1.10.0 vs 1.2.0)
        assert!(matches!(
            verify_release_manifest(&manifest_bytes, &sig_hex, &pk, "1.10.0", None),
            Err(UpdaterError::VersionNotNewer { .. })
        ));

        // Payload SHA-256 mismatch rejected
        let wrong_sha = "f".repeat(64);
        assert!(matches!(
            verify_release_manifest(&manifest_bytes, &sig_hex, &pk, "1.0.0", Some(&wrong_sha)),
            Err(UpdaterError::PayloadSha256Mismatch { .. })
        ));

        // Malformed signature length rejected
        assert!(matches!(
            verify_release_manifest(&manifest_bytes, "abcd", &pk, "1.0.0", None),
            Err(UpdaterError::InvalidSignatureFormat(_))
        ));

        // Truncated / malformed JSON rejected cleanly without panic
        let truncated = b"{\"schema\":1";
        let truncated_sig = encode_hex(&test_sign_rfc8032_seed(&seed, truncated));
        assert!(matches!(
            verify_release_manifest(truncated, &truncated_sig, &pk, "1.0.0", None),
            Err(UpdaterError::MalformedManifestJson(_))
        ));

        // HTTP URL rejected
        let http_bytes = serde_json::to_vec(&serde_json::json!({
            "schema": 1,
            "version": "1.2.0",
            "url": "http://example.com/SheepStation.dmg",
            "sha256": payload_sha
        }))
        .unwrap();
        let http_sig = encode_hex(&test_sign_rfc8032_seed(&seed, &http_bytes));
        assert!(matches!(
            verify_release_manifest(&http_bytes, &http_sig, &pk, "1.0.0", None),
            Err(UpdaterError::InsecureUrl(_))
        ));

        // Pre-release version older than release version rejected
        let pre_bytes = serde_json::to_vec(&serde_json::json!({
            "schema": 1,
            "version": "1.2.0-rc.1",
            "url": "https://example.com/SheepStation.dmg",
            "sha256": payload_sha
        }))
        .unwrap();
        let pre_sig = encode_hex(&test_sign_rfc8032_seed(&seed, &pre_bytes));
        assert!(matches!(
            verify_release_manifest(&pre_bytes, &pre_sig, &pk, "1.2.0", None),
            Err(UpdaterError::VersionNotNewer { .. })
        ));

        // Invalid semver and non-HTTPS schemes rejected
        for bad_ver in ["1.2", "v1.2.0", "", "01.2.0"] {
            let b = serde_json::to_vec(&serde_json::json!({
                "schema": 1,
                "version": bad_ver,
                "url": "https://example.com/SheepStation.dmg",
                "sha256": payload_sha
            }))
            .unwrap();
            let s = encode_hex(&test_sign_rfc8032_seed(&seed, &b));
            assert!(matches!(
                verify_release_manifest(&b, &s, &pk, "1.0.0", None),
                Err(UpdaterError::InvalidVersion(_))
            ));
        }
        for bad_url in ["file:///tmp/app.dmg", "ftp://example.com/app.dmg", "https://"] {
            let b = serde_json::to_vec(&serde_json::json!({
                "schema": 1,
                "version": "1.2.0",
                "url": bad_url,
                "sha256": payload_sha
            }))
            .unwrap();
            let s = encode_hex(&test_sign_rfc8032_seed(&seed, &b));
            assert!(matches!(
                verify_release_manifest(&b, &s, &pk, "1.0.0", None),
                Err(UpdaterError::InsecureUrl(_))
            ));
        }

        // Wrong schema rejected
        let bad_schema_bytes = serde_json::to_vec(&serde_json::json!({
            "schema": 2,
            "version": "1.2.0",
            "url": "https://example.com/SheepStation.dmg",
            "sha256": payload_sha
        }))
        .unwrap();
        let bad_schema_sig = encode_hex(&test_sign_rfc8032_seed(&seed, &bad_schema_bytes));
        assert_eq!(
            verify_release_manifest(&bad_schema_bytes, &bad_schema_sig, &pk, "1.0.0", None),
            Err(UpdaterError::UnsupportedSchema(2))
        );

        // Uppercase SHA-256 rejected
        let upper_sha_bytes = serde_json::to_vec(&serde_json::json!({
            "schema": 1,
            "version": "1.2.0",
            "url": "https://example.com/SheepStation.dmg",
            "sha256": payload_sha.to_ascii_uppercase()
        }))
        .unwrap();
        let upper_sha_sig = encode_hex(&test_sign_rfc8032_seed(&seed, &upper_sha_bytes));
        assert!(matches!(
            verify_release_manifest(&upper_sha_bytes, &upper_sha_sig, &pk, "1.0.0", None),
            Err(UpdaterError::InvalidSha256(_))
        ));
    }

    #[test]
    fn assess_snapshot_update_risk_handles_empty_multi_vm_and_corrupt_manifests() {
        let tmp = TempDir::new("updater-snaps");

        // 1. Empty / missing library
        let missing = tmp.path.join("nonexistent");
        let empty_impact = assess_snapshot_update_risk(&missing, Some("1.0.0")).unwrap();
        assert!(!empty_impact.blocking_warning_required);
        assert!(empty_impact.affected_vms.is_empty());
        assert_eq!(empty_impact.total_snapshots, 0);
        assert_eq!(empty_impact.unreadable_manifests, 0);

        let lib = tmp.path.join("VMs");
        fs::create_dir_all(&lib).unwrap();
        let blank_impact = assess_snapshot_update_risk(&lib, Some("1.0.0")).unwrap();
        assert!(!blank_impact.blocking_warning_required);

        // 2. Multi-VM active snapshots + hibernation label
        let vm_a = lib.join("mac-alpha");
        let vm_b = lib.join("mac-beta");
        let snaps_a = vm_a.join(SNAPSHOTS_DIR_NAME);
        let snaps_b = vm_b.join(SNAPSHOTS_DIR_NAME);
        fs::create_dir_all(snaps_a.join("snap-1")).unwrap();
        fs::create_dir_all(snaps_a.join("snap-2-suspended")).unwrap();
        fs::create_dir_all(snaps_b.join("snap-3")).unwrap();

        fs::write(
            snaps_a.join("snap-1").join(MANIFEST_FILENAME),
            serde_json::to_vec(&sample_snapshot_manifest("uuid-1", "1.0.0")).unwrap(),
        )
        .unwrap();
        fs::write(
            snaps_a.join("snap-2-suspended").join(MANIFEST_FILENAME),
            serde_json::to_vec(&sample_snapshot_manifest("uuid-2", "0.9.5")).unwrap(),
        )
        .unwrap();
        fs::write(
            snaps_a.join(".labels.json"),
            serde_json::json!({ "snap-2-suspended": SUSPENDED_SNAPSHOT_NAME }).to_string(),
        )
        .unwrap();
        fs::write(
            snaps_b.join("snap-3").join(MANIFEST_FILENAME),
            serde_json::to_vec(&sample_snapshot_manifest("uuid-3", "0.9.0")).unwrap(),
        )
        .unwrap();

        let impact = assess_snapshot_update_risk(&lib, Some("1.0.0")).unwrap();
        assert!(impact.blocking_warning_required);
        assert_eq!(impact.total_snapshots, 3);
        assert_eq!(impact.unreadable_manifests, 0);
        assert_eq!(impact.affected_vms.len(), 2);
        let alpha = impact.affected_vms.iter().find(|v| v.vm_id == "mac-alpha").unwrap();
        assert_eq!(alpha.snapshot_count, 2);
        assert!(alpha.has_suspended_state);
        assert_eq!(alpha.mismatched_build_ids, vec!["0.9.5".to_string()]);

        // 3. Corrupt snapshot manifest fails safe with blocking warning
        let vm_c = lib.join("mac-corrupt");
        fs::create_dir_all(vm_c.join(SNAPSHOTS_DIR_NAME).join("snap-bad")).unwrap();
        fs::write(
            vm_c.join(SNAPSHOTS_DIR_NAME).join("snap-bad").join(MANIFEST_FILENAME),
            b"{not valid json",
        )
        .unwrap();
        let corrupt_impact = assess_snapshot_update_risk(&lib, Some("1.0.0")).unwrap();
        assert!(corrupt_impact.blocking_warning_required);
        assert_eq!(corrupt_impact.total_snapshots, 3);
        assert_eq!(corrupt_impact.unreadable_manifests, 1);
        let gamma = corrupt_impact.affected_vms.iter().find(|v| v.vm_id == "mac-corrupt").unwrap();
        assert_eq!(gamma.unreadable_count, 1);
    }

    #[test]
    fn decode_base64_64_rejects_mixed_std_and_url_alphabets() {
        let seed: [u8; 32] =
            decode_hex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60");
        let sig = test_sign_rfc8032_seed(&seed, b"mixed-alphabet-check");
        let std_b64 = encode_b64(&sig);
        assert!(decode_base64_64(&std_b64).is_some());

        // Construct an 88-char base64 string mixing '+' (standard) and '_' (URL-safe).
        let mixed = format!("+_{}", &std_b64[2..]);
        assert_eq!(mixed.len(), 88);
        assert!(decode_base64_64(&mixed).is_none());

        // Also reject '-' paired with '/'.
        let mixed_alt = format!("-/{}", &std_b64[2..]);
        assert!(decode_base64_64(&mixed_alt).is_none());
    }

    #[test]
    fn validate_https_url_rejects_userinfo_empty_port_backslash_and_non_ascii() {
        assert!(validate_https_url(
            "https://github.com/khawkins98/sheepstation/releases/download/v1.2.0/app.dmg"
        )
        .is_ok());
        assert!(validate_https_url("https://example.com:8443/app.dmg").is_ok());

        for bad in [
            "https://good.example@evil.example/app.dmg",
            "https://example.com:/app.dmg",
            "https://example.com:",
            "https://example.com\\app.dmg",
            "https://exámple.com/app.dmg",
            "https://example.com/café.dmg",
        ] {
            assert!(
                matches!(validate_https_url(bad), Err(UpdaterError::InsecureUrl(_))),
                "expected InsecureUrl for {bad}"
            );
        }
    }

    #[test]
    fn assess_snapshot_update_risk_uses_label_not_snap_id_and_counts_symlinks() {
        let tmp = TempDir::new("updater-n3");
        let lib = tmp.path.join("VMs");
        let vm_a = lib.join("mac-a");
        let snaps_a = vm_a.join(SNAPSHOTS_DIR_NAME);
        fs::create_dir_all(snaps_a.join("test-suspended-check")).unwrap();
        fs::write(
            snaps_a.join("test-suspended-check").join(MANIFEST_FILENAME),
            serde_json::to_vec(&sample_snapshot_manifest("uuid-a", "1.0.0")).unwrap(),
        )
        .unwrap();
        fs::write(
            snaps_a.join(".labels.json"),
            serde_json::json!({ "test-suspended-check": "Checkpoint" }).to_string(),
        )
        .unwrap();

        let no_susp = assess_snapshot_update_risk(&lib, Some("1.0.0")).unwrap();
        assert_eq!(no_susp.total_snapshots, 1);
        assert!(!no_susp.affected_vms[0].has_suspended_state);

        // A snapshot without "suspended" in its ID DOES set has_suspended_state when labelled Suspended.
        fs::create_dir_all(snaps_a.join("snap-opaque-id")).unwrap();
        fs::write(
            snaps_a.join("snap-opaque-id").join(MANIFEST_FILENAME),
            serde_json::to_vec(&sample_snapshot_manifest("uuid-b", "1.0.0")).unwrap(),
        )
        .unwrap();
        fs::write(
            snaps_a.join(".labels.json"),
            serde_json::json!({
                "test-suspended-check": "Checkpoint",
                "snap-opaque-id": SUSPENDED_SNAPSHOT_NAME
            })
            .to_string(),
        )
        .unwrap();

        let with_susp = assess_snapshot_update_risk(&lib, Some("1.0.0")).unwrap();
        assert_eq!(with_susp.total_snapshots, 2);
        assert!(with_susp.affected_vms[0].has_suspended_state);

        #[cfg(unix)]
        {
            let target_dir = tmp.path.join("outside-target");
            fs::create_dir_all(&target_dir).unwrap();
            std::os::unix::fs::symlink(&target_dir, snaps_a.join("snap-symlink")).unwrap();
            std::os::unix::fs::symlink(&target_dir, lib.join("mac-symlink")).unwrap();

            let sym_impact = assess_snapshot_update_risk(&lib, Some("1.0.0")).unwrap();
            assert!(sym_impact.blocking_warning_required);
            assert_eq!(sym_impact.unreadable_manifests, 2);
            let vm_a_entry = sym_impact
                .affected_vms
                .iter()
                .find(|v| v.vm_id == "mac-a")
                .unwrap();
            assert_eq!(vm_a_entry.unreadable_count, 1);
            let vm_sym_entry = sym_impact
                .affected_vms
                .iter()
                .find(|v| v.vm_id == "mac-symlink")
                .unwrap();
            assert_eq!(vm_sym_entry.unreadable_count, 1);
        }
    }
}
