/*
 *  rom_decode.hpp - Reusable Mac ROM image decoder + type detection
 *
 *  Extracted from rom_patches.cpp so that standalone tools (rom-inspect) and the
 *  emulator share one decode path.  Header-only and self-contained: depends only
 *  on <stdint.h> + <arpa/inet.h>, with no SheepShaver runtime globals.  The
 *  emulator's DecodeROM() wraps decode_rom_image() with ROMBaseHost/ROM_SIZE.
 *
 *  Handles three on-disk ROM formats:
 *    - raw 4 MB plain image
 *    - CHRP container, LZSS-compressed payload
 *    - CHRP container, parcels payload (each 'rom ' parcel is itself LZSS)
 *
 *  rom_detect_type() returns the ROM type by matching the nanokernel ID string at
 *  decoded offset 0x30d064.  The returned int matches the ROMTYPE_* enum ordering
 *  in rom_patches.h (TNT=0 .. NEWWORLD=5), or -1 if unrecognized.
 *
 *  See docs/archive/2026-06/superpowers/specs/2026-06-03-rom-inspector-design.md
 */

#ifndef ROM_DECODE_HPP
#define ROM_DECODE_HPP

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <arpa/inet.h>   /* ntohl */

#ifndef FOURCC
#define FOURCC(a,b,c,d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))
#endif

/* Size of the decoded ROM image. Must match cpu_emulation.h's ROM_SIZE. */
#ifndef ROM_DECODE_SIZE
#define ROM_DECODE_SIZE 0x400000
#endif

/* Offset of the nanokernel ID string within the decoded ROM image. */
#define ROM_NANOKERNEL_ID_OFFSET 0x30d064

/* Decode LZSS data (verbatim from rom_patches.cpp). */
static inline void decode_lzss(const uint8_t *src, uint8_t *dest, int size)
{
	char dict[0x1000];
	int run_mask = 0, dict_idx = 0xfee;
	for (;;) {
		if (run_mask < 0x100) {
			// Start new run
			if (--size < 0)
				break;
			run_mask = *src++ | 0xff00;
		}
		bool bit = run_mask & 1;
		run_mask >>= 1;
		if (bit) {
			// Verbatim copy
			if (--size < 0)
				break;
			int c = *src++;
			dict[dict_idx++] = c;
			*dest++ = c;
			dict_idx &= 0xfff;
		} else {
			// Copy from dictionary
			if (--size < 0)
				break;
			int idx = *src++;
			if (--size < 0)
				break;
			int cnt = *src++;
			idx |= (cnt << 4) & 0xf00;
			cnt = (cnt & 0x0f) + 3;
			while (cnt--) {
				char c = dict[idx++];
				dict[dict_idx++] = c;
				*dest++ = c;
				idx &= 0xfff;
				dict_idx &= 0xfff;
			}
		}
	}
}

/* Decode parcels of ROM image (MacOS 9.X and even earlier).
 * Verbatim from rom_patches.cpp, with debug prints removed. */
static inline void decode_parcels(const uint8_t *src, uint8_t *dest, int size)
{
	uint32_t parcel_offset = 0x14;
	while (parcel_offset != 0) {
		const uint32_t *parcel_data = (const uint32_t *)(src + parcel_offset);
		uint32_t next_offset = ntohl(parcel_data[0]);
		uint32_t parcel_type = ntohl(parcel_data[1]);
		if (parcel_type == FOURCC('r','o','m',' ')) {
			uint32_t lzss_offset  = ntohl(parcel_data[2]);
			uint32_t lzss_size = ((uintptr_t)src + next_offset) - ((uintptr_t)parcel_data + lzss_offset);
			decode_lzss((const uint8_t *)parcel_data + lzss_offset, dest, lzss_size);
		}
		parcel_offset = next_offset;
	}
}

/* On-disk ROM format, for reporting. */
enum rom_format {
	ROM_FMT_RAW = 0,        /* plain 4 MB image */
	ROM_FMT_CHRP_LZSS,      /* CHRP container, LZSS payload */
	ROM_FMT_CHRP_PARCELS,   /* CHRP container, parcels payload */
	ROM_FMT_UNKNOWN = -1
};

/* CHRP boot-script spelling for the compressed toolbox-parcels payload.
 * v02.13 calls the same prcl byte range lzss-offset/lzss-size; later ROMs call
 * it parcels-offset/parcels-size.  The payload magic, not the historical name,
 * determines whether it is safe to feed the parcel pipeline. */
enum rom_prcl_schema {
	ROM_PRCL_SCHEMA_PARCELS = 0,
	ROM_PRCL_SCHEMA_LZSS = 1
};

static inline bool rom_decode_fail(char *err, size_t errsz, const char *msg)
{
	if (err != NULL && errsz != 0) {
		strncpy(err, msg, errsz - 1);
		err[errsz - 1] = '\0';
	}
	return false;
}

