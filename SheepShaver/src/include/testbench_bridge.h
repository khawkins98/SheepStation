/*
 * testbench_bridge.h - In-guest testbench verdict channel over OP_DEBUG_STR (0xfe67).
 *
 * Design precedent: Frodo 4.5 (Christian Bauer, cebix) testbench mode exit-code
 * channel, adapted to SheepStation's OP_DEBUG_STR (0xfe67) transport so the
 * sealed ROM compatibility plan stays unchanged.
 *
 * Protocol (gated by NS_TESTBENCH=1):
 *   "[SHEEPSTATION-TESTBENCH]rc=<0-49> nonce=<X>"
 *     -> emits "[TESTBENCH] rc=<N> nonce=<X>" on stderr, sets exit code 200+N,
 *        and triggers RequestHostForceQuit().
 *   "[SHEEPSTATION-TESTBENCH]nonce"
 *     -> packs up to 12 bytes of NS_TESTBENCH_NONCE into d0..d3 (zero guest
 *        RAM writes; d0 = 0x54420100 | len on success, 0 otherwise).
 */
#ifndef TESTBENCH_BRIDGE_H
#define TESTBENCH_BRIDGE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
	NS_TB_MAGIC_HEADER = 0x54420100u, /* 'T','B',1,len */
	NS_TB_MAX_RC = 49u,
	NS_TB_EXIT_BASE = 200,
	NS_TB_NONCE_MAX_LEN = 64u,
	NS_TB_NONCE_REG_MAX_LEN = 12u
};

typedef enum {
	NS_TB_NOT_OURS = 0,
	NS_TB_IGNORED = 1,
	NS_TB_NONCE_QUERY = 2,
	NS_TB_REPORT = 3,
	NS_TB_NONCE_MISMATCH = 4,
	NS_TB_MALFORMED = 5
} NsTestbenchKind;

typedef struct {
	NsTestbenchKind kind;
	uint32_t rc;
	char nonce[NS_TB_NONCE_MAX_LEN + 1];
	uint32_t regs[4];
} NsTestbenchDecision;

static inline int ns_testbench_is_enabled(const char *env_val) {
	return (env_val != NULL && strcmp(env_val, "1") == 0) ? 1 : 0;
}

static inline int ns_testbench_nonce_char_ok(unsigned char c) {
	return ((c >= '0' && c <= '9') ||
	        (c >= 'A' && c <= 'Z') ||
	        (c >= 'a' && c <= 'z') ||
	        c == '_' || c == '-') ? 1 : 0;
}

static inline int ns_testbench_nonce_valid(const char *s, size_t len) {
	size_t i;
	if (s == NULL || len == 0 || len > NS_TB_NONCE_MAX_LEN)
		return 0;
	for (i = 0; i < len; ++i) {
		if (!ns_testbench_nonce_char_ok((unsigned char)s[i]))
			return 0;
	}
	return 1;
}

static inline void ns_testbench_pack_nonce_regs(const char *expected_nonce, uint32_t out_regs[4]) {
	size_t len, i;
	out_regs[0] = out_regs[1] = out_regs[2] = out_regs[3] = 0u;
	if (expected_nonce == NULL)
		return;
	len = strlen(expected_nonce);
	if (len == 0 || len > NS_TB_NONCE_REG_MAX_LEN || !ns_testbench_nonce_valid(expected_nonce, len))
		return;
	out_regs[0] = NS_TB_MAGIC_HEADER | (uint32_t)len;
	for (i = 0; i < len; ++i) {
		const unsigned idx = 1u + (unsigned)(i / 4u);
		const unsigned shift = 24u - 8u * (unsigned)(i % 4u);
		out_regs[idx] |= ((uint32_t)(unsigned char)expected_nonce[i]) << shift;
	}
}

static inline NsTestbenchDecision ns_testbench_parse_and_decide(
    const char *str,
    size_t len,
    const char *env_enabled,
    const char *expected_nonce) {
	static const char kPrefix[] = "[SHEEPSTATION-TESTBENCH]";
	const size_t prefix_len = sizeof(kPrefix) - 1u;
	NsTestbenchDecision dec;
	const char *p;
	size_t rem;

	memset(&dec, 0, sizeof(dec));
	if (str == NULL || len < prefix_len || memcmp(str, kPrefix, prefix_len) != 0) {
		dec.kind = NS_TB_NOT_OURS;
		return dec;
	}
	if (!ns_testbench_is_enabled(env_enabled)) {
		dec.kind = NS_TB_IGNORED;
		return dec;
	}

	p = str + prefix_len;
	rem = len - prefix_len;

	if (rem == 5u && memcmp(p, "nonce", 5u) == 0) {
		dec.kind = NS_TB_NONCE_QUERY;
		ns_testbench_pack_nonce_regs(expected_nonce, dec.regs);
		return dec;
	}

	/* Strictly parse "rc=<0-49> nonce=<X>" */
	if (rem < 11u || memcmp(p, "rc=", 3u) != 0) {
		dec.kind = NS_TB_MALFORMED;
		return dec;
	}
	p += 3u;
	rem -= 3u;

	if (rem == 0u || p[0] < '0' || p[0] > '9') {
		dec.kind = NS_TB_MALFORMED;
		return dec;
	}
	uint32_t rc = 0u;
	if (p[0] == '0') {
		rc = 0u;
		p += 1u;
		rem -= 1u;
	} else {
		rc = (uint32_t)(p[0] - '0');
		p += 1u;
		rem -= 1u;
		if (rem > 0u && p[0] >= '0' && p[0] <= '9') {
			rc = rc * 10u + (uint32_t)(p[0] - '0');
			p += 1u;
			rem -= 1u;
		}
	}
	if (rc > NS_TB_MAX_RC) {
		dec.kind = NS_TB_MALFORMED;
		return dec;
	}
	if (rem < 8u || memcmp(p, " nonce=", 7u) != 0) {
		dec.kind = NS_TB_MALFORMED;
		return dec;
	}
	p += 7u;
	rem -= 7u;
	if (!ns_testbench_nonce_valid(p, rem)) {
		dec.kind = NS_TB_MALFORMED;
		return dec;
	}

	if (expected_nonce != NULL && expected_nonce[0] != '\0') {
		size_t exp_len = strlen(expected_nonce);
		if (exp_len != rem || memcmp(p, expected_nonce, rem) != 0) {
			dec.kind = NS_TB_NONCE_MISMATCH;
			return dec;
		}
	}

	dec.kind = NS_TB_REPORT;
	dec.rc = rc;
	memcpy(dec.nonce, p, rem);
	dec.nonce[rem] = '\0';
	dec.regs[0] = 1u;
	return dec;
}

#ifdef __cplusplus
}
#endif

#endif /* TESTBENCH_BRIDGE_H */
