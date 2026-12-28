/*
 * host_policy.h - Shared ASCII policy parsing and big-endian wire helpers.
 *
 * Header-only and safe under C, C++11, and C++17. Used by opt-in host bridges
 * to avoid duplicating env parsing and endian conversion logic.
 */
#ifndef HOST_POLICY_H
#define HOST_POLICY_H

#include <stdint.h>

static inline unsigned char ns_host_ascii_lower(unsigned char c)
{
	return (c >= 'A' && c <= 'Z') ? (unsigned char)(c - 'A' + 'a') : c;
}

static inline int ns_host_str_eq_ascii_ci(const char *a, const char *b)
{
	if (!a || !b)
		return 0;
	while (*a && *b) {
		if (ns_host_ascii_lower((unsigned char)*a++) !=
		    ns_host_ascii_lower((unsigned char)*b++))
			return 0;
	}
	return (*a == '\0' && *b == '\0') ? 1 : 0;
}

/* Explicit non-empty env_val overrides default_val.
 * "1", "true", and "yes" (ASCII case-insensitive) return 1.
 * Any other non-empty env_val fails closed to 0.
 * NULL or empty env_val returns default_val ? 1 : 0. */
static inline int ns_host_parse_bool_env(const char *env_val, int default_val)
{
	if (env_val && env_val[0] != '\0') {
		if (ns_host_str_eq_ascii_ci(env_val, "1") ||
		    ns_host_str_eq_ascii_ci(env_val, "true") ||
		    ns_host_str_eq_ascii_ci(env_val, "yes"))
			return 1;
		return 0;
	}
	return default_val ? 1 : 0;
}

static inline uint16_t ns_host_read_be16(const uint8_t *p)
{
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t ns_host_read_be32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) |
	       ((uint32_t)p[1] << 16) |
	       ((uint32_t)p[2] << 8) |
	       (uint32_t)p[3];
}

static inline void ns_host_write_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)((v >> 8) & 0xFFu);
	p[1] = (uint8_t)(v & 0xFFu);
}

static inline void ns_host_write_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)((v >> 24) & 0xFFu);
	p[1] = (uint8_t)((v >> 16) & 0xFFu);
	p[2] = (uint8_t)((v >> 8) & 0xFFu);
	p[3] = (uint8_t)(v & 0xFFu);
}

#endif /* HOST_POLICY_H */