static inline bool rom_hex_digit(uint8_t c, uint32_t *value)
{
	if (c >= '0' && c <= '9') *value = c - '0';
	else if (c >= 'a' && c <= 'f') *value = c - 'a' + 10;
	else if (c >= 'A' && c <= 'F') *value = c - 'A' + 10;
	else return false;
	return true;
}

/* Locate an exact `<six hex digits> constant <name>` declaration.  Count every
 * token occurrence, including malformed ones, so duplicated or corrupted boot
 * scripts cannot silently select the first value. */
static inline bool rom_find_unique_hex_constant(const uint8_t *data, size_t size,
                                                const char *name,
                                                uint32_t *value, unsigned *count)
{
	const char prefix[] = " constant ";
	const size_t prefix_len = sizeof(prefix) - 1;
	const size_t name_len = strlen(name);
	unsigned seen = 0;
	bool valid = false;
	uint32_t parsed = 0;
	for (size_t i = 0; i + prefix_len + name_len <= size; ++i) {
		if (memcmp(data + i, prefix, prefix_len) != 0 ||
		    memcmp(data + i + prefix_len, name, name_len) != 0)
			continue;
		++seen;
		if (i < 6)
			continue;
		uint32_t v = 0, digit = 0;
		bool digits_ok = true;
		for (size_t j = i - 6; j < i; ++j) {
			if (!rom_hex_digit(data[j], &digit)) {
				digits_ok = false;
				break;
			}
			v = (v << 4) | digit;
		}
		/* Refuse a truncated view of a longer hexadecimal token. */
		if (digits_ok && (i == 6 || !rom_hex_digit(data[i - 7], &digit))) {
			valid = true;
			parsed = v;
		}
	}
	if (count != NULL) *count = seen;
	if (seen == 1 && valid) {
		if (value != NULL) *value = parsed;
		return true;
	}
	return false;
}

/* Parse the exact compressed prcl range used by both admitted CHRP layouts.
 * Refusal is deliberate: a mixed, partial, duplicated, inconsistent, or
 * out-of-range script must never make us stage guessed/decompressed bytes. */
static inline bool rom_parse_compressed_prcl_range(const uint8_t *data, size_t size,
                                                   uint32_t *offset,
                                                   uint32_t *payload_size,
                                                   int *schema,
                                                   char *err, size_t errsz)
{
	if (data == NULL || size < 11 || memcmp(data, "<CHRP-BOOT>", 11) != 0)
		return rom_decode_fail(err, errsz, "ROM is not a <CHRP-BOOT> container");

	uint32_t parcels_off = 0, parcels_size = 0;
	uint32_t lzss_off = 0, lzss_size = 0, info_size = 0;
	unsigned parcels_off_n = 0, parcels_size_n = 0;
	unsigned lzss_off_n = 0, lzss_size_n = 0, info_size_n = 0;
	const bool parcels_off_ok = rom_find_unique_hex_constant(
		data, size, "parcels-offset", &parcels_off, &parcels_off_n);
	const bool parcels_size_ok = rom_find_unique_hex_constant(
		data, size, "parcels-size", &parcels_size, &parcels_size_n);
	const bool lzss_off_ok = rom_find_unique_hex_constant(
		data, size, "lzss-offset", &lzss_off, &lzss_off_n);
	const bool lzss_size_ok = rom_find_unique_hex_constant(
		data, size, "lzss-size", &lzss_size, &lzss_size_n);
	const bool info_size_ok = rom_find_unique_hex_constant(
		data, size, "info-size", &info_size, &info_size_n);

	const bool parcels_complete = parcels_off_ok && parcels_size_ok;
	const bool lzss_complete = lzss_off_ok && lzss_size_ok;
	const bool parcels_absent = parcels_off_n == 0 && parcels_size_n == 0;
	const bool lzss_absent = lzss_off_n == 0 && lzss_size_n == 0;
	if ((!parcels_complete && !lzss_complete) ||
	    (parcels_complete && !lzss_absent) ||
	    (lzss_complete && !parcels_absent))
		return rom_decode_fail(err, errsz,
			"compressed payload constants are missing, duplicated, partial, or ambiguous");
	if (!info_size_ok || info_size_n != 1)
		return rom_decode_fail(err, errsz, "info-size constant is missing or duplicated");

	const uint32_t off = parcels_complete ? parcels_off : lzss_off;
	const uint32_t siz = parcels_complete ? parcels_size : lzss_size;
	if ((uint64_t)off + siz > size || siz < 0x14)
		return rom_decode_fail(err, errsz, "compressed payload range exceeds ROM file");
	if ((uint64_t)off + siz != info_size)
		return rom_decode_fail(err, errsz, "compressed payload end does not match info-size");
	if (memcmp(data + off, "prcl", 4) != 0)
		return rom_decode_fail(err, errsz, "compressed payload magic is not 'prcl'");

	if (offset != NULL) *offset = off;
	if (payload_size != NULL) *payload_size = siz;
	if (schema != NULL)
		*schema = parcels_complete ? ROM_PRCL_SCHEMA_PARCELS : ROM_PRCL_SCHEMA_LZSS;
	return true;
}

