/*
 * rom_identity_digest.hpp - small, dependency-free one-shot digests for ROM admission
 *
 * The sealed NewWorld admission path must hash proprietary ROM bytes before it
 * mutates or publishes them.  Keeping these one-shot implementations header-only
 * lets the standalone machine tests and rom-inspect exercise the exact production
 * code without adding an OpenSSL/CommonCrypto runtime dependency.
 */

#ifndef ROM_IDENTITY_DIGEST_HPP
#define ROM_IDENTITY_DIGEST_HPP

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline uint32_t rom_identity_rotl32(uint32_t v, unsigned n)
{
	return (v << n) | (v >> (32 - n));
}

static inline uint32_t rom_identity_rotr32(uint32_t v, unsigned n)
{
	return (v >> n) | (v << (32 - n));
}

static inline void rom_identity_hex(const uint8_t *digest, size_t len, char *out)
{
	static const char hex[] = "0123456789abcdef";
	for (size_t i = 0; i < len; ++i) {
		out[i * 2] = hex[digest[i] >> 4];
		out[i * 2 + 1] = hex[digest[i] & 0x0f];
	}
	out[len * 2] = '\0';
}

static inline void rom_identity_sha256_block(const uint8_t block[64], uint32_t state[8])
{
	static const uint32_t k[64] = {
		0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
		0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
		0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
		0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
		0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
		0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
		0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
		0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
		0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
		0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
		0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
		0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
		0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
		0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
		0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
		0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
	};
	uint32_t w[64];
	for (size_t i = 0; i < 16; ++i) {
		const size_t o = i * 4;
		w[i] = ((uint32_t)block[o] << 24) |
		       ((uint32_t)block[o + 1] << 16) |
		       ((uint32_t)block[o + 2] << 8) |
		       (uint32_t)block[o + 3];
	}
	for (size_t i = 16; i < 64; ++i) {
		const uint32_t s0 = rom_identity_rotr32(w[i - 15], 7) ^
		                    rom_identity_rotr32(w[i - 15], 18) ^
		                    (w[i - 15] >> 3);
		const uint32_t s1 = rom_identity_rotr32(w[i - 2], 17) ^
		                    rom_identity_rotr32(w[i - 2], 19) ^
		                    (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}

	uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
	uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
	for (size_t i = 0; i < 64; ++i) {
		const uint32_t s1 = rom_identity_rotr32(e, 6) ^
		                    rom_identity_rotr32(e, 11) ^
		                    rom_identity_rotr32(e, 25);
		const uint32_t ch = (e & f) ^ ((~e) & g);
		const uint32_t t1 = h + s1 + ch + k[i] + w[i];
		const uint32_t s0 = rom_identity_rotr32(a, 2) ^
		                    rom_identity_rotr32(a, 13) ^
		                    rom_identity_rotr32(a, 22);
		const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		const uint32_t t2 = s0 + maj;
		h = g; g = f; f = e; e = d + t1;
		d = c; c = b; b = a; a = t1 + t2;
	}
	state[0] += a; state[1] += b; state[2] += c; state[3] += d;
	state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

static inline void rom_identity_sha256_hex(const uint8_t *data, size_t len, char out[65])
{
	uint32_t state[8] = {
		0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
		0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
	};
	const size_t full = len & ~(size_t)63;
	for (size_t i = 0; i < full; i += 64)
		rom_identity_sha256_block(data + i, state);

	uint8_t tail[128];
	memset(tail, 0, sizeof tail);
	const size_t rem = len - full;
	if (rem != 0)
		memcpy(tail, data + full, rem);
	tail[rem] = 0x80;
	const size_t final_size = rem < 56 ? 64 : 128;
	const uint64_t bits = (uint64_t)len * 8;
	for (size_t i = 0; i < 8; ++i)
		tail[final_size - 1 - i] = (uint8_t)(bits >> (i * 8));
	rom_identity_sha256_block(tail, state);
	if (final_size == 128)
		rom_identity_sha256_block(tail + 64, state);

	uint8_t digest[32];
	for (size_t i = 0; i < 8; ++i) {
		digest[i * 4] = (uint8_t)(state[i] >> 24);
		digest[i * 4 + 1] = (uint8_t)(state[i] >> 16);
		digest[i * 4 + 2] = (uint8_t)(state[i] >> 8);
		digest[i * 4 + 3] = (uint8_t)state[i];
	}
	rom_identity_hex(digest, sizeof digest, out);
}

static inline void rom_identity_md5_block(const uint8_t block[64], uint32_t state[4])
{
	static const uint32_t k[64] = {
		0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
		0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
		0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
		0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
		0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
		0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
		0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
		0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
		0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
		0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
		0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
		0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
		0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
		0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
		0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
		0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
	};
	static const uint8_t s[64] = {
		7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
		5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
		4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
		6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
	};
	uint32_t m[16];
	for (size_t i = 0; i < 16; ++i) {
		const size_t o = i * 4;
		m[i] = (uint32_t)block[o] |
		       ((uint32_t)block[o + 1] << 8) |
		       ((uint32_t)block[o + 2] << 16) |
		       ((uint32_t)block[o + 3] << 24);
	}

	uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
	for (uint32_t i = 0; i < 64; ++i) {
		uint32_t f, g;
		if (i < 16) {
			f = (b & c) | ((~b) & d); g = i;
		} else if (i < 32) {
			f = (d & b) | ((~d) & c); g = (5 * i + 1) & 15;
		} else if (i < 48) {
			f = b ^ c ^ d; g = (3 * i + 5) & 15;
		} else {
			f = c ^ (b | (~d)); g = (7 * i) & 15;
		}
		const uint32_t next = d;
		d = c; c = b;
		b += rom_identity_rotl32(a + f + k[i] + m[g], s[i]);
		a = next;
	}
	state[0] += a; state[1] += b; state[2] += c; state[3] += d;
}

static inline void rom_identity_md5_hex(const uint8_t *data, size_t len, char out[33])
{
	uint32_t state[4] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
	const size_t full = len & ~(size_t)63;
	for (size_t i = 0; i < full; i += 64)
		rom_identity_md5_block(data + i, state);

	uint8_t tail[128];
	memset(tail, 0, sizeof tail);
	const size_t rem = len - full;
	if (rem != 0)
		memcpy(tail, data + full, rem);
	tail[rem] = 0x80;
	const size_t final_size = rem < 56 ? 64 : 128;
	const uint64_t bits = (uint64_t)len * 8;
	for (size_t i = 0; i < 8; ++i)
		tail[final_size - 8 + i] = (uint8_t)(bits >> (i * 8));
	rom_identity_md5_block(tail, state);
	if (final_size == 128)
		rom_identity_md5_block(tail + 64, state);

	uint8_t digest[16];
	for (size_t i = 0; i < 4; ++i) {
		digest[i * 4] = (uint8_t)state[i];
		digest[i * 4 + 1] = (uint8_t)(state[i] >> 8);
		digest[i * 4 + 2] = (uint8_t)(state[i] >> 16);
		digest[i * 4 + 3] = (uint8_t)(state[i] >> 24);
	}
	rom_identity_hex(digest, sizeof digest, out);
}

#endif