/* Decode a ROM image of `size` bytes from `data` into `dest` (`dest_size` bytes).
 * Generalized DecodeROM(): the emulator passes ROMBaseHost / ROM_SIZE.
 * If `out_fmt` is non-NULL it receives the detected on-disk format.
 * Returns true on success. */
static inline bool decode_rom_image(const uint8_t *data, uint32_t size,
                                    uint8_t *dest, uint32_t dest_size,
                                    int *out_fmt)
{
	if (out_fmt) *out_fmt = ROM_FMT_UNKNOWN;

	if (size == dest_size) {
		// Plain ROM image
		memcpy(dest, data, dest_size);
		if (out_fmt) *out_fmt = ROM_FMT_RAW;
		return true;
	}
	else if (size >= 11 && strncmp((const char *)data, "<CHRP-BOOT>", 11) == 0) {
		// CHRP compressed ROM image. Work on a NUL-terminated copy so string
		// searches cannot run past short or malformed ROM files.
		char *rom_text = new char[size + 1];
		memcpy(rom_text, data, size);
		rom_text[size] = '\0';

		uint32_t image_offset = 0, image_size = 0;
		bool decode_info_ok = false;

		char *s = strstr(rom_text, "constant lzss-offset");
		if (s != NULL) {
			// Probably a plain LZSS compressed ROM image
			if (s >= rom_text + 7 && sscanf(s - 7, "%06x", &image_offset) == 1) {
				s = strstr(rom_text, "constant lzss-size");
				if (s != NULL && s >= rom_text + 7 && (sscanf(s - 7, "%06x", &image_size) == 1))
					decode_info_ok = true;
			}
		}
		else {
			// Probably a MacOS 9.2.x ROM image
			s = strstr(rom_text, "constant parcels-offset");
			if (s != NULL) {
				if (s >= rom_text + 7 && sscanf(s - 7, "%06x", &image_offset) == 1) {
					s = strstr(rom_text, "constant parcels-size");
					if (s != NULL && s >= rom_text + 7 && (sscanf(s - 7, "%06x", &image_size) == 1))
						decode_info_ok = true;
				}
			}
		}
		delete[] rom_text;

		// No valid information to decode the ROM found, or the embedded image
		// points outside the bytes that were actually read?
		if (!decode_info_ok || image_offset > size || image_size > size - image_offset || image_size < 4)
			return false;

		// Check signature, this could be a parcels-based ROM image
		uint32_t rom_signature;
		memcpy(&rom_signature, data + image_offset, sizeof(rom_signature));
		rom_signature = ntohl(rom_signature);
		if (rom_signature == FOURCC('p','r','c','l')) {
			decode_parcels(data + image_offset, dest, image_size);
			if (out_fmt) *out_fmt = ROM_FMT_CHRP_PARCELS;
		}
		else {
			decode_lzss(data + image_offset, dest, image_size);
			if (out_fmt) *out_fmt = ROM_FMT_CHRP_LZSS;
		}
		return true;
	}
	return false;
}

/* Detect ROM type from the nanokernel ID string in a decoded image.
 * Returns -1 if unrecognized, else 0..5 matching rom_patches.h ROMTYPE_* ordering. */
static inline int rom_detect_type(const uint8_t *decoded)
{
	const char *id = (const char *)decoded + ROM_NANOKERNEL_ID_OFFSET;
	if (!memcmp(id, "Boot TNT", 8))           return 0;  /* ROMTYPE_TNT */
	if (!memcmp(id, "Boot Alchemy", 12))      return 1;  /* ROMTYPE_ALCHEMY */
	if (!memcmp(id, "Boot Zanzibar", 13))     return 2;  /* ROMTYPE_ZANZIBAR */
	if (!memcmp(id, "Boot Gazelle", 12))      return 3;  /* ROMTYPE_GAZELLE */
	if (!memcmp(id, "Boot Gossamer", 13))     return 4;  /* ROMTYPE_GOSSAMER */
	if (!memcmp(id, "NewWorld", 8))           return 5;  /* ROMTYPE_NEWWORLD */
	return -1;
}

static inline const char *rom_type_name(int type)
{
	switch (type) {
	case 0: return "TNT";
	case 1: return "Alchemy";
	case 2: return "Zanzibar";
	case 3: return "Gazelle";
	case 4: return "Gossamer";
	case 5: return "NewWorld";
	default: return "UNKNOWN";
	}
}

static inline const char *rom_format_name(int fmt)
{
	switch (fmt) {
	case ROM_FMT_RAW:          return "raw 4MB image";
	case ROM_FMT_CHRP_LZSS:    return "CHRP container, LZSS payload";
	case ROM_FMT_CHRP_PARCELS: return "CHRP container, parcels payload";
	default:                   return "unknown";
	}
}

#endif /* ROM_DECODE_HPP */
