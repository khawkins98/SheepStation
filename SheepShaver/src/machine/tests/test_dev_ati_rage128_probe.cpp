/*
 * test_dev_ati_rage128_probe.cpp - BAR2 census contract for issue #331.
 */

#include "../../Unix/sysdeps.h"
#include "dev_ati_rage128_probe.h"
#include "ati_pm4_host_renderer.h"
#include "device_state_codec.h"
#include "ati_r128_2d.h"
#include "ati_r128_raster.h"
#include "dev_pci_config.h"
#include "main.h"

#include <algorithm>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int n_pass;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

struct MockGuestMemory {
	uint32_t base;
	uint64_t read_calls;
	uint8_t bytes[0x5000];
};

/* Apple Ps also emits a 16,138-dword tiled producer. Keep its backing static
 * and isolated rather than inflating every small stack fixture in this suite. */
struct LargeMockGuestMemory {
	uint32_t base;
	uint64_t read_calls;
	uint32_t fail_addr;
	bool fail_enabled;
	uint8_t bytes[0x18000];
};

static bool large_mock_read_le32(void *opaque, uint32_t addr, uint32_t *value)
{
	LargeMockGuestMemory *m = (LargeMockGuestMemory *)opaque;
	m->read_calls++;
	if (m->fail_enabled && addr == m->fail_addr)
		return false;
	if (addr < m->base || addr - m->base > sizeof(m->bytes) - 4u)
		return false;
	const uint8_t *p = m->bytes + (addr - m->base);
	*value = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	return true;
}

static void large_mock_write_le32(LargeMockGuestMemory *m, uint32_t addr,
	                              uint32_t value)
{
	uint8_t *p = m->bytes + (addr - m->base);
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
	p[2] = (uint8_t)(value >> 16);
	p[3] = (uint8_t)(value >> 24);
}

static bool mock_read_le32(void *opaque, uint32_t addr, uint32_t *value)
{
	MockGuestMemory *m = (MockGuestMemory *)opaque;
	m->read_calls++;
	if (addr < m->base || addr - m->base > sizeof(m->bytes) - 4u)
		return false;
	const uint8_t *p = m->bytes + (addr - m->base);
	*value = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
	return true;
}

static bool mock_gart_base(void *opaque, uint32_t *value)
{
	MockGuestMemory *m = (MockGuestMemory *)opaque;
	*value = m->base;
	return true;
}

static void mock_write_le32(MockGuestMemory *m, uint32_t addr, uint32_t value)
{
	uint8_t *p = m->bytes + (addr - m->base);
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
	p[2] = (uint8_t)(value >> 16);
	p[3] = (uint8_t)(value >> 24);
}

static bool mock_device_write_le32(void *opaque, uint32_t addr,
                                   uint32_t value)
{
	MockGuestMemory *m = (MockGuestMemory *)opaque;
	if (addr < m->base || addr - m->base > sizeof(m->bytes) - 4u)
		return false;
	mock_write_le32(m, addr, value);
	return true;
}

static uint32_t pci_bus32(uint32_t logical)
{
	return (logical >> 24) | ((logical >> 8) & 0x0000ff00u) |
	       ((logical << 8) & 0x00ff0000u) | (logical << 24);
}

struct MockFill32 {
	unsigned calls;
	uint32_t offset, pitch, x, y, width, height, color;
};

struct MockCopy32 {
	unsigned calls;
	uint32_t src_offset, src_pitch, dst_offset, dst_pitch;
	uint32_t pixel_bytes;
	uint32_t src_x, src_y, dst_x, dst_y, width, height;
};

struct MockHostData {
	unsigned calls;
	uint32_t dst_pitch_offset, x, y, width, height, raster_words;
	uint32_t first, last;
	uint64_t producer_seq;
	uint8_t producer_kind;
	bool host_big_endian;
};

struct MockHostDataMemory {
	unsigned calls;
	uint8_t *vram;
	uint64_t vram_size;
	AtiRage128TextureWordCensus source, readback;
};

struct MockDepthClear16 {
	unsigned calls;
	bool accept;
	uint32_t offset, pitch;
	bool tiled;
	uint16_t x, y, width, height, depth;
};

struct MockDepthClear {
	unsigned calls;
	bool accept;
	uint32_t offset, pitch, bytes_per_pixel, depth;
	bool tiled;
	uint16_t x, y, width, height;
};

struct MockR100Hostdata {
	unsigned calls;
	bool accept;
	uint32_t offset, pitch, words, mask, first, last;
	uint16_t x, y, width, height;
	uint8_t host_swap, dst_endian;
};

struct MockR100Paint {
	unsigned calls;
	bool accept;
	uint32_t offset, pitch;
	uint16_t x, y, width, height, color;
};

struct MockR100Paint32 {
	unsigned calls;
	bool accept;
	uint32_t offset, pitch, color;
	uint16_t x, y, width, height;
};

static bool mock_r100_paint32(
    void *opaque, uint32_t offset, uint32_t pitch, uint16_t x, uint16_t y,
    uint16_t width, uint16_t height, uint32_t color)
{
	MockR100Paint32 *paint = (MockR100Paint32 *)opaque;
	paint->calls++;
	paint->offset = offset;
	paint->pitch = pitch;
	paint->x = x;
	paint->y = y;
	paint->width = width;
	paint->height = height;
	paint->color = color;
	return paint->accept;
}

struct MockR100PaintMulti {
	unsigned calls;
	bool accept;
	uint32_t offset, pitch, count;
	uint16_t color;
	AtiR100PaintRect15 rects[17];
};

struct MockR100PaintMulti32 {
	unsigned calls;
	bool accept;
	uint32_t offset, pitch, color, count;
	AtiR100PaintRect32 rects[17];
};

static bool mock_r100_paint_multi32(
    void *opaque, uint32_t offset, uint32_t pitch, uint32_t color,
    const AtiR100PaintRect32 *rects, uint32_t rect_count)
{
	MockR100PaintMulti32 *paint = (MockR100PaintMulti32 *)opaque;
	paint->calls++;
	paint->offset = offset;
	paint->pitch = pitch;
	paint->color = color;
	paint->count = rect_count;
	if (rect_count <= 17u)
		memcpy(paint->rects, rects, rect_count * sizeof(rects[0]));
	return paint->accept;
}

struct MockR100HiddenClear {
	unsigned calls;
	bool accept;
	uint32_t offset, pitch, color;
	uint16_t width, height;
};

struct MockR100HiddenCopy {
	unsigned calls;
	bool accept;
	uint32_t src_offset;
	uint16_t src_x, src_y, dst_x, dst_y, width, height;
	uint8_t source[32u * 19u * 4u];
	uint8_t destination[32u * 19u * 4u];
};

static bool mock_r100_hidden_copy32(
    void *opaque, uint32_t src_offset, uint32_t src_pitch,
    uint32_t dst_offset, uint32_t dst_pitch, uint16_t src_x,
    uint16_t src_y, uint16_t dst_x, uint16_t dst_y,
    uint16_t width, uint16_t height, uint8_t src_endian,
    uint8_t dst_endian)
{
	MockR100HiddenCopy *copy = (MockR100HiddenCopy *)opaque;
	copy->calls++;
	copy->src_offset = src_offset;
	copy->src_x = src_x;
	copy->src_y = src_y;
	copy->dst_x = dst_x;
	copy->dst_y = dst_y;
	copy->width = width;
	copy->height = height;
	/* Mirror the sink's memory-safety boundary. The decoder separately proves
	 * the exact six-band grammar before any of these bounded records can arrive. */
	const bool first = src_x == 92u && src_y == 109u && dst_x == 604u &&
	    dst_y == 109u && width == 32u && height == 19u;
	const bool second = src_x == 92u && src_y == 0u && dst_x == 604u &&
	    dst_y == 128u && width == 32u && height == 13u;
	const bool third = src_x == 98u && src_y == 13u && dst_x == 610u &&
	    dst_y == 141u && width == 19u && height == 13u;
	const bool tiled_band = width != 0u && height != 0u &&
	    (uint32_t)src_x + width <= 128u &&
	    (uint32_t)src_y + height <= 128u &&
	    (uint32_t)dst_x + width <= 640u &&
	    (uint32_t)dst_y + height <= 480u;
	if (!copy->accept ||
	    (src_offset != 0x01f91000u && src_offset != 0x01fa1000u &&
	     src_offset != 0x01fb1000u) ||
	    src_pitch != 512u ||
	    dst_offset != 0x00008000u || dst_pitch != 2560u ||
	    (!first && !second && !third && !tiled_band) ||
	    src_endian != 2u || dst_endian != 2u)
		return false;
	memcpy(copy->destination, copy->source, sizeof(copy->source));
	return true;
}

static bool mock_r100_hidden_clear32(
    void *opaque, uint32_t offset, uint32_t pitch, uint16_t width,
    uint16_t height, uint32_t color)
{
	MockR100HiddenClear *clear = (MockR100HiddenClear *)opaque;
	clear->calls++;
	clear->offset = offset;
	clear->pitch = pitch;
	clear->width = width;
	clear->height = height;
	clear->color = color;
	return clear->accept;
}

static bool mock_r100_paint_multi15(
    void *opaque, uint32_t offset, uint32_t pitch, uint16_t color,
    const AtiR100PaintRect15 *rects, uint32_t rect_count)
{
	MockR100PaintMulti *paint = (MockR100PaintMulti *)opaque;
	paint->calls++;
	paint->offset = offset;
	paint->pitch = pitch;
	paint->color = color;
	paint->count = rect_count;
	if (rect_count <= 17u)
		memcpy(paint->rects, rects, rect_count * sizeof(rects[0]));
	return paint->accept;
}

struct MockR100Mono {
	unsigned calls;
	bool accept;
	uint32_t offset, pitch, rows, first, last;
	uint16_t x, y, width, height, foreground, background;
	uint8_t host_swap, dst_endian;
};

struct MockR100Mono32 {
	unsigned calls;
	bool accept;
	uint8_t bytes[72];
};

struct MockR100TransBlt {
	unsigned calls;
	bool accept;
	uint16_t source[32u * 32u];
	uint16_t destination[32u * 32u];
};

struct MockR100Cursor32Triplet {
	unsigned upload_calls, mask_calls, copy_calls;
	bool accept_upload, accept_mask, accept_copy;
	bool upload_contract, mask_contract, copy_contract;
	uint16_t last_dst_x, last_dst_y;
	uint32_t hidden[32u * 32u];
	uint32_t visible[32u * 32u];
};

static uint32_t mock_swap32(uint32_t value)
{
	return ((value & 0x000000ffu) << 24) |
	       ((value & 0x0000ff00u) << 8) |
	       ((value & 0x00ff0000u) >> 8) |
	       ((value & 0xff000000u) >> 24);
}

static bool mock_r100_cursor_hostdata32(
    void *opaque, uint32_t dst_offset, uint32_t dst_pitch,
    uint16_t dst_x, uint16_t dst_y, uint16_t width, uint16_t height,
    const uint32_t *words, uint32_t word_count, uint32_t write_mask,
    uint8_t host_swap, uint8_t dst_endian)
{
	MockR100Cursor32Triplet *cursor = (MockR100Cursor32Triplet *)opaque;
	cursor->upload_calls++;
	cursor->upload_contract = dst_offset == 0x01ffa000u &&
	    dst_pitch == 128u && dst_x == 0u && dst_y == 0u &&
	    width == 32u && height == 32u && word_count == 1024u &&
	    write_mask == 0x00ffffffu && host_swap == 2u && dst_endian == 2u;
	if (!cursor->accept_upload || !cursor->upload_contract)
		return false;
	for (uint32_t i = 0; i < word_count; ++i) {
		const uint32_t pixel = mock_swap32(words[i]);
		cursor->hidden[i] = (cursor->hidden[i] & ~write_mask) |
		    (pixel & write_mask);
	}
	return true;
}

static bool mock_r100_cursor_mono32(
    void *opaque, uint32_t dst_offset, uint32_t dst_pitch,
    uint16_t dst_x, uint16_t dst_y, uint16_t width, uint16_t height,
    const uint32_t *rows, uint32_t row_count, uint32_t foreground,
    uint32_t background, uint8_t host_swap, uint8_t dst_endian)
{
	MockR100Cursor32Triplet *cursor = (MockR100Cursor32Triplet *)opaque;
	cursor->mask_calls++;
	cursor->mask_contract = dst_offset == 0x01ffa000u &&
	    dst_pitch == 128u && dst_x == 0u && dst_y == 0u &&
	    width == 32u && height == 32u && row_count == 32u &&
	    foreground == 0xffffffffu && background == 0u &&
	    host_swap == 0u && dst_endian == 2u;
	if (!cursor->accept_mask || !cursor->mask_contract)
		return false;
	for (uint32_t y = 0; y < row_count; ++y) {
		const uint32_t bits = rows[y];
		for (uint32_t x = 0; x < width; ++x)
			cursor->hidden[y * width + x] =
			    (bits & (0x80000000u >> x)) ? foreground : background;
	}
	return true;
}

static bool mock_r100_cursor_trans_blt32(
    void *opaque, uint32_t src_offset, uint32_t src_pitch,
    uint32_t dst_offset, uint32_t dst_pitch, uint16_t src_x,
    uint16_t src_y, uint16_t dst_x, uint16_t dst_y,
    uint16_t width, uint16_t height, uint32_t compare_mask,
    uint32_t source_reference, uint8_t src_endian, uint8_t dst_endian)
{
	MockR100Cursor32Triplet *cursor = (MockR100Cursor32Triplet *)opaque;
	cursor->copy_calls++;
	cursor->last_dst_x = dst_x;
	cursor->last_dst_y = dst_y;
	cursor->copy_contract = src_offset == 0x01ffa000u && src_pitch == 128u &&
	    dst_offset == 0x00008000u && dst_pitch == 2560u &&
	    src_x == 0u && src_y == 0u &&
	    (uint32_t)dst_x + 32u <= 640u && (uint32_t)dst_y + 32u <= 480u &&
	    width == 32u && height == 32u && compare_mask == 0xff000000u &&
	    source_reference == 0u && src_endian == 2u && dst_endian == 2u;
	if (!cursor->accept_copy || !cursor->copy_contract)
		return false;
	uint32_t source[32u * 32u];
	memcpy(source, cursor->hidden, sizeof(source));
	for (uint32_t i = 0; i < 32u * 32u; ++i) {
		/* R100 comparator function 4 is SRC_CMP_EQ_COLOR: alpha/key zero
		 * copies, while mask-created 0xff preserves the destination. */
		if ((source[i] & compare_mask) ==
		    (source_reference & compare_mask))
			cursor->visible[i] = source[i];
	}
	return true;
}

struct MockR100BulkHostdata {
	unsigned calls;
	bool accept;
	uint32_t offset, pitch, words, first, last;
	uint16_t x, y, width, height;
	uint16_t clip_left, clip_top, clip_right, clip_bottom;
	uint8_t bytes_per_pixel, host_swap, dst_endian;
};

static bool mock_r100_bulk_hostdata(
    void *opaque, uint32_t offset, uint32_t pitch, uint16_t x, uint16_t y,
    uint16_t width, uint16_t height, uint16_t clip_left, uint16_t clip_top,
    uint16_t clip_right, uint16_t clip_bottom, uint8_t bytes_per_pixel,
    const uint32_t *words, uint32_t word_count, uint8_t host_swap,
    uint8_t dst_endian)
{
	MockR100BulkHostdata *bulk = (MockR100BulkHostdata *)opaque;
	bulk->calls++;
	bulk->offset = offset;
	bulk->pitch = pitch;
	bulk->words = word_count;
	bulk->first = word_count != 0u ? words[0] : 0u;
	bulk->last = word_count != 0u ? words[word_count - 1u] : 0u;
	bulk->x = x;
	bulk->y = y;
	bulk->width = width;
	bulk->height = height;
	bulk->clip_left = clip_left;
	bulk->clip_top = clip_top;
	bulk->clip_right = clip_right;
	bulk->clip_bottom = clip_bottom;
	bulk->bytes_per_pixel = bytes_per_pixel;
	bulk->host_swap = host_swap;
	bulk->dst_endian = dst_endian;
	return bulk->accept;
}

static bool mock_r100_mono32(
    void *opaque, uint32_t dst_offset, uint32_t dst_pitch,
    uint16_t dst_x, uint16_t dst_y, uint16_t width, uint16_t height,
    const uint32_t *row_words, uint32_t row_count, uint32_t foreground,
    uint32_t background, uint8_t host_swap, uint8_t dst_endian)
{
	MockR100Mono32 *mono = (MockR100Mono32 *)opaque;
	mono->calls++;
	const bool exact8 = width == 8u && row_words != NULL &&
	                    row_words[0] == 0xffffffffu;
	const bool exact16 = width == 16u && row_words != NULL &&
	                     row_words[0] == 0xffffc0ffu;
	if (!mono->accept || row_words == NULL ||
	    dst_offset != 0x01f79000u || dst_pitch != 128u ||
	    dst_x != 0u || dst_y != 0u || (!exact8 && !exact16) || height != 1u ||
	    row_count != 1u ||
	    foreground != 0xffffffffu || background != 0u ||
	    host_swap != 0u || dst_endian != 2u)
		return false;
	for (unsigned column = 0; column < width; ++column) {
		const uint32_t pixel =
		    (row_words[0] & (0x80000000u >> column))
		        ? foreground : background;
		uint8_t *dst = mono->bytes + 4u + column * 4u;
		dst[0] = (uint8_t)(pixel >> 24);
		dst[1] = (uint8_t)(pixel >> 16);
		dst[2] = (uint8_t)(pixel >> 8);
		dst[3] = (uint8_t)pixel;
	}
	return true;
}

static bool mock_r100_trans_blt15(
    void *opaque, uint32_t src_offset, uint32_t src_pitch,
    uint32_t dst_offset, uint32_t dst_pitch, uint16_t src_x,
    uint16_t src_y, uint16_t dst_x, uint16_t dst_y,
    uint16_t width, uint16_t height, uint32_t compare_mask,
    uint32_t source_reference, uint8_t src_endian, uint8_t dst_endian)
{
	MockR100TransBlt *blt = (MockR100TransBlt *)opaque;
	blt->calls++;
	if (!blt->accept || src_offset != 0x01ffb000u || src_pitch != 64u ||
	    dst_offset != 0x00008000u || dst_pitch != 1280u ||
	    src_x != 0u || src_y != 0u || dst_x != 17u || dst_y != 19u ||
	    width != 32u || height != 32u || compare_mask != 0x80008000u ||
	    source_reference != 0u || src_endian != 1u || dst_endian != 1u)
		return false;
	for (unsigned i = 0; i < 32u * 32u; ++i)
		if ((blt->source[i] & (uint16_t)compare_mask) ==
		    ((uint16_t)source_reference & (uint16_t)compare_mask))
			blt->destination[i] = blt->source[i];
	return true;
}

static bool mock_r100_hostdata15(
    void *opaque, uint32_t offset, uint32_t pitch,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height,
    const uint32_t *words, uint32_t word_count, uint32_t mask,
    uint8_t host_swap, uint8_t dst_endian)
{
	MockR100Hostdata *upload = (MockR100Hostdata *)opaque;
	upload->calls++;
	upload->offset = offset;
	upload->pitch = pitch;
	upload->x = x;
	upload->y = y;
	upload->width = width;
	upload->height = height;
	upload->words = word_count;
	upload->mask = mask;
	upload->first = words[0];
	upload->last = words[word_count - 1u];
	upload->host_swap = host_swap;
	upload->dst_endian = dst_endian;
	return upload->accept;
}

static bool mock_r100_paint15(void *opaque, uint32_t offset, uint32_t pitch,
                              uint16_t x, uint16_t y, uint16_t width,
                              uint16_t height, uint16_t color)
{
	MockR100Paint *paint = (MockR100Paint *)opaque;
	paint->calls++;
	paint->offset = offset;
	paint->pitch = pitch;
	paint->x = x;
	paint->y = y;
	paint->width = width;
	paint->height = height;
	paint->color = color;
	return paint->accept;
}

static bool mock_r100_mono15(
    void *opaque, uint32_t offset, uint32_t pitch,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height,
    const uint32_t *row_words, uint32_t row_count, uint16_t foreground,
    uint16_t background, uint8_t host_swap, uint8_t dst_endian)
{
	MockR100Mono *mono = (MockR100Mono *)opaque;
	mono->calls++;
	mono->offset = offset;
	mono->pitch = pitch;
	mono->x = x;
	mono->y = y;
	mono->width = width;
	mono->height = height;
	mono->rows = row_count;
	mono->first = row_words[0];
	mono->last = row_words[row_count - 1u];
	mono->foreground = foreground;
	mono->background = background;
	mono->host_swap = host_swap;
	mono->dst_endian = dst_endian;
	return mono->accept;
}

struct MockPrim {
	unsigned calls;
	unsigned reject_call;
	uint32_t format;
	uint32_t control;
	uint32_t vertex_word_count;
	uint32_t context[ATI_RAGE128_3D_CONTEXT_DWORDS];
	uint16_t context_valid;
	uint32_t scale_3d_cntl;
	uint32_t fpu_setup;
	bool fpu_setup_valid;
	uint32_t constant_color;
	bool constant_color_valid;
	uint32_t prim_tex_cntl;
	uint32_t prim_tex_combine;
	uint32_t tex_size_pitch;
	uint32_t tex_offset[ATI_RAGE128_TEXTURE_PAIR_MIPS];
	uint16_t tex_offset_valid;
	uint8_t fog_table[ATI_RAGE128_FOG_TABLE_ENTRIES];
	bool fog_table_valid;
};

struct MockPrimFlush {
	unsigned calls;
	unsigned reason[ATI_RAGE128_PRIM_FLUSH_REASONS];
	unsigned packet_type[4];
	uint32_t last_header;
	uint32_t last_payload;
	uint32_t last_first_value;
	uint32_t last_second_value;
	uint32_t last_last_value;
};

static bool mock_fill32(void *opaque, uint32_t offset, uint32_t pitch,
	                     uint32_t x, uint32_t y, uint32_t width,
	                     uint32_t height, uint32_t color)
{
	MockFill32 *fill = (MockFill32 *)opaque;
	fill->calls++;
	fill->offset = offset;
	fill->pitch = pitch;
	fill->x = x;
	fill->y = y;
	fill->width = width;
	fill->height = height;
	fill->color = color;
	return true;
}

static bool mock_mono_invert32(void *opaque, uint32_t offset, uint32_t pitch,
    uint32_t x, uint32_t y, uint32_t width, uint32_t height,
    uint32_t bitmap0, uint32_t bitmap1)
{
	CHECK(bitmap0 == 0xaa55aa55u && bitmap1 == 0xaa55aa55u);
	return mock_fill32(opaque, offset, pitch, x, y, width, height, bitmap0);
}


static AtiRage128ProbeDepthClearDisposition mock_depth_clear16(
    void *opaque, uint32_t offset, uint32_t pitch, bool tiled,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height,
    uint16_t depth)
{
	MockDepthClear16 *clear = (MockDepthClear16 *)opaque;
	clear->calls++;
	clear->offset = offset;
	clear->pitch = pitch;
	clear->tiled = tiled;
	clear->x = x;
	clear->y = y;
	clear->width = width;
	clear->height = height;
	clear->depth = depth;
	return clear->accept ? ATI_RAGE128_DEPTH_CLEAR_EXECUTED
	                     : ATI_RAGE128_DEPTH_CLEAR_REJECTED;
}

static AtiRage128ProbeDepthClearDisposition mock_depth_clear(
    void *opaque, uint32_t offset, uint32_t pitch, uint32_t bytes_per_pixel,
    bool tiled, uint16_t x, uint16_t y, uint16_t width, uint16_t height,
    uint32_t depth)
{
	MockDepthClear *clear = (MockDepthClear *)opaque;
	clear->calls++;
	clear->offset = offset;
	clear->pitch = pitch;
	clear->bytes_per_pixel = bytes_per_pixel;
	clear->tiled = tiled;
	clear->x = x;
	clear->y = y;
	clear->width = width;
	clear->height = height;
	clear->depth = depth;
	return clear->accept ? ATI_RAGE128_DEPTH_CLEAR_EXECUTED
	                     : ATI_RAGE128_DEPTH_CLEAR_REJECTED;
}

static bool mock_copy32(void *opaque, uint32_t src_offset, uint32_t src_pitch,
	                     uint32_t dst_offset, uint32_t dst_pitch,
	                     uint32_t pixel_bytes,
	                     uint32_t src_x, uint32_t src_y,
	                     uint32_t dst_x, uint32_t dst_y,
	                     uint32_t width, uint32_t height)
{
	MockCopy32 *copy = (MockCopy32 *)opaque;
	copy->calls++;
	copy->src_offset = src_offset;
	copy->src_pitch = src_pitch;
	copy->dst_offset = dst_offset;
	copy->dst_pitch = dst_pitch;
	copy->pixel_bytes = pixel_bytes;
	copy->src_x = src_x;
	copy->src_y = src_y;
	copy->dst_x = dst_x;
	copy->dst_y = dst_y;
	copy->width = width;
	copy->height = height;
	return true;
}

static bool mock_hostdata32(void *opaque, uint32_t dst_pitch_offset,
	                         uint32_t x, uint32_t y, uint32_t width,
	                         uint32_t height, const uint32_t *raster,
	                         uint32_t raster_words, bool host_big_endian,
	                         uint64_t producer_seq, uint8_t producer_kind)
{
	MockHostData *hostdata = (MockHostData *)opaque;
	hostdata->calls++;
	hostdata->dst_pitch_offset = dst_pitch_offset;
	hostdata->x = x;
	hostdata->y = y;
	hostdata->width = width;
	hostdata->height = height;
	hostdata->raster_words = raster_words;
	hostdata->first = raster_words != 0u ? raster[0] : 0u;
	hostdata->last = raster_words != 0u ? raster[raster_words - 1u] : 0u;
	hostdata->producer_seq = producer_seq;
	hostdata->producer_kind = producer_kind;
	hostdata->host_big_endian = host_big_endian;
	return true;
}

static bool mock_hostdata32_memory(void *opaque, uint32_t dst_pitch_offset,
	                               uint32_t x, uint32_t y, uint32_t width,
	                               uint32_t height, const uint32_t *raster,
	                               uint32_t raster_words,
	                               bool host_big_endian, uint64_t producer_seq,
	                               uint8_t producer_kind)
{
	(void)producer_seq;
	(void)producer_kind;
	MockHostDataMemory *memory = (MockHostDataMemory *)opaque;
	if (x != 0u || y != 0u || !AtiRage128UploadHostdata16(memory->vram,
	        memory->vram_size, dst_pitch_offset, width, height, raster,
	        raster_words, host_big_endian))
		return false;
	AtiRage128TextureUploadDescriptor descriptor = {};
	if (!AtiRage128CensusHostdata16(raster, raster_words, width * height,
	        host_big_endian, &memory->source) ||
	    !AtiRage128DecodeHostdata16Descriptor(dst_pitch_offset, width, height,
	        &descriptor) ||
	    !AtiRage128CensusUploadSurface16(memory->vram, memory->vram_size,
	        &descriptor, width, height, &memory->readback))
		return false;
	memory->calls++;
	return true;
}

static bool mock_hostdata32_reject(void *opaque, uint32_t dst_pitch_offset,
	                                uint32_t x, uint32_t y, uint32_t width,
	                                uint32_t height, const uint32_t *raster,
	                                uint32_t raster_words,
	                                bool host_big_endian, uint64_t producer_seq,
	                                uint8_t producer_kind)
{
	(void)dst_pitch_offset;
	(void)x;
	(void)y;
	(void)width;
	(void)height;
	(void)raster;
	(void)raster_words;
	(void)host_big_endian;
	(void)producer_seq;
	(void)producer_kind;
	MockHostData *hostdata = (MockHostData *)opaque;
	hostdata->calls++;
	return false;
}

static bool mock_prim32(void *opaque, uint32_t format, uint32_t control,
	                      const uint32_t *vertex_words,
	                      uint32_t vertex_word_count,
	                      const uint32_t *context, uint16_t context_valid,
	                      uint32_t scale_3d_cntl,
	                      uint32_t fpu_setup, bool fpu_setup_valid,
	                      uint32_t constant_color, bool constant_color_valid,
	                      uint32_t mc_src1_cntl, bool mc_src1_cntl_valid,
	                      uint32_t prim_tex_cntl,
	                      uint32_t prim_tex_combine,
	                      uint32_t tex_size_pitch,
	                      const uint32_t *tex_offsets,
	                      uint16_t tex_offset_valid,
	                      const uint8_t *fog_table,
	                      bool fog_table_valid)
{
	(void)vertex_words;
	MockPrim *prim = (MockPrim *)opaque;
	prim->calls++;
	prim->format = format;
	prim->control = control;
	prim->vertex_word_count = vertex_word_count;
	memcpy(prim->context, context, sizeof(prim->context));
	prim->context_valid = context_valid;
	prim->scale_3d_cntl = scale_3d_cntl;
	prim->fpu_setup = fpu_setup;
	prim->fpu_setup_valid = fpu_setup_valid;
	prim->constant_color = constant_color;
	prim->constant_color_valid = constant_color_valid;
	(void)mc_src1_cntl;
	(void)mc_src1_cntl_valid;
	prim->prim_tex_cntl = prim_tex_cntl;
	prim->prim_tex_combine = prim_tex_combine;
	prim->tex_size_pitch = tex_size_pitch;
	memcpy(prim->tex_offset, tex_offsets, sizeof(prim->tex_offset));
	prim->tex_offset_valid = tex_offset_valid;
	prim->fog_table_valid = fog_table_valid;
	if (fog_table != NULL)
		memcpy(prim->fog_table, fog_table, sizeof(prim->fog_table));
	return prim->reject_call == 0u || prim->calls != prim->reject_call;
}

static void mock_prim_flush(void *opaque,
	                         AtiRage128ProbePrimFlushReason reason,
	                         const AtiRage128ProbePrimFlushPacket *packet)
{
	MockPrimFlush *flush = (MockPrimFlush *)opaque;
	flush->calls++;
	if ((unsigned)reason < ATI_RAGE128_PRIM_FLUSH_REASONS)
		flush->reason[reason]++;
	if (packet != NULL && packet->type < 4u) {
		flush->packet_type[packet->type]++;
		flush->last_header = packet->header;
		flush->last_payload = packet->payload_dwords;
		flush->last_first_value = packet->first_value;
		flush->last_second_value = packet->second_value;
		flush->last_last_value = packet->last_value;
	}
}

struct MockPresentation {
	uint64_t second;
	unsigned census_calls, capture_before_calls, capture_after_calls;
	bool census_ok, capture_before_ok, capture_after_ok, row_equal;
	uint64_t source_hash, destination_before_hash, destination_after_hash;
	uint64_t source_nonzero_bytes;
};

struct MockDefaultHostdata {
	unsigned calls;
	uint32_t offset, pitch, width, height, words;
	uint8_t bytes_per_pixel, host_swap;
	bool accept;
};

static bool mock_default_hostdata(
    void *opaque, uint32_t offset, uint32_t pitch, uint32_t, uint32_t,
    uint32_t width, uint32_t height, uint32_t, uint32_t, uint32_t, uint32_t,
    uint8_t bytes_per_pixel, const uint32_t *, uint32_t words,
    uint8_t host_swap, AtiRage128DefaultHostdataResult *result)
{
	MockDefaultHostdata *mock = (MockDefaultHostdata *)opaque;
	mock->calls++;
	mock->offset = offset;
	mock->pitch = pitch;
	mock->width = width;
	mock->height = height;
	mock->words = words;
	mock->bytes_per_pixel = bytes_per_pixel;
	mock->host_swap = host_swap;
	if (result != NULL) {
		result->expected_hash = 0x1234u;
		result->before_hash = 0x5678u;
		result->after_hash = 0x1234u;
		result->bytes_compared = (uint64_t)width * height * bytes_per_pixel;
		result->bytes_changed = result->bytes_compared;
	}
	return mock->accept;
}

struct MockFrameLifecycle {
	unsigned calls;
	bool accept;
	AtiRage128FrameLifecycleIdentity identity;
};

static bool mock_frame_lifecycle(
	void *opaque, const AtiRage128FrameLifecycleIdentity *identity)
{
	MockFrameLifecycle *lifecycle = (MockFrameLifecycle *)opaque;
	if (identity == NULL)
		return false;
	lifecycle->calls++;
	lifecycle->identity = *identity;
	return lifecycle->accept;
}

struct MockPrecursorPrim {
	unsigned pre, accepted, rejected;
	uint64_t last_pre_seq, last_accepted_seq;
	AtiRage128PrecursorTarget last_pre;
};

static void mock_precursor_prim(void *opaque, unsigned phase,
	uint64_t packet_seq, const AtiRage128PrecursorTarget *target)
{
	MockPrecursorPrim *sink = (MockPrecursorPrim *)opaque;
	if (target == NULL)
		return;
	if (phase == ATI_RAGE128_PRECURSOR_PRIM_PRE) {
		sink->pre++;
		sink->last_pre_seq = packet_seq;
		sink->last_pre = *target;
	} else if (phase == ATI_RAGE128_PRECURSOR_PRIM_ACCEPTED) {
		sink->accepted++;
		sink->last_accepted_seq = packet_seq;
	} else {
		sink->rejected++;
	}
}

static uint64_t mock_present_now(void *opaque)
{
	return ((MockPresentation *)opaque)->second++;
}

static bool mock_present_census(
	void *opaque, uint32_t offset, uint32_t pitch_pixels,
	uint32_t bytes_per_pixel, bool tiled, uint32_t width, uint32_t height,
	AtiRage128PresentationSurfaceCensus *result)
{
	MockPresentation *present = (MockPresentation *)opaque;
	present->census_calls++;
	if (!present->census_ok || result == NULL || pitch_pixels != 640u ||
	    bytes_per_pixel != 2u || tiled || width != 640u || height != 480u ||
	    offset == 0x00008000u)
		return false;
	result->hash = present->source_hash;
	result->nonzero_bytes = present->source_nonzero_bytes;
	result->bytes = (uint64_t)width * height * bytes_per_pixel;
	return true;
}

static bool mock_present_capture(
	void *opaque, bool after_copy, uint32_t src_offset,
	uint32_t src_pitch_pixels, uint32_t dst_offset,
	uint32_t dst_pitch_pixels, uint32_t bytes_per_pixel,
	uint32_t width, uint32_t height,
	AtiRage128PresentationCaptureResult *result)
{
	MockPresentation *present = (MockPresentation *)opaque;
	if (result == NULL || src_offset == 0x00008000u ||
	    src_pitch_pixels != 640u || dst_offset != 0x00008000u ||
	    dst_pitch_pixels != 640u || bytes_per_pixel != 2u ||
	    width != 640u || height != 480u)
		return false;
	if (!after_copy) {
		present->capture_before_calls++;
		if (!present->capture_before_ok)
			return false;
		result->source_before_hash = present->source_hash;
		result->destination_before_hash = present->destination_before_hash;
		result->source_nonzero_bytes = present->source_nonzero_bytes;
		result->valid = true;
		return true;
	}
	present->capture_after_calls++;
	if (!present->capture_after_ok)
		return false;
	result->destination_after_hash = present->destination_after_hash;
	result->rows_compared = height;
	result->row_equal = present->row_equal;
	result->valid = true;
	return true;
}

struct IRQEdges {
	unsigned assertions;
	unsigned deassertions;
	bool level;
};

struct CursorEdges {
	unsigned calls;
	int16_t x, y;
	bool visible;
};

static void cursor_edge(void *opaque, int16_t x, int16_t y, bool visible)
{
	CursorEdges *edges = (CursorEdges *)opaque;
	edges->calls++;
	edges->x = x;
	edges->y = y;
	edges->visible = visible;
}

static void irq_edge(void *opaque, bool asserted)
{
	IRQEdges *edges = (IRQEdges *)opaque;
	edges->level = asserted;
	if (asserted)
		edges->assertions++;
	else
		edges->deassertions++;
}

static void seed_rejected_tex_join_state(AtiRage128ProbeDevice *d,
                                         uint32_t mip0)
{
	d->pm4_3d_prim_tex_valid = 0x1fffu;
	d->pm4_3d_prim_tex[2] = 0u; /* All eleven fixture mips are one texel. */
	for (uint32_t mip = 0u; mip < 11u; ++mip)
		d->pm4_3d_prim_tex[mip + 3u] = 0x1000u + mip * 0x100u;
	d->pm4_3d_prim_tex[3] = mip0;
}

static void seed_rejected_tex_candidate(AtiRage128ProbeDevice *d,
                                        uint64_t ordinal,
                                        uint64_t seq,
                                        uint64_t begin,
                                        uint64_t end)
{
	AtiRage128RejectedTexCandidate candidate = {};
	candidate.seq = seq;
	candidate.base = (uint32_t)begin;
	candidate.extent_begin = begin;
	candidate.extent_end = end;
	candidate.decoded_valid = 1u;
	candidate.payload_complete = 1u;
	d->pm4_reject_tex_candidates[
	    ordinal % ATI_RAGE128_REJECT_TEX_CANDIDATES] = candidate;
	d->pm4_reject_tex_total = ordinal + 1u;
	d->pm4_reject_tex_considered = ordinal + 1u;
	d->pm4_reject_tex_decoded = ordinal + 1u;
}

static void test_rejected_tex_join_instrument(void)
{
	/* Positive firing control: one preceding rejected writer overlaps mip 0. */
	static AtiRage128ProbeDevice positive = {};
	AtiRage128ProbeInit(&positive);
	seed_rejected_tex_join_state(&positive, 0x110u);
	seed_rejected_tex_candidate(&positive, 0u, 10u, 0x100u, 0x180u);
	AtiRage128ProbeObserveRejectedTexJoin(&positive, 20u, 1u);
	AtiRage128ProbeObserveRejectedTexJoin(&positive, 21u, 0u);
	CHECK(positive.pm4_reject_tex_overlap == 2u);
	CHECK(positive.pm4_reject_tex_no_overlap == 0u);
	CHECK(positive.pm4_reject_tex_fired == 2u);
	CHECK(positive.pm4_reject_tex_join_count == 2u);
	CHECK(positive.pm4_reject_tex_joins[0].candidate_seq == 10u);
	CHECK(positive.pm4_reject_tex_joins[0].candidate_extent_begin == 0x100u);
	CHECK(positive.pm4_reject_tex_joins[0].candidate_extent_end == 0x180u);
	CHECK(positive.pm4_reject_tex_joins[0].mip_overlap == 1u);
	CHECK(positive.pm4_reject_tex_joins[0].matching_candidates == 1u);
	CHECK(positive.pm4_reject_tex_joins[0].accepted_intervening == 0u);
	CHECK(positive.pm4_reject_tex_joins[0].rejected_intervening == 0u);
	CHECK(positive.pm4_reject_tex_joins[0].ambiguous == 0u);
	/* Exact formatter boundaries are part of the diagnostic contract: legacy
	 * 8 KiB remains unchanged, production 16 KiB self-reports, and 32 KiB adds
	 * detail without replacing the compact positive control. A true return
	 * proves the aggregate was not truncated at that capacity. */
	static char stats8[8192], stats16[16384], stats32[32768];
	CHECK(AtiRage128ProbeFormatStats(&positive, stats8, sizeof(stats8)));
	CHECK(strstr(stats8, "reject_tex={") == NULL);
	CHECK(strstr(stats8, "reject_tex_detail={") == NULL);
	CHECK(AtiRage128ProbeFormatStats(&positive, stats16, sizeof(stats16)));
	CHECK(strstr(stats16, "reject_tex={") != NULL);
	CHECK(strstr(stats16, "reject_tex_detail={") == NULL);
	CHECK(strstr(stats16, "10>20/k1/b00000100/x00000100-00000180/slots001") != NULL);
	CHECK(strstr(stats16, "10>21/k0/b00000100/x00000100-00000180/slots001") != NULL);
	CHECK(AtiRage128ProbeFormatStats(&positive, stats32, sizeof(stats32)));
	CHECK(strstr(stats32, "reject_tex={") != NULL);
	CHECK(strstr(stats32, "reject_tex_detail={") != NULL);

	/* Negative firing control: a valid candidate with no TEX overlap. */
	static AtiRage128ProbeDevice no_overlap = {};
	AtiRage128ProbeInit(&no_overlap);
	seed_rejected_tex_join_state(&no_overlap, 0x110u);
	seed_rejected_tex_candidate(&no_overlap, 0u, 10u, 0x300u, 0x380u);
	AtiRage128ProbeObserveRejectedTexJoin(&no_overlap, 20u, 1u);
	CHECK(no_overlap.pm4_reject_tex_no_overlap == 1u);
	CHECK(no_overlap.pm4_reject_tex_overlap == 0u);
	CHECK(no_overlap.pm4_reject_tex_fired == 0u);

	/* An accepted overlapping write between producer and consumer invalidates
	 * attribution even when the rejected candidate itself is unique. */
	static AtiRage128ProbeDevice accepted_between = {};
	AtiRage128ProbeInit(&accepted_between);
	seed_rejected_tex_join_state(&accepted_between, 0x110u);
	seed_rejected_tex_candidate(&accepted_between, 0u, 10u, 0x100u, 0x180u);
	accepted_between.pm4_accept_tex_total = 1u;
	accepted_between.pm4_accept_tex_writers[0].seq = 15u;
	accepted_between.pm4_accept_tex_writers[0].extent_begin = 0x108u;
	accepted_between.pm4_accept_tex_writers[0].extent_end = 0x120u;
	AtiRage128ProbeObserveRejectedTexJoin(&accepted_between, 20u, 1u);
	CHECK(accepted_between.pm4_reject_tex_joins[0].accepted_intervening == 1u);
	CHECK(accepted_between.pm4_reject_tex_joins[0].ambiguous == 1u);

	/* A later rejected write need not overlap the sampled mip directly: overlap
	 * with the chosen producer extent is enough to make chronology unsafe. */
	static AtiRage128ProbeDevice rejected_between = {};
	AtiRage128ProbeInit(&rejected_between);
	seed_rejected_tex_join_state(&rejected_between, 0x110u);
	seed_rejected_tex_candidate(&rejected_between, 0u, 10u, 0x100u, 0x200u);
	seed_rejected_tex_candidate(&rejected_between, 1u, 15u, 0x180u, 0x220u);
	AtiRage128ProbeObserveRejectedTexJoin(&rejected_between, 20u, 1u);
	CHECK(rejected_between.pm4_reject_tex_joins[0].candidate_seq == 10u);
	CHECK(rejected_between.pm4_reject_tex_joins[0].matching_candidates == 1u);
	CHECK(rejected_between.pm4_reject_tex_joins[0].rejected_intervening == 1u);
	CHECK(rejected_between.pm4_reject_tex_joins[0].ambiguous == 1u);

	/* Two direct matches select the newest only for reporting; the result stays
	 * ambiguous instead of being promoted to a causal claim. */
	static AtiRage128ProbeDevice ambiguous = {};
	AtiRage128ProbeInit(&ambiguous);
	seed_rejected_tex_join_state(&ambiguous, 0x110u);
	seed_rejected_tex_candidate(&ambiguous, 0u, 10u, 0x100u, 0x180u);
	seed_rejected_tex_candidate(&ambiguous, 1u, 12u, 0x108u, 0x160u);
	AtiRage128ProbeObserveRejectedTexJoin(&ambiguous, 20u, 1u);
	CHECK(ambiguous.pm4_reject_tex_joins[0].candidate_seq == 12u);
	CHECK(ambiguous.pm4_reject_tex_joins[0].matching_candidates == 2u);
	CHECK(ambiguous.pm4_reject_tex_joins[0].ambiguous == 1u);
}

/* #2509: the overrun map must be silent and inert when off, and when armed must
 * classify by the PHYSICAL address the GART resolved (not the GPU offset), keep
 * clean IBs as the denominator, and conserve against the census malformed=. */
static void overrun_launch(AtiRage128ProbeDevice *d, uint32_t indoff,
                           uint32_t indsize)
{
	AtiRage128ProbeWrite(d, d->base + ATI_RAGE128_PM4_FIFO_LO, 4,
	                     pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(d, d->base + ATI_RAGE128_PM4_FIFO_HI, 4,
	                     pci_bus32(indoff));
	AtiRage128ProbeWrite(d, d->base + ATI_RAGE128_PM4_FIFO_LO, 4,
	                     pci_bus32(indsize));
}

static void test_pm4_overrun_map(void)
{
	static MockGuestMemory mem = {};
	mem.base = 0x16000000u;
	/* GART table at base: GPU page 0 -> base+0x1000, GPU page 1 -> base+0x2000. */
	mock_write_le32(&mem, mem.base + 0u, (mem.base + 0x1000u) | 1u);
	mock_write_le32(&mem, mem.base + 4u, (mem.base + 0x2000u) | 1u);
	mock_write_le32(&mem, mem.base + 0x1000u, 0xe0089400u); /* overruns */
	mock_write_le32(&mem, mem.base + 0x2000u, 0x80000000u); /* Type-2 NOP */
	mock_write_le32(&mem, mem.base + 0x2004u, 0x80000000u);

	/* Off (the default): same malformed traffic, nothing mapped, no line. */
	static AtiRage128ProbeDevice off = {};
	AtiRage128ProbeInit(&off);
	AtiRage128ProbeBindPM4Observer(&off, true, mock_read_le32, &mem,
	                              mock_gart_base, &mem);
	overrun_launch(&off, 0u, 4u);
	CHECK(off.pm4_malformed == 1u && off.pm4_malformed_packet == 1u);
	CHECK(!off.pm4_overrun_map_enabled && off.pm4_overrun_ibs == 0u &&
	      off.pm4_overrun_malformed == 0u &&
	      off.pm4_overrun_record_count == 0u);
	char line[4096];
	CHECK(!AtiRage128ProbeFormatPM4OverrunMap(&off, line, sizeof(line)));
	/* An empty window refuses to arm rather than report all-OUTSIDE. */
	AtiRage128ProbeSetPM4OverrunMap(&off, true, 0x2000u, 0x2000u);
	CHECK(!off.pm4_overrun_map_enabled);

	static AtiRage128ProbeDevice on = {};
	AtiRage128ProbeInit(&on);
	AtiRage128ProbeBindPM4Observer(&on, true, mock_read_le32, &mem,
	                              mock_gart_base, &mem);
	AtiRage128ProbeSetPM4OverrunMap(&on, true, mem.base + 0x1000u,
	                                mem.base + 0x2000u);
	overrun_launch(&on, 0u, 4u);      /* packet overrun, header inside */
	overrun_launch(&on, 0x1000u, 2u); /* clean, wholly at base+0x2000 */
	overrun_launch(&on, 0u, 3u);      /* invalid size: no header read */
	CHECK(on.pm4_malformed == 2u && on.pm4_overrun_malformed == 2u);
	CHECK(on.pm4_overrun_ibs == 3u && on.pm4_overrun_clean_ibs == 1u &&
	      on.pm4_overrun_clean_span[ATI_RAGE128_OVERRUN_SPAN_OUTSIDE] == 1u);
	CHECK(AtiRage128ProbeFormatPM4OverrunMap(&on, line, sizeof(line)));
	CHECK(strstr(line, "window=[16001000,16002000) space=guest-physical "
	                   "ibs=3 ib_span={in:2,out:1,unresolved:0} "
	                   "clean={total:1,in:0,out:1,unresolved:0} other_exit=0 "
	                   "malformed=2 census_malformed=2 conserved=1 "
	                   "header={in:1,out:0,unresolved:1} "
	                   "span={in:2,out:0,unresolved:0} records=2/16 "
	                   "[packet/1/o00000000/i16001000/4/c0/"
	                   "h16001000=e0089400/in,"
	                   "invalid_size/3/o00000000/i16001000/3/c0/h-/in]") != NULL);

	/* A window elsewhere moves the same header OUTSIDE; reset keeps the
	 * selector but restarts the counters with the hardware generation. */
	AtiRage128ProbeReset(&on);
	CHECK(on.pm4_overrun_map_enabled && on.pm4_overrun_ibs == 0u);
	AtiRage128ProbeSetPM4OverrunMap(&on, true, 0x01181000u, 0x01184000u);
	overrun_launch(&on, 0u, 4u);
	CHECK(on.pm4_overrun_malformed_header[
	          ATI_RAGE128_OVERRUN_SPAN_OUTSIDE] == 1u &&
	      on.pm4_overrun_malformed_span[
	          ATI_RAGE128_OVERRUN_SPAN_OUTSIDE] == 1u);
}


/* ---- #2660 generalised 2D engine ------------------------------------- */
struct General2DSinks {
	unsigned fills, copies;
	uint32_t fill_offset, fill_pitch, fill_bpp, fill_x, fill_y, fill_w, fill_h, fill_color;
	uint32_t copy_pitch, copy_bpp, copy_sx, copy_sy, copy_dx, copy_dy, copy_w, copy_h;
};
static General2DSinks g2d;
static bool g2d_fill(void *, uint32_t offset, uint32_t pitch, uint32_t bpp,
                     uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color)
{
	g2d.fills++;
	g2d.fill_offset = offset; g2d.fill_pitch = pitch; g2d.fill_bpp = bpp;
	g2d.fill_x = x; g2d.fill_y = y; g2d.fill_w = w; g2d.fill_h = h; g2d.fill_color = color;
	return true;
}
static bool g2d_fill32(void *, uint32_t, uint32_t, uint32_t, uint32_t,
                       uint32_t, uint32_t, uint32_t)
{
	g2d.fills++;
	return true;
}
static bool g2d_copy(void *, uint32_t, uint32_t src_pitch, uint32_t,
                     uint32_t, uint32_t bpp, uint32_t sx, uint32_t sy,
                     uint32_t dx, uint32_t dy, uint32_t w, uint32_t h)
{
	g2d.copies++;
	g2d.copy_pitch = src_pitch; g2d.copy_bpp = bpp;
	g2d.copy_sx = sx; g2d.copy_sy = sy; g2d.copy_dx = dx; g2d.copy_dy = dy;
	g2d.copy_w = w; g2d.copy_h = h;
	return true;
}

/* Launch one indirect buffer of `count` dwords through the PCI GART. */
static void g2d_launch(AtiRage128ProbeDevice *d, MockGuestMemory *m,
                       const uint32_t *words, uint32_t count)
{
	const uint32_t gpu_offset = 0x000ca000u;
	const uint32_t command_phys = m->base + 0x2000u;
	mock_write_le32(m, m->base + (gpu_offset >> 12) * 4u, command_phys | 1u);
	for (uint32_t i = 0; i < count; ++i)
		mock_write_le32(m, command_phys + i * 4u, words[i]);
	/* INDSIZE must be even: pad with one Type-2 filler packet. */
	if (count & 1u)
		mock_write_le32(m, command_phys + count++ * 4u, 0x80000000u);
	AtiRage128ProbeWrite(d, d->base + ATI_RAGE128_PCI_GART_PAGE, 4, pci_bus32(m->base));
	AtiRage128ProbeWrite(d, d->base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(d, d->base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(d, d->base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(count));
}

static void g2d_device(AtiRage128ProbeDevice *d, MockGuestMemory *m, bool general)
{
	memset(m, 0, sizeof(*m));
	m->base = 0x10000000u;
	AtiRage128ProbeInit(d);
	AtiRage128ProbeBindPM4Observer(d, true, mock_read_le32, m, NULL, NULL);
	AtiRage128ProbeBindPM42D(d, true, g2d_fill32, NULL, g2d_copy, NULL, NULL, NULL);
	AtiRage128ProbeBindPM4General(d, general, g2d_fill, NULL, NULL, NULL);
	memset(&g2d, 0, sizeof(g2d));
}

static void test_bitblt_window_move_packet(void)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	/* #2690, v02.28 / 9.2.2 Millions, authentic Finder window move:
	 * capture32 launch 3901. The window's main copy is (7,27) -> (56,58),
	 * 417x244. Applying Type-0 Y_X/HEIGHT_WIDTH aliases instead copies a
	 * 244x417 area down to y=473, overwriting the Control Strip at y=460. */
	const uint32_t stream[] = {
	    0x000105b8u, 0x00008000u, 0x00000050u,
	    0x000005b0u, 0x00000107u,
	    0xc0039200u, 0x72cc36f0u, 0x0007001bu, 0x0038003au, 0x01a100f4u,
	};
	g2d_device(&d, &m, true);
	g2d_launch(&d, &m, stream, sizeof(stream) / sizeof(stream[0]));
	CHECK(d.pm4_gart_failures == 0u && d.pm4_2d_blit_accepted == 1u &&
	      d.pm4_2d_blit_rejected == 0u && g2d.copies == 1u);
	CHECK(g2d.copy_pitch == 640u && g2d.copy_bpp == 4u);
	CHECK(g2d.copy_sx == 7u && g2d.copy_sy == 27u &&
	      g2d.copy_dx == 56u && g2d.copy_dy == 58u);
	CHECK(g2d.copy_w == 417u && g2d.copy_h == 244u &&
	      g2d.copy_dy + g2d.copy_h == 302u);

	/* Synthetic boundary controls, not further claimed guest workloads:
	 * packet normalization must not admit source compare or masked SRCCOPY. */
	const uint32_t compare[] = {
	    0x000105b8u, 0x00008000u, 0x00000050u,
	    0x000005b0u, 0x00000107u, 0x00000570u, 0x00000004u,
	    0xc0039200u, 0x62cc36f0u, 0x0007001bu, 0x0038003au, 0x01a100f4u,
	};
	g2d_device(&d, &m, true);
	g2d_launch(&d, &m, compare, sizeof(compare) / sizeof(compare[0]));
	CHECK(g2d.copies == 0u && d.pm4_2d_blit_rejected == 1u &&
	      d.pm4_2d_reject_ledger[0].reason == ATI_RAGE128_2D_REJECT_GUI);
	const uint32_t masked[] = {
	    0x000105b8u, 0x00008000u, 0x00000050u,
	    0x000005b0u, 0x00000107u, 0x000005b3u, 0x00ffffffu,
	    0xc0039200u, 0x32cc36f0u, 0x0007001bu, 0x0038003au, 0x01a100f4u,
	};
	g2d_device(&d, &m, true);
	g2d_launch(&d, &m, masked, sizeof(masked) / sizeof(masked[0]));
	CHECK(g2d.copies == 0u && d.pm4_2d_blit_rejected == 1u &&
	      d.pm4_2d_reject_ledger[0].reason == ATI_RAGE128_2D_REJECT_GUI);
}

static void test_general_2d_engine(void)
{
	/* Pure field decode against the RRG / QEMU ati_2d.c map. */
	CHECK(ati_r128_gui_bytes_per_pixel(0x72f032d0u) == 1u);
	CHECK(ati_r128_gui_bytes_per_pixel(0x72f033d0u) == 2u);
	CHECK(ati_r128_gui_bytes_per_pixel(0x72f036d0u) == 4u);
	CHECK(ati_r128_gui_bytes_per_pixel(0x72f035d0u) == 0u);   /* 24 bpp: not drawn */
	CHECK(ati_r128_default_pitch_pixels(true, 0x8000u, true, 0x80u) == 1024u);
	CHECK(ati_r128_default_pitch_pixels(true, 0x8000u, true, 0x90u) == 1152u);
	CHECK(ati_r128_default_pitch_pixels(true, 0x9000u, true, 0x80u) == 0u);
	CHECK(ati_r128_default_pitch_pixels(true, 0x8000u, true, 0x01u) == 0u);
	CHECK(ati_r128_default_pitch_pixels(true, 0x8000u, false, 0x80u) == 0u);
	uint32_t l = 0, t = 0;
	CHECK(ati_r128_rect_origin(3u, 10u, 20u, 5u, 6u, &l, &t) && l == 10u && t == 20u);
	CHECK(ati_r128_rect_origin(0u, 10u, 20u, 5u, 6u, &l, &t) && l == 6u && t == 15u);
	CHECK(!ati_r128_rect_origin(0u, 1u, 20u, 5u, 6u, &l, &t));
	uint32_t c = 0;
	CHECK(ati_r128_brush_color(2u, 0x7fff7fffu, &c) && c == 0x7fffu);
	CHECK(ati_r128_brush_color(2u, 0xffffffffu, &c) && c == 0xffffu);   /* measured white */
	CHECK(!ati_r128_brush_color(2u, 0x12345678u, &c));
	CHECK(ati_r128_brush_color(1u, 0x05050505u, &c) && c == 5u);
	CHECK(!ati_r128_brush_color(1u, 0x00000105u, &c));
	CHECK(ati_r128_brush_color(4u, 0xffffffffu, &c) && c == 0x00ffffffu);

	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	/* 1024x768x32: DEFAULT_PITCH 0x80, DP_CNTL left-to-right/top-to-bottom,
	 * then a Type-0 PATCOPY triggered by DST_HEIGHT_WIDTH (the measured
	 * 32f036d0 form), a BITBLT 0x92 (measured 72cc36f0 form) and a PAINT 0x91. */
	const uint32_t stream[] = {
	    0x000105b8u, 0x00008000u, 0x00000080u,   /* DEFAULT_OFFSET, DEFAULT_PITCH */
	    0x000005b0u, 0x00000107u,                 /* DP_CNTL */
	    0x000005b3u, 0xffffffffu,                 /* DP_WRITE_MSK initialized */
	    0x0000051bu, 0x32f036d0u,                 /* DP_GUI_MASTER_CNTL */
	    0x0000051fu, 0x00112233u,                 /* DP_BRUSH_FRGD_CLR */
	    0x0000050eu, 0x000a0014u,                 /* DST_Y_X: y=10 x=20 */
	    0x0000050fu, 0x00050007u,                 /* DST_HEIGHT_WIDTH: h=5 w=7 -> go */
	    0xc0039200u, 0x72cc36f0u, 0x00080100u, 0x00090101u, 0x00330002u,
	    0xc0039100u, 0x72f036d0u, 0x00445566u, 0x02bc0384u, 0x02c00390u,
	};
	const uint32_t n = sizeof(stream) / sizeof(stream[0]);

	/* Control: without the generalised engine nothing at pitch 0x80 draws. */
	g2d_device(&d, &m, false);
	g2d_launch(&d, &m, stream, n);
	CHECK(d.pm4_launches == 1 && d.pm4_gart_failures == 0);
	CHECK(g2d.fills == 0u && g2d.copies == 0u);
	CHECK(d.pm4_2d_paint_rejected == 1u && d.r2d_trigger_accepted == 0u);

	g2d_device(&d, &m, true);
	g2d_launch(&d, &m, stream, n);
	CHECK(d.pm4_gart_failures == 0);
	CHECK(d.r2d_trigger_accepted == 1u && d.r2d_trigger_rejected == 0u);
	CHECK(d.pm4_2d_blit_accepted == 1u && d.pm4_2d_blit_rejected == 0u);
	CHECK(d.pm4_2d_paint_accepted == 1u && d.pm4_2d_paint_rejected == 0u);
	/* Type-0 trigger: generic fill sink, 1024-px stride, 4 bytes, exact rect. */
	CHECK(g2d.fill_pitch == 1024u && g2d.fill_bpp == 4u && g2d.fill_offset == 0x8000u &&
	      g2d.fill_x == 20u && g2d.fill_y == 10u && g2d.fill_w == 7u &&
	      g2d.fill_h == 5u && g2d.fill_color == 0x00112233u);
	/* BITBLT packet tuples differ from Type-0's register aliases: X high,
	 * Y low, then width high/height low. Keep all fields asymmetric. */
	CHECK(g2d.copies == 1u && g2d.copy_pitch == 1024u && g2d.copy_bpp == 4u &&
	      g2d.copy_sx == 8u && g2d.copy_sy == 0x100u && g2d.copy_dx == 9u &&
	      g2d.copy_dy == 0x101u && g2d.copy_w == 0x33u && g2d.copy_h == 2u);
	/* PAINT at 1024 wide went to fill32 (x up to 912 > 800 old bound). */
	CHECK(g2d.fills == 2u);

	/* A right-to-left DP_CNTL moves the origin (QEMU semantics), and an
	 * unauthored DP_CNTL refuses rather than guessing a direction. */
	const uint32_t rtl[] = {
	    0x000105b8u, 0x00008000u, 0x00000080u,
	    0x000005b0u, 0x00000002u,                 /* right-to-left, top-to-bottom */
	    0xc0039200u, 0x72cc36f0u, 0x00100000u, 0x00200000u, 0x00040001u,
	};
	g2d_device(&d, &m, true);
	g2d_launch(&d, &m, rtl, sizeof(rtl) / sizeof(rtl[0]));
	CHECK(g2d.copies == 1u && g2d.copy_sx == 0x0du && g2d.copy_dx == 0x1du);
	const uint32_t no_cntl[] = {
	    0x000105b8u, 0x00008000u, 0x00000080u,
	    0xc0039200u, 0x72cc36f0u, 0x00100000u, 0x00200000u, 0x00040001u,
	};
	g2d_device(&d, &m, true);
	g2d_launch(&d, &m, no_cntl, sizeof(no_cntl) / sizeof(no_cntl[0]));
	CHECK(g2d.copies == 0u && d.pm4_2d_blit_rejected == 1u);
	CHECK(d.pm4_2d_reject_ledger_used == 1u &&
	      d.pm4_2d_reject_ledger[0].opcode == 0x92u &&
	      d.pm4_2d_reject_ledger[0].reason == ATI_RAGE128_2D_REJECT_STATE);

	/* 800x600 Thousands: a 15 bpp PAINT at pitch 0x68 reaches the generic
	 * two-byte sink (the historical fill15 sink is pinned to 640 wide). */
	const uint32_t paint15[] = {
	    0x000105b8u, 0x00008000u, 0x00000068u,
	    0xc0039100u, 0x72f033d0u, 0x7fff7fffu, 0x00000000u, 0x00100010u,
	};
	g2d_device(&d, &m, true);
	g2d_launch(&d, &m, paint15, sizeof(paint15) / sizeof(paint15[0]));
	CHECK(d.pm4_2d_paint_accepted == 1u && g2d.fill_bpp == 2u &&
	      g2d.fill_pitch == 832u && g2d.fill_color == 0x7fffu);

	/* Named limits stay rejects: a pattern brush, and an unsupported ROP. */
	const uint32_t limits[] = {
	    0x000105b8u, 0x00008000u, 0x00000080u,
	    0x000005b0u, 0x00000003u,
	    0x0000051bu, 0x325a36d0u,                 /* ROP 0x5a (PATINVERT) */
	    0x0000050eu, 0x00000000u, 0x0000050fu, 0x00010001u,
	};
	g2d_device(&d, &m, true);
	g2d_launch(&d, &m, limits, sizeof(limits) / sizeof(limits[0]));
	CHECK(g2d.fills == 0u && d.r2d_trigger_rejected == 1u &&
	      d.pm4_2d_reject_ledger[0].opcode == 0x00u &&
	      d.pm4_2d_reject_ledger[0].reason == ATI_RAGE128_2D_REJECT_GUI);
	char buf[4096];
	CHECK(AtiRage128ProbeFormat2DRejects(&d, buf, sizeof(buf)));
	CHECK(strstr(buf, "general=1") != NULL && strstr(buf, "op=00/gui/bpp32/p1024") != NULL);
}

/* ---- #2660 raster ops: mono patterns, ROP3, mono/padded HOSTDATA ------- */
/* A 768-pitch (DEFAULT_PITCH 0x60) 8 bpp screen at VRAM 0x8000, the
 * dogfood 640x480x256 mode, plus room for the same rows at 4 bytes/pixel. */
static const size_t kRasterVramSize = 0x8000u + 768u * 4u * 481u;
static uint8_t raster_vram[kRasterVramSize];
static unsigned raster_vram_calls;
static bool raster_vram_fn(void *, uint8_t **base, size_t *size)
{
	raster_vram_calls++;
	*base = raster_vram;
	*size = sizeof(raster_vram);
	return true;
}
static struct {
	unsigned calls;
	uint32_t width, height, word_count, last_word, clip_right;
	uint8_t bpp;
} copy_hd;
static bool copy_hd_fn(void *, uint32_t, uint32_t, uint32_t, uint32_t,
                       uint32_t width, uint32_t height, uint32_t, uint32_t,
                       uint32_t clip_right, uint32_t, uint8_t bpp,
                       const uint32_t *words, uint32_t word_count, uint8_t,
                       AtiRage128DefaultHostdataResult *result)
{
	copy_hd.calls++;
	copy_hd.width = width; copy_hd.height = height; copy_hd.bpp = bpp;
	copy_hd.word_count = word_count; copy_hd.last_word = words[word_count - 1u];
	copy_hd.clip_right = clip_right;
	*result = AtiRage128DefaultHostdataResult();
	return true;
}

static uint8_t px8(uint32_t x, uint32_t y)
{
	return raster_vram[0x8000u + y * 768u + x];
}

/* Device bound like the product: generalised engine, raster sink, the
 * measured copy sink for colour HOSTDATA, and the 640x480x8 state the Ps
 * driver authors by Type-0 (DEFAULT_OFFSET/PITCH, DP_DATATYPE 0, default
 * scissor 0x01e00300 as in the dogfood type0_2d receipt). */
static void raster_device(AtiRage128ProbeDevice *d, MockGuestMemory *m,
                          bool bind_raster)
{
	g2d_device(d, m, true);
	AtiRage128ProbeBindPM4Raster(d, bind_raster ? raster_vram_fn : NULL, NULL);
	AtiRage128ProbeBindDefaultHostdata(d, true, copy_hd_fn, NULL);
	memset(raster_vram, 0x11, sizeof(raster_vram));
	memset(&copy_hd, 0, sizeof(copy_hd));
	raster_vram_calls = 0;
}

static void raster_launch(AtiRage128ProbeDevice *d, MockGuestMemory *m,
                          uint32_t pitch_units, uint32_t dp_datatype,
                          const uint32_t *packet, uint32_t packet_words)
{
	uint32_t stream[160];
	uint32_t n = 0;
	stream[n++] = 0x000105b8u; stream[n++] = 0x00008000u; stream[n++] = pitch_units;
	stream[n++] = 0x000005b1u; stream[n++] = dp_datatype;     /* DP_DATATYPE */
	stream[n++] = 0x000005bau; stream[n++] = 0x01e00300u;     /* DEFAULT_SC_BOTTOM_RIGHT */
	for (uint32_t i = 0; i < packet_words && n < 160u; ++i)
		stream[n++] = packet[i];
	g2d_launch(d, m, stream, n);
}

/* RRG 3-172: GUI bit 3 clear selects inclusive DEFAULT_SC_BOTTOM_RIGHT.
 * These synthetic packets exercise admitted forms; no live producer is claimed.
 * The expected image is an independently specified intersection, including
 * every byte outside it and row padding, rather than a decoder round-trip. */
static bool audit_fill(void *, uint32_t offset, uint32_t pitch, uint32_t bpp,
                       uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t color)
{
	AtiR128Brush brush = {};
	brush.kind = ATI_R128_BRUSH_KIND_SOLID;
	brush.fg = color;
	return ati_r128_raster_paint(raster_vram, sizeof(raster_vram), offset,
	                            pitch, bpp, x, y, w, h, &brush, 0xf0u);
}
static bool audit_fill32(void *p, uint32_t o, uint32_t stride, uint32_t x,
                         uint32_t y, uint32_t w, uint32_t h, uint32_t c)
{
	return audit_fill(p, o, stride, 4u, x, y, w, h, c);
}
static bool audit_copy(void *, uint32_t so, uint32_t sp, uint32_t dest,
                       uint32_t dp, uint32_t bpp, uint32_t sx, uint32_t sy,
                       uint32_t dx, uint32_t dy, uint32_t w, uint32_t h)
{
	// The fixture uses disjoint source/destination rectangles, no overlap oracle.
	if (!ati_r128_raster_extent_ok(sizeof(raster_vram), so, sp, bpp, sx, sy, w, h) ||
	    !ati_r128_raster_extent_ok(sizeof(raster_vram), dest, dp, bpp, dx, dy, w, h))
		return false;
	for (uint32_t row = 0; row < h; ++row)
		memcpy(raster_vram + dest + ((dy + row) * dp + dx) * bpp,
		       raster_vram + so + ((sy + row) * sp + sx) * bpp, w * bpp);
	return true;
}
static void test_default_scissor_contract(void)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	for (unsigned lane = 0; lane < 5u; ++lane) {
		raster_device(&d, &m, true);
		d.mono_invert32 = lane == 2u ? NULL : mock_mono_invert32;
		d.fill_any = audit_fill;
		d.fill32 = audit_fill32;
		d.copy32 = audit_copy;
		if (lane == 3u)
			for (uint32_t y = 40u; y < 47u; ++y)
				for (uint32_t x = 30u; x < 39u; ++x)
					ati_r128_store_pixel(raster_vram + 0x8000u + (y * 640u + x) * 4u,
					                     4u, ((y - 40u) * 9u + x - 30u + 1u) * 0x010101u);
		/* Screen stride 640; clip inclusive right=53,bottom=62. Rectangle
		 * (50,60),9x7 must leave just 4x3 visible. Type0 uses reverse
		 * origins (58,66), so direction normalization must precede clipping. */
		const uint32_t setup[] = {
		    0x000105b8u, 0x8000u, 0x50u,
		    0x000005bau, 0x003e0035u,
		    0x000005b0u, 0u,
		    0x0000051bu, 0x72f036d0u,
		    0x0000051fu, 0x00123456u};
		g2d_launch(&d, &m, setup, sizeof(setup) / sizeof(setup[0]));
		CHECK(d.pm4_default_sc_valid && d.pm4_default_sc_bottom_right == 0x003e0035u);
		const uint32_t type0[] = {0x0000050eu, 0x0042003au,
		                          0x0000050fu, 0x00070009u};
		const uint32_t paint[] = {0xc0039100u, 0x72f036d0u, 0x00123456u,
		                          0x003c0032u, 0x0043003bu};
		const uint32_t copy[] = {0x0000051bu, 0x72cc36f0u,
		    0x0000050du, 0x002e0026u, // Reverse source(38,46) -> top-left(30,40).
		    0x0000050eu, 0x0042003au, 0x0000050fu, 0x00070009u};
		if (lane == 4u) {
			const uint32_t dst[] = {0x0000050eu, 0x0042003au};
			g2d_launch(&d, &m, dst, 2u);
			/* Start at DST_HEIGHT_WIDTH and finish at DEFAULT_SC. The draw
			 * must see the OLD clip, not the later full-screen clip. Defaults
			 * between them are deliberately different too (832-pixel pitch). */
			uint32_t ordered[173] = {};
			ordered[0] = 0x00ab050fu;
			ordered[1] = 0x00070009u;
			ordered[1u + (0x16e0u - 0x143cu) / 4u] = 0x8000u;
			ordered[1u + (0x16e4u - 0x143cu) / 4u] = 0x68u;
			ordered[172] = 0x01df027fu;
			g2d_launch(&d, &m, ordered, 173u);
			CHECK(d.pm4_default_pitch == 0x68u &&
			      d.pm4_default_sc_bottom_right == 0x01df027fu);
		} else {
			g2d_launch(&d, &m, lane == 3u ? copy : lane != 1u ? type0 : paint,
			            lane == 3u ? 8u : lane != 1u ? 4u : 5u);
		}
		CHECK(lane != 1u ? d.r2d_trigger_accepted == 1u : d.pm4_2d_paint_accepted == 1u);
		bool matches = true;
		for (size_t i = 0; i < sizeof(raster_vram); ++i) {
			const size_t relative = i >= 0x8000u ? i - 0x8000u : 0u;
			const size_t x = (relative / 4u) % 640u, y = relative / (640u * 4u);
			const bool inside = i >= 0x8000u && x >= 50u && x < 54u && y >= 60u && y < 63u;
			const uint8_t color[4] = {0u, 0x12u, 0x34u, 0x56u};
			uint8_t want = inside ? color[relative % 4u] : 0x11u;
			if (lane == 3u) {
				const bool source = i >= 0x8000u && x >= 30u && x < 39u && y >= 40u && y < 47u;
				if (inside || source) {
					const size_t n = inside ? (y - 60u) * 9u + x - 50u + 1u
					                        : (y - 40u) * 9u + x - 30u + 1u;
					want = relative % 4u == 0u ? 0u : (uint8_t)n;
				}
			}
			if (matches && raster_vram[i] != want)
				fprintf(stderr, "AUDIT first mismatch lane%u byte%zu x%zu y%zu actual%02x want%02x clip%08x valid%d\n", lane, i, x, y, raster_vram[i], want, d.pm4_default_sc_bottom_right, d.pm4_default_sc_valid);
			matches &= raster_vram[i] == want;
		}
		fprintf(stderr, "AUDIT default-scissor lane=%s pixels=%s\n",
		        lane == 1u ? "paint91" : lane == 3u ? "type0-copy-reverse" :
		        lane == 0u ? "type0-reverse" : lane == 4u ? "type0-ordered" : "type0-no-mono", matches ? "MATCH" : "MISMATCH");
		CHECK(matches);
		if (lane == 4u) {
			const uint32_t clip[] = {0x000005bau, 0x003e0035u};
			g2d_launch(&d, &m, clip, 2u);
		}
		static uint8_t before[kRasterVramSize];
		memcpy(before, raster_vram, sizeof(before));
		const uint32_t outside[] = {0xc0039100u, 0x72f036d0u, 0x00123456u,
		                            0x00460050u, 0x00490057u}; // (80,70),7x3.
		g2d_launch(&d, &m, outside, 5u);
		CHECK(memcmp(before, raster_vram, sizeof(before)) == 0);
	}
}

/* Captured Ps four-pass selection sequence (#2679). Use distinct white,
 * black and nonmatching pixels; checking only a solid rectangle would miss
 * the erased-text failure. The high byte is engine state, not display alpha. */
static void test_selection_compare(void)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	raster_device(&d, &m, true);
	auto pixel = [](unsigned x) { return raster_vram + 0x8000u + (276u * 768u + x) * 4u; };
	ati_r128_store_pixel(pixel(162), 4u, 0xffffffffu);
	ati_r128_store_pixel(pixel(163), 4u, 0x00000000u);
	ati_r128_store_pixel(pixel(164), 4u, 0x00123456u);
	ati_r128_store_pixel(pixel(161), 4u, 0xaabbccddu); // outside the selected rectangle
	auto pass = [&](uint32_t gui, uint32_t control, uint32_t reference,
	                bool set_cmp_mask, uint32_t cmp_mask, uint32_t color,
	                bool set_write_mask, uint32_t write_mask) {
		uint32_t stream[48]; unsigned n = 0;
		auto reg = [&](uint32_t r, uint32_t v) { stream[n++] = r / 4u; stream[n++] = v; };
		reg(0x16e0u, 0x8000u); reg(0x16e4u, 0x60u); reg(0x16c0u, 0x107u);
		reg(0x146cu, gui); reg(0x15c0u, control);
		reg(0x15c4u, reference); reg(0x15c8u, reference);
		if (set_cmp_mask) reg(0x15ccu, cmp_mask);
		reg(0x147cu, color);
		if (set_write_mask) reg(0x16ccu, write_mask);
		reg(0x1438u, 0x011400a2u); reg(0x143cu, 0x001000c4u);
		g2d_launch(&d, &m, stream, n);
	};
	pass(0x72f036d0u, 0x500u, 0u, true, 0xff000000u, 0u, true, 0xff000000u);
	CHECK(ati_r128_load_pixel(pixel(162), 4u) == 0x00ffffffu);
	CHECK(ati_r128_load_pixel(pixel(163), 4u) == 0u);
	pass(0x72f036d0u, 0x400u, 0x00ffffffu, true, 0x00ffffffu,
	     0x80000000u, false, 0u);
	CHECK(ati_r128_load_pixel(pixel(162), 4u) == 0x80000000u);
	CHECK(ati_r128_load_pixel(pixel(163), 4u) == 0u);
	pass(0x72f036d0u, 0x400u, 0u, false, 0u, 0x00ffffffu, true, 0x00ffffffu);
	CHECK(ati_r128_load_pixel(pixel(162), 4u) == 0x80000000u);
	CHECK(ati_r128_load_pixel(pixel(163), 4u) == 0x00ffffffu);
	pass(0x32f036d0u, 0x400u, 0x80000000u, false, 0u, 0u, false, 0u);
	CHECK(ati_r128_load_pixel(pixel(162), 4u) == 0x80000000u);
	CHECK(ati_r128_load_pixel(pixel(163), 4u) == 0x00ffffffu);
	CHECK(ati_r128_load_pixel(pixel(164), 4u) == 0x00123456u);
	CHECK(ati_r128_load_pixel(pixel(161), 4u) == 0xaabbccddu);
	CHECK(d.r2d_trigger_accepted == 4u && d.r2d_trigger_rejected == 0u);
	// The next Type-3 SETTINGS write resets both masks, even though the
	// preceding Type-0 final pass deliberately retained a partial write mask.
	const uint32_t paint[] = {0xc0039100u, 0x72f036d0u, 0x112233u, 0x00010001u, 0x00020002u};
	raster_launch(&d, &m, 0x60u, 0u, paint, 5u);
	CHECK(d.r2d_cmp_control == 0u && d.r2d_cmp_mask == 0xffffffffu &&
	      d.r2d_write_mask == 0xffffffffu);
	// Disabled functions retain a source selector after a GUI reset; that
	// selector alone must not reject an otherwise ordinary destination fill.
	pass(0x72f036d0u, 0x01000000u, 0u, false, 0u, 0x112233u, false, 0u);
	CHECK(ati_r128_load_pixel(pixel(162), 4u) == 0x00112233u);
	pass(0x72f036d0u, 0x100u, 0u, false, 0u, 0xffffffu, false, 0u);
	CHECK(ati_r128_load_pixel(pixel(162), 4u) == 0x00112233u); // never draw
	// A zero comparison mask makes all pixels equal. A zero write mask
	// preserves every bit, rather than being mistaken for an absent mask.
	pass(0x32f036d0u, 0x400u, 0xdeadbeefu, true, 0u, 0xffffffu, true, 0u);
	CHECK(ati_r128_load_pixel(pixel(162), 4u) == 0x00112233u);
	pass(0x32f036d0u, 0x400u, 0xdeadbeefu, true, 0u, 0xffffffu, true, 0xffu);
	CHECK(ati_r128_load_pixel(pixel(162), 4u) == 0x001122ffu);
	// A compare mode we cannot evaluate must not fall through to plain fill.
	const uint32_t before = ati_r128_load_pixel(pixel(162), 4u);
	pass(0x72f036d0u, 0x01000004u, 0u, false, 0u, 0xffffffu, false, 0u);
	CHECK(d.r2d_trigger_rejected == 1u && ati_r128_load_pixel(pixel(162), 4u) == before);
	AtiRage128ProbeReset(&d);
	CHECK(d.r2d_cmp_control == 0u && d.r2d_cmp_mask == 0u && d.r2d_write_mask == 0u);
}

static void test_general_2d_raster(void)
{
	/* Pure helpers. ROP3 against its definition: PATCOPY = P, SRCCOPY = S,
	 * Dn = ~D, and the read predicates that gate PAINT/HOSTDATA. */
	CHECK(ati_r128_rop3(0xf0u, 0x5au, 0x33u, 0x0fu) == 0x5au);
	CHECK(ati_r128_rop3(0xccu, 0x5au, 0x33u, 0x0fu) == 0x33u);
	CHECK((ati_r128_rop3(0x55u, 0x5au, 0x33u, 0x0fu) & 0xffu) == 0xf0u);
	CHECK((ati_r128_rop3(0x66u, 0u, 0x33u, 0x0fu) & 0xffu) == 0x3cu);   /* S xor D */
	CHECK(ati_r128_rop_uses_pattern(0xf0u) && !ati_r128_rop_uses_source(0xf0u));
	CHECK(ati_r128_rop_uses_source(0xccu) && !ati_r128_rop_uses_pattern(0xccu));
	CHECK(!ati_r128_rop_uses_pattern(0x55u) && !ati_r128_rop_uses_source(0x55u));
	/* Continuous stream vs the driver's row-padded NUMBER (measured). */
	CHECK(ati_r128_hostdata_words(ATI_R128_SRC_MONO_FG_LA, 1u, 16u, 6u) == 3u);
	CHECK(ati_r128_hostdata_row_padded_words(ATI_R128_SRC_MONO_FG_LA, 1u, 16u, 6u) == 6u);
	CHECK(ati_r128_hostdata_row_padded_words(ATI_R128_SRC_MONO_FG_LA, 1u, 16u, 11u) == 11u);
	CHECK(ati_r128_hostdata_words(ATI_R128_SRC_COLOR, 1u, 18u, 13u) == 59u);
	CHECK(ati_r128_hostdata_row_padded_words(ATI_R128_SRC_COLOR, 1u, 18u, 13u) == 65u);
	CHECK(ati_r128_hostdata_words(2u, 1u, 18u, 13u) == 0u);

	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;

	/* 1. Dogfood raw PAINT, 8x8 mono fg/leave-alone 55aa dither, PATCOPY,
	 * index 0xfa, BRUSH_Y_X 0x0707, one rect (166,109)-(595,110). Pattern
	 * row (109+7)&7 = 4 is byte 0 of DATA1 = 0xaa; column (x+7)&7, MSB
	 * first, so odd x paint 0xfa and even x are left alone. */
	const uint32_t paint_mono[] = {
	    0xc0069100u, 0xf2f00210u, 0xfafafafau, 0x55aa55aau, 0x55aa55aau,
	    0x00000707u, 0x006d00a6u, 0x006e0253u};
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x60u, 0u, paint_mono, 8u);
	CHECK(d.pm4_gart_failures == 0u);
	CHECK(d.pm4_2d_paint_accepted == 1u && d.pm4_2d_paint_rejected == 0u &&
	      d.pm4_2d_raster_paint_accepted == 1u && d.pm4_2d_reject_ledger_used == 0u);
	bool ok = true;
	for (uint32_t x = 160u; x < 600u; ++x) {
		const uint8_t want = (x >= 166u && x < 595u && (x & 1u)) ? 0xfau : 0x11u;
		ok = ok && px8(x, 109u) == want && px8(x, 108u) == 0x11u &&
		     px8(x, 110u) == 0x11u;
	}
	CHECK(ok);

	/* 2. Dogfood raw PAINT, solid brush ROP Dn (the text caret): rect
	 * (460,279)-(461,291) inverts the index byte, nothing else changes. */
	const uint32_t paint_dn[] = {
	    0xc0039100u, 0x725532d0u, 0xffffffffu, 0x011701ccu, 0x012301cdu};
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x60u, 0u, paint_dn, 5u);
	CHECK(d.pm4_2d_paint_accepted == 1u && d.pm4_2d_reject_ledger_used == 0u);
	CHECK(px8(460u, 279u) == 0xeeu && px8(460u, 290u) == 0xeeu &&
	      px8(460u, 291u) == 0x11u && px8(461u, 279u) == 0x11u &&
	      px8(459u, 285u) == 0x11u && px8(460u, 278u) == 0x11u);

	/* 3. Dogfood raw HOSTDATA, mono foreground + leave-alone, 16x6 at
	 * (220,457), clip x 220..230, NUMBER 6 (row-padded) of which the
	 * continuous stream consumes 3. The Control Strip triangle: row r spans
	 * x = 220+r .. 230-r in FRGD index 0xff. The three unseen trailing
	 * dwords are poisoned to prove they are never consumed. */
	const uint32_t hd_mono[] = {
	    0xc00d9400u, 0x73cc12f8u, 0x000000dcu, 0x01df00e6u, 0xffffffffu,
	    0xf6f6f6f6u, 0x01c900dcu, 0x00060010u, 0x00000006u,
	    0xc07fe0ffu, 0x001f803fu, 0x0004000eu,
	    0xffffffffu, 0xffffffffu, 0xffffffffu};
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x60u, 0u, hd_mono, 15u);
	CHECK(d.pm4_gart_failures == 0u && d.pm4_2d_reject_ledger_used == 0u);
	CHECK(d.pm4_2d_raster_hostdata_accepted == 1u && copy_hd.calls == 0u);
	ok = true;
	for (uint32_t r = 0; r < 8u; ++r)
		for (uint32_t x = 216u; x < 240u; ++x) {
			const bool on = r < 6u && x >= 220u + r && x <= 230u - r;
			ok = ok && px8(x, 457u + r) == (on ? 0xffu : 0x11u);
		}
	CHECK(ok);

	/* 4. Dogfood raw HOSTDATA, mono fg/LA 16x11 (a right-pointing menu
	 * triangle: rows 1,2,3,4,5,6,5,... pixels), NUMBER 11, clip x 204..209. */
	const uint32_t hd_mono11[] = {
	    0xc0129400u, 0x73cc12f8u, 0x000000ccu, 0x01df00d1u, 0xffffffffu,
	    0xf6f6f6f6u, 0x006c00ccu, 0x000b0010u, 0x0000000bu,
	    0x00c00080u, 0x00f000e0u, 0x00fc00f8u, 0x00f000f8u, 0x00c000e0u,
	    0x00000080u, 0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu,
	    0xffffffffu};
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x60u, 0u, hd_mono11, 20u);
	CHECK(d.pm4_2d_raster_hostdata_accepted == 1u && d.pm4_2d_reject_ledger_used == 0u);
	const uint32_t widths[11] = {1u, 2u, 3u, 4u, 5u, 6u, 5u, 4u, 3u, 2u, 1u};
	ok = true;
	for (uint32_t r = 0; r < 11u; ++r)
		for (uint32_t x = 200u; x < 216u; ++x)
			ok = ok && px8(x, 108u + r) ==
			     ((x >= 204u && x < 204u + widths[r]) ? 0xffu : 0x11u);
	CHECK(ok);

	/* 5. Dogfood raw HOSTDATA, colour 8 bpp 18x13, NUMBER 65 = 13 rows of 5
	 * dwords (row-padded). The measured copy sink receives exactly the 59
	 * dwords the continuous stream consumes, never the padded surplus. */
	uint32_t hd_color[74] = {
	    0xc0489400u, 0x73cc32f8u, 0x00000155u, 0x01df0165u, 0x003401e5u,
	    0x80000000u, 0x01a60155u, 0x000d0012u, 0x00000041u};
	for (uint32_t i = 0; i < 65u; ++i)
		hd_color[9u + i] = i < 59u ? 0x01010101u * (i & 0x3fu) : 0xdeadbeefu;
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x60u, 0u, hd_color, 74u);
	CHECK(d.pm4_2d_reject_ledger_used == 0u && copy_hd.calls == 1u);
	CHECK(copy_hd.word_count == 59u && copy_hd.last_word == 0x3a3a3a3au &&
	      copy_hd.width == 18u && copy_hd.height == 13u && copy_hd.bpp == 1u &&
	      copy_hd.clip_right == 0x166u);
	/* The colour stream itself (pure helper, used for non-SRCCOPY ROPs):
	 * pixel i is byte i of the stream, low byte of each dword first, and
	 * rows are NOT dword aligned. */
	memset(raster_vram, 0, sizeof(raster_vram));
	uint32_t stream_words[8];
	for (uint32_t i = 0; i < 8u; ++i)
		stream_words[i] = (4u * i) | ((4u * i + 1u) << 8) | ((4u * i + 2u) << 16) |
		    ((4u * i + 3u) << 24);
	AtiR128HostSource color = {};
	color.type = ATI_R128_SRC_COLOR;
	CHECK(ati_r128_raster_hostdata(raster_vram, sizeof(raster_vram), 0u, 768u, 1u,
	                               10u, 0u, 5u, 6u, 0u, 0u, 768u, 480u,
	                               stream_words, 8u, &color, 0xccu));
	CHECK(raster_vram[10] == 0u && raster_vram[14] == 4u &&
	      raster_vram[768u + 10u] == 5u && raster_vram[5u * 768u + 14u] == 29u);
	CHECK(!ati_r128_raster_hostdata(raster_vram, sizeof(raster_vram), 0u, 768u, 1u,
	                                10u, 0u, 5u, 7u, 0u, 0u, 768u, 480u,
	                                stream_words, 8u, &color, 0xccu));  /* short */

	/* 6. Not 8-bpp-only: the same ops at 16 and 32 bpp (datatype 4 / 6),
	 * stored big-endian as the native PixMap scans out. */
	raster_device(&d, &m, true);
	const uint32_t paint_mono32[] = {
	    0xc0069100u, 0xf2f00610u, 0x00123456u, 0x55aa55aau, 0x55aa55aau,
	    0x00000000u, 0x00010000u, 0x00020008u};
	raster_launch(&d, &m, 0x60u, 0u, paint_mono32, 8u);
	CHECK(d.pm4_2d_raster_paint_accepted == 1u);
	/* row 1 -> byte 1 of DATA0 = 0x55: MSB-first columns 1,3,5,7 set. */
	const uint8_t *row1 = raster_vram + 0x8000u + 768u * 4u;
	CHECK(row1[0] == 0x11u && row1[4] == 0x00u && row1[5] == 0x12u &&
	      row1[6] == 0x34u && row1[7] == 0x56u && row1[8] == 0x11u &&
	      raster_vram[0x8000u + 4u] == 0x11u);
	raster_device(&d, &m, true);
	const uint32_t paint_dn16[] = {
	    0xc0039100u, 0x725534d0u, 0xffffffffu, 0x00000000u, 0x00010002u};
	raster_launch(&d, &m, 0x60u, 0u, paint_dn16, 5u);
	CHECK(d.pm4_2d_raster_paint_accepted == 1u &&
	      raster_vram[0x8000u] == 0xeeu && raster_vram[0x8003u] == 0xeeu &&
	      raster_vram[0x8004u] == 0x11u);
	raster_device(&d, &m, true);
	uint32_t hd_mono32[15];
	memcpy(hd_mono32, hd_mono, sizeof(hd_mono32));
	hd_mono32[1] = 0x73cc16f8u;          /* same packet, 32 bpp destination */
	hd_mono32[4] = 0x00ff0000u;          /* FRGD red */
	hd_mono32[2] = 0x000000dcu;
	raster_launch(&d, &m, 0x60u, 0u, hd_mono32, 15u);
	CHECK(d.pm4_2d_raster_hostdata_accepted == 1u);
	const uint8_t *tip = raster_vram + 0x8000u + 457u * 768u * 4u + 220u * 4u;
	CHECK(tip[0] == 0u && tip[1] == 0xffu && tip[2] == 0u && tip[3] == 0u);
	/* Measured at 640x480x32: the driver authors HOST_BIG_ENDIAN_EN with
	 * byte-identical mono words, which draw the same (unswapped) triangle.
	 * Any other DP_DATATYPE is a named "state" refusal, VRAM untouched. */
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x60u, ATI_RAGE128_HOST_BIG_ENDIAN_EN, hd_mono32, 15u);
	CHECK(d.pm4_2d_raster_hostdata_accepted == 1u && tip[1] == 0xffu &&
	      tip[4 + 1] == 0xffu && tip[11u * 4u + 1u] == 0x11u);
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x60u, 0x00000001u, hd_mono32, 15u);
	CHECK(d.pm4_2d_raster_hostdata_accepted == 0u &&
	      d.pm4_2d_reject_ledger_used == 1u &&
	      d.pm4_2d_reject_ledger[0].reason == ATI_RAGE128_2D_REJECT_STATE &&
	      tip[1] == 0x11u);

	/* 7. Named limits: a short brush-0 packet rejects layout, an unsupported
	 * brush kind (type 2), and a brush offset outside 0..7 stay "gui" rejects;
	 * nothing is drawn. */
	raster_device(&d, &m, true);
	uint32_t fgbg[8];
	memcpy(fgbg, paint_mono, sizeof(fgbg));
	fgbg[1] = 0xf2f00200u;
	raster_launch(&d, &m, 0x60u, 0u, fgbg, 8u);
	CHECK(d.pm4_2d_paint_accepted == 0u && d.pm4_2d_reject_ledger_used == 1u &&
	      d.pm4_2d_reject_ledger[0].reason == ATI_RAGE128_2D_REJECT_LAYOUT &&
	      px8(167u, 109u) == 0x11u);
	raster_device(&d, &m, true);
	fgbg[1] = 0xf2f00220u;
	raster_launch(&d, &m, 0x60u, 0u, fgbg, 8u);
	CHECK(d.pm4_2d_paint_accepted == 0u && d.pm4_2d_reject_ledger_used == 1u &&
	      d.pm4_2d_reject_ledger[0].reason == ATI_RAGE128_2D_REJECT_GUI &&
	      px8(167u, 109u) == 0x11u);
	raster_device(&d, &m, true);
	uint32_t bad_yx[8];
	memcpy(bad_yx, paint_mono, sizeof(bad_yx));
	bad_yx[5] = 0x00000808u;
	raster_launch(&d, &m, 0x60u, 0u, bad_yx, 8u);
	CHECK(d.pm4_2d_paint_accepted == 0u &&
	      d.pm4_2d_reject_ledger[0].reason == ATI_RAGE128_2D_REJECT_GUI);

	/* 8. Controls: without the raster sink the dogfood packets keep their
	 * old named rejects (layout/gui), so the widening is the sink's alone. */
	raster_device(&d, &m, false);
	raster_launch(&d, &m, 0x60u, 0u, paint_mono, 8u);
	raster_launch(&d, &m, 0x60u, 0u, paint_dn, 5u);
	raster_launch(&d, &m, 0x60u, 0u, hd_mono, 15u);
	CHECK(d.pm4_2d_paint_accepted == 0u && raster_vram_calls == 0u &&
	      d.pm4_2d_reject_ledger_used == 3u &&
	      d.pm4_2d_reject_ledger[0].reason == ATI_RAGE128_2D_REJECT_LAYOUT &&
	      d.pm4_2d_reject_ledger[1].reason == ATI_RAGE128_2D_REJECT_GUI &&
	      d.pm4_2d_reject_ledger[2].reason == ATI_RAGE128_2D_REJECT_LAYOUT);
	char buf[4096];
	CHECK(AtiRage128ProbeFormat2DRejects(&d, buf, sizeof(buf)));
	CHECK(strstr(buf, "raster={paint:0,hostdata:0}") != NULL);

	/* 9. 2D PAINT_MULTI (0x9a), traced at 640x480x32 (pitch 0x50): three
	 * solid black runs x=142 w=3/2/1 at y=469..471 (a Control Strip
	 * triangle), (X<<16|Y, W<<16|H). These were dropped with no reject. */
	const uint32_t multi32[] = {
	    0xc0039a00u, 0x72f036d0u, 0x00000000u, 0x008e01d5u, 0x00030001u,
	    0xc0039a00u, 0x72f036d0u, 0x00000000u, 0x008e01d6u, 0x00020001u,
	    0xc0039a00u, 0x72f036d0u, 0x00000000u, 0x008e01d7u, 0x00010001u};
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x50u, ATI_RAGE128_HOST_BIG_ENDIAN_EN, multi32, 15u);
	CHECK(d.pm4_gart_failures == 0u && d.pm4_2d_paint_multi_accepted == 3u &&
	      d.pm4_2d_reject_ledger_used == 0u);
	ok = true;
	for (uint32_t y = 468u; y < 473u; ++y)
		for (uint32_t x = 140u; x < 147u; ++x) {
			const uint32_t w = y == 469u ? 3u : y == 470u ? 2u : y == 471u ? 1u : 0u;
			const uint8_t *p = raster_vram + 0x8000u + (y * 640u + x) * 4u;
			const bool on = x >= 142u && x < 142u + w;
			ok = ok && p[1] == (on ? 0x00u : 0x11u) && p[0] == (on ? 0x00u : 0x11u);
		}
	CHECK(ok);
	/* A 1-px-wide glyph stroke ('i' stem) in white at 16 and 8 bpp, two
	 * rects in one packet. */
	const uint32_t stroke16[] = {
	    0xc0059a00u, 0x72f034d0u, 0x7fff7fffu, 0x00200010u, 0x00010006u,
	    0x0020000du, 0x00010001u};
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x50u, ATI_RAGE128_HOST_BIG_ENDIAN_EN, stroke16, 7u);
	CHECK(d.pm4_2d_paint_multi_accepted == 1u);
	const uint8_t *stem = raster_vram + 0x8000u + (16u * 640u + 32u) * 2u;
	CHECK(stem[0] == 0x7fu && stem[1] == 0xffu &&
	      stem[5u * 1280u] == 0x7fu && stem[6u * 1280u] == 0x11u &&
	      stem[2] == 0x11u && stem[-2] == 0x11u &&
	      raster_vram[0x8000u + (13u * 640u + 32u) * 2u] == 0x7fu &&
	      raster_vram[0x8000u + (14u * 640u + 32u) * 2u] == 0x11u);
	const uint32_t stroke8[] = {
	    0xc0039a00u, 0x72f032d0u, 0x00000000u, 0x00200010u, 0x00010006u};
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x60u, 0u, stroke8, 5u);
	CHECK(d.pm4_2d_paint_multi_accepted == 1u && px8(32u, 16u) == 0u &&
	      px8(32u, 21u) == 0u && px8(32u, 22u) == 0x11u && px8(33u, 16u) == 0x11u);
	/* Every refused 2D PAINT_MULTI is now a named op=9a reject. */
	const uint32_t multi_pattern[] = {
	    0xc0039a00u, 0x72f03610u, 0x00000000u, 0x00200010u, 0x00010006u};
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x50u, 0u, multi_pattern, 5u);
	CHECK(d.pm4_2d_paint_multi_rejected == 1u &&
	      d.pm4_2d_reject_ledger[0].opcode == 0x9au &&
	      d.pm4_2d_reject_ledger[0].reason == ATI_RAGE128_2D_REJECT_GUI);

	/* 10. A 1-px-wide mono glyph through HOST_DATA at 32 bpp: an 'i' that is
	 * 1 pixel wide and 9 tall (dot, gap, stem) consumes 9 bits, so rows do
	 * not start on byte or dword boundaries. Bit order MSB first. */
	const uint32_t glyph_i[] = {
	    0xc0089400u, 0x73cc16f8u, 0x00000000u, 0x01df027fu, 0x00ffffffu,
	    0x00000000u, 0x00500064u, 0x00090001u, 0x00000001u,
	    0x000080bfu /* bits 1,0,1,1,1,1,1,1, then 1: low byte 0xbf first */};
	raster_device(&d, &m, true);
	raster_launch(&d, &m, 0x50u, 0u, glyph_i, 10u);
	CHECK(d.pm4_2d_raster_hostdata_accepted == 1u && d.pm4_2d_reject_ledger_used == 0u);
	ok = true;
	for (uint32_t r = 0; r < 10u; ++r) {
		const uint8_t *p = raster_vram + 0x8000u + ((80u + r) * 640u + 100u) * 4u;
		const bool on = r < 9u && r != 1u;
		ok = ok && p[1] == (on ? 0xffu : 0x11u) && p[4 + 1] == 0x11u &&
		     p[-4 + 1] == 0x11u;
	}
	CHECK(ok);
}

 /* #2693: RRG DEFAULT_TILE and SDK F.7 TILE cannot be discarded at a
 * linear sink boundary. Synthetic negative neighbors of admitted forms;
 * no live tiled-default/present producer is claimed. */
static void test_linear_descriptor_admission(void)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	for (unsigned bit = 10u; bit < 32u; ++bit)
		CHECK(ati_r128_default_pitch_pixels(true, 0x8000u, true,
		                                    0x50u | (1u << bit)) == 0u);
	const uint32_t paint[] = {
	    0xc0039a00u, 0x72f036d0u, 0x00123456u, 0x0032003cu, 0x00090007u};
	const uint32_t pitches[] = {0x10050u, 0x40000050u, 0x80000050u, 0x50u};
	for (unsigned i = 0u; i < 4u; ++i) {
		raster_device(&d, &m, true);
		raster_launch(&d, &m, pitches[i], 0u, paint, 5u);
		CHECK(d.pm4_2d_paint_multi_accepted == (i == 3u ? 1u : 0u));
		bool pixels = true;
		for (size_t n = 0u; n < sizeof(raster_vram); ++n) {
			const size_t relative = n >= 0x8000u ? n - 0x8000u : 0u;
			const size_t x = (relative / 4u) % 640u, y = relative / (640u * 4u);
			const bool inside = i == 3u && n >= 0x8000u &&
			    x >= 50u && x < 59u && y >= 60u && y < 67u;
			const uint8_t color[4] = {0u, 0x12u, 0x34u, 0x56u};
			pixels &= raster_vram[n] == (inside ? color[relative % 4u] : 0x11u);
		}
		CHECK(pixels); // Every byte outside the asymmetric rectangle is preserved.
	}
	/* COPY9b admits only the zero-origin, nonsquare 640x480 present. These
	 * descriptor mutations establish refusal at its linear sink boundary,
	 * not support or coordinate-order proof for nonzero-origin packets. */
	for (unsigned i = 0u; i < 3u; ++i) {
		g2d_device(&d, &m, true);
		uint32_t copy[] = {
		    0xc0089b00u, 0x52cc36ffu, 0x0a036600u, 0x0a000400u, 0x01e00280u,
		    0u, 0x01df027fu, 0u, 0u, 0x028001e0u};
		if (i < 2u) copy[2u + i] |= 0x80000000u;
		g2d_launch(&d, &m, copy, 10u);
		CHECK(g2d.copies == (i == 2u ? 1u : 0u));
		CHECK(d.pm4_2d_copy_accepted == (i == 2u ? 1u : 0u));
	}
}

/* COPY9b admits only a captured zero-origin 640x480 present. Keep that
 * nonsquare geometry: these GUI mutations prove bounded admission, not
 * nonzero-coordinate support. SDG F.7 gives ROP/source/layout their own fields. */
static uint8_t present_vram[0x00800000u];
static bool present_copy(void *opaque, uint32_t so, uint32_t sp, uint32_t dest,
                         uint32_t dp, uint32_t bpp, uint32_t sx, uint32_t sy,
                         uint32_t dx, uint32_t dy, uint32_t w, uint32_t h)
{
	if (!ati_r128_raster_extent_ok(sizeof(present_vram), so, sp, bpp, sx, sy, w, h) ||
	    !ati_r128_raster_extent_ok(sizeof(present_vram), dest, dp, bpp, dx, dy, w, h))
		return false;
	g2d_copy(opaque, so, sp, dest, dp, bpp, sx, sy, dx, dy, w, h);
	for (uint32_t row = 0; row < h; ++row)
		memcpy(present_vram + dest + ((dy + row) * dp + dx) * bpp,
		       present_vram + so + ((sy + row) * sp + sx) * bpp, w * bpp);
	return true;
}
static uint8_t present_byte(size_t relative, unsigned bpp)
{
	return (uint8_t)((relative / bpp % 640u) * 3u +
	                 (relative / (640u * bpp)) * 5u + relative % bpp * 71u);
}
static void test_present_gui_admission(void)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	/* XOR, NOT-destination, HOSTDATA source, missing source descriptor,
	 * alternate brush; then both captured SRCCOPY depths as positive controls. */
	const uint32_t guis[] = {0x526636ffu, 0x525536ffu, 0x53cc36ffu,
	    0x52cc36feu, 0x52cc36dfu, 0x52cc33ffu, 0x52cc36ffu};
	for (unsigned i = 0u; i < sizeof(guis) / sizeof(guis[0]); ++i) {
		g2d_device(&d, &m, true);
		d.copy32 = present_copy;
		const unsigned bpp = i == 5u ? 2u : 4u;
		const size_t bytes = 640u * 480u * bpp;
		memset(present_vram, 0x11, sizeof(present_vram));
		// Captured descriptor 0x0a036600 addresses the disjoint source 0x6cc000.
		for (size_t n = 0u; n < bytes; ++n)
			present_vram[0x6cc000u + n] = present_byte(n, bpp);
		const uint32_t copy[] = {
		    0xc0089b00u, guis[i], 0x0a036600u, 0x0a000400u, 0x01e00280u,
		    0u, 0x01df027fu, 0u, 0u, 0x028001e0u};
		g2d_launch(&d, &m, copy, 10u);
		CHECK(g2d.copies == (i >= 5u ? 1u : 0u));
		CHECK(d.pm4_2d_copy_accepted == (i >= 5u ? 1u : 0u));
		if (i >= 5u)
			CHECK(g2d.copy_w == 640u && g2d.copy_h == 480u && g2d.copy_bpp == bpp);
		bool pixels = true;
		for (size_t n = 0u; n < sizeof(present_vram); ++n) {
			const bool source = n >= 0x6cc000u && n < 0x6cc000u + bytes;
			const bool destination = i >= 5u && n >= 0x8000u && n < 0x8000u + bytes;
			const uint8_t expected = source ? present_byte(n - 0x6cc000u, bpp) :
			    destination ? present_byte(n - 0x8000u, bpp) : 0x11u;
			pixels &= present_vram[n] == expected;
		}
		CHECK(pixels); // Negative commands and bytes outside the present stay intact.
	}
}

/* RRG signed-14 fields: sign-only, each reserved/sign-extension bit, then
 * canonical negative encodings. These are refusal tests, not signed rendering. */
static const uint32_t unsupported_signed_fields[] = {
    0x2000u, 0x4000u, 0x8000u, 0xe000u, 0xffffu};
static void test_hostdata_signed_scissor_admission(void)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	for (unsigned i = 0u; i <= 20u; ++i) {
		raster_device(&d, &m, true);
		// Unchanged captured mono triangle: (220,457),16x6, stride768.
		uint32_t hd[] = {
		    0xc00d9400u, 0x73cc12f8u, 0x000000dcu, 0x01df00e6u,
		    0xffffffffu, 0xf6f6f6f6u, 0x01c900dcu, 0x00060010u, 6u,
		    0xc07fe0ffu, 0x001f803fu, 0x0004000eu, 0xffffffffu, 0xffffffffu,
		    0xffffffffu};
		if (i < 20u) {
			const unsigned edge = i / 5u, shift = (edge & 1u) ? 16u : 0u;
			const unsigned word = 2u + edge / 2u;
			hd[word] = (hd[word] & ~(0xffffu << shift)) |
			    (unsupported_signed_fields[i % 5u] << shift);
		}
		raster_launch(&d, &m, 0x60u, 0u, hd, 15u);
		CHECK(d.pm4_default_hostdata_accepted == (i == 20u ? 1u : 0u));
		CHECK(d.pm4_default_hostdata_rejected == (i == 20u ? 0u : 1u));
		bool pixels = true;
		for (size_t n = 0u; n < sizeof(raster_vram); ++n) {
			const size_t r = n >= 0x8000u ? n - 0x8000u : 0u;
			const size_t x = r % 768u, y = r / 768u;
			const bool inside = i == 20u && n >= 0x8000u &&
			    y >= 457u && y < 463u && x >= 220u + (y - 457u) &&
			    x <= 230u - (y - 457u);
			pixels &= raster_vram[n] == (inside ? 0xffu : 0x11u);
		}
		CHECK(pixels); // Every refusal preserves all pixels and stride padding.
	}
}
static bool signed_copy(void *opaque, uint32_t so, uint32_t sp, uint32_t dest,
                        uint32_t dp, uint32_t bpp, uint32_t sx, uint32_t sy,
                        uint32_t dx, uint32_t dy, uint32_t w, uint32_t h)
{
	g2d_copy(opaque, so, sp, dest, dp, bpp, sx, sy, dx, dy, w, h);
	return audit_copy(opaque, so, sp, dest, dp, bpp, sx, sy, dx, dy, w, h);
}
static void test_signed_rectangle_admission(void)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	for (unsigned packet = 0u; packet < 2u; ++packet) {
		for (unsigned i = 0u; i < 23u; ++i) {
			raster_device(&d, &m, true);
			d.copy32 = signed_copy;
			for (unsigned y = 37u; y < 40u; ++y)
				for (unsigned x = 7u; x < 16u; ++x)
					raster_vram[0x8000u + y * 320u + x] =
					    (uint8_t)(1u + (y - 37u) * 9u + x - 7u);
			uint32_t coords[] = {7u, 37u, 11u, 27u}; // sx,sy,dx,dy
			if (i < 20u) coords[i / 5u] = unsupported_signed_fields[i % 5u];
			if (i >= 21u) { // Reverse origin is the inclusive last pixel.
				coords[0] += 8u; coords[1] += 2u;
				coords[2] += 8u; coords[3] += 2u;
			}
			const uint32_t setup[] = {
			    0x000105b8u, 0x8000u, 0x28u,
			    0x000005b0u, i >= 21u ? 0u : 3u,
			    0x000005bau, i == 22u ? 0x001c000eu : 0x01df013fu};
			g2d_launch(&d, &m, setup, sizeof(setup) / sizeof(setup[0]));
			const uint32_t type0[] = {
			    0x0000051bu, 0x72cc32f0u,
			    0x0000050du, (coords[1] << 16) | coords[0],
			    0x0000050eu, (coords[3] << 16) | coords[2],
			    0x0000050fu, 0x00030009u}; // YX/HW register aliases
			const uint32_t blit92[] = {
			    0xc0039200u, 0x72cc32f0u,
			    (coords[0] << 16) | coords[1],
			    (coords[2] << 16) | coords[3], 0x00090003u}; // XY/WH packet
			g2d_launch(&d, &m, packet ? blit92 : type0, packet ? 5u : 8u);
			const uint64_t accepted = packet ? d.pm4_2d_blit_accepted : d.r2d_trigger_accepted;
			const uint64_t rejected = packet ? d.pm4_2d_blit_rejected : d.r2d_trigger_rejected;
			CHECK(accepted == (i >= 20u ? 1u : 0u));
			CHECK(rejected == (i >= 20u ? 0u : 1u));
			CHECK(g2d.copies == (i >= 20u ? 1u : 0u));
			if (i >= 20u)
				CHECK(g2d.copy_sx == 7u && g2d.copy_sy == 37u &&
				      g2d.copy_dx == 11u && g2d.copy_dy == 27u &&
				      g2d.copy_w == (i == 22u ? 4u : 9u) &&
				      g2d.copy_h == (i == 22u ? 2u : 3u));
			bool pixels = true;
			for (size_t n = 0u; n < sizeof(raster_vram); ++n) {
				const size_t r = n >= 0x8000u ? n - 0x8000u : 0u;
				const size_t x = r % 320u, y = r / 320u;
				const bool source = n >= 0x8000u && x >= 7u && x < 16u && y >= 37u && y < 40u;
				const bool dest = i >= 20u && n >= 0x8000u && x >= 11u &&
				    x < (i == 22u ? 15u : 20u) && y >= 27u && y < (i == 22u ? 29u : 30u);
				const uint8_t expected = source ? (uint8_t)(1u + (y - 37u) * 9u + x - 7u) :
				    dest ? (uint8_t)(1u + (y - 27u) * 9u + x - 11u) : 0x11u;
				pixels &= raster_vram[n] == expected;
			}
			CHECK(pixels);
		}
	}
}

/* #2837: pitch 0x68 is shared by padded 800x600 and unpadded 832x624.
 * The captured solid packet's bottom border is y=600, not a new geometry
 * grammar: SDG F.9 specifies TOP|LEFT and BOTTOM|RIGHT. Keep the oracle
 * asymmetric and compare the entire backing, including untouched guard rows. */
static uint8_t stride68_vram[0x8000u + 832u * 4u * 625u];
static unsigned stride68_calls;
static bool stride68_fill(void *, uint32_t offset, uint32_t pitch,
                          uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                          uint32_t color)
{
    ++stride68_calls;
    AtiR128Brush brush = {};
    brush.kind = ATI_R128_BRUSH_KIND_SOLID; brush.fg = color;
    return ati_r128_raster_paint(stride68_vram, sizeof(stride68_vram), offset,
                                pitch, 4u, x, y, w, h, &brush, 0xf0u);
}
static bool stride68_mono(void *, uint32_t offset, uint32_t pitch,
                          uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                          uint32_t bitmap0, uint32_t bitmap1)
{
    ++stride68_calls;
    AtiR128Brush brush = {};
    brush.kind = ATI_R128_BRUSH_MONO_FG_LA;
    brush.bitmap0 = bitmap0; brush.bitmap1 = bitmap1;
    return ati_r128_raster_paint(stride68_vram, sizeof(stride68_vram), offset,
                                pitch, 4u, x, y, w, h, &brush, 0x55u);
}
static void test_paint_stride_is_not_visible_geometry(void)
{
    static AtiRage128ProbeDevice d = {};
    static MockGuestMemory m;
    struct Case { uint32_t tl, br, clip; bool mono, general, draws; unsigned calls; };
    const Case cases[] = {
        {0x02580000u,0x025901dbu,0x026f033fu,false,true,true,1u}, // Exact captured 475x1 border.
        {0x00000320u,0x00100340u,0x026f033fu,false,true,true,1u}, // Right 32 columns.
        {0x02580000u,0x02700340u,0x026f033fu,false,true,true,1u}, // Bottom 24 rows.
        {0x026c033eu,0x02750340u,0x026f033fu,false,true,true,1u}, // Cross scissor, clip to832x624.
        {0x02580000u,0x025901dbu,0x025701dau,false,true,true,0u}, // Wholly outside authored clip.
        {0x015b016eu,0x015c0326u,0x026f033fu,true,true,true,1u}, // Captured mono right-edge packet.
        {0x02580000u,0x02700340u,0x026f033fu,true,true,true,1u}, // Mono bottom/right edge.
        {0x026c033eu,0x02750340u,0x026f033fu,true,true,false,0u}, // Mono partial clip stays refused.
        {0x02580000u,0x025901dbu,0x026f033fu,false,false,false,0u}, // Legacy stays800x600.
        {0x02580000u,0x025901dbu,0x026f033fu,true,false,false,0u},
        {0x02570000u,0x02580320u,0x026f033fu,false,false,true,1u}, // Legacy positive control.
        {0x02580000u,0x02580010u,0x026f033fu,false,true,false,0u}, // Empty rectangle remains invalid.
        {0x02710000u,0x02720010u,0x0300033fu,false,true,false,1u}, // Within engine, beyond VRAM.
        {0x0000033fu,0x00010341u,0x026f033fu,false,true,false,0u}, // Beyond stride stays invalid.
    };
    for (unsigned c = 0; c < sizeof(cases)/sizeof(cases[0]); ++c) {
        const Case &v = cases[c];
        g2d_device(&d, &m, v.general);
        AtiRage128ProbeBindPM42D(&d,true,stride68_fill,NULL,NULL,NULL,NULL,NULL);
        AtiRage128ProbeBindMonoInvert32(&d,stride68_mono,NULL);
        memset(stride68_vram,0x11,sizeof(stride68_vram)); stride68_calls=0;
        const uint32_t setup[] = {0x000105b8u,0x8000u,0x68u,0x000005bau,v.clip};
        g2d_launch(&d,&m,setup,sizeof(setup)/sizeof(setup[0]));
        const uint32_t solid[] = {0xc0039100u,0x72f036d0u,0u,v.tl,v.br};
        const uint32_t mono[] = {0xc0069100u,0xf2550610u,0x00ffffffu,
                                0xaa55aa55u,0xaa55aa55u,0u,v.tl,v.br};
        g2d_launch(&d,&m,v.mono?mono:solid,v.mono?8u:5u);
        const uint32_t left=v.tl&0xffffu,top=v.tl>>16u;
        const uint32_t right=std::min(v.br&0xffffu,(v.clip&0x1fffu)+1u);
        const uint32_t bottom=std::min(v.br>>16u,((v.clip>>16u)&0x1fffu)+1u);
        bool pixels=true;
        for(size_t i=0;i<sizeof(stride68_vram);++i) {
            const size_t relative=i>=0x8000u?i-0x8000u:0u;
            const size_t x=(relative/4u)%832u,y=relative/(832u*4u);
            const bool inside=v.draws && i>=0x8000u && x>=left && x<right && y>=top && y<bottom;
            // The retained aa55 brush alternates aa/55 rows, MSB-first.
            const bool bit=((y&1u)?0xaau:0x55u)&(0x80u>>(x&7u));
            const uint8_t expected=inside ? (v.mono ? (bit?0xeeu:0x11u) : 0u) : 0x11u;
            pixels &= stride68_vram[i]==expected;
        }
        fprintf(stderr,"AUDIT stride68 case=%u general=%u mono=%u accept=%llu reject=%llu pixels=%s\n",
                c,v.general,v.mono,(unsigned long long)d.pm4_2d_paint_accepted,
                (unsigned long long)d.pm4_2d_paint_rejected,pixels?"MATCH":"MISMATCH");
        CHECK(pixels);
        CHECK(d.pm4_2d_paint_accepted==(v.draws?1u:0u));
        CHECK(d.pm4_2d_paint_rejected==(v.draws?0u:1u));
        CHECK(stride68_calls==v.calls);
        CHECK(d.pm4_gart_failures==0u && d.pm4_malformed==0u);
    }
}

static void ref_raster_paint_oracle(uint8_t *vram, uint64_t offset,
                                    uint32_t pitch_pixels, uint32_t bpp,
                                    uint32_t x, uint32_t y, uint32_t width,
                                    uint32_t height, const AtiR128Brush *brush,
                                    uint32_t rop)
{
	const uint32_t mask = ati_r128_pixel_mask(bpp);
	const uint64_t pitch = (uint64_t)pitch_pixels * bpp;
	for (uint32_t row = 0u; row < height; ++row) {
		const uint32_t py = (y + row + brush->brush_y) & 7u;
		const uint32_t bits = py < 4u ? brush->bitmap0 : brush->bitmap1;
		const uint32_t row_byte = (bits >> (8u * (py & 3u))) & 0xffu;
		uint8_t *pixel = vram + offset + (uint64_t)(y + row) * pitch +
		    (uint64_t)x * bpp;
		for (uint32_t col = 0u; col < width; ++col, pixel += bpp) {
			uint32_t pat = brush->fg;
			if (brush->kind != ATI_R128_BRUSH_KIND_SOLID) {
				const uint32_t px = (x + col + brush->brush_x) & 7u;
				const bool set = ((row_byte >> (brush->lsb_first ? px : 7u - px)) &
				                  1u) != 0u;
				if (!set && brush->kind == ATI_R128_BRUSH_MONO_FG_LA)
					continue;
				pat = set ? brush->fg : brush->bg;
			}
			uint32_t dst = 0u;
			for (uint32_t i = 0u; i < bpp; ++i)
				dst = (dst << 8) | pixel[i];
			const uint32_t out = ati_r128_rop3(rop, pat, 0u, dst) & mask;
			for (uint32_t i = 0u; i < bpp; ++i)
				pixel[i] = (uint8_t)(out >> ((bpp - 1u - i) * 8u));
		}
	}
}

static void ref_raster_hostdata_oracle(uint8_t *vram, uint64_t offset,
                                       uint32_t pitch_pixels, uint32_t bpp,
                                       uint32_t dst_x, uint32_t dst_y,
                                       uint32_t width, uint32_t height,
                                       uint32_t clip_left, uint32_t clip_top,
                                       uint32_t clip_right, uint32_t clip_bottom,
                                       const uint32_t *words,
                                       const AtiR128HostSource *src, uint32_t rop)
{
	const uint32_t left = dst_x > clip_left ? dst_x : clip_left;
	const uint32_t top = dst_y > clip_top ? dst_y : clip_top;
	const uint32_t right = dst_x + width < clip_right ? dst_x + width : clip_right;
	const uint32_t bottom = dst_y + height < clip_bottom ? dst_y + height : clip_bottom;
	if (left >= right || top >= bottom)
		return;
	const uint32_t mask = ati_r128_pixel_mask(bpp);
	const uint64_t pitch = (uint64_t)pitch_pixels * bpp;
	for (uint32_t y = top; y < bottom; ++y) {
		uint8_t *pixel = vram + offset + (uint64_t)y * pitch + (uint64_t)left * bpp;
		for (uint32_t x = left; x < right; ++x, pixel += bpp) {
			const uint64_t index = (uint64_t)(y - dst_y) * width + (x - dst_x);
			uint32_t s;
			if (src->type == ATI_R128_SRC_COLOR) {
				const uint64_t byte = index * bpp;
				const uint32_t value = ati_r128_host_swap(
				    words[byte / 4u], src->swap);
				s = bpp == 4u ? value
				    : (value >> ((uint32_t)(byte & 3u) * 8u)) & mask;
			} else {
				const uint32_t value = ati_r128_host_swap(
				    words[index / 32u], src->swap);
				const uint32_t byte = (value >> (((uint32_t)(index / 8u) & 3u) * 8u)) &
				    0xffu;
				const uint32_t bit = (uint32_t)(index & 7u);
				const bool set = ((byte >> (src->lsb_first ? bit : 7u - bit)) & 1u) != 0u;
				if (!set && src->type == ATI_R128_SRC_MONO_FG_LA)
					continue;
				s = set ? src->fg : src->bg;
			}
			uint32_t dst = 0u;
			for (uint32_t i = 0u; i < bpp; ++i)
				dst = (dst << 8) | pixel[i];
			const uint32_t out = ati_r128_rop3(rop, 0u, s, dst) & mask;
			for (uint32_t i = 0u; i < bpp; ++i)
				pixel[i] = (uint8_t)(out >> ((bpp - 1u - i) * 8u));
		}
	}
}

static void test_ati_2d_fastpaths_and_gart_cache(void)
{
	/* 1. Oracle-exact parity for ati_r128_raster_paint across 8/16/32 bpp,
	 *    solid/mono brushes, unaligned offsets, full-stride and partial rects. */
	static uint8_t got[4096];
	static uint8_t ref[4096];
	auto seed_buffers = [&]() {
		for (size_t i = 0u; i < sizeof(got); ++i)
			got[i] = ref[i] = (uint8_t)((i * 37u + 13u) & 0xffu);
	};

	const uint32_t bpps[3] = {1u, 2u, 4u};
	const uint32_t paint_rops[] = {0xf0u, 0x00u, 0xffu, 0x0fu, 0xaau, 0x55u, 0x5au, 0xf5u};
	const uint32_t fg_colors[] = {0x00000000u, 0xffffffffu, 0xab123456u, 0x5a5a7f7fu, 0x00117fffu};
	const uint32_t widths[] = {1u, 2u, 3u, 4u, 5u, 7u, 8u, 9u, 13u, 17u, 24u};
	for (unsigned bi = 0u; bi < 3u; ++bi) {
		const uint32_t bpp = bpps[bi];
		const uint32_t pitch_px = 24u;
		const uint64_t base_off = 17u; /* intentionally odd byte alignment */
		for (unsigned ri = 0u; ri < sizeof(paint_rops) / sizeof(paint_rops[0]); ++ri) {
			for (unsigned ci = 0u; ci < sizeof(fg_colors) / sizeof(fg_colors[0]); ++ci) {
				for (unsigned wi = 0u; wi < sizeof(widths) / sizeof(widths[0]); ++wi) {
					const uint32_t w = widths[wi];
					const uint32_t x = (w == pitch_px) ? 0u : (wi % 5u);
					const uint32_t y = 2u;
					const uint32_t h = (wi % 3u) + 1u;
					if (x + w > pitch_px)
						continue;
					AtiR128Brush b = {};
					b.kind = ATI_R128_BRUSH_KIND_SOLID;
					b.fg = fg_colors[ci];
					seed_buffers();
					CHECK(ati_r128_raster_paint(got, sizeof(got), base_off,
					                            pitch_px, bpp, x, y, w, h, &b,
					                            paint_rops[ri]));
					ref_raster_paint_oracle(ref, base_off, pitch_px, bpp,
					                        x, y, w, h, &b, paint_rops[ri]);
					CHECK(memcmp(got, ref, sizeof(got)) == 0);
				}
			}
		}
		/* Mono 8x8 brushes (FG_BG and FG_LA) with PATCOPY (0xf0): includes 0x00
		 * and 0xff rows, mixed rows, non-zero brush_x/y, and both bit orders. */
		const uint32_t mono_kinds[2] = {
		    ATI_R128_BRUSH_MONO_FG_BG, ATI_R128_BRUSH_MONO_FG_LA
		};
		for (unsigned ki = 0u; ki < 2u; ++ki) {
			for (unsigned lsb = 0u; lsb < 2u; ++lsb) {
				AtiR128Brush b = {};
				b.kind = mono_kinds[ki];
				b.fg = 0xcd345678u;
				b.bg = 0x12987654u;
				b.bitmap0 = 0x00ff5aa5u;
				b.bitmap1 = 0xff00c33cu;
				b.brush_x = 3u;
				b.brush_y = 5u;
				b.lsb_first = lsb != 0u;
				seed_buffers();
				CHECK(ati_r128_raster_paint(got, sizeof(got), base_off,
				                            pitch_px, bpp, 3u, 1u, 17u, 11u, &b, 0xf0u));
				ref_raster_paint_oracle(ref, base_off, pitch_px, bpp,
				                        3u, 1u, 17u, 11u, &b, 0xf0u);
				CHECK(memcmp(got, ref, sizeof(got)) == 0);
			}
		}
	}

	/* 2. Oracle-exact parity for ati_r128_raster_hostdata (SRCCOPY color + mono,
	 *    clipped and unclipped, odd widths straddling dwords, all swap modes). */
	uint32_t hd_words[256];
	for (unsigned i = 0u; i < 256u; ++i) {
		if (i % 7u == 0u)
			hd_words[i] = 0x00000000u;
		else if (i % 7u == 1u)
			hd_words[i] = 0xffffffffu;
		else
			hd_words[i] = 0x13579bdfu ^ (i * 0x01020305u);
	}
	for (unsigned bi = 0u; bi < 3u; ++bi) {
		const uint32_t bpp = bpps[bi];
		const uint32_t pitch_px = 32u;
		const uint64_t base_off = 19u;
		for (uint32_t swap = 0u; swap <= 2u; ++swap) {
			/* Color SRCCOPY: unclipped + clipped + odd widths (5, 11, 13). */
			const uint32_t hd_w[3] = {5u, 11u, 13u};
			for (unsigned wi = 0u; wi < 3u; ++wi) {
				const uint32_t w = hd_w[wi];
				const uint32_t h = 7u;
				AtiR128HostSource src = {};
				src.type = ATI_R128_SRC_COLOR;
				src.swap = swap;
				/* Clipped on all four sides. */
				seed_buffers();
				CHECK(ati_r128_raster_hostdata(got, sizeof(got), base_off,
				                               pitch_px, bpp, 4u, 2u, w, h,
				                               6u, 3u, 4u + w - 1u, 2u + h - 2u,
				                               hd_words, 256u, &src, 0xccu));
				ref_raster_hostdata_oracle(ref, base_off, pitch_px, bpp,
				                           4u, 2u, w, h,
				                           6u, 3u, 4u + w - 1u, 2u + h - 2u,
				                           hd_words, &src, 0xccu);
				CHECK(memcmp(got, ref, sizeof(got)) == 0);
				/* Unclipped. */
				seed_buffers();
				CHECK(ati_r128_raster_hostdata(got, sizeof(got), base_off,
				                               pitch_px, bpp, 1u, 1u, w, h,
				                               0u, 0u, pitch_px, 20u,
				                               hd_words, 256u, &src, 0xccu));
				ref_raster_hostdata_oracle(ref, base_off, pitch_px, bpp,
				                           1u, 1u, w, h,
				                           0u, 0u, pitch_px, 20u,
				                           hd_words, &src, 0xccu);
				CHECK(memcmp(got, ref, sizeof(got)) == 0);
			}
			/* Mono FG_BG and FG_LA SRCCOPY: mid-word clip + >64 px spanning
			 * all-0, all-1, and mixed dwords in both bit orders. */
			const uint32_t mono_src_types[2] = {
			    ATI_R128_SRC_MONO_FG_BG, ATI_R128_SRC_MONO_FG_LA
			};
			for (unsigned ti = 0u; ti < 2u; ++ti) {
				for (unsigned lsb = 0u; lsb < 2u; ++lsb) {
					AtiR128HostSource src = {};
					src.type = mono_src_types[ti];
					src.fg = 0xef224466u;
					src.bg = 0x10aa8877u;
					src.lsb_first = lsb != 0u;
					src.swap = swap;
					seed_buffers();
					CHECK(ati_r128_raster_hostdata(got, sizeof(got), base_off,
					                               pitch_px, bpp, 2u, 1u, 29u, 9u,
					                               5u, 2u, 28u, 8u,
					                               hd_words, 256u, &src, 0xccu));
					ref_raster_hostdata_oracle(ref, base_off, pitch_px, bpp,
					                           2u, 1u, 29u, 9u,
					                           5u, 2u, 28u, 8u,
					                           hd_words, &src, 0xccu);
					CHECK(memcmp(got, ref, sizeof(got)) == 0);
				}
			}
		}
	}

	/* 3. Launch-scoped GART page cache: reduces per-dword GART/AGP callbacks
	 *    within one launch AND never serves stale PTEs across launches when the
	 *    guest rewrites GART RAM directly without touching PCI_GART_PAGE. */
	struct CountingAgpGart {
		uint32_t base;
		uint64_t calls;
	};
	auto counting_agp_gart_base = [](void *opaque, uint32_t *out) -> bool {
		CountingAgpGart *g = (CountingAgpGart *)opaque;
		g->calls++;
		*out = g->base;
		return true;
	};
	struct CaptureFill32 {
		uint32_t calls;
		uint32_t last_color;
	};
	auto capture_fill32 = [](void *opaque, uint32_t, uint32_t, uint32_t,
	                         uint32_t, uint32_t, uint32_t, uint32_t color) -> bool {
		CaptureFill32 *f = (CaptureFill32 *)opaque;
		f->calls++;
		f->last_color = color;
		return true;
	};
	struct CountingGartMemory {
		LargeMockGuestMemory *mem;
		uint32_t gart_end;
		uint64_t pte_reads;
		uint64_t data_reads;
	};
	auto counting_read_le32 = [](void *opaque, uint32_t addr, uint32_t *val) -> bool {
		CountingGartMemory *cm = (CountingGartMemory *)opaque;
		if (addr >= cm->mem->base && addr < cm->gart_end)
			cm->pte_reads++;
		else
			cm->data_reads++;
		return large_mock_read_le32(cm->mem, addr, val);
	};
	static LargeMockGuestMemory gm = {};
	gm.base = 0x04000000u;
	CountingGartMemory cm = {&gm, gm.base + 0x1000u, 0u, 0u};
	CountingAgpGart agp = {gm.base, 0u};
	CaptureFill32 cf = {};
	static AtiRage128ProbeDevice gd = {};
	AtiRage128ProbeInit(&gd);
	AtiRage128ProbeBindPM4Observer(&gd, true, counting_read_le32, &cm,
	                               counting_agp_gart_base, &agp);
	AtiRage128ProbeBindPM42D(&gd, true, capture_fill32, &cf,
	                         NULL, NULL, NULL, NULL);
	/* Page table at gm.base:
	 *   GART page 0 -> physA = gm.base + 0x1000
	 *   physB       = gm.base + 0x2000 (alternate page swapped in between launches)
	 *   GART pages 1..6 -> gm.base + 0x3000..0x8000 (multi-page wrap test) */
	const uint32_t physA = gm.base + 0x1000u;
	const uint32_t physB = gm.base + 0x2000u;
	large_mock_write_le32(&gm, gm.base + 0u, physA | 1u);
	for (uint32_t p = 1u; p <= 6u; ++p)
		large_mock_write_le32(&gm, gm.base + p * 4u,
		                      (gm.base + (p + 2u) * 0x1000u) | 1u);

	/* Launch 1: 12 paint packets (60 dwords + 6 setup words = 66 dwords) on page 0. */
	const uint32_t setup[] = {
	    0x000105b8u, 0x00008000u, 0x00000050u,
	    0x000005b3u, 0xffffffffu,
	    0x80000000u,
	};
	uint32_t widx = 0u;
	for (uint32_t i = 0u; i < 6u; ++i)
		large_mock_write_le32(&gm, physA + (widx++) * 4u, setup[i]);
	for (uint32_t i = 0u; i < 12u; ++i) {
		large_mock_write_le32(&gm, physA + (widx++) * 4u, 0xc0039100u);
		large_mock_write_le32(&gm, physA + (widx++) * 4u, 0x72f036d0u);
		large_mock_write_le32(&gm, physA + (widx++) * 4u, 0x00112233u);
		large_mock_write_le32(&gm, physA + (widx++) * 4u, 0x00010001u);
		large_mock_write_le32(&gm, physA + (widx++) * 4u, 0x00040004u);
	}
	/* widx == 66 (even). */
	gm.read_calls = 0u;
	cm.pte_reads = 0u;
	cm.data_reads = 0u;
	agp.calls = 0u;
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(0x00000000u));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(widx));
	/* AGP base queried once and GART PTE read once across >100 dword reads. */
	CHECK(cf.calls == 12u);
	CHECK(cf.last_color == 0x00112233u);
	CHECK(gd.pm4_gart_failures == 0u);
	CHECK(agp.calls == 1u);
	CHECK(cm.pte_reads == 1u);
	CHECK(cm.data_reads >= widx);

	/* Launch 2: guest rewrites GART page 0 PTE in RAM to physB WITHOUT touching
	 * PCI_GART_PAGE. The launch-scoped cache MUST NOT serve stale physA. */
	uint32_t bidx = 0u;
	large_mock_write_le32(&gm, physB + (bidx++) * 4u, 0xc0039100u);
	large_mock_write_le32(&gm, physB + (bidx++) * 4u, 0x72f036d0u);
	large_mock_write_le32(&gm, physB + (bidx++) * 4u, 0x00445566u);
	large_mock_write_le32(&gm, physB + (bidx++) * 4u, 0x00010001u);
	large_mock_write_le32(&gm, physB + (bidx++) * 4u, 0x00040004u);
	large_mock_write_le32(&gm, physB + (bidx++) * 4u, 0x80000000u);
	large_mock_write_le32(&gm, gm.base + 0u, physB | 1u);
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(0x00000000u));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(bidx));
	CHECK(cf.calls == 13u && cf.last_color == 0x00445566u &&
	      gd.pm4_gart_failures == 0u && agp.calls == 2u);

	/* Launch 3: guest clears GART page 0 valid bit in RAM without writing
	 * PCI_GART_PAGE; launch MUST fail cleanly instead of reading stale physB. */
	large_mock_write_le32(&gm, gm.base + 0u, physB & ~1u);
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(0x00000000u));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(bidx));
	CHECK(cf.calls == 13u && gd.pm4_gart_failures == 1u);

	/* Launch 4: single IB spanning 6 GART pages (pages 1..6, exceeding the
	 * 4-slot cache) filled with Type-2 NOPs ending in a final paint on page 6. */
	for (uint32_t p = 1u; p <= 6u; ++p) {
		const uint32_t paddr = gm.base + (p + 2u) * 0x1000u;
		for (uint32_t k = 0u; k < 1024u; ++k)
			large_mock_write_le32(&gm, paddr + k * 4u, 0x80000000u);
	}
	const uint32_t p6 = gm.base + 8u * 0x1000u;
	large_mock_write_le32(&gm, p6 + 0u, 0xc0039100u);
	large_mock_write_le32(&gm, p6 + 4u, 0x72f036d0u);
	large_mock_write_le32(&gm, p6 + 8u, 0x00778899u);
	large_mock_write_le32(&gm, p6 + 12u, 0x00010001u);
	large_mock_write_le32(&gm, p6 + 16u, 0x00040004u);
	const uint32_t multi_words = 5u * 1024u + 6u; /* pages 1..5 + 6 words on page 6 */
	gm.read_calls = 0u;
	cm.pte_reads = 0u;
	cm.data_reads = 0u;
	agp.calls = 0u;
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(0x00001000u));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(multi_words));
	CHECK(cf.calls == 14u && cf.last_color == 0x00778899u &&
	      gd.pm4_gart_failures == 1u && agp.calls == 1u &&
	      cm.pte_reads == 6u && cm.data_reads >= multi_words);

	/* 4. capture_layout post-saturation fast path: once all 8 generic slots
	 *    are full, a 400-word HOSTDATA packet with a new length increments
	 *    general_overflow without reading all 400 body dwords. */
	large_mock_write_le32(&gm, gm.base + 0u, physA | 1u);
	for (uint32_t words = 2u; words <= 16u; words += 2u) {
		large_mock_write_le32(&gm, physA, 0xc0009400u | ((words - 2u) << 16u));
		for (uint32_t i = 1u; i < words; ++i)
			large_mock_write_le32(&gm, physA + i * 4u, 0u);
		AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(0x00000000u));
		AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(words));
	}
	CHECK(gd.pm4_hostdata94_general_sample_count == 8u &&
	      gd.pm4_hostdata94_general_overflow == 0u);
	const uint32_t big_words = 400u;
	large_mock_write_le32(&gm, physA, 0xc0009400u | ((big_words - 2u) << 16u));
	for (uint32_t i = 1u; i < big_words; ++i)
		large_mock_write_le32(&gm, physA + i * 4u, 0x01020304u);
	gm.read_calls = 0u;
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(0x00000000u));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(big_words));
	/* Without post-saturation skipping, capture_layout reads all 400 body dwords.
	 * With prefix-only classification, total reads stay well under 64 (header +
	 * 16 sample + 8 default_setup + 9 classify + 12 reject + 1 PTE). */
	CHECK(gd.pm4_hostdata94_general_overflow == 1u);
	CHECK(gd.pm4_hostdata94_layout_sample_overflow == 1u);
	CHECK(gm.read_calls < 64u);

	/* 5. Honest default_hostdata readback accounting: when the sink skips
	 *    readback (bytes_compared == 0), accepted increments while
	 *    readback_packets and hashes remain untouched (zero / previous). */
	auto noreadback_default_hostdata = [](void *opaque, uint32_t, uint32_t,
	    uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
	    uint32_t, uint8_t, const uint32_t *, uint32_t, uint8_t,
	    AtiRage128DefaultHostdataResult *result) -> bool {
		uint32_t *calls = (uint32_t *)opaque;
		(*calls)++;
		if (result != NULL)
			memset(result, 0, sizeof(*result));
		return true;
	};
	uint32_t noreadback_calls = 0u;
	gd.pm4_dp_datatype_valid = true;
	gd.pm4_dp_datatype = ATI_RAGE128_HOST_BIG_ENDIAN_EN;
	gd.pm4_dp_datatype_provenance = ATI_RAGE128_DP_DATATYPE_TYPE0;
	AtiRage128ProbeBindDefaultHostdata(&gd, true, noreadback_default_hostdata,
	                                   &noreadback_calls);
	/* 4x4x32 default-destination HOSTDATA (9 setup + 16 raster = 25 words + 1 NOP = 26). */
	const uint32_t hd_pkt[10] = {
	    0xc0179400u, /* 25 words: count = 23 */
	    0x73cc36f8u, 0x00000000u, 0x01df027fu, 0u, 0u,
	    0x00040004u, 0x00040004u, 16u, 0u
	};
	for (uint32_t i = 0u; i < 9u; ++i)
		large_mock_write_le32(&gm, physA + i * 4u, hd_pkt[i]);
	for (uint32_t i = 0u; i < 16u; ++i)
		large_mock_write_le32(&gm, physA + (9u + i) * 4u, 0x00112233u);
	large_mock_write_le32(&gm, physA + 25u * 4u, 0x80000000u);
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(0x00000000u));
	AtiRage128ProbeWrite(&gd, gd.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(26u));
	CHECK(noreadback_calls == 1u);
	CHECK(gd.pm4_default_hostdata_accepted == 1u);
	CHECK(gd.pm4_default_hostdata_readback_packets == 0u);
	CHECK(gd.pm4_default_hostdata_bytes_compared == 0u);
	CHECK(gd.pm4_default_hostdata_expected_hash == 0u);
	CHECK(gd.pm4_default_hostdata_after_hash == 0u);
}

/* ---- #275: iMovie 2.0.1 preview, packed YUV 4:2:2 copy and scale -------- */
/* Large enough for the captured surfaces (screen at 0x8000, fields at 0x338000
 * and 0x396000), with a guard after the part the device is told about. */
static const size_t kYuvVramSize = 0x400000u;
static uint8_t yuv_vram[kYuvVramSize + 0x10000u];
static uint8_t yuv_before[sizeof(yuv_vram)];
static bool yuv_vram_fn(void *, uint8_t **base, size_t *size)
{
	*base = yuv_vram;
	*size = kYuvVramSize;
	return true;
}

/* Both packets exactly as captured from 9.2.2 / v02.28 at 1024x768, Millions. */
static const uint32_t kYuvCopy[10] = {
    0xc0089b00u, 0x52cc3cffu, 0x0c019c00u, 0x0c01cb00u, 0x00f002d0u,
    0x00000000u, 0x00ef02cfu, 0x00000000u, 0x00000000u, 0x02d000f0u};
static const uint32_t kYuvScale[17] = {
    0xc00f9600u, 0x52cc36fbu, 0x0c01cb00u, 0x10000400u, 0x001b0008u,
    0x01fa0287u, 0x00000100u, 0x00000000u, 0x00000000u, 0x0000000cu,
    0x00396000u, 0x00000060u, 0x00000000u, 0x00011f98u, 0x00007f76u,
    0x0008001bu, 0x01e00280u};

static void yuv_device(AtiRage128ProbeDevice *d, MockGuestMemory *m, bool general)
{
	g2d_device(d, m, general);
	AtiRage128ProbeBindPM4Raster(d, yuv_vram_fn, NULL);
	memset(yuv_vram, 0x11, sizeof(yuv_vram));
}

static void yuv_fill(uint32_t offset, uint32_t u, uint32_t y, uint32_t v)
{
	for (uint32_t i = 0u; i < 1536u * 240u; i += 4u) {
		uint8_t *p = yuv_vram + offset + i;
		p[0] = (uint8_t)u; p[1] = (uint8_t)y; p[2] = (uint8_t)v; p[3] = (uint8_t)y;
	}
}

static uint32_t yuv_screen(uint32_t x, uint32_t y)
{
	return ati_r128_load_pixel(yuv_vram + 0x8000u + (y * 1024u + x) * 4u, 4u);
}

/* One changed word must give one named reject and not change a single byte. */
static void yuv_refused(const uint32_t *packet, uint32_t words, uint32_t index,
                        uint32_t value, uint8_t reason)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	uint32_t changed[18] = {};
	memcpy(changed, packet, std::min(words, (uint32_t)(packet[0] >> 16 & 0xffu) + 2u) *
	       sizeof(uint32_t));
	changed[index] = value;
	yuv_device(&d, &m, true);
	memcpy(yuv_before, yuv_vram, sizeof(yuv_vram));
	g2d_launch(&d, &m, changed, words);
	const uint8_t opcode = (uint8_t)(packet[0] >> 8);
	CHECK(memcmp(yuv_before, yuv_vram, sizeof(yuv_vram)) == 0);
	CHECK(d.pm4_gart_failures == 0u && g2d.copies == 0u);
	CHECK(d.pm4_2d_reject_ledger_used == 1u &&
	      d.pm4_2d_reject_ledger[0].opcode == opcode &&
	      d.pm4_2d_reject_ledger[0].reason == reason);
	CHECK((opcode == 0x96u ? d.pm4_2d_scale_rejected : d.pm4_2d_copy_rejected) == 1u);
	CHECK(d.pm4_2d_scale_accepted == 0u && d.pm4_2d_copy_accepted == 0u);
}

static void test_yuv_preview_packets(void)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	uint32_t stream[27];
	memcpy(stream, kYuvCopy, sizeof(kYuvCopy));
	memcpy(stream + 10, kYuvScale, sizeof(kYuvScale));

	/* The clip's red (U 5a, Y 3e, V f0). By hand: c = 298 * 46 + 128 = 13836;
	 * R = (13836 + 409 * 112) >> 8 = 232; G and B are negative, so 0. */
	yuv_device(&d, &m, true);
	yuv_fill(0x338000u, 0x5au, 0x3eu, 0xf0u);
	memcpy(yuv_before, yuv_vram, sizeof(yuv_vram));
	g2d_launch(&d, &m, stream, 27u);
	CHECK(d.pm4_gart_failures == 0u && d.pm4_2d_reject_ledger_used == 0u);
	CHECK(d.pm4_2d_copy_accepted == 1u && d.pm4_2d_copy_rejected == 0u);
	CHECK(d.pm4_2d_scale_accepted == 1u && d.pm4_2d_scale_rejected == 0u);
	for (uint32_t y = 0u; y < 240u; ++y) {
		memcpy(yuv_before + 0x396000u + y * 1536u,
		       yuv_before + 0x338000u + y * 1536u, 1440u);
	}
	for (uint32_t y = 27u; y < 507u; ++y)
		for (uint32_t x = 8u; x < 648u; ++x)
			ati_r128_store_pixel(yuv_before + 0x8000u + (y * 1024u + x) * 4u,
			                     4u, 0x00e80000u);
	/* Whole-buffer compare: the picture, its surroundings and the guard. */
	CHECK(memcmp(yuv_before, yuv_vram, sizeof(yuv_vram)) == 0);
	char buf[4096];
	CHECK(AtiRage128ProbeFormat2DRejects(&d, buf, sizeof(buf)));
	CHECK(strstr(buf, "scale96={acc:1,rej:0}") != NULL);

	/* A textured field against a floating-point blend written separately. */
	yuv_device(&d, &m, true);
	for (uint32_t y = 0u; y < 240u; ++y)
		for (uint32_t x = 0u; x < 720u; ++x) {
			uint8_t *p = yuv_vram + 0x396000u + y * 1536u + x * 2u;
			p[1] = (uint8_t)(60u + (x * 7u + y * 3u) % 120u);
			p[0] = (uint8_t)((x & 1u) ? 110u + (x / 2u + y) % 40u
			                          : 108u + (x / 2u * 3u + y) % 40u);
		}
	/* GUI bits 28 and 30 reset a compare and mask left by earlier drawing, or
	 * the next fill would inherit them. */
	d.r2d_write_mask = 0x00ff0000u;
	d.r2d_cmp_control = 0x500u;
	g2d_launch(&d, &m, kYuvScale, 17u);
	CHECK(d.pm4_2d_scale_accepted == 1u);
	CHECK(d.r2d_write_mask == 0xffffffffu && d.r2d_cmp_control == 0u);
	int worst = 0;
	for (uint32_t y = 0u; y < 480u; ++y)
		for (uint32_t x = 0u; x < 640u; ++x) {
			const double sx = x * (0x11f98 / 65536.0), sy = y * (0x7f76 / 65536.0);
			const int ix = (int)sx, iy = (int)sy;
			double c[3] = {0.0, 0.0, 0.0};
			for (int k = 0; k < 4; ++k) {
				const int tx = ix + (k & 1), ty = iy + (k >> 1);
				const double weight = ((k & 1) ? sx - ix : 1.0 - (sx - ix)) *
				    ((k >> 1) ? sy - iy : 1.0 - (sy - iy));
				CHECK(tx < 720 && ty < 240);
				const uint8_t *row = yuv_vram + 0x396000u + ty * 1536;
				c[0] += weight * row[tx * 2 + 1];
				c[1] += weight * row[tx / 2 * 4];
				c[2] += weight * row[tx / 2 * 4 + 2];
			}
			const double l = 1.164383 * (c[0] - 16.0);
			const double want[3] = {l + 1.596027 * (c[2] - 128.0),
			    l - 0.391762 * (c[1] - 128.0) - 0.812968 * (c[2] - 128.0),
			    l + 2.017232 * (c[1] - 128.0)};
			const uint32_t got = yuv_screen(8u + x, 27u + y);
			CHECK((got >> 24) == 0u);
			for (int k = 0; k < 3; ++k) {
				const double w = std::min(255.0, std::max(0.0, want[k]));
				worst = std::max(worst, abs((int)((got >> (16 - 8 * k)) & 0xffu) -
				                            (int)(w + 0.5)));
			}
		}
	CHECK(worst <= 3);

	/* A scissor hides pixels without moving the picture. */
	memcpy(yuv_before, yuv_vram, sizeof(yuv_vram));
	uint32_t clipped[17];
	memcpy(clipped, kYuvScale, sizeof(clipped));
	clipped[4] = (100u << 16) | 51u;  /* top-left */
	clipped[5] = (200u << 16) | 301u; /* bottom-right, inclusive */
	memset(yuv_vram + 0x8000u, 0x11, 1024u * 4u * 768u);
	g2d_launch(&d, &m, clipped, 17u);
	CHECK(d.pm4_2d_scale_accepted == 2u);
	for (uint32_t y = 0u; y < 768u; ++y)
		for (uint32_t x = 0u; x < 1024u; ++x) {
			const bool in = x >= 51u && x <= 301u && y >= 100u && y <= 200u;
			CHECK(yuv_screen(x, y) == (in ? ati_r128_load_pixel(
			    yuv_before + 0x8000u + (y * 1024u + x) * 4u, 4u) : 0x11111111u));
		}
	/* Off the right edge: legal, trimmed at the stride. */
	memcpy(clipped, kYuvScale, sizeof(clipped));
	clipped[5] = 0x01fa1fffu;
	clipped[15] = (1000u << 16) | 27u;
	memset(yuv_vram + 0x8000u, 0x11, 1024u * 4u * 768u);
	g2d_launch(&d, &m, clipped, 17u);
	CHECK(d.pm4_2d_scale_accepted == 3u && yuv_screen(1023u, 27u) != 0x11111111u &&
	      yuv_screen(0u, 28u) == 0x11111111u && yuv_screen(999u, 27u) == 0x11111111u);

	/* Thousands: iMovie changes the datatype and sets word 7 to 0x100 (dither).
	 * BT.601 red, green and blue, so no two channels can trade places. The last
	 * case leaves dithering off, which this engine draws the same way. */
	const struct { uint32_t u, y, v, dither, pixel; } thousands[] = {
		{90u, 81u, 240u, 0x100u, 0x7c00u}, {54u, 145u, 34u, 0x100u, 0x03e0u},
		{240u, 41u, 110u, 0x100u, 0x001fu}, {90u, 81u, 240u, 0u, 0x7c00u},
	};
	for (const auto &c : thousands) {
		yuv_device(&d, &m, true);
		yuv_fill(0x396000u, c.u, c.y, c.v);
		memcpy(clipped, kYuvScale, sizeof(clipped));
		clipped[1] = 0x52cc33fbu;
		clipped[7] = c.dither;
		g2d_launch(&d, &m, clipped, 17u);
		CHECK(d.pm4_2d_scale_accepted == 1u);
		for (uint32_t y = 0u; y < 768u; ++y)
			for (uint32_t x = 0u; x < 1024u; ++x)
				CHECK(ati_r128_load_pixel(yuv_vram + 0x8000u + (y * 1024u + x) * 2u, 2u) ==
				      (x >= 8u && x < 648u && y >= 27u && y < 507u ? c.pixel : 0x1111u));
	}

	/* Without the generalised engine the packet is named and not drawn. */
	yuv_device(&d, &m, false);
	memcpy(yuv_before, yuv_vram, sizeof(yuv_vram));
	g2d_launch(&d, &m, kYuvScale, 17u);
	CHECK(d.pm4_2d_scale_accepted == 0u && d.pm4_2d_reject_ledger_used == 1u &&
	      d.pm4_2d_reject_ledger[0].opcode == 0x96u &&
	      d.pm4_2d_reject_ledger[0].reason == ATI_RAGE128_2D_REJECT_UNIMPLEMENTED &&
	      memcmp(yuv_before, yuv_vram, sizeof(yuv_vram)) == 0);
}

/* Launch one packet, with one or two words changed, that must be accepted. */
static void yuv_accepted(const uint32_t *packet, uint32_t words, uint32_t i0,
                         uint32_t v0, uint32_t i1, uint32_t v1)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	uint32_t changed[17];
	memcpy(changed, packet, words * sizeof(uint32_t));
	changed[i0] = v0;
	changed[i1] = v1;
	yuv_device(&d, &m, true);
	g2d_launch(&d, &m, changed, words);
	CHECK(d.pm4_2d_reject_ledger_used == 0u &&
	      d.pm4_2d_scale_accepted + d.pm4_2d_copy_accepted == 1u);
}

static uint32_t yuv_fail_addr;
static bool yuv_read_le32(void *opaque, uint32_t addr, uint32_t *value)
{
	return addr != yuv_fail_addr && mock_read_le32(opaque, addr, value);
}

/* The limits themselves: the last accepted and the first refused value, with
 * every other field well inside its own limit so that no other check answers. */
static void test_yuv_preview_limits(void)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	const uint8_t rect = ATI_RAGE128_2D_REJECT_RECT;
	uint32_t p[18] = {};

	/* Steps, on a 2 x 2 destination: 15.99998 and 16. */
	memcpy(p, kYuvScale, sizeof(kYuvScale));
	p[16] = 0x00020002u;
	yuv_accepted(p, 17u, 13u, 0x000fffffu, 14u, 0x000fffffu);
	yuv_refused(p, 17u, 13u, 0x00100000u, rect);
	yuv_refused(p, 17u, 14u, 0x00100000u, rect);
	/* Size, with steps that keep the source small. */
	memcpy(p, kYuvScale, sizeof(kYuvScale));
	p[13] = 0x4000u;
	p[14] = 0x1000u;
	yuv_accepted(p, 17u, 16u, (2048u << 16) | 2048u, 16u, (2048u << 16) | 2048u);
	yuv_refused(p, 17u, 16u, (2048u << 16) | 2049u, rect);
	yuv_refused(p, 17u, 16u, (2049u << 16) | 2048u, rect);
	/* Coordinates: 8191 is off screen, so accepted and drawn nowhere. */
	yuv_accepted(kYuvScale, 17u, 15u, (0x1fffu << 16) | 27u, 15u, (0x1fffu << 16) | 27u);
	yuv_accepted(kYuvScale, 17u, 15u, (8u << 16) | 0x1fffu, 15u, (8u << 16) | 0x1fffu);
	yuv_refused(kYuvScale, 17u, 15u, (0x2000u << 16) | 27u, rect);
	yuv_refused(kYuvScale, 17u, 15u, (8u << 16) | 0x2000u, rect);
	/* Source column 767 is the last in the stride; 768 is the next row. */
	yuv_accepted(kYuvScale, 17u, 13u, 78663u, 13u, 78663u);
	yuv_refused(kYuvScale, 17u, 13u, 78664u, rect);
	/* One word more than the captured length. */
	memcpy(p, kYuvScale, sizeof(kYuvScale));
	p[17] = 0u;
	yuv_refused(p, 18u, 0u, 0xc0109600u, ATI_RAGE128_2D_REJECT_LAYOUT);

	/* The default scissor belongs to the source here, not to a destination
	 * that carries its own: neither a small nor an invalid one changes it. */
	const uint32_t scissors[2] = {(40u << 16) | 40u, 0xffffffffu};
	for (unsigned k = 0u; k < 2u; ++k) {
		uint32_t stream[19] = {0x000005bau, scissors[k]};
		memcpy(stream + 2, kYuvScale, sizeof(kYuvScale));
		yuv_device(&d, &m, true);
		g2d_launch(&d, &m, stream, 19u);
		CHECK(d.pm4_default_sc_valid && d.pm4_2d_scale_accepted == 1u);
		CHECK(yuv_screen(8u, 27u) != 0x11111111u && yuv_screen(647u, 506u) != 0x11111111u);
	}

	/* Copies still intersect the two, as before: 41 x 41 of 64 x 64 drawn. */
	const uint32_t both[] = {
	    0x000005bau, (40u << 16) | 40u,
	    0xc0079b00u, 0x52cc36fbu, 0x0c019c00u, 0x0c01cb00u,
	    0u, (63u << 16) | 63u, 0u, 0u, (64u << 16) | 64u};
	yuv_device(&d, &m, true);
	memset(yuv_vram + 0x338000u, 0x22, 768u * 4u * 64u);
	g2d_launch(&d, &m, both, 11u);
	CHECK(d.pm4_2d_copy_accepted == 1u);
	for (uint32_t y = 0u; y < 64u; ++y)
		for (uint32_t x = 0u; x < 64u; ++x)
			CHECK(ati_r128_load_pixel(yuv_vram + 0x396000u + (y * 768u + x) * 4u, 4u) ==
			      (x < 41u && y < 41u ? 0x22222222u : 0x11111111u));

	/* A scissor that splits a chroma pair of the copy, on either side. */
	yuv_refused(kYuvCopy, 10u, 5u, 0x00000001u, rect);
	yuv_refused(kYuvCopy, 10u, 6u, 0x00ef0064u, rect);
	yuv_accepted(kYuvCopy, 10u, 5u, 0x00000002u, 6u, 0x00ef0063u);
	/* An even width at an odd destination, so only the destination is odd. */
	memcpy(p, kYuvCopy, sizeof(kYuvCopy));
	p[9] = 0x02ce00f0u;
	yuv_refused(p, 10u, 8u, 0x00000001u, rect);
	/* Odd edges that the scissor hides split nothing. */
	yuv_accepted(kYuvCopy, 10u, 6u, 0x00ef0063u, 9u, 0x02cf00f0u);

	/* The refusal log must show the last words, the steps and rectangle. */
	FILE *log = tmpfile();
	CHECK(log != NULL);
	fflush(stderr);
	const int saved = dup(2);
	CHECK(saved >= 0 && dup2(fileno(log), 2) == 2);
	yuv_refused(kYuvScale, 17u, 12u, 1u, ATI_RAGE128_2D_REJECT_SHAPE);
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	char text[1024] = {};
	rewind(log);
	CHECK(fread(text, 1u, sizeof(text) - 1u, log) > 0u);
	fclose(log);
	CHECK(strstr(text, ",00000001,00011f98,00007f76,0008001b,01e00280] (first") != NULL);
}

/* A packet that crosses a page and cannot be read must stop the parser: one
 * failure, nothing drawn, and the good packet behind it not reached. */
static void test_yuv_preview_read_failure(void)
{
	static AtiRage128ProbeDevice d = {};
	static MockGuestMemory m;
	const uint32_t page = 0x000ca000u;
	for (uint32_t failing = 0u; failing <= 17u; ++failing) {
		/* The failing word is the first of the second page. The header (0)
		 * and "nothing fails" (17) are the controls at either end. */
		const uint32_t first = 1024u - (failing == 17u ? 8u : failing);
		yuv_device(&d, &m, true);
		AtiRage128ProbeBindPM4Observer(&d, true, yuv_read_le32, &m, NULL, NULL);
		const uint32_t phys = m.base + 0x2000u;
		mock_write_le32(&m, m.base + (page >> 12) * 4u, phys | 1u);
		mock_write_le32(&m, m.base + ((page >> 12) + 1u) * 4u, (phys + 0x1000u) | 1u);
		for (uint32_t i = 0u; i < 34u; ++i)
			mock_write_le32(&m, phys + (first + i) * 4u, kYuvScale[i % 17u]);
		yuv_fail_addr = failing == 17u ? 0u : phys + 0x1000u;
		memcpy(yuv_before, yuv_vram, sizeof(yuv_vram));
		AtiRage128ProbeWrite(&d, d.base + ATI_RAGE128_PCI_GART_PAGE, 4, pci_bus32(m.base));
		AtiRage128ProbeWrite(&d, d.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&d, d.base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(page + first * 4u));
		AtiRage128ProbeWrite(&d, d.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(34u));
		if (failing == 17u) {
			CHECK(d.pm4_gart_failures == 0u && d.pm4_2d_scale_accepted == 2u);
			continue;
		}
		CHECK(d.pm4_gart_failures == 1u && d.pm4_2d_scale_accepted == 0u &&
		      d.pm4_2d_scale_rejected == 0u && d.pm4_2d_reject_ledger_used == 0u);
		CHECK(memcmp(yuv_before, yuv_vram, sizeof(yuv_vram)) == 0);
	}
}

static void test_yuv_preview_refusals(void)
{
	const uint8_t gui = ATI_RAGE128_2D_REJECT_GUI, rect = ATI_RAGE128_2D_REJECT_RECT,
	    sink = ATI_RAGE128_2D_REJECT_SINK, shape = ATI_RAGE128_2D_REJECT_SHAPE,
	    layout = ATI_RAGE128_2D_REJECT_LAYOUT;
	const struct { uint32_t index, value; uint8_t reason; } scale[] = {
		/* GUI: 8, 16 and 24 bpp, YUV destination, other brush, ROP, source,
		 * settings words, conversion temperature, live compare, live mask. */
		{1u, 0x52cc32fbu, gui}, {1u, 0x52cc34fbu, gui}, {1u, 0x52cc35fbu, gui}, {1u, 0x52cc3cfbu, gui},
		{1u, 0x52cc36dbu, gui}, {1u, 0x525a36fbu, gui}, {1u, 0x53cc36fbu, gui},
		{1u, 0x52cc36ffu, gui}, {1u, 0x52ccb6fbu, gui}, {1u, 0x42cc36fbu, gui},
		{1u, 0x12cc36fbu, gui},
		/* Tiled or zero-pitch surfaces. */
		{2u, 0x8c01cb00u, shape}, {2u, 0x0001cb00u, shape},
		{3u, 0x90000400u, shape}, {3u, 0x00000400u, shape},
		/* Scissor: reserved bits, inverted. */
		{4u, 0x801b0008u, rect}, {5u, 0x01fa2287u, rect}, {5u, 0x001a0287u, rect},
		/* Replicate instead of blend, other functions, dither in Millions, and
		 * words with no established meaning. */
		{6u, 0x00000500u, shape}, {6u, 0x00000200u, shape}, {6u, 0u, shape},
		{7u, 1u, shape}, {7u, 0x00000100u, shape}, {8u, 1u, shape}, {12u, 1u, shape},
		/* Source type, and a source that disagrees with SETTINGS. */
		{9u, 0x0bu, shape}, {9u, 0x0010000cu, shape}, {10u, 0x00396020u, shape},
		{10u, 0xffffffe0u, shape}, {11u, 0x61u, shape}, {11u, 0x20000060u, shape},
		/* Steps: none, reserved bits, one row overrun by the last tap. */
		{13u, 0u, rect}, {14u, 0u, rect}, {13u, 0x00100000u, rect},
		{13u, 0xffffffffu, rect}, {14u, 0xffffffffu, rect}, {13u, 0x00013400u, rect},
		/* Rows past the end of VRAM. */
		{14u, 0x000fffffu, sink},
		/* Negative coordinates; empty and oversized rectangles. */
		{15u, 0xffff001bu, rect}, {15u, 0x0008ffffu, rect},
		{16u, 0x01e00000u, rect}, {16u, 0x00000280u, rect},
		{16u, 0x01e00801u, rect}, {16u, 0x08010280u, rect},
		{16u, 0xffffffffu, rect},
		/* Destination on top of the source, and past the end of VRAM. */
		{3u, 0x10010000u, shape}, {3u, 0x1001f000u, sink}, {3u, 0x101fffffu, sink},
	};
	for (const auto &c : scale)
		yuv_refused(kYuvScale, 17u, c.index, c.value, c.reason);
	yuv_refused(kYuvScale, 16u, 0u, 0xc00e9600u, layout);

	const struct { uint32_t index, value; uint8_t reason; } copy[] = {
		{1u, 0x52cc3bffu, gui},                         /* the other 4:2:2 order */
		{7u, 0x00000001u, rect}, {8u, 0x00000001u, rect}, /* half a pair */
		{9u, 0x02cf00f0u, rect}, {9u, 0x030200f0u, rect},
		{2u, 0x0c1fffffu, sink}, {3u, 0x0c1fffffu, sink},
	};
	for (const auto &c : copy)
		yuv_refused(kYuvCopy, 10u, c.index, c.value, c.reason);

	/* YUV must not leak into operations that would read it as colour. */
	CHECK(ati_r128_gui_bytes_per_pixel(0x52cc3cffu) == 0u &&
	      ati_r128_gui_copy_bytes_per_pixel(0x52cc3cffu) == 2u &&
	      ati_r128_gui_copy_bytes_per_pixel(0x52cc36ffu) == 4u);
}

static void test_yuv_scale_raster(void)
{
	/* Two pixels, black and white, doubled: 16, 125.5, 235. The middle one is
	 * a blend (126 -> 0x80), which a nearest sampler cannot produce. */
	uint8_t v[256];
	memset(v, 0xee, sizeof(v));
	const uint8_t pair[4] = {128u, 16u, 128u, 235u};
	memcpy(v + 64, pair, 4);
	AtiR128YuvScale s = {};
	s.src_offset = 64u; s.src_pitch = 8u;
	s.dst_offset = 128u; s.dst_pitch = 8u; s.dst_type = 6u;
	s.clip_right = 8u; s.clip_bottom = 8u;
	s.x_step = 0x8000u; s.y_step = 0x10000u;
	s.width = 3u; s.height = 1u;
	CHECK(ati_r128_raster_scale_yuv(v, sizeof(v), &s) == ATI_R128_SCALE_DONE);
	CHECK(ati_r128_load_pixel(v + 128, 4u) == 0u &&
	      ati_r128_load_pixel(v + 132, 4u) == 0x00808080u &&
	      ati_r128_load_pixel(v + 136, 4u) == 0x00ffffffu &&
	      ati_r128_load_pixel(v + 140, 4u) == 0xeeeeeeeeu);

	/* The last byte of VRAM is usable; one byte less is refused, for the
	 * destination and then for the source. */
	CHECK(ati_r128_raster_scale_yuv(v, 140u, &s) == ATI_R128_SCALE_DONE);
	CHECK(ati_r128_raster_scale_yuv(v, 139u, &s) == ATI_R128_SCALE_BOUNDS);
	s.src_offset = 160u; s.dst_offset = 0u;
	CHECK(ati_r128_raster_scale_yuv(v, 164u, &s) == ATI_R128_SCALE_DONE);
	CHECK(ati_r128_raster_scale_yuv(v, 163u, &s) == ATI_R128_SCALE_BOUNDS);
	/* One pixel still needs its whole pair: V lies past the pixel's own bytes. */
	s.width = 1u;
	CHECK(ati_r128_raster_scale_yuv(v, 164u, &s) == ATI_R128_SCALE_DONE);
	CHECK(ati_r128_raster_scale_yuv(v, 163u, &s) == ATI_R128_SCALE_BOUNDS);
	s.width = 3u;
	/* Touching ranges are fine, one shared pixel is not. */
	s.dst_offset = 164u;
	CHECK(ati_r128_raster_scale_yuv(v, sizeof(v), &s) == ATI_R128_SCALE_DONE);
	s.dst_offset = 160u;
	CHECK(ati_r128_raster_scale_yuv(v, sizeof(v), &s) == ATI_R128_SCALE_OVERLAP);

	/* Random geometry on a tight heap block, so a sanitizer build sees any
	 * stray access and a plain build sees any stray write. */
	uint32_t seed = 275u, done = 0u;
	const auto next = [&seed](uint32_t n) {
		seed = seed * 1664525u + 1013904223u;
		return (seed >> 8) % n;
	};
	for (unsigned i = 0u; i < 20000u; ++i) {
		const uint32_t size = 512u + next(12288u);
		uint8_t *mem = new uint8_t[size];
		memset(mem, 0x5a, size);
		AtiR128YuvScale f = {};
		f.src_offset = next(size + 64u); f.src_pitch = (1u + next(8u)) * 8u;
		f.dst_offset = next(size + 64u); f.dst_pitch = (1u + next(8u)) * 8u;
		f.dst_type = 3u + next(4u);
		f.clip_left = next(16u); f.clip_top = next(16u);
		f.clip_right = next(f.dst_pitch + 1u); f.clip_bottom = next(64u);
		f.x_step = next(0x18000u); f.y_step = next(0x18000u);
		f.dst_x = next(32u); f.dst_y = next(32u);
		f.width = next(24u); f.height = next(24u);
		const AtiR128ScaleResult r = ati_r128_raster_scale_yuv(mem, size, &f);
		uint32_t changed = 0u;
		for (uint32_t b = 0u; b < size; ++b) changed += mem[b] != 0x5au;
		if (r == ATI_R128_SCALE_DONE) done += changed != 0u;
		else CHECK(changed == 0u);
		delete[] mem;
	}
	CHECK(done > 500u);
}

int main(void)
{
	test_yuv_preview_packets();
	test_yuv_preview_refusals();
	test_yuv_preview_limits();
	test_yuv_preview_read_failure();
	test_yuv_scale_raster();
	test_paint_stride_is_not_visible_geometry();
	test_hostdata_signed_scissor_admission();
	test_signed_rectangle_admission();
	test_present_gui_admission();
	test_bitblt_window_move_packet();
	test_linear_descriptor_admission();
	test_general_2d_engine();
	test_ati_2d_fastpaths_and_gart_cache();
	test_general_2d_raster();
	test_selection_compare();
	test_default_scissor_contract();
	test_rejected_tex_join_instrument();
	test_pm4_overrun_map();
	/* Probe devices contain several deliberately bounded diagnostic tables.
	 * Keep synthetic fixtures out of main's single stack frame: adding a census
	 * must not make the default-stack positive control die before its first log. */
	static AtiRage128ProbeDevice d = {};
	AtiRage128ProbeInit(&d);
	CHECK(d.initialized && d.base == ATI_RAGE128_BAR2_BASE);
	CHECK(d.generation == 1);
	CHECK(!d.coherent_apertures);
	CHECK(!d.mem_cntl_low_byte_valid && d.mem_cntl_low_byte_value == 0);
	CHECK(d.xclk_cntl_valid_lanes == 0 && d.xclk_cntl == 0);
	CHECK(!d.ext_mem_cntl_valid && d.ext_mem_cntl_bus_value == 0);
	CHECK(d.sdram_mode_stage == 0 && d.sdram_mode_bus_value == 0);
	CHECK(d.config_cntl_low_stage == 0 && d.config_cntl_low_bus_value == 0);
	CHECK(d.crtc_pix_width_stage == 0 && d.crtc_pix_width_bus_value == 0);
	/* RRG-G04500-C reset is logical 0x04000000. The public MMIO API returns
	 * PCI bus order, hence 0x00000004 for a dword read. A first RMW must see
	 * this value rather than the generic all-ones census fallback. */
	static AtiRage128ProbeDevice crtc = {};
	AtiRage128ProbeInit(&crtc);
	CHECK(crtc.crtc_gen_cntl_latch == 0x04000000u && !crtc.crtc_gen_cntl_seen);
	CHECK(AtiRage128ProbeRead(&crtc, crtc.base + 0x0050u, 4) == 0x00000004u);
	AtiRage128ProbeWrite(&crtc, crtc.base + 0x0050u, 4, 0xffffffffu);
	CHECK(crtc.crtc_gen_cntl_latch == 0x070f0713u && crtc.crtc_gen_cntl_seen);
	CHECK(AtiRage128ProbeRead(&crtc, crtc.base + 0x0050u, 4) == 0x13070f07u);
	CHECK(d.dac_cntl_stage == 0 && d.dac_cntl_bus_value == 0);
	CHECK(!d.x_mpll_ref_div_valid && d.x_mpll_ref_div == 0);
	CHECK(!d.ppll_ref_div_writeback && !d.ppll_ref_div_latched &&
	      !d.ppll_ref_div_served && d.ppll_ref_div_bus_value == 0);
	/* Vendor-defined idle/reset status is little-endian on the PCI aperture.
	 * Narrow accesses stay unknown so one documented dword cannot imply more. */
	CHECK(ATI_RAGE128_BM_QUEUE_STATUS_RESET == 0x00802222u);
	static AtiRage128ProbeDevice bm = {};
	AtiRage128ProbeInit(&bm);
	CHECK(AtiRage128ProbeRead(&bm,
	                          bm.base + ATI_RAGE128_BM_QUEUE_STATUS,
	                          4) == 0x22228000u);
	CHECK(AtiRage128ProbeRead(&bm,
	                          bm.base + ATI_RAGE128_BM_QUEUE_STATUS,
	                          2) == 0xffffu);
	/* PM4_STAT is a dword-only idle snapshot: 192 free entries and no busy
	 * engines. The callback exposes PCI little-endian byte order. */
	CHECK(ATI_RAGE128_PM4_STAT_IDLE == 0x000000c0u);
	CHECK(AtiRage128ProbeRead(&bm, bm.base + ATI_RAGE128_PM4_STAT, 4) ==
	      0xc0000000u);
	CHECK(AtiRage128ProbeRead(&bm, bm.base + ATI_RAGE128_PM4_STAT, 2) ==
	      0xffffu);
	/* The unused GUI engine has all 64 queue entries free and no active bit.
	 * Keep this dword-only so one sourced snapshot does not imply byte lanes. */
	CHECK(ATI_RAGE128_GUI_STAT_IDLE == 0x00000040u);
	CHECK(AtiRage128ProbeRead(&bm, bm.base + ATI_RAGE128_GUI_STAT, 4) ==
	      0x40000000u);
	CHECK(AtiRage128ProbeRead(&bm, bm.base + ATI_RAGE128_GUI_STAT, 2) ==
	      0xffffu);
	/* PC_GUI_CTLSTAT reset is all idle. Narrow accesses remain census-only, and
	 * this value does not imply that any cache command was executed. */
	CHECK(AtiRage128ProbeRead(&bm,
	                          bm.base + ATI_RAGE128_PC_GUI_CTLSTAT,
	                          4) == 0x00000000u);
	CHECK(AtiRage128ProbeRead(&bm,
	                          bm.base + ATI_RAGE128_PC_GUI_CTLSTAT,
	                          1) == 0xffu);

	/* R100 scratch shadowing is the NDRV's completion path. Program the exact
	 * measured dword contract and verify that only enabled, swap-zero slots
	 * publish guest-authored values in little-endian memory. */
	/* This fixture drives the complete R100 command catalog and calls helpers
	 * with their own bounded IB arrays. Keep its large device outside main's
	 * already-heavy frame so adding bounded telemetry cannot turn a contract
	 * test into a host-stack failure before an assertion is evaluated. */
	static AtiRage128ProbeDevice scratch = {};
	static MockGuestMemory scratch_memory = {};
	scratch_memory.base = 0x10000000u;
	AtiRage128ProbeInit(&scratch);
	AtiRage128ProbeSetR100Identity(&scratch, true);
	CHECK(AtiRage128ProbeRead(&scratch, scratch.base + 0x172cu, 4) == 0);
	AtiRage128ProbeWrite(&scratch, scratch.base + 0x172cu, 4,
	                     pci_bus32(1u));
	CHECK(AtiRage128ProbeRead(&scratch, scratch.base + 0x172cu, 4) ==
	      pci_bus32(1u));
	AtiRage128ProbeBindR100ScratchWriteback(
	    &scratch, true, mock_device_write_le32, &scratch_memory);
	AtiRage128ProbeWrite(&scratch, scratch.base + 0x0774u, 4,
	                     pci_bus32(scratch_memory.base + 0x100u));
	AtiRage128ProbeWrite(&scratch, scratch.base + 0x0770u, 4,
	                     pci_bus32(3u));
	AtiRage128ProbeWrite(&scratch, scratch.base + 0x15e0u, 4,
	                     pci_bus32(0x22d6f921u));
	CHECK(scratch.r100_scratch_writebacks == 1 &&
	      scratch.r100_scratch_writeback_failures == 0);
	uint32_t shadow_value = 0;
	CHECK(mock_read_le32(&scratch_memory, scratch_memory.base + 0x100u,
	                     &shadow_value));
	CHECK(shadow_value == 0x22d6f921u);
	AtiRage128ProbeWrite(&scratch, scratch.base + 0x15e8u, 4,
	                     pci_bus32(0x12345678u));
	CHECK(scratch.r100_scratch_writebacks == 1);
	AtiRage128ProbeWrite(&scratch, scratch.base + 0x0770u, 4,
	                     pci_bus32(0x00010003u));
	AtiRage128ProbeWrite(&scratch, scratch.base + 0x15e4u, 4,
	                     pci_bus32(0x89abcdefu));
	CHECK(scratch.r100_scratch_writebacks == 1);
	/* The Mac NDRV's reached queue emits an IB launch followed by a two-dword
	 * scratch fence. Execute only the source-backed flush/wait IB and verify the
	 * later guest-authored fence, rather than the earlier direct seed, reaches
	 * the shadow. */
	AtiRage128ProbeWrite(&scratch, scratch.base + 0x0770u, 4,
	                     pci_bus32(3u));
	mock_write_le32(&scratch_memory, scratch_memory.base + 4u,
	                (scratch_memory.base + 0x1000u) | 1u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x1000u,
	                0x000005c5u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x1004u,
	                0x00000005u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x1008u,
	                0x000005c8u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x100cu,
	                0x00070000u);
	AtiRage128ProbeBindR100CP(&scratch, true, mock_read_le32,
	                          &scratch_memory, mock_gart_base,
	                          &scratch_memory, NULL, NULL, NULL, NULL,
	                          NULL, NULL);
	const uint32_t cp_words[] = {
		0x000101ceu, 0x00001000u, 0x00000004u,
		0x00010578u, 0x1ca902e7u, 0x00000000u
	};
	for (unsigned i = 0; i < sizeof(cp_words) / sizeof(cp_words[0]); ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(cp_words[i]));
	uint32_t completed = 0;
	CHECK(mock_read_le32(&scratch_memory, scratch_memory.base + 0x100u,
	                     &completed));
	CHECK(completed == 0x1ca902e7u);
	CHECK(scratch.r100_cp_launches == 1 && scratch.r100_cp_completed == 1 &&
	      scratch.r100_cp_failures == 0);

	/* The live allocator first maps a zero-filled 0x20c IB, then an equally
	 * sized HOSTDATA IB. Observation must follow the later launch rather than
	 * treating equal size as evidence that the first capture remains current. */
	const uint32_t capture_words = 0x20cu;
	const uint32_t zero_gpu = 0x00002000u;
	const uint32_t known_gpu = 0x00003000u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 8u,
	                (scratch_memory.base + 0x2000u) | 1u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 12u,
	                (scratch_memory.base + 0x3000u) | 1u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3000u,
	                0x000005b3u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3004u,
	                0x7fff7fffu);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3008u,
	                0xc2089400u);
	const uint32_t capture_submissions[] = {
		0x000101ceu, zero_gpu, capture_words,
		0x000101ceu, known_gpu, capture_words
	};
	for (unsigned i = 0;
	     i < sizeof(capture_submissions) / sizeof(capture_submissions[0]); ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(capture_submissions[i]));
	CHECK(scratch.r100_cp_last_ib_count == capture_words &&
	      scratch.r100_cp_last_ib_base == known_gpu &&
	      scratch.r100_cp_last_ib_launch == 3u);
	CHECK(scratch.r100_cp_last_ib[0] == 0x000005b3u &&
	      scratch.r100_cp_last_ib[1] == 0x7fff7fffu &&
	      scratch.r100_cp_last_ib[2] == 0xc2089400u);

	/* The only executable R100 HOSTDATA form is the X.Org-described 32x32
	 * ARGB1555 cursor upload. A positive control proves the callback fires with
	 * the MC-relative destination; a one-field mutation and sink rejection prove
	 * neither partial packet can authorize its following scratch fence. */
	MockR100Hostdata r100_upload = {};
	r100_upload.accept = true;
	MockR100Paint r100_paint = {};
	r100_paint.accept = true;
	MockR100Mono r100_mono = {};
	r100_mono.accept = true;
	AtiRage128ProbeBindR100CP(&scratch, true, mock_read_le32,
	                          &scratch_memory, mock_gart_base,
	                          &scratch_memory, mock_r100_hostdata15,
	                          &r100_upload, mock_r100_paint15, &r100_paint,
	                          mock_r100_mono15, &r100_mono);
	AtiRage128ProbeWrite(&scratch, scratch.base + 0x172cu, 4, pci_bus32(1u));
	const uint32_t endian_ib[] = {
		0x00000574u, 1u, 0x00000575u, 1u
	};
	for (unsigned i = 0; i < 4u; ++i)
		mock_write_le32(&scratch_memory, scratch_memory.base + 0x3000u + i * 4u,
		                endian_ib[i]);
	const uint32_t endian_submit[] = { 0x000101ceu, known_gpu, 4u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(endian_submit[i]));
	/* An unsupported draw may follow valid Type-0 prefixes in one guest IB.
	 * Rejection must preserve all prior latches rather than leaking the prefix
	 * and poisoning the next independently submitted paint. */
	static const uint32_t rejected_state_ib[] = {
		0x000005cbu, 0u, 0x00010574u, 0u, 0u, 0xc0000000u
	};
	for (unsigned i = 0; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, rejected_state_ib[i]);
	const uint32_t rejected_state_submit[] = { 0x000101ceu, known_gpu, 6u };
	AtiRage128ProbeDevice rejected_state_cp = scratch;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&rejected_state_cp,
		    rejected_state_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                    : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(rejected_state_submit[i]));
	CHECK(rejected_state_cp.r100_cp_last_fail == 3u &&
	      rejected_state_cp.r100_rbbm_guicntl == 1u &&
	      rejected_state_cp.r100_dp_dst_endian == 1u &&
	      rejected_state_cp.r100_dp_src_endian == 1u);
	AtiRage128ProbeDevice mono_cp = scratch;
	/* The mono packet brackets GUI_CNTL itself. Starting at zero proves the
	 * executor is not accidentally relying on state left by an earlier packet.
	 * Use a device copy so these submissions cannot rewrite the fixed ledger. */
	AtiRage128ProbeWrite(&mono_cp, mono_cp.base + 0x172cu, 4, pci_bus32(0u));
	static const uint32_t mono_prefix[12] = {
		0x000005cbu, 0x00000000u, 0xc0289400u, 0x53cc03fau,
		0x00607fecu, 0x00000000u, 0x00200020u, 0xffffffffu,
		0x00000000u, 0x00000000u, 0x00200020u, 0x00000020u
	};
	for (unsigned i = 0; i < 12u; ++i)
		mock_write_le32(&scratch_memory,
		                scratch_memory.base + 0x3000u + i * 4u,
		                mono_prefix[i]);
	for (unsigned row = 0; row < 32u; ++row)
		mock_write_le32(&scratch_memory,
		                scratch_memory.base + 0x3030u + row * 4u,
		                row == 0u ? 0x80000000u :
		                row == 31u ? 0x00000001u : 0u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x30b0u,
	                0x000005cbu);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x30b4u, 1u);
	const uint32_t mono_submit[] = {
		0x000101ceu, known_gpu, ATI_R100_CP_IB46_WORDS
	};
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&mono_cp,
		    mono_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono_submit[i]));
	CHECK(r100_mono.calls == 1u && r100_mono.offset == 0x01ffb000u &&
	      r100_mono.pitch == 64u && r100_mono.x == 0u && r100_mono.y == 0u &&
	      r100_mono.width == 32u && r100_mono.height == 32u &&
	      r100_mono.rows == 32u && r100_mono.first == 0x80000000u &&
	      r100_mono.last == 0x00000001u &&
	      r100_mono.foreground == 0xffffu && r100_mono.background == 0u &&
	      r100_mono.host_swap == 0u && r100_mono.dst_endian == 1u &&
	      mono_cp.r100_rbbm_guicntl == 1u && mono_cp.r100_cp_last_fail == 0u);
	AtiRage128ProbeWrite(&mono_cp, mono_cp.base + 0x172cu, 4, pci_bus32(0u));
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x30b0u,
	                0x000005cau);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&mono_cp,
		    mono_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono_submit[i]));
	CHECK(r100_mono.calls == 1u && mono_cp.r100_cp_last_fail == 9u &&
	      mono_cp.r100_rbbm_guicntl == 0u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x30b0u,
	                0x000005cbu);
	r100_mono.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&mono_cp,
		    mono_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono_submit[i]));
	CHECK(r100_mono.calls == 2u && mono_cp.r100_cp_last_fail == 9u &&
	      mono_cp.r100_rbbm_guicntl == 0u);
	r100_mono.accept = true;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&mono_cp,
		    mono_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono_submit[i]));
	CHECK(r100_mono.calls == 3u && mono_cp.r100_rbbm_guicntl == 1u);
	const uint32_t mono_followup_paint_ib[] = {
		0xc0049100u, 0x52f033d2u, 0x05200020u,
		0x12341234u, 0x00010001u, 0x00020002u
	};
	for (unsigned i = 0; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		                scratch_memory.base + 0x3000u + i * 4u,
		                mono_followup_paint_ib[i]);
	const uint32_t mono_followup_paint_submit[] = {
		0x000101ceu, known_gpu, 6u
	};
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&mono_cp,
		    mono_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono_followup_paint_submit[i]));
	CHECK(r100_paint.calls == 1u &&
	      mono_cp.r100_paint_reject_count[ATI_R100_PAINT_REJECT_STATE] == 0u);
	r100_paint.calls = 0u;
	static const uint32_t host_fixed[9] = {
		0x13cc33fau, 0x00607fecu, 0u, 0x00200020u, 0u,
		0u, 0u, 0x00200020u, 0x00000200u
	};
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3000u,
	                0x000005b3u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3004u,
	                0x7fff7fffu);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3008u,
	                0xc2089400u);
	for (unsigned i = 0; i < 9u; ++i)
		mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu + i * 4u,
		                host_fixed[i]);
	for (unsigned i = 0; i < 512u; ++i)
		mock_write_le32(&scratch_memory, scratch_memory.base + 0x3030u + i * 4u,
		                0x10000000u + i);
	const uint32_t host_submit[] = { 0x000101ceu, known_gpu, 524u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(host_submit[i]));
	CHECK(r100_upload.calls == 1u && r100_upload.offset == 0x01ffb000u &&
	      r100_upload.pitch == 64u && r100_upload.width == 32u &&
	      r100_upload.height == 32u && r100_upload.words == 512u &&
	      r100_upload.mask == 0x7fff7fffu && r100_upload.host_swap == 1u &&
	      r100_upload.dst_endian == 1u && r100_upload.first == 0x10000000u &&
	      r100_upload.last == 0x100001ffu);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3010u, 31u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(host_submit[i]));
	CHECK(r100_upload.calls == 1u && scratch.r100_cp_last_fail == 7u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3010u,
	                0x00607fecu);
	r100_upload.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(host_submit[i]));
	CHECK(r100_upload.calls == 2u && scratch.r100_cp_last_fail == 7u);

	/* Leave this GPU page unmapped: the bounded launch ledger must distinguish
	 * a translation failure from the earlier successfully fetched zero page. */
	const uint32_t failed_submit[] = { 0x000101ceu, 0x00004000u, 4u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(failed_submit[i]));
	CHECK(scratch.r100_cp_launch_trace_count == 8u &&
	      scratch.r100_cp_launch_trace_dropped == 0u);
	CHECK(scratch.r100_cp_launch_trace_seq[1] == 2u &&
	      scratch.r100_cp_launch_trace_base[1] == zero_gpu &&
	      scratch.r100_cp_launch_trace_size[1] == capture_words &&
	      scratch.r100_cp_launch_trace_fetch[1] == 1u &&
	      scratch.r100_cp_launch_trace_prefix_count[1] == 16u &&
	      scratch.r100_cp_launch_trace_prefix[1][0] == 0u);
	CHECK(scratch.r100_cp_launch_trace_seq[2] == 3u &&
	      scratch.r100_cp_launch_trace_base[2] == known_gpu &&
	      scratch.r100_cp_launch_trace_fetch[2] == 1u &&
	      scratch.r100_cp_launch_trace_prefix[2][0] == 0x000005b3u &&
	      scratch.r100_cp_launch_trace_prefix[2][2] == 0xc2089400u);
	CHECK(scratch.r100_cp_launch_trace_seq[7] == 8u &&
	      scratch.r100_cp_launch_trace_base[7] == 0x00004000u &&
	      scratch.r100_cp_launch_trace_fetch[7] == 2u &&
	      scratch.r100_cp_launch_trace_prefix_count[7] == 0u);
	char cp_stats[16384];
	CHECK(AtiRage128ProbeFormatStats(&scratch, cp_stats, sizeof(cp_stats)));
	CHECK(strstr(cp_stats,
	      "2@00002000/524=ok:00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000;") != NULL);
	CHECK(strstr(cp_stats,
	      "3@00003000/524=ok:000005b3,7fff7fff,c2089400,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000,00000000;") != NULL);
	CHECK(strstr(cp_stats, "8@00004000/4=fail} dropped=0") != NULL);

	/* The launch snapshot must preserve both PTEs when an IB crosses a page
	 * boundary; non-contiguous physical pages deliberately prevent run folding.
	 * This is observer evidence only, so the four-word flush/wait remains the
	 * same independently licensed executor positive control. */
	mock_write_le32(&scratch_memory, scratch_memory.base + 4u,
	                (scratch_memory.base + 0x2000u) | 1u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 8u,
	                (scratch_memory.base + 0x1000u) | 1u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x2ffcu,
	                0x000005c5u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x1000u,
	                0x00000005u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x1004u,
	                0x000005c8u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x1008u,
	                0x00070000u);
	const uint32_t crossing_submit[] = { 0x000101ceu, 0x00001ffcu, 4u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(crossing_submit[i]));
	CHECK(scratch.r100_cp_launch_trace_gart_source[8] == 2u &&
	      scratch.r100_cp_launch_trace_gart_base[8] == scratch_memory.base &&
	      scratch.r100_cp_launch_trace_gart_runs[8] == 2u &&
	      scratch.r100_cp_launch_trace_run_gpu[8][0] == 0x00001000u &&
	      scratch.r100_cp_launch_trace_run_pte[8][0] ==
	          ((scratch_memory.base + 0x2000u) | 1u) &&
	      scratch.r100_cp_launch_trace_run_gpu[8][1] == 0x00002000u &&
	      scratch.r100_cp_launch_trace_run_pte[8][1] ==
	          ((scratch_memory.base + 0x1000u) | 1u) &&
	      scratch.r100_cp_launch_trace_gart_dropped[8] == 0u);
	CHECK(scratch.r100_cp_launch_trace_edges[8] == 3u &&
	      scratch.r100_cp_launch_trace_first[8] == 0x000005c5u &&
	      scratch.r100_cp_launch_trace_last[8] == 0x00070000u);

	/* BASE low bits and BUFSZ high bits are reserved in the M6 register guide.
	 * Assert that telemetry exposes the raw/masked distinction while execution
	 * still receives the raw values and rejects this deliberately malformed IB. */
	const uint32_t masked_submit[] = {
		0x000101ceu, 0x00003003u, 0xff800004u
	};
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(masked_submit[i]));
	CHECK(scratch.r100_cp_launch_trace_base[9] == 0x00003003u &&
	      scratch.r100_cp_launch_trace_size[9] == 0xff800004u &&
	      scratch.r100_cp_launch_trace_masked_base[9] == 0u &&
	      scratch.r100_cp_launch_trace_masked_size[9] == 0u &&
	      scratch.r100_cp_launch_trace_fetch[9] == 0u &&
	      scratch.r100_cp_launch_trace_edges[9] == 0u);
	CHECK(AtiRage128ProbeFormatStats(&scratch, cp_stats, sizeof(cp_stats)));
	CHECK(strstr(cp_stats,
	      "9@00001ffc/4>00001ffc/4 g=a:10000000 runs=[00001000:10002001>10002000/1,00002000:10001001>10001000/1] +0 edge=000005c5/00070000") != NULL);
	CHECK(strstr(cp_stats, "10@00003003/4286578692") != NULL);

	/* One complete size-46 opcode-94 launch is retained for grammar work but
	 * remains unsupported. Its following two scratch writes may raise the legacy
	 * failure total; the rejection census must still describe one failed IB. */
	static AtiRage128ProbeDevice catalog_cp = {};
	MockGuestMemory catalog_memory = {};
	catalog_memory.base = 0x13000000u;
	AtiRage128ProbeInit(&catalog_cp);
	AtiRage128ProbeSetR100Identity(&catalog_cp, true);
	AtiRage128ProbeBindR100ScratchWriteback(
	    &catalog_cp, true, mock_device_write_le32, &catalog_memory);
	AtiRage128ProbeBindR100CP(&catalog_cp, true, mock_read_le32,
	                          &catalog_memory, mock_gart_base,
	                          &catalog_memory, NULL, NULL, NULL, NULL,
	                          NULL, NULL);
	mock_write_le32(&catalog_memory, catalog_memory.base + 20u,
	                (catalog_memory.base + 0x1000u) | 1u);
	uint32_t ib46[ATI_R100_CP_IB46_WORDS] = {};
	ib46[0] = 0x000005c5u;
	ib46[1] = 0x00000005u;
	ib46[2] = 0xc0289400u;
	ib46[ATI_R100_CP_IB46_WORDS - 1u] = 0xfeed0045u;
	for (unsigned i = 0; i < ATI_R100_CP_IB46_WORDS; ++i)
		mock_write_le32(&catalog_memory,
		                catalog_memory.base + 0x1000u + i * 4u, ib46[i]);
	const uint32_t catalog_submit[] = {
		0x000101ceu, 0x00005000u, ATI_R100_CP_IB46_WORDS,
		0x00010578u, 0x11111111u, 0x22222222u
	};
	for (unsigned i = 0; i < sizeof(catalog_submit) / sizeof(catalog_submit[0]); ++i)
		AtiRage128ProbeWrite(&catalog_cp,
		    catalog_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                               : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(catalog_submit[i]));
	CHECK(catalog_cp.r100_cp_ib46_valid &&
	      catalog_cp.r100_cp_ib46_count == ATI_R100_CP_IB46_WORDS &&
	      catalog_cp.r100_cp_ib46[2] == 0xc0289400u &&
	      catalog_cp.r100_cp_ib46[45] == 0xfeed0045u);
	CHECK(catalog_cp.r100_cp_launches == 1u &&
	      catalog_cp.r100_cp_completed == 0u &&
	      catalog_cp.r100_cp_failures == 3u &&
	      catalog_cp.r100_cp_reject_total == 1u &&
	      catalog_cp.r100_cp_reject_overflow == 0u &&
	      catalog_cp.r100_cp_reject[0].last_fail == 9u &&
	      catalog_cp.r100_cp_reject[0].ib_size == ATI_R100_CP_IB46_WORDS &&
	      catalog_cp.r100_cp_reject[0].header == 0xc0289400u &&
	      catalog_cp.r100_cp_reject[0].cursor == 2u &&
	      catalog_cp.r100_cp_reject[0].count == 1u &&
	      catalog_cp.r100_cp_reject[0].prefix_count == 16u &&
	      catalog_cp.r100_cp_reject[0].prefix[0] == 0x000005c5u &&
	      catalog_cp.r100_cp_reject[0].prefix[2] == 0xc0289400u &&
	      catalog_cp.r100_cp_reject[0].prefix[15] == 0x00000000u &&
	      catalog_cp.r100_cp_reject[0].rbbm_guicntl == 0u &&
	      catalog_cp.r100_cp_reject[0].dp_src_endian == 0u &&
	      catalog_cp.r100_cp_reject[0].dp_dst_endian == 0u &&
	      catalog_cp.r100_cp_reject[0].first_seq == 1u &&
	      catalog_cp.r100_cp_reject[0].last_seq == 1u);
	CHECK(AtiRage128ProbeFormatStats(&catalog_cp, cp_stats, sizeof(cp_stats)));
	CHECK(strstr(cp_stats,
	      "r100_ib_rejects={9/46/c0289400@2:1@1-1/00000000/00000000/00000000/p16[000005c5,00000005,c0289400") != NULL &&
	      strstr(cp_stats, ",00000000]} total=1 overflow=0") != NULL);
	AtiRage128ProbeDevice repeated_reject_cp = catalog_cp;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&repeated_reject_cp,
		    repeated_reject_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(catalog_submit[i]));
	CHECK(repeated_reject_cp.r100_cp_reject[0].count == 2u &&
	      repeated_reject_cp.r100_cp_reject[0].first_seq == 1u &&
	      repeated_reject_cp.r100_cp_reject[0].last_seq == 2u &&
	      AtiRage128ProbeFormatStats(
	          &repeated_reject_cp, cp_stats, sizeof(cp_stats)) &&
	      strstr(cp_stats,
	          "r100_ib_rejects={9/46/c0289400@2:2@1-2/") != NULL);
	CHECK(strstr(cp_stats, "r100_ib46=1/46:000005c5,00000005,c0289400") != NULL &&
	      strstr(cp_stats, ",feed0045 r100_ib42=0/0/0") != NULL);

	/* Capture complete later packet families before the queue page is reused.
	 * They remain rejected: retaining every word is evidence, not execution. */
	const uint64_t catalog_failures_before = catalog_cp.r100_cp_failures;
	uint32_t ib42[ATI_R100_CP_IB42_WORDS] = {};
	ib42[0] = 0xc0289400u;
	ib42[ATI_R100_CP_IB42_WORDS - 1u] = 0x42000029u;
	for (unsigned i = 0; i < ATI_R100_CP_IB42_WORDS; ++i)
		mock_write_le32(&catalog_memory,
		                catalog_memory.base + 0x1000u + i * 4u, ib42[i]);
	const uint32_t submit42[] = {
		0x000101ceu, 0x00005000u, ATI_R100_CP_IB42_WORDS
	};
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&catalog_cp,
		    catalog_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                               : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(submit42[i]));
	uint32_t ib18[ATI_R100_CP_IB18_WORDS] = {};
	ib18[0] = 0xc0049a00u;
	ib18[ATI_R100_CP_IB18_WORDS - 1u] = 0x18000011u;
	for (unsigned i = 0; i < ATI_R100_CP_IB18_WORDS; ++i)
		mock_write_le32(&catalog_memory,
		                catalog_memory.base + 0x1000u + i * 4u, ib18[i]);
	const uint32_t submit18[] = {
		0x000101ceu, 0x00005000u, ATI_R100_CP_IB18_WORDS
	};
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&catalog_cp,
		    catalog_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                               : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(submit18[i]));
	uint32_t ib102[ATI_R100_CP_IB102_WORDS] = {};
	ib102[0] = 0xc0049a00u;
	ib102[ATI_R100_CP_IB102_WORDS - 1u] = 0x66000065u;
	for (unsigned i = 0; i < ATI_R100_CP_IB102_WORDS; ++i)
		mock_write_le32(&catalog_memory,
		                catalog_memory.base + 0x1000u + i * 4u, ib102[i]);
	const uint32_t submit102[] = {
		0x000101ceu, 0x00005000u, ATI_R100_CP_IB102_WORDS
	};
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&catalog_cp,
		    catalog_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                               : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(submit102[i]));
	CHECK(catalog_cp.r100_cp_ib42_valid && catalog_cp.r100_cp_ib42_count == 42u &&
	      catalog_cp.r100_cp_ib42_seen == 1u &&
	      catalog_cp.r100_cp_ib42_different == 0u &&
	      catalog_cp.r100_cp_ib42[41] == 0x42000029u);
	CHECK(catalog_cp.r100_cp_ib18_valid && catalog_cp.r100_cp_ib18_count == 18u &&
	      catalog_cp.r100_cp_ib18_seen == 1u &&
	      catalog_cp.r100_cp_ib18_different == 0u &&
	      catalog_cp.r100_cp_ib18[17] == 0x18000011u);
	CHECK(catalog_cp.r100_cp_ib102_valid && catalog_cp.r100_cp_ib102_count == 102u &&
	      catalog_cp.r100_cp_ib102_seen == 1u &&
	      catalog_cp.r100_cp_ib102_different == 0u &&
	      catalog_cp.r100_cp_ib102[101] == 0x66000065u);
	CHECK(catalog_cp.r100_cp_completed == 0u &&
	      catalog_cp.r100_cp_failures == catalog_failures_before + 3u);
	CHECK(AtiRage128ProbeFormatStats(&catalog_cp, cp_stats, sizeof(cp_stats)));
	CHECK(strstr(cp_stats, "r100_ib42=1/1/0:c0289400") != NULL &&
	      strstr(cp_stats, ",42000029 r100_ib18=1/1/0:c0049a00") != NULL &&
	      strstr(cp_stats, ",18000011 r100_ib102=1/1/0:c0049a00") != NULL &&
	      strstr(cp_stats, ",66000065 r100_ib8=0/0/0/00000000/00000000/00000000 r100_ib522=0/0/0") != NULL);

	/* These two rejected families were previously visible only as a size and a
	 * cursor/header tuple. Capture identical reuse and one changed body while
	 * proving that evidence collection neither executes pixels nor completes a
	 * guest fence. */
	const uint64_t catalog_completion_before_new = catalog_cp.r100_cp_completed;
	const uint64_t catalog_failures_before_new = catalog_cp.r100_cp_failures;
	uint32_t ib8[ATI_R100_CP_IB8_WORDS] = {
		0xc0069a00u, 0x52f033d2u, 0x05200020u, 0u,
		0x00000000u, 0x00010001u, 0x00020002u, 0x00010001u
	};
	const uint32_t submit8[] = {
		0x000101ceu, 0x00005000u, ATI_R100_CP_IB8_WORDS
	};
	for (unsigned pass = 0; pass < 3u; ++pass) {
		if (pass == 2u)
			ib8[7] = 0x00020001u;
		for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
			mock_write_le32(&catalog_memory,
			    catalog_memory.base + 0x1000u + i * 4u, ib8[i]);
		for (unsigned i = 0; i < 3u; ++i)
			AtiRage128ProbeWrite(&catalog_cp,
			    catalog_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
			                               : ATI_RAGE128_PM4_FIFO_LO),
			    4, pci_bus32(submit8[i]));
	}
	uint32_t ib522[ATI_R100_CP_IB522_WORDS] = {};
	ib522[0] = 0x000005b3u;
	ib522[1] = 0x7fff7fffu;
	ib522[2] = 0xc2069400u;
	ib522[ATI_R100_CP_IB522_WORDS - 1u] = 0x52200209u;
	const uint32_t submit522[] = {
		0x000101ceu, 0x00005000u, ATI_R100_CP_IB522_WORDS
	};
	for (unsigned pass = 0; pass < 3u; ++pass) {
		if (pass == 2u)
			ib522[ATI_R100_CP_IB522_WORDS - 1u] = 0x52210209u;
		for (unsigned i = 0; i < ATI_R100_CP_IB522_WORDS; ++i)
			mock_write_le32(&catalog_memory,
			    catalog_memory.base + 0x1000u + i * 4u, ib522[i]);
		for (unsigned i = 0; i < 3u; ++i)
			AtiRage128ProbeWrite(&catalog_cp,
			    catalog_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
			                               : ATI_RAGE128_PM4_FIFO_LO),
			    4, pci_bus32(submit522[i]));
	}
	CHECK(catalog_cp.r100_cp_ib8_valid && catalog_cp.r100_cp_ib8_count == 8u &&
	      catalog_cp.r100_cp_ib8_seen == 3u &&
	      catalog_cp.r100_cp_ib8_different == 1u &&
	      catalog_cp.r100_cp_ib8[7] == 0x00010001u &&
	      catalog_cp.r100_cp_ib8_guicntl == 0u &&
	      catalog_cp.r100_cp_ib8_src_endian == 0u &&
	      catalog_cp.r100_cp_ib8_dst_endian == 0u);
	CHECK(catalog_cp.r100_cp_ib522_valid &&
	      catalog_cp.r100_cp_ib522_count == ATI_R100_CP_IB522_WORDS &&
	      catalog_cp.r100_cp_ib522_seen == 3u &&
	      catalog_cp.r100_cp_ib522_different == 1u &&
	      catalog_cp.r100_cp_ib522[2] == 0xc2069400u &&
	      catalog_cp.r100_cp_ib522[521] == 0x52200209u);
	CHECK(catalog_cp.r100_cp_completed == catalog_completion_before_new &&
	      catalog_cp.r100_cp_failures == catalog_failures_before_new + 6u &&
	      catalog_cp.r100_bulk_hostdata_completed == 0u);
	CHECK(AtiRage128ProbeFormatStats(&catalog_cp, cp_stats, sizeof(cp_stats)));
	CHECK(strstr(cp_stats,
	      "r100_ib8=1/3/1/00000000/00000000/00000000:c0069a00") != NULL &&
	      strstr(cp_stats, ",00010001 r100_ib522=1/3/1:000005b3,7fff7fff,c2069400") != NULL &&
	      strstr(cp_stats, ",52200209 r100_ib_launches=") != NULL);

	/* State-2 residual paints are distinct 32-bpp bodies. Capture their complete
	 * first IBs without feeding the 15-bpp executor; near matches in either the
	 * command body or latch tuple prove this observer's gate is live. */
	uint32_t s2paint18[ATI_R100_CP_IB18_WORDS] = {};
	for (unsigned i = 0; i < 3u; ++i) {
		s2paint18[i * 6u] = 0xc0049a00u;
		s2paint18[i * 6u + 1u] = 0x52f036d2u;
		s2paint18[i * 6u + 2u] = 0x0a200020u;
		s2paint18[i * 6u + 4u] = (i << 16) | i;
		s2paint18[i * 6u + 5u] = 0x00010001u;
	}
	uint32_t s2paint102[ATI_R100_CP_IB102_WORDS] = {};
	for (unsigned i = 0; i < 17u; ++i) {
		s2paint102[i * 6u] = 0xc0049a00u;
		s2paint102[i * 6u + 1u] = 0x52f036d2u;
		s2paint102[i * 6u + 2u] = 0x0a200020u;
		s2paint102[i * 6u + 4u] = (i << 16) | i;
		s2paint102[i * 6u + 5u] = 0x00010001u;
	}
	catalog_cp.r100_rbbm_guicntl = 2u;
	catalog_cp.r100_dp_src_endian = 2u;
	catalog_cp.r100_dp_dst_endian = 2u;
	const uint64_t s2_completion_before = catalog_cp.r100_cp_completed;
	for (unsigned i = 0; i < ATI_R100_CP_IB18_WORDS; ++i)
		mock_write_le32(&catalog_memory,
		    catalog_memory.base + 0x1000u + i * 4u, s2paint18[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&catalog_cp,
		    catalog_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                               : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(submit18[i]));
	s2paint18[4] = 0x00090009u;
	for (unsigned i = 0; i < ATI_R100_CP_IB18_WORDS; ++i)
		mock_write_le32(&catalog_memory,
		    catalog_memory.base + 0x1000u + i * 4u, s2paint18[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&catalog_cp,
		    catalog_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                               : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(submit18[i]));
	s2paint18[1] = 0x52f036d3u;
	for (unsigned i = 0; i < ATI_R100_CP_IB18_WORDS; ++i)
		mock_write_le32(&catalog_memory,
		    catalog_memory.base + 0x1000u + i * 4u, s2paint18[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&catalog_cp,
		    catalog_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                               : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(submit18[i]));
	s2paint18[1] = 0x52f036d2u;
	catalog_cp.r100_dp_src_endian = 1u;
	for (unsigned i = 0; i < ATI_R100_CP_IB18_WORDS; ++i)
		mock_write_le32(&catalog_memory,
		    catalog_memory.base + 0x1000u + i * 4u, s2paint18[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&catalog_cp,
		    catalog_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                               : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(submit18[i]));
	catalog_cp.r100_dp_src_endian = 2u;
	for (unsigned i = 0; i < ATI_R100_CP_IB102_WORDS; ++i)
		mock_write_le32(&catalog_memory,
		    catalog_memory.base + 0x1000u + i * 4u, s2paint102[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&catalog_cp,
		    catalog_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                               : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(submit102[i]));
	CHECK(catalog_cp.r100_cp_s2_paint18_valid &&
	      catalog_cp.r100_cp_s2_paint18_seen == 2u &&
	      catalog_cp.r100_cp_s2_paint18_different == 1u &&
	      catalog_cp.r100_cp_s2_paint18[0] == 0xc0049a00u &&
	      catalog_cp.r100_cp_s2_paint18[17] == 0x00010001u &&
	      catalog_cp.r100_cp_s2_paint18_guicntl == 2u &&
	      catalog_cp.r100_cp_s2_paint18_src_endian == 2u &&
	      catalog_cp.r100_cp_s2_paint18_dst_endian == 2u);
	CHECK(catalog_cp.r100_cp_s2_paint102_valid &&
	      catalog_cp.r100_cp_s2_paint102_seen == 1u &&
	      catalog_cp.r100_cp_s2_paint102_different == 0u &&
	      catalog_cp.r100_cp_s2_paint102[0] == 0xc0049a00u &&
	      catalog_cp.r100_cp_s2_paint102[101] == 0x00010001u &&
	      catalog_cp.r100_cp_completed == s2_completion_before);
	CHECK(AtiRage128ProbeFormatStats(&catalog_cp, cp_stats, sizeof(cp_stats)));
	CHECK(strstr(cp_stats,
	      "r100_s2paint18=1/2/1/00000002/00000002/00000002:c0049a00,52f036d2,0a200020") != NULL &&
	      strstr(cp_stats,
	      "r100_s2paint102=1/1/0/00000002/00000002/00000002:c0049a00,52f036d2,0a200020") != NULL &&
	      strstr(cp_stats, ",00010001 cursor=") != NULL);

	/* Sixty-four distinct rejected keys fit without overflow; the sixty-fifth
	 * proves the counter is live. Each one-word truncation has a completed
	 * one-word prefix but cannot execute or author a completion fence. */
	AtiRage128ProbeDevice reject_capacity = catalog_cp;
	AtiRage128ProbeReset(&reject_capacity);
	const uint32_t submit_one[] = { 0x000101ceu, 0x00005000u, 1u };
	for (unsigned family = 0; family < ATI_R100_CP_REJECT_SLOTS + 1u; ++family) {
		mock_write_le32(&catalog_memory, catalog_memory.base + 0x1000u,
		                0xc0008000u + family);
		for (unsigned i = 0; i < 3u; ++i)
			AtiRage128ProbeWrite(&reject_capacity,
			    reject_capacity.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
			                                     : ATI_RAGE128_PM4_FIFO_LO),
			    4, pci_bus32(submit_one[i]));
		if (family + 1u == ATI_R100_CP_REJECT_SLOTS)
			CHECK(reject_capacity.r100_cp_reject_total ==
			          ATI_R100_CP_REJECT_SLOTS &&
			      reject_capacity.r100_cp_reject_overflow == 0u);
	}
	CHECK(reject_capacity.r100_cp_reject_total ==
	          ATI_R100_CP_REJECT_SLOTS + 1u &&
	      reject_capacity.r100_cp_reject_overflow == 1u &&
	      reject_capacity.r100_cp_reject[0].prefix_count == 1u &&
	      reject_capacity.r100_cp_reject[0].prefix[0] == 0xc0008000u &&
	      reject_capacity.r100_cp_completed == 0u);

	/* A 1025-word declaration crosses two deliberately noncontiguous physical
	 * pages. Fingerprinting must follow GART translation yet remain fail1 with no
	 * packet execution or completion. */
	static AtiRage128ProbeDevice oversize_cp = {};
	MockGuestMemory oversize_memory = {};
	oversize_memory.base = 0x14000000u;
	AtiRage128ProbeInit(&oversize_cp);
	AtiRage128ProbeSetR100Identity(&oversize_cp, true);
	AtiRage128ProbeBindR100CP(&oversize_cp, true, mock_read_le32,
	                          &oversize_memory, mock_gart_base,
	                          &oversize_memory, NULL, NULL, NULL, NULL,
	                          NULL, NULL);
	MockR100BulkHostdata bulk = {};
	bulk.accept = true;
	AtiRage128ProbeBindR100BulkHostdata(&oversize_cp,
	                                   mock_r100_bulk_hostdata, &bulk);
	mock_write_le32(&oversize_memory, oversize_memory.base + 6u * 4u,
	                (oversize_memory.base + 0x3000u) | 1u);
	mock_write_le32(&oversize_memory, oversize_memory.base + 7u * 4u,
	                (oversize_memory.base + 0x1000u) | 1u);
	mock_write_le32(&oversize_memory, oversize_memory.base + 8u * 4u,
	                (oversize_memory.base + 0x2000u) | 1u);
	uint64_t expected_hash = 14695981039346656037ull;
	for (uint32_t i = 0; i < 1025u; ++i) {
		const uint32_t word = 0xabc00000u + i;
		const uint32_t phys = i < 1024u
		    ? oversize_memory.base + 0x3000u + i * 4u
		    : oversize_memory.base + 0x1000u;
		mock_write_le32(&oversize_memory, phys, word);
		expected_hash ^= word;
		expected_hash *= 1099511628211ull;
	}
	const uint32_t oversize_submit[] = { 0x000101ceu, 0x00006000u, 1025u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(oversize_submit[i]));
	CHECK(oversize_cp.r100_cp_oversize[0].count == 1u &&
	      oversize_cp.r100_cp_oversize[0].fetch_ok == 1u &&
	      oversize_cp.r100_cp_oversize[0].fetch_fail == 0u &&
	      oversize_cp.r100_cp_oversize[0].prefix_count == 16u &&
	      oversize_cp.r100_cp_oversize[0].suffix_count == 16u &&
	      oversize_cp.r100_cp_oversize[0].prefix[0] == 0xabc00000u &&
	      oversize_cp.r100_cp_oversize[0].prefix[15] == 0xabc0000fu &&
	      oversize_cp.r100_cp_oversize[0].suffix[0] == 0xabc003f1u &&
	      oversize_cp.r100_cp_oversize[0].suffix[15] == 0xabc00400u &&
	      oversize_cp.r100_cp_oversize[0].hash == expected_hash);
	CHECK(oversize_cp.r100_cp_launches == 1u &&
	      oversize_cp.r100_cp_completed == 0u &&
	      oversize_cp.r100_cp_failures == 1u &&
	      oversize_cp.r100_cp_last_fail == 1u);
	/* Word 100 is image payload, not part of the ten-word HOSTDATA control key.
	 * A changed image remains one family while its full-content hash differs. */
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 100u * 4u,
	                0xdeadbeefu);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(oversize_submit[i]));
	CHECK(oversize_cp.r100_cp_oversize[0].count == 2u &&
	      oversize_cp.r100_cp_oversize[0].fetch_ok == 2u &&
	      oversize_cp.r100_cp_oversize[0].different == 1u &&
	      oversize_cp.r100_cp_oversize[1].count == 0u &&
	      oversize_cp.r100_cp_oversize_overflow == 0u);
	CHECK(oversize_cp.r100_cp_launches == 2u &&
	      oversize_cp.r100_cp_completed == 0u &&
	      oversize_cp.r100_cp_failures == 2u &&
	      oversize_cp.r100_cp_last_fail == 1u);

	/* This late exact family must remain visible even if the generic oversize
	 * representatives fill first. Four mapped pages prove the dedicated record
	 * reuses the actual stream edges and never executes or completes a fence. */
	static AtiRage128ProbeDevice ib3910_cp = {};
	MockGuestMemory ib3910_memory = {};
	ib3910_memory.base = 0x15000000u;
	AtiRage128ProbeInit(&ib3910_cp);
	AtiRage128ProbeSetR100Identity(&ib3910_cp, true);
	AtiRage128ProbeBindR100CP(&ib3910_cp, true, mock_read_le32,
	                          &ib3910_memory, mock_gart_base,
	                          &ib3910_memory, NULL, NULL, NULL, NULL,
	                          NULL, NULL);
	for (unsigned page = 0; page < 4u; ++page)
		mock_write_le32(&ib3910_memory,
		    ib3910_memory.base + (10u + page) * 4u,
		    (ib3910_memory.base + 0x1000u + page * 0x1000u) | 1u);
	uint64_t ib3910_hash = 14695981039346656037ull;
	for (uint32_t i = 0; i < ATI_R100_CP_IB3910_WORDS; ++i) {
		const uint32_t word = i == 0u ? 0xcf439400u : 0x39100000u + i;
		mock_write_le32(&ib3910_memory,
		    ib3910_memory.base + 0x1000u + i * 4u, word);
		ib3910_hash ^= word;
		ib3910_hash *= 1099511628211ull;
	}
	ib3910_cp.r100_rbbm_guicntl = 2u;
	ib3910_cp.r100_dp_src_endian = 2u;
	ib3910_cp.r100_dp_dst_endian = 2u;
	const uint32_t ib3910_submit[] = {
		0x000101ceu, 0x0000a000u, ATI_R100_CP_IB3910_WORDS
	};
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&ib3910_cp,
		    ib3910_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(ib3910_submit[i]));
	CHECK(ib3910_cp.r100_cp_ib3910_valid &&
	      ib3910_cp.r100_cp_ib3910_seen == 1u &&
	      ib3910_cp.r100_cp_ib3910_different == 0u &&
	      ib3910_cp.r100_cp_ib3910_hash == ib3910_hash &&
	      ib3910_cp.r100_cp_ib3910_prefix[0] == 0xcf439400u &&
	      ib3910_cp.r100_cp_ib3910_prefix[15] == 0x3910000fu &&
	      ib3910_cp.r100_cp_ib3910_suffix[0] == 0x39100f36u &&
	      ib3910_cp.r100_cp_ib3910_suffix[15] == 0x39100f45u &&
	      ib3910_cp.r100_cp_ib3910_guicntl == 2u &&
	      ib3910_cp.r100_cp_ib3910_src_endian == 2u &&
	      ib3910_cp.r100_cp_ib3910_dst_endian == 2u &&
	      ib3910_cp.r100_cp_completed == 0u &&
	      ib3910_cp.r100_cp_failures == 1u);
	CHECK(ib3910_cp.r100_cp_ib3910_controls[0].count == 1u &&
	      ib3910_cp.r100_cp_ib3910_controls[0].words[0] == 0xcf439400u &&
	      ib3910_cp.r100_cp_ib3910_controls[0].words[9] == 0x39100009u &&
	      ib3910_cp.r100_cp_ib3910_controls[0].words[10] == 0x39100f45u &&
	      ib3910_cp.r100_cp_ib3910_controls[1].count == 0u);
	/* Payload changes collapse into the first control signature. Geometry is a
	 * control and therefore creates a second family; additional distinct shapes
	 * prove the bounded table reports overflow rather than widening execution. */
	mock_write_le32(&ib3910_memory,
	                ib3910_memory.base + 0x1000u + 100u * 4u,
	                0xdeadbeefu);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&ib3910_cp,
		    ib3910_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(ib3910_submit[i]));
	CHECK(ib3910_cp.r100_cp_ib3910_controls[0].count == 2u &&
	      ib3910_cp.r100_cp_ib3910_controls[1].count == 0u);
	mock_write_le32(&ib3910_memory,
	                ib3910_memory.base + 0x1000u + 8u * 4u,
	                0x39110008u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&ib3910_cp,
		    ib3910_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(ib3910_submit[i]));
	CHECK(ib3910_cp.r100_cp_ib3910_controls[0].count == 2u &&
	      ib3910_cp.r100_cp_ib3910_controls[1].count == 1u &&
	      ib3910_cp.r100_cp_ib3910_controls[1].words[8] == 0x39110008u);
	for (uint32_t variant = 2u;
	     variant <= ATI_R100_CP_IB3910_CONTROL_SLOTS; ++variant) {
		mock_write_le32(&ib3910_memory,
		                ib3910_memory.base + 0x1000u + 8u * 4u,
		                0x39100008u + (variant << 16));
		for (unsigned i = 0; i < 3u; ++i)
			AtiRage128ProbeWrite(&ib3910_cp,
			    ib3910_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
			                                : ATI_RAGE128_PM4_FIFO_LO),
			    4, pci_bus32(ib3910_submit[i]));
	}
	CHECK(ib3910_cp.r100_cp_ib3910_controls[
	          ATI_R100_CP_IB3910_CONTROL_SLOTS - 1u].count == 1u &&
	      ib3910_cp.r100_cp_ib3910_controls_overflow == 1u);
	CHECK(AtiRage128ProbeFormatStats(&ib3910_cp, cp_stats, sizeof(cp_stats)));
	CHECK(strstr(cp_stats, "r100_3910ctl=64/66/1:first2[cf439400") != NULL &&
	      strstr(cp_stats, "]/last1[") != NULL &&
	      strstr(cp_stats, "] r100_ib3910=") != NULL);
	CHECK(strstr(cp_stats, "r100_ib3910=1/66/65/") != NULL &&
	      strstr(cp_stats, "/00000002/00000002/00000002:cf439400") != NULL &&
	      strstr(cp_stats, ",3910000f/39100f36") != NULL &&
	      strstr(cp_stats, ",39100f45 r100_s2paint18=") != NULL);
	CHECK(strstr(cp_stats, " r100_ib_rejects={") != NULL);

	/* Execute one exact captured ARGB1555 scanline family. The 648-pixel source
	 * row deliberately exceeds the 640-pixel destination; callback geometry
	 * proves the executor preserves that padding for clipping instead of
	 * flattening it into the next row. */
	const uint32_t bulk_size = 2602u;
	for (uint32_t i = 0; i < bulk_size; ++i) {
		const uint32_t phys = i < 1024u
		    ? oversize_memory.base + 0x3000u + i * 4u
		    : i < 2048u
		        ? oversize_memory.base + 0x1000u + (i - 1024u) * 4u
		        : oversize_memory.base + 0x2000u + (i - 2048u) * 4u;
		mock_write_le32(&oversize_memory, phys, 0x4a290000u + i);
	}
	const uint32_t bulk_controls[10] = {
		0xca289400u, 0x53cc33fau, 0x05200020u, 0x00000000u,
		0x01e00280u, 0u, 0u, 0x000c0000u, 0x00080288u, 2592u
	};
	for (unsigned i = 0; i < 10u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x3000u + i * 4u, bulk_controls[i]);
	const uint32_t bulk_submit[] = { 0x000101ceu, 0x00006000u, bulk_size };
	AtiRage128ProbeWrite(&oversize_cp, oversize_cp.base + 0x172cu,
	                     4, pci_bus32(1u));
	const uint32_t bulk_endian[] = { 0x00000574u, 1u, 0x00000575u, 1u };
	for (unsigned i = 0; i < 4u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x1000u + i * 4u, bulk_endian[i]);
	const uint32_t endian_submit2[] = { 0x000101ceu, 0x00007000u, 4u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(endian_submit2[i]));
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(bulk_submit[i]));
	CHECK(bulk.calls == 1u && bulk.pitch == 1280u && bulk.words == 2592u &&
	      bulk.x == 0u && bulk.y == 12u && bulk.width == 648u &&
	      bulk.height == 8u && bulk.clip_left == 0u &&
	      bulk.clip_right == 640u && bulk.bytes_per_pixel == 2u &&
	      bulk.host_swap == 1u && bulk.dst_endian == 1u &&
	      oversize_cp.r100_bulk_hostdata_completed == 1u &&
	      oversize_cp.r100_cp_last_fail == 0u);

	/* Exercise the exact ARGB8888 tail family with asymmetric endpoints. The
	 * decoder must preserve logical payload words and describe mode-2 swapping
	 * to the sink; byte canonicalization belongs to the host callback, exactly
	 * once, rather than to both sides of this boundary. */
	AtiRage128ProbeWrite(&oversize_cp, oversize_cp.base + 0x172cu,
	                     4, pci_bus32(2u));
	const uint32_t bulk_endian32[] = { 0x00000574u, 2u, 0x00000575u, 2u };
	for (unsigned i = 0; i < 4u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x1000u + i * 4u, bulk_endian32[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(endian_submit2[i]));
	const uint32_t bulk32_size = 1298u;
	for (uint32_t i = 0; i < bulk32_size; ++i) {
		const uint32_t phys = i < 1024u
		    ? oversize_memory.base + 0x3000u + i * 4u
		    : oversize_memory.base + 0x1000u + (i - 1024u) * 4u;
		mock_write_le32(&oversize_memory, phys, 0xdddddd00u);
	}
	const uint32_t bulk32_controls[10] = {
		0xc5109400u, 0x53cc36fau, 0x0a200020u, 0x00000000u,
		0x01e00280u, 0u, 0u, 0x00120000u, 0x00020284u, 1288u
	};
	for (unsigned i = 0; i < 10u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x3000u + i * 4u, bulk32_controls[i]);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 10u * 4u,
	                0x11223344u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x1000u + 273u * 4u,
	                0xa1b2c3d4u);
	const uint32_t bulk32_submit[] = {
		0x000101ceu, 0x00006000u, bulk32_size
	};
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(bulk32_submit[i]));
	CHECK(bulk.calls == 2u && bulk.offset == 0x00008000u &&
	      bulk.pitch == 2560u && bulk.x == 0u && bulk.y == 18u &&
	      bulk.width == 644u && bulk.height == 2u &&
	      bulk.clip_left == 0u && bulk.clip_top == 0u &&
	      bulk.clip_right == 640u && bulk.clip_bottom == 480u &&
	      bulk.bytes_per_pixel == 4u && bulk.words == 1288u &&
	      bulk.first == 0x11223344u && bulk.last == 0xa1b2c3d4u &&
	      bulk.host_swap == 2u && bulk.dst_endian == 2u &&
	      oversize_cp.r100_bulk_hostdata_completed == 2u &&
	      oversize_cp.r100_cp_last_fail == 0u);

	/* Vertical scissor bounds are part of the measured family, not a license for
	 * semantically similar packets. A one-bit mutation must fail before the sink. */
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 3u * 4u,
	                0x00010000u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(bulk32_submit[i]));
	CHECK(bulk.calls == 2u && oversize_cp.r100_cp_last_fail == 11u &&
	      oversize_cp.r100_bulk_hostdata_completed == 2u);

	/* The residual size-74 packet is one measured visible 8x8 state-2 tile.
	 * Preserve its logical artwork and describe the single dword swap to the
	 * sink; accepting this exact corner tile must not authorize nearby clips. */
	const uint32_t tile32_size = 74u;
	for (uint32_t i = 0; i < tile32_size; ++i)
		mock_write_le32(&oversize_memory,
		                oversize_memory.base + 0x3000u + i * 4u,
		                0x55555500u + i);
	const uint32_t tile32_controls[10] = {
		0xc0489400u,0x53cc36fau,0x0a200020u,0x00000000u,
		0x01e00008u,0x015d00f1u,0x00200020u,0x00000000u,
		0x00080008u,64u
	};
	for (unsigned i = 0; i < 10u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x3000u + i * 4u,
		    tile32_controls[i]);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 10u * 4u,
	                0x11223344u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 73u * 4u,
	                0xa1b2c3d4u);
	const uint32_t tile32_submit[] = { 0x000101ceu,0x00006000u,tile32_size };
	/* Keep this late-discovered shape off the long stateful bulk fixture: its
	 * absolute counters protect the earlier packet catalog and must not be
	 * renumbered merely because a new exact shape gained a positive control. */
	MockR100BulkHostdata tile32_bulk = {};
	tile32_bulk.accept = true;
	AtiRage128ProbeDevice tile32_cp = oversize_cp;
	AtiRage128ProbeBindR100BulkHostdata(
	    &tile32_cp, mock_r100_bulk_hostdata, &tile32_bulk);
	tile32_cp.r100_rbbm_guicntl = 2u;
	tile32_cp.r100_dp_src_endian = 2u;
	tile32_cp.r100_dp_dst_endian = 2u;
	const unsigned tile32_calls = tile32_bulk.calls;
	const uint64_t tile32_completed = tile32_cp.r100_bulk_hostdata_completed;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&tile32_cp,
		    tile32_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                            : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(tile32_submit[i]));
	CHECK(tile32_bulk.calls == tile32_calls + 1u &&
	      tile32_bulk.offset == 0x00008000u && tile32_bulk.pitch == 2560u &&
	      tile32_bulk.x == 0u && tile32_bulk.y == 0u &&
	      tile32_bulk.width == 8u && tile32_bulk.height == 8u &&
	      tile32_bulk.clip_left == 0u && tile32_bulk.clip_top == 0u &&
	      tile32_bulk.clip_right == 8u && tile32_bulk.clip_bottom == 480u &&
	      tile32_bulk.bytes_per_pixel == 4u && tile32_bulk.words == 64u &&
	      tile32_bulk.first == 0x11223344u &&
	      tile32_bulk.last == 0xa1b2c3d4u && tile32_bulk.host_swap == 2u &&
	      tile32_bulk.dst_endian == 2u &&
	      tile32_cp.r100_bulk_hostdata_completed == tile32_completed + 1u &&
	      tile32_cp.r100_cp_last_fail == 0u);

	/* One adjacent clip and a refusing sink exercise both atomic boundaries:
	 * neither may publish bulk or whole-IB completion for an unwritten tile. */
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                0x01e00009u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&tile32_cp,
		    tile32_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                            : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(tile32_submit[i]));
	CHECK(tile32_bulk.calls == tile32_calls + 1u &&
	      tile32_cp.r100_bulk_hostdata_completed == tile32_completed + 1u &&
	      tile32_cp.r100_cp_last_fail == 11u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                tile32_controls[4]);
	tile32_bulk.accept = false;
	const uint64_t tile32_cp_completed = tile32_cp.r100_cp_completed;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&tile32_cp,
		    tile32_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                            : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(tile32_submit[i]));
	CHECK(tile32_bulk.calls == tile32_calls + 2u &&
	      tile32_cp.r100_bulk_hostdata_completed == tile32_completed + 1u &&
	      tile32_cp.r100_cp_completed == tile32_cp_completed &&
	      tile32_cp.r100_cp_last_fail == 11u);

	/* The compact hidden upload is a two-word RBBM_GUICNTL=2 prefix followed by
	 * one unclipped packet. Its latch is transactional in this model: commit mode
	 * 2 only after the complete payload and sink have succeeded. */
	mock_write_le32(&oversize_memory, oversize_memory.base + 9u * 4u,
	                (oversize_memory.base + 0x4000u) | 1u);
	const uint32_t hidden_size = 3978u;
	for (uint32_t i = 0; i < hidden_size; ++i) {
		const uint32_t page = i / 1024u;
		const uint32_t in_page = i % 1024u;
		const uint32_t phys_page = page == 0u ? 0x3000u
		    : page == 1u ? 0x1000u : page == 2u ? 0x2000u : 0x4000u;
		mock_write_le32(&oversize_memory,
		                oversize_memory.base + phys_page + in_page * 4u,
		                0x9c636300u);
	}
	const uint32_t hidden_controls[10] = {
		0x000005cbu, 2u, 0xcf869400u, 0x53cc36f2u, 0x02207e44u,
		0x015d016bu, 0u, 0x001f0000u, 0x001f0080u, 3968u
	};
	for (unsigned i = 0; i < 10u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x3000u + i * 4u, hidden_controls[i]);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 10u * 4u,
	                0x11223344u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x4000u + 905u * 4u,
	                0xa1b2c3d4u);
	const uint32_t hidden_submit[] = {
		0x000101ceu, 0x00006000u, hidden_size
	};
	AtiRage128ProbeWrite(&oversize_cp, oversize_cp.base + 0x172cu,
	                     4, pci_bus32(1u));
	bulk.accept = true;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_submit[i]));
	CHECK(bulk.calls == 3u && bulk.offset == 0x01f91000u &&
	      bulk.pitch == 512u && bulk.x == 0u && bulk.y == 31u &&
	      bulk.width == 128u && bulk.height == 31u &&
	      bulk.clip_left == 0u && bulk.clip_top == 31u &&
	      bulk.clip_right == 128u && bulk.clip_bottom == 62u &&
	      bulk.bytes_per_pixel == 4u && bulk.words == 3968u &&
	      bulk.first == 0x11223344u && bulk.last == 0xa1b2c3d4u &&
	      bulk.host_swap == 2u && bulk.dst_endian == 2u &&
	      oversize_cp.r100_rbbm_guicntl == 2u &&
	      oversize_cp.r100_bulk_hostdata_completed == 3u &&
	      oversize_cp.r100_hidden_producer_candidates[0] == 1u &&
	      oversize_cp.r100_hidden_producer_completed[0] == 1u &&
	      oversize_cp.r100_hidden_producer_rejected[0] == 0u &&
	      oversize_cp.r100_hidden_producer_band_coverage[0] == 0x02u &&
	      oversize_cp.r100_hidden_producer_band_last_seq[0][0] == 0u &&
	      oversize_cp.r100_hidden_producer_band_last_seq[0][1] ==
	          oversize_cp.r100_cp_launches &&
	      oversize_cp.r100_hidden_producer_last_seq[0] ==
	          oversize_cp.r100_cp_launches &&
	      oversize_cp.r100_cp_last_fail == 0u);
	/* A real close rotates the same band grammar onto a third contiguous staging
	 * allocation. Decode that bounded descriptor, while an adjacent byte remains
	 * rejected before the sink so this cannot become an address wildcard. */
	AtiRage128ProbeDevice third_surface_cp = oversize_cp;
	MockR100BulkHostdata third_surface_bulk = {};
	third_surface_bulk.accept = true;
	AtiRage128ProbeBindR100BulkHostdata(
	    &third_surface_cp, mock_r100_bulk_hostdata, &third_surface_bulk);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                0x02207ec4u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&third_surface_cp,
		    third_surface_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_submit[i]));
	CHECK(third_surface_bulk.calls == 1u &&
	      third_surface_bulk.offset == 0x01fb1000u &&
	      third_surface_cp.r100_hidden_producer_candidates[2] == 1u &&
	      third_surface_cp.r100_hidden_producer_completed[2] == 1u &&
	      third_surface_cp.r100_hidden_producer_band_coverage[2] == 0x02u &&
	      third_surface_cp.r100_cp_last_fail == 0u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                0x02207ec5u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&third_surface_cp,
		    third_surface_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_submit[i]));
	CHECK(third_surface_bulk.calls == 1u &&
	      third_surface_cp.r100_cp_last_fail == 12u);
	/* A fourth measured allocation continues the same 64 KiB producer run. Its
	 * aligned successor and a one-byte neighbor remain outside the exact bound. */
	AtiRage128ProbeDevice fourth_surface_cp = oversize_cp;
	MockR100BulkHostdata fourth_surface_bulk = {};
	fourth_surface_bulk.accept = true;
	AtiRage128ProbeBindR100BulkHostdata(
	    &fourth_surface_cp, mock_r100_bulk_hostdata, &fourth_surface_bulk);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                0x02207f04u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&fourth_surface_cp,
		    fourth_surface_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_submit[i]));
	CHECK(fourth_surface_bulk.calls == 1u &&
	      fourth_surface_bulk.offset == 0x01fc1000u &&
	      fourth_surface_cp.r100_hidden_producer_candidates[3] == 1u &&
	      fourth_surface_cp.r100_hidden_producer_completed[3] == 1u &&
	      fourth_surface_cp.r100_hidden_producer_band_coverage[3] == 0x02u &&
	      fourth_surface_cp.r100_cp_last_fail == 0u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                0x02207f05u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&fourth_surface_cp,
		    fourth_surface_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_submit[i]));
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                0x02207f44u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&fourth_surface_cp,
		    fourth_surface_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_submit[i]));
	CHECK(fourth_surface_bulk.calls == 1u &&
	      fourth_surface_cp.r100_hidden_producer_candidates[3] == 1u &&
	      fourth_surface_cp.r100_cp_last_fail == 12u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                hidden_controls[4]);
	/* Match the production atexit buffer so new early telemetry cannot silently
	 * make the real stats path fail while a test-only oversized buffer passes. */
	char hidden_stats[16384];
	char hidden_candidate_event[64];
	char hidden_success_event[64];
	snprintf(hidden_candidate_event, sizeof(hidden_candidate_event),
	         "r100_hidden_events={%llu/1/0/1",
	         (unsigned long long)oversize_cp.r100_cp_launches);
	snprintf(hidden_success_event, sizeof(hidden_success_event),
	         ",%llu/2/0/1",
	         (unsigned long long)oversize_cp.r100_cp_launches);
	CHECK(AtiRage128ProbeFormatStats(
	          &oversize_cp, hidden_stats, sizeof(hidden_stats)));
	const char *hidden_candidate_pos =
	    strstr(hidden_stats, hidden_candidate_event);
	const char *hidden_success_pos = strstr(hidden_stats, hidden_success_event);
	CHECK(hidden_candidate_pos != NULL && hidden_success_pos != NULL &&
	      hidden_candidate_pos < hidden_success_pos);

	AtiRage128ProbeWrite(&oversize_cp, oversize_cp.base + 0x172cu,
	                     4, pci_bus32(1u));
	bulk.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_submit[i]));
	/* Candidate observation is the positive control for a refusing sink. It must
	 * advance while successful production, sequence, and coverage stay frozen. */
	const uint64_t hidden_success_seq =
	    oversize_cp.r100_hidden_producer_last_seq[0];
	CHECK(bulk.calls == 4u && oversize_cp.r100_rbbm_guicntl == 1u &&
	      oversize_cp.r100_bulk_hostdata_completed == 3u &&
	      oversize_cp.r100_hidden_producer_candidates[0] == 2u &&
	      oversize_cp.r100_hidden_producer_completed[0] == 1u &&
	      oversize_cp.r100_hidden_producer_rejected[0] == 1u &&
	      oversize_cp.r100_hidden_producer_band_coverage[0] == 0x02u &&
	      oversize_cp.r100_hidden_producer_band_last_seq[0][1] ==
	          hidden_success_seq &&
	      oversize_cp.r100_hidden_producer_last_seq[0] == hidden_success_seq &&
	      oversize_cp.r100_cp_last_fail == 12u);

	/* A separately submitted compact packet supplies the final four rows of the
	 * same hidden 128-row surface. Its Type-0 prefix is transactional just like
	 * the 31-row bands: near matches and sink rejection cannot change the latch. */
	const uint32_t hidden_tail_size = 522u;
	for (uint32_t i = 0; i < hidden_tail_size; ++i)
		mock_write_le32(&oversize_memory,
		                oversize_memory.base + 0x3000u + i * 4u,
		                0x9c636300u);
	const uint32_t hidden_tail_controls[10] = {
		0x000005cbu, 2u, 0xc2069400u, 0x53cc36f2u, 0x02207e44u,
		0x015e00f0u, 0u, 0x007c0000u, 0x00040080u, 512u
	};
	for (unsigned i = 0; i < 10u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x3000u + i * 4u,
		    hidden_tail_controls[i]);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 10u * 4u,
	                0x11223344u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 521u * 4u,
	                0xa1b2c3d4u);
	const uint32_t hidden_tail_submit[] = {
		0x000101ceu, 0x00006000u, hidden_tail_size
	};
	bulk.accept = true;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_tail_submit[i]));
	CHECK(bulk.calls == 5u && bulk.offset == 0x01f91000u &&
	      bulk.pitch == 512u && bulk.x == 0u && bulk.y == 124u &&
	      bulk.width == 128u && bulk.height == 4u &&
	      bulk.clip_left == 0u && bulk.clip_top == 124u &&
	      bulk.clip_right == 128u && bulk.clip_bottom == 128u &&
	      bulk.words == 512u && bulk.first == 0x11223344u &&
	      bulk.last == 0xa1b2c3d4u && bulk.host_swap == 2u &&
	      bulk.dst_endian == 2u && oversize_cp.r100_rbbm_guicntl == 2u &&
	      oversize_cp.r100_bulk_hostdata_completed == 4u &&
	      oversize_cp.r100_cp_last_fail == 0u);
	/* Surface 2 uses the same tail with independently recycled inactive setup
	 * slots. This exact live residue must not strand the otherwise complete
	 * third staging surface, while geometry and payload remain unchanged. */
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                0x02207ec4u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 5u * 4u, 2u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 6u * 4u, 0u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&third_surface_cp,
		    third_surface_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_tail_submit[i]));
	CHECK(third_surface_bulk.calls == 2u &&
	      third_surface_bulk.offset == 0x01fb1000u &&
	      third_surface_bulk.y == 124u && third_surface_bulk.height == 4u &&
	      third_surface_cp.r100_hidden_producer_completed[2] == 2u &&
	      third_surface_cp.r100_cp_last_fail == 0u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                0x02207f04u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&fourth_surface_cp,
		    fourth_surface_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_tail_submit[i]));
	CHECK(fourth_surface_bulk.calls == 2u &&
	      fourth_surface_bulk.offset == 0x01fc1000u &&
	      fourth_surface_bulk.y == 124u && fourth_surface_bulk.height == 4u &&
	      fourth_surface_cp.r100_hidden_producer_completed[3] == 2u &&
	      fourth_surface_cp.r100_cp_last_fail == 0u);
	for (unsigned i = 4u; i <= 6u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x3000u + i * 4u,
		    hidden_tail_controls[i]);

	/* The primary tail also carries one measured alternate word 5. Exercise it
	 * on a cloned device and callback so this exact two-value admission cannot
	 * perturb the long stateful bulk fixture below; its existing neighbor and
	 * sink-failure controls therefore remain independent and fail-closed. */
	MockR100BulkHostdata alternate_bulk = {};
	alternate_bulk.accept = true;
	AtiRage128ProbeDevice alternate_tail_cp = oversize_cp;
	AtiRage128ProbeBindR100BulkHostdata(
	    &alternate_tail_cp, mock_r100_bulk_hostdata, &alternate_bulk);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 5u * 4u,
	                0x015d018fu);
	const uint64_t alternate_launches = alternate_tail_cp.r100_cp_launches;
	const uint64_t alternate_failures = alternate_tail_cp.r100_cp_failures;
	const uint64_t alternate_completed = alternate_tail_cp.r100_cp_completed;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&alternate_tail_cp,
		    alternate_tail_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_tail_submit[i]));
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 5u * 4u,
	                hidden_tail_controls[5]);
	CHECK(alternate_bulk.calls == 1u &&
	      alternate_tail_cp.r100_cp_launches == alternate_launches + 1u &&
	      alternate_tail_cp.r100_cp_failures == alternate_failures &&
	      alternate_tail_cp.r100_cp_completed == alternate_completed &&
	      alternate_tail_cp.r100_cp_last_fail == 0u &&
	      alternate_bulk.offset == bulk.offset &&
	      alternate_bulk.pitch == bulk.pitch && alternate_bulk.x == bulk.x &&
	      alternate_bulk.y == bulk.y && alternate_bulk.width == bulk.width &&
	      alternate_bulk.height == bulk.height &&
	      alternate_bulk.clip_left == bulk.clip_left &&
	      alternate_bulk.clip_top == bulk.clip_top &&
	      alternate_bulk.clip_right == bulk.clip_right &&
	      alternate_bulk.clip_bottom == bulk.clip_bottom &&
	      alternate_bulk.bytes_per_pixel == bulk.bytes_per_pixel &&
	      alternate_bulk.words == bulk.words &&
	      alternate_bulk.first == bulk.first && alternate_bulk.last == bulk.last &&
	      alternate_bulk.host_swap == bulk.host_swap &&
	      alternate_bulk.dst_endian == bulk.dst_endian);

	/* Rage6ag may leave reused command words in the two inactive setup slots for
	 * this color-source, unclipped tail. The captured stalled pair includes the
	 * next PAINT_MULTI header; it must not suppress the otherwise exact upload. */
	MockR100BulkHostdata reused_tail_bulk = {};
	reused_tail_bulk.accept = true;
	AtiRage128ProbeDevice reused_tail_cp = oversize_cp;
	AtiRage128ProbeBindR100BulkHostdata(
	    &reused_tail_cp, mock_r100_bulk_hostdata, &reused_tail_bulk);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 5u * 4u,
	                0x01b50004u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 6u * 4u,
	                0xc0049a00u);
	const uint64_t reused_tail_completed =
	    reused_tail_cp.r100_bulk_hostdata_completed;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&reused_tail_cp,
		    reused_tail_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_tail_submit[i]));
	CHECK(reused_tail_bulk.calls == 1u &&
	      reused_tail_bulk.offset == 0x01f91000u &&
	      reused_tail_bulk.pitch == 512u && reused_tail_bulk.x == 0u &&
	      reused_tail_bulk.y == 124u && reused_tail_bulk.width == 128u &&
	      reused_tail_bulk.height == 4u && reused_tail_bulk.words == 512u &&
	      reused_tail_cp.r100_bulk_hostdata_completed ==
	          reused_tail_completed + 1u &&
	      reused_tail_cp.r100_cp_last_fail == 0u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 5u * 4u,
	                hidden_tail_controls[5]);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 6u * 4u,
	                hidden_tail_controls[6]);

	AtiRage128ProbeWrite(&oversize_cp, oversize_cp.base + 0x172cu,
	                     4, pci_bus32(1u));
	/* Words 5/6 are deliberately inactive for this unclipped color-source tail
	 * and have their own reused-slot positive above. Mutate the operative height
	 * instead, or this "negative" correctly reaches the sink and tests nothing. */
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 8u * 4u,
	                hidden_tail_controls[8] ^ 0x00010000u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_tail_submit[i]));
	CHECK(bulk.calls == 5u && oversize_cp.r100_rbbm_guicntl == 1u &&
	      oversize_cp.r100_bulk_hostdata_completed == 4u &&
	      oversize_cp.r100_cp_last_fail == 12u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 8u * 4u,
	                hidden_tail_controls[8]);
	bulk.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_tail_submit[i]));
	CHECK(bulk.calls == 6u && oversize_cp.r100_rbbm_guicntl == 1u &&
	      oversize_cp.r100_bulk_hostdata_completed == 4u &&
	      oversize_cp.r100_cp_last_fail == 12u);

	/* Round 116 reached an alternate 22-row upload into the same hidden surface.
	 * Keep its header, controls, and shape exact: sharing the bulk sink must not
	 * turn one measured allocator layout into arbitrary off-screen execution. */
	const uint32_t hidden_short_size = 2826u;
	for (uint32_t i = 0; i < hidden_short_size; ++i) {
		const uint32_t page = i / 1024u;
		const uint32_t in_page = i % 1024u;
		const uint32_t phys_page = page == 0u ? 0x3000u
		    : page == 1u ? 0x1000u : 0x2000u;
		mock_write_le32(&oversize_memory,
		                oversize_memory.base + phys_page + in_page * 4u,
		                0x9c636300u);
	}
	const uint32_t hidden_short_controls[10] = {
		0x000005cbu,2u,0xcb069400u,0x53cc36f2u,0x02207e44u,
		0x015d016bu,0u,0u,0x00160080u,2816u
	};
	for (unsigned i = 0; i < 10u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x3000u + i * 4u,
		    hidden_short_controls[i]);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 10u * 4u,
	                0x11223344u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x2000u + 777u * 4u,
	                0xa1b2c3d4u);
	const uint32_t hidden_short_submit[] = {
		0x000101ceu,0x00006000u,hidden_short_size
	};
	bulk.accept = true;
	oversize_cp.r100_rbbm_guicntl = 1u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_short_submit[i]));
	CHECK(bulk.calls == 7u && bulk.offset == 0x01f91000u &&
	      bulk.pitch == 512u && bulk.x == 0u && bulk.y == 0u &&
	      bulk.width == 128u && bulk.height == 22u &&
	      bulk.clip_left == 0u && bulk.clip_top == 0u &&
	      bulk.clip_right == 128u && bulk.clip_bottom == 22u &&
	      bulk.bytes_per_pixel == 4u && bulk.words == 2816u &&
	      bulk.first == 0x11223344u && bulk.last == 0xa1b2c3d4u &&
	      bulk.host_swap == 2u && bulk.dst_endian == 2u &&
	      oversize_cp.r100_rbbm_guicntl == 2u &&
	      oversize_cp.r100_bulk_hostdata_completed == 5u &&
	      oversize_cp.r100_cp_last_fail == 0u);
	/* SETUP_BODY word 5 is inactive for this unclipped color-source packet. The
	 * alternate value is captured from the intermittent pre-window wait; it must
	 * reach the same sink rather than withholding the packet's fence. */
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 5u * 4u,
	                0x015d00f2u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_short_submit[i]));
	CHECK(bulk.calls == 8u &&
	      oversize_cp.r100_bulk_hostdata_completed == 6u &&
	      oversize_cp.r100_cp_last_fail == 0u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 5u * 4u,
	                hidden_short_controls[5]);

	oversize_cp.r100_rbbm_guicntl = 1u;
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 8u * 4u,
	                0x00170080u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_short_submit[i]));
	CHECK(bulk.calls == 8u && oversize_cp.r100_rbbm_guicntl == 1u &&
	      oversize_cp.r100_bulk_hostdata_completed == 6u &&
	      oversize_cp.r100_cp_last_fail == 12u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 8u * 4u,
	                hidden_short_controls[8]);
	bulk.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_short_submit[i]));
	CHECK(bulk.calls == 9u && oversize_cp.r100_rbbm_guicntl == 1u &&
	      oversize_cp.r100_bulk_hostdata_completed == 6u &&
	      oversize_cp.r100_cp_last_fail == 12u);

	/* The terminal compact producer is one exact 128x13 upload into the existing
	 * primary hidden surface. Its complete payload hash proves every pixel word;
	 * do not let this uniform sample become arbitrary compact HOSTDATA support. */
	const uint32_t hidden_compact13_size = 1674u;
	for (uint32_t i = 0; i < hidden_compact13_size; ++i) {
		const uint32_t page = i / 1024u;
		const uint32_t in_page = i % 1024u;
		const uint32_t phys_page = page == 0u ? 0x3000u : 0x1000u;
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + phys_page + in_page * 4u, 0x9c636300u);
	}
	const uint32_t hidden_compact13_controls[10] = {
		0x000005cbu,2u,0xc6869400u,0x53cc36f2u,0x02207e44u,
		0x015d00f2u,0u,0u,0x000d0080u,1664u
	};
	for (unsigned i = 0; i < 10u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x3000u + i * 4u,
		    hidden_compact13_controls[i]);
	const uint32_t hidden_compact13_submit[] = {
		0x000101ceu,0x00006000u,hidden_compact13_size
	};
	const unsigned compact13_calls = bulk.calls;
	const uint64_t compact13_completed =
	    oversize_cp.r100_bulk_hostdata_completed;
	oversize_cp.r100_rbbm_guicntl = 1u;
	oversize_cp.r100_dp_src_endian = 2u;
	oversize_cp.r100_dp_dst_endian = 2u;
	bulk.accept = true;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_compact13_submit[i]));
	CHECK(bulk.calls == compact13_calls + 1u &&
	      bulk.offset == 0x01f91000u && bulk.pitch == 512u &&
	      bulk.x == 0u && bulk.y == 0u && bulk.width == 128u &&
	      bulk.height == 13u && bulk.clip_left == 0u &&
	      bulk.clip_top == 0u && bulk.clip_right == 128u &&
	      bulk.clip_bottom == 13u && bulk.bytes_per_pixel == 4u &&
	      bulk.words == 1664u && bulk.first == 0x9c636300u &&
	      bulk.last == 0x9c636300u && bulk.host_swap == 2u &&
	      bulk.dst_endian == 2u && oversize_cp.r100_rbbm_guicntl == 2u &&
	      oversize_cp.r100_bulk_hostdata_completed == compact13_completed + 1u &&
	      oversize_cp.r100_cp_last_fail == 0u);

	/* Payload, endian state, declared length, and sink are independent atomic
	 * boundaries. None may expose a partial hidden row or a successful latch. */
	mock_write_le32(&oversize_memory,
	    oversize_memory.base + 0x3000u + 10u * 4u, 0x9c636301u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_compact13_submit[i]));
	CHECK(bulk.calls == compact13_calls + 1u &&
	      oversize_cp.r100_bulk_hostdata_completed == compact13_completed + 1u &&
	      oversize_cp.r100_cp_last_fail == 12u);
	mock_write_le32(&oversize_memory,
	    oversize_memory.base + 0x3000u + 10u * 4u, 0x9c636300u);
	oversize_cp.r100_dp_src_endian = 1u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_compact13_submit[i]));
	CHECK(bulk.calls == compact13_calls + 1u &&
	      oversize_cp.r100_cp_last_fail == 12u);
	oversize_cp.r100_dp_src_endian = 2u;
	const uint32_t hidden_compact13_short_submit[] = {
		0x000101ceu,0x00006000u,hidden_compact13_size - 1u
	};
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_compact13_short_submit[i]));
	CHECK(bulk.calls == compact13_calls + 1u &&
	      oversize_cp.r100_cp_last_fail == 1u);
	bulk.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_compact13_submit[i]));
	CHECK(bulk.calls == compact13_calls + 2u &&
	      oversize_cp.r100_bulk_hostdata_completed == compact13_completed + 1u &&
	      oversize_cp.r100_cp_last_fail == 12u);
	bulk.accept = true;

	/* Exercise measured and translated clipped scanlines as data, not copied
	 * control flow. Finder moves these rectangles during window manipulation;
	 * the payload equation and visible bounds, rather than literal coordinates,
	 * authorize the same documented HOSTDATA operation. */
	struct BulkShapeCase {
		uint32_t size, header, clip_left, clip_right, dst_y;
		uint16_t width, height, padding;
		uint8_t bytes_per_pixel;
	};
	static const BulkShapeCase bulk_shapes[] = {
		{2330u,0xc9189400u,566u,581u,66u,20u,116u,5u,4u},
		{4042u,0xcfc89400u,9u,581u,46u,576u,7u,4u,4u},
		/* Captured during a real Finder close; the old y=46 allowlist dropped it. */
		{4042u,0xcfc89400u,9u,581u,53u,576u,7u,4u,4u},
		/* A translated property case proves coordinates are not new signatures. */
		{4042u,0xcfc89400u,10u,582u,200u,576u,7u,4u,4u},
		{3466u,0xcd889400u,9u,581u,60u,576u,6u,4u,4u},
		{218u,0xc0d89400u,7u,20u,28u,16u,13u,3u,4u},
		{250u,0xc0f89400u,568u,583u,419u,16u,15u,1u,4u},
		{330u,0xc1489400u,259u,275u,27u,20u,16u,4u,4u},
		{266u,0xc1089400u,566u,581u,387u,16u,16u,1u,4u},
		{42u,0xc0289400u,632u,640u,0u,8u,8u,0u,2u}
	};
	bulk.accept = true;
	for (unsigned c = 0; c < sizeof(bulk_shapes) / sizeof(bulk_shapes[0]); ++c) {
		const BulkShapeCase &shape = bulk_shapes[c];
		const uint32_t chunk =
		    (uint32_t)shape.width * shape.height * shape.bytes_per_pixel / 4u;
		for (uint32_t i = 0; i < shape.size; ++i) {
			const uint32_t page = i / 1024u;
			const uint32_t in_page = i % 1024u;
			const uint32_t phys_page = page == 0u ? 0x3000u
			    : page == 1u ? 0x1000u : page == 2u ? 0x2000u : 0x4000u;
			mock_write_le32(&oversize_memory,
			                oversize_memory.base + phys_page + in_page * 4u,
			                0x11223344u + i);
		}
		const uint32_t controls[10] = {
			shape.header,
			shape.bytes_per_pixel == 2u ? 0x53cc33fau : 0x53cc36fau,
			shape.bytes_per_pixel == 2u ? 0x05200020u : 0x0a200020u,
			shape.clip_left, 0x01e00000u | shape.clip_right,
			0u, 0u, (shape.dst_y << 16) | shape.clip_left,
			((uint32_t)shape.height << 16) | shape.width, chunk
		};
		for (unsigned i = 0; i < 10u; ++i)
			mock_write_le32(&oversize_memory,
			    oversize_memory.base + 0x3000u + i * 4u, controls[i]);
		oversize_cp.r100_rbbm_guicntl = shape.bytes_per_pixel / 2u;
		oversize_cp.r100_dp_src_endian = shape.bytes_per_pixel / 2u;
		oversize_cp.r100_dp_dst_endian = shape.bytes_per_pixel / 2u;
		const uint32_t calls_before = bulk.calls;
		const uint32_t submit[] = { 0x000101ceu, 0x00006000u, shape.size };
		for (unsigned i = 0; i < 3u; ++i)
			AtiRage128ProbeWrite(&oversize_cp,
			    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
			                              : ATI_RAGE128_PM4_FIFO_LO),
			    4, pci_bus32(submit[i]));
		CHECK(bulk.calls == calls_before + 1u && bulk.offset == 0x8000u &&
		      bulk.x == shape.clip_left && bulk.y == shape.dst_y &&
		      bulk.width == shape.width && bulk.height == shape.height &&
		      bulk.clip_left == shape.clip_left &&
		      bulk.clip_right == shape.clip_right && bulk.clip_top == 0u &&
		      bulk.clip_bottom == 480u && bulk.words == chunk &&
		      bulk.bytes_per_pixel == shape.bytes_per_pixel &&
		      bulk.width - (bulk.clip_right - bulk.x) == shape.padding &&
		      bulk.host_swap == shape.bytes_per_pixel / 2u &&
		      bulk.dst_endian == shape.bytes_per_pixel / 2u &&
		      oversize_cp.r100_cp_last_fail == 0u);
		/* Vertical clip is part of every exact capture, even though this mutation
		 * still encloses most rectangles. Reject it before a second callback. */
		mock_write_le32(&oversize_memory,
		                oversize_memory.base + 0x3000u + 4u * 4u,
		                0x01df0000u | shape.clip_right);
		for (unsigned i = 0; i < 3u; ++i)
			AtiRage128ProbeWrite(&oversize_cp,
			    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
			                              : ATI_RAGE128_PM4_FIFO_LO),
			    4, pci_bus32(submit[i]));
		CHECK(bulk.calls == calls_before + 1u &&
		      oversize_cp.r100_cp_last_fail == 11u);
	}

	/* The 557-pixel row is followed by a separate Type-2 NOP. A trailer mutation
	 * must reject the composite before the otherwise valid scanline reaches VRAM. */
	for (uint32_t i = 0; i < 568u; ++i)
		mock_write_le32(&oversize_memory,
		                oversize_memory.base + 0x3000u + i * 4u,
		                0xffffff00u);
	const uint32_t nop_bulk_controls[10] = {
		0xc2359400u,0x53cc36fau,0x0a200020u,0x00000009u,
		0x01e00236u,0u,0u,0x01a00009u,0x0001022du,557u
	};
	for (unsigned i = 0; i < 10u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x3000u + i * 4u, nop_bulk_controls[i]);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 567u * 4u,
	                0x80000000u);
	oversize_cp.r100_rbbm_guicntl = 2u;
	oversize_cp.r100_dp_src_endian = 2u;
	oversize_cp.r100_dp_dst_endian = 2u;
	const uint32_t nop_calls_before = bulk.calls;
	const uint32_t nop_bulk_submit[] = { 0x000101ceu,0x00006000u,568u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(nop_bulk_submit[i]));
	CHECK(bulk.calls == nop_calls_before + 1u && bulk.x == 9u &&
	      bulk.y == 416u && bulk.width == 557u && bulk.height == 1u &&
	      bulk.clip_right == 566u && bulk.words == 557u &&
	      oversize_cp.r100_cp_last_fail == 0u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 567u * 4u, 0u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(nop_bulk_submit[i]));
	CHECK(bulk.calls == nop_calls_before + 1u &&
	      oversize_cp.r100_cp_last_fail == 11u);

	/* Round 118 proves the recurring 557x7 packet has a separate Type-2 NOP.
	 * Pixel data may change; fixed controls and the final word may not. Test both
	 * boundaries so a payload hash is never mistaken for packet authorization. */
	const uint32_t bulk3910_size = 3910u;
	for (uint32_t i = 0; i < bulk3910_size; ++i) {
		const uint32_t page = i / 1024u;
		const uint32_t in_page = i % 1024u;
		const uint32_t phys_page = page == 0u ? 0x3000u
		    : page == 1u ? 0x1000u : page == 2u ? 0x2000u : 0x4000u;
		mock_write_le32(&oversize_memory,
		                oversize_memory.base + phys_page + in_page * 4u,
		                0x9c636300u);
	}
	const uint32_t bulk3910_controls[10] = {
		0xcf439400u,0x53cc36fau,0x0a200020u,0x00000009u,
		0x01e00236u,0x024c0100u,0x00200009u,0x00420009u,
		0x0007022du,0x00000f3bu
	};
	for (unsigned i = 0; i < 10u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x3000u + i * 4u,
		    bulk3910_controls[i]);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 10u * 4u,
	                0x11223344u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x4000u + 836u * 4u,
	                0xa1b2c3d4u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x4000u + 837u * 4u,
	                0x80000000u);
	oversize_cp.r100_rbbm_guicntl = 2u;
	oversize_cp.r100_dp_src_endian = 2u;
	oversize_cp.r100_dp_dst_endian = 2u;
	bulk.accept = true;
	const uint32_t bulk3910_submit[] = {
		0x000101ceu,0x00006000u,bulk3910_size
	};
	const uint32_t bulk3910_calls = bulk.calls;
	const uint64_t bulk3910_completed =
	    oversize_cp.r100_bulk_hostdata_completed;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(bulk3910_submit[i]));
	CHECK(bulk.calls == bulk3910_calls + 1u && bulk.offset == 0x8000u &&
	      bulk.pitch == 2560u && bulk.x == 9u && bulk.y == 66u &&
	      bulk.width == 557u && bulk.height == 7u &&
	      bulk.clip_left == 9u && bulk.clip_top == 0u &&
	      bulk.clip_right == 566u && bulk.clip_bottom == 480u &&
	      bulk.bytes_per_pixel == 4u && bulk.words == 3899u &&
	      bulk.first == 0x11223344u && bulk.last == 0xa1b2c3d4u &&
	      bulk.host_swap == 2u && bulk.dst_endian == 2u &&
	      oversize_cp.r100_bulk_hostdata_completed ==
	          bulk3910_completed + 1u &&
	      oversize_cp.r100_cp_last_fail == 0u);

	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x4000u + 837u * 4u, 0u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(bulk3910_submit[i]));
	CHECK(bulk.calls == bulk3910_calls + 1u &&
	      oversize_cp.r100_cp_last_fail == 11u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x4000u + 837u * 4u,
	                0x80000000u);
	/* Coordinates are semantic data now, but a one-pixel vertical escape must
	 * still fail before the callback. FG/BG remain ignored for color HOSTDATA. */
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 5u * 4u,
	                0xdeadbeefu);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 6u * 4u,
	                0x12345678u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 7u * 4u,
	                0x01990009u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(bulk3910_submit[i]));
	CHECK(bulk.calls == bulk3910_calls + 2u && bulk.y == 409u &&
	      oversize_cp.r100_bulk_hostdata_completed ==
	          bulk3910_completed + 2u &&
	      oversize_cp.r100_cp_last_fail == 0u);

	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 7u * 4u,
	                0x01da0009u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(bulk3910_submit[i]));
	CHECK(bulk.calls == bulk3910_calls + 2u &&
	      oversize_cp.r100_cp_last_fail == 11u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 7u * 4u,
	                0x01990258u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(bulk3910_submit[i]));
	CHECK(bulk.calls == bulk3910_calls + 2u &&
	      oversize_cp.r100_cp_last_fail == 11u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 7u * 4u,
	                0x01990009u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                0x01e00237u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(bulk3910_submit[i]));
	CHECK(bulk.calls == bulk3910_calls + 2u &&
	      oversize_cp.r100_cp_last_fail == 11u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 4u * 4u,
	                bulk3910_controls[4]);
	bulk.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(bulk3910_submit[i]));
	CHECK(bulk.calls == bulk3910_calls + 3u &&
	      oversize_cp.r100_bulk_hostdata_completed ==
	          bulk3910_completed + 2u &&
	      oversize_cp.r100_cp_last_fail == 11u);

	/* The post-Finder terminal submission is a second four-row tail whose packed
	 * destination is +0x01fa1000. Its color-source, unclipped GUI control makes
	 * setup words 5/6 inactive just like the other two measured surfaces; operative
	 * geometry and a rejected sink must remain atomic. */
	for (uint32_t i = 0; i < hidden_tail_size; ++i)
		mock_write_le32(&oversize_memory,
		                oversize_memory.base + 0x3000u + i * 4u,
		                0x9c636300u);
	const uint32_t alternate_tail_controls[10] = {
		0x000005cbu,2u,0xc2069400u,0x53cc36f2u,0x02207e84u,
		0x01b00004u,0x00200020u,0x007c0000u,0x00040080u,512u
	};
	for (unsigned i = 0; i < 10u; ++i)
		mock_write_le32(&oversize_memory,
		    oversize_memory.base + 0x3000u + i * 4u,
		    alternate_tail_controls[i]);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 10u * 4u,
	                0x11223344u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 521u * 4u,
	                0xa1b2c3d4u);
	const unsigned alternate_tail_calls = bulk.calls;
	const uint64_t alternate_tail_completed =
	    oversize_cp.r100_bulk_hostdata_completed;
	oversize_cp.r100_rbbm_guicntl = 2u;
	oversize_cp.r100_dp_src_endian = 2u;
	oversize_cp.r100_dp_dst_endian = 2u;
	bulk.accept = true;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_tail_submit[i]));
	CHECK(bulk.calls == alternate_tail_calls + 1u &&
	      bulk.offset == 0x01fa1000u && bulk.pitch == 512u &&
	      bulk.x == 0u && bulk.y == 124u && bulk.width == 128u &&
	      bulk.height == 4u && bulk.clip_left == 0u &&
	      bulk.clip_top == 124u && bulk.clip_right == 128u &&
	      bulk.clip_bottom == 128u && bulk.words == 512u &&
	      bulk.first == 0x11223344u && bulk.last == 0xa1b2c3d4u &&
	      bulk.host_swap == 2u && bulk.dst_endian == 2u &&
	      oversize_cp.r100_bulk_hostdata_completed ==
	          alternate_tail_completed + 1u &&
	      oversize_cp.r100_cp_last_fail == 0u);

	/* Live queue reuse replaced both inactive slots without changing this tail. */
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 5u * 4u,
	                0x0a200020u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 6u * 4u,
	                0x01000004u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_tail_submit[i]));
	CHECK(bulk.calls == alternate_tail_calls + 2u &&
	      oversize_cp.r100_rbbm_guicntl == 2u &&
	      oversize_cp.r100_bulk_hostdata_completed ==
	          alternate_tail_completed + 2u &&
	      oversize_cp.r100_cp_last_fail == 0u);
	/* Destination X is operative and cannot inherit the inactive-slot rule. */
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 7u * 4u,
	                0x007c0001u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_tail_submit[i]));
	CHECK(bulk.calls == alternate_tail_calls + 2u &&
	      oversize_cp.r100_rbbm_guicntl == 2u &&
	      oversize_cp.r100_bulk_hostdata_completed ==
	          alternate_tail_completed + 2u &&
	      oversize_cp.r100_cp_last_fail == 12u);
	mock_write_le32(&oversize_memory,
	                oversize_memory.base + 0x3000u + 7u * 4u,
	                alternate_tail_controls[7]);
	bulk.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&oversize_cp,
		    oversize_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                              : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_tail_submit[i]));
	CHECK(bulk.calls == alternate_tail_calls + 3u &&
	      oversize_cp.r100_rbbm_guicntl == 2u &&
	      oversize_cp.r100_bulk_hostdata_completed ==
	          alternate_tail_completed + 2u &&
	      oversize_cp.r100_cp_last_fail == 12u);

	/* Reset clears observations but keeps the host binding, matching every other
	 * callback on this device. Losing it would make the next boot fail as no-sink. */
	/* The state-2 cursor is an exact three-stage memory transaction. Keep this
	 * scope off every stateful fixture: a mask authors the key byte, HOSTDATA
	 * merges low 24-bit color without destroying it, and SRC_CMP_EQ_COLOR copies
	 * only key-zero pixels from the same hidden surface. */
	MockR100Cursor32Triplet cursor32 = {};
	cursor32.accept_upload = true;
	cursor32.accept_mask = true;
	cursor32.accept_copy = true;
	for (unsigned i = 0; i < 32u * 32u; ++i)
		cursor32.visible[i] = 0xa5a5a5a5u;
	AtiRage128ProbeDevice cursor32_cp = oversize_cp;
	AtiRage128ProbeBindR100Hostdata32(
	    &cursor32_cp, mock_r100_cursor_hostdata32, &cursor32);
	AtiRage128ProbeBindR100Mono32(
	    &cursor32_cp, mock_r100_cursor_mono32, &cursor32);
	AtiRage128ProbeBindR100TransBlt32(
	    &cursor32_cp, mock_r100_cursor_trans_blt32, &cursor32);
	cursor32_cp.r100_rbbm_guicntl = 2u;
	cursor32_cp.r100_dp_src_endian = 2u;
	cursor32_cp.r100_dp_dst_endian = 2u;

	uint32_t cursor_mask32[46] = {};
	cursor_mask32[0] = 0x000005cbu;
	cursor_mask32[2] = 0xc0289400u;
	cursor_mask32[3] = 0x53cc06fau;
	cursor_mask32[4] = 0x00a07fe8u;
	cursor_mask32[6] = 0x00200020u;
	cursor_mask32[7] = 0xffffffffu;
	cursor_mask32[10] = 0x00200020u;
	cursor_mask32[11] = 0x00000020u;
	cursor_mask32[12] = 0xffffffffu;
	cursor_mask32[44] = 0x000005cbu;
	cursor_mask32[45] = 2u;
	uint32_t cursor_upload32[1036] = {};
	cursor_upload32[0] = 0x000005b3u;
	cursor_upload32[1] = 0x00ffffffu;
	cursor_upload32[2] = 0xc4089400u;
	cursor_upload32[3] = 0x13cc36fau;
	cursor_upload32[4] = 0x00a07fe8u;
	cursor_upload32[6] = 0x00200020u;
	cursor_upload32[10] = 0x00200020u;
	cursor_upload32[11] = 0x00000400u;
	for (unsigned i = 12u; i < 1036u; ++i)
		cursor_upload32[i] = 0x11223344u;
	uint32_t cursor_copy32[14] = {
		0x00000573u,0xff000000u,0xc0089c00u,0x42cc36f3u,
		0x00a07fe8u,0x0a200020u,0x01000004u,0x00000000u,
		0xffffffffu,0x00000000u,0x008001b8u,0x00200020u,
		0x00000570u,0x00000000u
	};
	auto write_cursor32_packet = [&](const uint32_t *packet, uint32_t count) {
		for (uint32_t i = 0; i < count; ++i) {
			const uint32_t page = i / 1024u;
			const uint32_t in_page = i % 1024u;
			const uint32_t phys_page = page == 0u ? 0x3000u : 0x1000u;
			mock_write_le32(&oversize_memory,
			    oversize_memory.base + phys_page + in_page * 4u, packet[i]);
		}
	};
	auto submit_cursor32_packet = [&](AtiRage128ProbeDevice *device,
	                                  uint32_t count) {
		const uint32_t submit[] = { 0x000101ceu,0x00006000u,count };
		for (unsigned i = 0; i < 3u; ++i)
			AtiRage128ProbeWrite(device,
			    device->base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
			                           : ATI_RAGE128_PM4_FIFO_LO),
			    4, pci_bus32(submit[i]));
	};

	/* The clean first occurrence is mask then colour. Rejecting a colour upload
	 * before mask initialization prevents its low-24 merge from blessing an
	 * unknown high-byte plane as valid cursor backing. */
	MockR100Cursor32Triplet cursor32_order = {};
	cursor32_order.accept_upload = true;
	AtiRage128ProbeDevice cursor32_order_cp = oversize_cp;
	AtiRage128ProbeBindR100Hostdata32(&cursor32_order_cp,
	    mock_r100_cursor_hostdata32, &cursor32_order);
	cursor32_order_cp.r100_rbbm_guicntl = 2u;
	cursor32_order_cp.r100_dp_src_endian = 2u;
	cursor32_order_cp.r100_dp_dst_endian = 2u;
	write_cursor32_packet(cursor_upload32, 1036u);
	submit_cursor32_packet(&cursor32_order_cp, 1036u);
	CHECK(cursor32_order.upload_calls == 0u &&
	      cursor32_order_cp.r100_cursor32_stages == 0u &&
	      cursor32_order_cp.r100_cursor32_upload_accepted == 0u &&
	      cursor32_order_cp.r100_cp_last_fail == 7u);

	write_cursor32_packet(cursor_mask32, 46u);
	submit_cursor32_packet(&cursor32_cp, 46u);
	CHECK(cursor32.mask_calls == 1u &&
	      (cursor32_cp.r100_cursor32_stages & 3u) == 1u &&
	      cursor32_cp.r100_cursor32_mask_accepted == 1u &&
	      cursor32_cp.r100_cp_last_fail == 0u);
	write_cursor32_packet(cursor_upload32, 1036u);
	submit_cursor32_packet(&cursor32_cp, 1036u);
	CHECK(cursor32.upload_calls == 1u);
	CHECK((cursor32_cp.r100_cursor32_stages & 3u) == 3u);
	CHECK(cursor32_cp.r100_cursor32_upload_accepted == 1u);
	CHECK(cursor32_cp.r100_cp_last_fail == 0u);
	const uint32_t hidden_keyed = cursor32.hidden[0];
	const uint32_t hidden_copyable = cursor32.hidden[32];
	write_cursor32_packet(cursor_copy32, 14u);
	submit_cursor32_packet(&cursor32_cp, 14u);
	CHECK(cursor32.mask_calls == 1u);
	CHECK(cursor32.upload_calls == 1u);
	CHECK(cursor32.copy_calls == 1u);
	CHECK(cursor32_cp.r100_cursor32_copy_accepted == 1u);
	CHECK(cursor32.mask_contract);
	CHECK(cursor32.upload_contract);
	CHECK(cursor32.copy_contract);
	/* 0x008001b8 is DST_X_Y x=128,y=440. Keep this asymmetric capture
	 * assertion: square width/height and an in-bounds transposition previously
	 * let the low/high-half regression pass unnoticed. */
	CHECK(cursor32.last_dst_x == 128u && cursor32.last_dst_y == 440u);
	CHECK(cursor32_cp.r100_rbbm_guicntl == 2u);
	CHECK(cursor32_cp.r100_cp_last_fail == 0u);
	CHECK(hidden_keyed == 0xff332211u &&
	      hidden_copyable == 0x00332211u &&
	      cursor32.hidden[0] == hidden_keyed &&
	      cursor32.hidden[32] == hidden_copyable &&
	      cursor32.visible[0] == 0xa5a5a5a5u &&
	      cursor32.visible[32] == hidden_copyable);
	/* The measured stream reuses one colour upload for several cursor moves.
	 * A successful copy therefore proves initialized backing, but must not
	 * consume the producer validity needed by the next destination update. */
	/* Preserve the test's intended x=123,y=77 move under DST_X_Y packing. */
	cursor_copy32[10] = 0x007b004du;
	write_cursor32_packet(cursor_copy32, 14u);
	submit_cursor32_packet(&cursor32_cp, 14u);
	CHECK(cursor32.copy_calls == 2u &&
	      cursor32.last_dst_x == 123u && cursor32.last_dst_y == 77u &&
	      cursor32_cp.r100_cursor32_copy_accepted == 2u &&
	      (cursor32_cp.r100_cursor32_stages & 3u) == 3u);
	cursor_copy32[10] = 0x008001b8u;

	/* One-field near misses prove this is three exact grammars, not opcode-wide
	 * support. Prevalidation must also keep the mask's GUI bracket atomic. */
	MockR100Cursor32Triplet cursor32_negative = {};
	cursor32_negative.accept_upload = true;
	cursor32_negative.accept_mask = true;
	cursor32_negative.accept_copy = true;
	AtiRage128ProbeDevice cursor32_negative_cp = oversize_cp;
	AtiRage128ProbeBindR100Hostdata32(&cursor32_negative_cp,
	    mock_r100_cursor_hostdata32, &cursor32_negative);
	AtiRage128ProbeBindR100Mono32(&cursor32_negative_cp,
	    mock_r100_cursor_mono32, &cursor32_negative);
	AtiRage128ProbeBindR100TransBlt32(&cursor32_negative_cp,
	    mock_r100_cursor_trans_blt32, &cursor32_negative);
	cursor32_negative_cp.r100_rbbm_guicntl = 2u;
	cursor32_negative_cp.r100_dp_src_endian = 2u;
	cursor32_negative_cp.r100_dp_dst_endian = 2u;
	cursor_mask32[45] = 3u;
	write_cursor32_packet(cursor_mask32, 46u);
	submit_cursor32_packet(&cursor32_negative_cp, 46u);
	cursor_mask32[45] = 2u;
	cursor_upload32[11] = 0x000003ffu;
	write_cursor32_packet(cursor_upload32, 1036u);
	submit_cursor32_packet(&cursor32_negative_cp, 1036u);
	cursor_upload32[11] = 0x00000400u;
	cursor_copy32[6] ^= 1u;
	write_cursor32_packet(cursor_copy32, 14u);
	submit_cursor32_packet(&cursor32_negative_cp, 14u);
	cursor_copy32[6] ^= 1u;
	CHECK(cursor32_negative.mask_calls == 0u &&
	      cursor32_negative.upload_calls == 0u &&
	      cursor32_negative.copy_calls == 0u &&
	      cursor32_negative_cp.r100_rbbm_guicntl == 2u);

	/* Producer sink failures use independent devices so earlier readiness cannot
	 * turn a failed write into a convincing initialized surface. */
	MockR100Cursor32Triplet cursor32_mask_refuse = {};
	AtiRage128ProbeDevice cursor32_mask_refuse_cp = oversize_cp;
	AtiRage128ProbeBindR100Mono32(&cursor32_mask_refuse_cp,
	    mock_r100_cursor_mono32, &cursor32_mask_refuse);
	cursor32_mask_refuse_cp.r100_rbbm_guicntl = 3u;
	cursor32_mask_refuse_cp.r100_dp_src_endian = 2u;
	cursor32_mask_refuse_cp.r100_dp_dst_endian = 2u;
	write_cursor32_packet(cursor_mask32, 46u);
	submit_cursor32_packet(&cursor32_mask_refuse_cp, 46u);
	CHECK(cursor32_mask_refuse.mask_calls == 1u &&
	      cursor32_mask_refuse_cp.r100_rbbm_guicntl == 3u &&
	      cursor32_mask_refuse_cp.r100_cursor32_stages == 0u &&
	      cursor32_mask_refuse_cp.r100_cursor32_mask_accepted == 0u);

	MockR100Cursor32Triplet cursor32_upload_refuse = {};
	cursor32_upload_refuse.accept_mask = true;
	AtiRage128ProbeDevice cursor32_upload_refuse_cp = oversize_cp;
	AtiRage128ProbeBindR100Mono32(&cursor32_upload_refuse_cp,
	    mock_r100_cursor_mono32, &cursor32_upload_refuse);
	AtiRage128ProbeBindR100Hostdata32(&cursor32_upload_refuse_cp,
	    mock_r100_cursor_hostdata32, &cursor32_upload_refuse);
	cursor32_upload_refuse_cp.r100_rbbm_guicntl = 2u;
	cursor32_upload_refuse_cp.r100_dp_src_endian = 2u;
	cursor32_upload_refuse_cp.r100_dp_dst_endian = 2u;
	write_cursor32_packet(cursor_mask32, 46u);
	submit_cursor32_packet(&cursor32_upload_refuse_cp, 46u);
	const uint32_t upload_refuse_first = cursor32_upload_refuse.hidden[0];
	write_cursor32_packet(cursor_upload32, 1036u);
	submit_cursor32_packet(&cursor32_upload_refuse_cp, 1036u);
	CHECK(cursor32_upload_refuse.mask_calls == 1u &&
	      cursor32_upload_refuse.upload_calls == 1u &&
	      cursor32_upload_refuse.hidden[0] == upload_refuse_first &&
	      cursor32_upload_refuse_cp.r100_rbbm_guicntl == 2u &&
	      cursor32_upload_refuse_cp.r100_cursor32_stages == 1u &&
	      cursor32_upload_refuse_cp.r100_cursor32_upload_accepted == 0u);

	/* A refusing copy sink is downstream of exact decode but upstream of visible
	 * memory. Accept both producers first so readiness cannot hide that seam. */
	MockR100Cursor32Triplet cursor32_refuse = {};
	cursor32_refuse.accept_upload = true;
	cursor32_refuse.accept_mask = true;
	for (unsigned i = 0; i < 32u * 32u; ++i) {
		cursor32_refuse.hidden[i] = 0x5a5a5a5au;
		cursor32_refuse.visible[i] = 0xa5a5a5a5u;
	}
	AtiRage128ProbeDevice cursor32_refuse_cp = oversize_cp;
	AtiRage128ProbeBindR100Hostdata32(&cursor32_refuse_cp,
	    mock_r100_cursor_hostdata32, &cursor32_refuse);
	AtiRage128ProbeBindR100Mono32(&cursor32_refuse_cp,
	    mock_r100_cursor_mono32, &cursor32_refuse);
	AtiRage128ProbeBindR100TransBlt32(&cursor32_refuse_cp,
	    mock_r100_cursor_trans_blt32, &cursor32_refuse);
	cursor32_refuse_cp.r100_rbbm_guicntl = 2u;
	cursor32_refuse_cp.r100_dp_src_endian = 2u;
	cursor32_refuse_cp.r100_dp_dst_endian = 2u;
	const uint64_t cursor32_refuse_completed =
	    cursor32_refuse_cp.r100_cp_completed;
	write_cursor32_packet(cursor_mask32, 46u);
	submit_cursor32_packet(&cursor32_refuse_cp, 46u);
	write_cursor32_packet(cursor_upload32, 1036u);
	submit_cursor32_packet(&cursor32_refuse_cp, 1036u);
	const uint32_t cursor32_refuse_keyed = cursor32_refuse.hidden[0];
	const uint32_t cursor32_refuse_copyable = cursor32_refuse.hidden[32];
	write_cursor32_packet(cursor_copy32, 14u);
	submit_cursor32_packet(&cursor32_refuse_cp, 14u);
	CHECK(cursor32_refuse.mask_calls == 1u &&
	      cursor32_refuse.upload_calls == 1u &&
	      cursor32_refuse.copy_calls == 1u &&
	      cursor32_refuse.hidden[0] == cursor32_refuse_keyed &&
	      cursor32_refuse.hidden[32] == cursor32_refuse_copyable &&
	      cursor32_refuse.visible[0] == 0xa5a5a5a5u &&
	      cursor32_refuse.visible[32] == 0xa5a5a5a5u &&
	      cursor32_refuse_cp.r100_rbbm_guicntl == 2u &&
	      cursor32_refuse_cp.r100_cp_completed == cursor32_refuse_completed &&
	      (cursor32_refuse_cp.r100_cursor32_stages & 3u) == 3u);
	AtiRage128ProbeReset(&cursor32_cp);
	CHECK(cursor32_cp.r100_hostdata32 == mock_r100_cursor_hostdata32 &&
	      cursor32_cp.r100_mono32 == mock_r100_cursor_mono32 &&
	      cursor32_cp.r100_trans_blt32 == mock_r100_cursor_trans_blt32 &&
	      cursor32_cp.r100_cursor32_stages == 0u &&
	      cursor32_cp.r100_cursor32_mask_accepted == 0u &&
	      cursor32_cp.r100_cursor32_upload_accepted == 0u &&
	      cursor32_cp.r100_cursor32_copy_accepted == 0u);

	CHECK(oversize_cp.r100_bulk_hostdata_rejected != 0u);
	AtiRage128ProbeReset(&oversize_cp);
	CHECK(oversize_cp.r100_bulk_hostdata == mock_r100_bulk_hostdata &&
	      oversize_cp.r100_bulk_hostdata_opaque == &bulk &&
	      oversize_cp.r100_bulk_hostdata_completed == 0u &&
	      oversize_cp.r100_bulk_hostdata_rejected == 0u &&
	      oversize_cp.r100_hidden_producer_candidates[0] == 0u &&
	      oversize_cp.r100_hidden_producer_completed[0] == 0u &&
	      oversize_cp.r100_hidden_producer_rejected[0] == 0u &&
	      oversize_cp.r100_hidden_producer_band_coverage[0] == 0u &&
	      oversize_cp.r100_hidden_producer_band_last_seq[0][1] == 0u &&
	      oversize_cp.r100_hidden_consumer20_entries[0] == 0u &&
	      oversize_cp.r100_hidden_consumer20_shape_valid[0] == 0u &&
	      oversize_cp.r100_hidden_consumer20_completed[0] == 0u &&
	      oversize_cp.r100_hidden_producer_candidates[1] == 0u &&
	      oversize_cp.r100_hidden_consumer20_entries[1] == 0u &&
	      oversize_cp.r100_hidden_event_total == 0u);

	/* Above the diagnostic ceiling even GART telemetry is skipped, proving a
	 * corrupt size cannot cause a single guest-memory callback. */
	static AtiRage128ProbeDevice huge_cp = {};
	MockGuestMemory huge_memory = {};
	huge_memory.base = 0x15000000u;
	AtiRage128ProbeInit(&huge_cp);
	AtiRage128ProbeSetR100Identity(&huge_cp, true);
	AtiRage128ProbeBindR100CP(&huge_cp, true, mock_read_le32,
	                          &huge_memory, mock_gart_base, &huge_memory,
	                          NULL, NULL, NULL, NULL, NULL, NULL);
	const uint32_t huge_submit[] = { 0x000101ceu, 0x00001000u, 4097u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&huge_cp,
		    huge_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                            : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(huge_submit[i]));
	CHECK(huge_memory.read_calls == 0u && huge_cp.r100_cp_launches == 1u &&
	      huge_cp.r100_cp_completed == 0u && huge_cp.r100_cp_failures == 1u &&
	      huge_cp.r100_cp_last_fail == 1u &&
	      huge_cp.r100_cp_launch_trace_fetch[0] == 0u);

	/* A legal size at a wrapping base is also a zero-read boundary. This guards
	 * address arithmetic independently of the separate 4096-word ceiling. */
	static AtiRage128ProbeDevice wrap_cp = {};
	MockGuestMemory wrap_memory = {};
	wrap_memory.base = 0x15000000u;
	AtiRage128ProbeInit(&wrap_cp);
	AtiRage128ProbeSetR100Identity(&wrap_cp, true);
	AtiRage128ProbeBindR100CP(&wrap_cp, true, mock_read_le32, &wrap_memory,
	                          mock_gart_base, &wrap_memory, NULL, NULL,
	                          NULL, NULL, NULL, NULL);
	const uint32_t wrap_submit[] = { 0x000101ceu, 0xfffff800u, 1025u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&wrap_cp,
		    wrap_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                          : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(wrap_submit[i]));
	CHECK(wrap_memory.read_calls == 0u && wrap_cp.r100_cp_launches == 1u &&
	      wrap_cp.r100_cp_completed == 0u && wrap_cp.r100_cp_failures == 1u &&
	      wrap_cp.r100_cp_last_fail == 1u);

	/* Cursor registers are coherent zero-reset RW state, not the most recent
	 * raw bus fragment. The live NDRV writes position as two halfwords; host
	 * notification must wait for the complete register image. */
	static AtiRage128ProbeDevice cursor = {};
	CursorEdges cursor_edges = {};
	AtiRage128ProbeInit(&cursor);
	AtiRage128ProbeBindCursorOutput(&cursor, cursor_edge, &cursor_edges);
	CHECK(AtiRage128ProbeRead(&cursor, cursor.base + 0x0260u, 4) == 0);
	CHECK(AtiRage128ProbeRead(&cursor, cursor.base + 0x026cu, 4) == 0);
	AtiRage128ProbeWrite(&cursor, cursor.base + 0x026cu, 1, 0x12u);
	AtiRage128ProbeWrite(&cursor, cursor.base + 0x026du, 1, 0x34u);
	AtiRage128ProbeWrite(&cursor, cursor.base + 0x026eu, 1, 0x56u);
	CHECK(AtiRage128ProbeRead(&cursor, cursor.base + 0x026cu, 4) ==
	      0x12345600u);
	AtiRage128ProbeWrite(&cursor, cursor.base + 0x0264u, 2, 0x3402u);
	CHECK(cursor_edges.calls == 0);
	AtiRage128ProbeWrite(&cursor, cursor.base + 0x0266u, 2, 0x4501u);
	CHECK(cursor_edges.calls == 1 && cursor_edges.x == 0x145 &&
	      cursor_edges.y == 0x234 && cursor_edges.visible);
	CHECK(AtiRage128ProbeRead(&cursor, cursor.base + 0x0264u, 4) ==
	      pci_bus32(0x01450234u));
	AtiRage128ProbeWrite(&cursor, cursor.base + 0x0264u, 4,
	                     pci_bus32(0x07ff07ffu));
	CHECK(cursor_edges.calls == 2 && !cursor_edges.visible);
	AtiRage128ProbeReset(&cursor);
	CHECK(cursor.cursor_fn == cursor_edge && cursor.cursor_opaque == &cursor_edges);
	CHECK(AtiRage128ProbeRead(&cursor, cursor.base + 0x0264u, 4) == 0);

	CHECK(AtiRage128ProbeRead(&d, d.base + 0x40, 4) == 0xffffffffu);
	CHECK(d.reads == 1 && d.read_count[0x40 / 4] == 1);
	AtiRage128ProbeWrite(&d, d.base + 0x44, 4, 0x12345678);
	CHECK(d.writes == 1 && d.write_count[0x44 / 4] == 1);
	CHECK(d.last_write[0x44 / 4] == 0x12345678);
	/* Writes are census-only and never become fabricated register readback. */
	CHECK(AtiRage128ProbeRead(&d, d.base + 0x44, 4) == 0xffffffffu);
	CHECK(AtiRage128ProbeRead(&d, d.base + 0x47, 1) == 0xffu);
	CHECK(AtiRage128ProbeRead(&d, d.base + 0x46, 2) == 0xffffu);
	CHECK(AtiRage128ProbeRead(&d,
	                          d.base + ATI_RAGE128_CONFIG_REG_APER_SIZE,
	                          4) == 0xffffffffu);

	/* Fresh MEM_CNTL state is deliberately unknown and remains census data. */
	CHECK(AtiRage128ProbeRead(&d, d.base + 0x140, 1) == 0xffu);

	CHECK(AtiRage128ProbeRead(&d, d.base + 2, 4) == 0xffffffffu);
	CHECK(AtiRage128ProbeRead(&d, d.base + ATI_RAGE128_BAR2_SIZE, 4)
	      == 0xffffffffu);
	CHECK(d.invalid_accesses == 2);

	/* The summary includes explicit zero-valued PM4 census controls so silence
	 * cannot masquerade as no traffic. Leave room for those plus the trailing
	 * access ledger this fixture verifies. */
	char stats[4096];
	CHECK(AtiRage128ProbeFormatStats(&d, stats, sizeof(stats)));
	CHECK(strstr(stats, "generation=1 coherent_apertures=0 "
	                   "mem_cntl_low_byte=0/00 "
	                   "xclk_cntl=00/0000 "
	                   "ext_mem_cntl=0/00000000 "
	                   "sdram_mode=0/00000000 "
	                   "config_cntl_low=0/00 "
	                   "crtc_pix_width=0/00 "
	                   "dac_cntl=0/00000000 "
	                   "vblank_irq=0/00000000/00000000/0/0/0 "
	             "x_mpll_lane0=0/00 "
	             "ppll_ref_div_writeback=0/0/0/0000 "
	             "r100_scratch=0/0/0/00000000/00000000/0/0 "
	             "r100_cp_exec=0/0/0/0/0/00000000/0000/00000000") != NULL);
	CHECK(strstr(stats,
	             "r100_hidden={p:0/0/0/0/0[0.0.0.0],c:0/0/0/0/0;"
	             "a:0/0/0/0/0[0.0.0.0],c:0/0/0/0/0;"
	             "t:0/0/0/0/0[0.0.0.0],c:0/0/0/0/0;"
	             "f:0/0/0/0/0[0.0.0.0],c:0/0/0/0/0;e:0/0/0}") != NULL);
	CHECK(strstr(stats, "r100_cursor32=0/0/0/0 "
	                    "reads=6 writes=1 invalid=2") != NULL);
	CHECK(strstr(stats, "+0040:1") != NULL);
	CHECK(strstr(stats, "+0044:1=12345678") != NULL);
	CHECK(strstr(stats, "trace={R0040/4=ffffffff,W0044/4=12345678") != NULL);

	/* The opt-in ring retains the newest accesses in chronological order. Its
	 * reason is diagnostic, not device semantics: late game traffic must not be
	 * displaced by boot-time initialization. */
	static AtiRage128ProbeDevice ring = {};
	AtiRage128ProbeInit(&ring);
	AtiRage128ProbeSetAccessRing(&ring, true);
	for (unsigned i = 0; i < ATI_RAGE128_ACCESS_RING_CAP + 2u; ++i)
		AtiRage128ProbeWrite(&ring, ring.base + ((i & 3u) * 4u), 4, i);
	char ring_stats[8192];
	CHECK(AtiRage128ProbeFormatStats(&ring, ring_stats, sizeof(ring_stats)));
	CHECK(strstr(ring_stats, "tail={W0008/4=00000002") != NULL);
	CHECK(strstr(ring_stats, "W0004/4=00000101} total=258") != NULL);
	AtiRage128ProbeReset(&ring);
	CHECK(ring.access_ring_enabled && ring.access_ring_total == 0);

	/* A real Type-0 FIFO packet launches an indirect buffer through the PCI
	 * GART. The observer reads only headers: proving a game requested triangles
	 * is not the same as claiming the emulator drew them. */
	static AtiRage128ProbeDevice pm4 = {};
	MockGuestMemory memory = {};
	memory.base = 0x10000000u;
	AtiRage128ProbeInit(&pm4);
	AtiRage128ProbeBindPM4Observer(&pm4, true, mock_read_le32, &memory,
	                              NULL, NULL);
	const uint32_t gpu_offset = 0x000ca000u;
	const uint32_t command_phys = memory.base + 0x2000u;
	mock_write_le32(&memory, memory.base + (gpu_offset >> 12) * 4u,
	                command_phys | 1u);
	/* Author the destination defaults in-band before the draw. This mirrors how
	 * PM4 state becomes meaningful: in plain terms, the observer must remember
	 * where the guest said to draw, not infer a convenient framebuffer. */
	mock_write_le32(&memory, command_phys + 0u, 0x000105b8u);
	mock_write_le32(&memory, command_phys + 4u, 0x00008000u);
	mock_write_le32(&memory, command_phys + 8u, 0x00000068u);
	/* Author the complete 12-register context packet measured before #681
	 * triangles. Plainly, the test names the canvas and drawing rules before
	 * issuing a draw, rather than letting absent state look like zero state. */
	const uint32_t context[ATI_RAGE128_3D_CONTEXT_DWORDS] = {
	    0x0a036600u, 0x28cc36dbu,
	    0x00000000u, 0x01df027fu, 0x00594000u, 0x00010050u,
	    0x00000024u, 0x00202213u, 0x00540200u, 0x00000000u,
	    0x00000000u, 0x00ffffffu
	};
	mock_write_le32(&memory, command_phys + 12u, 0x000b0720u);
	for (unsigned i = 0; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i)
		mock_write_le32(&memory, command_phys + 16u + i * 4u, context[i]);
	/* A partial primary texture update proves that authored members accumulate
	 * without inventing the other ten. Plainly, one changed texture rule must
	 * not erase or fabricate its neighbors. */
	mock_write_le32(&memory, command_phys + 64u, 0x0003072cu);
	mock_write_le32(&memory, command_phys + 68u, 0x11223344u);
	mock_write_le32(&memory, command_phys + 72u, 0x55667788u);
	mock_write_le32(&memory, command_phys + 76u, 0x99aabbccu);
	mock_write_le32(&memory, command_phys + 80u, 0x00123000u);
	/* SDK F.24: 0x85 describes seven dwords per vertex, so three vertices plus
	 * format/control make the c016 packet. Zero vertex words are sufficient here:
	 * this observer test classifies their boundaries and never rasterizes them. */
	mock_write_le32(&memory, command_phys + 84u, 0xc0162500u);
	mock_write_le32(&memory, command_phys + 88u,
	                ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
	mock_write_le32(&memory, command_phys + 92u,
	                ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	mock_write_le32(&memory, command_phys + 180u, 0xc0009400u);
	mock_write_le32(&memory, command_phys + 184u, 0x44444444u);
	mock_write_le32(&memory, command_phys + 188u, 0x80000000u);
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(memory.base));
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(48u));
	CHECK(pm4.pci_gart_page_valid && pm4.pci_gart_page == memory.base);
	CHECK(pm4.pm4_launches == 1 && pm4.pm4_gart_failures == 0);
	CHECK(pm4.pm4_words_scanned == 6);
	CHECK(pm4.pm4_default_offset_valid && pm4.pm4_default_offset == 0x8000u);
	CHECK(pm4.pm4_default_pitch_valid && pm4.pm4_default_pitch == 0x68u);
	CHECK(pm4.pm4_3d_context_valid == 0x0fffu &&
	      pm4.pm4_3d_context[0] == 0x0a036600u &&
	      pm4.pm4_3d_context[11] == 0x00ffffffu);
	CHECK(pm4.pm4_3d_tri_alpha_st == 1 &&
	      pm4.pm4_3d_tri_bgr_alpha_st == 0 &&
	      pm4.pm4_3d_tri_other == 0);
	CHECK(pm4.pm4_3d_prim_tex_valid == 0x000fu &&
	      pm4.pm4_3d_prim_tex[0] == 0x11223344u &&
	      pm4.pm4_3d_prim_tex[3] == 0x00123000u &&
	      pm4.pm4_3d_prim_tex_base_draws == 1 &&
	      pm4.pm4_3d_prim_tex_base_draws_active == 0 &&
	      pm4.pm4_3d_prim_tex_base_draws_inactive == 1 &&
	      pm4.pm4_3d_sec_tex_base_draws == 0 &&
	      pm4.pm4_3d_sec_tex_base_draws_active == 0 &&
	      pm4.pm4_3d_sec_tex_base_draws_inactive == 0);
	CHECK(pm4.pm4_3d_shape_words[0] == 24u &&
	      pm4.pm4_3d_shape_format[0] == ATI_RAGE128_681_VC_FORMAT_ALPHA_ST &&
	      pm4.pm4_3d_shape_control[0] ==
	          ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING &&
	      pm4.pm4_3d_shape_count[0] == 1 && pm4.pm4_3d_shape_dropped == 0);
	CHECK(pm4.pm4_type3_3d_prim == 1 &&
	      pm4.pm4_type3_hostdata_blt == 1 && pm4.pm4_type3_other == 0);
	CHECK(pm4.pm4_type3_opcodes[0x25] == 1 &&
	      pm4.pm4_type3_opcodes[0x94] == 1);
	CHECK(pm4.pm4_sample_opcode[0] == 0x25 && pm4.pm4_sample_len[0] == 12);
	CHECK(pm4.pm4_sample_default_offset[0] == 0x8000u &&
	      pm4.pm4_sample_default_pitch[0] == 0x68u);
	CHECK(pm4.pm4_sample[0][0] == 0xc0162500u &&
	      pm4.pm4_sample[0][1] == ATI_RAGE128_681_VC_FORMAT_ALPHA_ST &&
	      pm4.pm4_sample[0][2] == ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	CHECK(pm4.pm4_sample_opcode[2] == 0x94 && pm4.pm4_sample_len[2] == 2);
	CHECK(pm4.pm4_malformed == 0);
		CHECK(AtiRage128ProbeFormatStats(&pm4, ring_stats, sizeof(ring_stats)));
	CHECK(strstr(ring_stats, "pm4=1 pci=1/10000000 agp=0/00000000 "
	                         "launches=1 gart_fail=0") != NULL);
	CHECK(strstr(ring_stats, "type3={25:1,94:1,other:0}") != NULL);
	CHECK(strstr(ring_stats,
	             "target3d=1/0a036600/1 tri3d=1/0/0 ctx3d=fff/") != NULL);
	CHECK(strstr(ring_stats,
	             "tex3d=000f/{cntl:11223344,comb:55667788,size:99aabbcc,") != NULL);
	CHECK(strstr(ring_stats,
	             "tex3d=000f/{cntl:11223344,comb:55667788,size:99aabbcc,off:00123000/00000000}/{draws:1,hostnear:0,paintmulti:0,upload_draws:0}") != NULL);
	CHECK(strstr(ring_stats,
	             "trishapes={24/00000085/00030034:1} dropped=0") != NULL);
	CHECK(strstr(ring_stats, "opcodes={25:1,94:1}") != NULL);
	CHECK(strstr(ring_stats,
	             "samples={25@00008000/00000068:[c0162500/00000085/00030034/") != NULL);
	/* 3D execute callback and upload provenance attribution: only a grounded
	 * HOSTDATA upload may arm the pending hint. Opcode 0x9a is paint, not an
	 * address-like shortcut to texture provenance. */
	static AtiRage128ProbeDevice prim_exec = {};
	MockGuestMemory prim_memory = {};
	MockPrim prim = {};
	MockPrimFlush prim_flush = {};
	prim_memory.base = 0x12000000u;
	const uint32_t prim_gpu_offset = 0x000cb000u;
	const uint32_t prim_phys = prim_memory.base + 0x4000u;
	AtiRage128ProbeInit(&prim_exec);
	AtiRage128ProbeBindPM4Observer(&prim_exec, true, mock_read_le32, &prim_memory,
	                              NULL, NULL);
	AtiRage128ProbeBindPM43D(&prim_exec, true, mock_prim32, &prim);
	AtiRage128ProbeBindPM43DFlush(&prim_exec, mock_prim_flush, &prim_flush);
	/* This fixture starts inside an already configured PM4 stream. Seed the
	 * exact setup prerequisite explicitly; the later Type-0 packet proves that
	 * a repeated supported author crosses and remains owned. */
	prim_exec.pm4_vc_fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
	prim_exec.pm4_vc_fpu_setup_valid = true;
	prim_exec.pm4_constant_color = 0u;
	prim_exec.pm4_constant_color_valid = true;
	CHECK(AtiRage128FpuSetupStateSupported(prim_exec.pm4_vc_fpu_setup));
	CHECK(AtiRage128FpuSetupStateSupported(0x0000015eu) &&
	      AtiRage128FpuSetupStateSupported(0x0000411eu) &&
	      AtiRage128FpuSetupStateSupported(0x00004052u) &&
	      AtiRage128FpuSetupStateSupported(0x00004056u) &&
	      AtiRage128FpuSetupStateSupported(0x0000405au));
	CHECK(!AtiRage128FpuSetupStateSupported(
	    ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD ^ 0x2u));
	CHECK(!AtiRage128FpuSetupStateSupported(
	          ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD | 0x20u) &&
	      !AtiRage128FpuSetupStateSupported(
	          ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD | 0x2000u) &&
	      !AtiRage128FpuSetupStateSupported(
	          ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD | 0x80u) &&
	      !AtiRage128FpuSetupStateSupported(
	          ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD | 0x8000u));
	CHECK(AtiRage128CombineIgnoresConstantColor(0x0418d040u) &&
	      AtiRage128CombineIgnoresConstantColor(0x0418d043u) &&
	      !AtiRage128CombineIgnoresConstantColor(0x0418d04fu));
	CHECK(AtiRage128ConstantColorPacketCrossable(3u, false, 0u, 0u));
	CHECK(!AtiRage128ConstantColorPacketCrossable(3u, false, 1u, 0u) &&
	      !AtiRage128ConstantColorPacketCrossable(3u, false, 0u, 1u));
	CHECK(!AtiRage128ConstantColorPacketCrossable(2u, false, 0u, 0u) &&
	      !AtiRage128ConstantColorPacketCrossable(3u, true, 0u, 0u));
	CHECK(!AtiRage128SecondaryTextureEnabled(0u) &&
	      AtiRage128SecondaryTextureEnabled(
	          ATI_RAGE128_MC_SRC1_SECONDARY_TEX_EN));
	/* #2852 G3D-E2: the Deus Ex 0x80000200/0xc0000200 forms stay unsupported,
	 * and are normalized only with the gate on and the secondary stage known off. */
	CHECK(!AtiRage128Scale3DStateSupported(0x80000200u) &&
	      !AtiRage128Scale3DStateSupported(0xc0000200u));
	CHECK(AtiRage128AdmitTexCacheSplit(0x80000200u, true, 0u, true) ==
	          0x80000000u &&
	      AtiRage128AdmitTexCacheSplit(0xc0000200u, true, 0u, true) ==
	          0xc0000000u);
	CHECK(AtiRage128AdmitTexCacheSplit(0x80000200u, false, 0u, true) ==
	          0x80000200u &&
	      AtiRage128AdmitTexCacheSplit(0x80000200u, true, 0u, false) ==
	          0x80000200u &&
	      AtiRage128AdmitTexCacheSplit(0x80000200u, true,
	          ATI_RAGE128_MC_SRC1_SECONDARY_TEX_EN, true) == 0x80000200u &&
	      AtiRage128AdmitTexCacheSplit(0x80000202u, true, 0u, true) ==
	          0x80000202u &&
	      AtiRage128AdmitTexCacheSplit(0x00000200u, true, 0u, true) ==
	          0x00000200u &&
	      AtiRage128AdmitTexCacheSplit(0x80000000u, true, 0u, true) ==
	          0x80000000u);
	/* #2852 G3D-E2: ring-walk list/fan/strip expansion (SDK F.25.4-F.25.6). */
	{
		uint32_t in[5] = {10u, 11u, 12u, 13u, 14u};
		uint32_t out[16] = {};
		/* fan of 5 (dwpv=1): (0,1,2)(0,2,3)(0,3,4) */
		CHECK(AtiRage128ExpandRingTopology(0x00050035u, 1u, in, 5u, out, 16u)
		      == 9u && out[0] == 10u && out[1] == 11u && out[2] == 12u &&
		      out[3] == 10u && out[4] == 12u && out[5] == 13u &&
		      out[6] == 10u && out[7] == 13u && out[8] == 14u);
		/* strip of 5: odd triangle swaps first two verts (t+1,t,t+2) to preserve
		 * winding and flat-shading provoking vertex: (0,1,2)(2,1,3)(2,3,4). */
		CHECK(AtiRage128ExpandRingTopology(0x00050036u, 1u, in, 5u, out, 16u)
		      == 9u && out[0] == 10u && out[1] == 11u && out[2] == 12u &&
		      out[3] == 12u && out[4] == 11u && out[5] == 13u &&
		      out[6] == 12u && out[7] == 13u && out[8] == 14u);
		uint32_t list[6] = {1u, 2u, 3u, 4u, 5u, 6u};
		CHECK(AtiRage128ExpandRingTopology(0x00030034u, 2u, list, 6u, out, 16u)
		      == 6u && out[5] == 6u);
		/* Refusals: NUM_VERTEX mismatch, list not a multiple of 3, indexed
		 * walk, type-2, partial vertex, too few vertices, small capacity. */
		CHECK(AtiRage128ExpandRingTopology(0x00040035u, 1u, in, 5u, out, 16u) == 0u &&
		      AtiRage128ExpandRingTopology(0x00050034u, 1u, in, 5u, out, 16u) == 0u &&
		      AtiRage128ExpandRingTopology(0x00050015u, 1u, in, 5u, out, 16u) == 0u &&
		      AtiRage128ExpandRingTopology(0x00050037u, 1u, in, 5u, out, 16u) == 0u &&
		      AtiRage128ExpandRingTopology(0x00020035u, 2u, in, 5u, out, 16u) == 0u &&
		      AtiRage128ExpandRingTopology(0x00020035u, 1u, in, 2u, out, 16u) == 0u &&
		      AtiRage128ExpandRingTopology(0x00050035u, 1u, in, 5u, out, 8u) == 0u);
	}
	CHECK(AtiRage128FullDestinationWriteMaskPacketCrossable(
	          1u, false, ATI_RAGE128_DP_WRITE_MSK_ALL));
	CHECK(!AtiRage128FullDestinationWriteMaskPacketCrossable(
	          1u, false, 0xfffffffeu) &&
	      !AtiRage128FullDestinationWriteMaskPacketCrossable(
	          2u, false, ATI_RAGE128_DP_WRITE_MSK_ALL) &&
	      !AtiRage128FullDestinationWriteMaskPacketCrossable(
	          1u, true, ATI_RAGE128_DP_WRITE_MSK_ALL));
	CHECK(AtiRage128InactiveSecondaryTexturePacketCrossable(
	          2u, false, 0x01038081u, 0x0818e04fu, 0u, true));
	CHECK(!AtiRage128InactiveSecondaryTexturePacketCrossable(
	          2u, false, 0x01038081u, 0x0818e04fu, 0u, false) &&
	      !AtiRage128InactiveSecondaryTexturePacketCrossable(
	          2u, false, 0x01038081u, 0x0818e04fu,
	          ATI_RAGE128_MC_SRC1_SECONDARY_TEX_EN, true) &&
	      !AtiRage128InactiveSecondaryTexturePacketCrossable(
	          2u, true, 0x01038081u, 0x0818e04fu, 0u, true) &&
	      !AtiRage128InactiveSecondaryTexturePacketCrossable(
	          2u, false, 0x01038080u, 0x0818e04fu, 0u, true));
	mock_write_le32(&prim_memory, prim_memory.base + (prim_gpu_offset >> 12) * 4u,
	               prim_phys | 1u);
	mock_write_le32(&prim_memory, prim_phys + 0u, 0x000105b8u);
	mock_write_le32(&prim_memory, prim_phys + 4u, 0x00008000u);
	mock_write_le32(&prim_memory, prim_phys + 8u, 0x00000068u);
	mock_write_le32(&prim_memory, prim_phys + 12u, 0x000b0720u);
	for (unsigned i = 0; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i)
		mock_write_le32(&prim_memory, prim_phys + 16u + i * 4u,
		               context[i]);
	mock_write_le32(&prim_memory, prim_phys + 64u, 0x0003072cu);
	mock_write_le32(&prim_memory, prim_phys + 68u, 0x11223344u);
	mock_write_le32(&prim_memory, prim_phys + 72u, 0x55667788u);
	mock_write_le32(&prim_memory, prim_phys + 76u, 0x99aabbccu);
	mock_write_le32(&prim_memory, prim_phys + 80u, 0x00123000u);
	mock_write_le32(&prim_memory, prim_phys + 84u, 0xc0009400u);
	mock_write_le32(&prim_memory, prim_phys + 88u, 0x00123010u);
	mock_write_le32(&prim_memory, prim_phys + 92u, 0xc0009a00u);
	mock_write_le32(&prim_memory, prim_phys + 96u, 0x00123020u);
	mock_write_le32(&prim_memory, prim_phys + 100u, 0xc0022500u);
	mock_write_le32(&prim_memory, prim_phys + 104u,
	               ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
	mock_write_le32(&prim_memory, prim_phys + 108u,
	               ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	mock_write_le32(&prim_memory, prim_phys + 112u, 0u);
	mock_write_le32(&prim_memory, prim_phys + 116u, 0xc0022500u);
	mock_write_le32(&prim_memory, prim_phys + 120u,
	               ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
	mock_write_le32(&prim_memory, prim_phys + 124u,
	               ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	mock_write_le32(&prim_memory, prim_phys + 128u, 0u);
	/* A multi-register Type-0 write outside the copied context/primary-texture
	 * blocks remains a barrier. Distinct words prove the flush descriptor does
	 * not collapse a tuple to its endpoints. The Type-2 NOP keeps IB size even. */
	mock_write_le32(&prim_memory, prim_phys + 132u, 0x00020000u);
	mock_write_le32(&prim_memory, prim_phys + 136u, 0xdeadbeefu);
	mock_write_le32(&prim_memory, prim_phys + 140u, 0xcafebabeu);
	mock_write_le32(&prim_memory, prim_phys + 144u, 0xfeedfaceu);
	mock_write_le32(&prim_memory, prim_phys + 148u, 0x80000000u);
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PCI_GART_PAGE,
	                   4, pci_bus32(prim_memory.base));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_HI,
	                   4, pci_bus32(prim_gpu_offset));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(38u));
		CHECK(AtiRage128ProbeFormatStats(&prim_exec, ring_stats, sizeof(ring_stats)));
	CHECK(prim_exec.pm4_3d_prim_accepted == 2);
	CHECK(prim_exec.pm4_3d_adjacent_runs == 1u &&
	      prim_exec.pm4_3d_adjacent_primitives == 2u &&
	      prim_exec.pm4_3d_adjacent_multi_runs == 1u &&
	      prim_exec.pm4_3d_adjacent_multi_primitives == 2u &&
	      prim_exec.pm4_3d_adjacent_run_max == 2u &&
	      prim_exec.pm4_3d_adjacent_break_packet == 1u &&
	      prim_exec.pm4_3d_adjacent_break_reject == 0u &&
	      prim_exec.pm4_3d_adjacent_break_launch_exit == 0u);
	CHECK(prim_exec.pm4_3d_batch_runs == 1u &&
	      prim_exec.pm4_3d_batch_primitives == 2u &&
	      prim_exec.pm4_3d_batch_multi_runs == 1u &&
	      prim_exec.pm4_3d_batch_multi_primitives == 2u &&
	      prim_exec.pm4_3d_batch_run_max == 2u &&
	      prim_exec.pm4_3d_batch_break_packet == 1u &&
	      prim_exec.pm4_3d_batch_break_reject == 0u &&
	      prim_exec.pm4_3d_batch_break_launch_exit == 0u &&
	      prim_exec.pm4_3d_batch_inflight == 0u);
	CHECK(prim_flush.packet_type[0] == 1u &&
	      prim_flush.packet_type[1] == 0u && prim_flush.packet_type[2] == 0u &&
	      prim_flush.packet_type[3] == 0u &&
	      prim_flush.last_header == 0x00020000u &&
	      prim_flush.last_payload == 3u &&
	      prim_flush.last_first_value == 0xdeadbeefu &&
	      prim_flush.last_second_value == 0xcafebabeu &&
	      prim_flush.last_last_value == 0xfeedfaceu);
	CHECK(prim_flush.calls == 1u &&
	      prim_flush.reason[ATI_RAGE128_PRIM_FLUSH_PACKET] == 1u &&
	      prim_flush.reason[ATI_RAGE128_PRIM_FLUSH_REJECT] == 0u &&
	      prim_flush.reason[ATI_RAGE128_PRIM_FLUSH_LAUNCH_EXIT] == 0u);
	/* Neither short packet is a valid SDK F.11 upload. The malformed-length 0x9a
	 * remains observable as paint family OTHER but cannot arm a texture draw. */
	CHECK(prim_exec.pm4_3d_hostdata_near_tex_base == 0);
	CHECK(prim_exec.pm4_paint_multi_total == 1 &&
	      prim_exec.pm4_paint_multi_family[ATI_RAGE128_PAINT_MULTI_OTHER] == 1);
	CHECK(prim_exec.pm4_3d_prim_tex_base_draws_active == 0);
	CHECK(prim_exec.pm4_3d_prim_tex_base_draws_inactive == 2);
	CHECK(prim_exec.pm4_3d_sec_tex_base_draws == 0);
	CHECK(prim_exec.pm4_3d_sec_tex_base_draws_active == 0);
	CHECK(prim_exec.pm4_3d_sec_tex_base_draws_inactive == 0);
	CHECK(prim_exec.pm4_3d_tex_upload_near_base_draws == 0);
	CHECK(prim.calls == 2);
	CHECK(prim.format == ATI_RAGE128_681_VC_FORMAT_ALPHA_ST &&
	      prim.control == ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING &&
	      prim.context_valid == 0x0fffu &&
	      memcmp(prim.context, context, sizeof(context)) == 0 &&
	      prim.context[ATI_RAGE128_CTX_TEX_CNTL] == context[7] &&
	      prim.prim_tex_cntl == 0x11223344u);
	CHECK(!prim_exec.pm4_3d_tex_upload_near_base_pending);
	CHECK(AtiRage128ProbeFormatStats(&prim_exec, ring_stats, sizeof(ring_stats)));
	CHECK(strstr(ring_stats,
		             "pm4=1 pci=1/12000000 agp=0/00000000 launches=1 gart_fail=0") != NULL);
CHECK(strstr(ring_stats,
		             "type3={25:2,94:1,other:1}") != NULL);
	CHECK(strstr(ring_stats,
		             "target3d=1/0a036600/2 tri3d=0/0/2") != NULL);
	CHECK(strstr(ring_stats,
	             "tex3d=000f/{cntl:11223344,comb:55667788,size:99aabbcc,off:00123000/00000000}/{draws:2,hostnear:0,paintmulti:1,upload_draws:0}") != NULL);
	CHECK(strstr(ring_stats,
	             "prim3d_adjacent={runs:1,primitives:2,multi:1/2,max:2,breaks:1/0/0}") != NULL);
	CHECK(strstr(ring_stats,
	             "prim3d_batch_upper={runs:1,primitives:2,multi:1/2,max:2,breaks:1/0/0,inflight:0,conserve:1}") != NULL);

	/* Owned per-draw state makes decoded Type-0 register writes and Type-2 NOPs
	 * safe to cross. Strict adjacency sees two singleton runs; the bounded host
	 * upper limit retains one ordered pair until the following Type-1 barrier. */
	mock_write_le32(&prim_memory, prim_phys + 200u, 0xc0022500u);
	mock_write_le32(&prim_memory, prim_phys + 204u,
	               ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
	mock_write_le32(&prim_memory, prim_phys + 208u,
	               ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	mock_write_le32(&prim_memory, prim_phys + 212u, 0u);
	mock_write_le32(&prim_memory, prim_phys + 216u, 0x80000000u);
	mock_write_le32(&prim_memory, prim_phys + 220u, 0x00000720u);
	mock_write_le32(&prim_memory, prim_phys + 224u, context[0]);
	/* Exact one-dword PC_PURGE_GUI is a cache barrier the coherent host batch
	 * fulfills internally; it must not split the surrounding accepted draws. */
	mock_write_le32(&prim_memory, prim_phys + 228u,
	               ATI_RAGE128_PC_GUI_CTLSTAT / 4u);
	mock_write_le32(&prim_memory, prim_phys + 232u,
	               ATI_RAGE128_PC_PURGE_GUI);
	/* The exact measured FLUSH_7 zero form orders the same admitted host command
	 * and cannot split it; a different form has no such permission. */
	mock_write_le32(&prim_memory, prim_phys + 236u,
	               ATI_RAGE128_FLUSH_7 / 4u);
	mock_write_le32(&prim_memory, prim_phys + 240u, 0u);
	/* Core 3D state is copied into the following request, so its exact observed
	 * texture-alpha forms can cross without being treated as equivalent. */
	mock_write_le32(&prim_memory, prim_phys + 244u,
	               ATI_RAGE128_SCALE_3D_CNTL / 4u);
	mock_write_le32(&prim_memory, prim_phys + 248u,
	               ATI_RAGE128_SCALE_SRC_3D_SEL |
	                   ATI_RAGE128_SCALE_TEX_MAP_AEN);
	/* The measured stencil-disabled/full-plane tuple is semantically inert for
	 * this already stencil-disabled renderer lane and preserves the same batch. */
	mock_write_le32(&prim_memory, prim_phys + 252u,
	               0x00010000u | ATI_RAGE128_STEN_REF_MASK_C / 4u);
	mock_write_le32(&prim_memory, prim_phys + 256u,
	               ATI_RAGE128_STEN_DISABLED_MASK);
	mock_write_le32(&prim_memory, prim_phys + 260u,
	               ATI_RAGE128_PLANE_3D_ALL);
	/* PM4 regenerates this setup output for the following primitive. Only the
	 * measured ordinary zero form may therefore cross the host batch. */
	mock_write_le32(&prim_memory, prim_phys + 264u,
	               ATI_RAGE128_SETUP_CNTL_PM4 / 4u);
	mock_write_le32(&prim_memory, prim_phys + 268u, 0u);
	/* Exact both-winding Gouraud setup matches the admitted rasterizers. */
	mock_write_le32(&prim_memory, prim_phys + 272u,
	               ATI_RAGE128_PM4_VC_FPU_SETUP / 4u);
	mock_write_le32(&prim_memory, prim_phys + 276u,
	               ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD);
	/* The admitted combine words do not select constant color, but the live
	 * register still travels with the following draw. Cross only the authentic
	 * three-word shape whose two trailing words are exact zero. */
	mock_write_le32(&prim_memory, prim_phys + 280u,
	               0x00020000u | ATI_RAGE128_CONSTANT_COLOR_C / 4u);
	mock_write_le32(&prim_memory, prim_phys + 284u, 0x36363222u);
	mock_write_le32(&prim_memory, prim_phys + 288u, 0u);
	mock_write_le32(&prim_memory, prim_phys + 292u, 0u);
	/* DP_WRITE_MSK all-ones leaves every destination bit writable. */
	mock_write_le32(&prim_memory, prim_phys + 296u,
	               ATI_RAGE128_DP_WRITE_MSK / 4u);
	mock_write_le32(&prim_memory, prim_phys + 300u,
	               ATI_RAGE128_DP_WRITE_MSK_ALL);
	mock_write_le32(&prim_memory, prim_phys + 304u, 0xc0022500u);
	mock_write_le32(&prim_memory, prim_phys + 308u,
	               ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
	mock_write_le32(&prim_memory, prim_phys + 312u,
	               ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	mock_write_le32(&prim_memory, prim_phys + 316u, 0u);
	/* A partial plane mask is outside the measured contract and must close the
	 * run. This pins the fail-closed side of the exact tuple predicate. */
	mock_write_le32(&prim_memory, prim_phys + 320u,
	               0x00010000u | ATI_RAGE128_STEN_REF_MASK_C / 4u);
	mock_write_le32(&prim_memory, prim_phys + 324u,
	               ATI_RAGE128_STEN_DISABLED_MASK);
	mock_write_le32(&prim_memory, prim_phys + 328u, 0xfffffffeu);
	mock_write_le32(&prim_memory, prim_phys + 332u, 0x40000000u);
	mock_write_le32(&prim_memory, prim_phys + 336u, 0u);
	mock_write_le32(&prim_memory, prim_phys + 340u, 0u);
	mock_write_le32(&prim_memory, prim_phys + 344u, 0x80000000u);
	mock_write_le32(&prim_memory, prim_phys + 348u, 0x80000000u);
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_HI,
	                   4, pci_bus32(prim_gpu_offset + 200u));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(38u));
	CHECK(prim.calls == 4u && prim_exec.pm4_3d_prim_accepted == 4u);
	CHECK(prim_exec.pm4_3d_adjacent_runs == 3u &&
	      prim_exec.pm4_3d_adjacent_primitives == 4u &&
	      prim_exec.pm4_3d_adjacent_multi_runs == 1u &&
	      prim_exec.pm4_3d_adjacent_multi_primitives == 2u &&
	      prim_exec.pm4_3d_adjacent_break_packet == 3u);
	CHECK(prim_exec.pm4_3d_batch_runs == 2u &&
	      prim_exec.pm4_3d_batch_primitives == 4u &&
	      prim_exec.pm4_3d_batch_multi_runs == 2u &&
	      prim_exec.pm4_3d_batch_multi_primitives == 4u &&
	      prim_exec.pm4_3d_batch_run_max == 2u &&
	      prim_exec.pm4_3d_batch_break_packet == 2u &&
	      prim_exec.pm4_3d_batch_cross_purge_gui == 1u &&
	      prim_exec.pm4_3d_batch_cross_flush7 == 1u &&
	      prim_exec.pm4_3d_batch_cross_scale3d == 1u &&
	      prim_exec.pm4_3d_batch_cross_dp_write_mask_all == 1u &&
	      prim_exec.pm4_3d_batch_cross_full_masks == 1u &&
	      prim_exec.pm4_3d_batch_cross_setup_pm4 == 1u &&
	      prim_exec.pm4_3d_batch_cross_fpu_setup == 1u &&
	      prim_exec.pm4_3d_batch_cross_constant_color == 1u &&
	      prim_exec.pm4_3d_batch_inflight == 0u);
	CHECK(prim.scale_3d_cntl ==
	      (ATI_RAGE128_SCALE_SRC_3D_SEL | ATI_RAGE128_SCALE_TEX_MAP_AEN));
	CHECK(prim.fpu_setup_valid &&
	      prim.fpu_setup == ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD);
	CHECK(prim_exec.pm4_vc_fpu_setup_valid &&
	      prim_exec.pm4_vc_fpu_setup ==
	          ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD);
	CHECK(prim.constant_color_valid && prim.constant_color == 0x36363222u &&
	      prim_exec.pm4_constant_color_valid &&
	      prim_exec.pm4_constant_color == 0x36363222u);
	CHECK(prim_flush.packet_type[0] == 2u &&
	      prim_flush.packet_type[1] == 0u && prim_flush.packet_type[2] == 0u &&
	      prim_flush.packet_type[3] == 0u);
	CHECK(prim_flush.calls == 2u &&
	      prim_flush.reason[ATI_RAGE128_PRIM_FLUSH_PACKET] == 2u);
	CHECK(prim_flush.last_header ==
	          (0x00010000u | ATI_RAGE128_STEN_REF_MASK_C / 4u) &&
	      prim_flush.last_payload == 2u &&
	      prim_flush.last_first_value == ATI_RAGE128_STEN_DISABLED_MASK &&
	      prim_flush.last_second_value == 0xfffffffeu &&
	      prim_flush.last_last_value == 0xfffffffeu);

	/* A sink rejection terminates an already accepted adjacent run before the
	 * list exits. This covers a draw the sink did not execute; a host callback
	 * that itself invokes the CPU oracle must flush its own queue first. */
	prim.reject_call = 6u;
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_HI,
	                   4, pci_bus32(prim_gpu_offset + 100u));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(8u));
	prim.reject_call = 0u;
	CHECK(prim.calls == 6u && prim_exec.pm4_3d_prim_accepted == 5u &&
	      prim_exec.pm4_3d_prim_rejected == 1u &&
	      prim_exec.pm4_3d_prim_reject_sink == 1u);
	CHECK(prim_exec.pm4_3d_adjacent_runs == 4u &&
	      prim_exec.pm4_3d_adjacent_primitives == 5u &&
	      prim_exec.pm4_3d_adjacent_multi_runs == 1u &&
	      prim_exec.pm4_3d_adjacent_multi_primitives == 2u &&
	      prim_exec.pm4_3d_adjacent_run_max == 2u &&
	      prim_exec.pm4_3d_adjacent_break_packet == 3u &&
	      prim_exec.pm4_3d_adjacent_break_reject == 1u &&
	      prim_exec.pm4_3d_adjacent_break_launch_exit == 0u);
	CHECK(prim_exec.pm4_3d_batch_runs == 3u &&
	      prim_exec.pm4_3d_batch_primitives == 5u &&
	      prim_exec.pm4_3d_batch_multi_runs == 2u &&
	      prim_exec.pm4_3d_batch_multi_primitives == 4u &&
	      prim_exec.pm4_3d_batch_run_max == 2u &&
	      prim_exec.pm4_3d_batch_break_packet == 2u &&
	      prim_exec.pm4_3d_batch_break_reject == 1u &&
	      prim_exec.pm4_3d_batch_break_launch_exit == 0u &&
	      prim_exec.pm4_3d_batch_inflight == 0u);
	CHECK(prim_flush.calls == 3u &&
	      prim_flush.reason[ATI_RAGE128_PRIM_FLUSH_PACKET] == 2u &&
	      prim_flush.reason[ATI_RAGE128_PRIM_FLUSH_REJECT] == 1u &&
	      prim_flush.reason[ATI_RAGE128_PRIM_FLUSH_LAUNCH_EXIT] == 0u);

	/* A non-draw Type-3 packet after an accepted primitive is classified by its
	 * exact opcode. The trailing Type-2 only makes the IB length valid and must
	 * not create a second barrier after the live run has already closed. */
	mock_write_le32(&prim_memory, prim_phys + 300u, 0xc0022500u);
	mock_write_le32(&prim_memory, prim_phys + 304u,
	               ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
	mock_write_le32(&prim_memory, prim_phys + 308u,
	               ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	mock_write_le32(&prim_memory, prim_phys + 312u, 0u);
	mock_write_le32(&prim_memory, prim_phys + 316u, 0xc0039100u);
	mock_write_le32(&prim_memory, prim_phys + 320u, 0u);
	mock_write_le32(&prim_memory, prim_phys + 324u, 0u);
	mock_write_le32(&prim_memory, prim_phys + 328u, 0u);
	mock_write_le32(&prim_memory, prim_phys + 332u, 0u);
	mock_write_le32(&prim_memory, prim_phys + 336u, 0x80000000u);
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_HI,
	                   4, pci_bus32(prim_gpu_offset + 300u));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(10u));
	CHECK(prim.calls == 7u && prim_exec.pm4_3d_prim_accepted == 6u);
	CHECK(prim_exec.pm4_3d_batch_runs == 4u &&
	      prim_exec.pm4_3d_batch_primitives == 6u &&
	      prim_exec.pm4_3d_batch_break_packet == 3u &&
	      prim_exec.pm4_3d_batch_break_reject == 1u);
	CHECK(prim_flush.packet_type[0] == 2u &&
	      prim_flush.packet_type[1] == 0u && prim_flush.packet_type[2] == 0u &&
	      prim_flush.packet_type[3] == 1u &&
	      ((prim_flush.last_header >> 8u) & 0xffu) == 0x91u &&
	      prim_flush.last_payload == 4u && prim_flush.last_first_value == 0u &&
	      prim_flush.last_second_value == 0u &&
	      prim_flush.last_last_value == 0u);
	CHECK(prim_flush.calls == 4u &&
	      prim_flush.reason[ATI_RAGE128_PRIM_FLUSH_PACKET] == 3u);

	/* CNTL_PAINT_MULTI census positive controls. Author defaults and Z state in
	 * the same IB, then exercise exact c004 explicit-pitch, exact c003 default,
	 * and an unclassified length. This proves a zero overlap means no match, not
	 * that the decoder or context join silently failed to fire. */
	static AtiRage128ProbeDevice paint_census = {};
	static MockGuestMemory paint_census_memory = {};
	paint_census_memory.base = 0x15000000u;
	const uint32_t paint_census_gpu = 0x000ce000u;
	const uint32_t paint_census_phys = paint_census_memory.base + 0x3000u;
	AtiRage128ProbeInit(&paint_census);
	AtiRage128ProbeBindPM4Observer(&paint_census, true, mock_read_le32,
	                              &paint_census_memory, NULL, NULL);
	mock_write_le32(&paint_census_memory,
	                paint_census_memory.base + (paint_census_gpu >> 12u) * 4u,
	                paint_census_phys | 1u);
	mock_write_le32(&paint_census_memory, paint_census_phys + 0u, 0x000105b8u);
	mock_write_le32(&paint_census_memory, paint_census_phys + 4u, 0x00008000u);
	mock_write_le32(&paint_census_memory, paint_census_phys + 8u, 0x00000050u);
	const uint32_t paint_context[ATI_RAGE128_3D_CONTEXT_DWORDS] = {
	    0u, 0u, 0u, 0u, 0x00008000u, 0x00010050u,
	    0u, 0u, 0u, 0u, 0u, 0u
	};
	mock_write_le32(&paint_census_memory, paint_census_phys + 12u,
	                0x000b0720u);
	for (unsigned i = 0; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i)
		mock_write_le32(&paint_census_memory,
		                paint_census_phys + (16u + i * 4u), paint_context[i]);
	const uint32_t explicit_cursor = 16u;
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + explicit_cursor * 4u, 0xc0049a00u);
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + (explicit_cursor + 1u) * 4u,
	                0x52f033d2u);
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + (explicit_cursor + 2u) * 4u,
	                0x8a000400u);
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + (explicit_cursor + 3u) * 4u,
	                0x00112233u);
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + (explicit_cursor + 4u) * 4u,
	                0x0014000au);
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + (explicit_cursor + 5u) * 4u,
	                0x0028001eu);
	const uint32_t default_cursor = explicit_cursor + 6u;
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + default_cursor * 4u, 0xc0039a00u);
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + (default_cursor + 1u) * 4u,
	                0x52f033d2u);
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + (default_cursor + 2u) * 4u,
	                0x00445566u);
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + (default_cursor + 3u) * 4u,
	                0x0014000au);
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + (default_cursor + 4u) * 4u,
	                0x0028001eu);
	const uint32_t other_cursor = default_cursor + 5u;
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + other_cursor * 4u, 0xc0009a00u);
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + (other_cursor + 1u) * 4u,
	                0xdeadbeefu);
	/* PM4 indirect sizes are even. A Type-2 NOP pads the synthetic 29-word
	 * stream without adding another paint family or altering authored state. */
	mock_write_le32(&paint_census_memory,
	                paint_census_phys + (other_cursor + 2u) * 4u,
	                0x80000000u);
	AtiRage128ProbeWrite(&paint_census,
	                     paint_census.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(paint_census_memory.base));
	AtiRage128ProbeWrite(&paint_census,
	                     paint_census.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&paint_census,
	                     paint_census.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(paint_census_gpu));
	AtiRage128ProbeWrite(&paint_census,
	                     paint_census.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(other_cursor + 3u));
	CHECK(paint_census.pm4_paint_multi_total == 3u &&
	      paint_census.pm4_paint_multi_family[
	          ATI_RAGE128_PAINT_MULTI_EXPLICIT_DST] == 1u &&
	      paint_census.pm4_paint_multi_family[
	          ATI_RAGE128_PAINT_MULTI_DEFAULT_DST] == 1u &&
	      paint_census.pm4_paint_multi_family[
	          ATI_RAGE128_PAINT_MULTI_OTHER] == 1u);
	CHECK(paint_census.pm4_paint_multi_explicit_pitch == 1u &&
	      paint_census.pm4_paint_multi_tiled == 1u &&
	      paint_census.pm4_paint_multi_dst_datatype[3] == 2u &&
	      paint_census.pm4_paint_multi_z_valid == 2u &&
	      paint_census.pm4_paint_multi_z_overlap == 2u &&
	      paint_census.pm4_paint_multi_z_exact == 1u &&
	      paint_census.pm4_paint_multi_read_fail == 0u);
	CHECK(paint_census.pm4_paint_multi_sample_count == 2u &&
	      paint_census.pm4_paint_multi_samples[0].family ==
	          ATI_RAGE128_PAINT_MULTI_EXPLICIT_DST &&
	      paint_census.pm4_paint_multi_samples[0].dst_base == 0x8000u &&
	      paint_census.pm4_paint_multi_samples[0].dst_pitch == 640u &&
	      paint_census.pm4_paint_multi_samples[0].color == 0x00112233u &&
	      paint_census.pm4_paint_multi_samples[0].x == 20u &&
	      paint_census.pm4_paint_multi_samples[0].y == 10u &&
	      paint_census.pm4_paint_multi_samples[0].width == 40u &&
	      paint_census.pm4_paint_multi_samples[0].height == 30u &&
	      paint_census.pm4_paint_multi_samples[0].dst_valid == 1u &&
	      paint_census.pm4_paint_multi_samples[0].z_exact == 1u &&
	      paint_census.pm4_paint_multi_samples[1].family ==
	          ATI_RAGE128_PAINT_MULTI_DEFAULT_DST &&
	      paint_census.pm4_paint_multi_samples[1].z_exact == 0u);
	CHECK(AtiRage128ProbeFormatStats(&paint_census, ring_stats,
	                                 sizeof(ring_stats)) &&
	      strstr(ring_stats,
	          "paintmulti={total:3,family:1/1/1/0,explicit:1,tiled:1,z:2/2/1,read:0,lengths:[6:1,5:1,2:1]") != NULL &&
	      strstr(ring_stats, "dt:[3:2]") != NULL &&
	      strstr(ring_stats,
	          "1/2/c0049a00/g52f033d2/p8a000400/cl00000000-00000000") != NULL);

	/* Exact Apple Ps c006 Z clear. The callback is separate from visible paint,
	 * and every near-family mutation must remain a counted no-op. */
	static AtiRage128ProbeDevice depth_clear = {};
	static MockGuestMemory depth_clear_memory = {};
	MockDepthClear16 depth_clear_sink = {};
	depth_clear_sink.accept = true;
	depth_clear_memory.base = 0x16000000u;
	const uint32_t depth_clear_gpu = 0x000cf000u;
	const uint32_t depth_clear_phys = depth_clear_memory.base + 0x3000u;
	AtiRage128ProbeInit(&depth_clear);
	AtiRage128ProbeBindPM4Observer(&depth_clear, true, mock_read_le32,
	                              &depth_clear_memory, NULL, NULL);
	AtiRage128ProbeBindPM4DepthClear16(
	    &depth_clear, true, mock_depth_clear16, &depth_clear_sink);
	depth_clear.pm4_3d_context_valid = (uint16_t)(
	    (1u << ATI_RAGE128_CTX_Z_OFFSET) |
	    (1u << ATI_RAGE128_CTX_Z_PITCH));
	depth_clear.pm4_3d_context[ATI_RAGE128_CTX_Z_OFFSET] = 0x002c0000u;
	depth_clear.pm4_3d_context[ATI_RAGE128_CTX_Z_PITCH] = 0x00010050u;
	mock_write_le32(&depth_clear_memory,
	                depth_clear_memory.base + (depth_clear_gpu >> 12u) * 4u,
	                depth_clear_phys | 1u);
	/* Program the synthetic GART base as well as its PTE. Omitting this write
	 * makes the observer silently miss the packet, which is indistinguishable
	 * from a fail-closed decoder unless the positive sink is required to fire. */
	AtiRage128ProbeWrite(&depth_clear,
	                     depth_clear.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(depth_clear_memory.base));
	static const uint32_t ps_depth_clear[8] = {
	    0xc0069a00u, 0x12f033dau, 0x8a016000u, 0x00000000u,
	    0x01df027fu, 0xffffffffu, 0x00000000u, 0x028001e0u
	};
	for (unsigned i = 0; i < 8u; ++i)
		mock_write_le32(&depth_clear_memory,
		                depth_clear_phys + i * 4u, ps_depth_clear[i]);
	auto submit_depth_clear = [&]() {
		AtiRage128ProbeWrite(&depth_clear,
		                     depth_clear.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&depth_clear,
		                     depth_clear.base + ATI_RAGE128_PM4_FIFO_HI,
		                     4, pci_bus32(depth_clear_gpu));
		AtiRage128ProbeWrite(&depth_clear,
		                     depth_clear.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(8u));
	};
	submit_depth_clear();
	CHECK(depth_clear_sink.calls == 1u &&
	      depth_clear_sink.offset == 0x002c0000u &&
	      depth_clear_sink.pitch == 640u && depth_clear_sink.tiled &&
	      depth_clear_sink.x == 0u && depth_clear_sink.y == 0u &&
	      depth_clear_sink.width == 640u && depth_clear_sink.height == 480u &&
	      depth_clear_sink.depth == 0xffffu &&
	      depth_clear.pm4_depth_clear_accepted == 1u &&
	      depth_clear.pm4_depth_clear_rejected == 0u &&
	      depth_clear.pm4_paint_multi_family[
	          ATI_RAGE128_PAINT_MULTI_CLIPPED_DST] == 1u);
	/* Each mutation fires one distinct reason and never crosses the callback. */
	depth_clear.pm4_3d_context_valid &=
	    (uint16_t)~(1u << ATI_RAGE128_CTX_Z_PITCH);
	submit_depth_clear();
	depth_clear.pm4_3d_context_valid |=
	    (uint16_t)(1u << ATI_RAGE128_CTX_Z_PITCH);
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 4u, 0x12f033dbu);
	submit_depth_clear();
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 4u,
	                ps_depth_clear[1]);
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 8u, 0x8a016001u);
	submit_depth_clear();
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 8u,
	                ps_depth_clear[2]);
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 12u, 0x00000280u);
	submit_depth_clear();
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 12u,
	                ps_depth_clear[3]);
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 20u, 0xffff0000u);
	submit_depth_clear();
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 20u,
	                ps_depth_clear[5]);
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 28u, 0x028101e0u);
	submit_depth_clear();
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 28u,
	                ps_depth_clear[7]);
	depth_clear_sink.accept = false;
	submit_depth_clear();
	depth_clear_sink.accept = true;
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 0u, 0xc0049a00u);
	submit_depth_clear();
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 0u,
	                ps_depth_clear[0]);
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 0u, 0xc0039a00u);
	for (unsigned i = 5u; i < 8u; ++i)
		mock_write_le32(&depth_clear_memory, depth_clear_phys + i * 4u,
		                0x80000000u);
	submit_depth_clear();
	for (unsigned i = 0u; i < 8u; ++i)
		mock_write_le32(&depth_clear_memory, depth_clear_phys + i * 4u,
		                ps_depth_clear[i]);
	CHECK(depth_clear_sink.calls == 2u &&
	      depth_clear.pm4_depth_clear_accepted == 1u &&
	      depth_clear.pm4_depth_clear_rejected == 9u &&
	      depth_clear.pm4_depth_clear_reject_reason[
	          ATI_RAGE128_DEPTH_CLEAR_REJECT_LAYOUT] == 2u &&
	      depth_clear.pm4_depth_clear_reject_reason[
	          ATI_RAGE128_DEPTH_CLEAR_REJECT_STATE] == 1u &&
	      depth_clear.pm4_depth_clear_reject_reason[
	          ATI_RAGE128_DEPTH_CLEAR_REJECT_GUI] == 1u &&
	      depth_clear.pm4_depth_clear_reject_reason[
	          ATI_RAGE128_DEPTH_CLEAR_REJECT_DESCRIPTOR] == 1u &&
	      depth_clear.pm4_depth_clear_reject_reason[
	          ATI_RAGE128_DEPTH_CLEAR_REJECT_CLIP] == 1u &&
	      depth_clear.pm4_depth_clear_reject_reason[
	          ATI_RAGE128_DEPTH_CLEAR_REJECT_COLOR] == 1u &&
	      depth_clear.pm4_depth_clear_reject_reason[
	          ATI_RAGE128_DEPTH_CLEAR_REJECT_RECT] == 1u &&
	      depth_clear.pm4_depth_clear_reject_reason[
	          ATI_RAGE128_DEPTH_CLEAR_REJECT_SINK] == 1u);
	CHECK(AtiRage128ProbeFormatStats(&depth_clear, ring_stats,
	                                 sizeof(ring_stats)) &&
	      strstr(ring_stats, "paintmulti={total:10,family:0/1/1/8") != NULL &&
	      strstr(ring_stats,
	          "depthclear={enabled:1,accepted:1,excluded:9") != NULL);
	AtiRage128ProbeReset(&depth_clear);
	CHECK(depth_clear.pm4_depth_clear_enabled &&
	      depth_clear.pm4_depth_clear16 == mock_depth_clear16 &&
	      depth_clear.pm4_depth_clear16_opaque == &depth_clear_sink &&
	      depth_clear.pm4_depth_clear_accepted == 0u &&
	      depth_clear.pm4_depth_clear_rejected == 0u);

	/* Wave 2B L7b: Generalized op=9a depth clear on 16bpp linear
	 * and sub-rect tiled Z (exact GC/sub-rect shapes). */
	depth_clear_sink.calls = 0u;
	AtiRage128ProbeWrite(&depth_clear,
	                     depth_clear.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(depth_clear_memory.base));
	depth_clear.pm4_3d_context_valid = (uint16_t)(
	    (1u << ATI_RAGE128_CTX_Z_OFFSET) |
	    (1u << ATI_RAGE128_CTX_Z_PITCH));
	depth_clear.pm4_3d_context[ATI_RAGE128_CTX_Z_OFFSET] = 0x003c8000u;
	depth_clear.pm4_3d_context[ATI_RAGE128_CTX_Z_PITCH] = 0x00000048u; /* 576px linear */
	static const uint32_t linear16_sub_clear[8] = {
	    0xc0069a00u, 0x12f033dau, 0x0901e400u, 0x00000000u,
	    0x0014022du, 0xffffffffu, 0x00000000u, 0x022e0015u
	};
	for (unsigned i = 0; i < 8u; ++i)
		mock_write_le32(&depth_clear_memory,
		                depth_clear_phys + i * 4u, linear16_sub_clear[i]);
	submit_depth_clear();
	CHECK(depth_clear_sink.calls == 1u &&
	      depth_clear_sink.offset == 0x003c8000u &&
	      depth_clear_sink.pitch == 576u && !depth_clear_sink.tiled &&
	      depth_clear_sink.x == 0u && depth_clear_sink.y == 0u &&
	      depth_clear_sink.width == 558u && depth_clear_sink.height == 21u &&
	      depth_clear_sink.depth == 0xffffu &&
	      depth_clear.pm4_depth_clear_accepted == 1u &&
	      depth_clear.pm4_depth_clear_rejected == 0u);
	/* Generalized 32bpp/16bpp op=9a clears (live GC capture, sub-rect,
	 * scissor-clipped rect, 0x00ffffff/0x00000000, and fail-closed rejects). */
	MockDepthClear gen_sink = {};
	gen_sink.accept = true;
	AtiRage128ProbeBindPM4DepthClear(
	    &depth_clear, true, mock_depth_clear, &gen_sink);
	static const uint32_t gc_live_clear32[8] = {
	    0xc0069a00u, 0x12f036dau, 0x0901e400u, 0x00000000u,
	    0x0014022du, 0xffffffffu, 0x00000000u, 0x022e0015u
	};
	for (unsigned i = 0; i < 8u; ++i)
		mock_write_le32(&depth_clear_memory,
		                depth_clear_phys + i * 4u, gc_live_clear32[i]);
	submit_depth_clear();
	CHECK(gen_sink.calls == 1u &&
	      gen_sink.offset == 0x003c8000u && gen_sink.pitch == 576u &&
	      gen_sink.bytes_per_pixel == 4u && !gen_sink.tiled &&
	      gen_sink.x == 0u && gen_sink.y == 0u &&
	      gen_sink.width == 558u && gen_sink.height == 21u &&
	      gen_sink.depth == 0xffffffffu &&
	      depth_clear.pm4_depth_clear_accepted == 2u);
	/* Tiled 32bpp sub-rect with clip-intersection and 0x00ffffffu depth. */
	depth_clear.pm4_3d_context[ATI_RAGE128_CTX_Z_OFFSET] = 0x00400000u;
	depth_clear.pm4_3d_context[ATI_RAGE128_CTX_Z_PITCH] = 0x00010020u; /* 256px tiled */
	static const uint32_t tiled_sub_clear32[8] = {
	    0xc0069a00u, 0x12f036dau, 0x84020000u, 0x00080010u,
	    0x0027004fu, 0x00ffffffu, 0x00000000u, 0x01000100u
	};
	for (unsigned i = 0; i < 8u; ++i)
		mock_write_le32(&depth_clear_memory,
		                depth_clear_phys + i * 4u, tiled_sub_clear32[i]);
	submit_depth_clear();
	CHECK(gen_sink.calls == 2u &&
	      gen_sink.offset == 0x00400000u && gen_sink.pitch == 256u &&
	      gen_sink.bytes_per_pixel == 4u && gen_sink.tiled &&
	      gen_sink.x == 16u && gen_sink.y == 8u &&
	      gen_sink.width == 64u && gen_sink.height == 32u &&
	      gen_sink.depth == 0x00ffffffu);
	/* Fail-closed checks: invalid ROP (0x12cc36da), 24bpp datatype (0x12f035da),
	 * non-Z (!z_exact), invalid 32bpp color (0x12345678), OOB clip_right >= z_pitch. */
	const uint64_t accepted_before_fail = depth_clear.pm4_depth_clear_accepted;
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 4u, 0x12cc36dau);
	submit_depth_clear();
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 4u, 0x12f035dau);
	submit_depth_clear();
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 4u, 0x12f036dau);
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 8u, 0x84020001u); /* !z_exact */
	submit_depth_clear();
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 8u, 0x84020000u);
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 20u, 0x12345678u);
	submit_depth_clear();
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 20u, 0x00000000u);
	mock_write_le32(&depth_clear_memory, depth_clear_phys + 16u, 0x00270100u); /* clip_right=256 == z_pitch */
	submit_depth_clear();
	CHECK(gen_sink.calls == 2u &&
	      depth_clear.pm4_depth_clear_accepted == accepted_before_fail &&
	      depth_clear.pm4_depth_clear_rejected == 5u);
	AtiRage128ProbeReset(&depth_clear);
	CHECK(depth_clear.pm4_depth_clear_enabled &&
	      depth_clear.pm4_depth_clear == mock_depth_clear &&
	      depth_clear.pm4_depth_clear_opaque == &gen_sink);

	/* The shared tiled sink preflights all addresses. One-byte-short aperture
	 * failure must preserve every sentinel, including pixels visited early. */
	uint8_t depth_bytes[1056];
	uint8_t depth_before[1056];
	memset(depth_bytes, 0xa5, sizeof(depth_bytes));
	CHECK(AtiRage128ClearDepth16(depth_bytes, sizeof(depth_bytes), 32u,
	      32u, true, 0u, 0u, 32u, 16u, 0xffffu));
	CHECK(depth_bytes[31] == 0xa5u && depth_bytes[32] == 0xffu &&
	      depth_bytes[1055] == 0xffu);
	memset(depth_bytes, 0xa5, sizeof(depth_bytes));
	memcpy(depth_before, depth_bytes, sizeof(depth_bytes));
	CHECK(!AtiRage128ClearDepth16(depth_bytes, sizeof(depth_bytes) - 1u,
	      32u, 32u, true, 0u, 0u, 32u, 16u, 0xffffu) &&
	      memcmp(depth_bytes, depth_before, sizeof(depth_bytes)) == 0);

	/* The optimized Ps-sized clear must be byte-identical to the authoritative
	 * per-pixel tiled transform. Its final-tile OOB failure retains every guard
	 * and destination byte, proving tile batching did not weaken atomicity. */
	static uint8_t depth_fast[614464];
	static uint8_t depth_reference[614464];
	static uint8_t depth_atomic_before[614464];
	memset(depth_fast, 0xa5, sizeof(depth_fast));
	memset(depth_reference, 0xa5, sizeof(depth_reference));
	for (uint32_t row = 0u; row < 480u; ++row) {
		for (uint32_t column = 0u; column < 640u; ++column) {
			const uint64_t relative = AtiRage128TiledByteOffset(
			    1280u, column * 2u, row);
			depth_reference[32u + relative] = 0xffu;
			depth_reference[32u + relative + 1u] = 0xffu;
		}
	}
	CHECK(AtiRage128ClearDepth16(depth_fast, sizeof(depth_fast), 32u,
	      640u, true, 0u, 0u, 640u, 480u, 0xffffu) &&
	      memcmp(depth_fast, depth_reference, sizeof(depth_fast)) == 0 &&
	      depth_fast[0] == 0xa5u && depth_fast[31] == 0xa5u &&
	      depth_fast[614432] == 0xa5u && depth_fast[614463] == 0xa5u);
	memset(depth_fast, 0xa5, sizeof(depth_fast));
	memcpy(depth_atomic_before, depth_fast, sizeof(depth_fast));
	CHECK(!AtiRage128ClearDepth16(depth_fast, 32u + 614400u - 1u,
	      32u, 640u, true, 0u, 0u, 640u, 480u, 0xffffu) &&
	      memcmp(depth_fast, depth_atomic_before, sizeof(depth_fast)) == 0);

	/* Non-byte-symmetric depth cannot use memset; retain the per-pixel path and
	 * its little-endian byte contract for any future narrowly admitted value. */
	uint8_t depth_fallback[2048];
	memset(depth_fallback, 0xa5, sizeof(depth_fallback));
	CHECK(AtiRage128ClearDepth16(depth_fallback, sizeof(depth_fallback), 0u,
	      32u, true, 0u, 0u, 2u, 2u, 0x1234u) &&
	      depth_fallback[0] == 0x34u && depth_fallback[1] == 0x12u &&
	      depth_fallback[2] == 0x34u && depth_fallback[3] == 0x12u &&
	      depth_fallback[64] == 0x34u && depth_fallback[65] == 0x12u &&
	      depth_fallback[66] == 0x34u && depth_fallback[67] == 0x12u);

	/* Wave 2B L7b: AtiRage128ClearDepth linear 16/32bpp and tiled 32bpp
	 * (big-endian 32-bit word layout + atomic OOB), plus Z_STEN_CNTL decode. */
	{
		uint8_t lin_buf[32u * 4u * 4u];
		uint8_t lin_before[sizeof(lin_buf)];
		memset(lin_buf, 0xa5, sizeof(lin_buf));
		CHECK(AtiRage128ClearDepth(lin_buf, sizeof(lin_buf), 16u, 8u, 4u, false,
		      2u, 1u, 3u, 2u, 0x00ffffffu));
		const size_t p0 = 16u + (1u * 8u + 2u) * 4u;
		CHECK(lin_buf[p0 - 1u] == 0xa5u &&
		      lin_buf[p0 + 0u] == 0x00u && lin_buf[p0 + 1u] == 0xffu &&
		      lin_buf[p0 + 2u] == 0xffu && lin_buf[p0 + 3u] == 0xffu);
		const size_t p_last = 16u + (2u * 8u + 4u) * 4u;
		CHECK(lin_buf[p_last + 0u] == 0x00u && lin_buf[p_last + 3u] == 0xffu &&
		      lin_buf[p_last + 4u] == 0xa5u);
		/* Atomic OOB failure on linear 32bpp. */
		memset(lin_buf, 0x5au, sizeof(lin_buf));
		memcpy(lin_before, lin_buf, sizeof(lin_buf));
		CHECK(!AtiRage128ClearDepth(lin_buf, 16u + 8u * 4u * 4u - 1u, 16u, 8u, 4u,
		          false, 0u, 0u, 8u, 4u, 0xffffffffu) &&
		      memcmp(lin_buf, lin_before, sizeof(lin_buf)) == 0);
		/* Tiled 32bpp: fast full-tile clear + partial non-uniform clear. */
		uint8_t tiled32[2048];
		memset(tiled32, 0x5au, sizeof(tiled32));
		CHECK(AtiRage128ClearDepth(tiled32, sizeof(tiled32), 0u, 16u, 4u, true,
		      0u, 0u, 16u, 16u, 0xffffffffu));
		CHECK(tiled32[0] == 0xffu && tiled32[1023] == 0xffu &&
		      tiled32[1024] == 0x5au);
		memset(tiled32, 0x5au, sizeof(tiled32));
		CHECK(AtiRage128ClearDepth(tiled32, sizeof(tiled32), 0u, 16u, 4u, true,
		      1u, 0u, 2u, 1u, 0x00ffffffu));
		CHECK(tiled32[0] == 0x5au && tiled32[4] == 0x00u &&
		      tiled32[5] == 0xffu && tiled32[7] == 0xffu &&
		      tiled32[8] == 0x00u && tiled32[12] == 0x5au);
		/* Z_STEN_CNTL decode and Z surface bounds. */
		uint32_t df = 0u, dw = 0u, db = 0u, dm = 0u;
		CHECK(AtiRage128DecodeZState(0x00000010u, &df, &dw, &db, &dm) &&
		      df == 1u && dw == 0u && db == 2u && dm == 0x0000ffffu);
		CHECK(AtiRage128DecodeZState(0x00000012u, &df, &dw, &db, &dm) &&
		      df == 1u && dw == 1u && db == 4u && dm == 0x00ffffffu);
		CHECK(AtiRage128DecodeZState(0x00000014u, &df, &dw, &db, &dm) &&
		      df == 1u && dw == 2u && db == 4u && dm == 0xffffffffu);
		CHECK(!AtiRage128DecodeZState(0x00000016u, &df, &dw, &db, &dm));
		CHECK(!AtiRage128DecodeZState(0x00000011u, &df, &dw, &db, &dm));
		CHECK(!AtiRage128DecodeZState(0x00000004u, &df, &dw, &db, &dm));
		CHECK(!AtiRage128DecodeZState(0x00000094u, &df, &dw, &db, &dm));
		CHECK(AtiRage128ZSurfaceFits(0x003c8000u, 576u, 4u, false, 558u, 21u,
		      0x003c8000u + (20u * 576u + 558u) * 4u));
		CHECK(!AtiRage128ZSurfaceFits(0x003c8000u, 576u, 4u, false, 558u, 21u,
		      0x003c8000u + (20u * 576u + 558u) * 4u - 1u));
	}
	/* Validity is part of the callback ABI, not optional telemetry. Remove only
	 * MISC_3D_STATE and prove the same well-framed draw never reaches the sink. */
	prim_exec.pm4_3d_context_valid &=
	    (uint16_t)~(1u << ATI_RAGE128_CTX_MISC_3D_STATE);
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_HI,
	                   4, pci_bus32(prim_gpu_offset + 116u));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(4u));
	CHECK(prim.calls == 7 && prim_exec.pm4_3d_prim_reject_context == 1u &&
	      prim_exec.pm4_3d_prim_rejected == 2u);
	prim_exec.pm4_3d_context_valid |=
	    (uint16_t)(1u << ATI_RAGE128_CTX_MISC_3D_STATE);
	/* An adjacent SDK topology is not a triangle list. Prove it never reaches
	 * the renderer and receives its own bounded reason counter. */
	mock_write_le32(&prim_memory, prim_phys + 124u, 0x00030035u);
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_HI,
	                   4, pci_bus32(prim_gpu_offset + 116u));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(4u));
	CHECK(prim.calls == 7 && prim_exec.pm4_3d_prim_reject_topology == 1u &&
	      prim_exec.pm4_3d_prim_reject_context == 1u &&
	      prim_exec.pm4_3d_prim_rejected == 3u);
	CHECK(AtiRage128ProbeFormatStats(&prim_exec, ring_stats,
	                                 sizeof(ring_stats)) &&
	      strstr(ring_stats, "prim3d_reasons={topology:1,context:1}") != NULL);
	/* #2852 G3D-E2: this fixture's fan carries one vertex word, not three
	 * vertices, so even armed the expander must refuse it at the shape check
	 * (the positive path is covered by AtiRage128ExpandRingTopology above). */
	AtiRage128ProbeSetTopologyExpansion(&prim_exec, true);
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_HI,
	                   4, pci_bus32(prim_gpu_offset + 116u));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(4u));
	CHECK(prim.calls == 7 && prim_exec.pm4_3d_topology_considered == 1u &&
	      prim_exec.pm4_3d_topology_expanded == 0u &&
	      prim_exec.pm4_3d_topology_refused == 1u &&
	      prim_exec.pm4_3d_topology_by_type[5] == 1u &&
	      prim_exec.pm4_3d_prim_reject_topology == 2u);
	AtiRage128ProbeSetTopologyExpansion(&prim_exec, false);
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_HI,
	                   4, pci_bus32(prim_gpu_offset + 116u));
	AtiRage128ProbeWrite(&prim_exec, prim_exec.base + ATI_RAGE128_PM4_FIFO_LO,
	                   4, pci_bus32(4u));
	CHECK(prim.calls == 7 && prim_exec.pm4_3d_prim_reject_topology == 3u &&
	      prim_exec.pm4_3d_topology_considered == 1u);

	/* The old 512-dword diagnostic prefix was also the execution window. Prove a
	 * complete legal packet larger than that prefix now reaches the renderer. */
	static AtiRage128ProbeDevice prim_overflow = {};
	/* This test already has a large monolithic stack frame. Keep the additional
	 * guest-memory fixture in static storage so testing the packet bound does not
	 * instead trip the host stack limit before main reaches an assertion. */
	static MockGuestMemory overflow_memory = {};
	static MockPrim overflow_prim = {};
	static MockPrimFlush overflow_flush = {};
	overflow_memory.base = 0x13000000u;
	const uint32_t overflow_gpu_offset = 0x000cc000u;
	const uint32_t overflow_phys = overflow_memory.base + 0x3000u;
	AtiRage128ProbeInit(&prim_overflow);
	AtiRage128ProbeBindPM4Observer(&prim_overflow, true, mock_read_le32,
	                              &overflow_memory, NULL, NULL);
	AtiRage128ProbeBindPM43D(&prim_overflow, true, mock_prim32,
	                        &overflow_prim);
	prim_overflow.pm4_vc_fpu_setup =
	    ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
	prim_overflow.pm4_vc_fpu_setup_valid = true;
	AtiRage128ProbeBindPM43DFlush(
	    &prim_overflow, mock_prim_flush, &overflow_flush);
	/* This cap test isolates packet length, so seed a complete named context
	 * directly instead of letting missing state become its rejection cause. */
	prim_overflow.pm4_3d_context_valid =
	    ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK;
	prim_overflow.pm4_3d_context[ATI_RAGE128_CTX_DST_PITCH_OFFSET] =
	    0x0a01ad00u;
	prim_overflow.pm4_3d_context[ATI_RAGE128_CTX_GUI_MASTER_CNTL] =
	    0x28cc33dbu;
	prim_overflow.pm4_3d_context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT] =
	    0x01df027fu;
	prim_overflow.pm4_3d_context[ATI_RAGE128_CTX_MISC_3D_STATE] =
	    0x00000200u;
	mock_write_le32(&overflow_memory,
	                overflow_memory.base + (overflow_gpu_offset >> 12) * 4u,
	                overflow_phys | 1u);
	mock_write_le32(&overflow_memory, overflow_phys + 0u, 0xc2002500u);
	mock_write_le32(&overflow_memory, overflow_phys + 4u,
	                ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
	mock_write_le32(&overflow_memory, overflow_phys + 8u,
	                ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	AtiRage128ProbeWrite(&prim_overflow,
	                     prim_overflow.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(overflow_memory.base));
	AtiRage128ProbeWrite(&prim_overflow,
	                     prim_overflow.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&prim_overflow,
	                     prim_overflow.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(overflow_gpu_offset));
	AtiRage128ProbeWrite(&prim_overflow,
	                     prim_overflow.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(514u));
	CHECK(overflow_prim.calls == 1 && overflow_prim.vertex_word_count == 511u &&
	      prim_overflow.pm4_3d_prim_accepted == 1 &&
	      prim_overflow.pm4_3d_prim_rejected == 0 &&
	      prim_overflow.pm4_3d_adjacent_runs == 1u &&
	      prim_overflow.pm4_3d_adjacent_primitives == 1u &&
	      prim_overflow.pm4_3d_adjacent_multi_runs == 0u &&
	      prim_overflow.pm4_3d_adjacent_multi_primitives == 0u &&
	      prim_overflow.pm4_3d_adjacent_run_max == 1u &&
	      prim_overflow.pm4_3d_adjacent_break_packet == 0u &&
	      prim_overflow.pm4_3d_adjacent_break_reject == 0u &&
	      prim_overflow.pm4_3d_adjacent_break_launch_exit == 1u &&
	      prim_overflow.pm4_3d_batch_runs == 1u &&
	      prim_overflow.pm4_3d_batch_primitives == 1u &&
	      prim_overflow.pm4_3d_batch_multi_runs == 0u &&
	      prim_overflow.pm4_3d_batch_multi_primitives == 0u &&
	      prim_overflow.pm4_3d_batch_run_max == 1u &&
	      prim_overflow.pm4_3d_batch_break_packet == 0u &&
	      prim_overflow.pm4_3d_batch_break_reject == 0u &&
	      prim_overflow.pm4_3d_batch_break_launch_exit == 1u &&
	      prim_overflow.pm4_3d_batch_inflight == 0u &&
	      overflow_flush.calls == 1u &&
	      overflow_flush.reason[ATI_RAGE128_PRIM_FLUSH_PACKET] == 0u &&
	      overflow_flush.reason[ATI_RAGE128_PRIM_FLUSH_REJECT] == 0u &&
	      overflow_flush.reason[ATI_RAGE128_PRIM_FLUSH_LAUNCH_EXIT] == 1u &&
	      prim_overflow.pm4_3d_vertex_packet_overflow == 0 &&
	      prim_overflow.pm4_3d_vertex_words_dropped == 0 &&
	      prim_overflow.pm4_3d_vertex_alloc_failures == 0 &&
	      prim_overflow.pm4_malformed == 0);
	CHECK(AtiRage128ProbeFormatStats(&prim_overflow, ring_stats,
	                                 sizeof(ring_stats)));
	CHECK(strstr(ring_stats,
	             "prim3d_storage={overflow:0,dropped:0,alloc:0}") != NULL);

	/* State packets beyond dword 512 are execution semantics, not optional
	 * telemetry. Place a full destination context there and prove the following
	 * primitive receives it instead of stale or zero state. */
	static AtiRage128ProbeDevice tail_state = {};
	static MockGuestMemory tail_memory = {};
	static MockPrim tail_prim = {};
	tail_memory.base = 0x14000000u;
	const uint32_t tail_gpu_offset = 0x000cd000u;
	const uint32_t tail_phys = tail_memory.base + 0x3000u;
	AtiRage128ProbeInit(&tail_state);
	AtiRage128ProbeBindPM4Observer(&tail_state, true, mock_read_le32,
	                              &tail_memory, NULL, NULL);
	AtiRage128ProbeBindPM43D(&tail_state, true, mock_prim32, &tail_prim);
	tail_state.pm4_vc_fpu_setup =
	    ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
	tail_state.pm4_vc_fpu_setup_valid = true;
	mock_write_le32(&tail_memory,
	                tail_memory.base + (tail_gpu_offset >> 12) * 4u,
	                tail_phys | 1u);
	for (unsigned i = 0; i < 512u; ++i)
		mock_write_le32(&tail_memory, tail_phys + i * 4u, 0x80000000u);
	const uint32_t tail_context[ATI_RAGE128_3D_CONTEXT_DWORDS] = {
	    0x0a01ad00u, 0x28cc33dbu, 0x00000000u, 0x01df027fu,
	    0x002c0000u, 0x00010050u, 0x00000020u, 0x00202313u,
	    0x00540200u, 0x00000000u, 0x00000000u, 0x00ffffffu
	};
	mock_write_le32(&tail_memory, tail_phys + 512u * 4u, 0x000b0720u);
	for (unsigned i = 0; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i)
		mock_write_le32(&tail_memory, tail_phys + (513u + i) * 4u,
		                tail_context[i]);
	/* Exact live Ps state: TEX_CNTL_C owns TEX_EN, while datatype and
	 * dimensions live in the primary block. Keep both registers in this fixture
	 * so a filter nibble can never masquerade as the enable or format again. */
	mock_write_le32(&tail_memory, tail_phys + 525u * 4u, 0x0003072cu);
	mock_write_le32(&tail_memory, tail_phys + 526u * 4u, 0x0103005au);
	mock_write_le32(&tail_memory, tail_phys + 527u * 4u, 0x0418d043u);
	mock_write_le32(&tail_memory, tail_phys + 528u * 4u, 0x03330666u);
	mock_write_le32(&tail_memory, tail_phys + 529u * 4u, 0x002b78a8u);
	mock_write_le32(&tail_memory, tail_phys + 530u * 4u, 0xc0022500u);
	mock_write_le32(&tail_memory, tail_phys + 531u * 4u,
	                ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
	mock_write_le32(&tail_memory, tail_phys + 532u * 4u,
	                ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	mock_write_le32(&tail_memory, tail_phys + 533u * 4u, 0u);
	mock_write_le32(&tail_memory, tail_phys + 534u * 4u, 0x80000000u);
	mock_write_le32(&tail_memory, tail_phys + 535u * 4u, 0x80000000u);
	AtiRage128ProbeWrite(&tail_state,
	                     tail_state.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(tail_memory.base));
	AtiRage128ProbeWrite(&tail_state,
	                     tail_state.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&tail_state,
	                     tail_state.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(tail_gpu_offset));
	AtiRage128ProbeWrite(&tail_state,
	                     tail_state.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(536u));
	CHECK(tail_prim.calls == 1 && tail_prim.vertex_word_count == 1u &&
	      tail_prim.context_valid == 0x0fffu &&
	      tail_prim.context[ATI_RAGE128_CTX_DST_PITCH_OFFSET] == tail_context[0] &&
	      tail_prim.context[ATI_RAGE128_CTX_GUI_MASTER_CNTL] == tail_context[1] &&
	      tail_prim.context[ATI_RAGE128_CTX_Z_OFFSET] == tail_context[4] &&
	      tail_prim.context[ATI_RAGE128_CTX_TEX_CNTL] == 0x00202313u &&
	      tail_prim.prim_tex_cntl == 0x0103005au &&
	      ((tail_prim.context[ATI_RAGE128_CTX_TEX_CNTL] & 0x10u) != 0u) &&
	      ((tail_prim.prim_tex_cntl >> 16u) & 0x0fu) == 3u &&
	      ((tail_prim.tex_size_pitch >> 4u) & 0x0fu) == 6u &&
	      ((tail_prim.tex_size_pitch >> 8u) & 0x0fu) == 6u &&
	      tail_state.pm4_3d_context_valid == 0x0fffu &&
	      tail_state.pm4_words_scanned == 517u &&
	      tail_state.pm4_malformed == 0);
	/* Negative control: clear only TEX_EN and resubmit the same measured state.
	 * Datatype and dimensions must survive unchanged while the stage disables. */
	mock_write_le32(&tail_memory, tail_phys + 520u * 4u, 0x00202303u);
	AtiRage128ProbeWrite(&tail_state,
	                     tail_state.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&tail_state,
	                     tail_state.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(tail_gpu_offset));
	AtiRage128ProbeWrite(&tail_state,
	                     tail_state.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(536u));
	CHECK(tail_prim.calls == 2 &&
	      tail_prim.context[ATI_RAGE128_CTX_TEX_CNTL] == 0x00202303u &&
	      (tail_prim.context[ATI_RAGE128_CTX_TEX_CNTL] & 0x10u) == 0u &&
	      tail_prim.prim_tex_cntl == 0x0103005au &&
	      ((tail_prim.prim_tex_cntl >> 16u) & 0x0fu) == 3u &&
	      tail_prim.tex_size_pitch == 0x03330666u &&
	      tail_state.pm4_3d_prim_tex_base_draws_active == 1u &&
	      tail_state.pm4_3d_prim_tex_base_draws_inactive == 1u &&
	      tail_state.pm4_words_scanned == 1034u &&
	      tail_state.pm4_malformed == 0);

	/* The exact Apple Ps e0089400 packet is 8,202 dwords, disproving the former
	 * 16 KiB ceiling. Map every page and require the full raster
	 * sink so accepting only a plausible prefix cannot pass this fixture. */
	static AtiRage128ProbeDevice ps_full_ib = {};
	static LargeMockGuestMemory ps_full_memory = {};
	static MockHostData ps_full_hostdata = {};
	ps_full_memory.base = 0x17000000u;
	const uint32_t ps_full_gpu_offset = 0x00010000u;
	const uint32_t ps_full_phys = ps_full_memory.base + 0x4000u;
	AtiRage128ProbeInit(&ps_full_ib);
	AtiRage128ProbeBindPM4Observer(&ps_full_ib, true, large_mock_read_le32,
	                              &ps_full_memory, NULL, NULL);
	AtiRage128ProbeBindPM42D(&ps_full_ib, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32, &ps_full_hostdata);
	for (unsigned page = 0; page < 9u; ++page)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_memory.base +
		        ((ps_full_gpu_offset >> 12) + page) * 4u,
		    (ps_full_phys + page * 0x1000u) | 1u);
	const uint32_t ps_full_prefix[10] = {
		0xe0089400u, 0x53cc33fau, 0x82015520u, 0x00000000u,
		0x08000800u, 0x00000000u, 0x00000000u, 0x00000000u,
		0x00800080u, 0x00002000u
	};
	for (unsigned i = 0; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u,
		                      ps_full_prefix[i]);
	large_mock_write_le32(&ps_full_memory, ps_full_phys + 10u * 4u,
	                      0x3a801280u);
	large_mock_write_le32(&ps_full_memory, ps_full_phys + 8201u * 4u,
	                      0x37803a80u);
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(ps_full_memory.base));
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_DP_DATATYPE,
	                     4, pci_bus32(ATI_RAGE128_HOST_BIG_ENDIAN_EN));
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(ps_full_gpu_offset));
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(8202u));
	CHECK(ps_full_ib.pm4_launches == 1u &&
	      ps_full_ib.pm4_type3_hostdata_blt == 1u &&
	      ps_full_ib.pm4_2d_hostdata_accepted == 1u &&
	      ps_full_ib.pm4_malformed == 0u &&
	      ps_full_ib.pm4_gart_failures == 0u &&
	      ps_full_hostdata.calls == 1u &&
	      ps_full_hostdata.raster_words == 8192u &&
	      ps_full_hostdata.first == 0x3a801280u &&
	      ps_full_hostdata.last == 0x37803a80u &&
	      ps_full_ib.pm4_indsize_high_water == 8202u &&
	      ps_full_ib.pm4_indsize_hist_size[0] == 8202u &&
	      ps_full_ib.pm4_indsize_hist_count[0] == 1u);
	/* Positive census control: the accepted 8202 family and two smaller 0x94
	 * families all enter the same observation seam. The latter remain layout
	 * rejects; decoding their setup predicts addresses but licenses no upload. */
	large_mock_write_le32(&ps_full_memory, ps_full_phys + 0u, 0xc0009400u);
	large_mock_write_le32(&ps_full_memory, ps_full_phys + 4u, 0x7f00cafeu);
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(ps_full_gpu_offset));
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(2u));
	const uint32_t ps_small_prefix[10] = {
		0xc2089400u, 0x53cc33fau, 0x82015520u, 0x00000000u,
		0x02000200u, 0x00000000u, 0x00000000u, 0x00000000u,
		0x00200020u, 0x00000200u
	};
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u,
		                      ps_small_prefix[i]);
	for (unsigned i = 10u; i < 522u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, 0u);
	ps_full_ib.pm4_3d_prim_tex_valid = 1u << 3u;
	ps_full_ib.pm4_3d_prim_tex[3] = 0xc02aa400u;
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(ps_full_gpu_offset));
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(522u));
	CHECK(ps_full_ib.pm4_hostdata94_observed == 3u &&
	      ps_full_ib.pm4_hostdata94_accepted == 1u &&
	      ps_full_ib.pm4_hostdata94_layout_rejected == 1u &&
	      ps_full_ib.pm4_hostdata94_other == 1u &&
	      ps_full_ib.pm4_hostdata94_length_count == 3u &&
	      ps_full_ib.pm4_hostdata94_lengths[0].packet_words == 8202u &&
	      ps_full_ib.pm4_hostdata94_lengths[0].accepted == 1u &&
	      ps_full_ib.pm4_hostdata94_lengths[1].packet_words == 2u &&
	      ps_full_ib.pm4_hostdata94_lengths[1].layout_rejected == 1u &&
	      ps_full_ib.pm4_hostdata94_lengths[2].packet_words == 522u &&
	      ps_full_ib.pm4_hostdata94_lengths[2].other == 1u &&
	      ps_full_ib.pm4_2d_hostdata_accepted == 1u &&
	      ps_full_ib.pm4_2d_hostdata_rejected == 2u &&
	      ps_full_ib.pm4_2d_hostdata_reject_reason[
	          ATI_RAGE128_HOSTDATA_REJECT_LAYOUT] == 1u &&
	      ps_full_ib.pm4_2d_hostdata_reject_reason[
	          ATI_RAGE128_HOSTDATA_REJECT_STATE] == 1u &&
	      ps_full_ib.pm4_type3_hostdata_blt == 3u &&
	      ps_full_hostdata.calls == 1u);
	CHECK(ps_full_ib.pm4_hostdata94_layout_sample_count == 2u &&
	      ps_full_ib.pm4_hostdata94_layout_sample_overflow == 0u &&
	      ps_full_ib.pm4_hostdata94_general_sample_count == 1u &&
	      ps_full_ib.pm4_hostdata94_candidate_sample_count == 1u &&
	      ps_full_ib.pm4_hostdata94_read_failures == 0u &&
	      ps_full_ib.pm4_hostdata94_layout_samples[0].packet_words == 2u &&
	      ps_full_ib.pm4_hostdata94_layout_samples[0].header == 0xc0009400u &&
	      ps_full_ib.pm4_hostdata94_layout_samples[0].raw_valid == 0x0001u &&
	      ps_full_ib.pm4_hostdata94_layout_samples[0].payload[0] ==
	          0x7f00cafeu &&
	      !ps_full_ib.pm4_hostdata94_layout_samples[0].setup_valid);
	const AtiRage128PM4HostdataLayoutSample &small_sample =
	    ps_full_ib.pm4_hostdata94_layout_samples[
	        ATI_RAGE128_PM4_HOSTDATA_GENERAL_SAMPLES];
	CHECK(small_sample.packet_words == 522u &&
	      small_sample.header == 0xc2089400u && small_sample.raw_valid == 0x0fffu &&
	      small_sample.body_words_read == 521u &&
	      small_sample.body_read_failures == 0u &&
	      small_sample.setup_valid && small_sample.predicted_valid &&
	      small_sample.gui == 0x53cc33fau &&
	      small_sample.descriptor == 0x82015520u &&
	      small_sample.wh == 0x00200020u &&
	      small_sample.raster_word_count == 512u &&
	      small_sample.expected_raster_word_count == 512u &&
	      small_sample.predicted_base == 0x002aa400u &&
	      small_sample.predicted_pitch == 128u && small_sample.tiled == 1u &&
	      small_sample.predicted_width == 32u &&
	      small_sample.predicted_height == 32u &&
	      small_sample.texture_offset_overlap == 1u &&
	      small_sample.body_hash != 0u && small_sample.body_nonzero == 5u);
	CHECK(AtiRage128ProbeFormatStats(&ps_full_ib, ring_stats,
	                                 sizeof(ring_stats)));
	CHECK(strstr(ring_stats,
	             "pm4_ib={high:8202,hist:[8202:1,2:1,522:1],dropped:0}") != NULL &&
	      strstr(ring_stats,
	             "hostdata94={total:3/1/1/1,conserve:1,hist_sum:3/1/1/1,"
	             "hist_conserve:1,hist_overflow:0/0/0/0,read_fail:0,"
	             "sample:2/0,general:1/1/0/0/c1,candidate:1/1/0/0/c1,"
	             "hist:[8202:1/1/0/0/s1-1/r0000,"
	             "2:1/0/1/0/s2-2/r0001,522:1/0/0/1/s3-3/r0002]") != NULL &&
	      strstr(ring_stats, "/w522/vfff/body") != NULL &&
	      strstr(ring_stats, "/count512.512/") != NULL &&
	      strstr(ring_stats, "/overlap1/r0001/raw[") != NULL);

	/* Fill all eight generic slots before presenting the four structurally
	 * possible candidate widths. Reserved slots must preserve 8/16/32/64 even
	 * when unrelated lengths arrive first; descriptor and overlap are irrelevant
	 * to this classification and remain observation fields only. */
	AtiRage128ProbeReset(&ps_full_ib);
	AtiRage128ProbeBindPM4Observer(&ps_full_ib, true, large_mock_read_le32,
	                              &ps_full_memory, NULL, NULL);
	AtiRage128ProbeBindPM42D(&ps_full_ib, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32, &ps_full_hostdata);
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(ps_full_memory.base));
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_DP_DATATYPE,
	                     4, pci_bus32(ATI_RAGE128_HOST_BIG_ENDIAN_EN));
	auto submit_partition_hostdata = [&](uint32_t words) {
		AtiRage128ProbeWrite(&ps_full_ib,
		                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&ps_full_ib,
		                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_HI,
		                     4, pci_bus32(ps_full_gpu_offset));
		AtiRage128ProbeWrite(&ps_full_ib,
		                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(words));
	};
	/* The PM4 indirect-buffer contract rejects odd dword counts before opcode
	 * dispatch. Use eight distinct even lengths so every generic control reaches
	 * the HOSTDATA census rather than manufacturing a parser-level malformed IB. */
	for (uint32_t words = 2u; words <= 16u; words += 2u) {
		large_mock_write_le32(&ps_full_memory, ps_full_phys,
		    0xc0009400u | ((words - 2u) << 16u));
		for (uint32_t i = 1u; i < words; ++i)
			large_mock_write_le32(&ps_full_memory,
			    ps_full_phys + i * 4u, 0u);
		submit_partition_hostdata(words);
	}
	const uint32_t candidate_widths[4] = {8u, 16u, 32u, 64u};
	for (unsigned candidate = 0u; candidate < 4u; ++candidate) {
		const uint32_t width = candidate_widths[candidate];
		const uint32_t chunk = width * width / 2u;
		const uint32_t words = 10u + chunk;
		const uint32_t prefix[10] = {
			0xc0009400u | ((words - 2u) << 16u),
			0x53cc33fau, 0x00000000u, 0x00000000u, 0x00000000u,
			0x00000000u, 0x00000000u, 0x00000000u,
			(width << 16u) | width, chunk
		};
		for (unsigned i = 0u; i < 10u; ++i)
			large_mock_write_le32(&ps_full_memory,
			    ps_full_phys + i * 4u, prefix[i]);
		for (uint32_t i = 10u; i < words; ++i)
			large_mock_write_le32(&ps_full_memory,
			    ps_full_phys + i * 4u, 0u);
		if (width == 8u)
			large_mock_write_le32(&ps_full_memory,
			    ps_full_phys + (words - 1u) * 4u, 0x42000029u);
		else if (width == 16u)
			large_mock_write_le32(&ps_full_memory,
			    ps_full_phys + (words - 1u) * 4u, 0x8a000089u);
		submit_partition_hostdata(words);
	}
	/* A ninth generic family overflows only the general partition. Repeating
	 * width eight is a candidate duplicate, not overflow or a fifth sample. */
	large_mock_write_le32(&ps_full_memory, ps_full_phys, 0xc0109400u);
	for (unsigned i = 1u; i < 18u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, 0u);
	submit_partition_hostdata(18u);
	const uint32_t duplicate8_prefix[10] = {
		0xc0289400u, 0x53cc33fau, 0u, 0u, 0u, 0u, 0u, 0u,
		0x00080008u, 32u
	};
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, duplicate8_prefix[i]);
	for (unsigned i = 10u; i < 42u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, 0u);
	const unsigned lower42_calls_before = ps_full_hostdata.calls;
	submit_partition_hostdata(42u);
	CHECK(ps_full_ib.pm4_hostdata94_observed == 14u &&
	      ps_full_ib.pm4_hostdata94_layout_rejected == 12u &&
	      ps_full_ib.pm4_hostdata94_other == 2u &&
	      ps_full_ib.pm4_hostdata94_general_total == 9u &&
	      ps_full_ib.pm4_hostdata94_general_sample_count == 8u &&
	      ps_full_ib.pm4_hostdata94_general_duplicate == 0u &&
	      ps_full_ib.pm4_hostdata94_general_overflow == 1u &&
	      ps_full_ib.pm4_hostdata94_candidate_total == 4u &&
	      ps_full_ib.pm4_hostdata94_candidate_sample_count == 3u &&
	      ps_full_ib.pm4_hostdata94_candidate_duplicate == 1u &&
	      ps_full_ib.pm4_hostdata94_candidate_overflow == 0u &&
	      ps_full_ib.pm4_hostdata94_layout_sample_count == 11u &&
	      ps_full_ib.pm4_hostdata94_layout_sample_overflow == 1u &&
	      ps_full_ib.pm4_hostdata64_total == 1u &&
	      ps_full_ib.pm4_hostdata64_accepted == 0u &&
	      ps_full_ib.pm4_hostdata64_reject_reason[
	          ATI_RAGE128_HOSTDATA64_REJECT_STATE] == 1u);
	/* Lower-family evidence has its own full-packet rings. It must still fire
	 * after generic sample saturation, without promoting either packet. */
	CHECK(ps_full_ib.pm4_lower_hostdata_total[0] == 2u &&
	      ps_full_ib.pm4_lower_hostdata_total[1] == 1u &&
	      ps_full_ib.pm4_lower_hostdata_complete[0] == 2u &&
	      ps_full_ib.pm4_lower_hostdata_complete[1] == 1u &&
	      ps_full_ib.pm4_lower_hostdata_read_fail[0] == 0u &&
	      ps_full_ib.pm4_lower_hostdata_read_fail[1] == 0u &&
	      ps_full_ib.pm4_lower_hostdata_overwritten[0] == 0u &&
	      ps_full_ib.pm4_lower_hostdata_overwritten[1] == 0u &&
	      ps_full_ib.pm4_lower_hostdata_disposition[0]
	          [ATI_RAGE128_LOWER_DISP_SUPERSEDED] == 1u &&
	      ps_full_ib.pm4_lower_hostdata_disposition[1]
	          [ATI_RAGE128_LOWER_DISP_SUPERSEDED] == 1u &&
	      ps_full_ib.pm4_lower_hostdata_pending &&
	      ps_full_ib.pm4_lower_hostdata_pending_family == 0u &&
	      ps_full_ib.pm4_lower_hostdata_ring[0][0].words[0] == 0xc0289400u &&
	      ps_full_ib.pm4_lower_hostdata_ring[1][0].words[0] == 0xc0889400u &&
	      ps_full_ib.pm4_lower_hostdata_ring[0][1].words_read == 42u &&
	      ps_full_ib.pm4_lower_hostdata_ring[1][0].words_read == 138u &&
	      ps_full_ib.pm4_lower_hostdata_ring[0][0].words[41] == 0x42000029u &&
	      ps_full_ib.pm4_lower_hostdata_ring[1][0].words[137] == 0x8a000089u &&
	      ps_full_ib.pm4_lower_hostdata_ring[0][1].hash != 0u &&
	      ps_full_ib.pm4_lower_tex_write_total == 0u);
	/* A different HOSTDATA packet is a storage-replacement boundary even when
	 * its layout is unsupported. TEX writes after it must not join backward to
	 * the earlier 42-word packet. */
	large_mock_write_le32(&ps_full_memory, ps_full_phys, 0xc0009400u);
	large_mock_write_le32(&ps_full_memory, ps_full_phys + 4u, 0u);
	submit_partition_hostdata(2u);
	CHECK(!ps_full_ib.pm4_lower_hostdata_pending &&
	      ps_full_ib.pm4_lower_hostdata_disposition[0]
	          [ATI_RAGE128_LOWER_DISP_SUPERSEDED] == 2u);
	/* Record the authored Type-0 packet itself, not merely the resulting TEX
	 * latch. The following primitive closes the exact causal window. */
	const uint32_t lower_tex_then_prim[6] = {
		0x00010732u, 0x002b7800u, 0x002b7600u,
		0xc0012500u, ATI_RAGE128_681_VC_FORMAT_ALPHA_ST,
		ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING
	};
	for (unsigned i = 0u; i < 6u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, lower_tex_then_prim[i]);
	submit_partition_hostdata(6u);
	CHECK(ps_full_ib.pm4_lower_tex_write_total == 0u);
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, duplicate8_prefix[i]);
	for (unsigned i = 10u; i < 42u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, 0u);
	submit_partition_hostdata(42u);
	for (unsigned i = 0u; i < 6u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, lower_tex_then_prim[i]);
	submit_partition_hostdata(6u);
	CHECK(!ps_full_ib.pm4_lower_hostdata_pending &&
	      ps_full_ib.pm4_lower_hostdata_disposition[0]
	          [ATI_RAGE128_LOWER_DISP_PRIMITIVE_WITH_TEX] == 1u &&
	      ps_full_ib.pm4_lower_tex_write_total == 2u &&
	      ps_full_ib.pm4_lower_tex_writes[0].upload_seq ==
	          ps_full_ib.pm4_lower_hostdata_ring[0][2].seq &&
	      ps_full_ib.pm4_lower_tex_writes[0].type0_header == 0x00010732u &&
	      ps_full_ib.pm4_lower_tex_writes[0].base_reg == 0x1cc8u &&
	      ps_full_ib.pm4_lower_tex_writes[0].payload_count == 2u &&
	      ps_full_ib.pm4_lower_tex_writes[0].payload_index == 0u &&
	      ps_full_ib.pm4_lower_tex_writes[0].tex_index == 3u &&
	      ps_full_ib.pm4_lower_tex_writes[0].value == 0x002b7800u &&
	      ps_full_ib.pm4_lower_tex_writes[1].payload_index == 1u &&
	      ps_full_ib.pm4_lower_tex_writes[1].tex_index == 4u &&
	      ps_full_ib.pm4_lower_tex_writes[1].value == 0x002b7600u);
	/* A malformed intervening launch is an evidence gap, distinct from failure
	 * to read the lower packet itself. The scope guard must close the pending
	 * upload before later TEX state can create a cross-launch false join. */
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, duplicate8_prefix[i]);
	for (unsigned i = 10u; i < 42u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, 0u);
	submit_partition_hostdata(42u);
	const uint64_t malformed_before = ps_full_ib.pm4_malformed;
	submit_partition_hostdata(1u);
	CHECK(!ps_full_ib.pm4_lower_hostdata_pending &&
	      ps_full_ib.pm4_malformed == malformed_before + 1u &&
	      ps_full_ib.pm4_lower_hostdata_disposition[0]
	          [ATI_RAGE128_LOWER_DISP_SCAN_FAILURE] == 1u &&
	      ps_full_ib.pm4_lower_hostdata_disposition[0]
	          [ATI_RAGE128_LOWER_DISP_READ_FAILURE] == 0u);
	for (unsigned i = 0u; i < 6u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, lower_tex_then_prim[i]);
	submit_partition_hostdata(6u);
	CHECK(ps_full_ib.pm4_lower_tex_write_total == 2u);
	/* ONE_REG_WR repeats one destination; it must retain the final TEX3 state
	 * while chronology preserves both writes and never fabricates TEX4. */
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, duplicate8_prefix[i]);
	for (unsigned i = 10u; i < 42u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, 0u);
	submit_partition_hostdata(42u);
	const uint32_t one_reg_then_prim[6] = {
		0x00018732u, 0x002b7811u, 0x002b7822u,
		0xc0012500u, ATI_RAGE128_681_VC_FORMAT_ALPHA_ST,
		ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING
	};
	for (unsigned i = 0u; i < 6u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, one_reg_then_prim[i]);
	submit_partition_hostdata(6u);
	CHECK(ps_full_ib.pm4_3d_prim_tex[6] == 0x002b7822u &&
	      ps_full_ib.pm4_lower_tex_write_total == 4u &&
	      ps_full_ib.pm4_lower_tex_writes[2].tex_index == 3u &&
	      ps_full_ib.pm4_lower_tex_writes[2].payload_index == 0u &&
	      ps_full_ib.pm4_lower_tex_writes[3].tex_index == 3u &&
	      ps_full_ib.pm4_lower_tex_writes[3].payload_index == 1u &&
	      ps_full_ib.pm4_lower_tex_writes[3].value == 0x002b7822u);
	/* A primitive without any intervening TEX author is a positive control for
	 * the distinct no-TEX terminal disposition. */
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, duplicate8_prefix[i]);
	for (unsigned i = 10u; i < 42u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, 0u);
	submit_partition_hostdata(42u);
	const uint32_t prim_without_tex[4] = {
		0xc0012500u, ATI_RAGE128_681_VC_FORMAT_ALPHA_ST,
		ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING, 0x80000000u
	};
	for (unsigned i = 0u; i < 4u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, prim_without_tex[i]);
	submit_partition_hostdata(4u);
	CHECK(ps_full_ib.pm4_lower_hostdata_disposition[0]
	          [ATI_RAGE128_LOWER_DISP_PRIMITIVE_NO_TEX] == 1u);
	/* A body read failure belongs to the lower packet, not the parser scan.
	 * Fail the final raw word after the parser has safely read the header. */
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, duplicate8_prefix[i]);
	for (unsigned i = 10u; i < 42u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, 0u);
	ps_full_memory.fail_addr = ps_full_phys + 41u * 4u;
	ps_full_memory.fail_enabled = true;
	submit_partition_hostdata(42u);
	ps_full_memory.fail_enabled = false;
	CHECK(!ps_full_ib.pm4_lower_hostdata_pending &&
	      ps_full_ib.pm4_lower_hostdata_read_fail[0] == 1u &&
	      ps_full_ib.pm4_lower_hostdata_disposition[0]
	          [ATI_RAGE128_LOWER_DISP_READ_FAILURE] == 1u &&
	      ps_full_ib.pm4_lower_hostdata_disposition[0]
	          [ATI_RAGE128_LOWER_DISP_SCAN_FAILURE] == 1u);
	/* A bounded no-primitive stream must close as timeout, not remain an
	 * apparently causal upload forever. Type-2 NOPs are inert positive controls. */
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, duplicate8_prefix[i]);
	for (unsigned i = 10u; i < 42u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, 0u);
	submit_partition_hostdata(42u);
	for (unsigned i = 0u; i < ATI_RAGE128_LOWER_TEX_TIMEOUT_PACKETS; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, 0x80000000u);
	submit_partition_hostdata(ATI_RAGE128_LOWER_TEX_TIMEOUT_PACKETS);
	CHECK(!ps_full_ib.pm4_lower_hostdata_pending &&
	      ps_full_ib.pm4_lower_hostdata_total[0] == 8u &&
	      ps_full_ib.pm4_lower_hostdata_disposition[0]
	          [ATI_RAGE128_LOWER_DISP_TIMEOUT] == 1u);
	for (unsigned candidate = 0u; candidate < 3u; ++candidate) {
		const AtiRage128PM4HostdataLayoutSample &sample =
		    ps_full_ib.pm4_hostdata94_layout_samples[
		        ATI_RAGE128_PM4_HOSTDATA_GENERAL_SAMPLES + candidate];
		CHECK(sample.candidate &&
		      sample.predicted_width == candidate_widths[candidate] &&
		      sample.packet_words == 10u +
		          candidate_widths[candidate] * candidate_widths[candidate] / 2u);
	}
	CHECK(AtiRage128ProbeFormatStats(&ps_full_ib, ring_stats,
	                                 sizeof(ring_stats)) &&
	      strstr(ring_stats,
	          "sample:11/1,general:10/8/1/1/c1,candidate:10/3/7/0/c1,") != NULL &&
	      strstr(ring_stats, "/w42/") != NULL &&
	      strstr(ring_stats, "/w138/") != NULL &&
	      strstr(ring_stats, "/w522/") != NULL &&
	      strstr(ring_stats, "/w2058/") == NULL &&
	      strstr(ring_stats, "lower94={f0:t8/c7/r1/keep8/over0/") != NULL &&
	      strstr(ring_stats, "f1:t1/c1/r0/keep1/over0/") != NULL);
	static char lower_stats[ATI_RAGE128_LOWER_HOSTDATA_FORMAT_CAP];
	CHECK(AtiRage128ProbeFormatLowerHostdata(
	          &ps_full_ib, lower_stats, sizeof(lower_stats)) &&
	      strstr(lower_stats, "/w42/") != NULL &&
	      strstr(lower_stats, "/w138/") != NULL &&
	      strstr(lower_stats, "raw[c0289400") != NULL &&
	      strstr(lower_stats, "raw[c0889400") != NULL &&
	      strstr(lower_stats, "42000029]") != NULL &&
	      strstr(lower_stats, "8a000089]") != NULL &&
	      strstr(lower_stats, "f0:{t8/c7/r1/keep8/over0/") != NULL &&
	      strstr(lower_stats, "rc1/sc1/") != NULL &&
	      strstr(lower_stats, "tex={t4/keep4/over0/") != NULL &&
	      strstr(lower_stats, "TEX3@1cc8=002b7800") != NULL &&
	      strstr(lower_stats, "TEX4@1ccc=002b7600") != NULL &&
	      strstr(lower_stats, "TEX3@1cc8=002b7822") != NULL);

	/* Apple ATi3D128's lower packet is a 32-pixel linear strip, not an 8x8
	 * texture inferred from its byte count. Join it only to the reverse-ordered
	 * physical mip selected by exact filter 0/0, and keep the result unlicensed
	 * until direct BAR0 writers are observable. */
	const AtiRage128ProbeDevice ps_full_before_lower_join = ps_full_ib;
	AtiRage128ProbeReset(&ps_full_ib);
	AtiRage128ProbeBindPM4Observer(&ps_full_ib, true, large_mock_read_le32,
	                              &ps_full_memory, NULL, NULL);
	AtiRage128ProbeBindPM42D(&ps_full_ib, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32, &ps_full_hostdata);
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(ps_full_memory.base));
	ps_full_ib.pm4_3d_context_valid =
	    (uint16_t)(1u << ATI_RAGE128_CTX_TEX_CNTL);
	ps_full_ib.pm4_3d_context[ATI_RAGE128_CTX_TEX_CNTL] = 0x10u;
	ps_full_ib.pm4_3d_prim_tex[0] = 0x01030080u;
	ps_full_ib.pm4_3d_prim_tex[1] = 0x0418d043u;
	ps_full_ib.pm4_3d_prim_tex[2] = 0x00004155u;
	ps_full_ib.pm4_3d_prim_tex[3] = 0x002c0000u;
	ps_full_ib.pm4_3d_prim_tex_valid = 0x000fu;
	ps_full_ib.pm4_dp_datatype_valid = true;
	ps_full_ib.pm4_dp_datatype = ATI_RAGE128_HOST_BIG_ENDIAN_EN;
	ps_full_ib.pm4_dp_datatype_provenance = ATI_RAGE128_DP_DATATYPE_TYPE0;
	AtiRage128ProbeSetLowerHostdataExecution(&ps_full_ib, true);
	const uint32_t exact_lower32_prefix[10] = {
		0xc0289400u, 0x53cc33fau, 0x00815fc8u, 0u, 0x08000800u,
		0u, 0u, 0u, 0x00020020u, 32u
	};
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, exact_lower32_prefix[i]);
	for (unsigned i = 10u; i < 42u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, 0x11000000u + i);
	submit_partition_hostdata(42u);
	const uint32_t exact_tex1_then_prim[6] = {
		0x00000730u, 0x002bf900u, 0xc0012500u,
		ATI_RAGE128_681_VC_FORMAT_ALPHA_ST,
		ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING, 0x80000000u
	};
	for (unsigned i = 0u; i < 6u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, exact_tex1_then_prim[i]);
	submit_partition_hostdata(6u);
	const AtiRage128LowerHostdataPacket &joined_lower =
	    ps_full_ib.pm4_lower_hostdata_ring[0][0];
	CHECK(joined_lower.setup_valid && joined_lower.surface_base == 0x002bf900u &&
	      joined_lower.pitch_pixels == 32u && joined_lower.pitch_bytes == 64u &&
	      joined_lower.width == 32u && joined_lower.height == 2u &&
	      joined_lower.surface_extent_begin == 0x002bf900u &&
	      joined_lower.surface_extent_end == 0x002bf980u &&
	      joined_lower.selected_mip == 1u &&
	      joined_lower.selected_width == 32u &&
	      joined_lower.selected_height == 2u &&
	      joined_lower.selected_pitch == 32u &&
	      joined_lower.surface_mismatch_mask == 0u &&
	      joined_lower.selected_tex_raw == 0x002bf900u &&
	      joined_lower.join_outcome == ATI_RAGE128_LOWER_JOIN_MATCH_UNCOVERED &&
	      !joined_lower.writer_coverage_complete &&
	      !joined_lower.execution_licensed &&
	      !joined_lower.execution_attempted &&
	      ps_full_hostdata.calls == lower42_calls_before &&
	      ps_full_ib.pm4_lower_hostdata_join[0]
	          [ATI_RAGE128_LOWER_JOIN_MATCH_UNCOVERED] == 1u);
	CHECK(AtiRage128ProbeFormatLowerHostdata(
	          &ps_full_ib, lower_stats, sizeof(lower_stats)) &&
	      strstr(lower_stats,
	          "sv1/b002bf900/p32/64/xy0.0/wh32.2/x00000000002bf900-00000000002bf980/") != NULL &&
	      strstr(lower_stats, "/j0/f0.0/sz00004155/ov003/m1/32.2.32/") != NULL &&
	      strstr(lower_stats, "/wc0/lic0/ex0.0/raw[") != NULL);

	/* The live Ps stream transfers a 16x16 mip through a contiguous 32x8
	 * HOSTDATA rectangle. Logical dimensions differ, but the exact linear byte
	 * extent is identical; rejecting on shape would discard authentic storage. */
	AtiRage128ProbeReset(&ps_full_ib);
	AtiRage128ProbeBindPM4Observer(&ps_full_ib, true, large_mock_read_le32,
	                              &ps_full_memory, NULL, NULL);
	AtiRage128ProbeBindPM42D(&ps_full_ib, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32, &ps_full_hostdata);
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(ps_full_memory.base));
	ps_full_ib.pm4_3d_context_valid =
	    (uint16_t)(1u << ATI_RAGE128_CTX_TEX_CNTL);
	ps_full_ib.pm4_3d_context[ATI_RAGE128_CTX_TEX_CNTL] = 0x10u;
	ps_full_ib.pm4_3d_prim_tex[0] = 0x01030080u;
	ps_full_ib.pm4_3d_prim_tex[1] = 0x0418d043u;
	ps_full_ib.pm4_3d_prim_tex[2] = 0x03330444u;
	ps_full_ib.pm4_3d_prim_tex[3] = 0x002c0000u;
	ps_full_ib.pm4_3d_prim_tex_valid = 0x000fu;
	ps_full_ib.pm4_dp_datatype_valid = true;
	ps_full_ib.pm4_dp_datatype = ATI_RAGE128_HOST_BIG_ENDIAN_EN;
	ps_full_ib.pm4_dp_datatype_provenance = ATI_RAGE128_DP_DATATYPE_TYPE0;
	AtiRage128ProbeSetLowerHostdataExecution(&ps_full_ib, true);
	const uint32_t exact_lower128_prefix[10] = {
		0xc0889400u, 0x53cc33fau, 0x00815078u, 0u, 0x08000800u,
		0u, 0u, 0u, 0x00080020u, 128u
	};
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, exact_lower128_prefix[i]);
	for (unsigned i = 10u; i < 138u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, 0x33000000u + i);
	submit_partition_hostdata(138u);
	const uint32_t exact_tex4_then_prim[6] = {
		0x00000733u, 0x002a0f00u, 0xc0012500u,
		ATI_RAGE128_681_VC_FORMAT_ALPHA_ST,
		ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING, 0x80000000u
	};
	for (unsigned i = 0u; i < 6u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, exact_tex4_then_prim[i]);
	submit_partition_hostdata(6u);
	const AtiRage128LowerHostdataPacket &reshaped_lower =
	    ps_full_ib.pm4_lower_hostdata_ring[1][0];
	CHECK(reshaped_lower.setup_valid &&
	      reshaped_lower.surface_base == 0x002a0f00u &&
	      reshaped_lower.width == 32u && reshaped_lower.height == 8u &&
	      reshaped_lower.pitch_pixels == 32u &&
	      reshaped_lower.selected_mip == 4u &&
	      reshaped_lower.selected_width == 16u &&
	      reshaped_lower.selected_height == 16u &&
	      reshaped_lower.selected_pitch == 16u &&
	      reshaped_lower.surface_extent_end == 0x002a1100u &&
	      reshaped_lower.surface_mismatch_mask == 0u &&
	      reshaped_lower.join_outcome == ATI_RAGE128_LOWER_JOIN_MATCH_UNCOVERED &&
	      !reshaped_lower.execution_licensed &&
	      reshaped_lower.execution_attempted &&
	      reshaped_lower.execution_succeeded &&
	      ps_full_ib.pm4_lower_hostdata_execute_attempted == 1u &&
	      ps_full_ib.pm4_lower_hostdata_execute_succeeded == 1u &&
	      ps_full_hostdata.calls != 0u && ps_full_hostdata.width == 32u &&
	      ps_full_hostdata.height == 8u && ps_full_hostdata.raster_words == 128u &&
	      ps_full_hostdata.producer_kind ==
	          ATI_RAGE128_HOSTDATA_PRODUCER_LOWER_138_EXPERIMENT &&
	      ps_full_hostdata.producer_seq == reshaped_lower.seq);

	/* Same bytes with trilinear 5/5 are not governed by the largest-mip oracle.
	 * The observer must expose that limitation rather than borrowing the 0/0
	 * answer from the renderer. */
	AtiRage128ProbeReset(&ps_full_ib);
	AtiRage128ProbeBindPM4Observer(&ps_full_ib, true, large_mock_read_le32,
	                              &ps_full_memory, NULL, NULL);
	AtiRage128ProbeBindPM42D(&ps_full_ib, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32, &ps_full_hostdata);
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(ps_full_memory.base));
	ps_full_ib.pm4_3d_context_valid =
	    (uint16_t)(1u << ATI_RAGE128_CTX_TEX_CNTL);
	ps_full_ib.pm4_3d_context[ATI_RAGE128_CTX_TEX_CNTL] = 0x10u;
	ps_full_ib.pm4_3d_prim_tex[0] = 0x010300dau;
	ps_full_ib.pm4_3d_prim_tex[1] = 0x0418d043u;
	ps_full_ib.pm4_3d_prim_tex[2] = 0x00004155u;
	ps_full_ib.pm4_3d_prim_tex[3] = 0x002c0000u;
	ps_full_ib.pm4_3d_prim_tex_valid = 0x000fu;
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, exact_lower32_prefix[i]);
	for (unsigned i = 10u; i < 42u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, 0x22000000u + i);
	submit_partition_hostdata(42u);
	for (unsigned i = 0u; i < 6u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, exact_tex1_then_prim[i]);
	submit_partition_hostdata(6u);
	CHECK(ps_full_ib.pm4_lower_hostdata_ring[0][0].join_outcome ==
	          ATI_RAGE128_LOWER_JOIN_FILTER_UNSUPPORTED &&
	      ps_full_ib.pm4_lower_hostdata_join[0]
	          [ATI_RAGE128_LOWER_JOIN_FILTER_UNSUPPORTED] == 1u);
	ps_full_ib = ps_full_before_lower_join;

	/* Force both bounded ledgers through wrap. Chronological output must start
	 * at the oldest retained item and disclose every overwritten record. */
	for (unsigned packet = 0u; packet < 17u; ++packet) {
		for (unsigned i = 0u; i < 10u; ++i)
			large_mock_write_le32(&ps_full_memory,
			    ps_full_phys + i * 4u, duplicate8_prefix[i]);
		for (unsigned i = 10u; i < 42u; ++i)
			large_mock_write_le32(&ps_full_memory,
			    ps_full_phys + i * 4u, 0u);
		large_mock_write_le32(&ps_full_memory, ps_full_phys + 41u * 4u,
		    0x42010000u + packet);
		submit_partition_hostdata(42u);
	}
	large_mock_write_le32(&ps_full_memory, ps_full_phys, 0xc0009400u);
	large_mock_write_le32(&ps_full_memory, ps_full_phys + 4u, 0u);
	submit_partition_hostdata(2u);
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, duplicate8_prefix[i]);
	for (unsigned i = 10u; i < 42u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, 0u);
	submit_partition_hostdata(42u);
	large_mock_write_le32(&ps_full_memory, ps_full_phys, 0x00408732u);
	for (unsigned i = 0u; i < 65u; ++i)
		large_mock_write_le32(&ps_full_memory, ps_full_phys + (i + 1u) * 4u,
		    0xabc00000u + i);
	submit_partition_hostdata(66u);
	for (unsigned i = 0u; i < 4u; ++i)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_phys + i * 4u, prim_without_tex[i]);
	submit_partition_hostdata(4u);
	CHECK(ps_full_ib.pm4_lower_hostdata_total[0] == 26u &&
	      ps_full_ib.pm4_lower_hostdata_overwritten[0] == 10u &&
	      ps_full_ib.pm4_lower_hostdata_ring[0][10].words[41] == 0x42010002u &&
	      ps_full_ib.pm4_lower_tex_write_total == 69u &&
	      ps_full_ib.pm4_lower_tex_write_overwritten == 5u &&
	      ps_full_ib.pm4_lower_tex_writes[5].payload_index == 1u &&
	      ps_full_ib.pm4_lower_tex_writes[5].tex_index == 3u &&
	      ps_full_ib.pm4_lower_tex_writes[5].value == 0xabc00001u &&
	      ps_full_ib.pm4_lower_hostdata_disposition[0]
	          [ATI_RAGE128_LOWER_DISP_PRIMITIVE_WITH_TEX] == 3u);
	CHECK(AtiRage128ProbeFormatLowerHostdata(
	          &ps_full_ib, lower_stats, sizeof(lower_stats)) &&
	      strstr(lower_stats, "f0:{t26/c25/r1/keep16/over10/") != NULL &&
	      strstr(lower_stats, "rc1/sc1/") != NULL &&
	      strstr(lower_stats, "42010002]") != NULL &&
	      strstr(lower_stats, "tex={t69/keep64/over5/") != NULL &&
	      strstr(lower_stats, "/sc1/events[") != NULL &&
	      strstr(lower_stats, "/i1/TEX3@1cc8=abc00001") != NULL);

	/* Exact executor control from run 20260810-132418.20797. The Type-0 write
	 * and c808 packet share one IB, proving state provenance 2 rather than merely
	 * borrowing an earlier MMIO latch. Only this 64x64 base later equals TEX6. */
	AtiRage128ProbeReset(&ps_full_ib);
	static uint8_t hostdata64_vram[0x002bb000] = {};
	static uint32_t hostdata64_raster[2048] = {};
	MockHostDataMemory hostdata64_memory = {};
	hostdata64_memory.vram = hostdata64_vram;
	hostdata64_memory.vram_size = sizeof(hostdata64_vram);
	AtiRage128ProbeBindPM4Observer(&ps_full_ib, true, large_mock_read_le32,
	                              &ps_full_memory, NULL, NULL);
	AtiRage128ProbeBindPM42D(&ps_full_ib, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32_memory, &hostdata64_memory);
	for (unsigned page = 0u; page < 9u; ++page)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_memory.base + ((ps_full_gpu_offset >> 12u) + page) * 4u,
		    (ps_full_phys + page * 0x1000u) | 1u);
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(ps_full_memory.base));
	for (unsigned i = 0u; i < 2048u; ++i)
		hostdata64_raster[i] = ((i * 2u + 2u) << 16u) | (i * 2u + 1u);
	auto author_hostdata64 = [&](uint32_t gui, uint32_t descriptor,
	                             uint32_t clip_bottom_right,
	                             uint32_t width, uint32_t height,
	                             uint32_t count, uint32_t datatype) {
		const uint32_t prefix[12] = {
			ATI_RAGE128_DP_DATATYPE / 4u, datatype, 0xc8089400u,
			gui, descriptor, 0u, clip_bottom_right, 0u, 0u, 0u,
			(height << 16u) | width, count
		};
		for (unsigned i = 0u; i < 12u; ++i)
			large_mock_write_le32(&ps_full_memory,
			    ps_full_phys + i * 4u, prefix[i]);
		for (unsigned i = 0u; i < 2048u; ++i)
			large_mock_write_le32(&ps_full_memory,
			    ps_full_phys + (12u + i) * 4u, hostdata64_raster[i]);
	};
	auto submit_hostdata64 = [&]() {
		AtiRage128ProbeWrite(&ps_full_ib,
		                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&ps_full_ib,
		                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_HI,
		                     4, pci_bus32(ps_full_gpu_offset));
		AtiRage128ProbeWrite(&ps_full_ib,
		                     ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(2060u));
	};
	/* The packet, not a fixed allocator address, owns the surface. This second
	 * independently observed base exercises the bounded c808 contract. */
	const uint32_t exact64_descriptor = 0x81015a78u;
	author_hostdata64(0x53cc33fau, exact64_descriptor, 0x08000800u,
	                  64u, 64u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	CHECK(ps_full_ib.pm4_hostdata64_total == 1u &&
	      ps_full_ib.pm4_hostdata64_accepted == 1u &&
	      ps_full_ib.pm4_2d_hostdata_accepted == 1u &&
	      hostdata64_memory.calls == 1u &&
	      hostdata64_memory.source.nonzero16 == 4096u &&
	      hostdata64_memory.source.hash == hostdata64_memory.readback.hash &&
	      hostdata64_memory.source.nonzero16 ==
	          hostdata64_memory.readback.nonzero16 &&
	      hostdata64_vram[0x002b4f00u] == 0x00u &&
	      hostdata64_vram[0x002b4f01u] == 0x01u);

	/* Nearby values each fail at one named decision. They must never widen the
	 * licensed family merely because their raster bodies are complete. */
	author_hostdata64(0x53cc33fau, exact64_descriptor, 0x08000800u,
	                  64u, 64u, 2048u, 0u);
	submit_hostdata64();
	author_hostdata64(0x53cc33fbu, exact64_descriptor, 0x08000800u,
	                  64u, 64u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	author_hostdata64(0x53cc33fau, exact64_descriptor, 0x08000800u,
	                  32u, 64u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	author_hostdata64(0x53cc33fau, exact64_descriptor, 0x08000800u,
	                  64u, 64u, 2047u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	author_hostdata64(0x53cc33fau, 0x82015a70u, 0x08000800u,
	                  64u, 64u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	author_hostdata64(0x53cc33fau, 0x01015a70u, 0x08000800u,
	                  64u, 64u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	author_hostdata64(0x53cc33fau, 0x81015a71u, 0x08000800u,
	                  64u, 64u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	author_hostdata64(0x53cc33fau, 0x810ffff8u, 0x08000800u,
	                  64u, 64u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	MockHostData hostdata64_sink_reject = {};
	AtiRage128ProbeBindPM42D(&ps_full_ib, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32_reject, &hostdata64_sink_reject);
	author_hostdata64(0x53cc33fau, exact64_descriptor, 0x08000800u,
	                  64u, 64u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	CHECK(hostdata64_sink_reject.calls == 1u &&
	      hostdata64_memory.calls == 1u);

	/* Remove the final payload page after establishing a nonzero destination.
	 * The executor must finish every guest read before invoking the atomic sink. */
	AtiRage128ProbeBindPM42D(&ps_full_ib, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32_memory, &hostdata64_memory);
	AtiRage128TextureUploadDescriptor exact64_decoded = {};
	AtiRage128TextureWordCensus before_failed_read = {}, after_failed_read = {};
	CHECK(AtiRage128DecodeHostdata16Descriptor(exact64_descriptor, 64u, 64u,
	          &exact64_decoded) &&
	      AtiRage128CensusUploadSurface16(hostdata64_vram,
	          sizeof(hostdata64_vram), &exact64_decoded, 64u, 64u,
	          &before_failed_read));
	large_mock_write_le32(&ps_full_memory,
	    ps_full_memory.base + ((ps_full_gpu_offset >> 12u) + 2u) * 4u, 0u);
	author_hostdata64(0x53cc33fau, exact64_descriptor, 0x08000800u,
	                  64u, 64u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	CHECK(hostdata64_memory.calls == 1u &&
	      AtiRage128CensusUploadSurface16(hostdata64_vram,
	          sizeof(hostdata64_vram), &exact64_decoded, 64u, 64u,
	          &after_failed_read) &&
	      before_failed_read.hash == after_failed_read.hash &&
	      before_failed_read.nonzero16 == after_failed_read.nonzero16);
	large_mock_write_le32(&ps_full_memory,
	    ps_full_memory.base + ((ps_full_gpu_offset >> 12u) + 2u) * 4u,
	    (ps_full_phys + 2u * 0x1000u) | 1u);
	CHECK(ps_full_ib.pm4_hostdata64_total == 11u &&
	      ps_full_ib.pm4_hostdata64_accepted == 1u &&
	      ps_full_ib.pm4_hostdata64_reject_reason[
	          ATI_RAGE128_HOSTDATA64_REJECT_STATE] == 1u &&
	      ps_full_ib.pm4_hostdata64_reject_reason[
	          ATI_RAGE128_HOSTDATA64_REJECT_GUI] == 1u &&
	      ps_full_ib.pm4_hostdata64_reject_reason[
	          ATI_RAGE128_HOSTDATA64_REJECT_SHAPE] == 2u &&
	      ps_full_ib.pm4_hostdata64_reject_reason[
	          ATI_RAGE128_HOSTDATA64_REJECT_PITCH] == 1u &&
	      ps_full_ib.pm4_hostdata64_reject_reason[
	          ATI_RAGE128_HOSTDATA64_REJECT_TILE] == 1u &&
	      ps_full_ib.pm4_hostdata64_reject_reason[
	          ATI_RAGE128_HOSTDATA64_REJECT_BOUNDS] == 2u &&
	      ps_full_ib.pm4_hostdata64_reject_reason[
	          ATI_RAGE128_HOSTDATA64_REJECT_READ] == 1u &&
	      ps_full_ib.pm4_hostdata64_reject_reason[
	          ATI_RAGE128_HOSTDATA64_REJECT_SINK] == 1u);
	CHECK(AtiRage128ProbeFormatStats(&ps_full_ib, ring_stats,
	                                 sizeof(ring_stats)) &&
	      strstr(ring_stats,
	          "hostdata64={total:11,accepted:1,rejected:10,conserve:1,"
	          "reasons:1/1/2/1/1/2/1/1}") != NULL);

	/* The same 2058-word payload has two evidenced Ps geometries. Keep the
	 * established tiled 64x64 path intact and admit linear 128x32 only behind
	 * the large-upload gate with a fully decoded, bounded descriptor. */
	AtiRage128ProbeReset(&ps_full_ib);
	hostdata64_memory.calls = 0u;
	AtiRage128ProbeBindPM4Observer(&ps_full_ib, true, large_mock_read_le32,
	                              &ps_full_memory, NULL, NULL);
	AtiRage128ProbeBindPM42D(&ps_full_ib, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32_memory, &hostdata64_memory);
	AtiRage128ProbeWrite(&ps_full_ib,
	                     ps_full_ib.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(ps_full_memory.base));
	const uint32_t exact_linear32x128 = 0x00815c50u;
	author_hostdata64(0x53cc33fau, exact_linear32x128, 0x08000800u,
	                  32u, 128u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	CHECK(hostdata64_memory.calls == 0u);
	AtiRage128ProbeSetLargeHostdataExecution(&ps_full_ib, true);
	author_hostdata64(0x53cc33fau, exact64_descriptor, 0x08000800u,
	                  64u, 64u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	author_hostdata64(0x53cc33fau, exact_linear32x128, 0x08000800u,
	                  32u, 128u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	CHECK(hostdata64_memory.calls == 2u &&
	      hostdata64_memory.source.words16 == 4096u &&
	      hostdata64_memory.source.hash == hostdata64_memory.readback.hash &&
	      hostdata64_memory.source.nonzero16 ==
	          hostdata64_memory.readback.nonzero16 &&
	      hostdata64_vram[0x002b4f00u] == 0x00u &&
	      hostdata64_vram[0x002b4f01u] == 0x01u &&
	      hostdata64_vram[0x002b8a00u] == 0x00u &&
	      hostdata64_vram[0x002b8a01u] == 0x01u);
	/* Width, height, and pitch are independent packet-authored constraints;
	 * equal-area or sampler-shaped substitutes must fail before the sink. */
	author_hostdata64(0x53cc33fau, exact_linear32x128,
	                  0x08000800u, 64u, 64u, 2048u,
	                  ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	author_hostdata64(0x53cc33fau, exact_linear32x128, 0x08000800u,
	                  32u, 64u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	author_hostdata64(0x53cc33fau, 0x01015c50u, 0x08000800u,
	                  32u, 128u, 2048u, ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_hostdata64();
	CHECK(hostdata64_memory.calls == 2u &&
	      ps_full_ib.pm4_hostdata64_total == 6u &&
	      ps_full_ib.pm4_hostdata64_accepted == 2u &&
	      ps_full_ib.pm4_linear32x128_considered == 3u &&
	      ps_full_ib.pm4_linear32x128_predicate_match == 1u &&
	      ps_full_ib.pm4_linear32x128_executed == 1u &&
	      ps_full_ib.pm4_linear32x128_sink_write == 1u &&
	      ps_full_ib.pm4_linear32x128_history_append == 1u &&
	      ps_full_ib.pm4_hostdata2058_reject_total == 4u &&
	      ps_full_ib.pm4_hostdata2058_reject_overwritten == 0u);
	const AtiRage128PM4Hostdata2058RejectSample &linear_reject =
	    ps_full_ib.pm4_hostdata2058_reject_samples[0];
	CHECK(linear_reject.packet_words == 2058u &&
	      linear_reject.header == 0xc8089400u &&
	      linear_reject.raw_valid == 0x03ffu &&
	      linear_reject.reject_stage == ATI_RAGE128_HOSTDATA64_REJECT_SHAPE &&
	      linear_reject.dp_datatype_valid == 1u &&
	      linear_reject.dp_datatype == ATI_RAGE128_HOST_BIG_ENDIAN_EN &&
	      linear_reject.setup[0] == 0x53cc33fau &&
	      linear_reject.setup[1] == exact_linear32x128 &&
	      linear_reject.setup[2] == 0u &&
	      linear_reject.setup[3] == 0x08000800u &&
	      linear_reject.setup[4] == 0u && linear_reject.setup[5] == 0u &&
	      linear_reject.setup[6] == 0u &&
	      linear_reject.setup[7] == 0x00800020u &&
	      linear_reject.setup[8] == 2048u);
	static char hostdata2058_stats[16384];
	CHECK(AtiRage128ProbeFormatStats(&ps_full_ib, hostdata2058_stats,
	                                 sizeof(hostdata2058_stats)) &&
	      strstr(hostdata2058_stats,
	          "hostdata2058reject={total:4,keep:4,over:0,linear:3/1/1/1/1,") !=
	          NULL &&
	      strstr(hostdata2058_stats,
	          "/st2/hc8089400/w2058/v3ff/dt1.20000000.p2/"
	          "raw[53cc33fa.00815c50.00000000.08000800") != NULL);

	/* The authentic 256x64 atlas shares 8202 words with established 128x128.
	 * Preserve that control, admit one exact dynamic descriptor, and retain
	 * independent geometry/pitch/tile/bounds negatives in the raw ledger. */
	auto author_hostdata8202 = [&](uint32_t descriptor, uint32_t width,
	                               uint32_t height) {
		for (uint32_t i = 0u; i < 8202u; ++i)
			large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, 0u);
		const uint32_t setup[10] = {
		    0xe0089400u, 0x53cc33fau, descriptor, 0u, 0x08000800u,
		    0u, 0u, 0u, (height << 16u) | width, 8192u
		};
		for (unsigned i = 0u; i < 10u; ++i)
			large_mock_write_le32(&ps_full_memory, ps_full_phys + i * 4u, setup[i]);
		large_mock_write_le32(&ps_full_memory, ps_full_phys + 40u, 0x01020304u);
	};
	auto submit_hostdata8202 = [&]() {
		AtiRage128ProbeWrite(&ps_full_ib, ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&ps_full_ib, ps_full_ib.base + ATI_RAGE128_PM4_FIFO_HI,
		                     4, pci_bus32(ps_full_gpu_offset));
		AtiRage128ProbeWrite(&ps_full_ib, ps_full_ib.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(8204u));
	};
	const uint64_t accepted_before_8202 = ps_full_ib.pm4_2d_hostdata_accepted;
	const uint64_t sink_before_8202 = hostdata64_memory.calls;
	/* The earlier 2058 control needs only three source pages. This packet spans
	 * nine; map the full bounded fixture so a read failure cannot masquerade as
	 * a regression in the established 128x128 executor. */
	for (unsigned page = 0u; page < 9u; ++page)
		large_mock_write_le32(&ps_full_memory,
		    ps_full_memory.base + ((ps_full_gpu_offset >> 12u) + page) * 4u,
		    (ps_full_phys + page * 0x1000u) | 1u);
	author_hostdata8202(0x820117e0u, 128u, 128u);
	submit_hostdata8202();
	author_hostdata8202(0x84012488u, 256u, 64u);
	submit_hostdata8202();
	author_hostdata8202(0x84012488u, 128u, 64u);
	submit_hostdata8202();
	author_hostdata8202(0x82012488u, 256u, 64u);
	submit_hostdata8202();
	author_hostdata8202(0x04012488u, 256u, 64u);
	submit_hostdata8202();
	author_hostdata8202(0x840ffff8u, 256u, 64u);
	submit_hostdata8202();
	CHECK(ps_full_ib.pm4_2d_hostdata_accepted == accepted_before_8202 + 2u &&
	      hostdata64_memory.calls == sink_before_8202 + 2u &&
	      ps_full_ib.pm4_hostdata8202_reject_total == 4u &&
	      ps_full_ib.pm4_hostdata8202_reject_overwritten == 0u &&
	      ps_full_ib.pm4_tiled256x64_considered == 6u &&
	      ps_full_ib.pm4_tiled256x64_predicate_match == 1u &&
	      ps_full_ib.pm4_tiled256x64_executed == 1u &&
	      ps_full_ib.pm4_tiled256x64_sink_write == 1u &&
	      ps_full_ib.pm4_tiled256x64_history_append == 1u);
	const AtiRage128PM4Hostdata8202RejectSample &atlas_reject =
	    ps_full_ib.pm4_hostdata8202_reject_samples[0];
	CHECK(atlas_reject.header == 0xe0089400u &&
	      atlas_reject.packet_words == 8202u && atlas_reject.raw_valid == 0x03ffu &&
	      atlas_reject.reject_stage == ATI_RAGE128_HOSTDATA_REJECT_GEOMETRY &&
	      atlas_reject.decoded_valid == 1u && atlas_reject.base == 0x00249100u &&
	      atlas_reject.pitch == 256u && atlas_reject.tiled == 1u &&
	      atlas_reject.x == 0u && atlas_reject.y == 0u &&
	      atlas_reject.width == 128u && atlas_reject.height == 64u &&
	      atlas_reject.raster_word_count == 8192u &&
	      atlas_reject.setup[0] == 0x53cc33fau &&
	      atlas_reject.setup[1] == 0x84012488u);
	CHECK(AtiRage128ProbeFormatStats(&ps_full_ib, hostdata2058_stats,
	                                 sizeof(hostdata2058_stats)) &&
	      strstr(hostdata2058_stats,
	          "hostdata8202reject={total:4,keep:4,over:0,"
	          "tiled256x64:6/1/1/1/1,") != NULL &&
	      strstr(hostdata2058_stats,
	          "/st3/he0089400/w8202/v3ff/dt1.20000000.p2/"
	          "dec1/b00249100/p256/t1/r0,0+128x64/n8192/") != NULL);

	/* Positive control for the causal texture ledger: state and NOP packets may
	 * intervene between an accepted upload and the consuming primitive. A newer
	 * accepted upload replaces the arm, proving both lifetime rules explicitly. */
	static AtiRage128ProbeDevice tex_pair = {};
	static LargeMockGuestMemory tex_pair_memory = {};
	static MockHostData tex_pair_hostdata = {};
	static MockPrim tex_pair_prim = {};
	tex_pair_memory.base = 0x18000000u;
	const uint32_t tex_pair_gpu = 0x00010000u;
	const uint32_t tex_pair_phys = tex_pair_memory.base + 0x4000u;
	AtiRage128ProbeInit(&tex_pair);
	AtiRage128ProbeBindPM4Observer(&tex_pair, true, large_mock_read_le32,
	                              &tex_pair_memory, NULL, NULL);
	AtiRage128ProbeBindPM42D(&tex_pair, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32, &tex_pair_hostdata);
	AtiRage128ProbeBindPM43D(&tex_pair, true, mock_prim32, &tex_pair_prim);
	tex_pair.pm4_vc_fpu_setup =
	    ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
	tex_pair.pm4_vc_fpu_setup_valid = true;
	for (unsigned page = 0; page < 9u; ++page)
		large_mock_write_le32(&tex_pair_memory,
		    tex_pair_memory.base + ((tex_pair_gpu >> 12) + page) * 4u,
		    (tex_pair_phys + page * 0x1000u) | 1u);
	AtiRage128ProbeWrite(&tex_pair,
	                     tex_pair.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(tex_pair_memory.base));
	auto submit_tex_pair_ib = [&](uint32_t words) {
		AtiRage128ProbeWrite(&tex_pair,
		                     tex_pair.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&tex_pair,
		                     tex_pair.base + ATI_RAGE128_PM4_FIFO_HI,
		                     4, pci_bus32(tex_pair_gpu));
		AtiRage128ProbeWrite(&tex_pair,
		                     tex_pair.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(words));
	};
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 0u,
	                      ATI_RAGE128_DP_DATATYPE / 4u);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 4u,
	                      ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_tex_pair_ib(2u);
	CHECK(tex_pair.pm4_dp_datatype_provenance ==
	          ATI_RAGE128_DP_DATATYPE_TYPE0 &&
	      tex_pair.pm4_dp_datatype == ATI_RAGE128_HOST_BIG_ENDIAN_EN &&
	      AtiRage128ProbeRead(&tex_pair,
	          tex_pair.base + ATI_RAGE128_DP_DATATYPE, 4) ==
	          pci_bus32(ATI_RAGE128_HOST_BIG_ENDIAN_EN));
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 0u, 0x000d072cu);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 4u, 0x00030000u);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 8u, 0u);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 12u, 0x00000777u);
	for (unsigned mip = 0; mip < ATI_RAGE128_TEXTURE_PAIR_MIPS; ++mip)
		large_mock_write_le32(&tex_pair_memory,
		    tex_pair_phys + (4u + mip) * 4u,
		    mip == 0u ? 0x402aa400u : 0x41000000u + mip * 0x10000u);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 15u * 4u,
	                      0x80000000u);
	submit_tex_pair_ib(16u);
	for (unsigned i = 0; i < 10u; ++i)
		large_mock_write_le32(&tex_pair_memory, tex_pair_phys + i * 4u,
		                      ps_full_prefix[i]);
	for (unsigned i = 10u; i < 8202u; ++i)
		large_mock_write_le32(&tex_pair_memory, tex_pair_phys + i * 4u, 0u);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 10u * 4u,
	                      0x3a801280u);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 8201u * 4u,
	                      0x37803a80u);
	submit_tex_pair_ib(8202u);
	CHECK(tex_pair.pm4_texture_pair_armed &&
	      tex_pair.pm4_texture_uploads == 1u &&
	      tex_pair.pm4_texture_paired == 0u &&
	      tex_pair.pm4_texture_unpaired == 0u);
	/* Replaying the exact accepted upload replaces, rather than pairs, the arm. */
	submit_tex_pair_ib(8202u);
	CHECK(tex_pair.pm4_texture_pair_armed &&
	      tex_pair.pm4_texture_uploads == 2u &&
	      tex_pair.pm4_texture_superseded == 1u);
	/* Type-0 texture state followed by a Type-2 NOP is legitimate setup. */
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 0u,
	                      0x00010000u | ATI_RAGE128_PRIM_TEX_CNTL_C / 4u);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 4u, 0x00030000u);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 8u, 0u);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 12u, 0x80000000u);
	submit_tex_pair_ib(4u);
	CHECK(tex_pair.pm4_texture_pair_armed);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 0u, 0xc0022500u);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 4u,
	                      ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 8u,
	                      ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	large_mock_write_le32(&tex_pair_memory, tex_pair_phys + 12u, 0u);
	submit_tex_pair_ib(4u);
	CHECK(!tex_pair.pm4_texture_pair_armed &&
	      tex_pair.pm4_texture_paired == 1u &&
	      tex_pair.pm4_texture_unpaired == 0u &&
	      tex_pair.pm4_texture_superseded == 1u &&
	      tex_pair.pm4_texture_mip_match[0] == 1u &&
	      tex_pair.pm4_texture_mode_mismatch == 0u &&
	      tex_pair.pm4_texture_pair_sample_count == 1u &&
	      tex_pair.pm4_texture_pair_samples[0].packets_elapsed == 2u &&
	      tex_pair.pm4_texture_pair_samples[0].words_elapsed == 4u &&
	      tex_pair.pm4_texture_pair_samples[0].upload_base == 0x002aa400u &&
	      tex_pair.pm4_texture_pair_samples[0].upload_end == 0x002b2400u &&
	      tex_pair.pm4_texture_pair_samples[0].upload_pitch_bytes == 256u &&
	      tex_pair.pm4_texture_pair_samples[0].upload_tile == 1u &&
	      tex_pair.pm4_texture_pair_samples[0].dp_datatype_provenance ==
	          ATI_RAGE128_DP_DATATYPE_TYPE0 &&
	      tex_pair.pm4_texture_pair_samples[0].payload_hash != 0u &&
	      tex_pair.pm4_texture_pair_samples[0].payload_nonzero == 2u &&
	      tex_pair.pm4_texture_pair_samples[0].tex_size_pitch == 0x00000777u &&
	      tex_pair.pm4_texture_pair_samples[0].tex_offset[0] == 0x402aa400u &&
	      tex_pair.pm4_texture_pair_samples[0].mip_overlap == 1u &&
	      tex_pair.pm4_texture_pair_samples[0].mode_mismatch == 0u);
	CHECK(AtiRage128ProbeFormatStats(&tex_pair, ring_stats,
	                                 sizeof(ring_stats)));
	CHECK(strstr(ring_stats,
	             "tex_pair={armed:0,uploads:2,paired:1,unpaired:0,superseded:1,elapsed:2/4,mip:[1,0,0,0,0,0,0,0,0,0,0],mode_mismatch:0") != NULL);

	/* c208 remains a rejected 32x32 layout, but its exact guest chronology is
	 * retained so future TEX5 selection can be proved without executing pixels.
	 * Starting near a page end also gives the read-failure arm a real boundary. */
	static AtiRage128ProbeDevice c208 = {};
	static LargeMockGuestMemory c208_memory = {};
	static MockHostData c208_sink = {};
	c208_memory.base = 0x19000000u;
	const uint32_t c208_gpu = 0x00020c00u;
	const uint32_t c208_phys_page = c208_memory.base + 0x8000u;
	const uint32_t c208_phys = c208_phys_page + 0x0c00u;
	AtiRage128ProbeInit(&c208);
	AtiRage128ProbeBindPM4Observer(&c208, true, large_mock_read_le32,
	                              &c208_memory, NULL, NULL);
	AtiRage128ProbeBindPM42D(&c208, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32, &c208_sink);
	large_mock_write_le32(&c208_memory,
	    c208_memory.base + (c208_gpu >> 12u) * 4u, c208_phys_page | 1u);
	large_mock_write_le32(&c208_memory,
	    c208_memory.base + ((c208_gpu >> 12u) + 1u) * 4u,
	    (c208_phys_page + 0x1000u) | 1u);
	AtiRage128ProbeWrite(&c208, c208.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(c208_memory.base));
	c208.pm4_dp_datatype_valid = true;
	c208.pm4_dp_datatype = ATI_RAGE128_HOST_BIG_ENDIAN_EN;
	c208.pm4_dp_datatype_provenance = ATI_RAGE128_DP_DATATYPE_TYPE0;
	auto submit_c208 = [&](uint32_t words) {
		AtiRage128ProbeWrite(&c208, c208.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&c208, c208.base + ATI_RAGE128_PM4_FIFO_HI,
		                     4, pci_bus32(c208_gpu));
		AtiRage128ProbeWrite(&c208, c208.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(words));
	};
	auto author_c208 = [&](uint32_t base, uint32_t first_raster) {
		const uint32_t prefix[10] = {
			0xc2089400u, 0x53cc33fau, 0x00800000u | (base / 32u),
			0u, 0x08000800u, 0u, 0u, 0u, 0x00200020u, 512u
		};
		for (unsigned i = 0u; i < 10u; ++i)
			large_mock_write_le32(&c208_memory, c208_phys + i * 4u, prefix[i]);
		for (unsigned i = 0u; i < 512u; ++i)
			large_mock_write_le32(&c208_memory,
			    c208_phys + (10u + i) * 4u, i == 0u ? first_raster : 0u);
	};
	auto select_tex5_and_draw = [&](uint32_t base, uint32_t size_pitch) {
		c208.pm4_3d_context_valid |=
		    (uint16_t)(1u << ATI_RAGE128_CTX_TEX_CNTL);
		c208.pm4_3d_context[ATI_RAGE128_CTX_TEX_CNTL] |= 0x10u;
		c208.pm4_3d_prim_tex_valid |= 0x000fu;
		c208.pm4_3d_prim_tex[0] = 0x00030000u;
		c208.pm4_3d_prim_tex[2] = size_pitch;
		c208.pm4_3d_prim_tex[3] = base;
		large_mock_write_le32(&c208_memory, c208_phys,
		    (ATI_RAGE128_PRIM_TEX_CNTL_C + 8u * 4u) / 4u);
		large_mock_write_le32(&c208_memory, c208_phys + 4u, base);
		submit_c208(2u);
		large_mock_write_le32(&c208_memory, c208_phys, 0xc0022500u);
		large_mock_write_le32(&c208_memory, c208_phys + 4u,
		    ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
		large_mock_write_le32(&c208_memory, c208_phys + 8u,
		    ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
		large_mock_write_le32(&c208_memory, c208_phys + 12u, 0u);
		submit_c208(4u);
	};
	for (unsigned i = 0u; i < 17u; ++i) {
		author_c208(0x00300000u + i * 0x800u, i == 0u ? 0u : i);
		submit_c208(522u);
	}
	CHECK(c208.pm4_c208_total == 17u && c208.pm4_c208_overwritten == 0u &&
	      c208.pm4_c208_dropped == 0u && c208.pm4_c208_zero == 1u &&
	      c208.pm4_c208_nonzero == 16u && c208.pm4_c208_read_fail == 0u &&
	      c208.pm4_c208_distinct_base_count == 16u &&
	      c208.pm4_hostdata94_accepted == 17u &&
	      c208.pm4_2d_hostdata_accepted == 17u && c208_sink.calls == 17u &&
	      c208.pm4_hostdata32_total == 17u &&
	      c208.pm4_hostdata32_accepted == 17u);
	for (unsigned i = 0u; i < 17u; ++i) {
		const AtiRage128C208Candidate &candidate = c208.pm4_c208_history[i];
		CHECK(candidate.seq == i + 1u && candidate.base == 0x00300000u + i * 0x800u &&
		      candidate.pitch_pixels == 32u && !candidate.tiled &&
		      candidate.extent_end - candidate.extent_begin == 2048u &&
		      candidate.payload_words_read == 512u && candidate.read_complete &&
		      candidate.read_failures == 0u && candidate.payload_hash != 0u);
	}
	/* Newest matching preceding row wins even though twelve later, disjoint
	 * uploads exist. Repeating a draw does not invent a second joined base. */
	select_tex5_and_draw(0x00302800u, 0x00000550u);
	select_tex5_and_draw(0x00302800u, 0x00000550u);
	CHECK(c208.pm4_c208_join_outcome[ATI_RAGE128_C208_JOINED] == 2u &&
	      c208.pm4_c208_joined_base_count == 1u &&
	      c208.pm4_c208_join_events[0].candidate_seq == 6u &&
	      c208.pm4_c208_join_events[0].base == 0x00302800u &&
	      c208.pm4_c208_join_events[0].age > 0u);
	select_tex5_and_draw(0x00303000u, 0x00000550u);
	select_tex5_and_draw(0x00303000u, 0x00000aa0u);
	CHECK(c208.pm4_c208_join_outcome[ATI_RAGE128_C208_JOINED] == 3u &&
	      c208.pm4_c208_joined_base_count == 2u &&
	      c208.pm4_c208_draw_seen == 4u && c208.pm4_c208_draw_total == 3u &&
	      c208.pm4_c208_state_rejected[
	          ATI_RAGE128_C208_STATE_DIMENSIONS] == 1u);
	/* A newer same-base packet whose raster crosses an unmapped page blocks
	 * fallback to sequence 6. This is evidence failure, never an upload retry. */
	large_mock_write_le32(&c208_memory,
	    c208_memory.base + ((c208_gpu >> 12u) + 1u) * 4u, 0u);
	author_c208(0x00302800u, 0x55u);
	submit_c208(522u);
	large_mock_write_le32(&c208_memory,
	    c208_memory.base + ((c208_gpu >> 12u) + 1u) * 4u,
	    (c208_phys_page + 0x1000u) | 1u);
	CHECK(c208.pm4_c208_read_fail == 1u &&
	      !c208.pm4_c208_history[17].read_complete &&
	      c208.pm4_c208_history[17].payload_words_read < 512u);
	select_tex5_and_draw(0x00302800u, 0x00000550u);
	CHECK(c208.pm4_c208_join_outcome[ATI_RAGE128_C208_INVALID_CANDIDATE] == 1u &&
	      c208.pm4_c208_join_outcome[ATI_RAGE128_C208_JOINED] == 3u);
	/* A candidate authored after TEX5 is future-only for that draw. */
	author_c208(0x00310000u, 1u);
	submit_c208(522u);
	const uint64_t future_seq = c208.pm4_c208_history[18].seq;
	c208.pm4_3d_prim_tex_valid |= (uint16_t)(1u << 8u);
	c208.pm4_3d_prim_tex[2] = 0x00000550u;
	c208.pm4_3d_prim_tex[8] = 0x00310000u;
	c208.pm4_3d_prim_tex_seq[8] = future_seq - 1u;
	large_mock_write_le32(&c208_memory, c208_phys, 0xc0022500u);
	large_mock_write_le32(&c208_memory, c208_phys + 4u,
	    ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
	large_mock_write_le32(&c208_memory, c208_phys + 8u,
	    ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	large_mock_write_le32(&c208_memory, c208_phys + 12u, 0u);
	submit_c208(4u);
	CHECK(c208.pm4_c208_join_outcome[ATI_RAGE128_C208_NO_PRECEDING] == 1u &&
	      c208.pm4_c208_future_only == 1u);
	/* Overwrite the early matching base with disjoint evidence, then prove the
	 * bounded ring reports no join rather than searching discarded history. */
	for (unsigned i = 0u; i < 32u; ++i) {
		author_c208(0x00400000u + i * 0x800u, i + 1u);
		submit_c208(522u);
	}
	select_tex5_and_draw(0x00302800u, 0x00000550u);
	CHECK(c208.pm4_c208_overwritten == 19u && c208.pm4_c208_dropped == 0u &&
	      c208.pm4_c208_join_outcome[ATI_RAGE128_C208_NO_PRECEDING] == 2u &&
	      c208.pm4_c208_draw_seen == 7u && c208.pm4_c208_draw_total == 6u &&
	      c208.pm4_c208_draw_seen == c208.pm4_c208_draw_total + 1u &&
	      c208.pm4_c208_draw_total ==
	          c208.pm4_c208_join_outcome[ATI_RAGE128_C208_JOINED] +
	          c208.pm4_c208_join_outcome[ATI_RAGE128_C208_NO_PRECEDING] +
	          c208.pm4_c208_join_outcome[ATI_RAGE128_C208_INVALID_STATE] +
	          c208.pm4_c208_join_outcome[ATI_RAGE128_C208_INVALID_CANDIDATE] +
	          c208.pm4_c208_join_outcome[ATI_RAGE128_C208_AMBIGUOUS] &&
	      c208_sink.calls == 50u && c208.pm4_2d_hostdata_accepted == 50u &&
	      c208.pm4_hostdata32_total == 51u &&
	      c208.pm4_hostdata32_accepted == 50u &&
	      c208.pm4_hostdata32_reject_reason[
	          ATI_RAGE128_HOSTDATA32_REJECT_READ] == 1u);
	static char c208_stats[131072];
	CHECK(AtiRage128ProbeFormatStats(&c208, c208_stats, sizeof(c208_stats)) &&
	      strstr(c208_stats,
	          "c208={candidates:51,retained:32,overwrite:19,drop:0,"
	          "payload:49/1/1,bases:32/17,draws:7/6/1,seen_conserve:1,"
	          "state:0/0/0/0/0/1,outcomes:3/2/0/1/0,conserve:1,"
	          "future:1") != NULL &&
	      strstr(c208_stats, "/p32/t0/") != NULL);

	/* Zero, odd, and wrapping submissions are structural no-read boundaries.
	 * There is deliberately no substitute size ceiling: complete even streams
	 * remain governed by packet grammar and 32-bit address representability. */
	static AtiRage128ProbeDevice bad_bounds = {};
	static MockGuestMemory bad_bounds_memory = {};
	bad_bounds_memory.base = 0x16000000u;
	AtiRage128ProbeInit(&bad_bounds);
	AtiRage128ProbeBindPM4Observer(&bad_bounds, true, mock_read_le32,
	                              &bad_bounds_memory, NULL, NULL);
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(0u));
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0u));
	CHECK(bad_bounds.pm4_launches == 1 && bad_bounds.pm4_malformed == 1 &&
	      bad_bounds.pm4_gart_failures == 0 &&
	      bad_bounds_memory.read_calls == 0u);
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(0u));
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(3u));
	CHECK(bad_bounds.pm4_launches == 2 && bad_bounds.pm4_malformed == 2 &&
	      bad_bounds.pm4_gart_failures == 0 &&
	      bad_bounds_memory.read_calls == 0u);
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(0xfffff000u));
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(8202u));
	CHECK(bad_bounds.pm4_launches == 3 && bad_bounds.pm4_malformed == 3 &&
	      bad_bounds.pm4_malformed_invalid_size == 2u &&
	      bad_bounds.pm4_malformed_wrap == 1u &&
	      bad_bounds.pm4_malformed_packet == 0u &&
	      bad_bounds.pm4_gart_failures == 0 &&
	      bad_bounds_memory.read_calls == 0u);

	/* A syntactically valid IB may still truncate its first packet. Retain the
	 * exact first tuple so this is distinguishable from size and wrap failures. */
	mock_write_le32(&bad_bounds_memory, bad_bounds_memory.base + 0u,
	                (bad_bounds_memory.base + 0x1000u) | 1u);
	mock_write_le32(&bad_bounds_memory, bad_bounds_memory.base + 0x1000u,
	                0xe0089400u);
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(bad_bounds_memory.base));
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(0u));
	AtiRage128ProbeWrite(&bad_bounds,
	                     bad_bounds.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(4u));
	CHECK(bad_bounds.pm4_launches == 4u && bad_bounds.pm4_malformed == 4u &&
	      bad_bounds.pm4_malformed_packet == 1u &&
	      bad_bounds.pm4_first_packet_overrun_valid &&
	      bad_bounds.pm4_first_packet_overrun_indsize == 4u &&
	      bad_bounds.pm4_first_packet_overrun_cursor == 0u &&
	      bad_bounds.pm4_first_packet_overrun_header == 0xe0089400u &&
	      bad_bounds.pm4_first_packet_overrun_words == 8202u &&
	      bad_bounds.pm4_first_packet_overrun_remaining == 4u);
	CHECK(AtiRage128ProbeFormatStats(&bad_bounds, ring_stats,
	                                 sizeof(ring_stats)));
	CHECK(strstr(ring_stats,
	             "malformed_reasons={invalid_size:2,wrap:1,packet:1}") != NULL &&
	      strstr(ring_stats,
	             "first_packet_overrun=1/4/0/e0089400/8202/4") != NULL);
	/* Odd INDSIZE is not legal hardware work; a missing valid GART entry is a
	 * translation failure, and neither case may manufacture a packet count. */
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(3u));
	CHECK(pm4.pm4_launches == 2 && pm4.pm4_malformed == 1);
	mock_write_le32(&memory, memory.base + (gpu_offset >> 12) * 4u, 0);
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(2u));
	CHECK(pm4.pm4_launches == 3 && pm4.pm4_gart_failures == 1);
	AtiRage128ProbeReset(&pm4);
	CHECK(pm4.pm4_trace_enabled && pm4.read_guest_le32 == mock_read_le32 &&
	      pm4.pm4_launches == 0);
	/* ATI SDG F.3 PACKET0.ONE_REG_WR repeats one destination. In particular,
	 * two INDOFF payload words must not turn the second address into INDSIZE
	 * and launch an unintended indirect buffer. Exercise the actual PCI lane
	 * conversion and both FIFO doorbells, then follow with an ordinary packet
	 * to prove that the repeat mode ends at its declared payload boundary. */
	static AtiRage128ProbeDevice repeated_fifo = {};
	AtiRage128ProbeInit(&repeated_fifo);
	AtiRage128ProbeBindPM4Observer(&repeated_fifo, true, mock_read_le32,
	                              &memory, mock_gart_base, &memory);
	auto fifo_write = [&](unsigned slot, uint32_t word) {
		AtiRage128ProbeWrite(&repeated_fifo,
		    repeated_fifo.base + (slot & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                     : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(word));
	};
	const uint32_t repeat_indoff[] = {0x000181ceu, 0x800u, gpu_offset};
	for (unsigned i = 0; i < 3u; ++i)
		fifo_write(i, repeat_indoff[i]);
	CHECK(repeated_fifo.pm4_indoff == gpu_offset &&
	      repeated_fifo.pm4_indsize == 0u &&
	      repeated_fifo.pm4_launches == 0u &&
	      repeated_fifo.pm4_fifo_words_left == 0u);
	const uint32_t sequential_launch[] = {0x000101ceu, gpu_offset, 48u};
	for (unsigned i = 0; i < 3u; ++i)
		fifo_write(i + 1u, sequential_launch[i]);
	CHECK(repeated_fifo.pm4_indoff == gpu_offset &&
	      repeated_fifo.pm4_indsize == 48u &&
	      repeated_fifo.pm4_launches == 1u);
	/* Repeating INDSIZE triggers on every authored write, rather than only the
	 * last payload word. Neither a TYPE3 body nor a narrow MMIO access may be
	 * reinterpreted as a repeated register packet. */
	const uint32_t repeat_indsize[] = {0x000181cfu, 2u, 4u};
	for (unsigned i = 0; i < 3u; ++i)
		fifo_write(i, repeat_indsize[i]);
	CHECK(repeated_fifo.pm4_indsize == 4u &&
	      repeated_fifo.pm4_launches == 3u);
	const uint32_t type3_body[] = {0xc00181ceu, 0x000181cfu, 6u};
	for (unsigned i = 0; i < 3u; ++i)
		fifo_write(i, type3_body[i]);
	AtiRage128ProbeWrite(&repeated_fifo,
	    repeated_fifo.base + ATI_RAGE128_PM4_FIFO_LO, 2, 0x81ceu);
	CHECK(repeated_fifo.pm4_indoff == gpu_offset &&
	      repeated_fifo.pm4_indsize == 4u &&
	      repeated_fifo.pm4_launches == 3u &&
	      repeated_fifo.pm4_fifo_words_left == 0u);
	/* Reset discards an incomplete packet, while retaining the bound reader. */
	fifo_write(0u, 0x000181ceu);
	fifo_write(1u, 0x800u);
	AtiRage128ProbeReset(&repeated_fifo);
	for (unsigned i = 0; i < 3u; ++i)
		fifo_write(i, sequential_launch[i]);
	CHECK(repeated_fifo.pm4_indoff == gpu_offset &&
	      repeated_fifo.pm4_indsize == 48u &&
	      repeated_fifo.pm4_launches == 1u &&
	      repeated_fifo.pm4_fifo_words_left == 0u);
	/* The AGP bridge, not Rage's PCI_GART_PAGE, owns translation on a UniNorth
	 * system. The provider path must reach the same guest-authored table. */
	mock_write_le32(&memory, memory.base + (gpu_offset >> 12) * 4u,
	                command_phys | 1u);
	AtiRage128ProbeBindPM4Observer(&pm4, true, mock_read_le32, &memory,
	                              mock_gart_base, &memory);
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&pm4, pm4.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(48u));
	CHECK(pm4.agp_gart_page_valid && pm4.agp_gart_page == memory.base);
	CHECK(pm4.pm4_launches == 1 && pm4.pm4_type3_3d_prim == 1 &&
	      pm4.pm4_type3_hostdata_blt == 1);

	/* Execution is separately gated and recognizes only the measured #681
	 * linear paint state. The independently measured xRGB layout licenses
	 * 24-bit color, while a nonzero alpha lane still remains observation-only. */
	static AtiRage128ProbeDevice clear = {};
	MockGuestMemory clear_memory = {};
	MockFill32 fill = {};
	MockCopy32 copy = {};
	MockHostData hostdata = {};
	clear_memory.base = 0x10000000u;
	AtiRage128ProbeInit(&clear);
	AtiRage128ProbeBindPM4Observer(&clear, true, mock_read_le32, &clear_memory,
	                              NULL, NULL);
	AtiRage128ProbeBindPM42D(&clear, true, mock_fill32, &fill,
	                        mock_copy32, &copy,
	                        mock_hostdata32, &hostdata);
	const uint32_t clear_phys = clear_memory.base + 0x2000u;
	mock_write_le32(&clear_memory,
	                clear_memory.base + (gpu_offset >> 12) * 4u,
	                clear_phys | 1u);
	mock_write_le32(&clear_memory, clear_phys + 0u, 0x000105b8u);
	mock_write_le32(&clear_memory, clear_phys + 4u, 0x00008000u);
	mock_write_le32(&clear_memory, clear_phys + 8u, 0x00000050u);
	mock_write_le32(&clear_memory, clear_phys + 12u, 0xc0039100u);
	mock_write_le32(&clear_memory, clear_phys + 16u, 0x72f036d0u);
	mock_write_le32(&clear_memory, clear_phys + 20u, 0u);
	mock_write_le32(&clear_memory, clear_phys + 24u, 0u);
	mock_write_le32(&clear_memory, clear_phys + 28u, 0x01e00280u);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(clear_memory.base));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(8u));
	CHECK(clear.pm4_2d_paint_accepted == 1 &&
	      clear.pm4_2d_paint_rejected == 0 && fill.calls == 1);
	CHECK(fill.offset == 0x8000u && fill.pitch == 640u &&
	      fill.x == 0 && fill.y == 0 && fill.width == 640u &&
	      fill.height == 480u && fill.color == 0u);
	/* The adjacent documented datatype is a separate 1,280-byte RGB555
	 * surface, not a GUI bit that can be ignored by the 32-bit sink. */
	AtiRage128ProbeDevice clear15 = clear;
	MockR100Paint fill15 = {};
	fill15.accept = true;
	AtiRage128ProbeBindPM4Paint15(&clear15, true, mock_r100_paint15, &fill15);
	const uint32_t clear15_submit[] = {0x000101ceu, gpu_offset, 8u};
	mock_write_le32(&clear_memory, clear_phys + 16u, 0x72f033d0u);
	mock_write_le32(&clear_memory, clear_phys + 20u, 0x12341234u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&clear15,
		    clear15.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                            : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(clear15_submit[i]));
	CHECK(clear15.pm4_2d_paint_accepted == 2u &&
	      clear15.pm4_2d_paint_rejected == 0u && fill15.calls == 1u);
	CHECK(fill15.offset == 0x8000u && fill15.pitch == 1280u &&
	      fill15.x == 0u && fill15.y == 0u && fill15.width == 640u &&
	      fill15.height == 480u && fill15.color == 0x1234u && fill.calls == 1u);
	/* A non-duplicated color is not a measured solid-fill packet. It must stay
	 * observable but must not reach either pixel writer. */
	mock_write_le32(&clear_memory, clear_phys + 20u, 0x12345678u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&clear15,
		    clear15.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                            : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(clear15_submit[i]));
	CHECK(clear15.pm4_2d_paint_accepted == 2u &&
	      clear15.pm4_2d_reject_color == 1u && fill15.calls == 1u &&
	      fill.calls == 1u);
	mock_write_le32(&clear_memory, clear_phys + 16u, 0x72f036d0u);
	mock_write_le32(&clear_memory, clear_phys + 20u, 0u);
	/* Positive-control the accepted ring, then submit the same readable body
	 * under Rage128's measured 0x68 pitch. The latter must remain a no-op while
	 * its GUI, color, rectangle union, and both #863 overlaps stay observable. */
	CHECK(clear.pm4_paint_accept_total == 1u &&
	      clear.pm4_paint_reject_total == 0u &&
	      clear.pm4_paint_accepts[0].decision == 2u &&
	      clear.pm4_paint_accepts[0].reasons == 0u &&
	      clear.pm4_paint_accepts[0].artifact_overlap == 3u);
	CHECK(clear.pm4_paint_accepts[0].packet_seq == 2u &&
	      clear.pm4_paint_accepts[0].indirect_offset == gpu_offset &&
	      clear.pm4_paint_accepts[0].cursor == 3u &&
	      clear.pm4_paint_accepts[0].header == 0xc0039100u &&
	      clear.pm4_paint_accepts[0].first_rect_tl == 0u &&
	      clear.pm4_paint_accepts[0].first_rect_br == 0x01e00280u);
	AtiRage128ProbeDevice paint_pitch68 = clear;
	MockFill32 pitch68_fill = {};
	AtiRage128ProbeBindPM42D(
	    &paint_pitch68, true, mock_fill32, &pitch68_fill,
	    mock_copy32, &copy, mock_hostdata32, &hostdata);
	/* DEFAULT_PITCH is in eight-pixel units: 0x68 gives the measured 832-pixel,
	 * 3328-byte xRGB row. Exercise the complete 800x600 visible bounds, then
	 * restore the shared IB before the established 0x50 tests continue. */
	mock_write_le32(&clear_memory, clear_phys + 8u, 0x00000068u);
	const uint32_t paint_state_submit[] = {0x000101ceu, gpu_offset, 8u};
	mock_write_le32(&clear_memory, clear_phys + 28u, 0x02580320u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&paint_pitch68,
		    paint_pitch68.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_state_submit[i]));
	mock_write_le32(&clear_memory, clear_phys + 8u, 0x00000050u);
	mock_write_le32(&clear_memory, clear_phys + 28u, 0x01e00280u);
	CHECK(paint_pitch68.pm4_paint_accept_total == 2u);
	CHECK(paint_pitch68.pm4_paint_reject_total == 0u);
	CHECK(paint_pitch68.pm4_2d_reject_state == 0u);
	CHECK(paint_pitch68.pm4_paint_accepts[1].default_offset == 0x8000u);
	CHECK(paint_pitch68.pm4_paint_accepts[1].default_pitch == 0x68u);
	CHECK(paint_pitch68.pm4_paint_accepts[1].union_right == 800u);
	CHECK(paint_pitch68.pm4_paint_accepts[1].union_bottom == 600u);
	CHECK(paint_pitch68.pm4_paint_accepts[1].artifact_overlap == 3u);
	CHECK(pitch68_fill.calls == 1u && pitch68_fill.offset == 0x8000u &&
	      pitch68_fill.pitch == 832u && pitch68_fill.width == 800u &&
	      pitch68_fill.height == 600u);

	/* A nearby base with the same readable 0x68 body remains rejected. This
	 * positive-controls the independent reject ring without weakening the exact
	 * scanout-base contract or hiding its decoded artifact overlap. */
	AtiRage128ProbeDevice paint_state_reject = clear;
	mock_write_le32(&clear_memory, clear_phys + 4u, 0x00008010u);
	mock_write_le32(&clear_memory, clear_phys + 8u, 0x00000068u);
	mock_write_le32(&clear_memory, clear_phys + 28u, 0x02580320u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&paint_state_reject,
		    paint_state_reject.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_state_submit[i]));
	mock_write_le32(&clear_memory, clear_phys + 4u, 0x00008000u);
	mock_write_le32(&clear_memory, clear_phys + 8u, 0x00000050u);
	mock_write_le32(&clear_memory, clear_phys + 28u, 0x01e00280u);
	CHECK(paint_state_reject.pm4_paint_accept_total == 1u);
	CHECK(paint_state_reject.pm4_paint_reject_total == 1u);
	CHECK(paint_state_reject.pm4_2d_reject_state == 1u);
	CHECK(paint_state_reject.pm4_paint_rejects[0].default_offset == 0x8010u);
	CHECK(paint_state_reject.pm4_paint_rejects[0].default_pitch == 0x68u);
	CHECK(paint_state_reject.pm4_paint_rejects[0].gui == 0x72f036d0u);
	CHECK(paint_state_reject.pm4_paint_rejects[0].color == 0u);
	CHECK(paint_state_reject.pm4_paint_rejects[0].raw_valid == 7u);
	CHECK(paint_state_reject.pm4_paint_rejects[0].union_left == 0u);
	CHECK(paint_state_reject.pm4_paint_rejects[0].union_top == 0u);
	CHECK(paint_state_reject.pm4_paint_rejects[0].union_right == 800u);
	CHECK(paint_state_reject.pm4_paint_rejects[0].union_bottom == 600u);
	CHECK(paint_state_reject.pm4_paint_rejects[0].artifact_overlap == 3u);
	CHECK(paint_state_reject.pm4_paint_rejects[0].reasons ==
	      ATI_RAGE128_PAINT_REASON_STATE_VALUE);
	CHECK(fill.calls == 1u);
	static char paint_decisions[ATI_RAGE128_PM4_PAINT_DECISION_FORMAT_CAP];
	char paint_decisions_small[1];
	CHECK(!AtiRage128ProbeFormatPM4PaintDecisionTimeline(
	          &paint_state_reject, paint_decisions_small,
	          sizeof(paint_decisions_small)) &&
	      AtiRage128ProbeFormatPM4PaintDecisionTimeline(
	          &paint_state_reject, paint_decisions,
	          sizeof(paint_decisions)) &&
	      strstr(paint_decisions,
	             "accepted_total=1 retained=1 overwritten=0") != NULL &&
	      strstr(paint_decisions,
	             "rejected_total=1 retained=1 overwritten=0") != NULL &&
	      strstr(paint_decisions,
	             "/R/r04/s5/v3/raw7/o00008010/p00000068/"
	             "g72f036d0/c00000000/n1/u0,0-800,600/b3") != NULL);
	const uint32_t ps_mono_submit[] = {0x000101ceu, gpu_offset, 12u};
	AtiRage128ProbeDevice mono_draw = clear;
	AtiRage128ProbeWrite(&mono_draw, mono_draw.base + ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT,
	    4u, pci_bus32(0x01df027fu));
	MockFill32 mono_fill = {};
	AtiRage128ProbeBindMonoInvert32(&mono_draw, mock_mono_invert32, &mono_fill);
	const uint32_t mono_packet[8] = {0xc0069100u, 0xf2550610u, 0x00ffffffu,
	    0xaa55aa55u, 0xaa55aa55u, 0u, 0x00ef0065u, 0x00f1012cu};
	for (unsigned i = 0u; i < 8u; ++i)
		mock_write_le32(&clear_memory, clear_phys + 12u + i * 4u, mono_packet[i]);
	for (unsigned i = 0u; i < 3u; ++i)
		AtiRage128ProbeWrite(&mono_draw, mono_draw.base +
		    (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(ps_mono_submit[i]));
	CHECK(mono_fill.calls == 1u && mono_fill.x == 101u && mono_fill.y == 239u &&
	      mono_fill.width == 199u && mono_fill.height == 2u && mono_fill.pitch == 640u);
	CHECK(mono_draw.pm4_paint_accept_total == clear.pm4_paint_accept_total + 1u &&
	      mono_draw.pm4_paint_accepts[1].rect_count == 1u && fill.calls == 1u);
	// A malformed later rectangle must refuse the whole batch before any sink.
	mock_write_le32(&clear_memory, clear_phys + 12u, 0xc0089100u);
	mock_write_le32(&clear_memory, clear_phys + 44u, 0x00140014u);
	mock_write_le32(&clear_memory, clear_phys + 48u, 0x00100010u);
	mock_write_le32(&clear_memory, clear_phys + 52u, 0x80000000u);
	for (unsigned i = 0u; i < 3u; ++i)
		AtiRage128ProbeWrite(&mono_draw, mono_draw.base +
		    (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(i == 2u ? 14u : ps_mono_submit[i]));
	CHECK(mono_fill.calls == 1u && mono_draw.pm4_paint_rejects[0].reasons ==
	      ATI_RAGE128_PAINT_REASON_RECT);
	// Unsupported alignment and a nearby GUI never reach the writer.
	mock_write_le32(&clear_memory, clear_phys + 12u, 0xc0069100u);
	mock_write_le32(&clear_memory, clear_phys + 32u, 1u);
	mock_write_le32(&clear_memory, clear_phys + 44u, 0x80000000u);
	for (unsigned i = 0u; i < 3u; ++i)
		AtiRage128ProbeWrite(&mono_draw, mono_draw.base +
		    (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(ps_mono_submit[i]));
	CHECK(mono_fill.calls == 1u && mono_draw.pm4_paint_rejects[1].reasons ==
	      ATI_RAGE128_PAINT_REASON_GUI);
	mock_write_le32(&clear_memory, clear_phys + 16u, 0xf2550611u);
	for (unsigned i = 0u; i < 3u; ++i)
		AtiRage128ProbeWrite(&mono_draw, mono_draw.base +
		    (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(ps_mono_submit[i]));
	CHECK(mono_fill.calls == 1u);
	AtiRage128ProbeReset(&mono_draw);
	CHECK(mono_draw.mono_invert32 == mock_mono_invert32 &&
	      mono_draw.mono_invert32_opaque == &mono_fill);
	for (unsigned i = 0u; i < 8u; ++i)
		mock_write_le32(&clear_memory, clear_phys + 12u + i * 4u, mono_packet[i]);
	for (unsigned test = 0u; test < 5u; ++test) {
		AtiRage128ProbeDevice scissor_refusal = clear;
		AtiRage128ProbeBindMonoInvert32(&scissor_refusal, mock_mono_invert32, &mono_fill);
		if (test != 0u)
			AtiRage128ProbeWrite(&scissor_refusal,
			    scissor_refusal.base + ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT,
			    4u, pci_bus32(test == 1u ? 0x3fff3fffu : test == 2u ? 0x00640064u : 0x01df027fu));
		if (test >= 3u)
			AtiRage128ProbeWrite(&scissor_refusal,
			    scissor_refusal.base + ATI_RAGE128_DEFAULT_SC_BOTTOM_RIGHT + (test == 3u ? 1u : 2u),
			    test == 3u ? 1u : 2u, 0u);
		for (unsigned i = 0u; i < 3u; ++i)
			AtiRage128ProbeWrite(&scissor_refusal, scissor_refusal.base +
			    (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
			    4u, pci_bus32(ps_mono_submit[i]));
		CHECK(mono_fill.calls == 1u && scissor_refusal.pm4_paint_reject_total == 1u);
		if (test == 0u || test >= 3u)
			CHECK(!scissor_refusal.pm4_default_sc_valid &&
			    (scissor_refusal.pm4_paint_rejects[0].reasons & ATI_RAGE128_PAINT_REASON_STATE_MISSING));
	}
	// Restore the established solid fixture before its existing controls.
	mock_write_le32(&clear_memory, clear_phys + 12u, 0xc0039100u);
	mock_write_le32(&clear_memory, clear_phys + 16u, 0x72f036d0u);
	mock_write_le32(&clear_memory, clear_phys + 20u, 0u);
	mock_write_le32(&clear_memory, clear_phys + 24u, 0u);
	mock_write_le32(&clear_memory, clear_phys + 28u, 0x01e00280u);
	/* The SDK packet appends rectangle pairs, so one validated command may
	 * perform a bounded batch without broadening its GUI or color semantics. */
	mock_write_le32(&clear_memory, clear_phys + 12u, 0xc0059100u);
	mock_write_le32(&clear_memory, clear_phys + 32u, 0x0014000au);
	mock_write_le32(&clear_memory, clear_phys + 36u, 0x0028001eu);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(10u));
	CHECK(clear.pm4_2d_paint_accepted == 2 && fill.calls == 3);
	CHECK(fill.x == 10u && fill.y == 20u &&
	      fill.width == 20u && fill.height == 20u);
	mock_write_le32(&clear_memory, clear_phys + 20u, 0x00112233u);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(10u));
	CHECK(clear.pm4_2d_paint_accepted == 3 &&
	      fill.calls == 5 && fill.color == 0x00112233u);
	mock_write_le32(&clear_memory, clear_phys + 20u, 0xffffffffu);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(10u));
	CHECK(clear.pm4_2d_paint_accepted == 3 &&
	      clear.pm4_2d_paint_rejected == 1 &&
	      clear.pm4_2d_reject_color == 1 && fill.calls == 5);
	/* The live BITBLT_MULTI is one exact linear full-screen SRCCOPY from the
	 * game's offscreen surface to scanout. A nearby dimension remains a no-op. */
	mock_write_le32(&clear_memory, clear_phys + 12u, 0xc0089b00u);
	mock_write_le32(&clear_memory, clear_phys + 16u, 0x52cc36ffu);
	mock_write_le32(&clear_memory, clear_phys + 20u, 0x0a036200u);
	mock_write_le32(&clear_memory, clear_phys + 24u, 0x0a000400u);
	mock_write_le32(&clear_memory, clear_phys + 28u, 0x01e00280u);
	mock_write_le32(&clear_memory, clear_phys + 32u, 0u);
	mock_write_le32(&clear_memory, clear_phys + 36u, 0x01df027fu);
	mock_write_le32(&clear_memory, clear_phys + 40u, 0u);
	mock_write_le32(&clear_memory, clear_phys + 44u, 0u);
	mock_write_le32(&clear_memory, clear_phys + 48u, 0x028001e0u);
	mock_write_le32(&clear_memory, clear_phys + 52u, 0x80000000u);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(14u));
	CHECK(clear.pm4_2d_copy_accepted == 1 &&
	      clear.pm4_2d_copy_rejected == 0 && copy.calls == 1);
	CHECK(copy.src_offset == 0x6c4000u && copy.src_pitch == 640u &&
	      copy.dst_offset == 0x8000u && copy.dst_pitch == 640u &&
	      copy.pixel_bytes == 4u &&
	      copy.src_x == 0 && copy.src_y == 0 &&
	      copy.dst_x == 0 && copy.dst_y == 0 &&
	      copy.width == 640u && copy.height == 480u);
	/* Ps authors the same documented 640x480 present operation from a
	 * different offscreen offset. Pin field decoding so support cannot regress
	 * into a board-specific magic source address. */
	mock_write_le32(&clear_memory, clear_phys + 16u, 0x52cc33ffu);
	mock_write_le32(&clear_memory, clear_phys + 20u, 0x0a016200u);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(14u));
	CHECK(clear.pm4_2d_copy_accepted == 2 &&
	      clear.pm4_2d_copy_rejected == 0 && copy.calls == 2 &&
	      copy.src_offset == 0x2c4000u && copy.pixel_bytes == 2u);
	mock_write_le32(&clear_memory, clear_phys + 48u, 0x027f01e0u);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(14u));
	CHECK(clear.pm4_2d_copy_accepted == 2 &&
	      clear.pm4_2d_copy_rejected == 1 && copy.calls == 2);
	/* The former one-word placeholder is not an SDK F.11 HOSTDATA packet. It
	 * must remain a layout reject rather than creating a synthetic texture. */
	const uint64_t hostdata_accepted_before = clear.pm4_2d_hostdata_accepted;
	const uint64_t hostdata_rejected_before = clear.pm4_2d_hostdata_rejected;
	const uint64_t hostdata_reject_sink_before = clear.pm4_2d_hostdata_reject_sink;
	const uint64_t hostdata_type3_before = clear.pm4_type3_hostdata_blt;
	const unsigned hostdata_calls_before = hostdata.calls;
	mock_write_le32(&clear_memory, clear_phys + 0u, 0xc0009400u);
	mock_write_le32(&clear_memory, clear_phys + 4u, 0x7f00cafeu);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(2u));
	CHECK(clear.pm4_2d_hostdata_accepted == hostdata_accepted_before &&
	      clear.pm4_2d_hostdata_rejected == hostdata_rejected_before + 1u &&
	      hostdata.calls == hostdata_calls_before &&
	      clear.pm4_type3_hostdata_blt == hostdata_type3_before + 1 &&
	      clear.pm4_malformed == 0 &&
	      clear.pm4_2d_hostdata_reject_sink == hostdata_reject_sink_before &&
	      clear.pm4_2d_hostdata_reject_reason[
	          ATI_RAGE128_HOSTDATA_REJECT_LAYOUT] == 1u);
	/* Callback presence cannot change a packet-layout verdict. */
	AtiRage128ProbeBindPM42D(&clear, true, mock_fill32, &fill,
	                        mock_copy32, &copy, NULL, NULL);
	mock_write_le32(&clear_memory, clear_phys + 0u, 0xc0009400u);
	mock_write_le32(&clear_memory, clear_phys + 4u, 0x12345678u);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(2u));
	CHECK(clear.pm4_2d_hostdata_accepted == hostdata_accepted_before &&
	      clear.pm4_2d_hostdata_rejected == hostdata_rejected_before + 2u &&
	      clear.pm4_2d_hostdata_reject_sink == hostdata_reject_sink_before &&
	      clear.pm4_2d_hostdata_reject_reason[
	          ATI_RAGE128_HOSTDATA_REJECT_LAYOUT] == 2u);
	AtiRage128ProbeBindPM42D(&clear, true, mock_fill32, &fill,
	                        mock_copy32, &copy,
	                        mock_hostdata32_reject, &hostdata);
	mock_write_le32(&clear_memory, clear_phys + 0u, 0xc0009400u);
	mock_write_le32(&clear_memory, clear_phys + 4u, 0x00000000u);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(0x000101ceu));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_HI,
	                     4, pci_bus32(gpu_offset));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
	                     4, pci_bus32(2u));
	CHECK(clear.pm4_2d_hostdata_accepted == hostdata_accepted_before &&
	      clear.pm4_2d_hostdata_rejected == hostdata_rejected_before + 3u &&
	      clear.pm4_2d_hostdata_reject_sink == hostdata_reject_sink_before &&
	      hostdata.calls == hostdata_calls_before &&
	      clear.pm4_2d_hostdata_reject_reason[
	          ATI_RAGE128_HOSTDATA_REJECT_LAYOUT] == 3u);

	/* F.7 makes SETTINGS conditional. These Finder forms consume the already
	 * authored destination defaults, so F.11 geometry starts one word earlier
	 * than texture uploads. Decode and hash them, but prove observation cannot
	 * invoke the upload sink or change their deliberate layout rejection. */
	AtiRage128ProbeBindPM42D(&clear, true, mock_fill32, &fill,
	                        mock_copy32, &copy, mock_hostdata32, &hostdata);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_DEFAULT_OFFSET,
	                     4, pci_bus32(0x00008000u));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_DEFAULT_PITCH,
	                     4, pci_bus32(0x00000050u));
	auto submit_default_hostdata = [&](uint32_t gui, uint16_t x, uint16_t y,
	                                   uint16_t width, uint16_t height,
	                                   uint32_t raster_words,
	                                   uint32_t submitted_words) {
		const uint32_t packet_words = 9u + raster_words;
		mock_write_le32(&clear_memory, clear_phys,
		                0xc0009400u | ((packet_words - 2u) << 16u));
		const uint32_t prefix[] = {
		    gui, 0x00000000u, 0x01df027fu, 0x015d0190u, 0x80000000u,
		    ((uint32_t)y << 16u) | x, ((uint32_t)height << 16u) | width,
		    raster_words
		};
		for (unsigned i = 0u; i < 8u; ++i)
			mock_write_le32(&clear_memory, clear_phys + (i + 1u) * 4u,
			                prefix[i]);
		for (uint32_t i = 0u; i < raster_words; ++i)
			mock_write_le32(&clear_memory, clear_phys + (i + 9u) * 4u,
			                0x01010101u + i);
		if (submitted_words != packet_words)
			mock_write_le32(&clear_memory, clear_phys + packet_words * 4u,
			                0x80000000u);
		AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_HI,
		                     4, pci_bus32(gpu_offset));
		AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(submitted_words));
	};
	const unsigned observed_hostdata_calls = hostdata.calls;
	submit_default_hostdata(0x73cc33f8u, 8u, 8u, 8u, 8u, 32u, 42u);
	submit_default_hostdata(0x73cc36f8u, 16u, 13u, 4u, 4u, 16u, 26u);
	submit_default_hostdata(0x73cc36f8u, 0u, 0u, 2u, 2u, 3u, 12u);
	const AtiRage128PM4HostdataLayoutSample *default15 = NULL;
	const AtiRage128PM4HostdataLayoutSample *default32 = NULL;
	const AtiRage128PM4HostdataLayoutSample *bad_count = NULL;
	for (unsigned i = 0u; i < clear.pm4_hostdata94_general_sample_count; ++i) {
		const AtiRage128PM4HostdataLayoutSample *sample =
		    &clear.pm4_hostdata94_layout_samples[i];
		if (sample->packet_words == 41u) default15 = sample;
		if (sample->packet_words == 25u) default32 = sample;
		if (sample->packet_words == 12u) bad_count = sample;
	}
	CHECK(default15 != NULL && default15->conditional_layout == 1u &&
	      default15->raster_start == 8u && default15->setup_valid &&
	      default15->predicted_valid && default15->descriptor == 0u &&
	      default15->xy == 0x00080008u && default15->wh == 0x00080008u &&
	      default15->raster_word_count == 32u &&
	      default15->expected_raster_word_count == 32u &&
	      default15->payload_words_read == 32u &&
	      default15->predicted_base == 0x00008000u &&
	      default15->predicted_pitch == 640u);
	CHECK(default32 != NULL && default32->conditional_layout == 1u &&
	      default32->raster_start == 8u && default32->predicted_valid &&
	      default32->raster_word_count == 16u &&
	      default32->expected_raster_word_count == 16u &&
	      default32->payload_words_read == 16u);
	CHECK(bad_count != NULL && bad_count->conditional_layout == 1u &&
	      bad_count->setup_valid && !bad_count->predicted_valid &&
	      bad_count->raster_word_count == 3u &&
	      bad_count->expected_raster_word_count == 4u &&
	      hostdata.calls == observed_hostdata_calls &&
	      clear.pm4_2d_hostdata_accepted == hostdata_accepted_before &&
	      clear.pm4_hostdata_default_observed == 3u &&
	      clear.pm4_hostdata_default_invalid == 1u);
	MockDefaultHostdata default_sink = {};
	default_sink.accept = true;
	/* Execution additionally requires the authenticated packet-authored swap
	 * state. The observation fixture above intentionally used reset state, so
	 * establish the live Ps contract explicitly rather than weakening the gate. */
	clear.pm4_dp_datatype_valid = true;
	clear.pm4_dp_datatype = ATI_RAGE128_HOST_BIG_ENDIAN_EN;
	clear.pm4_dp_datatype_provenance = ATI_RAGE128_DP_DATATYPE_TYPE0;
	AtiRage128ProbeBindDefaultHostdata(
	    &clear, true, mock_default_hostdata, &default_sink);
	submit_default_hostdata(0x73cc33f8u, 8u, 8u, 8u, 8u, 32u, 42u);
	submit_default_hostdata(0x73cc36f8u, 16u, 13u, 4u, 4u, 16u, 26u);
	submit_default_hostdata(0x73cc36f8u, 0u, 0u, 2u, 2u, 3u, 12u);
	CHECK(default_sink.calls == 2u && default_sink.offset == 0x8000u &&
	      default_sink.pitch == 640u && default_sink.width == 4u &&
	      default_sink.height == 4u && default_sink.words == 16u &&
	      default_sink.bytes_per_pixel == 4u && default_sink.host_swap == 2u &&
	      clear.pm4_default_hostdata_considered == 3u &&
	      clear.pm4_default_hostdata_accepted == 2u &&
	      clear.pm4_default_hostdata_rejected == 1u &&
	      clear.pm4_default_hostdata_sink_rejected == 0u &&
	      clear.pm4_default_hostdata_readback_packets == 2u &&
	      clear.pm4_default_hostdata_readback_mismatch == 0u &&
	      clear.pm4_default_hostdata_expected_hash == 0x1234u &&
	      clear.pm4_default_hostdata_after_hash == 0x1234u);
	AtiRage128ProbeBindDefaultHostdata(&clear, false, NULL, NULL);
	/* Restore this long-lived fixture's original callback contract; the later
	 * reset test intentionally proves bindings survive a generation reset. */
	AtiRage128ProbeBindPM42D(&clear, true, mock_fill32, &fill,
	                        mock_copy32, &copy,
	                        mock_hostdata32_reject, &hostdata);

	/* Exact Ps fixture from run 20260810-095949.5256. Pin the SDK grammar here
	 * so later decoder work cannot quietly shift the raster start or pixel count. */
	const uint32_t ps_hostdata_prefix[] = {
	    0xe0089400u, 0x53cc33fau, 0x82015520u, 0x00000000u,
	    0x08000800u, 0x00000000u, 0x00000000u, 0x00000000u,
	    0x00800080u, 0x00002000u, 0x3a801280u, 0x37803a80u
	};
	CHECK((((ps_hostdata_prefix[0] >> 16u) & 0x3fffu) + 2u) == 8202u &&
	      ps_hostdata_prefix[1] == 0x53cc33fau &&
	      ((ps_hostdata_prefix[1] >> 24u) & 7u) == 3u &&
	      ((ps_hostdata_prefix[1] >> 16u) & 0xffu) == 0xccu &&
	      ((ps_hostdata_prefix[1] >> 8u) & 0x0fu) == 3u &&
	      ((ps_hostdata_prefix[1] >> 12u) & 3u) == 3u &&
	      (ps_hostdata_prefix[2] & 0x80000000u) != 0u &&
	      (((ps_hostdata_prefix[2] >> 21u) & 0x3ffu) * 8u) == 128u &&
	      ps_hostdata_prefix[8] == 0x00800080u &&
	      ps_hostdata_prefix[9] == 8192u);
	/* RRG's documented address examples: adjacent 32-pixel 16-bpp tiles are
	 * 1 KiB apart, and the next 16-line band advances one full band pitch. */
	CHECK(AtiRage128TiledByteOffset(256u, 0u, 0u) == 0u &&
	      AtiRage128TiledByteOffset(256u, 62u, 15u) == 1022u &&
	      AtiRage128TiledByteOffset(256u, 64u, 0u) == 1024u &&
	      AtiRage128TiledByteOffset(256u, 0u, 16u) == 4096u &&
	      AtiRage128TiledByteOffset(256u, 64u, 16u) == 5120u);
	CHECK(AtiRage128IsTriangleListControl(
	          ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING) &&
	      !AtiRage128IsTriangleListControl(0x00030035u));
	const float valid_components[4] = {0.0f, 0.25f, 0.5f, 1.0f};
	float nan_value = 0.0f, inf_value = 0.0f;
	const uint32_t nan_bits = 0x7fc00000u, inf_bits = 0x7f800000u;
	memcpy(&nan_value, &nan_bits, sizeof(nan_value));
	memcpy(&inf_value, &inf_bits, sizeof(inf_value));
	CHECK(AtiRage128ValidateVertex3D(1.0f, 2.0f, 0.5f, 1.0f,
	          0.25f, 0.75f, valid_components, 4u) &&
	      !AtiRage128ValidateVertex3D(nan_value, 2.0f, 0.5f, 1.0f,
	          0.25f, 0.75f, valid_components, 4u) &&
	      !AtiRage128ValidateVertex3D(1.0f, inf_value, 0.5f, 1.0f,
	          0.25f, 0.75f, valid_components, 4u) &&
	      !AtiRage128ValidateVertex3D(1.0f, 2.0f, 0.5f, 0.0f,
	          0.25f, 0.75f, valid_components, 4u));
	CHECK(AtiRage128Vertex3DRejectMask(1.0f, inf_value, 0.5f, 1.0f,
	          0.25f, 0.75f, valid_components, 4u) ==
	          ATI_RAGE128_VERTEX_REJECT_Y &&
	      AtiRage128Vertex3DRejectMask(1.0f, 2.0f, 0.5f, inf_value,
	          0.25f, 0.75f, valid_components, 4u) ==
	          ATI_RAGE128_VERTEX_REJECT_RHW &&
	      AtiRage128Vertex3DRejectMask(1.0f, 2.0f, 0.5f, 0.0f,
	          0.25f, 0.75f, valid_components, 4u) ==
	          ATI_RAGE128_VERTEX_REJECT_RHW_NONPOSITIVE);
	int32_t clip_left = -1, clip_right = -1, clip_top = -1, clip_bottom = -1;
	CHECK(AtiRage128ClipTriangleBounds(-1.5f, 641.0f, -2.0f, 481.0f,
	          640u, 480u, &clip_left, &clip_right, &clip_top, &clip_bottom) &&
	      clip_left == 0 && clip_right == 639 && clip_top == 0 &&
	      clip_bottom == 479 &&
	      !AtiRage128ClipTriangleBounds(nan_value, 4.0f, 0.0f, 4.0f,
	          640u, 480u, &clip_left, &clip_right, &clip_top, &clip_bottom) &&
	      !AtiRage128ClipTriangleBounds(1.0e30f, 1.0e31f, 0.0f, 4.0f,
	          640u, 480u, &clip_left, &clip_right, &clip_top, &clip_bottom));
	uint8_t upload_vram[128] = {};
	uint32_t upload_words[4] = {0x11223344u, 0x55667788u,
	                            0x99aabbccu, 0xddeeff00u};
	CHECK(AtiRage128UploadHostdata16(upload_vram, sizeof(upload_vram),
	          0x00200000u, 4u, 2u, upload_words, 4u, false) &&
	      upload_vram[0] == 0x44u && upload_vram[1] == 0x33u &&
	      upload_vram[16] == 0xccu && upload_vram[17] == 0xbbu);
	memset(upload_vram, 0, sizeof(upload_vram));
	CHECK(AtiRage128UploadHostdata16(upload_vram, sizeof(upload_vram),
	          0x80200000u, 4u, 2u, upload_words, 4u, true) &&
	      upload_vram[0] == 0x33u && upload_vram[1] == 0x44u &&
	      upload_vram[64] == 0xbbu && upload_vram[65] == 0xccu);
	memset(upload_vram, 0x5au, sizeof(upload_vram));
	/* A tiled base at the last 32-byte unit cannot contain the second row.
	 * Rejection must leave even the otherwise-valid first texel untouched. */
	CHECK(!AtiRage128UploadHostdata16(upload_vram, sizeof(upload_vram),
	          0x80200003u, 4u, 2u, upload_words, 4u, false) &&
	      upload_vram[96] == 0x5au && upload_vram[97] == 0x5au);
	CHECK(AtiRage128Hostdata16(0x1234u, false) == 0x1234u &&
	      AtiRage128Hostdata16(0x1234u, true) == 0x3412u);
	uint32_t wrapped_texel = UINT32_MAX;
	CHECK(AtiRage128NormalizedWrapTexel(0.0f, 256u, 0u, false,
	          &wrapped_texel) && wrapped_texel == 0u &&
	      AtiRage128NormalizedWrapTexel(0.5f, 256u, 0u, false,
	          &wrapped_texel) && wrapped_texel == 128u &&
	      AtiRage128NormalizedWrapTexel(0.999f, 256u, 0u, false,
	          &wrapped_texel) && wrapped_texel == 255u &&
	      AtiRage128NormalizedWrapTexel(1.0f, 256u, 0u, false,
	          &wrapped_texel) && wrapped_texel == 0u &&
	      AtiRage128NormalizedWrapTexel(-0.01f, 256u, 0u, false,
	          &wrapped_texel) && wrapped_texel == 253u);
	CHECK(!AtiRage128NormalizedWrapTexel(0.5f, 256u, 1u, false,
	           &wrapped_texel) &&
	      !AtiRage128NormalizedWrapTexel(0.5f, 256u, 0u, true,
	           &wrapped_texel) &&
	      !AtiRage128NormalizedWrapTexel(0.5f, 255u, 0u, false,
	           &wrapped_texel));
	/* Exact live-like Ps values from run 20260810-104955.33493: S and RHW
	 * arrive pre-weighted. One divide reconstructs S near 0.984 and reaches
	 * texel 31 of a 32-wide texture; the old second multiply collapsed to 0. */
	float resolved_texcoord = 0.0f;
	CHECK(AtiRage128ResolveTextureCoordinate(0.00119330885354f,
	          0.00121239584405f, false, &resolved_texcoord) &&
	      resolved_texcoord > 0.984f && resolved_texcoord < 0.985f &&
	      AtiRage128NormalizedWrapTexel(resolved_texcoord, 32u, 0u,
	          false, &wrapped_texel) && wrapped_texel == 31u);
	CHECK(AtiRage128ResolveTextureCoordinate(0.25f, 0.001f, true,
	          &resolved_texcoord) && resolved_texcoord == 0.25f &&
	      !AtiRage128ResolveTextureCoordinate(0.25f, 0.0f, false,
	          &resolved_texcoord));
	/* Mesa's Rage 128 uploader writes mip offsets in reverse: register
	 * (largest-min) owns LOD zero. These two draw-local size words prove the
	 * renderer cannot cache or hardcode the commonly observed register six. */
	AtiRage128MipSelection mip = {};
	uint32_t mip_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS] = {};
	for (unsigned i = 0u; i < ATI_RAGE128_TEXTURE_PAIR_MIPS; ++i)
		mip_offsets[i] = ((i & 3u) << 30u) | (0x1000u + i * 0x100u);
	CHECK(AtiRage128SelectMips(0x00003566u, 0.0f, 0x07ffu, &mip) &&
	      mip.base_index == 3u && mip.nearest_index == 3u &&
	      mip.first_index == 3u && mip.second_index == 3u &&
	      mip.first_width == 64u && mip.first_height == 32u &&
	      mip.first_pitch == 64u && mip.blend == 0.0f &&
	      (mip_offsets[mip.nearest_index] >> 30u) == 3u);
	CHECK(AtiRage128SelectMips(0x00003566u, 1.6f, 0x07ffu, &mip) &&
	      mip.base_index == 3u && mip.nearest_index == 1u &&
	      mip.first_index == 2u && mip.second_index == 1u &&
	      mip.first_width == 32u && mip.second_width == 16u &&
	      mip.first_pitch == 32u && mip.second_pitch == 16u &&
	      mip.blend > 0.59f && mip.blend < 0.61f &&
	      mip_offsets[mip.first_index] != mip_offsets[3u]);
	CHECK(AtiRage128SelectMips(0x00005566u, 0.0f, 0x07ffu, &mip) &&
	      mip.base_index == 1u && mip.nearest_index == 1u &&
	      (mip_offsets[mip.nearest_index] >> 30u) == 1u);
	CHECK(!AtiRage128SelectMips(0x00003566u, 1.6f, 1u << 2u, &mip) &&
	      !AtiRage128SelectMips(0x00007566u, 0.0f, 0x07ffu, &mip));
	/* Exact filter 0/0 selects the reverse-ordered largest physical slot and
	 * never consults lambda. This live word therefore stays on TEX7 even while
	 * the 5/5 selector moves down the chain for the same high footprint. */
	AtiRage128LargestMipSelection largest_mip = {};
	CHECK(AtiRage128SelectLargestMip(0x03330777u, 1u << 7u,
	          &largest_mip) &&
	      largest_mip.index == 7u && largest_mip.width == 128u &&
	      largest_mip.height == 128u && largest_mip.pitch == 128u &&
	      AtiRage128SelectMips(0x03330777u, 6.5f, 0x00ffu, &mip) &&
	      mip.first_index != largest_mip.index);
	/* Only the selected largest offset is required; a populated smaller map
	 * cannot substitute for it, nor can an absent smaller map reject it. */
	CHECK(!AtiRage128SelectLargestMip(0x03330777u, 1u << 6u,
	           &largest_mip) &&
	      AtiRage128SelectLargestMip(0x03330777u, 1u << 7u,
	          &largest_mip));
	/* Live Apple Ps state: primary 0x0551 is a 2x32 texture whose largest
	 * dimension is 32. SIZE is not width, and the texture walker is not subject
	 * to the host-data blitter's eight-texel minimum pitch. */
	CHECK(AtiRage128SelectLargestMip(0x03330551u, 1u << 5u,
	          &largest_mip) &&
	      largest_mip.index == 5u && largest_mip.width == 2u &&
	      largest_mip.height == 32u && largest_mip.pitch == 2u &&
	      AtiRage128SelectMips(0x03330551u, 0.0f, 1u << 5u, &mip) &&
	      mip.base_index == 5u && mip.first_index == 5u &&
	      mip.first_width == 2u && mip.first_height == 32u &&
	      mip.first_pitch == 2u);
	/* Pin the sampler-side consequence, not just the field names: the last
	 * texel of the live tall/narrow map advances 31 two-texel rows, not 31
	 * 32-texel rows inherited from the old SIZE-as-width decode. */
	uint64_t tall_texture_address = 0u;
	CHECK(AtiRage128TextureByteAddress(0x00200000u, 2u, 2u, 1u, 31u,
	          &tall_texture_address) && tall_texture_address == 0x0020007eu &&
	      !AtiRage128TextureByteAddress(0x00200000u, 2u, 2u, 2u, 31u,
	          &tall_texture_address));
	CHECK(AtiRage128NormalizedWrapTexel(0.49f, 4u, 0u, false,
	          &wrapped_texel) && wrapped_texel == 1u &&
	      AtiRage128NormalizedWrapTexel(0.51f, 4u, 0u, false,
	          &wrapped_texel) && wrapped_texel == 2u);
	/* Bilinear and trilinear use the same per-channel interpolation primitive;
	 * asymmetric channels catch scalar/packed-word interpolation mistakes. */
	const uint32_t bilinear_top = AtiRage128LerpRGBA(
	    0xff000000u, 0xffff0000u, 0.5f);
	const uint32_t bilinear_bottom = AtiRage128LerpRGBA(
	    0xff00ff00u, 0xffffffffu, 0.5f);
	const uint32_t bilinear = AtiRage128LerpRGBA(
	    bilinear_top, bilinear_bottom, 0.5f);
	const uint32_t trilinear = AtiRage128LerpRGBA(
	    bilinear, 0xff204060u, 0.5f);
	CHECK(bilinear == 0xff808040u && trilinear == 0xff506050u);
	CHECK(AtiRage128LerpRGBA(0xff204060u, 0xff6080a0u, 0.5f) ==
	          0xff406080u &&
	      AtiRage128ModulateRGBA(0x804080ffu, 0x4080ff80u) ==
	          0x20208080u);
	/* Named sentinels pin every LOAD_3D_CONTEXT slot. The live Ps fixture then
	 * proves base state and the three independent Z registers are all required. */
	CHECK(ATI_RAGE128_CTX_DST_PITCH_OFFSET == 0 &&
	      ATI_RAGE128_CTX_GUI_MASTER_CNTL == 1 &&
	      ATI_RAGE128_CTX_SC_TOP_LEFT == 2 &&
	      ATI_RAGE128_CTX_SC_BOTTOM_RIGHT == 3 &&
	      ATI_RAGE128_CTX_Z_OFFSET == 4 && ATI_RAGE128_CTX_Z_PITCH == 5 &&
	      ATI_RAGE128_CTX_Z_STEN_CNTL == 6 && ATI_RAGE128_CTX_TEX_CNTL == 7 &&
	      ATI_RAGE128_CTX_MISC_3D_STATE == 8 &&
	      ATI_RAGE128_CTX_CLR_CMP_CLR == 9 &&
	      ATI_RAGE128_CTX_CLR_CMP_MSK == 10 &&
	      ATI_RAGE128_CTX_FOG_COLOR == 11);
	const uint32_t live_context[ATI_RAGE128_3D_CONTEXT_DWORDS] = {
	    0x0a01ad00u, 0x28cc33dbu, 0x00000000u, 0x01df027fu,
	    0x002c0000u, 0x00010050u, 0x00000020u, 0x00202313u,
	    0x00540200u, 0x00000000u, 0x00000000u, 0x00ffffffu
	};
	CHECK(AtiRage128ContextReady(live_context, 0x0fffu));
	for (unsigned slot = 0u; slot < ATI_RAGE128_3D_CONTEXT_DWORDS; ++slot) {
		const uint16_t bit = (uint16_t)(1u << slot);
		if ((ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK |
		     ATI_RAGE128_CONTEXT_Z_REQUIRED_MASK) & bit)
			CHECK(!AtiRage128ContextReady(live_context,
			    (uint16_t)(0x0fffu & ~bit)));
	}
	CHECK(AtiRage128DepthCompare(1u, 4u, 5u) &&
	      AtiRage128DepthCompare(2u, 5u, 5u) &&
	      AtiRage128DepthCompare(3u, 5u, 5u) &&
	      AtiRage128DepthCompare(4u, 5u, 5u) &&
	      AtiRage128DepthCompare(5u, 6u, 5u) &&
	      AtiRage128DepthCompare(6u, 4u, 5u) &&
	      AtiRage128DepthCompare(7u, 0u, 0u) &&
	      !AtiRage128DepthCompare(0u, 0u, 1u));
	int32_t sc_left_out = -1, sc_right_out = -1;
	int32_t sc_top_out = -1, sc_bottom_out = -1;
	CHECK(AtiRage128ClipTriangleScissor(-10.0f, 700.0f, -5.0f, 500.0f,
	          640u, 480u, 0x0014000au, 0x00c8012cu,
	          &sc_left_out, &sc_right_out, &sc_top_out, &sc_bottom_out) &&
	      sc_left_out == 10 && sc_right_out == 300 &&
	      sc_top_out == 20 && sc_bottom_out == 200 &&
	      !AtiRage128ClipTriangleScissor(0.0f, 10.0f, 0.0f, 10.0f,
	          640u, 480u, 0x00140064u, 0x001e0032u,
	          &sc_left_out, &sc_right_out, &sc_top_out, &sc_bottom_out));
	CHECK(AtiRage128BlendStateSupported(0x00202313u, 0x00540200u) &&
	      AtiRage128BlendStateSupported(0x00200313u, 0x00280200u) &&
	      AtiRage128BlendStateSupported(0x00200311u, 0x00310200u) &&
	      AtiRage128BlendStateSupported(0x00202313u, 0x00110200u) &&
	      AtiRage128BlendStateSupported(0x00200313u, 0x00010200u) &&
	      AtiRage128BlendStateSupported(0x00200313u, 0x00140200u) &&
	      AtiRage128BlendStateSupported(0x00200313u, 0x00200200u) &&
	      AtiRage128BlendStateSupported(0x00200313u, 0x00300200u) &&
	      AtiRage128BlendStateSupported(0x00200313u, 0x00670200u) &&
	      AtiRage128BlendStateSupported(0x00200313u, 0x005a0200u) &&
	      AtiRage128BlendStateSupported(0x00202113u, 0x00110200u) &&
	      AtiRage128BlendStateSupported(0x00202513u, 0x00540200u) &&
	      !AtiRage128BlendStateSupported(0x00200313u, 0x00ff0200u) &&
	      !AtiRage128BlendStateSupported(0x00200313u, 0x00541200u));
	uint32_t blended = 0u;
	CHECK(AtiRage128BlendRGBA(0x00200313u, 0x00280200u,
	          0x204080ffu, 0x80402040u, &blended) &&
	      blended == 0x20202080u &&
	      AtiRage128BlendRGBA(0x00200311u, 0x00310200u,
	          0x204080ffu, 0x80402040u, &blended) &&
	      blended == 0x8f6f8fffu &&
	      AtiRage128BlendRGBA(0x00200313u, 0x00540200u,
	          0x804080ffu, 0x4080ff80u, &blended) &&
	      blended == 0x605fbfbfu &&
	      AtiRage128BlendRGBA(0x00200313u, 0x00110200u,
	          0x80402010u, 0x40201080u, &blended) &&
	      blended == 0xc0603090u &&
	      AtiRage128BlendRGBA(0x00200313u, 0x00010200u,
	          0x80402010u, 0x40201080u, &blended) &&
	      blended == 0x80402010u &&
	      AtiRage128BlendRGBA(0x00200113u, 0x00110200u,
	          0x11223344u, 0xaabbccddu, &blended) &&
	      blended == 0x11223344u &&
	      !AtiRage128BlendRGBA(0x00200313u, 0x00ff0200u,
	          0u, 0u, &blended));
	uint32_t combined = 0u;
	CHECK(AtiRage128CombineTexture(0x0418d040u, 0x80402010u,
	          0x4080ff80u, &combined) && combined == 0x20402010u &&
	      AtiRage128CombineTexture(0x0418d043u, 0x80402010u,
	          0x4080ff80u, &combined) && combined == 0x20202008u &&
	      !AtiRage128CombineTexture(0x0418d041u, 0u, 0u, &combined));
	uint64_t texture_address = 0u;
	CHECK(AtiRage128TextureByteAddress(0x02000020u, 64u, 2u, 3u, 2u,
	          &texture_address) && texture_address == 0x02000126u &&
	      !AtiRage128TextureByteAddress(0x42000020u, 64u, 2u, 3u, 2u,
	          &texture_address) &&
	      AtiRage128TextureByteAddress(0x82000020u, 64u, 2u, 3u, 2u,
	          &texture_address) && texture_address == 0x020000a6u);
	CHECK(AtiRage128TextureByteAddress(0x03fffffeu, 128u, 2u, 127u, 127u,
	          &texture_address) &&
	      texture_address + 2u > PCI_ATI_DISPLAY_APER_SIZE);
	/* The live chain for 0x03330777 ends at register 7. A stale mode-1
	 * sentinel in register 9 is not a selected texture and must not reject a
	 * valid mode-3 base map; selecting mode 1 directly remains fail-closed. */
	uint32_t live_mip_offsets[ATI_RAGE128_TEXTURE_PAIR_MIPS] = {};
	live_mip_offsets[7] = 0xc0200000u;
	live_mip_offsets[9] = 0x7fff0000u;
	CHECK(AtiRage128SelectMips(0x03330777u, 0.0f, 0x07ffu, &mip) &&
	      mip.base_index == 7u && mip.first_index == 7u &&
	      AtiRage128TextureByteAddress(live_mip_offsets[mip.first_index],
	          mip.first_pitch, 2u, 32u, 0u, &texture_address) &&
	      texture_address == 0x00200400u &&
	      !AtiRage128TextureByteAddress(live_mip_offsets[9], 128u, 2u,
	          0u, 0u, &texture_address));
	/* Positive writer/reader control across both tile axes. Coordinate-coded
	 * texels prove the shared transform returns the authored source, rather
	 * than merely landing inside the allocation. */
	static uint8_t tiled_vram[8192] = {};
	static uint32_t tiled_words[2048] = {};
	for (uint32_t y = 0u; y < 32u; ++y)
		for (uint32_t x = 0u; x < 128u; x += 2u)
			tiled_words[(y * 128u + x) / 2u] =
			    ((y << 8u) | (x + 1u)) << 16u | (y << 8u) | x;
	CHECK(AtiRage128UploadHostdata16(tiled_vram, sizeof(tiled_vram),
	          0x82000000u, 128u, 32u, tiled_words, 2048u, false));
	const uint32_t tiled_points[][2] = {{0u, 0u}, {31u, 15u},
	                                      {32u, 0u}, {0u, 16u}};
	for (unsigned i = 0u; i < 4u; ++i) {
		const uint32_t x = tiled_points[i][0], y = tiled_points[i][1];
		CHECK(AtiRage128TextureByteAddress(0xc0000000u, 128u, 2u,
		          x, y, &texture_address) &&
		      (uint16_t)(tiled_vram[texture_address] |
		          ((uint16_t)tiled_vram[texture_address + 1u] << 8u)) ==
		          (uint16_t)((y << 8u) | x));
	}
	/* Exercise the production sink admission contract, not merely the probe's
	 * callback mock: Ps uploads this contiguous atlas as 32x128/pitch32 even
	 * though its later TEX consumer describes the same bytes as 128x32. */
	static uint8_t linear32x128_vram[8192] = {};
	AtiRage128TextureWordCensus linear32x128_source = {};
	AtiRage128TextureWordCensus linear32x128_readback = {};
	AtiRage128TextureUploadDescriptor linear32x128_descriptor = {};
	CHECK(AtiRage128IsLinear32x128Hostdata(0x00800000u, 32u, 128u,
	          2048u, ATI_RAGE128_HOSTDATA_PRODUCER_LINEAR_32X128_EXPERIMENT,
	          sizeof(linear32x128_vram)) &&
	      !AtiRage128IsLinear32x128Hostdata(0x00800000u, 128u, 32u,
	          2048u, ATI_RAGE128_HOSTDATA_PRODUCER_LINEAR_32X128_EXPERIMENT,
	          sizeof(linear32x128_vram)) &&
	      AtiRage128UploadHostdata16(linear32x128_vram,
	          sizeof(linear32x128_vram), 0x00800000u, 32u, 128u,
	          tiled_words, 2048u, true) &&
	      AtiRage128CensusHostdata16(tiled_words, 2048u, 4096u, true,
	          &linear32x128_source) &&
	      AtiRage128DecodeHostdata16Descriptor(0x00800000u, 32u, 128u,
	          &linear32x128_descriptor) &&
	      AtiRage128CensusUploadSurface16(linear32x128_vram,
	          sizeof(linear32x128_vram), &linear32x128_descriptor, 32u, 128u,
	          &linear32x128_readback) &&
	      linear32x128_source.words16 == linear32x128_readback.words16 &&
	      linear32x128_source.nonzero16 == linear32x128_readback.nonzero16 &&
	      linear32x128_source.hash == linear32x128_readback.hash);
	static uint8_t tiled256x64_vram[32768] = {};
	static uint32_t tiled256x64_words[8192] = {};
	for (uint32_t i = 0u; i < 8192u; ++i)
		tiled256x64_words[i] = 0x01000000u | i;
	AtiRage128TextureWordCensus tiled256x64_source = {};
	AtiRage128TextureWordCensus tiled256x64_readback = {};
	AtiRage128TextureUploadDescriptor tiled256x64_descriptor = {};
	CHECK(AtiRage128IsTiled256x64Hostdata(0x84000000u, 256u, 64u,
	          8192u, ATI_RAGE128_HOSTDATA_PRODUCER_TILED_256X64_EXPERIMENT,
	          sizeof(tiled256x64_vram)) &&
	      !AtiRage128IsTiled256x64Hostdata(0x82000000u, 256u, 64u,
	          8192u, ATI_RAGE128_HOSTDATA_PRODUCER_TILED_256X64_EXPERIMENT,
	          sizeof(tiled256x64_vram)) &&
	      AtiRage128UploadHostdata16(tiled256x64_vram,
	          sizeof(tiled256x64_vram), 0x84000000u, 256u, 64u,
	          tiled256x64_words, 8192u, true) &&
	      AtiRage128CensusHostdata16(tiled256x64_words, 8192u, 16384u, true,
	          &tiled256x64_source) &&
	      AtiRage128DecodeHostdata16Descriptor(0x84000000u, 256u, 64u,
	          &tiled256x64_descriptor) &&
	      AtiRage128CensusUploadSurface16(tiled256x64_vram,
	          sizeof(tiled256x64_vram), &tiled256x64_descriptor, 256u, 64u,
	          &tiled256x64_readback) && tiled256x64_readback.oob16 == 0u &&
	      tiled256x64_source.words16 == tiled256x64_readback.words16 &&
	      tiled256x64_source.nonzero16 == tiled256x64_readback.nonzero16 &&
	      tiled256x64_source.hash == tiled256x64_readback.hash);
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_DP_DATATYPE,
	                     4, pci_bus32(0u));
	CHECK(clear.pm4_dp_datatype_valid && clear.pm4_dp_datatype == 0u &&
	      clear.pm4_dp_datatype_provenance == ATI_RAGE128_DP_DATATYPE_MMIO &&
	      AtiRage128ProbeRead(&clear,
	          clear.base + ATI_RAGE128_DP_DATATYPE, 4) == pci_bus32(0u));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_DP_DATATYPE,
	                     4, pci_bus32(ATI_RAGE128_HOST_BIG_ENDIAN_EN));
	CHECK(clear.pm4_dp_datatype_valid &&
	      clear.pm4_dp_datatype == ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	CHECK(clear.pm4_mc_src1_cntl_valid && clear.pm4_mc_src1_cntl == 0u &&
	      AtiRage128ProbeRead(&clear,
	          clear.base + ATI_RAGE128_MC_SRC1_CNTL, 4) == pci_bus32(0u));
	AtiRage128ProbeWrite(&clear, clear.base + ATI_RAGE128_MC_SRC1_CNTL,
	                     4, pci_bus32(ATI_RAGE128_MC_SRC1_SECONDARY_TEX_EN));
	CHECK(clear.pm4_mc_src1_cntl_valid &&
	      AtiRage128SecondaryTextureEnabled(clear.pm4_mc_src1_cntl) &&
	      AtiRage128ProbeRead(&clear,
	          clear.base + ATI_RAGE128_MC_SRC1_CNTL, 4) ==
	          pci_bus32(ATI_RAGE128_MC_SRC1_SECONDARY_TEX_EN));
	AtiRage128ProbeReset(&clear);
	CHECK(clear.pm4_2d_enabled && clear.fill32 == mock_fill32 &&
	      clear.copy32 == mock_copy32 && clear.hostdata32 == mock_hostdata32_reject &&
	      clear.pm4_2d_paint_accepted == 0 &&
	      clear.pm4_2d_copy_accepted == 0 &&
	      clear.pm4_2d_hostdata_accepted == 0 &&
	      clear.pm4_2d_hostdata_rejected == 0 &&
	      clear.pm4_hostdata_default_observed == 0 &&
	      clear.pm4_hostdata_default_invalid == 0 &&
	      clear.pm4_dp_datatype_valid && clear.pm4_dp_datatype == 0u &&
	      clear.pm4_dp_datatype_provenance == ATI_RAGE128_DP_DATATYPE_RESET &&
	      clear.pm4_mc_src1_cntl_valid && clear.pm4_mc_src1_cntl == 0u &&
	      AtiRage128ProbeRead(&clear,
	          clear.base + ATI_RAGE128_DP_DATATYPE, 4) == pci_bus32(0u));

	AtiRage128ProbeReset(&d);
	CHECK(d.reads == 0 && d.writes == 0 && d.invalid_accesses == 0);
	CHECK(d.generation == 2);
	CHECK(!d.mem_cntl_low_byte_valid && d.mem_cntl_low_byte_value == 0);
	CHECK(!d.ext_mem_cntl_valid && d.ext_mem_cntl_bus_value == 0);
	/* EXT_MEM_CNTL fresh state remains unknown. Only the measured exact dword
	 * author activates persistent readback; wrong widths or values invalidate
	 * it, and reset begins a new unknown hardware generation. */
	CHECK(AtiRage128ProbeRead(&d, d.base + 0x144, 4) == 0xffffffffu);
	AtiRage128ProbeWrite(&d, d.base + 0x144, 4, 0x6ad50000u);
	CHECK(d.ext_mem_cntl_valid && d.ext_mem_cntl_bus_value == 0x6ad50000u);
	CHECK(AtiRage128ProbeRead(&d, d.base + 0x144, 4) == 0x6ad50000u);
	CHECK(AtiRage128ProbeRead(&d, d.base + 0x144, 4) == 0x6ad50000u);
	CHECK(AtiRage128ProbeRead(&d, d.base + 0x144, 2) == 0xffffu);
	AtiRage128ProbeWrite(&d, d.base + 0x144, 1, 0x6au);
	CHECK(!d.ext_mem_cntl_valid &&
	      AtiRage128ProbeRead(&d, d.base + 0x144, 4) == 0xffffffffu);
	AtiRage128ProbeWrite(&d, d.base + 0x144, 4, 0x6ad50000u);
	AtiRage128ProbeReset(&d);
	CHECK(!d.ext_mem_cntl_valid && d.ext_mem_cntl_bus_value == 0);

	/* Round 103's intrinsic state recognizes one complete physical
	 * MEM_SDRAM_MODE_REG sequence. It supplies no inferred fresh value; the
	 * exact stages stop a neighboring or partial access from widening it. */
	static AtiRage128ProbeDevice sm = {};
	AtiRage128ProbeInit(&sm);
	CHECK(AtiRage128ProbeRead(&sm, sm.base + 0x158, 4) == 0xffffffffu);
	AtiRage128ProbeWrite(&sm, sm.base + 0x158, 4, 0x32003200u);
	CHECK(sm.sdram_mode_stage == 1 &&
	      AtiRage128ProbeRead(&sm, sm.base + 0x158, 4) == 0x32003200u &&
	      sm.sdram_mode_stage == 2);
	AtiRage128ProbeWrite(&sm, sm.base + 0x158, 4, 0x32003200u);
	AtiRage128ProbeWrite(&sm, sm.base + 0x158, 4, 0x32003280u);
	AtiRage128ProbeWrite(&sm, sm.base + 0x158, 4, 0x32003200u);
	CHECK(sm.sdram_mode_stage == 5 &&
	      AtiRage128ProbeRead(&sm, sm.base + 0x158, 4) == 0x32003200u &&
	      AtiRage128ProbeRead(&sm, sm.base + 0x158, 4) == 0x32003200u);
	CHECK(AtiRage128ProbeRead(&sm, sm.base + 0x158, 2) == 0xffffu);
	AtiRage128ProbeWrite(&sm, sm.base + 0x158, 1, 0x32u);
	CHECK(sm.sdram_mode_stage == 0 && sm.sdram_mode_bus_value == 0 &&
	      AtiRage128ProbeRead(&sm, sm.base + 0x158, 4) == 0xffffffffu);
	/* Wrong values and wrong reset order destroy a pending sequence. */
	AtiRage128ProbeWrite(&sm, sm.base + 0x158, 4, 0x32003201u);
	CHECK(sm.sdram_mode_stage == 0);
	AtiRage128ProbeWrite(&sm, sm.base + 0x158, 4, 0x32003200u);
	CHECK(AtiRage128ProbeRead(&sm, sm.base + 0x158, 4) == 0x32003200u);
	AtiRage128ProbeWrite(&sm, sm.base + 0x158, 4, 0x32003280u);
	CHECK(sm.sdram_mode_stage == 0);
	AtiRage128ProbeWrite(&sm, sm.base + 0x158, 4, 0x32003200u);
	CHECK(AtiRage128ProbeRead(&sm, sm.base + 0x158, 4) == 0x32003200u);
	CHECK(sm.sdram_mode_stage == 2);
	AtiRage128ProbeReset(&sm);
	CHECK(sm.sdram_mode_stage == 0 && sm.sdram_mode_bus_value == 0);

	/* CONFIG_CNTL's exact low-byte experiment composes reserved census bits
	 * into e0, then follows only the two reached APER_1_ENDIAN choices. This
	 * verifies memory of guest writes, not aperture byte swapping. */
	static AtiRage128ProbeDevice cc = {};
	AtiRage128ProbeInit(&cc);
	CHECK(AtiRage128ProbeRead(&cc, cc.base + 0xe0, 1) == 0xffu);
	AtiRage128ProbeWrite(&cc, cc.base + 0xe0, 4, 0);
	CHECK(cc.config_cntl_low_stage == 1 &&
	      AtiRage128ProbeRead(&cc, cc.base + 0xe0, 1) == 0xe0u &&
	      cc.config_cntl_low_stage == 2);
	AtiRage128ProbeWrite(&cc, cc.base + 0xe0, 1, 0xe4u);
	CHECK(cc.config_cntl_low_stage == 3 &&
	      AtiRage128ProbeRead(&cc, cc.base + 0xe0, 1) == 0xe4u &&
	      cc.config_cntl_low_stage == 4);
	AtiRage128ProbeWrite(&cc, cc.base + 0xe0, 1, 0xe8u);
	CHECK(cc.config_cntl_low_stage == 5 &&
	      AtiRage128ProbeRead(&cc, cc.base + 0xe0, 1) == 0xe8u);
	/* A wider read, wrong value, or neighboring write cannot widen/restart an
	 * active byte sequence; the next exact initial dword may re-arm it. */
	CHECK(AtiRage128ProbeRead(&cc, cc.base + 0xe0, 2) == 0xffffu);
	CHECK(cc.config_cntl_low_stage == 0);
	AtiRage128ProbeWrite(&cc, cc.base + 0xe0, 4, 0);
	CHECK(AtiRage128ProbeRead(&cc, cc.base + 0xe0, 1) == 0xe0u);
	AtiRage128ProbeWrite(&cc, cc.base + 0xe0, 1, 0xe5u);
	CHECK(cc.config_cntl_low_stage == 0 && cc.config_cntl_low_bus_value == 0);
	AtiRage128ProbeWrite(&cc, cc.base + 0xe0, 4, 0);
	CHECK(AtiRage128ProbeRead(&cc, cc.base + 0xe0, 1) == 0xe0u);
	AtiRage128ProbeWrite(&cc, cc.base + 0xe1, 1, 0xffu);
	CHECK(cc.config_cntl_low_stage == 2); /* no overlap with the modeled lane */
	AtiRage128ProbeReset(&cc);
	CHECK(cc.config_cntl_low_stage == 0 && cc.config_cntl_low_bus_value == 0);

	/* Physical +51 holds logical CRTC_PIX_WIDTH. Follow only the measured
	 * 15bpp-to-32bpp sequence; this tests readback, not mode generation. */
	static AtiRage128ProbeDevice cw = {};
	AtiRage128ProbeInit(&cw);
	AtiRage128ProbeWrite(&cw, cw.base + 0x50, 4, 0x00ffffffu);
	CHECK(cw.crtc_pix_width_stage == 1 &&
	      AtiRage128ProbeRead(&cw, cw.base + 0x51, 1) == 0xffu &&
	      cw.crtc_pix_width_stage == 2);
	AtiRage128ProbeWrite(&cw, cw.base + 0x51, 1, 0xfbu);
	CHECK(cw.crtc_pix_width_stage == 3);
	AtiRage128ProbeWrite(&cw, cw.base + 0x52, 1, 0x09u);
	CHECK(cw.crtc_pix_width_stage == 3); /* different physical lane */
	CHECK(AtiRage128ProbeRead(&cw, cw.base + 0x51, 1) == 0xfbu &&
	      cw.crtc_pix_width_stage == 4);
	AtiRage128ProbeWrite(&cw, cw.base + 0x51, 1, 0xfeu);
	CHECK(cw.crtc_pix_width_stage == 5 &&
	      AtiRage128ProbeRead(&cw, cw.base + 0x51, 1) == 0xfeu);
	/* Wrong overlapping width/value invalidates the narrow sequence, while the
	 * documented register itself still returns its masked RW lane state. */
	CHECK(AtiRage128ProbeRead(&cw, cw.base + 0x50, 2) == 0x0006u);
	CHECK(cw.crtc_pix_width_stage == 0);
	AtiRage128ProbeWrite(&cw, cw.base + 0x50, 4, 0x00ffffffu);
	CHECK(AtiRage128ProbeRead(&cw, cw.base + 0x51, 1) == 0xffu);
	AtiRage128ProbeWrite(&cw, cw.base + 0x51, 1, 0xfau);
	CHECK(cw.crtc_pix_width_stage == 0 && cw.crtc_pix_width_bus_value == 0);

	/* DAC_CNTL's exact dword sequence preserves guest-authored RW fields while
	 * composing read-only comparator bit 7 from census one. This validates
	 * setup readback only; it does not model a monitor, palette, or DAC output. */
	static AtiRage128ProbeDevice dc = {};
	AtiRage128ProbeInit(&dc);
	CHECK(AtiRage128ProbeRead(&dc, dc.base + 0x58, 4) == 0xffffffffu);
	AtiRage128ProbeWrite(&dc, dc.base + 0x58, 4, 0x020100ffu);
	CHECK(dc.dac_cntl_stage == 1 &&
	      AtiRage128ProbeRead(&dc, dc.base + 0x58, 4) == 0x820100ffu &&
	      dc.dac_cntl_stage == 2);
	AtiRage128ProbeWrite(&dc, dc.base + 0x58, 4, 0x8a0100ffu);
	CHECK(dc.dac_cntl_stage == 3 &&
	      AtiRage128ProbeRead(&dc, dc.base + 0x58, 4) == 0x8a0100ffu &&
	      dc.dac_cntl_stage == 4);
	CHECK(AtiRage128ProbeRead(&dc, dc.base + 0x58, 4) == 0x8a0100ffu &&
	      dc.dac_cntl_stage == 5);
	AtiRage128ProbeWrite(&dc, dc.base + 0x58, 4, 0x820100ffu);
	CHECK(dc.dac_cntl_stage == 6 && dc.dac_cntl_bus_value == 0x820100ffu);
	CHECK(AtiRage128ProbeFormatStats(&dc, stats, sizeof(stats)) &&
	      strstr(stats, "dac_cntl=6/820100ff") != NULL);
	/* A later read, wrong width/value/order, and reset invalidate or clear the
	 * bounded handshake instead of silently widening it to DAC persistence. */
	CHECK(AtiRage128ProbeRead(&dc, dc.base + 0x58, 4) == 0xffffffffu &&
	      dc.dac_cntl_stage == 0 && dc.dac_cntl_bus_value == 0);
	AtiRage128ProbeWrite(&dc, dc.base + 0x58, 4, 0x020100ffu);
	CHECK(AtiRage128ProbeRead(&dc, dc.base + 0x58, 2) == 0xffffu &&
	      dc.dac_cntl_stage == 0);
	AtiRage128ProbeWrite(&dc, dc.base + 0x58, 4, 0x020100feu);
	CHECK(dc.dac_cntl_stage == 0);
	AtiRage128ProbeWrite(&dc, dc.base + 0x58, 4, 0x020100ffu);
	AtiRage128ProbeWrite(&dc, dc.base + 0x58, 4, 0x8a0100ffu);
	CHECK(dc.dac_cntl_stage == 0);
	AtiRage128ProbeWrite(&dc, dc.base + 0x58, 4, 0x020100ffu);
	AtiRage128ProbeReset(&dc);
	CHECK(dc.dac_cntl_stage == 0 && dc.dac_cntl_bus_value == 0);
	AtiRage128ProbeWrite(&cw, cw.base + 0x50, 4, 0x00ffffffu);
	AtiRage128ProbeReset(&cw);
	CHECK(cw.crtc_pix_width_stage == 0 && cw.crtc_pix_width_bus_value == 0);
	/* The implementation persists only documented writable fields in
	 * logical MEM_CNTL bits 7:0 after a guest write. It never turns fallback ff
	 * into a reset claim; reserved bit 2 remains census-one. */
	static AtiRage128ProbeDevice lb = {};
	AtiRage128ProbeInit(&lb);
	CHECK(AtiRage128ProbeRead(&lb, lb.base + 0x140, 1) == 0xffu);
	AtiRage128ProbeWrite(&lb, lb.base + 0x140, 1, 0xfdu);
	CHECK(lb.mem_cntl_low_byte_valid && lb.mem_cntl_low_byte_value == 0xfdu);
	CHECK(AtiRage128ProbeRead(&lb, lb.base + 0x140, 1) == 0xfdu);
	CHECK(AtiRage128ProbeRead(&lb, lb.base + 0x140, 2) == 0xffffu);
	CHECK(AtiRage128ProbeRead(&lb, lb.base + 0x140, 4) == 0xffffffffu);
	/* Physical 01 83 00 c3 converts to logical c3 00 83 01. Writable fields
	 * retain 01 while reserved bit 2 remains census-one, producing 05. */
	AtiRage128ProbeWrite(&lb, lb.base + 0x140, 4, 0x018300c3u);
	CHECK(lb.mem_cntl_low_byte_value == 0x05u);
	CHECK(AtiRage128ProbeRead(&lb, lb.base + 0x140, 1) == 0x05u);
	/* Physical halfword 30 12 places 30 in logical lane zero. Reserved bit 2
	 * remains census-one, and a neighboring byte write cannot alter the lane. */
	AtiRage128ProbeWrite(&lb, lb.base + 0x140, 2, 0x3012u);
	CHECK(AtiRage128ProbeRead(&lb, lb.base + 0x140, 1) == 0x34u);
	AtiRage128ProbeWrite(&lb, lb.base + 0x141, 1, 0x11u);
	CHECK(AtiRage128ProbeRead(&lb, lb.base + 0x140, 1) == 0x34u);
	AtiRage128ProbeWrite(&lb, lb.base + 0x140, 1, 0xaau);
	CHECK(AtiRage128ProbeRead(&lb, lb.base + 0x140, 1) == 0xaeu);
	CHECK(AtiRage128ProbeFormatStats(&lb, stats, sizeof(stats)));
	CHECK(strstr(stats, "mem_cntl_low_byte=1/ae") != NULL);
	AtiRage128ProbeReset(&lb);
	CHECK(!lb.mem_cntl_low_byte_valid && lb.mem_cntl_low_byte_value == 0 &&
	      AtiRage128ProbeRead(&lb, lb.base + 0x140, 1) == 0xffu);
	/* The coherent topology reports the vendor-defined size of each active
	 * register aperture. The callback value is in physical PCI lane order;
	 * the Apple helper swaps 0x00200000 to logical 0x00002000. */
	AtiRage128ProbeSetCoherentApertures(&d, true);
	CHECK(ATI_RAGE128_REGISTER_APERTURE_SIZE == 0x2000u);
	CHECK(ATI_RAGE128_BAR2_SIZE == 0x4000u);
	CHECK(AtiRage128ProbeRead(&d,
	                          d.base + ATI_RAGE128_CONFIG_REG_1_BASE,
	                          4) == 0x00200088u);
	CHECK(AtiRage128ProbeRead(&d,
	                          d.base + ATI_RAGE128_CONFIG_REG_APER_SIZE,
	                          4) == 0x00200000u);
	/* Only the measured dword form is modeled; neighboring lanes retain the
	 * census value rather than implying a complete configuration register. */
	CHECK(AtiRage128ProbeRead(&d,
	                          d.base + ATI_RAGE128_CONFIG_REG_APER_SIZE,
	                          2) == 0xffffu);
	CHECK(AtiRage128ProbeRead(&d,
	                          d.base + ATI_RAGE128_CONFIG_REG_APER_SIZE + 1,
	                          1) == 0xffu);
	AtiRage128ProbeSetCoherentApertures(&d, false);
	CHECK(AtiRage128ProbeRead(&d,
	                          d.base + ATI_RAGE128_CONFIG_REG_APER_SIZE,
	                          4) == 0xffffffffu);
	static AtiRage128ProbeDevice vi = {};
	IRQEdges edges = {};
	AtiRage128ProbeInit(&vi);
	AtiRage128ProbeBindIRQOutput(&vi, irq_edge, &edges);
	/* Gate-off is the old absent-device census: neither a host VBLANK nor a
	 * guest write acquires semantics at the two interrupt offsets. */
	AtiRage128ProbeVBlankTick(&vi);
	AtiRage128ProbeWrite(&vi, vi.base + ATI_RAGE128_GEN_INT_CNTL,
	                      4, 0x01000000u);
	CHECK(AtiRage128ProbeRead(&vi,
	                          vi.base + ATI_RAGE128_GEN_INT_STATUS,
	                          4) == 0xffffffffu);
	CHECK(!edges.level && edges.assertions == 0 && edges.deassertions == 0);

	AtiRage128ProbeSetVBlankIRQRegisters(&vi, true);
	CHECK(vi.vblank_irq_registers && vi.gen_int_cntl == 0 &&
	      vi.gen_int_status == 0);
	CHECK(AtiRage128ProbeRead(&vi, vi.base + ATI_RAGE128_GEN_INT_CNTL,
	                          4) == 0x00000000u);
	/* Status latches even while delivery is masked, as required for polling. */
	AtiRage128ProbeVBlankTick(&vi);
	CHECK(vi.vblank_ticks == 1 && vi.gen_int_status == 1 && !edges.level);
	CHECK(AtiRage128ProbeRead(&vi,
	                          vi.base + ATI_RAGE128_GEN_INT_STATUS,
	                          1) == 0x01u);
	CHECK(AtiRage128ProbeRead(&vi,
	                          vi.base + ATI_RAGE128_GEN_INT_STATUS,
	                          4) == 0x01000000u);
	/* The PCI callback receives a BE bus word for the chip's little-endian
	 * dword. Enabling bit 0 therefore arrives physically as 0x01000000. */
	AtiRage128ProbeWrite(&vi, vi.base + ATI_RAGE128_GEN_INT_CNTL,
	                      4, 0xffffffffu);
	CHECK(vi.gen_int_cntl == 1 && edges.level && edges.assertions == 1);
	AtiRage128ProbeWrite(&vi, vi.base + ATI_RAGE128_GEN_INT_STATUS,
	                      1, 0x00u);
	CHECK(edges.level && vi.gen_int_status == 1);
	AtiRage128ProbeWrite(&vi, vi.base + ATI_RAGE128_GEN_INT_STATUS,
	                      1, 0x01u);
	CHECK(!edges.level && vi.gen_int_status == 0 && edges.deassertions == 1);
	AtiRage128ProbeVBlankTick(&vi);
	CHECK(edges.level && edges.assertions == 2);
	/* Masking lowers delivery but leaves the pollable status latch set. */
	AtiRage128ProbeWrite(&vi, vi.base + ATI_RAGE128_GEN_INT_CNTL,
	                      4, 0x00000000u);
	CHECK(!edges.level && vi.gen_int_status == 1 && edges.deassertions == 2);
	AtiRage128ProbeWrite(&vi, vi.base + ATI_RAGE128_GEN_INT_CNTL,
	                      4, 0x01000000u);
	CHECK(edges.level && edges.assertions == 3);
	AtiRage128ProbeWrite(&vi, vi.base + ATI_RAGE128_GEN_INT_STATUS + 1,
	                      1, 0x01u);
	CHECK(edges.level && vi.gen_int_status == 1);
	AtiRage128ProbeWrite(&vi, vi.base + ATI_RAGE128_GEN_INT_STATUS,
	                      2, 0x0100u);
	CHECK(!edges.level && vi.gen_int_status == 0 && edges.deassertions == 3);
	/* A late output binding samples the current level rather than waiting for
	 * an edge that may never recur. */
	AtiRage128ProbeBindIRQOutput(&vi, NULL, NULL);
	AtiRage128ProbeVBlankTick(&vi);
	IRQEdges late_edges = {};
	AtiRage128ProbeBindIRQOutput(&vi, irq_edge, &late_edges);
	CHECK(late_edges.level && late_edges.assertions == 1);
	/* Reset preserves process-level configuration and the callback but clears
	 * the hardware generation. Quiesce likewise withdraws a held wire. */
	AtiRage128ProbeReset(&vi);
	CHECK(vi.vblank_irq_registers && vi.irq_fn == irq_edge &&
	      vi.gen_int_cntl == 0 && vi.gen_int_status == 0 &&
	      !late_edges.level && late_edges.deassertions == 1);
	AtiRage128ProbeWrite(&vi, vi.base + ATI_RAGE128_GEN_INT_CNTL,
	                      4, 0x01000000u);
	AtiRage128ProbeVBlankTick(&vi);
	CHECK(late_edges.level && late_edges.assertions == 2);
	AtiRage128ProbeQuiesce(&vi);
	CHECK(!late_edges.level && vi.gen_int_cntl == 0 &&
	      vi.gen_int_status == 0 && late_edges.deassertions == 2);
	AtiRage128ProbeSetVBlankIRQRegisters(&vi, false);
	CHECK(!vi.vblank_irq_registers &&
	      AtiRage128ProbeRead(&vi, vi.base + ATI_RAGE128_GEN_INT_STATUS,
	                          1) == 0xffu);

	static AtiRage128ProbeDevice x = {};
	AtiRage128ProbeInit(&x);
	CHECK(x.xclk_cntl_valid_lanes == 0 && x.xclk_cntl == 0);
	/* Fresh XCLK_CNTL state is unknown at driver entry. Every width and lane
	 * therefore retains census ff until an implemented byte is guest-authored. */
	AtiRage128ProbeWrite(&x, x.base + 0x08, 1, 0x0d);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0c, 1) == 0xffu);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0d, 1) == 0xffu);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0e, 1) == 0xffu);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0f, 1) == 0xffu);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0c, 2) == 0xffffu);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0c, 4) == 0xffffffffu);
	/* A data write without PLL_WR_EN must not validate or change a lane. */
	AtiRage128ProbeWrite(&x, x.base + 0x0c, 1, 0x12u);
	CHECK(x.xclk_cntl_valid_lanes == 0 && x.xclk_cntl == 0);
	/* Current live candidate selection authors logical lane 0 = f0. Reads do
	 * not require PLL_WR_EN to remain set; unwritten lanes remain census ff. */
	AtiRage128ProbeWrite(&x, x.base + 0x08, 1, 0x8d);
	AtiRage128ProbeWrite(&x, x.base + 0x0c, 1, 0xf0u);
	AtiRage128ProbeWrite(&x, x.base + 0x08, 1, 0x0d);
	CHECK(x.xclk_cntl_valid_lanes == 0x01u && x.xclk_cntl == 0x00f0u);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0c, 1) == 0xf0u);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0c, 2) == 0xf0ffu);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0c, 4) == 0xf0ffffffu);
	/* The subsequent physical dword f0440000 explicitly authors logical
	 * implemented lanes 0/1 as f0/44. Bytes on reserved lanes 2/3 remain ff. */
	AtiRage128ProbeWrite(&x, x.base + 0x08, 1, 0x8d);
	AtiRage128ProbeWrite(&x, x.base + 0x0c, 4, 0xf0440000u);
	CHECK(x.xclk_cntl_valid_lanes == 0x03u && x.xclk_cntl == 0x44f0u);
	AtiRage128ProbeWrite(&x, x.base + 0x08, 1, 0x0d);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0c, 4) == 0xf044ffffu);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0c, 2) == 0xf044u);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0d, 1) == 0x44u);
	/* An explicit ff write still establishes authorship; value and validity
	 * are deliberately separate state. Reserved-only writes do neither. */
	AtiRage128ProbeWrite(&x, x.base + 0x08, 1, 0x8d);
	AtiRage128ProbeWrite(&x, x.base + 0x0d, 1, 0xffu);
	CHECK(x.xclk_cntl_valid_lanes == 0x03u && x.xclk_cntl == 0xfff0u);
	AtiRage128ProbeWrite(&x, x.base + 0x0e, 2, 0xffffu);
	CHECK(x.xclk_cntl_valid_lanes == 0x03u && x.xclk_cntl == 0xfff0u);
	/* Only the measured byte-wide INDEX helper is in scope. A wider INDEX
	 * access invalidates selection and cannot modify the register. */
	AtiRage128ProbeWrite(&x, x.base + 0x08, 2, 0x008du);
	AtiRage128ProbeWrite(&x, x.base + 0x0c, 1, 0x66u);
	CHECK(x.xclk_cntl_valid_lanes == 0x03u && x.xclk_cntl == 0xfff0u &&
	      x.pll_selector == 0);
	/* A neighboring indexed register never gains persistence. */
	AtiRage128ProbeWrite(&x, x.base + 0x08, 1, 0x8c);
	AtiRage128ProbeWrite(&x, x.base + 0x0c, 4, 0x12345678u);
	AtiRage128ProbeWrite(&x, x.base + 0x08, 1, 0x0c);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0c, 4) == 0xffffffffu);
	AtiRage128ProbeWrite(&x, x.base + 0x08, 1, 0x0d);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0c, 4) == 0xf0ffffffu);
	CHECK(AtiRage128ProbeFormatStats(&x, stats, sizeof(stats)));
	CHECK(strstr(stats, "xclk_cntl=03/fff0") != NULL);
	/* Reset clears authorship. It does not synthesize the manual reset value
	 * as driver-entry state, so selected reads return census ff again. */
	AtiRage128ProbeReset(&x);
	CHECK(x.xclk_cntl_valid_lanes == 0 && x.xclk_cntl == 0);
	AtiRage128ProbeWrite(&x, x.base + 0x08, 1, 0x0d);
	CHECK(AtiRage128ProbeRead(&x, x.base + 0x0c, 1) == 0xffu);
	static AtiRage128ProbeDevice y = {};
	AtiRage128ProbeInit(&y);
	/* A reserved-only authoring attempt stays wholly unknown. Lane 1 can be
	 * authored independently, and writing ff still sets its validity bit. */
	AtiRage128ProbeWrite(&y, y.base + 0x08, 1, 0x8d);
	AtiRage128ProbeWrite(&y, y.base + 0x0e, 2, 0x1234u);
	CHECK(y.xclk_cntl_valid_lanes == 0 && y.xclk_cntl == 0);
	AtiRage128ProbeWrite(&y, y.base + 0x0d, 1, 0x44u);
	AtiRage128ProbeWrite(&y, y.base + 0x08, 1, 0x0d);
	CHECK(y.xclk_cntl_valid_lanes == 0x02u && y.xclk_cntl == 0x4400u);
	CHECK(AtiRage128ProbeRead(&y, y.base + 0x0c, 2) == 0xff44u);
	CHECK(AtiRage128ProbeRead(&y, y.base + 0x0c, 4) == 0xff44ffffu);
	AtiRage128ProbeWrite(&y, y.base + 0x08, 1, 0x8d);
	AtiRage128ProbeWrite(&y, y.base + 0x0c, 1, 0xffu);
	CHECK(y.xclk_cntl_valid_lanes == 0x03u && y.xclk_cntl == 0x44ffu);
	/* The documented halfword form authors both implemented lanes in physical
	 * bus order; upper lanes remain unknown on a following dword read. */
	AtiRage128ProbeWrite(&y, y.base + 0x0c, 2, 0xf044u);
	AtiRage128ProbeWrite(&y, y.base + 0x08, 1, 0x0d);
	CHECK(y.xclk_cntl_valid_lanes == 0x03u && y.xclk_cntl == 0x44f0u);
	CHECK(AtiRage128ProbeRead(&y, y.base + 0x0c, 4) == 0xf044ffffu);
	/* Reserved selector bits are not silently masked. Unmeasured aliases do
	 * not authorize writes or expose the otherwise persistent register. */
	AtiRage128ProbeWrite(&y, y.base + 0x08, 1, 0xadu);
	AtiRage128ProbeWrite(&y, y.base + 0x0c, 1, 0x11u);
	CHECK(y.xclk_cntl == 0x44f0u);
	AtiRage128ProbeWrite(&y, y.base + 0x08, 1, 0x2du);
	CHECK(AtiRage128ProbeRead(&y, y.base + 0x0c, 1) == 0xffu);
	AtiRage128ProbeWrite(&y, y.base + 0x08, 1, 0x6du);
	CHECK(AtiRage128ProbeRead(&y, y.base + 0x0c, 1) == 0xffu);

	static AtiRage128ProbeDevice coexist = {};
	AtiRage128ProbeInit(&coexist);
	AtiRage128ProbeWrite(&coexist, coexist.base + 0x08, 1, 0x8d);
	AtiRage128ProbeWrite(&coexist, coexist.base + 0x0c, 1, 0xf0u);
	/* Intrinsic indexed registers share CLOCK_CNTL_INDEX, but selecting and
	 * reading one must not consume or alter the other's guest-authored byte. */
	AtiRage128ProbeWrite(&coexist, coexist.base + 0x08, 1, 0x8a);
	AtiRage128ProbeWrite(&coexist, coexist.base + 0x0c, 1, 0x1eu);
	AtiRage128ProbeWrite(&coexist, coexist.base + 0x08, 1, 0x0d);
	CHECK(AtiRage128ProbeRead(&coexist, coexist.base + 0x0c, 1) == 0xf0u);
	CHECK(coexist.x_mpll_ref_div_valid);
	AtiRage128ProbeWrite(&coexist, coexist.base + 0x08, 1, 0x0a);
	CHECK(AtiRage128ProbeRead(&coexist, coexist.base + 0x0c, 1) == 0x1eu);
	AtiRage128ProbeSetPpllRefDivWriteback(&coexist, true);
	AtiRage128ProbeWrite(&coexist, coexist.base + 0x08, 1, 0x83);
	AtiRage128ProbeWrite(&coexist, coexist.base + 0x0c, 4, 0x3b000000u);
	AtiRage128ProbeWrite(&coexist, coexist.base + 0x08, 1, 0x0d);
	CHECK(AtiRage128ProbeRead(&coexist, coexist.base + 0x0c, 1) == 0xf0u);
	CHECK(coexist.ppll_ref_div_latched && !coexist.ppll_ref_div_served);
	AtiRage128ProbeWrite(&coexist, coexist.base + 0x08, 1, 0x03);
	CHECK(AtiRage128ProbeRead(&coexist, coexist.base + 0x0c, 2) == 0x3b00u);
	AtiRage128ProbeWrite(&coexist, coexist.base + 0x08, 1, 0x0d);
	AtiRage128ProbeSetPpllRefDivWriteback(&coexist, false);
	CHECK(coexist.pll_selector == 0x0du);
	CHECK(AtiRage128ProbeRead(&coexist, coexist.base + 0x0c, 1) == 0xf0u);

	static AtiRage128ProbeDevice xp = {};
	AtiRage128ProbeInit(&xp);
	CHECK(!xp.x_mpll_ref_div_valid);
	/* Fresh state is unknown. An exact byte write with PLL_WR_EN authors any
	 * value, and repeated exact byte reads return only that authored lane. */
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x0a);
	CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0c, 1) == 0xffu);
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 2, 0x008a);
	AtiRage128ProbeWrite(&xp, xp.base + 0x0c, 1, 0x27u);
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x0a);
	CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0c, 1) == 0xffu);
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x8a);
	AtiRage128ProbeWrite(&xp, xp.base + 0x0c, 1, 0x27u);
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x0a);
	CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0c, 1) == 0x27u);
	CHECK(xp.x_mpll_ref_div_valid);
	CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0c, 1) == 0x27u);
	CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0d, 1) == 0xffu);
	CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0c, 4) == 0xffffffffu);
	/* Exact selector equality matters: write-enable and high alias bits cannot
	 * authorize a read of the stored byte. */
	const uint8_t x_mpll_aliases[] = {0xaau, 0x2au, 0x6au};
	for (unsigned i = 0;
	     i < sizeof(x_mpll_aliases) / sizeof(x_mpll_aliases[0]); ++i) {
		AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, x_mpll_aliases[i]);
		CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0c, 1) == 0xffu);
	}
	/* A malformed selector access clears selection, not persistent register
	 * state. Reselecting the exact register must recover the authored byte. */
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 2, 0x000au);
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x0a);
	CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0c, 1) == 0x27u);
	/* A byte write to a different logical lane does not alter lane 0. */
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x8a);
	AtiRage128ProbeWrite(&xp, xp.base + 0x0d, 1, 0x55u);
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x0a);
	CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0c, 1) == 0x27u);
	/* Omitting PLL_WR_EN cannot replace the persisted byte. */
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x0a);
	AtiRage128ProbeWrite(&xp, xp.base + 0x0c, 1, 0x66u);
	CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0c, 1) == 0x27u);
	/* Validity is separate from value: an authored ff remains valid even though
	 * its read is byte-identical to census state. Stats make that distinction. */
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x8a);
	AtiRage128ProbeWrite(&xp, xp.base + 0x0c, 1, 0xffu);
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x0a);
	CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0c, 1) == 0xffu);
	CHECK(xp.x_mpll_ref_div_valid);
	CHECK(AtiRage128ProbeFormatStats(&xp, stats, sizeof(stats)));
	CHECK(strstr(stats, "x_mpll_lane0=1/ff") != NULL);
	/* An unlicensed wider transfer overlapping lane 0 invalidates the bounded
	 * model instead of silently widening its semantics. */
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x8a);
	AtiRage128ProbeWrite(&xp, xp.base + 0x0c, 2, 0x1e55u);
	CHECK(!xp.x_mpll_ref_div_valid && xp.x_mpll_ref_div == 0);
	AtiRage128ProbeWrite(&xp, xp.base + 0x08, 1, 0x0a);
	CHECK(AtiRage128ProbeRead(&xp, xp.base + 0x0c, 1) == 0xffu);
	AtiRage128ProbeReset(&xp);
	CHECK(xp.generation == 2 && !xp.x_mpll_ref_div_valid &&
	      xp.x_mpll_ref_div == 0 && xp.pll_selector == 0);

	static AtiRage128ProbeDevice m = {};
	AtiRage128ProbeInit(&m);
	AtiRage128ProbeSetPpllRefDivWriteback(&m, true);
	CHECK(m.ppll_ref_div_writeback && !m.ppll_ref_div_latched &&
	      !m.ppll_ref_div_served);
	/* Only the exact live dword authoring form may arm the halfword replay. */
	AtiRage128ProbeWrite(&m, m.base + 0x08, 1, 0x83);
	AtiRage128ProbeWrite(&m, m.base + 0x0c, 2, 0x3b00);
	AtiRage128ProbeWrite(&m, m.base + 0x08, 1, 0x03);
	CHECK(AtiRage128ProbeRead(&m, m.base + 0x0c, 2) == 0xffffu);
	AtiRage128ProbeWrite(&m, m.base + 0x08, 1, 0x83);
	AtiRage128ProbeWrite(&m, m.base + 0x0c, 4, 0x3b000001u);
	CHECK(!m.ppll_ref_div_latched);
	AtiRage128ProbeWrite(&m, m.base + 0x0c, 4, 0x3b000000u);
	CHECK(m.ppll_ref_div_latched && m.ppll_ref_div_bus_value == 0x3b00u);
	/* A wrong data lane or conflicting same-selector value destroys an old
	 * latch; neither can be mistaken for a fresh authoring transaction. */
	AtiRage128ProbeWrite(&m, m.base + 0x0d, 1, 0x00);
	CHECK(!m.ppll_ref_div_latched);
	AtiRage128ProbeWrite(&m, m.base + 0x0c, 4, 0x3b000000u);
	CHECK(m.ppll_ref_div_latched);
	AtiRage128ProbeWrite(&m, m.base + 0x0c, 4, 0x3b000001u);
	CHECK(!m.ppll_ref_div_latched);
	AtiRage128ProbeWrite(&m, m.base + 0x0c, 4, 0x3b000000u);
	CHECK(m.ppll_ref_div_latched);
	/* A malformed selector access invalidates all exact selector state. */
	AtiRage128ProbeWrite(&m, m.base + 0x08, 2, 0x0083);
	CHECK(!m.ppll_ref_div_latched && m.pll_selector == 0);
	AtiRage128ProbeWrite(&m, m.base + 0x08, 1, 0x83);
	AtiRage128ProbeWrite(&m, m.base + 0x0c, 4, 0x3b000000u);
	CHECK(m.ppll_ref_div_latched);
	/* Other selectors and wrong read forms do not consume the saved value. */
	AtiRage128ProbeWrite(&m, m.base + 0x08, 1, 0x04);
	CHECK(AtiRage128ProbeRead(&m, m.base + 0x0c, 2) == 0xffffu);
	AtiRage128ProbeWrite(&m, m.base + 0x08, 1, 0x03);
	CHECK(AtiRage128ProbeRead(&m, m.base + 0x0c, 1) == 0xffu);
	CHECK(AtiRage128ProbeRead(&m, m.base + 0x0e, 2) == 0xffffu);
	CHECK(!m.ppll_ref_div_served);
	CHECK(AtiRage128ProbeRead(&m, m.base + 0x0c, 2) == 0x3b00u);
	CHECK(m.ppll_ref_div_served);
	CHECK(AtiRage128ProbeRead(&m, m.base + 0x0c, 2) == 0xffffu);
	CHECK(AtiRage128ProbeFormatStats(&m, stats, sizeof(stats)));
	CHECK(strstr(stats, "ppll_ref_div_writeback=1/1/1/3b00") != NULL);
	/* Reset re-arms the process gate; disabling cannot resurrect old state. */
	AtiRage128ProbeReset(&m);
	CHECK(m.ppll_ref_div_writeback && !m.ppll_ref_div_latched &&
	      !m.ppll_ref_div_served && m.ppll_ref_div_bus_value == 0);
	AtiRage128ProbeSetPpllRefDivWriteback(&m, false);
	CHECK(!m.ppll_ref_div_writeback && m.pll_selector == 0);
	AtiRage128ProbeWrite(&m, m.base + 0x08, 1, 0x83);
	AtiRage128ProbeWrite(&m, m.base + 0x0c, 4, 0x3b000000u);
	AtiRage128ProbeWrite(&m, m.base + 0x08, 1, 0x03);
	CHECK(AtiRage128ProbeRead(&m, m.base + 0x0c, 2) == 0xffffu);

	static AtiRage128ProbeDevice a = {};
	AtiRage128ProbeInit(&a);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x104, 4) == 0xffffffffu);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x0e40, 4) == 0xffffffffu);
	AtiRage128ProbeSetR100Identity(&a, true);
	CHECK(a.r100_identity);
	/* R100's logical idle value is 0x00000040; the PCI register bank exposes
	 * it through little-endian lanes to this bus-facing test. */
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x0e40, 4) == 0x40000000u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x0e40, 2) == 0xffffu);
	/* With no modeled video-DMA engine, R100 cannot have an active descriptor.
	 * Preserve the bounded contract: only the exact dword status is known. */
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x7b0, 4) == 0u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x7b0, 2) == 0xffffu);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x0f8, 4) == 0xffffffffu);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x100, 4) == 0xffffffffu);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x108, 4) == 0xffffffffu);
	AtiRage128ProbeSetCoherentApertures(&a, true);
	CHECK(a.coherent_apertures);
	/* Neither selector alone changes the register contract. With both active,
	 * the device exposes only the topology inputs below. CONFIG_APER_0_BASE
	 * (0x100) needs just the apertures; see #275 further down. */
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x104, 4) == 0x00000084u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x104, 2) == 0xffffu);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x10c, 4) == 0x00200088u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x110, 4) == 0x00200000u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x0f8, 4) == 0x00000002u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x100, 4) == 0x00000080u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x108, 4) == 0x00000004u);
	/* Rage6ag consumes MC_AGP_LOCATION before authoring it. The firmware-entry
	 * value must describe the same 0x88000000 AGP window as the three topology
	 * registers; later exact dword writes persist only until device reset. */
	CHECK(PCI_ATI_R100_AGP_BASE == 0x88000000u);
	CHECK(PCI_ATI_R100_MC_AGP_LOCATION == 0xffff8800u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x14c, 4) == 0x0088ffffu);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x14c, 2) == 0xffffu);
	AtiRage128ProbeWrite(&a, a.base + 0x14c, 4, 0x0077ffffu);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x14c, 4) == 0x0077ffffu);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x0f8, 2) == 0xffffu);
	AtiRage128ProbeReset(&a);
	CHECK(a.coherent_apertures);
	CHECK(a.r100_identity);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x0e40, 4) == 0x40000000u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x7b0, 4) == 0u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x100, 4) == 0x00000080u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x104, 4) == 0x00000084u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x14c, 4) == 0x0088ffffu);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x10c, 4) == 0x00200088u);
	CHECK(AtiRage128ProbeRead(&a, a.base + 0x110, 4) == 0x00200000u);

	/* #275: the Rage 128 itself must report CONFIG_APER_0_BASE. ATI's QuickTime
	 * codec adds a VRAM offset to it; all-ones wrapped 0x00338000 to guest
	 * address 0x00337fff and iMovie's opening clip overwrote the system heap. */
	static AtiRage128ProbeDevice r128 = {};
	AtiRage128ProbeInit(&r128);
	CHECK(AtiRage128ProbeRead(&r128, r128.base + 0x100, 4) == 0xffffffffu);
	AtiRage128ProbeSetCoherentApertures(&r128, true);
	CHECK(!r128.r100_identity);
	CHECK(AtiRage128ProbeRead(&r128, r128.base + 0x100, 4) == 0x00000080u);
	CHECK(AtiRage128ProbeRead(&r128, r128.base + 0x104, 4) == 0x00000082u);
	CHECK(AtiRage128ProbeRead(&r128, r128.base + 0x100, 2) == 0xffffu);
	/* The other R100 topology inputs were not measured on Rage 128. */
	CHECK(AtiRage128ProbeRead(&r128, r128.base + 0x0f8, 4) == 0xffffffffu);
	CHECK(AtiRage128ProbeRead(&r128, r128.base + 0x108, 4) == 0xffffffffu);
	AtiRage128ProbeReset(&r128);
	CHECK(AtiRage128ProbeRead(&r128, r128.base + 0x100, 4) == 0x00000080u);

	/* CNTL_PAINT's destination-control bit inserts a packed pitch/address word
	 * before the duplicated ARGB1555 color. Exercise it only after the fixed
	 * launch-ledger checks above: adding a test submission to that history would
	 * weaken the regression that catches recycled-IB misclassification. */
	static const uint32_t paint_ib[6] = {
		0xc0049100u, 0x52f033d2u, 0x05200020u,
		0x56b556b5u, 0x015100efu, 0x015e00f0u
	};
	for (unsigned i = 0; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		                scratch_memory.base + 0x3000u + i * 4u, paint_ib[i]);
	const uint32_t paint_submit[] = { 0x000101ceu, known_gpu, 6u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_submit[i]));
	CHECK(r100_paint.calls == 1u && r100_paint.offset == 0x8000u &&
	      r100_paint.pitch == 1280u && r100_paint.x == 239u &&
	      r100_paint.y == 337u && r100_paint.width == 1u &&
	      r100_paint.height == 13u && r100_paint.color == 0x56b5u &&
	      scratch.r100_cp_last_fail == 0u);
	for (unsigned i = 0; i < ATI_R100_PAINT_REJECT_REASONS; ++i)
		CHECK(scratch.r100_paint_reject_count[i] == 0u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                0x56b456b5u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_submit[i]));
	CHECK(r100_paint.calls == 1u && scratch.r100_cp_last_fail == 8u &&
	      scratch.r100_paint_reject_count[ATI_R100_PAINT_REJECT_COLOR] == 1u &&
	      scratch.r100_paint_reject_packet[ATI_R100_PAINT_REJECT_COLOR][3] ==
	          0x56b456b5u &&
	      scratch.r100_paint_reject_guicntl[ATI_R100_PAINT_REJECT_COLOR] == 1u &&
	      scratch.r100_paint_reject_dst_endian[ATI_R100_PAINT_REJECT_COLOR] == 1u &&
	      scratch.r100_paint_reject_src_endian[ATI_R100_PAINT_REJECT_COLOR] == 1u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                0x56b556b5u);
	r100_paint.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_submit[i]));
	CHECK(r100_paint.calls == 2u && scratch.r100_cp_last_fail == 8u &&
	      scratch.r100_paint_reject_count[ATI_R100_PAINT_REJECT_SINK_FALSE] == 1u &&
	      scratch.r100_paint_reject_packet[ATI_R100_PAINT_REJECT_SINK_FALSE][3] ==
	          0x56b556b5u);
	CHECK(AtiRage128ProbeFormatStats(&scratch, cp_stats, sizeof(cp_stats)));
	CHECK(strstr(cp_stats, "r100_paint_reject={color:1/00000001/00000001/00000001:") != NULL &&
	      strstr(cp_stats, ",sink-false:1/00000001/00000001/00000001:") != NULL);

	/* The measured ARGB8888 CNTL_PAINT uses a distinct destination descriptor
	 * and all mode-2 latches. Asymmetric coordinates prove X-low/Y-high decode;
	 * fixed-field, state, bounds, and sink failures must never look successful. */
	MockR100Paint32 paint32 = {};
	paint32.accept = true;
	AtiRage128ProbeBindR100Paint32(&scratch, mock_r100_paint32, &paint32);
	scratch.r100_rbbm_guicntl = 2u;
	scratch.r100_dp_dst_endian = 2u;
	scratch.r100_dp_src_endian = 2u;
	uint32_t paint32_packet[6] = {
		0xc0049100u, 0x52f036d2u, 0x0a200020u, 0u,
		0x00650049u, 0x0089009bu
	};
	for (unsigned i = 0; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	const uint32_t paint32_submit[] = { 0x000101ceu, known_gpu, 6u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 1u && paint32.offset == 0x8000u &&
	      paint32.pitch == 2560u && paint32.x == 73u && paint32.y == 101u &&
	      paint32.width == 82u && paint32.height == 36u &&
	      paint32.color == 0u && scratch.r100_cp_last_fail == 0u);
	/* The color word is xRGB8888 packet data. Exercise several live Finder
	 * brushes, then reject a nonzero high byte so another pixel format cannot
	 * silently enter this guest-order path. */
	paint32_packet[3] = 0x00ccccccu;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 2u && paint32.color == 0x00ccccccu &&
	      scratch.r100_cp_last_fail == 0u);
	/* The owner-triggered close/menu run supplied two additional exact Finder
	 * colors. Exercise both through the real decoder rather than broadening the
	 * mock sink, so a future wildcard palette change fails this boundary test. */
	paint32_packet[3] = 0x00333399u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 3u && paint32.color == 0x00333399u &&
	      scratch.r100_cp_last_fail == 0u);
	paint32_packet[3] = 0x00aaaaaau;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 4u && paint32.color == 0x00aaaaaau &&
	      scratch.r100_cp_last_fail == 0u);
	/* Preserve the exact live medium-gray packet; its one-pixel-wide vertical
	 * extent is a positive control for both the measured palette and XY decode. */
	paint32_packet[3] = 0x00999999u;
	paint32_packet[4] = 0x001a0249u;
	paint32_packet[5] = 0x01b5024au;
	for (unsigned i = 3u; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 5u && paint32.color == 0x00999999u &&
	      paint32.x == 585u && paint32.y == 26u && paint32.width == 1u &&
	      paint32.height == 411u && scratch.r100_cp_last_fail == 0u);
	/* A nonzero high byte is outside the measured xRGB8888 contract. */
	paint32_packet[3] = 0x01999999u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 5u && scratch.r100_cp_last_fail == 14u);
	/* Preserve the exact live white packet as a positive control. Its tall,
	 * narrow bounds also guard the established X-low/Y-high corner decode. */
	paint32_packet[3] = 0x00ffffffu;
	paint32_packet[4] = 0x00190004u;
	paint32_packet[5] = 0x01b40005u;
	for (unsigned i = 3u; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 6u && paint32.color == 0x00ffffffu &&
	      paint32.x == 4u && paint32.y == 25u && paint32.width == 1u &&
	      paint32.height == 411u && scratch.r100_cp_last_fail == 0u);
	paint32_packet[3] = 0x01ffffffu;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 6u && scratch.r100_cp_last_fail == 14u);
	paint32_packet[3] = 0u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);

	paint32_packet[1] ^= 1u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3004u,
	                paint32_packet[1]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 6u && scratch.r100_cp_last_fail == 14u);
	paint32_packet[1] ^= 1u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3004u,
	                paint32_packet[1]);
	scratch.r100_dp_src_endian = 1u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 6u && scratch.r100_cp_last_fail == 14u);
	scratch.r100_dp_src_endian = 2u;
	paint32_packet[5] = 0x00890281u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3014u,
	                paint32_packet[5]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 6u && scratch.r100_cp_last_fail == 14u);
	paint32_packet[5] = 0x0089009bu;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3014u,
	                paint32_packet[5]);
	/* The positive-controlled Finder/menu census observed this exact medium-blue
	 * brush with the otherwise established state-2 paint contract. Keep it as an
	 * explicit positive control rather than admitting an arbitrary xRGB value. */
	paint32_packet[3] = 0x006666ccu;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 7u && paint32.color == 0x006666ccu &&
	      scratch.r100_cp_last_fail == 0u);
	/* A clean Finder run emitted this low-blue 9x1 brush 464 times with all
	 * state-2 latches. Its asymmetric geometry guards the corner decode. */
	paint32_packet[3] = 0x00000055u;
	paint32_packet[4] = 0x01290154u;
	paint32_packet[5] = 0x012a015du;
	for (unsigned i = 3u; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 8u && paint32.color == 0x00000055u &&
	      paint32.x == 340u && paint32.y == 297u && paint32.width == 9u &&
	      paint32.height == 1u && scratch.r100_cp_last_fail == 0u);
	paint32_packet[3] = 0x01000055u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 8u && scratch.r100_cp_last_fail == 14u);
	/* This asymmetric 97x8 Finder gray protects the established corner decode. */
	paint32_packet[3] = 0x00bbbbbbu;
	paint32_packet[4] = 0x0154012du;
	paint32_packet[5] = 0x015c018eu;
	for (unsigned i = 3u; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 9u && paint32.color == 0x00bbbbbbu &&
	      paint32.x == 301u && paint32.y == 340u && paint32.width == 97u &&
	      paint32.height == 8u && scratch.r100_cp_last_fail == 0u);
	paint32_packet[3] = 0x01bbbbbbu;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 9u && scratch.r100_cp_last_fail == 14u);
	/* Preserve the asymmetric live bounds of this dark-gray Finder fill. */
	paint32_packet[3] = 0x00555555u;
	paint32_packet[4] = 0x0153012bu;
	paint32_packet[5] = 0x015d012cu;
	for (unsigned i = 3u; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 10u && paint32.color == 0x00555555u &&
	      paint32.x == 299u && paint32.y == 339u && paint32.width == 1u &&
	      paint32.height == 10u && scratch.r100_cp_last_fail == 0u);
	paint32_packet[3] = 0x01555555u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 10u && scratch.r100_cp_last_fail == 14u);
	/* This second one-pixel column also guards the exclusive-corner width. */
	paint32_packet[3] = 0x00888888u;
	paint32_packet[4] = 0x0153012cu;
	paint32_packet[5] = 0x015d012du;
	for (unsigned i = 3u; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 11u && paint32.color == 0x00888888u &&
	      paint32.x == 300u && paint32.y == 339u && paint32.width == 1u &&
	      paint32.height == 10u && scratch.r100_cp_last_fail == 0u);
	paint32_packet[3] = 0x01888888u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 11u && scratch.r100_cp_last_fail == 14u);
	/* The zero-overflow census observed this tall medium-gray vertical paint. */
	MockR100Paint32 paint777 = {};
	paint777.accept = true;
	AtiRage128ProbeDevice paint777_cp = scratch;
	AtiRage128ProbeBindR100Paint32(
	    &paint777_cp, mock_r100_paint32, &paint777);
	paint32_packet[3] = 0x00777777u;
	paint32_packet[4] = 0x00b60237u;
	paint32_packet[5] = 0x01830238u;
	for (unsigned i = 3u; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&paint777_cp,
		    paint777_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                               : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint777.calls == 1u && paint777.color == 0x00777777u &&
	      paint777.x == 567u && paint777.y == 182u && paint777.width == 1u &&
	      paint777.height == 205u && paint777_cp.r100_cp_last_fail == 0u);
	paint32_packet[3] = 0x01777777u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&paint777_cp,
		    paint777_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                               : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint777.calls == 1u && paint777_cp.r100_cp_last_fail == 14u);
	/* The same zero-overflow census captured this light-gray 1x9 paint. */
	paint32_packet[3] = 0x00ddddddu;
	paint32_packet[4] = 0x0154018eu;
	paint32_packet[5] = 0x015d018fu;
	for (unsigned i = 3u; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 12u && paint32.color == 0x00ddddddu &&
	      paint32.x == 398u && paint32.y == 340u && paint32.width == 1u &&
	      paint32.height == 9u && scratch.r100_cp_last_fail == 0u);
	paint32_packet[3] = 0x01ddddddu;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 12u && scratch.r100_cp_last_fail == 14u);
	/* The positive-controlled observer measured this state-2 32-bpp/ROP brush.
	 * Later close-time captures use it at different window edges, as ATI's
	 * position-independent CNTL_PAINT contract requires. */
	MockR100Paint32 paint_eeeeee = {};
	paint_eeeeee.accept = true;
	AtiRage128ProbeDevice paint_eeeeee_cp = scratch;
	AtiRage128ProbeBindR100Paint32(
	    &paint_eeeeee_cp, mock_r100_paint32, &paint_eeeeee);
	paint32_packet[3] = 0x00eeeeeeu;
	paint32_packet[4] = 0x01a20009u;
	paint32_packet[5] = 0x01b00218u;
	for (unsigned i = 3u; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&paint_eeeeee_cp,
		    paint_eeeeee_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                      : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint_eeeeee.calls == 1u &&
	      paint_eeeeee.color == 0x00eeeeeeu &&
	      paint_eeeeee.x == 9u && paint_eeeeee.y == 418u &&
	      paint_eeeeee.width == 527u && paint_eeeeee.height == 14u &&
	      paint_eeeeee_cp.r100_cp_last_fail == 0u);
	/* A real close paints the right and bottom window edges with the identical
	 * setup and brush. These asymmetric rectangles also guard the corner decode. */
	paint32_packet[4] = 0x00430237u;
	paint32_packet[5] = 0x01a10245u;
	for (unsigned i = 4u; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&paint_eeeeee_cp,
		    paint_eeeeee_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                      : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint_eeeeee.calls == 2u && paint_eeeeee.x == 567u &&
	      paint_eeeeee.y == 67u && paint_eeeeee.width == 14u &&
	      paint_eeeeee.height == 350u &&
	      paint_eeeeee_cp.r100_cp_last_fail == 0u);
	paint32_packet[4] = 0x01a20009u;
	paint32_packet[5] = 0x01b00236u;
	for (unsigned i = 4u; i < 6u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint32_packet[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&paint_eeeeee_cp,
		    paint_eeeeee_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                      : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint_eeeeee.calls == 3u && paint_eeeeee.x == 9u &&
	      paint_eeeeee.y == 418u && paint_eeeeee.width == 557u &&
	      paint_eeeeee.height == 14u &&
	      paint_eeeeee_cp.r100_cp_last_fail == 0u);
	/* The same brush with a nonzero high byte remains rejected. */
	paint32_packet[3] = 0x01eeeeeeu;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&paint_eeeeee_cp,
		    paint_eeeeee_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                      : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint_eeeeee.calls == 3u &&
	      paint_eeeeee_cp.r100_cp_last_fail == 14u);
	paint32_packet[3] = 0x00000055u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                paint32_packet[3]);
	paint32.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint32_submit[i]));
	CHECK(paint32.calls == 13u && scratch.r100_cp_last_fail == 14u);
	scratch.r100_rbbm_guicntl = 1u;
	scratch.r100_dp_dst_endian = 1u;
	scratch.r100_dp_src_endian = 1u;

	/* F.17 uses X/Y and W/H pairs rather than CNTL_PAINT's two corners. Submit
	 * both complete captured batch lengths, then prove malformed later members
	 * cannot cross the single atomic sink boundary. Size eight stays unsupported. */
	MockR100PaintMulti paint_multi = {};
	paint_multi.accept = true;
	AtiRage128ProbeBindR100PaintMulti15(
	    &scratch, mock_r100_paint_multi15, &paint_multi);
	static const uint32_t paint_multi18[18] = {
		0xc0049a00u,0x52f033d2u,0x05200020u,0u,0x027d01deu,0x00030001u,
		0xc0049a00u,0x52f033d2u,0x05200020u,0u,0x000001dfu,0x00050001u,
		0xc0049a00u,0x52f033d2u,0x05200020u,0u,0x027b01dfu,0x00050001u
	};
	for (unsigned i = 0; i < 18u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint_multi18[i]);
	const uint32_t paint_multi18_submit[] = { 0x000101ceu, known_gpu, 18u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_multi18_submit[i]));
	CHECK(paint_multi.calls == 1u && paint_multi.offset == 0x8000u &&
	      paint_multi.pitch == 1280u && paint_multi.color == 0u &&
	      paint_multi.count == 3u && paint_multi.rects[0].x == 637u &&
	      paint_multi.rects[0].y == 478u && paint_multi.rects[0].width == 3u &&
	      paint_multi.rects[0].height == 1u && paint_multi.rects[2].x == 635u &&
	      paint_multi.rects[2].y == 479u && scratch.r100_cp_last_fail == 0u);

	uint32_t paint_multi102[102] = {};
	static const uint32_t paint_rects102[34] = {
		0x00000000u,0x00050001u,0x027b0000u,0x00050001u,
		0x00000001u,0x00030001u,0x027d0001u,0x00030001u,
		0x00000002u,0x00020001u,0x027e0002u,0x00020001u,
		0x00000003u,0x00010001u,0x027f0003u,0x00010001u,
		0x00000004u,0x00010001u,0x027f0004u,0x00010001u,
		0x000001dbu,0x00010001u,0x027f01dbu,0x00010001u,
		0x000001dcu,0x00010001u,0x027f01dcu,0x00010001u,
		0x000001ddu,0x00020001u,0x027e01ddu,0x00020001u,
		0x000001deu,0x00030001u
	};
	for (unsigned i = 0; i < 17u; ++i) {
		paint_multi102[i * 6u] = 0xc0049a00u;
		paint_multi102[i * 6u + 1u] = 0x52f033d2u;
		paint_multi102[i * 6u + 2u] = 0x05200020u;
		paint_multi102[i * 6u + 4u] = paint_rects102[i * 2u];
		paint_multi102[i * 6u + 5u] = paint_rects102[i * 2u + 1u];
	}
	for (unsigned i = 0; i < 102u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint_multi102[i]);
	const uint32_t paint_multi102_submit[] = { 0x000101ceu, known_gpu, 102u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_multi102_submit[i]));
	CHECK(paint_multi.calls == 2u && paint_multi.count == 17u &&
	      paint_multi.rects[0].x == 0u && paint_multi.rects[0].y == 0u &&
	      paint_multi.rects[16].x == 0u && paint_multi.rects[16].y == 478u &&
	      paint_multi.rects[16].width == 3u &&
	      paint_multi.rects[16].height == 1u);
	/* Mutate a late packet's fixed state, then its bounds: neither may call the
	 * batch sink, which is the observable guarantee that no prefix was drawn. */
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3000u + 97u * 4u,
	                0x52f033d3u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_multi102_submit[i]));
	CHECK(paint_multi.calls == 2u && scratch.r100_cp_last_fail == 13u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3000u + 97u * 4u,
	                0x52f033d2u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3000u + 101u * 4u,
	                0x00000001u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_multi102_submit[i]));
	CHECK(paint_multi.calls == 2u && scratch.r100_cp_last_fail == 13u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3000u + 101u * 4u,
	                paint_multi102[101]);
	paint_multi.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_multi102_submit[i]));
	CHECK(paint_multi.calls == 3u && scratch.r100_cp_last_fail == 13u);

	/* State-2 PAINT_MULTI is a separate ARGB8888 family. Exercise both complete
	 * batch lengths, then prove late setup, bounds, state, and sink failures do
	 * not cross the one atomic callback boundary. */
	MockR100PaintMulti32 paint_multi32 = {};
	paint_multi32.accept = true;
	AtiRage128ProbeBindR100PaintMulti32(
	    &scratch, mock_r100_paint_multi32, &paint_multi32);
	uint32_t paint_multi32_18[ATI_R100_CP_IB18_WORDS] = {};
	for (unsigned i = 0; i < 3u; ++i) {
		paint_multi32_18[i * 6u] = 0xc0049a00u;
		paint_multi32_18[i * 6u + 1u] = 0x52f036d2u;
		paint_multi32_18[i * 6u + 2u] = 0x0a200020u;
		paint_multi32_18[i * 6u + 4u] = (i << 16) | i;
		paint_multi32_18[i * 6u + 5u] = 0x00010001u;
	}
	uint32_t paint_multi32_102[ATI_R100_CP_IB102_WORDS] = {};
	for (unsigned i = 0; i < 17u; ++i) {
		paint_multi32_102[i * 6u] = 0xc0049a00u;
		paint_multi32_102[i * 6u + 1u] = 0x52f036d2u;
		paint_multi32_102[i * 6u + 2u] = 0x0a200020u;
		paint_multi32_102[i * 6u + 4u] = (i << 16) | i;
		paint_multi32_102[i * 6u + 5u] = 0x00010001u;
	}
	scratch.r100_rbbm_guicntl = 2u;
	scratch.r100_dp_src_endian = 2u;
	scratch.r100_dp_dst_endian = 2u;
	for (unsigned i = 0; i < ATI_R100_CP_IB18_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint_multi32_18[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_multi18_submit[i]));
	CHECK(paint_multi32.calls == 1u && paint_multi32.offset == 0x8000u &&
	      paint_multi32.pitch == 2560u && paint_multi32.color == 0u &&
	      paint_multi32.count == 3u && paint_multi32.rects[2].x == 2u &&
	      paint_multi32.rects[2].y == 2u && scratch.r100_cp_last_fail == 0u);
	for (unsigned i = 0; i < ATI_R100_CP_IB102_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, paint_multi32_102[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_multi102_submit[i]));
	CHECK(paint_multi32.calls == 2u && paint_multi32.count == 17u &&
	      paint_multi32.rects[16].x == 16u &&
	      paint_multi32.rects[16].height == 1u);
	/* Mutate the final record so a decoder that writes incrementally would have
	 * already exposed sixteen rectangles before discovering the failure. */
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3000u + 97u * 4u,
	                0x52f036d3u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_multi102_submit[i]));
	CHECK(paint_multi32.calls == 2u && scratch.r100_cp_last_fail == 16u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3000u + 97u * 4u,
	                0x52f036d2u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3000u + 101u * 4u,
	                0x00000001u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_multi102_submit[i]));
	CHECK(paint_multi32.calls == 2u && scratch.r100_cp_last_fail == 16u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3000u + 101u * 4u,
	                paint_multi32_102[101]);
	scratch.r100_dp_dst_endian = 1u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_multi102_submit[i]));
	CHECK(paint_multi32.calls == 2u && scratch.r100_cp_last_fail == 16u);
	scratch.r100_dp_dst_endian = 2u;
	paint_multi32.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(paint_multi102_submit[i]));
	CHECK(paint_multi32.calls == 3u && scratch.r100_cp_last_fail == 16u);

	/* The captured clipped PAINT_MULTI clears one hidden 32-bpp allocation and
	 * ends exactly at cursor storage. Keep it on a dedicated callback: neither a
	 * successful clear nor any rejected mutation may become visible-paint work
	 * or synthesize the following guest-authored fence. */
	MockR100HiddenClear hidden_clear = {};
	hidden_clear.accept = true;
	AtiRage128ProbeBindR100HiddenClear32(
	    &scratch, mock_r100_hidden_clear32, &hidden_clear);
	static const uint32_t hidden_clear_ib[ATI_R100_CP_IB8_WORDS] = {
		0xc0069a00u, 0x52f036dau, 0x10207decu, 0x00000000u,
		0x1fff1fffu, 0x00000000u, 0x00000000u, 0x04000080u
	};
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, hidden_clear_ib[i]);
	scratch.r100_rbbm_guicntl = 2u;
	scratch.r100_dp_src_endian = 2u;
	scratch.r100_dp_dst_endian = 2u;
	const uint64_t completed_before_hidden_clear = scratch.r100_cp_completed;
	const uint32_t hidden_clear_submit[] = { 0x000101ceu, known_gpu, 8u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_clear.calls == 1u && hidden_clear.offset == 0x01f7b000u &&
	      hidden_clear.pitch == 4096u && hidden_clear.width == 1024u &&
	      hidden_clear.height == 128u && hidden_clear.color == 0u &&
	      scratch.r100_cp_last_fail == 0u &&
	      scratch.r100_cp_completed == completed_before_hidden_clear);
	/* A latch mismatch, a width that crosses the exact allocation boundary, and
	 * sink refusal all fail before any second successful clear is observable. */
	scratch.r100_dp_dst_endian = 1u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_clear.calls == 1u && scratch.r100_cp_last_fail == 14u);
	scratch.r100_dp_dst_endian = 2u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x301cu,
	                0x04010080u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_clear.calls == 1u && scratch.r100_cp_last_fail == 14u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x301cu,
	                hidden_clear_ib[7]);
	hidden_clear.accept = false;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_clear.calls == 2u && scratch.r100_cp_last_fail == 14u &&
	      scratch.r100_cp_completed == completed_before_hidden_clear);

	/* The driver next emits one exact 8x1 mono expansion into its hidden
	 * 32-bpp surface. Keep sentinel GUI state and byte guards around the mock
	 * destination to prove every rejection is atomic, including sink refusal. */
	MockR100Mono32 mono32 = {};
	mono32.accept = true;
	memset(mono32.bytes, 0xa5, sizeof(mono32.bytes));
	AtiRage128ProbeBindR100Mono32(&scratch, mock_r100_mono32, &mono32);
	static const uint32_t mono32_ib[16] = {
		0x000005cbu, 0x00000000u, 0xc0099400u, 0x53cc06fau,
		0x00a07de4u, 0x00000000u, 0x00010008u, 0xffffffffu,
		0x00000000u, 0x00000000u, 0x00010008u, 0x00000001u,
		0xffffffffu, 0x000005cbu, 0x00000002u, 0x80000000u
	};
	for (unsigned i = 0; i < 16u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, mono32_ib[i]);
	scratch.r100_rbbm_guicntl = 3u;
	scratch.r100_dp_src_endian = 2u;
	scratch.r100_dp_dst_endian = 2u;
	const uint64_t completed_before_mono32 = scratch.r100_cp_completed;
	const uint32_t mono32_submit[] = { 0x000101ceu, known_gpu, 16u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 1u && scratch.r100_rbbm_guicntl == 2u &&
	      scratch.r100_cp_last_fail == 0u &&
	      scratch.r100_cp_completed == completed_before_mono32);
	for (unsigned i = 0; i < 4u; ++i)
		CHECK(mono32.bytes[i] == 0xa5u && mono32.bytes[36u + i] == 0xa5u);
	for (unsigned i = 4u; i < 36u; ++i)
		CHECK(mono32.bytes[i] == 0xffu);

	/* Fixed fields, source payload, trailing Type-2 NOP, and endian state are
	 * independently contractual. None may reach the sink or consume GUI state. */
	scratch.r100_rbbm_guicntl = 3u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu,
	                mono32_ib[3] ^ 1u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 1u && scratch.r100_rbbm_guicntl == 3u &&
	      scratch.r100_cp_last_fail == 15u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x300cu, mono32_ib[3]);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3030u,
	                mono32_ib[12] ^ 1u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 1u && scratch.r100_rbbm_guicntl == 3u &&
	      scratch.r100_cp_last_fail == 15u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3030u, mono32_ib[12]);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x303cu, 0u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 1u && scratch.r100_rbbm_guicntl == 3u &&
	      scratch.r100_cp_last_fail == 15u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x303cu, mono32_ib[15]);
	scratch.r100_dp_src_endian = 1u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 1u && scratch.r100_rbbm_guicntl == 3u &&
	      scratch.r100_cp_last_fail == 15u);
	scratch.r100_dp_src_endian = 2u;
	mono32.accept = false;
	memset(mono32.bytes, 0xa5, sizeof(mono32.bytes));
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 2u && scratch.r100_rbbm_guicntl == 3u &&
	      scratch.r100_cp_last_fail == 15u &&
	      scratch.r100_cp_completed == completed_before_mono32);
	for (unsigned i = 0; i < sizeof(mono32.bytes); ++i)
		CHECK(mono32.bytes[i] == 0xa5u);

	/* A later census reached a 16-pixel form at the same hidden destination.
	 * Its low payload bits are not consumed by these pixels, but remain part of
	 * the observed packet identity rather than permission to accept arbitrary
	 * mono data. */
	static const uint32_t mono32_16_ib[16] = {
		0x000005cbu, 0x00000000u, 0xc0099400u, 0x53cc06fau,
		0x00a07de4u, 0x00000000u, 0x00010010u, 0xffffffffu,
		0x00000000u, 0x00000000u, 0x00010010u, 0x00000001u,
		0xffffc0ffu, 0x000005cbu, 0x00000002u, 0x80000000u
	};
	for (unsigned i = 0; i < 16u; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, mono32_16_ib[i]);
	mono32.accept = true;
	memset(mono32.bytes, 0xa5, sizeof(mono32.bytes));
	scratch.r100_rbbm_guicntl = 3u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 3u && scratch.r100_rbbm_guicntl == 2u &&
	      scratch.r100_cp_last_fail == 0u &&
	      scratch.r100_cp_completed == completed_before_mono32);
	for (unsigned i = 0; i < 4u; ++i)
		CHECK(mono32.bytes[i] == 0xa5u && mono32.bytes[68u + i] == 0xa5u);
	for (unsigned i = 4u; i < 68u; ++i)
		CHECK(mono32.bytes[i] == 0xffu);

	scratch.r100_rbbm_guicntl = 3u;
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3030u,
	                mono32_16_ib[12] ^ 1u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 3u && scratch.r100_rbbm_guicntl == 3u &&
	      scratch.r100_cp_last_fail == 15u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3030u,
	                mono32_16_ib[12]);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3018u,
	                mono32_16_ib[6] ^ 1u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 3u && scratch.r100_rbbm_guicntl == 3u &&
	      scratch.r100_cp_last_fail == 15u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3018u,
	                mono32_16_ib[6]);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x303cu,
	                mono32_16_ib[15] ^ 1u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 3u && scratch.r100_rbbm_guicntl == 3u &&
	      scratch.r100_cp_last_fail == 15u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x303cu,
	                mono32_16_ib[15]);
	scratch.r100_dp_dst_endian = 1u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 3u && scratch.r100_rbbm_guicntl == 3u &&
	      scratch.r100_cp_last_fail == 15u);
	scratch.r100_dp_dst_endian = 2u;
	mono32.accept = false;
	memset(mono32.bytes, 0xa5, sizeof(mono32.bytes));
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(mono32_submit[i]));
	CHECK(mono32.calls == 4u && scratch.r100_rbbm_guicntl == 3u &&
	      scratch.r100_cp_last_fail == 15u &&
	      scratch.r100_cp_completed == completed_before_mono32);
	for (unsigned i = 0; i < sizeof(mono32.bytes); ++i)
		CHECK(mono32.bytes[i] == 0xa5u);
	/* The following captured hidden-copy transaction was observed in GUI state
	 * 2; restore it explicitly rather than inheriting this rejection sentinel. */
	scratch.r100_rbbm_guicntl = 2u;

	/* BITBLT_MULTI copies one exact 32x19 state-2 subrectangle from the hidden
	 * HOSTDATA surface to visible VRAM, followed by a mandatory Type-2 NOP. Use
	 * asymmetric bytes to prove this boundary performs raw canonical copying. */
	MockR100HiddenCopy hidden_copy = {};
	hidden_copy.accept = true;
	hidden_copy.source[0] = 0x12u;
	hidden_copy.source[1] = 0x34u;
	hidden_copy.source[2] = 0xabu;
	hidden_copy.source[3] = 0xcdu;
	AtiRage128ProbeBindR100HiddenCopy32(
	    &scratch, mock_r100_hidden_copy32, &hidden_copy);
	static const uint32_t hidden_copy_ib[ATI_R100_CP_IB8_WORDS] = {
		0xc0059b00u, 0x52cc36f3u, 0x02207e44u, 0x0a200020u,
		0x005c006du, 0x025c006du, 0x00200013u, 0x80000000u
	};
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, hidden_copy_ib[i]);
	scratch.r100_rbbm_guicntl = 2u;
	scratch.r100_dp_src_endian = 2u;
	scratch.r100_dp_dst_endian = 2u;
	const uint64_t completed_before_hidden_copy = scratch.r100_cp_completed;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 1u && hidden_copy.destination[0] == 0x12u &&
	      hidden_copy.destination[1] == 0x34u &&
	      hidden_copy.destination[2] == 0xabu &&
	      hidden_copy.destination[3] == 0xcdu &&
	      scratch.r100_rbbm_guicntl == 2u &&
	      scratch.r100_cp_last_fail == 0u &&
	      scratch.r100_cp_completed == completed_before_hidden_copy);
	/* Surface 1 uses the second measured staging allocation. Isolate these
	 * submissions so a positive control proves it fires and the adjacent
	 * selector proves this allowance has not become a wildcard. */
	AtiRage128ProbeDevice alternate_copy_cp = scratch;
	MockR100HiddenCopy alternate_copy = {};
	alternate_copy.accept = true;
	AtiRage128ProbeBindR100HiddenCopy32(
	    &alternate_copy_cp, mock_r100_hidden_copy32, &alternate_copy);
	uint32_t alternate_copy_ib[ATI_R100_CP_IB8_WORDS];
	memcpy(alternate_copy_ib, hidden_copy_ib, sizeof(alternate_copy_ib));
	alternate_copy_ib[2] = 0x02207e84u;
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, alternate_copy_ib[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&alternate_copy_cp,
		    alternate_copy_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(alternate_copy.calls == 1u &&
	      alternate_copy.src_offset == 0x01fa1000u &&
	      alternate_copy_cp.r100_cp_last_fail == 0u);
	alternate_copy_ib[2] = 0x02207ec4u;
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, alternate_copy_ib[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&alternate_copy_cp,
		    alternate_copy_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(alternate_copy.calls == 2u &&
	      alternate_copy.src_offset == 0x01fb1000u &&
	      alternate_copy_cp.r100_cp_last_fail == 0u);
	/* Surface 3 is a measured producer, not yet a measured copy source. Preserve
	 * that behavioral boundary even though telemetry can now decode its address. */
	alternate_copy_ib[2] = 0x02207f04u;
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, alternate_copy_ib[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&alternate_copy_cp,
		    alternate_copy_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(alternate_copy.calls == 2u &&
	      alternate_copy_cp.r100_cp_last_fail == 15u);
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, hidden_copy_ib[i]);
	/* Further captured coordinates remain positives, but geometry is the
	 * documented command data; fixed surfaces and bounds are the authorization. */
	static const uint32_t hidden_copy_second_ib[ATI_R100_CP_IB8_WORDS] = {
		0xc0059b00u, 0x52cc36f3u, 0x02207e44u, 0x0a200020u,
		0x005c0000u, 0x025c0080u, 0x0020000du, 0x80000000u
	};
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, hidden_copy_second_ib[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 2u && scratch.r100_cp_last_fail == 0u &&
	      scratch.r100_cp_completed == completed_before_hidden_copy);
	/* The post-mono census adds a narrower in-bounds slice. */
	static const uint32_t hidden_copy_third_ib[ATI_R100_CP_IB8_WORDS] = {
		0xc0059b00u, 0x52cc36f3u, 0x02207e44u, 0x0a200020u,
		0x0062000du, 0x0262008du, 0x0013000du, 0x80000000u
	};
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, hidden_copy_third_ib[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 3u && scratch.r100_cp_last_fail == 0u &&
	      scratch.r100_cp_completed == completed_before_hidden_copy);
	/* Inclusive boundary positives prove rectangles ending exactly at both
	 * source and destination edges are legal command data. */
	static const uint32_t hidden_copy_corner_ib[ATI_R100_CP_IB8_WORDS] = {
		0xc0059b00u, 0x52cc36f3u, 0x02207e44u, 0x0a200020u,
		0x007f007fu, 0x027f01dfu, 0x00010001u, 0x80000000u
	};
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, hidden_copy_corner_ib[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 4u && hidden_copy.src_x == 127u &&
	      hidden_copy.src_y == 127u && hidden_copy.dst_x == 639u &&
	      hidden_copy.dst_y == 479u && hidden_copy.width == 1u &&
	      hidden_copy.height == 1u && scratch.r100_cp_last_fail == 0u);
	static const uint32_t hidden_copy_full_ib[ATI_R100_CP_IB8_WORDS] = {
		0xc0059b00u, 0x52cc36f3u, 0x02207e44u, 0x0a200020u,
		0x00000000u, 0x02000160u, 0x00800080u, 0x80000000u
	};
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, hidden_copy_full_ib[i]);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 5u && hidden_copy.width == 128u &&
	      hidden_copy.height == 128u && scratch.r100_cp_last_fail == 0u);

	/* RBBM_GUICNTL is not a BITBLT operand, but admitting state-0 consumers
	 * exposed staging bytes before their producer families were complete and
	 * visibly enlarged stale fragments. Keep 0/1/3 as pre-sink rejects until
	 * producer coverage proves the state-0 backing is initialized. */
	static const uint32_t hidden_copy_state0_ib[ATI_R100_CP_IB8_WORDS] = {
		0xc0059b00u, 0x52cc36f3u, 0x02207e44u, 0x0a200020u,
		0x004c007cu, 0x024c017cu, 0x00110004u, 0x80000000u
	};
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, hidden_copy_state0_ib[i]);
	scratch.r100_rbbm_guicntl = 0u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 5u && scratch.r100_rbbm_guicntl == 0u &&
	      scratch.r100_cp_last_fail == 15u);
	const uint32_t unmeasured_copy_states[] = { 1u, 3u };
	for (uint32_t unmeasured_state : unmeasured_copy_states) {
		scratch.r100_rbbm_guicntl = unmeasured_state;
		for (unsigned i = 0; i < 3u; ++i)
			AtiRage128ProbeWrite(&scratch,
			    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
			                           : ATI_RAGE128_PM4_FIFO_LO),
			    4, pci_bus32(hidden_clear_submit[i]));
		CHECK(hidden_copy.calls == 5u &&
		      scratch.r100_rbbm_guicntl == unmeasured_state &&
		      scratch.r100_cp_last_fail == 15u);
	}
	scratch.r100_rbbm_guicntl = 2u;

	/* A one-pixel source excursion and zero geometry are rejected pre-sink. */
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, hidden_copy_corner_ib[i]);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3010u,
	                0x007f007fu);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3018u,
	                0x00020001u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 5u && scratch.r100_cp_last_fail == 15u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3018u,
	                0x00000001u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 5u && scratch.r100_cp_last_fail == 15u);
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, hidden_copy_ib[i]);
	/* Fixed GUI, geometry/bounds, trailing NOP, latch, and sink failures all
	 * reject before another successful destination snapshot is observable. */
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3004u,
	                0x52cc36f2u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 5u && scratch.r100_cp_last_fail == 15u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3004u,
	                hidden_copy_ib[1]);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3018u,
	                0x00250013u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 5u && scratch.r100_cp_last_fail == 15u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x3018u,
	                hidden_copy_ib[6]);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x301cu, 0u);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 5u && scratch.r100_cp_last_fail == 15u);
	mock_write_le32(&scratch_memory, scratch_memory.base + 0x301cu,
	                hidden_copy_ib[7]);
	scratch.r100_dp_src_endian = 1u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 5u && scratch.r100_cp_last_fail == 15u);
	scratch.r100_dp_src_endian = 2u;
	AtiRage128ProbeDevice hidden_copy_null_cp = scratch;
	AtiRage128ProbeBindR100HiddenCopy32(&hidden_copy_null_cp, NULL, NULL);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&hidden_copy_null_cp,
		    hidden_copy_null_cp.base +
		        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(hidden_copy.calls == 5u && hidden_copy_null_cp.r100_cp_last_fail == 15u);
	hidden_copy.accept = false;
	scratch.r100_rbbm_guicntl = 0u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	/* State zero rejects before the refusing sink, so neither pixels nor the
	 * ambient GUI latch can publish the visually regressive consumer. */
	CHECK(hidden_copy.calls == 5u && scratch.r100_rbbm_guicntl == 0u &&
	      scratch.r100_cp_last_fail == 15u &&
	      scratch.r100_cp_completed == completed_before_hidden_copy);
	/* Corrected box hashes identify GUI0 as an input to the already exact
	 * size-20 restore grammar. Prove that one measured family succeeds, while
	 * adjacent GUI1 remains a pre-sink rejection rather than a general widening. */
	static const uint32_t copy20_gui0_ib[ATI_R100_CP_IB20_WORDS] = {
		0xc0119b00u, 0x52cc36f3u, 0x02207e44u, 0x0a200020u,
		0x00030018u, 0x00030018u, 0x007d0002u,
		0x00000018u, 0x00800018u, 0x00800002u,
		0x00000018u, 0x01000018u, 0x00800002u,
		0x00000018u, 0x01800018u, 0x00800002u,
		0x00000018u, 0x02000018u, 0x004b0002u,
		0x80000000u
	};
	for (unsigned i = 0; i < ATI_R100_CP_IB20_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, copy20_gui0_ib[i]);
	const uint32_t copy20_submit[] = {
		0x000101ceu, known_gpu, ATI_R100_CP_IB20_WORDS
	};
	AtiRage128ProbeDevice copy20_gui_cp = scratch;
	MockR100HiddenCopy copy20_gui_sink = {};
	copy20_gui_sink.accept = true;
	AtiRage128ProbeBindR100HiddenCopy32(
	    &copy20_gui_cp, mock_r100_hidden_copy32, &copy20_gui_sink);
	copy20_gui_cp.r100_rbbm_guicntl = 0u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&copy20_gui_cp,
		    copy20_gui_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                    : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(copy20_submit[i]));
	CHECK(copy20_gui_sink.calls == 5u &&
	      copy20_gui_cp.r100_cp_last_fail == 0u &&
	      copy20_gui_cp.r100_hidden_consumer20_completed[0] != 0u &&
	      copy20_gui_cp.r100_size20_event_total == 0u);
	/* The observer is explicitly gated. Once enabled, retain one accepted
	 * catalog family as a positive control beside the rejected neighbor. */
	AtiRage128ProbeSetR100FenceTimeline(&copy20_gui_cp, true);
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&copy20_gui_cp,
		    copy20_gui_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                    : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(copy20_submit[i]));
	CHECK(copy20_gui_sink.calls == 10u &&
	      copy20_gui_cp.r100_size20_event_total == 1u &&
	      copy20_gui_cp.r100_size20_events[0].decision == 2u &&
	      copy20_gui_cp.r100_size20_events[0].structural_valid == 1u &&
	      copy20_gui_cp.r100_size20_events[0].catalog_match == 1u &&
	      copy20_gui_cp.r100_size20_events[0].dst_x == 3u &&
	      copy20_gui_cp.r100_size20_events[0].dst_y == 24u &&
	      copy20_gui_cp.r100_size20_events[0].dst_width == 584u &&
	      copy20_gui_cp.r100_size20_events[0].dst_height == 2u);
	copy20_gui_cp.r100_rbbm_guicntl = 1u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&copy20_gui_cp,
		    copy20_gui_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                    : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(copy20_submit[i]));
	CHECK(copy20_gui_sink.calls == 10u &&
	      copy20_gui_cp.r100_cp_last_fail == 17u &&
	      copy20_gui_cp.r100_size20_event_total == 2u &&
	      copy20_gui_cp.r100_size20_reject_total == 1u &&
	      copy20_gui_cp.r100_size20_events[1].reasons ==
	          ATI_R100_SIZE20_REASON_GUI);
	/* Change only the common source/destination Y tuple. The packet remains a
	 * bounded five-strip copy but must report catalog miss and stay pre-sink. */
	for (unsigned i = 0; i < 5u; ++i) {
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + (4u + i * 3u) * 4u,
		    (copy20_gui0_ib[4u + i * 3u] & 0xffff0000u) | 16u);
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + (5u + i * 3u) * 4u,
		    (copy20_gui0_ib[5u + i * 3u] & 0xffff0000u) | 32u);
	}
	copy20_gui_cp.r100_rbbm_guicntl = 0u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&copy20_gui_cp,
		    copy20_gui_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                    : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(copy20_submit[i]));
	CHECK(copy20_gui_sink.calls == 10u &&
	      copy20_gui_cp.r100_size20_event_total == 3u &&
	      copy20_gui_cp.r100_size20_reject_total == 2u &&
	      copy20_gui_cp.r100_size20_events[2].structural_valid == 1u &&
	      copy20_gui_cp.r100_size20_events[2].catalog_match == 0u &&
	      copy20_gui_cp.r100_size20_events[2].reasons ==
	          ATI_R100_SIZE20_REASON_CATALOG);
	static char size20_stats[ATI_R100_SIZE20_TIMELINE_FORMAT_CAP];
	char size20_too_small[1];
	CHECK(!AtiRage128ProbeFormatR100Size20Timeline(
	          &copy20_gui_cp, size20_too_small, sizeof(size20_too_small)) &&
	      AtiRage128ProbeFormatR100Size20Timeline(
	          &copy20_gui_cp, size20_stats, sizeof(size20_stats)) &&
	      strstr(size20_stats, "total=3 retained=3 overwritten=0 rejects=2") &&
	      strstr(size20_stats, "/A/f0/r0000/") &&
	      strstr(size20_stats, "/R/f17/r0040/") &&
	      strstr(size20_stats, "/R/f17/r0400/") &&
	      strstr(size20_stats, "/v1/k0/src16+2/dst3,32+584x2/b0"));
	AtiRage128ProbeReset(&copy20_gui_cp);
	CHECK(copy20_gui_cp.r100_size20_event_total == 0u &&
	      copy20_gui_cp.r100_size20_reject_total == 0u &&
	      copy20_gui_cp.r100_size20_events[0].seq == 0u &&
	      !AtiRage128ProbeFormatR100Size20Timeline(
	          &copy20_gui_cp, size20_stats, sizeof(size20_stats)));
	for (unsigned i = 0; i < ATI_R100_CP_IB8_WORDS; ++i)
		mock_write_le32(&scratch_memory,
		    scratch_memory.base + 0x3000u + i * 4u, hidden_copy_ib[i]);
	/* Isolate the chronology from the shared fixture, then prove an accepted
	 * dispatch and its rejected GUI-state neighbor retain the real CP clock and
	 * decoded geometry. The remaining successes wrap the ring exactly once. */
	AtiRage128ProbeDevice copy8_ring = scratch;
	MockR100HiddenCopy copy8_sink = {};
	copy8_sink.accept = true;
	AtiRage128ProbeBindR100HiddenCopy32(
	    &copy8_ring, mock_r100_hidden_copy32, &copy8_sink);
	AtiRage128ProbeSetR100FenceTimeline(&copy8_ring, true);
	copy8_ring.r100_copy8_event_total = 0u;
	memset(copy8_ring.r100_copy8_events, 0,
	       sizeof(copy8_ring.r100_copy8_events));
	copy8_ring.r100_rbbm_guicntl = 2u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&copy8_ring,
		    copy8_ring.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	const uint64_t copy8_accept_seq = copy8_ring.r100_cp_launches;
	copy8_ring.r100_rbbm_guicntl = 0u;
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&copy8_ring,
		    copy8_ring.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(hidden_clear_submit[i]));
	const uint64_t copy8_reject_seq = copy8_ring.r100_cp_launches;
	CHECK(copy8_ring.r100_copy8_event_total == 2u &&
	      copy8_ring.r100_copy8_events[0].seq == copy8_accept_seq &&
	      copy8_ring.r100_copy8_events[0].decision == 2u &&
	      copy8_ring.r100_copy8_events[0].fail == 0u &&
	      copy8_ring.r100_copy8_events[0].surface == 0x02207e44u &&
	      copy8_ring.r100_copy8_events[0].src_x == 92u &&
	      copy8_ring.r100_copy8_events[0].src_y == 109u &&
	      copy8_ring.r100_copy8_events[0].dst_x == 604u &&
	      copy8_ring.r100_copy8_events[0].dst_y == 109u &&
	      copy8_ring.r100_copy8_events[0].width == 32u &&
	      copy8_ring.r100_copy8_events[0].height == 19u &&
	      copy8_ring.r100_copy8_events[1].seq == copy8_reject_seq &&
	      copy8_ring.r100_copy8_events[1].decision == 1u &&
	      copy8_ring.r100_copy8_events[1].guicntl == 0u &&
	      copy8_ring.r100_copy8_events[1].src_endian == 2u &&
	      copy8_ring.r100_copy8_events[1].dst_endian == 2u &&
	      copy8_ring.r100_copy8_events[1].fail == 15u &&
	      copy8_ring.r100_copy8_events[0].reasons == 0u &&
	      copy8_ring.r100_copy8_events[1].reasons ==
	          ATI_R100_COPY8_REASON_GUI &&
	      copy8_ring.r100_copy8_decision_total == 2u &&
	      copy8_ring.r100_copy8_decisions[0].decision == 2u &&
	      copy8_ring.r100_copy8_decisions[1].reasons ==
	          ATI_R100_COPY8_REASON_GUI &&
	      copy8_ring.r100_copy8_reject_total == 1u &&
	      copy8_ring.r100_copy8_rejects[0].seq == copy8_reject_seq &&
	      copy8_ring.r100_copy8_rejects[0].reasons ==
	          ATI_R100_COPY8_REASON_GUI);
	copy8_ring.r100_rbbm_guicntl = 2u;
	for (unsigned dispatch = 0; dispatch < 63u; ++dispatch)
		for (unsigned i = 0; i < 3u; ++i)
			AtiRage128ProbeWrite(&copy8_ring,
			    copy8_ring.base +
			        (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
			                : ATI_RAGE128_PM4_FIFO_LO),
			    4, pci_bus32(hidden_clear_submit[i]));
	CHECK(copy8_ring.r100_copy8_event_total == 65u &&
	      copy8_ring.r100_copy8_events[1].seq == copy8_reject_seq &&
	      copy8_ring.r100_copy8_events[1].decision == 1u &&
	      copy8_ring.r100_copy8_events[0].decision == 2u);
	char copy8_stats[16384];
	char copy8_oldest[160];
	snprintf(copy8_oldest, sizeof(copy8_oldest),
	         "r100_copy8=65/64/1 r100_copy8_events={%llu/1/02207e44/"
	         "g0/e22/f15/92,109>604,109+32x19",
	         (unsigned long long)copy8_reject_seq);
	CHECK(AtiRage128ProbeFormatStats(
	          &copy8_ring, copy8_stats, sizeof(copy8_stats)) &&
	      strstr(copy8_stats, copy8_oldest) != NULL);
	/* Keep the worst-case three-ring formatter off the test stack and exercise
	 * the same public capacity contract as the production teardown caller. */
	static char decision_stats[ATI_R100_DECISION_TIMELINE_FORMAT_CAP];
	char decision_too_small[1];
	CHECK(!AtiRage128ProbeFormatR100DecisionTimeline(
	          &copy8_ring, decision_too_small, sizeof(decision_too_small)));
	CHECK(AtiRage128ProbeFormatR100DecisionTimeline(
	          &copy8_ring, decision_stats, sizeof(decision_stats)) &&
	      strstr(decision_stats, "copy8_total=65 retained=65 overwritten=0") &&
	      strstr(decision_stats,
	             "copy8_reject_total=1 retained=1 overwritten=0") &&
	      strstr(decision_stats, "/A/d02207e44/g2/e22/r0000/") &&
	      strstr(decision_stats, "/R/d02207e44/g0/e22/r0100/") &&
	      strstr(decision_stats, "triplet_total=0 retained=0 overwritten=0"));
	/* Formatter coverage for the copy-stage geometry which the old ten-word
	 * prefix omitted. Direct fixture population isolates presentation from CP
	 * acceptance and proves descriptor-family overflow cannot hide an event. */
	copy8_ring.r100_triplet_event_total = 1u;
	copy8_ring.r100_triplet_family_overflow = 1u;
	copy8_ring.r100_triplet_events[0].tick = 77u;
	copy8_ring.r100_triplet_events[0].seq = 88u;
	copy8_ring.r100_triplet_events[0].descriptor = 0x00a07d5cu;
	copy8_ring.r100_triplet_events[0].kind = 4u;
	copy8_ring.r100_triplet_events[0].decision = 1u;
	copy8_ring.r100_triplet_events[0].fail = 10u;
	copy8_ring.r100_triplet_events[0].observed_stages = 7u;
	copy8_ring.r100_triplet_events[0].dst_x = 335u;
	copy8_ring.r100_triplet_events[0].dst_y = 68u;
	copy8_ring.r100_triplet_events[0].width = 32u;
	copy8_ring.r100_triplet_events[0].height = 32u;
	CHECK(AtiRage128ProbeFormatR100DecisionTimeline(
	          &copy8_ring, decision_stats, sizeof(decision_stats)) &&
	      strstr(decision_stats, "family_overflow=1") &&
	      strstr(decision_stats,
	             "77/88/CR/d00a07d5c/f10/o7/a0/dst335,68+32x32"));
	AtiRage128ProbeReset(&copy8_ring);
	CHECK(copy8_ring.r100_copy8_event_total == 0u &&
	      copy8_ring.r100_copy8_decision_total == 0u &&
	      copy8_ring.r100_copy8_reject_total == 0u &&
	      copy8_ring.r100_triplet_event_total == 0u &&
	      copy8_ring.r100_copy8_events[0].seq == 0u &&
	      copy8_ring.r100_copy8_events[63].decision == 0u &&
	      !AtiRage128ProbeFormatR100DecisionTimeline(
	          &copy8_ring, decision_stats, sizeof(decision_stats)));
	/* The hidden clear is a state-2 operation; the independent transparent blit
	 * below was captured under state 1. Restore its documented precondition so
	 * this shared fixture does not manufacture a production rejection. */
	scratch.r100_rbbm_guicntl = 1u;
	scratch.r100_dp_src_endian = 1u;
	scratch.r100_dp_dst_endian = 1u;

	/* RRG p. 3-178 and X.Org define comparator code 4 as source-equal. Use
	 * asymmetric colors to prove bit15-clear copies while bit15-set preserves
	 * the old destination, then verify packet success alone authors no fence. */
	MockR100TransBlt trans = {};
	trans.accept = true;
	trans.source[0] = 0x1234u;
	trans.source[1] = 0x9234u;
	trans.destination[0] = 0x5678u;
	trans.destination[1] = 0x6abcu;
	AtiRage128ProbeBindR100TransBlt15(
	    &scratch, mock_r100_trans_blt15, &trans);
	static const uint32_t trans_ib[14] = {
		0x00000573u, 0x80008000u, 0xc0089c00u, 0x42cc33f3u,
		0x00607fecu, 0x05200020u, 0x01000004u, 0x00000000u,
		0xffffffffu, 0x00000000u, 0x00130011u, 0x00200020u,
		0x00000570u, 0x00000000u
	};
	for (unsigned i = 0; i < 14u; ++i)
		mock_write_le32(&scratch_memory,
		                scratch_memory.base + 0x3000u + i * 4u, trans_ib[i]);
	const uint64_t completed_before_trans = scratch.r100_cp_completed;
	const uint32_t trans_submit[] = { 0x000101ceu, known_gpu, 14u };
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&scratch,
		    scratch.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                           : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(trans_submit[i]));
	CHECK(trans.calls == 1u && trans.destination[0] == 0x1234u &&
	      trans.destination[1] == 0x6abcu &&
	      scratch.r100_cp_last_fail == 0u &&
	      scratch.r100_cp_completed == completed_before_trans);

	/* CP_IB_BASE is an absolute address on the ARMQS path, while UniNorth's
	 * PTE table is relative to MC_AGP_LOCATION. Prove the exact R100 topology
	 * normalization reaches PTE 1; a generic GART bias would also move the
	 * already-working relative submissions above and is deliberately absent. */
	static AtiRage128ProbeDevice absolute_cp = {};
	MockGuestMemory absolute_memory = {};
	absolute_memory.base = 0x12000000u;
	AtiRage128ProbeInit(&absolute_cp);
	AtiRage128ProbeSetR100Identity(&absolute_cp, true);
	AtiRage128ProbeSetCoherentApertures(&absolute_cp, true);
	AtiRage128ProbeBindR100CP(&absolute_cp, true, mock_read_le32,
	                          &absolute_memory, mock_gart_base,
	                          &absolute_memory, NULL, NULL, NULL, NULL,
	                          NULL, NULL);
	mock_write_le32(&absolute_memory, absolute_memory.base + 4u,
	                (absolute_memory.base + 0x1000u) | 1u);
	mock_write_le32(&absolute_memory, absolute_memory.base + 0x1000u,
	                0x000005c5u);
	mock_write_le32(&absolute_memory, absolute_memory.base + 0x1004u,
	                0x00000005u);
	mock_write_le32(&absolute_memory, absolute_memory.base + 0x1008u,
	                0x000005c8u);
	mock_write_le32(&absolute_memory, absolute_memory.base + 0x100cu,
	                0x00070000u);
	const uint32_t absolute_submit[] = {
		0x000101ceu, PCI_ATI_R100_AGP_BASE + 0x1000u, 4u
	};
	for (unsigned i = 0; i < 3u; ++i)
		AtiRage128ProbeWrite(&absolute_cp,
		    absolute_cp.base + (i & 1u ? ATI_RAGE128_PM4_FIFO_HI
		                                : ATI_RAGE128_PM4_FIFO_LO),
		    4, pci_bus32(absolute_submit[i]));
	CHECK(absolute_cp.r100_cp_launches == 1u &&
	      absolute_cp.r100_cp_failures == 0u &&
	      absolute_cp.r100_cp_launch_trace_run_gpu[0][0] == 0x00001000u &&
	      absolute_cp.r100_cp_launch_trace_run_pte[0][0] ==
	          ((absolute_memory.base + 0x1000u) | 1u));

	/* Texture provenance retains descriptors and canonical hashes, never payload.
	 * Prove a nonzero tiled HOSTDATA upload reads back identically through both
	 * the upload layout and the selected texture-surface addressing contract. */
	uint8_t provenance_vram[4096] = {};
	const uint32_t provenance_raster[8] = {
		0x00020001u, 0x00040003u, 0x00060005u, 0x00080007u,
		0x000a0009u, 0x000c000bu, 0x000e000du, 0x0010000fu
	};
	const uint32_t provenance_upload_descriptor = 0x80200000u;
	AtiRage128TextureWordCensus provenance_source = {};
	AtiRage128TextureWordCensus provenance_readback = {};
	AtiRage128TextureWordCensus provenance_surface = {};
	AtiRage128TextureUploadDescriptor provenance_descriptor = {};
	CHECK(AtiRage128UploadHostdata16(provenance_vram,
	          sizeof(provenance_vram), provenance_upload_descriptor, 8u, 2u,
	          provenance_raster, 8u, false) &&
	      AtiRage128CensusHostdata16(provenance_raster, 8u, 16u, false,
	          &provenance_source) &&
	      AtiRage128DecodeHostdata16Descriptor(provenance_upload_descriptor,
	          8u, 2u, &provenance_descriptor) &&
	      AtiRage128CensusUploadSurface16(provenance_vram,
	          sizeof(provenance_vram), &provenance_descriptor, 8u, 2u,
	          &provenance_readback) &&
	      provenance_source.nonzero16 == 16u &&
	      provenance_readback.oob16 == 0u &&
	      provenance_source.hash == provenance_readback.hash &&
	      provenance_source.nonzero16 == provenance_readback.nonzero16);
	/* Texture offset mode 3 is the tiled physical layout selected by the Ps
	 * sampler. Its whole-map census must agree independently of sampled S/T. */
	CHECK(AtiRage128CensusTextureSurface16(provenance_vram,
	          sizeof(provenance_vram), 0xc0000000u, 8u, 8u, 2u,
	          &provenance_surface) &&
	      provenance_surface.oob16 == 0u &&
	      provenance_surface.nonzero16 == 16u &&
	      provenance_surface.hash == provenance_source.hash);
	uint32_t provenance_raw = 0u;
	CHECK(AtiRage128ReadTextureRaw(provenance_vram,
	          sizeof(provenance_vram), 0u, 2u, &provenance_raw) &&
	      provenance_raw == 1u &&
	      AtiRage128LerpRGBA(0xff000000u, 0xffffffffu, 0.5f) ==
	          0xff808080u);

	/* Apple Ps splits one 256x128 tiled producer into 256x126 and 256x2
	 * HOSTDATA packets. Saturate generic samples first, then prove the reserved
	 * observer streams setup and payload census without calling the upload sink. */
	static AtiRage128ProbeDevice large_hostdata = {};
	static LargeMockGuestMemory large_hostdata_memory = {};
	static MockHostData large_hostdata_sink = {};
	large_hostdata_memory.base = 0x19000000u;
	const uint32_t large_hostdata_gpu = 0x00010000u;
	const uint32_t large_hostdata_phys = large_hostdata_memory.base + 0x4000u;
	AtiRage128ProbeInit(&large_hostdata);
	AtiRage128ProbeBindPM4Observer(&large_hostdata, true, large_mock_read_le32,
	                              &large_hostdata_memory, NULL, NULL);
	AtiRage128ProbeBindPM42D(&large_hostdata, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32, &large_hostdata_sink);
	for (unsigned page = 0u; page < 16u; ++page)
		large_mock_write_le32(&large_hostdata_memory,
		    large_hostdata_memory.base +
		        ((large_hostdata_gpu >> 12u) + page) * 4u,
		    (large_hostdata_phys + page * 0x1000u) | 1u);
	AtiRage128ProbeWrite(&large_hostdata,
	                     large_hostdata.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(large_hostdata_memory.base));
	auto submit_large_hostdata = [&](uint32_t words) {
		AtiRage128ProbeWrite(&large_hostdata,
		                     large_hostdata.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&large_hostdata,
		                     large_hostdata.base + ATI_RAGE128_PM4_FIFO_HI,
		                     4, pci_bus32(large_hostdata_gpu));
		AtiRage128ProbeWrite(&large_hostdata,
		                     large_hostdata.base + ATI_RAGE128_PM4_FIFO_LO,
		                     4, pci_bus32(words));
	};
	for (uint32_t words = 2u; words <= 16u; words += 2u) {
		large_mock_write_le32(&large_hostdata_memory, large_hostdata_phys,
		    0xc0009400u | ((words - 2u) << 16u));
		for (uint32_t i = 1u; i < words; ++i)
			large_mock_write_le32(&large_hostdata_memory,
			    large_hostdata_phys + i * 4u, 0u);
		submit_large_hostdata(words);
	}
	CHECK(large_hostdata.pm4_hostdata94_general_sample_count == 8u &&
	      large_hostdata.pm4_hostdata94_general_overflow == 0u);
	auto write_large_family = [&](uint32_t words, uint32_t y, uint32_t height,
	                              uint32_t nonzero_word,
	                              uint32_t descriptor = 0x84015090u) {
		for (uint32_t i = 0u; i < words; ++i)
			large_mock_write_le32(&large_hostdata_memory,
			    large_hostdata_phys + i * 4u, 0u);
		const uint32_t payload_words = 256u * height / 2u;
		const uint32_t prefix[10] = {
		    0xc0009400u | ((words - 2u) << 16u),
		    0x53cc33fau, descriptor, 0u, 0x08000800u,
		    0u, 0u, y << 16u, (height << 16u) | 256u, payload_words
		};
		for (unsigned i = 0u; i < 10u; ++i)
			large_mock_write_le32(&large_hostdata_memory,
			    large_hostdata_phys + i * 4u, prefix[i]);
		if (nonzero_word != 0u)
			large_mock_write_le32(&large_hostdata_memory,
			    large_hostdata_phys + 10u * 4u, nonzero_word);
		submit_large_hostdata(words);
	};
	auto expected_payload_hash = [](uint32_t words, uint32_t first) {
		uint64_t hash = UINT64_C(14695981039346656037);
		for (uint32_t i = 0u; i < words; ++i) {
			const uint32_t value = i == 0u ? first : 0u;
			for (unsigned shift = 0u; shift < 32u; shift += 8u) {
				hash ^= (uint8_t)(value >> shift);
				hash *= UINT64_C(1099511628211);
			}
		}
		return hash;
	};
	write_large_family(16138u, 0u, 126u, 0u);
	write_large_family(266u, 126u, 2u, 0u);
	write_large_family(266u, 126u, 2u, 0x01020304u);
	CHECK(large_hostdata.pm4_hostdata94_large_total == 3u &&
	      large_hostdata.pm4_hostdata94_large_overwritten == 0u &&
	      large_hostdata_sink.calls == 0u);
	const AtiRage128PM4HostdataLayoutSample &large_sample =
	    large_hostdata.pm4_hostdata94_large_samples[0];
	const AtiRage128PM4HostdataLayoutSample &tail_sample =
	    large_hostdata.pm4_hostdata94_large_samples[1];
	const AtiRage128PM4HostdataLayoutSample &nonzero_tail_sample =
	    large_hostdata.pm4_hostdata94_large_samples[2];
	AtiRage128TextureUploadDescriptor expected_large_descriptor = {};
	CHECK(AtiRage128DecodeHostdata16Descriptor(
	          0x84015090u, 256u, 126u, &expected_large_descriptor));
	uint64_t tail_min = UINT64_MAX, tail_max = 0u;
	for (uint32_t y = 126u; y < 128u; ++y) {
		for (uint32_t x = 0u; x < 256u; ++x) {
			const uint64_t relative =
			    AtiRage128TiledByteOffset(512u, x * 2u, y);
			if (relative < tail_min) tail_min = relative;
			if (relative > tail_max) tail_max = relative;
		}
	}
	CHECK(large_sample.packet_words == 16138u && large_sample.setup_valid &&
	      large_sample.descriptor == 0x84015090u &&
	      large_sample.predicted_base == 0x002a1200u &&
	      large_sample.predicted_pitch == 256u && large_sample.tiled == 1u &&
	      large_sample.predicted_x == 0u && large_sample.predicted_y == 0u &&
	      large_sample.predicted_width == 256u &&
	      large_sample.predicted_height == 126u &&
	      large_sample.predicted_extent_begin ==
	          expected_large_descriptor.extent_begin &&
	      large_sample.predicted_extent_end ==
	          expected_large_descriptor.extent_end &&
	      large_sample.payload[0] == 0x53cc33fau &&
	      large_sample.payload[1] == 0x84015090u &&
	      large_sample.payload[6] == 0u &&
	      large_sample.payload[7] == 0x007e0100u &&
	      large_sample.payload[8] == 16128u &&
	      large_sample.payload_words_read == 16128u &&
	      large_sample.payload_read_failures == 0u &&
	      large_sample.payload_nonzero == 0u &&
	      large_sample.payload_hash == expected_payload_hash(16128u, 0u));
	CHECK(tail_sample.packet_words == 266u && tail_sample.setup_valid &&
	      tail_sample.predicted_y == 126u && tail_sample.predicted_height == 2u &&
	      tail_sample.payload_words_read == 256u &&
	      tail_sample.payload_nonzero == 0u &&
	      tail_sample.predicted_extent_begin == 0x002a1200u + tail_min &&
	      tail_sample.predicted_extent_end == 0x002a1200u + tail_max + 2u &&
	      tail_sample.payload_hash == expected_payload_hash(256u, 0u));
	CHECK(nonzero_tail_sample.payload_words_read == 256u &&
	      nonzero_tail_sample.payload_nonzero == 1u &&
	      nonzero_tail_sample.payload_hash ==
	          expected_payload_hash(256u, 0x01020304u) &&
	      nonzero_tail_sample.payload_hash != tail_sample.payload_hash);
	/* A nearby size remains generic, and repeated exact tails rotate only the
	 * bounded large ledger; neither fact may manufacture an upload callback. */
	write_large_family(268u, 126u, 2u, 0u);
	CHECK(large_hostdata.pm4_hostdata94_large_total == 3u);
	for (unsigned i = 0u; i < 7u; ++i)
		write_large_family(266u, 126u, 2u, 0u);
	CHECK(large_hostdata.pm4_hostdata94_large_total == 10u &&
	      large_hostdata.pm4_hostdata94_large_overwritten == 2u &&
	      large_hostdata.pm4_hostdata94_large_total ==
	          ATI_RAGE128_PM4_HOSTDATA_LARGE_SAMPLES +
	              large_hostdata.pm4_hostdata94_large_overwritten &&
	      large_hostdata_sink.calls == 0u &&
	      large_hostdata.pm4_2d_hostdata_accepted == 0u);
	CHECK(AtiRage128ProbeFormatStats(&large_hostdata, ring_stats,
	                                 sizeof(ring_stats)) &&
	      strstr(ring_stats, "large:{t10/keep8/show4/over2/c1/samples:[") != NULL &&
	      strstr(ring_stats, "/w266/vfff/setup1/g53cc33fa/d84015090/") != NULL &&
	      strstr(ring_stats, "/base002a1200/p256/t1/rect0,126+256x2/") != NULL &&
	      strstr(ring_stats, "/payload") != NULL);

	/* Length 522 is overloaded: 32x32 linear is already executable, while the
	 * tiled 256x4 rows at y=252 complete Apple's larger producer. The reserved
	 * observer must survive generic saturation without weakening that admission. */
	large_mock_write_le32(&large_hostdata_memory, large_hostdata_phys,
	                      ATI_RAGE128_DP_DATATYPE / 4u);
	large_mock_write_le32(&large_hostdata_memory, large_hostdata_phys + 4u,
	                      ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_large_hostdata(2u);
	CHECK(large_hostdata.pm4_dp_datatype_valid &&
	      large_hostdata.pm4_dp_datatype_provenance ==
	          ATI_RAGE128_DP_DATATYPE_TYPE0);
	const uint64_t tail522_rect_reject_before =
	    large_hostdata.pm4_hostdata32_reject_reason[
	        ATI_RAGE128_HOSTDATA32_REJECT_RECT];
	write_large_family(522u, 252u, 4u, 0u, 0x84015090u);
	write_large_family(522u, 252u, 4u, 0x01020304u, 0x84014068u);
	CHECK(large_hostdata.pm4_hostdata94_tail522_total == 2u &&
	      large_hostdata.pm4_hostdata94_tail522_overwritten == 0u &&
	      large_hostdata.pm4_hostdata32_reject_reason[
	          ATI_RAGE128_HOSTDATA32_REJECT_RECT] ==
	          tail522_rect_reject_before + 2u &&
	      large_hostdata_sink.calls == 0u);
	const AtiRage128PM4HostdataLayoutSample &tail522_zero =
	    large_hostdata.pm4_hostdata94_tail522_samples[0];
	const AtiRage128PM4HostdataLayoutSample &tail522_nonzero =
	    large_hostdata.pm4_hostdata94_tail522_samples[1];
	uint64_t tail522_min = UINT64_MAX, tail522_max = 0u;
	for (uint32_t y = 252u; y < 256u; ++y) {
		for (uint32_t x = 0u; x < 256u; ++x) {
			const uint64_t relative =
			    AtiRage128TiledByteOffset(512u, x * 2u, y);
			if (relative < tail522_min) tail522_min = relative;
			if (relative > tail522_max) tail522_max = relative;
		}
	}
	CHECK(tail522_zero.packet_words == 522u && tail522_zero.setup_valid &&
	      !tail522_zero.candidate && tail522_zero.descriptor == 0x84015090u &&
	      tail522_zero.predicted_base == 0x002a1200u &&
	      tail522_zero.predicted_pitch == 256u && tail522_zero.tiled == 1u &&
	      tail522_zero.predicted_x == 0u && tail522_zero.predicted_y == 252u &&
	      tail522_zero.predicted_width == 256u &&
	      tail522_zero.predicted_height == 4u &&
	      tail522_zero.raster_word_count == 512u &&
	      tail522_zero.payload_words_read == 512u &&
	      tail522_zero.payload_nonzero == 0u &&
	      tail522_zero.payload_hash == expected_payload_hash(512u, 0u) &&
	      tail522_zero.predicted_extent_begin ==
	          0x002a1200u + tail522_min &&
	      tail522_zero.predicted_extent_end ==
	          0x002a1200u + tail522_max + 2u);
	CHECK(tail522_nonzero.descriptor == 0x84014068u &&
	      tail522_nonzero.predicted_base == 0x00280d00u &&
	      tail522_nonzero.payload_nonzero == 1u &&
	      tail522_nonzero.payload_hash ==
	          expected_payload_hash(512u, 0x01020304u) &&
	      tail522_nonzero.payload_hash != tail522_zero.payload_hash);
	/* With exactly the two authentic tail observations, compact output must show
	 * both rather than using the display cap as another silent evidence drop. */
	CHECK(AtiRage128ProbeFormatStats(&large_hostdata, ring_stats,
	                                 sizeof(ring_stats)) &&
	      strstr(ring_stats,
	          "tail522:{t2/keep2/show2/over0/c1/samples:[") != NULL &&
	      strstr(ring_stats, "/d84015090/") != NULL &&
	      strstr(ring_stats, "/d84014068/") != NULL);
	/* Nearby geometry remains an ordinary reject and cannot enter the reserved
	 * family merely because its packet length and payload count are identical. */
	write_large_family(522u, 248u, 4u, 0u, 0x84015090u);
	CHECK(large_hostdata.pm4_hostdata94_tail522_total == 2u);
	for (unsigned i = 0u; i < 3u; ++i)
		write_large_family(522u, 252u, 4u, 0u,
		    0x84015090u - (i + 1u) * 8u);
	CHECK(large_hostdata.pm4_hostdata94_tail522_total == 5u &&
	      large_hostdata.pm4_hostdata94_tail522_overwritten == 1u &&
	      large_hostdata.pm4_hostdata94_tail522_total ==
	          ATI_RAGE128_PM4_HOSTDATA_TAIL522_SAMPLES +
	              large_hostdata.pm4_hostdata94_tail522_overwritten);
	/* Re-submit the established linear c208 tuple. It must still use the
	 * candidate/admission path and must never appear in the tiled-tail ring. */
	for (uint32_t i = 0u; i < 522u; ++i)
		large_mock_write_le32(&large_hostdata_memory,
		    large_hostdata_phys + i * 4u, 0u);
	const uint32_t c208_control_prefix[10] = {
	    0xc2089400u, 0x53cc33fau, 0x00815f78u, 0u, 0x08000800u,
	    0u, 0u, 0u, 0x00200020u, 512u
	};
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&large_hostdata_memory,
		    large_hostdata_phys + i * 4u, c208_control_prefix[i]);
	submit_large_hostdata(522u);
	CHECK(large_hostdata.pm4_hostdata94_tail522_total == 5u &&
	      large_hostdata.pm4_hostdata94_candidate_total == 1u &&
	      large_hostdata.pm4_hostdata94_candidate_sample_count == 1u &&
	      large_hostdata.pm4_hostdata32_accepted == 1u &&
	      large_hostdata_sink.calls == 1u &&
	      large_hostdata_sink.producer_kind ==
	          ATI_RAGE128_HOSTDATA_PRODUCER_REGULAR);
	CHECK(AtiRage128ProbeFormatStats(&large_hostdata, ring_stats,
	                                 sizeof(ring_stats)) &&
	      strstr(ring_stats, "tail522:{t5/keep4/show2/over1/c1/samples:[") != NULL &&
	      strstr(ring_stats, "/w522/vfff/setup1/g53cc33fa/") != NULL &&
	      strstr(ring_stats, "/p256/t1/rect0,252+256x4/") != NULL &&
	      strstr(ring_stats, "/payload") != NULL);

	/* Execution remains separately gated. Tile, pitch, bounds, and chronology
	 * controls cannot borrow retained state, while both allocator-selected bases
	 * reach the callback with distinct producer identities. */
	AtiRage128ProbeReset(&large_hostdata);
	AtiRage128ProbeBindPM4Observer(&large_hostdata, true,
	                              large_mock_read_le32,
	                              &large_hostdata_memory, NULL, NULL);
	AtiRage128ProbeBindPM42D(&large_hostdata, true, NULL, NULL, NULL, NULL,
	                        mock_hostdata32, &large_hostdata_sink);
	AtiRage128ProbeSetLargeHostdataExecution(&large_hostdata, true);
	large_hostdata_sink = {};
	AtiRage128ProbeWrite(&large_hostdata,
	                     large_hostdata.base + ATI_RAGE128_PCI_GART_PAGE,
	                     4, pci_bus32(large_hostdata_memory.base));
	/* Authentic Ps supplies endian state through a Type-0 packet. Direct MMIO
	 * would leave MMIO provenance and correctly fail the executor's state gate. */
	large_mock_write_le32(&large_hostdata_memory, large_hostdata_phys,
	                      ATI_RAGE128_DP_DATATYPE / 4u);
	large_mock_write_le32(&large_hostdata_memory, large_hostdata_phys + 4u,
	                      ATI_RAGE128_HOST_BIG_ENDIAN_EN);
	submit_large_hostdata(2u);
	CHECK(large_hostdata.pm4_dp_datatype_valid &&
	      large_hostdata.pm4_dp_datatype == ATI_RAGE128_HOST_BIG_ENDIAN_EN &&
	      large_hostdata.pm4_dp_datatype_provenance ==
	          ATI_RAGE128_DP_DATATYPE_TYPE0);
	write_large_family(266u, 126u, 2u, 0x01020304u);
	CHECK(large_hostdata_sink.calls == 0u);
	write_large_family(16138u, 0u, 126u, 0x11223344u, 0x04015090u);
	write_large_family(16138u, 0u, 126u, 0x11223344u, 0x84215090u);
	write_large_family(16138u, 0u, 126u, 0x11223344u, 0x840ffc00u);
	CHECK(large_hostdata_sink.calls == 0u &&
	      !large_hostdata.pm4_large_hostdata_body_pending);
	write_large_family(16138u, 0u, 126u, 0x11223344u);
	CHECK(large_hostdata_sink.calls == 1u &&
	      large_hostdata_sink.producer_kind ==
	          ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_BODY_EXPERIMENT);
	const uint32_t large_split_primitive[4] = {
		0xc0022500u, ATI_RAGE128_681_VC_FORMAT_ALPHA_ST,
		ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING, 0u
	};
	for (unsigned i = 0u; i < 4u; ++i)
		large_mock_write_le32(&large_hostdata_memory,
		    large_hostdata_phys + i * 4u, large_split_primitive[i]);
	submit_large_hostdata(4u);
	CHECK(!large_hostdata.pm4_large_hostdata_body_pending);
	write_large_family(266u, 126u, 2u, 0x01020304u);
	CHECK(large_hostdata_sink.calls == 1u);
	write_large_family(16138u, 0u, 126u, 0x11223344u);
	write_large_family(266u, 126u, 2u, 0x01020304u);
	CHECK(large_hostdata_sink.calls == 3u &&
	      large_hostdata_sink.producer_kind ==
	          ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_TAIL_EXPERIMENT &&
	      !large_hostdata.pm4_large_hostdata_body_pending);
	/* A second authentic run relocated the same exact pair to 0x270a00. The
	 * descriptor must remain identical across its body and tail. */
	write_large_family(16138u, 0u, 126u, 0x11223344u, 0x84013850u);
	write_large_family(266u, 126u, 2u, 0x01020304u, 0x84015090u);
	CHECK(large_hostdata_sink.calls == 4u &&
	      !large_hostdata.pm4_large_hostdata_body_pending);
	write_large_family(16138u, 0u, 126u, 0x11223344u, 0x84013850u);
	write_large_family(266u, 126u, 2u, 0x01020304u, 0x84013850u);
	CHECK(large_hostdata_sink.calls == 6u &&
	      large_hostdata_sink.dst_pitch_offset == 0x84013850u &&
	      large_hostdata_sink.producer_kind ==
	          ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_TAIL_EXPERIMENT &&
	      !large_hostdata.pm4_large_hostdata_body_pending);

	/* Apple's larger surface is exactly 126+126+4 rows. A tail without both
	 * bodies, a changed descriptor, or a primitive boundary cannot complete it. */
	write_large_family(522u, 252u, 4u, 0x01020304u, 0x84013850u);
	CHECK(large_hostdata_sink.calls == 6u);
	write_large_family(16138u, 0u, 126u, 0x11223344u, 0x84013850u);
	write_large_family(522u, 252u, 4u, 0x01020304u, 0x84013850u);
	CHECK(large_hostdata_sink.calls == 7u &&
	      !large_hostdata.pm4_large_hostdata_body_pending);
	write_large_family(16138u, 0u, 126u, 0x11223344u, 0x84013850u);
	write_large_family(16138u, 126u, 126u, 0x55667788u, 0x84015090u);
	CHECK(large_hostdata_sink.calls == 8u &&
	      !large_hostdata.pm4_large_hostdata_body_pending);
	write_large_family(16138u, 0u, 126u, 0x11223344u, 0x84013850u);
	for (unsigned i = 0u; i < 4u; ++i)
		large_mock_write_le32(&large_hostdata_memory,
		    large_hostdata_phys + i * 4u, large_split_primitive[i]);
	submit_large_hostdata(4u);
	write_large_family(16138u, 126u, 126u, 0x55667788u, 0x84013850u);
	write_large_family(522u, 252u, 4u, 0x01020304u, 0x84013850u);
	CHECK(large_hostdata_sink.calls == 9u &&
	      !large_hostdata.pm4_large_hostdata_body_pending);
	write_large_family(16138u, 0u, 126u, 0x11223344u, 0x84013850u);
	write_large_family(16138u, 126u, 126u, 0x55667788u, 0x84013850u);
	CHECK(large_hostdata_sink.calls == 11u &&
	      large_hostdata_sink.producer_kind ==
	          ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_BODY_EXPERIMENT);
	write_large_family(522u, 252u, 4u, 0x01020304u, 0x84013850u);
	CHECK(large_hostdata_sink.calls == 12u &&
	      large_hostdata_sink.producer_kind ==
	          ATI_RAGE128_HOSTDATA_PRODUCER_LARGE_256_TAIL_EXPERIMENT &&
	      large_hostdata.pm4_large_hostdata_rows == 256u &&
	      large_hostdata.pm4_large_hostdata_source_words16 == 256u * 256u &&
	      !large_hostdata.pm4_large_hostdata_body_pending);

	/* The same 522-word length still decodes as the established linear 32x32
	 * upload under the gate; tiled-tail support must not steal c208 packets. */
	for (uint32_t i = 0u; i < 522u; ++i)
		large_mock_write_le32(&large_hostdata_memory,
		    large_hostdata_phys + i * 4u, 0u);
	for (unsigned i = 0u; i < 10u; ++i)
		large_mock_write_le32(&large_hostdata_memory,
		    large_hostdata_phys + i * 4u, c208_control_prefix[i]);
	submit_large_hostdata(522u);
	CHECK(large_hostdata_sink.calls == 13u &&
	      large_hostdata_sink.producer_kind ==
	          ATI_RAGE128_HOSTDATA_PRODUCER_REGULAR);

	/* The rectangle helper must place the row-major tail through the exact same
	 * mode-3 transform used by the sampler, with one 16-bit endian swap. */
	static uint8_t large_tiled_vram[0x002b1200] = {};
	static uint32_t large_body_raster[16128] = {};
	static uint32_t large_tail_raster[256] = {};
	large_body_raster[0] = 0x11223344u;
	large_body_raster[16127] = 0x55667788u;
	large_tail_raster[0] = 0x01020304u;
	large_tail_raster[255] = 0xa1b2c3d4u;
	CHECK(AtiRage128UploadHostdata16Rect(large_tiled_vram,
	          sizeof(large_tiled_vram), 0x84015090u, 0u, 0u, 256u, 126u,
	          large_body_raster, 16128u, true));
	CHECK(AtiRage128UploadHostdata16Rect(large_tiled_vram,
	          sizeof(large_tiled_vram), 0x84015090u, 0u, 126u, 256u, 2u,
	          large_tail_raster, 256u, true));
	uint64_t large_tail_address = 0u;
	CHECK(AtiRage128TextureByteAddress(0xc02a1200u, 256u, 2u, 255u,
	          127u, &large_tail_address) &&
	      large_tiled_vram[large_tail_address] == 0xa1u &&
	      large_tiled_vram[large_tail_address + 1u] == 0xb2u);
	CHECK(!AtiRage128UploadHostdata16Rect(large_tiled_vram,
	          sizeof(large_tiled_vram), 0x84015090u, 1u, 126u, 256u, 2u,
	          large_tail_raster, 256u, true));

	/* The newest upload overall is not necessarily the upload covering a mip.
	 * Select the older covering record after a newer disjoint record, then wrap
	 * it out of a two-entry ring and prove the same address becomes no-join. */
	AtiRage128TextureUploadHistoryRecord provenance_history[2] = {};
	uint64_t provenance_total = 0u, provenance_overwritten = 0u;
	AtiRage128TextureUploadHistoryRecord provenance_record = {};
	provenance_record.extent_begin = 0x100u;
	provenance_record.extent_end = 0x120u;
	provenance_record.source_hash = 1u;
	provenance_record.producer_seq = 101u;
	provenance_record.producer_kind =
	    ATI_RAGE128_HOSTDATA_PRODUCER_LOWER_138_EXPERIMENT;
	AtiRage128StoreTextureUpload(provenance_history, 2u,
	    &provenance_total, &provenance_overwritten, provenance_record);
	provenance_record.extent_begin = 0x200u;
	provenance_record.extent_end = 0x220u;
	provenance_record.source_hash = 2u;
	provenance_record.producer_seq = 202u;
	provenance_record.producer_kind = ATI_RAGE128_HOSTDATA_PRODUCER_REGULAR;
	AtiRage128StoreTextureUpload(provenance_history, 2u,
	    &provenance_total, &provenance_overwritten, provenance_record);
	const AtiRage128TextureUploadHistoryRecord *provenance_join =
	    AtiRage128FindNewestCoveringUpload(provenance_history, 2u,
	        0x108u, 2u);
	CHECK(provenance_join != NULL && provenance_join->seq == 1u &&
	      provenance_join->source_hash == 1u &&
	      provenance_join->producer_seq == 101u &&
	      provenance_join->producer_kind ==
	          ATI_RAGE128_HOSTDATA_PRODUCER_LOWER_138_EXPERIMENT &&
	      provenance_total == 2u &&
	      provenance_overwritten == 0u);
	/* A newer overlapping regular write must win. Otherwise a later authentic
	 * tap could be falsely attributed to the successful lower experiment. */
	provenance_record.extent_begin = 0x108u;
	provenance_record.extent_end = 0x118u;
	provenance_record.source_hash = 3u;
	provenance_record.producer_seq = 303u;
	AtiRage128StoreTextureUpload(provenance_history, 2u,
	    &provenance_total, &provenance_overwritten, provenance_record);
	provenance_join = AtiRage128FindNewestCoveringUpload(
	    provenance_history, 2u, 0x108u, 2u);
	CHECK(provenance_join != NULL && provenance_join->seq == 3u &&
	      provenance_join->producer_seq == 303u &&
	      provenance_join->producer_kind == ATI_RAGE128_HOSTDATA_PRODUCER_REGULAR);
	provenance_record.extent_begin = 0x300u;
	provenance_record.extent_end = 0x320u;
	provenance_record.source_hash = 4u;
	AtiRage128StoreTextureUpload(provenance_history, 2u,
	    &provenance_total, &provenance_overwritten, provenance_record);
	provenance_record.extent_begin = 0x400u;
	provenance_record.extent_end = 0x420u;
	provenance_record.source_hash = 5u;
	AtiRage128StoreTextureUpload(provenance_history, 2u,
	    &provenance_total, &provenance_overwritten, provenance_record);
	CHECK(provenance_total == 5u && provenance_overwritten == 3u &&
	      AtiRage128FindNewestCoveringUpload(provenance_history, 2u,
	          0x108u, 2u) == NULL);

	/* The production callback uses this device-thread ledger. Inject every
	 * stable reason and rotate mutation classes without touching the sentinel;
	 * this is a firing positive control, not forged runtime telemetry. */
	AtiRage128PrimSinkLedger sink_ledger = {};
	uint32_t reject_sentinel = 0x12345678u;
	for (unsigned reason = 0u; reason < ATI_RAGE128_PRIM_SINK_REASONS; ++reason) {
		bool first = false;
		CHECK(!AtiRage128PrimSinkReject(
		          &sink_ledger, reason, reason & 3u, &first) && first &&
		      sink_ledger.calls == reason + 1u &&
		      sink_ledger.reason[reason] == 1u &&
		      sink_ledger.mutation[reason][reason & 3u] == 1u &&
		      reject_sentinel == 0x12345678u);
	}
	AtiRage128PrimSinkAccept(&sink_ledger);
	CHECK(sink_ledger.calls == ATI_RAGE128_PRIM_SINK_REASONS + 1u &&
	      sink_ledger.accepted == 1u &&
	      sink_ledger.rejected == ATI_RAGE128_PRIM_SINK_REASONS &&
	      sink_ledger.first_reason_mask == 0x3fffu &&
	      AtiRage128PrimSinkConserves(&sink_ledger));

	/* Presentation joins to the descriptor committed by the successful 3D
	 * sink, not the former fixed 0x0a036200 address. A controllable host clock
	 * makes the one-second arm deterministic without sleeping in this test. */
	static AtiRage128ProbeDevice presentation = {};
	static MockGuestMemory presentation_memory = {};
	MockPrim presentation_prim = {};
	MockCopy32 presentation_copy = {};
	MockPresentation presentation_probe = {};
	MockFrameLifecycle presentation_lifecycle = {};
	presentation_lifecycle.accept = true;
	presentation_memory.base = 0x1d000000u;
	presentation_probe.second = 0u;
	presentation_probe.census_ok = true;
	presentation_probe.capture_before_ok = true;
	presentation_probe.capture_after_ok = true;
	presentation_probe.row_equal = true;
	presentation_probe.source_hash = 0x1122334455667788u;
	presentation_probe.destination_before_hash = 0x8877665544332211u;
	presentation_probe.destination_after_hash = presentation_probe.source_hash;
	presentation_probe.source_nonzero_bytes = 1234u;
	AtiRage128ProbeInit(&presentation);
	AtiRage128ProbeBindPM4Observer(&presentation, true, mock_read_le32,
	                              &presentation_memory, NULL, NULL);
	AtiRage128ProbeBindPM43D(&presentation, true, mock_prim32,
	                        &presentation_prim);
	presentation.pm4_vc_fpu_setup =
	    ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
	presentation.pm4_vc_fpu_setup_valid = true;
	AtiRage128ProbeBindPM42D(&presentation, true, NULL, NULL,
	                        mock_copy32, &presentation_copy, NULL, NULL);
	AtiRage128ProbeBindPM4Presentation(
	    &presentation, mock_present_now, &presentation_probe,
	    mock_present_census, &presentation_probe,
	    mock_present_capture, &presentation_probe);
	AtiRage128ProbeBindPM4FrameLifecycle(
	    &presentation, true, mock_frame_lifecycle, &presentation_lifecycle);
	MockPrecursorPrim presentation_precursor = {};
	AtiRage128ProbeBindPM4PrecursorPrim(
	    &presentation, true, mock_precursor_prim, &presentation_precursor);
	const uint32_t presentation_gpu = 0x000d5000u;
	const uint32_t presentation_phys = presentation_memory.base + 0x3000u;
	mock_write_le32(&presentation_memory,
	                presentation_memory.base + (presentation_gpu >> 12u) * 4u,
	                presentation_phys | 1u);
	AtiRage128ProbeWrite(&presentation,
	                    presentation.base + ATI_RAGE128_PCI_GART_PAGE, 4,
	                    pci_bus32(presentation_memory.base));
	const uint32_t target_packed = 0x0a036600u;
	const uint32_t front_packed = 0x0a000400u;
	const uint32_t presentation_context[ATI_RAGE128_3D_CONTEXT_DWORDS] = {
	    target_packed, 0x52cc33ffu, 0u, 0x01df027fu,
	    0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
	};
	uint32_t presentation_word = 0u;
	auto put_presentation = [&](uint32_t value) {
		mock_write_le32(&presentation_memory,
		                presentation_phys + presentation_word++ * 4u, value);
	};
	put_presentation(0x000b0720u);
	for (unsigned i = 0u; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i)
		put_presentation(presentation_context[i]);
	put_presentation(0xc0022500u);
	put_presentation(ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
	put_presentation(ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
	put_presentation(0u);
	put_presentation(0xc0089b00u);
	put_presentation(0x52cc33ffu);
	put_presentation(target_packed);
	put_presentation(front_packed);
	put_presentation(0x01e00280u);
	put_presentation(0u);
	put_presentation(0x01df027fu);
	put_presentation(0u);
	put_presentation(0u);
	put_presentation(0x028001e0u);
	put_presentation(0x80000000u);
	auto submit_presentation = [&](uint32_t words) {
		AtiRage128ProbeWrite(&presentation,
		    presentation.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		    pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&presentation,
		    presentation.base + ATI_RAGE128_PM4_FIFO_HI, 4,
		    pci_bus32(presentation_gpu));
		AtiRage128ProbeWrite(&presentation,
		    presentation.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		    pci_bus32(words));
	};
	submit_presentation(presentation_word);
	CHECK(presentation.pm4_present_target.valid &&
	      presentation.pm4_present_target.packet_seq == 2u &&
	      presentation.pm4_present_target.packed == target_packed &&
	      presentation.pm4_present_target.base ==
	          (target_packed & 0x001fffffu) * 32u &&
	      presentation.pm4_present_target.pitch_pixels == 640u &&
	      presentation.pm4_present_target.bytes_per_pixel == 2u &&
	      presentation.pm4_present_target.width == 640u &&
	      presentation.pm4_present_target.height == 480u &&
	      presentation.pm4_present_target.pixels == 640u * 480u &&
	      presentation.pm4_present_target.dirty_right == 640u &&
	      presentation.pm4_present_target.dirty_bottom == 480u);
	CHECK(presentation.pm4_2d_copy_accepted == 1u &&
	      presentation.pm4_present_copy_observed == 1u &&
	      presentation.pm4_present_source_class[
	          ATI_RAGE128_PRESENT_REL_EXACT] == 1u &&
	      presentation.pm4_present_destination_class[
	          ATI_RAGE128_PRESENT_DST_EXACT] == 1u &&
	      presentation.pm4_present_pageflip_observed == 1u &&
	      presentation.pm4_present_capture.attempted &&
	      presentation.pm4_present_capture.result.valid &&
	      presentation.pm4_present_capture.result.row_equal &&
	      presentation.pm4_present_capture.nonvacuous &&
	      presentation.pm4_present_capture.result.rows_compared == 480u &&
	      presentation.pm4_present_capture.result.source_before_hash ==
	          presentation_probe.source_hash &&
	      presentation.pm4_present_capture.result.destination_before_hash ==
	          presentation_probe.destination_before_hash &&
	      presentation.pm4_present_capture.result.destination_after_hash ==
	          presentation_probe.destination_after_hash);
	CHECK(presentation_lifecycle.calls == 1u &&
	      presentation.pm4_frame_lifecycle_attempted == 1u &&
	      presentation.pm4_frame_lifecycle_published == 1u &&
	      presentation.pm4_frame_lifecycle_rejected == 0u &&
	      presentation_lifecycle.identity.copy_packet_seq == 3u &&
	      presentation_lifecycle.identity.target_packet_seq == 2u &&
	      presentation_lifecycle.identity.target_generation ==
	          presentation.pm4_present_target.generation &&
	      presentation_lifecycle.identity.src_offset ==
	          presentation.pm4_present_target.base &&
	      presentation_lifecycle.identity.dst_offset == 0x00008000u &&
	      presentation_lifecycle.identity.width == 640u &&
	      presentation_lifecycle.identity.height == 480u);
	/* The precursor window must end adjacent to the copy and contain the exact
	 * named target primitive; nothing weaker licenses a target-through-copy
	 * claim. This IB is context (seq 1), primitive (seq 2), copy (seq 3). */
	const AtiRage128FrameLifecyclePrecursor &first_window =
	    presentation_lifecycle.identity.precursor;
	CHECK(first_window.valid && first_window.count == 2u &&
	      first_window.first_seq == 1u && first_window.last_seq == 2u &&
	      first_window.dropped_before == 0u && first_window.gap_free &&
	      first_window.target_in_window &&
	      first_window.decisions[0].packet_seq == 1u &&
	      first_window.decisions[0].type == 0u &&
	      first_window.decisions[0].disposition ==
	          ATI_RAGE128_PRECURSOR_DISP_OBSERVED &&
	      first_window.decisions[0].reject ==
	          ATI_RAGE128_PRECURSOR_REJECT_NONE &&
	      first_window.decisions[1].packet_seq == 2u &&
	      first_window.decisions[1].type == 3u &&
	      first_window.decisions[1].opcode == 0x25u &&
	      first_window.decisions[1].disposition ==
	          ATI_RAGE128_PRECURSOR_DISP_ACCEPTED &&
	      first_window.decisions[1].target_generation_before == 0u &&
	      first_window.decisions[1].target_generation_after == 1u);
	CHECK(first_window.target.valid &&
	      first_window.target.packet_seq == 2u &&
	      first_window.target.generation ==
	          presentation.pm4_present_target.generation &&
	      first_window.target.format ==
	          ATI_RAGE128_681_VC_FORMAT_ALPHA_ST &&
	      first_window.target.control ==
	          ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING &&
	      first_window.target.vertex_words == 1u &&
	      first_window.target.dst_packed == target_packed &&
	      first_window.target.dst_base ==
	          presentation.pm4_present_target.base &&
	      first_window.target.dst_pitch_pixels == 640u &&
	      first_window.target.bounds_right == 640u &&
	      first_window.target.bounds_bottom == 480u &&
	      /* The packet names authored texture registers only. It must not carry
	       * a decoded base or a "selected" mip: the offsets are packed registers
	       * and the level is a per-fragment LOD result, so texture source and
	       * provenance belong to the host observer's decoded tap addresses. */
	      first_window.target.tex_offset_valid == 0u &&
	      first_window.target.tex_size_pitch == 0u);
	CHECK(presentation_precursor.pre == 1u &&
	      presentation_precursor.accepted == 1u &&
	      presentation_precursor.rejected == 0u &&
	      presentation_precursor.last_pre_seq == 2u &&
	      presentation_precursor.last_accepted_seq == 2u &&
	      presentation_precursor.last_pre.packet_seq == 2u &&
	      /* The pre-sink phase cannot know the generation the commit will take;
	       * it must not pretend to. */
	      presentation_precursor.last_pre.generation == 0u &&
	      !presentation_precursor.last_pre.valid);
	CHECK(presentation.pm4_present_interval_total >= 1u &&
	      presentation_probe.census_calls >= 1u &&
	      presentation_probe.capture_before_calls == 1u &&
	      presentation_probe.capture_after_calls == 1u);

	/* Reuse the same accepted 0x9b grammar with moved sources. Classification
	 * must never become a new executor gate: unrelated and partial sources still
	 * reach the pre-existing sink, but cannot consume the exact capture arm. */
	auto run_copy = [&](uint32_t gui, uint32_t source, uint32_t destination,
	                    uint32_t dimensions) {
		presentation_word = 0u;
		put_presentation(0xc0089b00u);
		put_presentation(gui);
		put_presentation(source);
		put_presentation(destination);
		put_presentation(0x01e00280u);
		put_presentation(0u);
		put_presentation(0x01df027fu);
		put_presentation(0u);
		put_presentation(0u);
		put_presentation(dimensions);
		submit_presentation(presentation_word);
	};
	run_copy(0x52cc33ffu, 0x0a100000u, front_packed, 0x028001e0u);
	CHECK(presentation.pm4_2d_copy_accepted == 2u &&
	      presentation_copy.calls == 2u &&
	      presentation.pm4_present_source_class[
	          ATI_RAGE128_PRESENT_REL_UNRELATED] == 1u &&
	      presentation_probe.capture_before_calls == 1u &&
	      presentation_lifecycle.calls == 1u);
	run_copy(0x52cc33ffu, target_packed + 0x100u,
	         front_packed, 0x028001e0u);
	run_copy(0x52cc33ffu, target_packed,
	         front_packed, 0x014001e0u);
	run_copy(0x52cc33ffu, target_packed,
	         0x0a000800u, 0x028001e0u);
	run_copy(0x52cc30ffu, target_packed,
	         front_packed, 0x028001e0u);
	CHECK(presentation.pm4_present_copy_observed == 6u &&
	      presentation.pm4_present_source_class[0] +
	          presentation.pm4_present_source_class[1] +
	          presentation.pm4_present_source_class[2] +
	          presentation.pm4_present_source_class[3] == 6u &&
	      presentation.pm4_present_destination_class[0] +
	          presentation.pm4_present_destination_class[1] +
	          presentation.pm4_present_destination_class[2] +
	          presentation.pm4_present_destination_class[3] == 6u &&
	      presentation.pm4_present_source_class[
	          ATI_RAGE128_PRESENT_REL_PARTIAL] == 1u &&
	      presentation.pm4_present_source_class[
	          ATI_RAGE128_PRESENT_REL_INVALID] == 1u &&
	      presentation.pm4_present_destination_class[
	          ATI_RAGE128_PRESENT_DST_PARTIAL] == 1u &&
	      presentation.pm4_present_destination_class[
	          ATI_RAGE128_PRESENT_DST_OFFSCREEN] == 1u &&
	      presentation.pm4_present_destination_class[
	          ATI_RAGE128_PRESENT_DST_INVALID] == 1u);

	/* A zero source is valid evidence but not a nonvacuous copy proof. A failed
	 * bounded census disarms the next interval rather than reusing stale hashes. */
	presentation_probe.source_nonzero_bytes = 0u;
	run_copy(0x52cc33ffu, target_packed, front_packed, 0x028001e0u);
	CHECK(presentation.pm4_present_capture.attempted &&
	      presentation.pm4_present_capture.result.valid &&
	      !presentation.pm4_present_capture.nonvacuous);
	const unsigned captures_before_failure =
	    presentation_probe.capture_before_calls;
	presentation_probe.census_ok = false;
	run_copy(0x52cc33ffu, target_packed, front_packed, 0x028001e0u);
	CHECK(presentation.pm4_2d_copy_accepted == 5u &&
	      presentation_probe.capture_before_calls == captures_before_failure);
	/* Lifecycle rejection is telemetry, not a copy veto. Keep its accounting
	 * disjoint so an unmeasured generation cannot erase an accepted present. */
	const uint64_t lifecycle_attempted_before =
	    presentation.pm4_frame_lifecycle_attempted;
	const uint64_t lifecycle_published_before =
	    presentation.pm4_frame_lifecycle_published;
	const uint64_t lifecycle_rejected_before =
	    presentation.pm4_frame_lifecycle_rejected;
	const unsigned lifecycle_calls_before = presentation_lifecycle.calls;
	presentation_lifecycle.accept = false;
	run_copy(0x52cc33ffu, target_packed, front_packed, 0x028001e0u);
	CHECK(presentation.pm4_2d_copy_accepted == 6u &&
	      presentation.pm4_frame_lifecycle_attempted ==
	          lifecycle_attempted_before + 1u &&
	      presentation.pm4_frame_lifecycle_published ==
	          lifecycle_published_before &&
	      presentation.pm4_frame_lifecycle_rejected ==
	          lifecycle_rejected_before + 1u &&
	      presentation_lifecycle.calls == lifecycle_calls_before + 1u);
	/* Negative control: once the named target primitive falls out of the bounded
	 * window, the copy is still accepted and published, but the window must say
	 * so instead of adopting whichever primitive is still retained. */
	presentation_lifecycle.accept = true;
	const uint64_t targetless_before =
	    presentation.pm4_precursor_windows_targetless;
	const uint64_t copies_before = presentation.pm4_2d_copy_accepted;
	presentation_word = 0u;
	for (unsigned i = 0; i < ATI_RAGE128_PRECURSOR_DECISIONS + 2u; ++i) {
		put_presentation(0x0000048du);
		put_presentation(0u);
	}
	put_presentation(0xc0089b00u);
	put_presentation(0x52cc33ffu);
	put_presentation(target_packed);
	put_presentation(front_packed);
	put_presentation(0x01e00280u);
	put_presentation(0u);
	put_presentation(0x01df027fu);
	put_presentation(0u);
	put_presentation(0u);
	put_presentation(0x028001e0u);
	submit_presentation(presentation_word);
	const AtiRage128FrameLifecyclePrecursor &evicted_window =
	    presentation_lifecycle.identity.precursor;
	CHECK(presentation.pm4_2d_copy_accepted == copies_before + 1u &&
	      evicted_window.valid &&
	      evicted_window.count == ATI_RAGE128_PRECURSOR_DECISIONS &&
	      evicted_window.gap_free && !evicted_window.target_in_window &&
	      evicted_window.dropped_before > 0u &&
	      presentation.pm4_precursor_windows_targetless ==
	          targetless_before + 1u &&
	      evicted_window.decisions[0].type == 0u &&
	      evicted_window.decisions[ATI_RAGE128_PRECURSOR_DECISIONS - 1u]
	          .packet_seq + 1u ==
	          presentation_lifecycle.identity.copy_packet_seq);

	char presentation_stats[32768];
	CHECK(AtiRage128ProbeFormatStats(
	          &presentation, presentation_stats, sizeof(presentation_stats)) &&
	      strstr(presentation_stats, "present={target:1/") != NULL &&
	      strstr(presentation_stats, "conserve:1/1") != NULL &&
	      strstr(presentation_stats, "present_intervals={") != NULL);
	/* Harness controls have a fixed, independent surface: optional aggregate
	 * rings growing beyond their buffer cannot erase these PM4 totals. */
	char pm4_census[768];
	CHECK(AtiRage128ProbeFormatPM4Census(
	          &presentation, pm4_census, sizeof(pm4_census)) &&
	      strstr(pm4_census, "launches=") != NULL &&
	      strstr(pm4_census, "prim3d={accepted:") != NULL &&
	      strstr(pm4_census, "prim3d_storage={overflow:") != NULL &&
	      strstr(pm4_census, "sec3d={state:") != NULL &&
	      strstr(pm4_census, "ops={9a:") != NULL &&
	      strstr(pm4_census, ",depth:") != NULL &&
	      strstr(pm4_census, ";9b:") != NULL &&
	      strstr(pm4_census, "malformed=") != NULL);
	char short_pm4_census[32];
	CHECK(!AtiRage128ProbeFormatPM4Census(
	    &presentation, short_pm4_census, sizeof(short_pm4_census)));

	/* A causal COMPLETE is deliberately stronger than the legacy four-point
	 * diagnostic: every full-frame producer must report one identical tuple. */
	NSATIFrameLifecycleRecord lifecycle = {};
	lifecycle.status = NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT;
	lifecycle.full_stage_seen_mask =
	    (1u << NS_ATI_FRAME_FULL_COUNT) - 1u;
	lifecycle.full_stage_valid_mask = lifecycle.full_stage_seen_mask;
	lifecycle.full_stage_flags = NS_ATI_FRAME_LIFECYCLE_STAGE_COMPLETE;
	for (unsigned i = 0; i < NS_ATI_FRAME_FULL_COUNT; ++i) {
		lifecycle.full_stage_width[i] = 640u;
		lifecycle.full_stage_height[i] = 480u;
		lifecycle.full_stage_hash[i] = UINT64_C(0x0123456789abcdef);
	}
	CHECK(NSATIFrameLifecycleFullStagesEqual(&lifecycle));
	lifecycle.full_stage_hash[NS_ATI_FRAME_FULL_PRESENT_INPUT]++;
	CHECK(!NSATIFrameLifecycleFullStagesEqual(&lifecycle));
	lifecycle.full_stage_hash[NS_ATI_FRAME_FULL_PRESENT_INPUT]--;
	lifecycle.full_stage_valid_mask &= ~(1u << NS_ATI_FRAME_FULL_SCAN_POST);
	CHECK(!NSATIFrameLifecycleFullStagesEqual(&lifecycle));
	lifecycle.full_stage_valid_mask = lifecycle.full_stage_seen_mask;
	lifecycle.full_stage_seen_mask &= ~(1u << NS_ATI_FRAME_FULL_PRESENT_INPUT);
	CHECK(!NSATIFrameLifecycleFullStagesEqual(&lifecycle));
	lifecycle.full_stage_seen_mask =
	    (1u << NS_ATI_FRAME_FULL_COUNT) - 1u;
	lifecycle.full_stage_width[NS_ATI_FRAME_FULL_SCAN_POST] = 800u;
	CHECK(!NSATIFrameLifecycleFullStagesEqual(&lifecycle));
	lifecycle.full_stage_width[NS_ATI_FRAME_FULL_SCAN_POST] = 640u;
	lifecycle.status = NS_ATI_FRAME_LIFECYCLE_AMBIGUOUS;
	CHECK(!NSATIFrameLifecycleFullStagesEqual(&lifecycle));
	lifecycle.status = NS_ATI_FRAME_LIFECYCLE_UNIQUE_EXACT;
	lifecycle.full_stage_flags = NS_ATI_FRAME_LIFECYCLE_STAGE_COMPLETE |
	    NS_ATI_FRAME_LIFECYCLE_STAGE_VNC_GAP;
	CHECK(!NSATIFrameLifecycleFullStagesEqual(&lifecycle));
	CHECK(NSATIFrameLifecycleHashDimensions(640u, 480u) !=
	      NSATIFrameLifecycleHashDimensions(480u, 640u));
	uint32_t point_masks[2] = {0xfu, 0xfu};
	uint32_t point_values[2][4] = {};
	for (unsigned stage = 0; stage < 2; ++stage)
		for (unsigned point = 0; point < 4; ++point)
			point_values[stage][point] = 0x00102030u + point;
	bool point_counted = false;
	uint32_t point_flags = 0u;
	CHECK(NSATIFrameLifecycleFinalizePoints(&point_counted, &point_flags,
	      point_masks, point_values) && point_counted &&
	      point_flags == NS_ATI_FRAME_LIFECYCLE_STAGE_COMPLETE);
	/* Repeated stage callbacks cannot double-finalize or mutate terminal flags. */
	CHECK(!NSATIFrameLifecycleFinalizePoints(&point_counted, &point_flags,
	       point_masks, point_values) &&
	      point_flags == NS_ATI_FRAME_LIFECYCLE_STAGE_COMPLETE);
	point_counted = false;
	point_flags = 0u;
	point_values[1][2] ^= 1u;
	CHECK(NSATIFrameLifecycleFinalizePoints(&point_counted, &point_flags,
	      point_masks, point_values) &&
	      point_flags == NS_ATI_FRAME_LIFECYCLE_STAGE_MISMATCH);

	/* #2852 G3D-E1: Deus Ex world textures arrive as the measured explicit
	 * HOSTDATA form at sizes no exact family names (here the 714-word 32x44
	 * linear mip chain seen in gameplay). Gate off: unchanged layout reject.
	 * Gate on: the same sink receives it as GENERAL16; malformed setup or a
	 * NUMBER that does not match the rectangle is still refused. */
	{
		AtiRage128ProbeReset(&large_hostdata);
		AtiRage128ProbeBindPM4Observer(&large_hostdata, true,
		                              large_mock_read_le32,
		                              &large_hostdata_memory, NULL, NULL);
		AtiRage128ProbeBindPM42D(&large_hostdata, true, NULL, NULL, NULL, NULL,
		                        mock_hostdata32, &large_hostdata_sink);
		large_hostdata_sink = {};
		AtiRage128ProbeWrite(&large_hostdata,
		                     large_hostdata.base + ATI_RAGE128_PCI_GART_PAGE,
		                     4, pci_bus32(large_hostdata_memory.base));
		large_mock_write_le32(&large_hostdata_memory, large_hostdata_phys,
		                      ATI_RAGE128_DP_DATATYPE / 4u);
		large_mock_write_le32(&large_hostdata_memory, large_hostdata_phys + 4u,
		                      ATI_RAGE128_HOST_BIG_ENDIAN_EN);
		submit_large_hostdata(2u);
		auto write_general = [&](uint32_t width, uint32_t height,
		                         uint32_t number, uint32_t clip_br,
		                         uint32_t xy) {
			const uint32_t words = 10u + number;
			for (uint32_t i = 0u; i < words; ++i)
				large_mock_write_le32(&large_hostdata_memory,
				    large_hostdata_phys + i * 4u, 0x7fff7fffu);
			const uint32_t prefix[10] = {
			    0xc0009400u | ((words - 2u) << 16u),
			    0x53cc33fau, 0x00815b70u, 0u, clip_br,
			    0u, 0u, xy, (height << 16u) | width, number
			};
			for (unsigned i = 0u; i < 10u; ++i)
				large_mock_write_le32(&large_hostdata_memory,
				    large_hostdata_phys + i * 4u, prefix[i]);
			submit_large_hostdata(words);
		};
		write_general(32u, 44u, 704u, 0x08000800u, 0u);
		CHECK(large_hostdata_sink.calls == 0u &&
		      large_hostdata.pm4_general_hostdata_considered == 0u);
		AtiRage128ProbeSetGeneralHostdataExecution(&large_hostdata, true);
		write_general(32u, 44u, 704u, 0x08000800u, 0u);
		CHECK(large_hostdata_sink.calls == 1u &&
		      large_hostdata_sink.producer_kind ==
		          ATI_RAGE128_HOSTDATA_PRODUCER_GENERAL16_EXPERIMENT &&
		      large_hostdata_sink.dst_pitch_offset == 0x00815b70u &&
		      large_hostdata_sink.width == 32u &&
		      large_hostdata_sink.height == 44u &&
		      large_hostdata_sink.raster_words == 704u &&
		      large_hostdata_sink.host_big_endian &&
		      large_hostdata.pm4_general_hostdata_considered == 1u &&
		      large_hostdata.pm4_general_hostdata_admitted == 1u &&
		      large_hostdata.pm4_general_hostdata_executed == 1u);
		/* A row offset is legal (Apple's split tails use it). */
		write_general(32u, 4u, 64u, 0x08000800u, 40u << 16u);
		CHECK(large_hostdata_sink.calls == 2u && large_hostdata_sink.y == 40u);
		/* NUMBER disagreeing with the rectangle, or a partial scissor, is not
		 * the measured form and must never reach the sink. */
		write_general(32u, 44u, 700u, 0x08000800u, 0u);
		write_general(32u, 44u, 704u, 0x01df027fu, 0u);
		/* Wider than the 32-pixel destination pitch. */
		write_general(64u, 22u, 704u, 0x08000800u, 0u);
		CHECK(large_hostdata_sink.calls == 2u &&
		      large_hostdata.pm4_general_hostdata_refused == 3u &&
		      large_hostdata.pm4_general_hostdata_executed == 2u);
		AtiRage128ProbeSetGeneralHostdataExecution(&large_hostdata, false);
	}

	/* Regression (#3360): AtiRage128ProbeReset() must preserve every
	 * process-level selector and external callback/opaque bound at cold init
	 * (especially default_hostdata / op 0x94, PM4 3D, presentation, paint
	 * decision, and R100 fence timeline), while resetting hardware registers
	 * and per-generation counters and advancing generation. */
	{
		AtiRage128ProbeDevice rd;
		AtiRage128ProbeInit(&rd);
		int tok_default_hd = 0, tok_paint_dec = 0, tok_3d = 0, tok_3d_flush = 0;
		int tok_now = 0, tok_census = 0, tok_cap = 0, tok_frame = 0, tok_prec = 0;
		int tok_depth = 0, tok_irq = 0, tok_cur = 0, tok_obs = 0, tok_2d = 0;
		int tok_gen = 0, tok_ras = 0, tok_mi = 0, tok_p15 = 0, tok_wb = 0;
		int tok_cp = 0, tok_r100 = 0;

		auto fn_default_hd = reinterpret_cast<AtiRage128ProbeDefaultHostdataFn>(uintptr_t(0x1001));
		auto fn_paint_dec = reinterpret_cast<AtiRage128ProbePaintDecisionFn>(uintptr_t(0x1002));
		auto fn_prim32 = reinterpret_cast<AtiRage128ProbePrim32Fn>(uintptr_t(0x1003));
		auto fn_flush = reinterpret_cast<AtiRage128ProbePrimFlushFn>(uintptr_t(0x1004));
		auto fn_now = reinterpret_cast<AtiRage128ProbeNowSecondsFn>(uintptr_t(0x1005));
		auto fn_census = reinterpret_cast<AtiRage128ProbeSurfaceCensusFn>(uintptr_t(0x1006));
		auto fn_cap = reinterpret_cast<AtiRage128ProbePresentCaptureFn>(uintptr_t(0x1007));
		auto fn_frame = reinterpret_cast<AtiRage128ProbeFrameLifecycleFn>(uintptr_t(0x1008));
		auto fn_prec = reinterpret_cast<AtiRage128ProbePrecursorPrimFn>(uintptr_t(0x1009));
		auto fn_depth = reinterpret_cast<AtiRage128ProbeDepthClear16Fn>(uintptr_t(0x100a));
		auto fn_depth_gen = reinterpret_cast<AtiRage128ProbeDepthClearFn>(uintptr_t(0x1024));
		auto fn_irq = reinterpret_cast<AtiRage128ProbeIRQFn>(uintptr_t(0x100b));
		auto fn_cur = reinterpret_cast<AtiRage128ProbeCursorFn>(uintptr_t(0x100c));
		auto fn_r32 = reinterpret_cast<AtiRage128ProbeReadLE32Fn>(uintptr_t(0x100d));
		auto fn_w32 = reinterpret_cast<AtiRage128ProbeWriteLE32Fn>(uintptr_t(0x100e));
		auto fn_gart = reinterpret_cast<AtiRage128ProbeGartBaseFn>(uintptr_t(0x100f));
		auto fn_fill32 = reinterpret_cast<AtiRage128ProbeFill32Fn>(uintptr_t(0x1010));
		auto fn_copy32 = reinterpret_cast<AtiRage128ProbeCopy32Fn>(uintptr_t(0x1011));
		auto fn_hd32 = reinterpret_cast<AtiRage128ProbeHostDataFn>(uintptr_t(0x1012));
		auto fn_fill_any = reinterpret_cast<AtiRage128ProbeFillAnyFn>(uintptr_t(0x1013));
		auto fn_mi_any = reinterpret_cast<AtiRage128ProbeMonoInvertAnyFn>(uintptr_t(0x1014));
		auto fn_vram = reinterpret_cast<AtiRage128ProbeVramFn>(uintptr_t(0x1015));
		auto fn_mi32 = reinterpret_cast<AtiRage128ProbeMonoInvert32Fn>(uintptr_t(0x1016));
		auto fn_p15 = reinterpret_cast<AtiR100Paint15Fn>(uintptr_t(0x1017));
		auto fn_r100_hd15 = reinterpret_cast<AtiR100Hostdata15BltFn>(uintptr_t(0x1018));
		auto fn_r100_mono15 = reinterpret_cast<AtiR100Mono15BltFn>(uintptr_t(0x1019));
		auto fn_r100_mono32 = reinterpret_cast<AtiR100Mono32BltFn>(uintptr_t(0x101a));
		auto fn_r100_hd32 = reinterpret_cast<AtiR100Hostdata32BltFn>(uintptr_t(0x101b));
		auto fn_r100_tb15 = reinterpret_cast<AtiR100TransBlt15Fn>(uintptr_t(0x101c));
		auto fn_r100_tb32 = reinterpret_cast<AtiR100TransBlt32Fn>(uintptr_t(0x101d));
		auto fn_r100_p32 = reinterpret_cast<AtiR100Paint32Fn>(uintptr_t(0x101e));
		auto fn_r100_bulk = reinterpret_cast<AtiR100BulkHostdataFn>(uintptr_t(0x101f));
		auto fn_r100_pm15 = reinterpret_cast<AtiR100PaintMulti15Fn>(uintptr_t(0x1020));
		auto fn_r100_pm32 = reinterpret_cast<AtiR100PaintMulti32Fn>(uintptr_t(0x1021));
		auto fn_r100_hc32 = reinterpret_cast<AtiR100HiddenClear32Fn>(uintptr_t(0x1022));
		auto fn_r100_hcp32 = reinterpret_cast<AtiR100HiddenCopy32Fn>(uintptr_t(0x1023));

		AtiRage128ProbeSetPpllRefDivWriteback(&rd, true);
		AtiRage128ProbeSetAccessRing(&rd, true);
		AtiRage128ProbeBindPM4Observer(&rd, true, fn_r32, &tok_obs, fn_gart, &tok_obs);
		AtiRage128ProbeBindPM42D(&rd, true, fn_fill32, &tok_2d, fn_copy32, &tok_2d, fn_hd32, &tok_2d);
		AtiRage128ProbeBindPM4General(&rd, true, fn_fill_any, &tok_gen, fn_mi_any, &tok_gen);
		AtiRage128ProbeBindPM4Raster(&rd, fn_vram, &tok_ras);
		AtiRage128ProbeBindMonoInvert32(&rd, fn_mi32, &tok_mi);
		AtiRage128ProbeBindPM4Paint15(&rd, true, fn_p15, &tok_p15);
		AtiRage128ProbeBindDefaultHostdata(&rd, true, fn_default_hd, &tok_default_hd);
		AtiRage128ProbeSetLowerHostdataExecution(&rd, true);
		AtiRage128ProbeSetLargeHostdataExecution(&rd, true);
		AtiRage128ProbeSetSplitHostdataExecution(&rd, true);
		AtiRage128ProbeSetGeneralHostdataExecution(&rd, true);
		AtiRage128ProbeSetTopologyExpansion(&rd, true);
		AtiRage128ProbeSetPM4OverrunMap(&rd, true, 0x100u, 0x200u);
		AtiRage128ProbeBindPM4PaintDecision(&rd, fn_paint_dec, &tok_paint_dec);
		AtiRage128ProbeBindPM4DepthClear16(&rd, true, fn_depth, &tok_depth);
		AtiRage128ProbeBindPM4DepthClear(&rd, true, fn_depth_gen, &tok_depth);
		AtiRage128ProbeBindPM43D(&rd, true, fn_prim32, &tok_3d);
		AtiRage128ProbeBindPM43DFlush(&rd, fn_flush, &tok_3d_flush);
		AtiRage128ProbeBindPM4Presentation(&rd, fn_now, &tok_now, fn_census, &tok_census, fn_cap, &tok_cap);
		AtiRage128ProbeBindPM4FrameLifecycle(&rd, true, fn_frame, &tok_frame);
		AtiRage128ProbeBindPM4PrecursorPrim(&rd, true, fn_prec, &tok_prec);
		AtiRage128ProbeSetCoherentApertures(&rd, true);
		AtiRage128ProbeSetR100Identity(&rd, true);
		AtiRage128ProbeBindR100ScratchWriteback(&rd, true, fn_w32, &tok_wb);
		AtiRage128ProbeBindR100CP(&rd, true, fn_r32, &tok_cp, fn_gart, &tok_cp,
		                          fn_r100_hd15, &tok_cp, fn_p15, &tok_cp, fn_r100_mono15, &tok_cp);
		AtiRage128ProbeSetR100FenceTimeline(&rd, true);
		AtiRage128ProbeBindR100Mono32(&rd, fn_r100_mono32, &tok_r100);
		AtiRage128ProbeBindR100Hostdata32(&rd, fn_r100_hd32, &tok_r100);
		AtiRage128ProbeBindR100TransBlt15(&rd, fn_r100_tb15, &tok_r100);
		AtiRage128ProbeBindR100TransBlt32(&rd, fn_r100_tb32, &tok_r100);
		AtiRage128ProbeBindR100Paint32(&rd, fn_r100_p32, &tok_r100);
		AtiRage128ProbeBindR100BulkHostdata(&rd, fn_r100_bulk, &tok_r100);
		AtiRage128ProbeBindR100PaintMulti15(&rd, fn_r100_pm15, &tok_r100);
		AtiRage128ProbeBindR100PaintMulti32(&rd, fn_r100_pm32, &tok_r100);
		AtiRage128ProbeBindR100HiddenClear32(&rd, fn_r100_hc32, &tok_r100);
		AtiRage128ProbeBindR100HiddenCopy32(&rd, fn_r100_hcp32, &tok_r100);
		AtiRage128ProbeSetVBlankIRQRegisters(&rd, true);
		AtiRage128ProbeBindIRQOutput(&rd, fn_irq, &tok_irq);
		AtiRage128ProbeBindCursorOutput(&rd, fn_cur, &tok_cur);

		/* Mutate hardware/per-generation state that MUST clear on Reset. */
		rd.gen_int_cntl = 1u;
		rd.gen_int_status = 1u;
		rd.access_ring_total = 42u;
		rd.pm4_default_hostdata_considered = 7u;

		AtiRage128ProbeReset(&rd);

		CHECK(rd.generation == 2u);
		CHECK(rd.gen_int_cntl == 0u && rd.gen_int_status == 0u &&
		      rd.access_ring_total == 0u && rd.pm4_default_hostdata_considered == 0u);
		/* Newly preserved bindings (#3360). */
		CHECK(rd.pm4_default_hostdata_execute_enabled &&
		      rd.default_hostdata == fn_default_hd &&
		      rd.default_hostdata_opaque == &tok_default_hd);
		CHECK(rd.pm4_paint_decision_fn == fn_paint_dec &&
		      rd.pm4_paint_decision_opaque == &tok_paint_dec);
		CHECK(rd.pm4_3d_enabled && rd.prim32 == fn_prim32 &&
		      rd.prim32_opaque == &tok_3d);
		CHECK(rd.prim32_flush == fn_flush &&
		      rd.prim32_flush_opaque == &tok_3d_flush);
		CHECK(rd.pm4_present_now == fn_now &&
		      rd.pm4_present_now_opaque == &tok_now &&
		      rd.pm4_present_surface_census == fn_census &&
		      rd.pm4_present_surface_opaque == &tok_census &&
		      rd.pm4_present_capture_fn == fn_cap &&
		      rd.pm4_present_capture_opaque == &tok_cap);
		/* r100_cp_fence_timeline_enabled intentionally resets to false on Reset. */
		CHECK(!rd.r100_cp_fence_timeline_enabled);
		/* Pre-existing preserved selectors/bindings. */
		CHECK(rd.ppll_ref_div_writeback && rd.access_ring_enabled &&
		      rd.pm4_trace_enabled && rd.pm4_2d_enabled && rd.pm4_2d_general &&
		      rd.pm4_lower_hostdata_execute_enabled &&
		      rd.pm4_large_hostdata_execute_enabled &&
		      rd.pm4_split_hostdata_execute_enabled &&
		      rd.pm4_general_hostdata_execute_enabled &&
		      rd.pm4_3d_topology_expand_enabled &&
		      rd.pm4_depth_clear_enabled &&
		      rd.pm4_overrun_map_enabled &&
		      rd.pm4_overrun_window_lo == 0x100u &&
		      rd.pm4_overrun_window_hi == 0x200u &&
		      rd.coherent_apertures && rd.r100_identity &&
		      rd.r100_scratch_writeback_enabled && rd.r100_cp_enabled &&
		      rd.vblank_irq_registers);
		CHECK(rd.irq_fn == fn_irq && rd.irq_opaque == &tok_irq &&
		      rd.cursor_fn == fn_cur && rd.cursor_opaque == &tok_cur &&
		      rd.fill15 == fn_p15 && rd.fill15_opaque == &tok_p15 &&
		      rd.pm4_frame_lifecycle_fn == fn_frame &&
		      rd.pm4_precursor_prim_fn == fn_prec &&
		      rd.pm4_depth_clear16 == fn_depth &&
		      rd.pm4_depth_clear == fn_depth_gen &&
		      rd.pm4_depth_clear_opaque == &tok_depth &&
		      rd.r100_mono32 == fn_r100_mono32 &&
		      rd.r100_hostdata32 == fn_r100_hd32 &&
		      rd.r100_trans_blt15 == fn_r100_tb15 &&
		      rd.r100_trans_blt32 == fn_r100_tb32 &&
		      rd.r100_paint32 == fn_r100_p32 &&
		      rd.r100_bulk_hostdata == fn_r100_bulk &&
		      rd.r100_paint_multi15 == fn_r100_pm15 &&
		      rd.r100_paint_multi32 == fn_r100_pm32 &&
		      rd.r100_hidden_clear32 == fn_r100_hc32 &&
		      rd.r100_hidden_copy32 == fn_r100_hcp32);
	}

	/* Wave 2 (#15): hot BAR2 status/FIFO fast paths, steady-state pm4_sample
	 * skip with access-ring override, and Type-0 3D range bounding checks. */
	{
		static AtiRage128ProbeDevice fast = {};
		AtiRage128ProbeInit(&fast);
		/* Fill trace beyond ATI_RAGE128_TRACE_CAP so both trace and drop paths run. */
		for (unsigned i = 0; i < ATI_RAGE128_TRACE_CAP + 4u; ++i) {
			const uint32_t pm4s = (uint32_t)AtiRage128ProbeRead(
			    &fast, fast.base + ATI_RAGE128_PM4_STAT, 4);
			const uint32_t guis = (uint32_t)AtiRage128ProbeRead(
			    &fast, fast.base + ATI_RAGE128_GUI_STAT, 4);
			CHECK(pm4s == pci_bus32(ATI_RAGE128_PM4_STAT_IDLE));
			CHECK(guis == pci_bus32(ATI_RAGE128_GUI_STAT_IDLE));
		}
		CHECK(fast.reads == (ATI_RAGE128_TRACE_CAP + 4u) * 2u);
		CHECK(fast.read_count[ATI_RAGE128_PM4_STAT / 4u] ==
		      ATI_RAGE128_TRACE_CAP + 4u);
		CHECK(fast.read_count[ATI_RAGE128_GUI_STAT / 4u] ==
		      ATI_RAGE128_TRACE_CAP + 4u);
		CHECK(fast.trace_count == ATI_RAGE128_TRACE_CAP);
		CHECK(fast.trace_dropped ==
		      (ATI_RAGE128_TRACE_CAP + 4u) * 2u - ATI_RAGE128_TRACE_CAP);

		/* Access ring enabled: fast-path reads and FIFO writes must still record. */
		AtiRage128ProbeSetAccessRing(&fast, true);
		const uint64_t ring0 = fast.access_ring_total;
		CHECK(AtiRage128ProbeRead(&fast, fast.base + ATI_RAGE128_PM4_STAT, 4) ==
		      pci_bus32(ATI_RAGE128_PM4_STAT_IDLE));
		AtiRage128ProbeWrite(&fast, fast.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(0x11223344u));
		AtiRage128ProbeWrite(&fast, fast.base + ATI_RAGE128_PM4_FIFO_HI, 4,
		                     pci_bus32(0x55667788u));
		CHECK(fast.access_ring_total == ring0 + 3u);
		CHECK(fast.writes == 2u);
		CHECK(fast.write_count[ATI_RAGE128_PM4_FIFO_LO / 4u] == 1u &&
		      fast.last_write[ATI_RAGE128_PM4_FIFO_LO / 4u] == pci_bus32(0x11223344u));
		CHECK(fast.write_count[ATI_RAGE128_PM4_FIFO_HI / 4u] == 1u &&
		      fast.last_write[ATI_RAGE128_PM4_FIFO_HI / 4u] == pci_bus32(0x55667788u));

		/* Steady-state pm4_sample skip vs access_ring_enabled refresh + Type-0
		 * 2D/3D range separation. */
		static AtiRage128ProbeDevice samp = {};
		MockGuestMemory smem = {};
		smem.base = 0x10000000u;
		AtiRage128ProbeInit(&samp);
		AtiRage128ProbeBindPM4Observer(&samp, true, mock_read_le32, &smem,
		                               NULL, NULL);
		const uint32_t gpu_off = 0x000ca000u;
		const uint32_t ib_phys = smem.base + 0x2000u;
		mock_write_le32(&smem, smem.base + (gpu_off >> 12) * 4u, ib_phys | 1u);
		/* Packet 1: Type-0 2D write (0x16e0..0x16e4, outside 3D range). */
		mock_write_le32(&smem, ib_phys + 0u, 0x000105b8u);
		mock_write_le32(&smem, ib_phys + 4u, 0x0000a000u);
		mock_write_le32(&smem, ib_phys + 8u, 0x00000080u);
		/* Packet 2: first opcode 0x94 (populates slot 2). */
		mock_write_le32(&smem, ib_phys + 12u, 0xc0009400u);
		mock_write_le32(&smem, ib_phys + 16u, 0x11111111u);
		/* Packet 3: second opcode 0x94 (steady state keeps first sample). */
		mock_write_le32(&smem, ib_phys + 20u, 0xc0009400u);
		mock_write_le32(&smem, ib_phys + 24u, 0x22222222u);
		/* Packet 4: Type-0 SEC_TEX_CNTL_C (0x1d00, 1 word, tests 3D range hit). */
		mock_write_le32(&smem, ib_phys + 28u, 0x00000740u);
		mock_write_le32(&smem, ib_phys + 32u, 0xabcdef01u);
		/* Type-2 NOP padding so indirect buffer size is even (10 dwords). */
		mock_write_le32(&smem, ib_phys + 36u, 0x80000000u);
		AtiRage128ProbeWrite(&samp, samp.base + ATI_RAGE128_PCI_GART_PAGE, 4,
		                     pci_bus32(smem.base));
		AtiRage128ProbeWrite(&samp, samp.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&samp, samp.base + ATI_RAGE128_PM4_FIFO_HI, 4,
		                     pci_bus32(gpu_off));
		AtiRage128ProbeWrite(&samp, samp.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(10u));
		CHECK(samp.pm4_launches == 1u && samp.pm4_gart_failures == 0u);
		CHECK(samp.pm4_default_offset_valid && samp.pm4_default_offset == 0xa000u);
		CHECK(samp.pm4_default_pitch_valid && samp.pm4_default_pitch == 0x80u);
		CHECK(samp.pm4_3d_context_valid == 0u && samp.pm4_3d_prim_tex_valid == 0u);
		CHECK(samp.pm4_3d_sec_tex_valid == 0x0001u &&
		      samp.pm4_3d_sec_tex[0] == 0xabcdef01u);
		CHECK(samp.pm4_type3_opcodes[0x94] == 2u);
		CHECK(samp.pm4_sample_opcode[2] == 0x94u && samp.pm4_sample_len[2] == 2u);
		CHECK(samp.pm4_sample[2][1] == 0x11111111u);

		/* With access_ring_enabled, a repeat opcode 0x94 refreshes the sample. */
		AtiRage128ProbeSetAccessRing(&samp, true);
		mock_write_le32(&smem, ib_phys + 0u, 0xc0009400u);
		mock_write_le32(&smem, ib_phys + 4u, 0x33333333u);
		AtiRage128ProbeWrite(&samp, samp.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&samp, samp.base + ATI_RAGE128_PM4_FIFO_HI, 4,
		                     pci_bus32(gpu_off));
		AtiRage128ProbeWrite(&samp, samp.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(2u));
		CHECK(samp.pm4_type3_opcodes[0x94] == 3u);
		CHECK(samp.pm4_sample[2][1] == 0x33333333u);
	}

	/* Fog format / context / blend helpers (TEX_CNTL bit 7 = 0x80). */
	{
		CHECK(AtiRage128VCFormatDwords(ATI_RAGE128_681_VC_FORMAT_ALPHA_ST) == 7u);
		CHECK(AtiRage128VCFormatDwords(ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_ST) == 10u);
		CHECK(AtiRage128VCFormatDwords(ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA) == 7u);
		CHECK(AtiRage128VCFormatDwords(ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG) == 8u);
		CHECK(AtiRage128VCFormatDwords(ATI_RAGE128_681_VC_FORMAT_BGR_ALPHA_FOG_ST) == 11u);
		CHECK(AtiRage128VCFormatDwords(0xffu) == 0u);

		uint32_t fog_ctx[ATI_RAGE128_3D_CONTEXT_DWORDS] = {};
		fog_ctx[ATI_RAGE128_CTX_TEX_CNTL] = ATI_RAGE128_TEX_CNTL_FOG_EN;
		CHECK(!AtiRage128ContextReady(fog_ctx, ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK));
		CHECK(AtiRage128ContextReady(fog_ctx,
		    ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK | (1u << ATI_RAGE128_CTX_FOG_COLOR)));

		CHECK(AtiRage128ApplyFogRGBA(0x80e63319u, 0x003f7fbfu, 1.0f) == 0x80e63319u);
		CHECK(AtiRage128ApplyFogRGBA(0x80e63319u, 0x003f7fbfu, 0.0f) == 0x803f7fbfu);
		const uint32_t half_fog = AtiRage128ApplyFogRGBA(0x80e63319u, 0x003f7fbfu, 0.5f);
		CHECK(((half_fog >> 24u) & 0xffu) == 0x80u);
		CHECK(((half_fog >> 16u) & 0xffu) == 147u);
		CHECK(((half_fog >> 8u) & 0xffu) == 89u);
		CHECK((half_fog & 0xffu) == 108u);
		CHECK(AtiRage128ApplyFogRGBA(0x80e63319u, 0x003f7fbfu, 1.5f) == 0x80e63319u);
		CHECK(AtiRage128ApplyFogRGBA(0x80e63319u, 0x003f7fbfu, -0.5f) == 0x803f7fbfu);
	}

	/* Wave 5 Phase 5B: contiguous GART page MRU cache, page boundary crossing
	 * (0xffc -> 0x1000), unmapped GART page fallback, launch-scoped PTE rewrite,
	 * launch-scoped raster_vram caching, and adaptive pm4_present_tick polling. */
	{
		static AtiRage128ProbeDevice gart_dev = {};
		static MockGuestMemory gmem = {};
		gmem.base = 0x18000000u;
		raster_device(&gart_dev, &gmem, true);

		/* Map GPU page 0x10 -> phys +0x3000, GPU page 0x11 -> phys +0x1000
		 * (deliberately non-contiguous physical pages), leave GPU page 0x12 unmapped. */
		const uint32_t gpu_page0 = 0x00010000u;
		const uint32_t gpu_page1 = 0x00011000u;
		const uint32_t gpu_page2 = 0x00012000u;
		const uint32_t phys_page0 = gmem.base + 0x3000u;
		const uint32_t phys_page1 = gmem.base + 0x1000u;
		mock_write_le32(&gmem, gmem.base + (gpu_page0 >> 12) * 4u, phys_page0 | 1u);
		mock_write_le32(&gmem, gmem.base + (gpu_page1 >> 12) * 4u, phys_page1 | 1u);
		mock_write_le32(&gmem, gmem.base + (gpu_page2 >> 12) * 4u, 0u);
		AtiRage128ProbeWrite(&gart_dev, gart_dev.base + ATI_RAGE128_PCI_GART_PAGE, 4,
		                     pci_bus32(gmem.base));

		/* Start IB near the end of GPU page 0x10 so packets cross 0x10ffc -> 0x11000:
		 *  - 0xfe4: Type-0 DEFAULT_OFFSET/PITCH (3 dwords)
		 *  - 0xff0: Type-0 DEFAULT_SC_BOTTOM_RIGHT (2 dwords)
		 *  - 0xff8: Type-2 NOP (1 dword)
		 *  - 0xffc: 0x91 PAINT header (c0039100), payload at 0x1000..0x100c */
		mock_write_le32(&gmem, phys_page0 + 0xfe4u, 0x000105b8u);
		mock_write_le32(&gmem, phys_page0 + 0xfe8u, 0x00008000u);
		mock_write_le32(&gmem, phys_page0 + 0xfecu, 0x00000060u); /* 768 px */
		mock_write_le32(&gmem, phys_page0 + 0xff0u, 0x000005bau);
		mock_write_le32(&gmem, phys_page0 + 0xff4u, 0x01e00300u);
		mock_write_le32(&gmem, phys_page0 + 0xff8u, 0x80000000u); /* Type-2 NOP */
		/* 0x91 PAINT (ROP 0x5a PATINVERT via raster_vram) straddling 0xffc -> 0x1000
		 * (header on page0, payload on page1). */
		mock_write_le32(&gmem, phys_page0 + 0xffcu, 0xc0039100u);
		mock_write_le32(&gmem, phys_page1 + 0x000u, 0x725a32d0u); /* 8bpp PATINVERT */
		mock_write_le32(&gmem, phys_page1 + 0x004u, 0x42424242u); /* color 0x42 */
		mock_write_le32(&gmem, phys_page1 + 0x008u, 0x00020003u); /* tl=(3,2) */
		mock_write_le32(&gmem, phys_page1 + 0x00cu, 0x00040005u); /* br=(5,4) */
		/* Followed by two 0x9a PAINT_MULTI packets on page1 (c0039a00, 5 dwords each)
		 * and one Type-2 NOP so total dwords = 22 (even). */
		mock_write_le32(&gmem, phys_page1 + 0x010u, 0xc0039a00u);
		mock_write_le32(&gmem, phys_page1 + 0x014u, 0x72f032d0u);
		mock_write_le32(&gmem, phys_page1 + 0x018u, 0x77777777u);
		mock_write_le32(&gmem, phys_page1 + 0x01cu, (10u << 16) | 12u); /* x=10,y=12 */
		mock_write_le32(&gmem, phys_page1 + 0x020u, (2u << 16) | 2u);   /* w=2,h=2 */
		mock_write_le32(&gmem, phys_page1 + 0x024u, 0xc0039a00u);
		mock_write_le32(&gmem, phys_page1 + 0x028u, 0x72f032d0u);
		mock_write_le32(&gmem, phys_page1 + 0x02cu, 0x88888888u);
		mock_write_le32(&gmem, phys_page1 + 0x030u, (20u << 16) | 22u); /* x=20,y=22 */
		mock_write_le32(&gmem, phys_page1 + 0x034u, (2u << 16) | 2u);   /* w=2,h=2 */
		mock_write_le32(&gmem, phys_page1 + 0x038u, 0x80000000u);

		const uint64_t reads_before_scan = gmem.read_calls;
		AtiRage128ProbeWrite(&gart_dev, gart_dev.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&gart_dev, gart_dev.base + ATI_RAGE128_PM4_FIFO_HI, 4,
		                     pci_bus32(gpu_page0 + 0xfe4u));
		AtiRage128ProbeWrite(&gart_dev, gart_dev.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(22u));
		CHECK(gart_dev.pm4_gart_failures == 0u);
		CHECK(gart_dev.pm4_2d_paint_accepted == 1u);
		CHECK(gart_dev.pm4_2d_paint_multi_accepted == 2u);
		CHECK(px8(3u, 2u) == (0x11u ^ 0x42u) &&
		      px8(4u, 3u) == (0x11u ^ 0x42u) && px8(5u, 4u) == 0x11u);
		CHECK(px8(10u, 12u) == 0x77u && px8(11u, 13u) == 0x77u);
		CHECK(px8(20u, 22u) == 0x88u && px8(21u, 23u) == 0x88u);
		/* raster_vram_fn is cached within the single IB launch (1 call across 3 ops). */
		CHECK(raster_vram_calls == 1u);
		/* Only 2 GART PTE reads (page 0x10 and page 0x11) plus single-pass packet
		 * reads (and first-seen pm4_sample captures for 0x91 and 0x9a). */
		const uint64_t reads_used = gmem.read_calls - reads_before_scan;
		CHECK(reads_used <= 40u);

		/* Second launch: rewrite PTE for GPU page 0x10 to phys +0x4000 and verify
		 * launch-scoped cache picks up the new physical page and refreshes raster_vram. */
		const uint32_t phys_page0_new = gmem.base + 0x4000u;
		mock_write_le32(&gmem, gmem.base + (gpu_page0 >> 12) * 4u, phys_page0_new | 1u);
		mock_write_le32(&gmem, phys_page0_new + 0x000u, 0xc0039a00u);
		mock_write_le32(&gmem, phys_page0_new + 0x004u, 0x72f032d0u);
		mock_write_le32(&gmem, phys_page0_new + 0x008u, 0x99999999u);
		mock_write_le32(&gmem, phys_page0_new + 0x00cu, (30u << 16) | 32u);
		mock_write_le32(&gmem, phys_page0_new + 0x010u, (2u << 16) | 2u);
		mock_write_le32(&gmem, phys_page0_new + 0x014u, 0x80000000u);
		const uint64_t reads_before_launch2 = gmem.read_calls;
		AtiRage128ProbeWrite(&gart_dev, gart_dev.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&gart_dev, gart_dev.base + ATI_RAGE128_PM4_FIFO_HI, 4,
		                     pci_bus32(gpu_page0));
		AtiRage128ProbeWrite(&gart_dev, gart_dev.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(6u));
		CHECK(gart_dev.pm4_gart_failures == 0u);
		CHECK(gart_dev.pm4_2d_paint_multi_accepted == 3u);
		CHECK(px8(30u, 32u) == 0x99u && px8(31u, 33u) == 0x99u);
		CHECK(raster_vram_calls == 2u);
		/* Steady-state 6-dword launch: 1 PTE + 5 (0x9a single-pass) + 1 (NOP) = 7. */
		CHECK(gmem.read_calls - reads_before_launch2 == 7u);

		/* Page crossing from valid GPU page 0x11 into unmapped GPU page 0x12
		 * must fail cleanly without reusing the stale MRU physical page. */
		mock_write_le32(&gmem, phys_page1 + 0xffcu, 0x80000000u); /* valid NOP on page 0x11 */
		AtiRage128ProbeWrite(&gart_dev, gart_dev.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&gart_dev, gart_dev.base + ATI_RAGE128_PM4_FIFO_HI, 4,
		                     pci_bus32(gpu_page1 + 0xffcu));
		AtiRage128ProbeWrite(&gart_dev, gart_dev.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(2u));
		CHECK(gart_dev.pm4_gart_failures == 1u);
		CHECK(gart_dev.pm4_precursor_total == 0u);
	}

	/* pm4_present_tick adaptive polling: steady seconds back off without missing
	 * interval transitions, and a 3D target generation change polls immediately. */
	{
		struct AdaptiveClockState {
			uint64_t current_second;
			uint64_t calls;
		} clk = {10u, 0u};
		auto clock_fn = [](void *opaque) -> uint64_t {
			AdaptiveClockState *s = (AdaptiveClockState *)opaque;
			s->calls++;
			return s->current_second;
		};
		static AtiRage128ProbeDevice pdev = {};
		static MockGuestMemory pmem = {};
		MockPrim pprim = {};
		MockPresentation pprobe = {};
		pprobe.census_ok = true;
		pmem.base = 0x19000000u;
		AtiRage128ProbeInit(&pdev);
		AtiRage128ProbeBindPM4Observer(&pdev, true, mock_read_le32, &pmem,
		                              NULL, NULL);
		AtiRage128ProbeBindPM43D(&pdev, true, mock_prim32, &pprim);
		pdev.pm4_vc_fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
		pdev.pm4_vc_fpu_setup_valid = true;
		AtiRage128ProbeBindPM4Presentation(
		    &pdev, clock_fn, &clk, mock_present_census, &pprobe,
		    mock_present_capture, &pprobe);
		const uint32_t pgpu = 0x00020000u;
		const uint32_t pphys = pmem.base + 0x2000u;
		mock_write_le32(&pmem, pmem.base + (pgpu >> 12) * 4u, pphys | 1u);
		AtiRage128ProbeWrite(&pdev, pdev.base + ATI_RAGE128_PCI_GART_PAGE, 4,
		                     pci_bus32(pmem.base));
		for (uint32_t i = 0u; i < 200u; ++i)
			mock_write_le32(&pmem, pphys + i * 4u, 0x80000000u);
		auto submit_nops = [&](uint32_t words) {
			AtiRage128ProbeWrite(&pdev, pdev.base + ATI_RAGE128_PM4_FIFO_LO, 4,
			                     pci_bus32(0x000101ceu));
			AtiRage128ProbeWrite(&pdev, pdev.base + ATI_RAGE128_PM4_FIFO_HI, 4,
			                     pci_bus32(pgpu));
			AtiRage128ProbeWrite(&pdev, pdev.base + ATI_RAGE128_PM4_FIFO_LO, 4,
			                     pci_bus32(words));
		};
		/* 200 steady-second packets: first ~17 poll every packet, then exponential
		 * backoff skips most calls while keeping interval count 0. */
		submit_nops(200u);
		CHECK(clk.calls >= 17u && clk.calls < 40u);
		CHECK(pdev.pm4_present_interval_total == 0u);
		CHECK(pdev.pm4_present_poll_skip > 0u);

		/* Advance clock to 11 while poll_skip is nonzero: within <= 512 packets,
		 * poll_skip drains, detects second=11, records interval, and resets backoff. */
		clk.current_second = 11u;
		const uint64_t calls_before_11 = clk.calls;
		for (int round = 0; round < 3 && pdev.pm4_present_interval_total == 0u; ++round)
			submit_nops(200u);
		CHECK(pdev.pm4_present_interval_total == 1u);
		CHECK(pdev.pm4_present_intervals[0].second == 11u);
		CHECK(clk.calls > calls_before_11);

		/* Re-arm backoff at second=11, then verify a 3D target generation commit
		 * (0x25 prim) forces the very next packet to poll immediately. */
		for (int round = 0; round < 2; ++round)
			submit_nops(200u);
		CHECK(pdev.pm4_present_poll_skip > 0u);
		uint32_t idx = 0u;
		mock_write_le32(&pmem, pphys + idx++ * 4u, 0x000b0720u);
		const uint32_t ctx[ATI_RAGE128_3D_CONTEXT_DWORDS] = {
		    0x0a036600u, 0x52cc33ffu, 0u, 0x01df027fu,
		    0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
		};
		for (unsigned i = 0u; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i)
			mock_write_le32(&pmem, pphys + idx++ * 4u, ctx[i]);
		mock_write_le32(&pmem, pphys + idx++ * 4u, 0xc0022500u);
		mock_write_le32(&pmem, pphys + idx++ * 4u, ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
		mock_write_le32(&pmem, pphys + idx++ * 4u, ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
		mock_write_le32(&pmem, pphys + idx++ * 4u, 0u);
		mock_write_le32(&pmem, pphys + idx++ * 4u, 0x80000000u); /* NOP right after 0x25 */
		if ((idx & 1u) != 0u)
			mock_write_le32(&pmem, pphys + idx++ * 4u, 0x80000000u);
		clk.current_second = 99u;
		submit_nops(idx);
		CHECK(pdev.pm4_present_target.valid && pdev.pm4_present_target.generation == 1u);
		CHECK(pdev.pm4_present_interval_total >= 2u);
		CHECK(pdev.pm4_present_intervals[pdev.pm4_present_interval_total - 1u].second == 99u);
		CHECK(pdev.pm4_present_capture_armed);
	}

	/* Clean-room Rage 128 Pro alpha compare, fog LUT, and FOG_TABLE PM4/MMIO/SaveState parity. */
	{
		CHECK(!AtiRage128AlphaCompare(0u, 255u, 0u));
		CHECK(AtiRage128AlphaCompare(1u, 10u, 11u) && !AtiRage128AlphaCompare(1u, 11u, 11u));
		CHECK(AtiRage128AlphaCompare(2u, 11u, 11u) && !AtiRage128AlphaCompare(2u, 12u, 11u));
		CHECK(AtiRage128AlphaCompare(3u, 42u, 42u) && !AtiRage128AlphaCompare(3u, 41u, 42u));
		CHECK(AtiRage128AlphaCompare(4u, 42u, 42u) && !AtiRage128AlphaCompare(4u, 41u, 42u));
		CHECK(AtiRage128AlphaCompare(5u, 43u, 42u) && !AtiRage128AlphaCompare(5u, 42u, 42u));
		CHECK(AtiRage128AlphaCompare(6u, 41u, 42u) && !AtiRage128AlphaCompare(6u, 42u, 42u));
		CHECK(AtiRage128AlphaCompare(7u, 0u, 255u));

		uint8_t lut[ATI_RAGE128_FOG_TABLE_ENTRIES] = {};
		for (uint32_t i = 0u; i < ATI_RAGE128_FOG_TABLE_ENTRIES; ++i)
			lut[i] = (uint8_t)(255u - i);
		CHECK(fabsf(AtiRage128LookupFogTable(lut, -0.25f) - 1.0f) < 1e-6f);
		CHECK(fabsf(AtiRage128LookupFogTable(lut, 1.5f) - 0.0f) < 1e-6f);
		CHECK(fabsf(AtiRage128LookupFogTable(lut, 128.0f / 255.0f) - (127.0f / 255.0f)) < 1e-5f);
		CHECK(fabsf(AtiRage128LookupFogTable(lut, 0.5f / 255.0f) - (254.5f / 255.0f)) < 1e-5f);

		static AtiRage128ProbeDevice fdev = {};
		static MockGuestMemory fmem = {};
		MockPrim fprim = {};
		fmem.base = 0x1a000000u;
		AtiRage128ProbeInit(&fdev);
		AtiRage128ProbeBindPM4Observer(&fdev, true, mock_read_le32, &fmem,
		                              NULL, NULL);
		AtiRage128ProbeBindPM43D(&fdev, true, mock_prim32, &fprim);
		fdev.pm4_vc_fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
		fdev.pm4_vc_fpu_setup_valid = true;
		CHECK(!fdev.pm4_fog_table_valid);

		const uint32_t fgpu = 0x00030000u;
		const uint32_t fphys = fmem.base + 0x4000u;
		mock_write_le32(&fmem, fmem.base + (fgpu >> 12) * 4u, fphys | 1u);
		AtiRage128ProbeWrite(&fdev, fdev.base + ATI_RAGE128_PCI_GART_PAGE, 4,
		                     pci_bus32(fmem.base));

		uint32_t idx = 0u;
		/* FOG_TABLE_INDEX = 2 (sequential Type-0 header count=0, reg = 0x1a14>>2) */
		mock_write_le32(&fmem, fphys + idx++ * 4u, (ATI_RAGE128_FOG_TABLE_INDEX >> 2u));
		mock_write_le32(&fmem, fphys + idx++ * 4u, 2u);
		/* ONE_REG_WR (bit 15) 3 dwords into FOG_TABLE_DATA (reg = 0x1a18>>2), indices 2,3,4 */
		mock_write_le32(&fmem, fphys + idx++ * 4u,
		                (2u << 16u) | (1u << 15u) | (ATI_RAGE128_FOG_TABLE_DATA >> 2u));
		mock_write_le32(&fmem, fphys + idx++ * 4u, 0x12u);
		mock_write_le32(&fmem, fphys + idx++ * 4u, 0x34u);
		mock_write_le32(&fmem, fphys + idx++ * 4u, 0x56u);
		/* 3D context + prim32 to observe fog_table callback payload. */
		mock_write_le32(&fmem, fphys + idx++ * 4u, 0x000b0720u);
		const uint32_t ctx[ATI_RAGE128_3D_CONTEXT_DWORDS] = {
		    0x0a036600u, 0x52cc33ffu, 0u, 0x01df027fu,
		    0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u
		};
		for (unsigned i = 0u; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i)
			mock_write_le32(&fmem, fphys + idx++ * 4u, ctx[i]);
		mock_write_le32(&fmem, fphys + idx++ * 4u, 0xc0022500u);
		mock_write_le32(&fmem, fphys + idx++ * 4u, ATI_RAGE128_681_VC_FORMAT_ALPHA_ST);
		mock_write_le32(&fmem, fphys + idx++ * 4u, ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING);
		mock_write_le32(&fmem, fphys + idx++ * 4u, 0u);
		if ((idx & 1u) != 0u)
			mock_write_le32(&fmem, fphys + idx++ * 4u, 0x80000000u);

		AtiRage128ProbeWrite(&fdev, fdev.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&fdev, fdev.base + ATI_RAGE128_PM4_FIFO_HI, 4,
		                     pci_bus32(fgpu));
		AtiRage128ProbeWrite(&fdev, fdev.base + ATI_RAGE128_PM4_FIFO_LO, 4,
		                     pci_bus32(idx));
		CHECK(fdev.pm4_fog_table_valid);
		CHECK(fdev.pm4_fog_table_index == 5u);
		CHECK(fprim.calls == 1u && fprim.fog_table_valid);
		CHECK(fprim.fog_table[2] == 0x12u && fprim.fog_table[3] == 0x34u &&
		      fprim.fog_table[4] == 0x56u);

		/* MMIO wraparound check: index 255 -> write wraps to 0. */
		AtiRage128ProbeWrite(&fdev, fdev.base + ATI_RAGE128_FOG_TABLE_INDEX, 4,
		                     pci_bus32(255u));
		AtiRage128ProbeWrite(&fdev, fdev.base + ATI_RAGE128_FOG_TABLE_DATA, 4,
		                     pci_bus32(0x9au));
		CHECK(fdev.pm4_fog_table[255] == 0x9au && fdev.pm4_fog_table_index == 0u);

		fdev.r2d_gui = 0x12345678u;
		DeviceStateWriter writer;
		CHECK(fdev.SaveState(writer));
		CHECK(writer.Finalized());
		AtiRage128ProbeInit(&fdev);
		CHECK(!fdev.pm4_fog_table_valid && fdev.pm4_fog_table[2] == 0u);
		DeviceStateReader reader(writer.Data());
		CHECK(fdev.LoadState(reader));
		CHECK(fdev.pm4_fog_table_valid && fdev.pm4_fog_table[2] == 0x12u &&
		      fdev.pm4_fog_table[255] == 0x9au && fdev.r2d_gui == 0x12345678u);

		/* Backward-compatibility fixture: pre-L7 v1 blob omits the 261-byte fog tail. */
		const size_t v2_tail = 4u + 1u + ATI_RAGE128_FOG_TABLE_ENTRIES;
		CHECK(writer.Data().size() > DEVICE_STATE_BLOCK_HEADER_SIZE + v2_tail);
		std::vector<uint8_t> v1_blob(writer.Data().begin(),
		                             writer.Data().end() - v2_tail);
		const uint32_t v1_payload = (uint32_t)(v1_blob.size() - DEVICE_STATE_BLOCK_HEADER_SIZE);
		v1_blob[4] = 1u;
		v1_blob[5] = 0u;
		v1_blob[8] = (uint8_t)(v1_payload & 0xffu);
		v1_blob[9] = (uint8_t)((v1_payload >> 8) & 0xffu);
		v1_blob[10] = (uint8_t)((v1_payload >> 16) & 0xffu);
		v1_blob[11] = (uint8_t)((v1_payload >> 24) & 0xffu);
		fdev.pm4_fog_table_index = 77u;
		fdev.pm4_fog_table_valid = true;
		fdev.pm4_fog_table[2] = 0xeeu;
		fdev.r2d_gui = 0u;
		DeviceStateReader v1_reader(v1_blob);
		CHECK(fdev.LoadState(v1_reader));
		CHECK(fdev.r2d_gui == 0x12345678u);
		CHECK(fdev.pm4_fog_table_index == 0u && !fdev.pm4_fog_table_valid &&
		      fdev.pm4_fog_table[2] == 0u);

		/* Unknown future version (v4) fails closed. */
		v1_blob[4] = 4u;
		DeviceStateReader bad_reader(v1_blob);
		CHECK(!fdev.LoadState(bad_reader));

		/* v3 state roundtrip preserves nonzero r2d_cmp_valid and r2d_sc_valid. */
		AtiRage128ProbeInit(&fdev);
		fdev.r2d_cmp_control = 0x01000004u;
		fdev.r2d_cmp_src = 0x00aabbccu;
		fdev.r2d_cmp_dst = 0x00112233u;
		fdev.r2d_cmp_mask = 0x00ffffffu;
		fdev.r2d_cmp_valid = 0xfu;
		fdev.r2d_sc_left = 4u;
		fdev.r2d_sc_right = 63u;
		fdev.r2d_sc_top = 8u;
		fdev.r2d_sc_bottom = 47u;
		fdev.r2d_sc_valid = 0xfu;
		DeviceStateWriter v3_writer;
		CHECK(fdev.SaveState(v3_writer));
		CHECK(v3_writer.Finalized());
		AtiRage128ProbeInit(&fdev);
		CHECK(fdev.r2d_cmp_valid == 0u && fdev.r2d_sc_valid == 0u);
		DeviceStateReader v3_reader(v3_writer.Data());
		CHECK(fdev.LoadState(v3_reader));
		CHECK(fdev.r2d_cmp_valid == 0xfu &&
		      fdev.r2d_cmp_control == 0x01000004u &&
		      fdev.r2d_cmp_src == 0x00aabbccu &&
		      fdev.r2d_cmp_dst == 0x00112233u &&
		      fdev.r2d_cmp_mask == 0x00ffffffu &&
		      fdev.r2d_sc_valid == 0xfu &&
		      fdev.r2d_sc_left == 4u && fdev.r2d_sc_right == 63u &&
		      fdev.r2d_sc_top == 8u && fdev.r2d_sc_bottom == 47u);
	}

	/* Direct guest-RAM window + 0x9a / 0x91 steady-state 2D fast-path parity. */
	{
		static AtiRage128ProbeDevice d = {};
		static MockGuestMemory m = {};
		const uint32_t stream_0x9a[] = {
		    0x000105b8u, 0x00008000u, 0x00000050u, /* DEFAULT_OFFSET/PITCH (640px) */
		    0x000005b0u, 0x00000000u,              /* DP_DATATYPE */
		    0x00000598u, 0x01df027fu,              /* DEFAULT_SC_BOTTOM_RIGHT */
		    0xc0039a00u, 0x72f032d0u, 0x0000005au, 0x00040005u, 0x00080006u,
		    0xc0039a00u, 0x72f032d0u, 0x0000003cu, 0x00100012u, 0x00040003u,
		};
		raster_device(&d, &m, true);
		AtiRage128ProbeSetGuestRAMWindow(&d, m.bytes, m.base, sizeof(m.bytes));
		g2d_launch(&d, &m, stream_0x9a, sizeof(stream_0x9a) / sizeof(stream_0x9a[0]));
		CHECK(m.read_calls == 0u);
		CHECK(d.pm4_2d_paint_multi_accepted == 2u);
		CHECK(raster_vram[0x8000u + 5u * 640u + 4u] == 0x5au);
		CHECK(raster_vram[0x8000u + 18u * 640u + 16u] == 0x3cu);

		/* Partial RAM window covers GART page 0 but falls back cleanly to callback for +0x2000 IB. */
		raster_device(&d, &m, true);
		AtiRage128ProbeSetGuestRAMWindow(&d, m.bytes, m.base, 0x2000u);
		g2d_launch(&d, &m, stream_0x9a, sizeof(stream_0x9a) / sizeof(stream_0x9a[0]));
		CHECK(m.read_calls > 0u);
		CHECK(d.pm4_2d_paint_multi_accepted == 2u);
		CHECK(raster_vram[0x8000u + 18u * 640u + 16u] == 0x3cu);

		/* Reset preserves guest RAM window binding. */
		AtiRage128ProbeReset(&d);
		CHECK(d.guest_ram_host == m.bytes && d.guest_ram_base == m.base &&
		      d.guest_ram_size == 0x2000u);

		/* Steady-state 0x9a fast-path after filling sample buffer + fallback cases
		 * (multi-rect 0xc0059a00, OOB 0x4000, clipped rect, Z-context active). */
		raster_device(&d, &m, true);
		d.pm4_depth_clear_enabled = true;
		AtiRage128ProbeSetGuestRAMWindow(&d, m.bytes, m.base, sizeof(m.bytes));
		std::vector<uint32_t> batch9a = {
		    0x000105b8u, 0x00008000u, 0x00000050u,
		    0x00000598u, 0x01df027fu,
		};
		const uint32_t warm_total = ATI_RAGE128_PM4_PAINT_MULTI_SAMPLES + 4u;
		for (uint32_t i = 0u; i < warm_total; ++i) {
			batch9a.push_back(0xc0039a00u);
			batch9a.push_back(0x72f032d0u);
			batch9a.push_back(0x10u + i);
			batch9a.push_back((20u << 16) | 20u);
			batch9a.push_back((2u << 16) | 2u);
		}
		/* 32bpp 1-rect + clipped rect + 2-rect (7 words) + OOB reject (0x4000). */
		batch9a.insert(batch9a.end(), {
		    0xc0039a00u, 0x72f036d0u, 0x00112233u, (30u << 16) | 30u, (4u << 16) | 4u,
		    0xc0039a00u, 0x72f032d0u, 0x0000007eu, (638u << 16) | 478u, (10u << 16) | 10u,
		    0xc0059a00u, 0x72f032d0u, 0x00000042u, (1u << 16) | 1u, (2u << 16) | 2u,
		        (5u << 16) | 1u, (2u << 16) | 2u,
		    0xc0039a00u, 0x72f032d0u, 0x00000099u, (0x4000u << 16) | 0u, (1u << 16) | 1u,
		});
		/* Author Z_OFFSET + Z_PITCH to force fallback to sample Z tracking. */
		batch9a.insert(batch9a.end(), {
		    0x000b0720u,
		    0x00008000u, 0u, 0u, 0x01df027fu, 0u, 0u, 0u, 0u,
		    0x00100000u, 0x00000050u, 0u, 0u,
		    0xc0039a00u, 0x72f032d0u, 0x00000055u, (40u << 16) | 40u, (2u << 16) | 2u,
		});
		g2d_launch(&d, &m, batch9a.data(), (uint32_t)batch9a.size());
		CHECK(m.read_calls == 0u);
		CHECK(d.pm4_paint_multi_total == warm_total + 5u);
		CHECK(d.pm4_paint_multi_family[ATI_RAGE128_PAINT_MULTI_DEFAULT_DST] == warm_total + 4u);
		CHECK(d.pm4_paint_multi_family[ATI_RAGE128_PAINT_MULTI_OTHER] == 1u);
		CHECK(d.pm4_depth_clear_rejected == warm_total + 5u);
		CHECK(d.pm4_2d_paint_multi_accepted == warm_total + 4u);
		CHECK(d.pm4_2d_paint_multi_rejected == 1u);
		CHECK(d.pm4_paint_multi_z_valid == 1u);
		CHECK(d.pm4_type3_opcodes[0x9au] == warm_total + 5u);
		CHECK(raster_vram[0x8000u + 20u * 640u + 20u] == 0x10u + (warm_total - 1u));
		CHECK(raster_vram[0x8000u + 479u * 640u + 639u] == 0x7eu);
		CHECK(raster_vram[0x8000u + 1u * 640u + 5u] == 0x42u);
		CHECK(raster_vram[0x8000u + 40u * 640u + 40u] == 0x55u);
		CHECK(raster_vram[0x8000u + 30u * 640u * 4u + 30u * 4u + 1u] == 0x11u);
		CHECK(raster_vram[0x8000u + 30u * 640u * 4u + 30u * 4u + 2u] == 0x22u);
		CHECK(raster_vram[0x8000u + 30u * 640u * 4u + 30u * 4u + 3u] == 0x33u);

		/* 0x91 fast-path vs general-path byte-for-byte & counter parity. */
		static AtiRage128ProbeDevice fast_d = {}, ref_d = {};
		static MockGuestMemory m_fast = {}, m_ref = {};
		struct FillLog {
			std::vector<uint64_t> ops;
			static bool f15(void *op, uint32_t off, uint32_t pitch,
			                uint16_t x, uint16_t y, uint16_t w, uint16_t h,
			                uint16_t c) {
				auto *l = (FillLog *)op;
				l->ops.push_back(15u);
				l->ops.push_back(off); l->ops.push_back(pitch);
				l->ops.push_back(x); l->ops.push_back(y);
				l->ops.push_back(w); l->ops.push_back(h); l->ops.push_back(c);
				return true;
			}
			static bool f32(void *op, uint32_t off, uint32_t pitch,
			                uint32_t x, uint32_t y, uint32_t w, uint32_t h,
			                uint32_t c) {
				auto *l = (FillLog *)op;
				l->ops.push_back(32u);
				l->ops.push_back(off); l->ops.push_back(pitch);
				l->ops.push_back(x); l->ops.push_back(y);
				l->ops.push_back(w); l->ops.push_back(h); l->ops.push_back(c);
				return true;
			}
			static bool fany(void *op, uint32_t off, uint32_t pitch, uint32_t bpp,
			                 uint32_t x, uint32_t y, uint32_t w, uint32_t h,
			                 uint32_t c) {
				auto *l = (FillLog *)op;
				l->ops.push_back(100u + bpp);
				l->ops.push_back(off); l->ops.push_back(pitch);
				l->ops.push_back(x); l->ops.push_back(y);
				l->ops.push_back(w); l->ops.push_back(h); l->ops.push_back(c);
				return true;
			}
		} log_fast, log_ref;
		auto noop_decision = [](void *, const AtiRage128PM4PaintDecision *) {};

		auto setup_91 = [&](AtiRage128ProbeDevice *dev, MockGuestMemory *mem,
		                    FillLog *fl, bool bypass_fast) {
			memset(mem, 0, sizeof(*mem));
			mem->base = 0x10000000u;
			AtiRage128ProbeInit(dev);
			AtiRage128ProbeBindPM4Observer(dev, true, mock_read_le32, mem, NULL, NULL);
			AtiRage128ProbeSetGuestRAMWindow(dev, mem->bytes, mem->base, sizeof(mem->bytes));
			AtiRage128ProbeBindPM42D(dev, true, FillLog::f32, fl, g2d_copy, NULL, NULL, NULL);
			AtiRage128ProbeBindPM4Paint15(dev, true, FillLog::f15, fl);
			AtiRage128ProbeBindPM4General(dev, true, FillLog::fany, fl, NULL, NULL);
			if (bypass_fast)
				AtiRage128ProbeBindPM4PaintDecision(dev, noop_decision, NULL);
		};
		setup_91(&fast_d, &m_fast, &log_fast, false);
		setup_91(&ref_d, &m_ref, &log_ref, true);
		const uint32_t batch91[] = {
		    0x000105b8u, 0x00008000u, 0x00000050u,
		    0x00000598u, 0x01df027fu,
		    /* First 0x91 captures sample[1]; subsequent hits take fast path. */
		    0xc0039100u, 0x72f032d0u, 0x0000002au, 0x00010002u, 0x00050006u,
		    0xc0039100u, 0x72f032d0u, 0x2b2b2b2bu, 0x00020003u, 0x00080009u,
		    0xc0039100u, 0x72f033d0u, 0x12341234u, 0x00030004u, 0x000a000bu,
		    0xc0039100u, 0x72f036d0u, 0x00abcdefu, 0x00100020u, 0x00300040u,
		    /* Switch pitch to 0x68 (800x600 / 832 stride): 15bpp routes via fill_any. */
		    0x000105b8u, 0x00008000u, 0x00000068u,
		    0xc0039100u, 0x72f033d0u, 0x23452345u, 0x00040005u, 0x000c000du,
		    /* Invalid color fallback (rejects). */
		    0xc0039100u, 0x72f036d0u, 0xff000001u, 0x00010001u, 0x00040004u,
		    /* Out-of-bounds rect fallback (rejects). */
		    0xc0039100u, 0x72f032d0u, 0x00000011u, 0x00000000u, 0x00100400u,
		};
		g2d_launch(&fast_d, &m_fast, batch91, sizeof(batch91) / sizeof(batch91[0]));
		g2d_launch(&ref_d, &m_ref, batch91, sizeof(batch91) / sizeof(batch91[0]));
		CHECK(m_fast.read_calls == 0u);
		CHECK(log_fast.ops == log_ref.ops && log_fast.ops.size() == 5u * 8u);
		CHECK(fast_d.pm4_type3_opcodes[0x91u] == ref_d.pm4_type3_opcodes[0x91u]);
		CHECK(fast_d.pm4_type3_other == ref_d.pm4_type3_other);
		CHECK(fast_d.pm4_2d_paint_accepted == ref_d.pm4_2d_paint_accepted &&
		      fast_d.pm4_2d_paint_accepted == 5u);
		CHECK(fast_d.pm4_2d_paint_rejected == ref_d.pm4_2d_paint_rejected &&
		      fast_d.pm4_2d_paint_rejected == 2u);
		CHECK(fast_d.pm4_paint_decision_seq == ref_d.pm4_paint_decision_seq);
		CHECK(fast_d.pm4_paint_accept_total == ref_d.pm4_paint_accept_total);
		CHECK(fast_d.pm4_paint_reject_total == ref_d.pm4_paint_reject_total);
		CHECK(fast_d.pm4_words_scanned == ref_d.pm4_words_scanned);
		CHECK(fast_d.r2d_write_mask == ref_d.r2d_write_mask);
		CHECK(fast_d.r2d_cmp_control == ref_d.r2d_cmp_control);
		for (uint64_t i = 0u; i < fast_d.pm4_paint_accept_total; ++i) {
			CHECK(memcmp(&fast_d.pm4_paint_accepts[i],
			             &ref_d.pm4_paint_accepts[i],
			             sizeof(AtiRage128PM4PaintDecision)) == 0);
		}
		for (uint64_t i = 0u; i < fast_d.pm4_paint_reject_total; ++i) {
			CHECK(memcmp(&fast_d.pm4_paint_rejects[i],
			             &ref_d.pm4_paint_rejects[i],
			             sizeof(AtiRage128PM4PaintDecision)) == 0);
		}
	}

	/* Slice 3 unit tests: ati_r128_fill_span(bpp=1, count=0..33, off=1..8)
	 * with guard canaries, plus 4 KiB page-crossing, straddling, and
	 * unaligned last-page 0x9a/0x91 packet parity against generic path. */
	{
		for (uint32_t off = 1u; off <= 8u; ++off) {
			for (uint32_t count = 0u; count <= 33u; ++count) {
				uint8_t buf[64];
				memset(buf, 0x5au, sizeof(buf));
				const uint8_t val = (uint8_t)(0x80u + count + off);
				ati_r128_fill_span(buf + off, count, 1u, val);
				for (uint32_t i = 0u; i < off; ++i)
					CHECK(buf[i] == 0x5au);
				for (uint32_t i = 0u; i < count; ++i)
					CHECK(buf[off + i] == val);
				for (uint32_t i = off + count; i < sizeof(buf); ++i)
					CHECK(buf[i] == 0x5au);
			}
		}
	}
	{
		static AtiRage128ProbeDevice fast_d = {}, ref_d = {};
		static MockGuestMemory m_fast = {}, m_ref = {};
		static uint8_t vram_fast[0x80000u], vram_ref[0x80000u];
		struct VramAndFillLog {
			uint8_t *vram;
			size_t vram_size;
			std::vector<uint64_t> ops;
			static bool get_vram(void *op, uint8_t **b, size_t *sz) {
				auto *v = (VramAndFillLog *)op;
				*b = v->vram;
				*sz = v->vram_size;
				return true;
			}
			static bool fany(void *op, uint32_t off, uint32_t pitch, uint32_t bpp,
			                 uint32_t x, uint32_t y, uint32_t w, uint32_t h,
			                 uint32_t c) {
				auto *v = (VramAndFillLog *)op;
				v->ops.push_back(bpp);
				v->ops.push_back(off); v->ops.push_back(pitch);
				v->ops.push_back(x); v->ops.push_back(y);
				v->ops.push_back(w); v->ops.push_back(h); v->ops.push_back(c);
				return true;
			}
		};
		memset(vram_fast, 0x11, sizeof(vram_fast));
		memset(vram_ref, 0x11, sizeof(vram_ref));
		VramAndFillLog log_fast = { vram_fast, sizeof(vram_fast), {} };
		VramAndFillLog log_ref = { vram_ref, sizeof(vram_ref), {} };

		auto setup_slice3 = [&](AtiRage128ProbeDevice *dev, MockGuestMemory *mem,
		                        VramAndFillLog *vl, bool generic_ref) {
			memset(mem, 0, sizeof(*mem));
			mem->base = 0x10000000u;
			AtiRage128ProbeInit(dev);
			AtiRage128ProbeBindPM4Observer(dev, true, mock_read_le32, mem, NULL, NULL);
			if (!generic_ref)
				AtiRage128ProbeSetGuestRAMWindow(dev, mem->bytes, mem->base, sizeof(mem->bytes));
			else
				dev->access_ring_enabled = true; /* Forces true generic 2D path. */
			AtiRage128ProbeBindPM42D(dev, true, g2d_fill32, NULL, g2d_copy, NULL, NULL, NULL);
			AtiRage128ProbeBindPM4General(dev, true, VramAndFillLog::fany, vl, NULL, NULL);
			AtiRage128ProbeBindPM4Raster(dev, VramAndFillLog::get_vram, vl);
		};
		setup_slice3(&fast_d, &m_fast, &log_fast, false);
		setup_slice3(&ref_d, &m_ref, &log_ref, true);

		/* Build indirect buffer spanning GART pages 0x000ca000 and 0x000cb000. */
		const uint32_t warm_n = ATI_RAGE128_PM4_PAINT_MULTI_SAMPLES;
		std::vector<uint32_t> ring(1036u, 0x80000000u);
		ring[0] = 0x000105b8u; ring[1] = 0x00008000u; ring[2] = 0x00000050u;
		ring[3] = 0x000005b0u; ring[4] = 0x00000000u;
		ring[5] = 0x00000598u; ring[6] = 0x01df027fu;
		uint32_t idx = 7u;
		for (uint32_t k = 0u; k < warm_n; ++k) {
			ring[idx++] = 0xc0039a00u;
			ring[idx++] = 0x72f032d0u;
			ring[idx++] = 0x00000020u + k;
			ring[idx++] = (2u << 16) | 2u;
			ring[idx++] = (4u << 16) | 2u;
		}
		ring[idx++] = 0xc0039100u; ring[idx++] = 0x72f032d0u;
		ring[idx++] = 0x00000044u; ring[idx++] = 0x00010001u; ring[idx++] = 0x00030003u;
		/* Packet A (page 0): 0x9a 8bpp solid PATCOPY narrow fill */
		ring[1018] = 0xc0039a00u;
		ring[1019] = 0x72f032d0u;
		ring[1020] = 0x00000033u;
		ring[1021] = (10u << 16) | 20u;
		ring[1022] = (12u << 16) | 6u;
		/* Packet B (straddles page 0 -> 1): 0x91 8bpp solid paint */
		ring[1023] = 0xc0039100u;
		ring[1024] = 0x72f032d0u;
		ring[1025] = 0x00000077u;
		ring[1026] = (4u << 16) | 8u;
		ring[1027] = (14u << 16) | 24u;
		/* Packet C (page 1): 0x9a 8bpp solid PATCOPY full-row contiguous span */
		ring[1028] = 0xc0039a00u;
		ring[1029] = 0x72f032d0u;
		ring[1030] = 0x00000099u;
		ring[1031] = (0u << 16) | 30u;
		ring[1032] = (640u << 16) | 2u;
		auto launch_two_pages = [&](AtiRage128ProbeDevice *dev, MockGuestMemory *mem) {
			const uint32_t gpu_offset = 0x000ca000u;
			const uint32_t command_phys = mem->base + 0x2000u;
			mock_write_le32(mem, mem->base + (gpu_offset >> 12) * 4u, command_phys | 1u);
			mock_write_le32(mem, mem->base + ((gpu_offset + 0x1000u) >> 12) * 4u,
			                (command_phys + 0x1000u) | 1u);
			for (uint32_t i = 0; i < (uint32_t)ring.size(); ++i)
				mock_write_le32(mem, command_phys + i * 4u, ring[i]);
			AtiRage128ProbeWrite(dev, dev->base + ATI_RAGE128_PCI_GART_PAGE, 4, pci_bus32(mem->base));
			AtiRage128ProbeWrite(dev, dev->base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
			AtiRage128ProbeWrite(dev, dev->base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(gpu_offset));
			AtiRage128ProbeWrite(dev, dev->base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32((uint32_t)ring.size()));
		};
		launch_two_pages(&fast_d, &m_fast);
		launch_two_pages(&ref_d, &m_ref);
		CHECK(m_fast.read_calls == 0u);
		CHECK(m_ref.read_calls > 0u);
		CHECK(memcmp(vram_fast, vram_ref, sizeof(vram_fast)) == 0);
		CHECK(log_fast.ops == log_ref.ops && log_fast.ops.size() == 16u);
		CHECK(fast_d.pm4_paint_multi_total == ref_d.pm4_paint_multi_total);
		CHECK(fast_d.pm4_2d_paint_multi_accepted == ref_d.pm4_2d_paint_multi_accepted &&
		      fast_d.pm4_2d_paint_multi_accepted == warm_n + 2u);
		CHECK(fast_d.pm4_2d_paint_accepted == ref_d.pm4_2d_paint_accepted &&
		      fast_d.pm4_2d_paint_accepted == 2u);
		CHECK(fast_d.pm4_words_scanned == ref_d.pm4_words_scanned);
		CHECK(fast_d.pm4_gart_failures == 0u && ref_d.pm4_gart_failures == 0u);

		/* Unaligned pm4_indoff (page_off == 0xffd) on the final 4 KiB page
		 * of guest_ram_size must fall back rather than read past guest_ram_host. */
		static AtiRage128ProbeDevice edge_d = {};
		static MockGuestMemory edge_m = {};
		AtiRage128ProbeInit(&edge_d);
		edge_m.base = 0x10000000u;
		AtiRage128ProbeBindPM4Observer(&edge_d, true, mock_read_le32, &edge_m, NULL, NULL);
		AtiRage128ProbeSetGuestRAMWindow(&edge_d, edge_m.bytes, edge_m.base, 0x3000u);
		const uint32_t edge_gpu = 0x000ccffdu;
		const uint32_t p0 = edge_m.base + 0x2000u;
		const uint32_t p1 = edge_m.base + 0x3000u;
		mock_write_le32(&edge_m, edge_m.base + (0x000cc000u >> 12) * 4u, p0 | 1u);
		mock_write_le32(&edge_m, edge_m.base + (0x000cd000u >> 12) * 4u, p1 | 1u);
		mock_write_le32(&edge_m, p0 + 0xffdu, 0x80000000u);
		mock_write_le32(&edge_m, p1 + 0x001u, 0x80000000u);
		AtiRage128ProbeWrite(&edge_d, edge_d.base + ATI_RAGE128_PCI_GART_PAGE, 4, pci_bus32(edge_m.base));
		AtiRage128ProbeWrite(&edge_d, edge_d.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&edge_d, edge_d.base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(edge_gpu));
		AtiRage128ProbeWrite(&edge_d, edge_d.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(2u));
		CHECK(edge_m.read_calls > 0u);
		CHECK(edge_d.pm4_words_scanned == 2u && edge_d.pm4_gart_failures == 0u);
	}

	/* ---- Wave 2B Phase 1: Brush 0 (MONO_FG_BG), general 0x9b, 0x9c, crossability ---- */
	{
		static AtiRage128ProbeDevice d = {};
		static MockGuestMemory m;
		/* 1. Brush 0 (ATI_RAGE128_BRUSH_MONO_FG_BG) across 8, 15, 16, 32 bpp + nonzero BRUSH_Y_X. */
		const unsigned bpps[4] = {1u, 2u, 2u, 4u};
		const uint32_t dtypes[4] = {2u, 3u, 4u, 6u};
		const uint32_t frgds[4] = {0xaau, 0x7c007c00u, 0xf800f800u, 0x00112233u};
		const uint32_t bkgds[4] = {0x55u, 0x03e003e0u, 0x07e007e0u, 0x00445566u};
		for (unsigned idx = 0u; idx < 4u; ++idx) {
			raster_device(&d, &m, true);
			const uint32_t gui = 0x72f00000u | (dtypes[idx] << 8u);
			const uint32_t pkt[] = {
			    0xc0079100u, gui, frgds[idx], bkgds[idx],
			    0x0f0f0f0fu, 0xf0f0f0f0u, 0x00000305u,
			    (10u << 16) | 20u, (18u << 16) | 30u};
			raster_launch(&d, &m, 0x60u, 0u, pkt, 9u);
			CHECK(d.pm4_2d_paint_accepted == 1u && d.pm4_2d_paint_rejected == 0u);
			const uint32_t mask = ati_r128_pixel_mask(bpps[idx]);
			const uint32_t fg = frgds[idx] & mask;
			const uint32_t bg = bkgds[idx] & mask;
			for (uint32_t y = 9u; y < 19u; ++y) {
				for (uint32_t x = 19u; x < 31u; ++x) {
					const uint8_t *p = raster_vram + 0x8000u +
					    (y * 768u + x) * bpps[idx];
					const uint32_t actual = ati_r128_load_pixel(p, bpps[idx]);
					if (x >= 20u && x < 30u && y >= 10u && y < 18u) {
						const uint32_t py = (y + 3u) & 7u;
						const uint32_t row_b = py < 4u ? 0x0fu : 0xf0u;
						const uint32_t px = (x + 5u) & 7u;
						const bool set = ((row_b >> (7u - px)) & 1u) != 0u;
						CHECK(actual == (set ? fg : bg));
					} else {
						const uint32_t init_px = bpps[idx] == 4u ? 0x11111111u
						    : bpps[idx] == 2u ? 0x1111u : 0x11u;
						CHECK(actual == init_px);
					}
				}
			}
		}
		/* Brush 0 negative: bad bkgd color, bad BRUSH_Y_X, bad layout, OOB rect must leave VRAM untouched. */
		raster_device(&d, &m, true);
		static uint8_t before[kRasterVramSize];
		memcpy(before, raster_vram, sizeof(before));
		const uint32_t bad_bkgd[] = {
		    0xc0079100u, 0x72f00200u, 0x11u, 0x12345678u,
		    0xffffffffu, 0xffffffffu, 0u, 0x00010001u, 0x00040004u};
		raster_launch(&d, &m, 0x60u, 0u, bad_bkgd, 9u);
		CHECK(d.pm4_2d_paint_accepted == 0u && d.pm4_2d_paint_rejected == 1u &&
		      d.pm4_2d_reject_color == 1u && memcmp(before, raster_vram, sizeof(before)) == 0);
		const uint32_t bad_oob[] = {
		    0xc0099100u, 0x72f00600u, 0x112233u, 0x445566u,
		    0xffffffffu, 0xffffffffu, 0u,
		    0x00010001u, 0x00040004u,
		    0x01d00001u, 0x01f00004u}; /* beyond 481 rows in kRasterVramSize */
		raster_launch(&d, &m, 0x80u, 0u, bad_oob, 11u);
		CHECK(d.pm4_2d_paint_accepted == 0u && d.pm4_2d_paint_rejected == 2u &&
		      d.pm4_2d_reject_sink == 1u &&
		      memcmp(before, raster_vram, sizeof(before)) == 0);

		/* 2. General 0x9b (CNTL_BITBLT_MULTI) multi-rect across depths & overlap-safe. */
		for (unsigned idx = 0u; idx < 3u; ++idx) {
			const unsigned bpp = idx == 0u ? 1u : idx == 1u ? 2u : 4u;
			const uint32_t dtype = idx == 0u ? 2u : idx == 1u ? 3u : 6u;
			raster_device(&d, &m, true);
			/* Source at offset 0x8000 (pitch 128), dest at offset 0x18000 (pitch 160). */
			const uint32_t src_desc = (0x8000u / 32u) | ((128u / 8u) << 21u);
			const uint32_t dst_desc = (0x18000u / 32u) | ((160u / 8u) << 21u);
			for (uint32_t y = 0u; y < 24u; ++y) {
				for (uint32_t x = 0u; x < 32u; ++x) {
					const uint32_t val = ((y * 17u + x * 5u + 1u) & ati_r128_pixel_mask(bpp));
					ati_r128_store_pixel(raster_vram + 0x8000u + (y * 128u + x) * bpp, bpp, val);
				}
			}
			const uint32_t gui = 0x52cc30ffu | (dtype << 8u);
			const uint32_t blit[] = {
			    0xc00b9b00u, gui, src_desc, dst_desc,
			    0x0063009fu, 0x00020004u, 0x00300050u,
			    (2u << 16) | 3u, (4u << 16) | 6u, (6u << 16) | 4u,
			    (10u << 16) | 8u, (20u << 16) | 12u, (8u << 16) | 5u};
			raster_launch(&d, &m, 0x60u, 0u, blit, 13u);
			CHECK(d.pm4_2d_copy_accepted == 1u && d.pm4_2d_copy_rejected == 0u);
			for (uint32_t y = 0u; y < 4u; ++y) {
				for (uint32_t x = 0u; x < 6u; ++x) {
					const uint32_t src_v = ati_r128_load_pixel(
					    raster_vram + 0x8000u + ((2u + y) * 128u + (3u + x)) * bpp, bpp);
					const uint32_t dst_v = ati_r128_load_pixel(
					    raster_vram + 0x18000u + ((4u + y) * 160u + (6u + x)) * bpp, bpp);
					CHECK(dst_v == src_v);
				}
			}
			for (uint32_t y = 0u; y < 5u; ++y) {
				for (uint32_t x = 0u; x < 8u; ++x) {
					const uint32_t src_v = ati_r128_load_pixel(
					    raster_vram + 0x8000u + ((10u + y) * 128u + (8u + x)) * bpp, bpp);
					const uint32_t dst_v = ati_r128_load_pixel(
					    raster_vram + 0x18000u + ((20u + y) * 160u + (12u + x)) * bpp, bpp);
					CHECK(dst_v == src_v);
				}
			}
		}
		/* General 0x9b overlap-safe intra-surface copy (+2,+2 and -2,-2) & atomic OOB reject. */
		raster_device(&d, &m, true);
		const uint32_t ov_desc = (0x8000u / 32u) | ((128u / 8u) << 21u);
		for (uint32_t y = 0u; y < 16u; ++y)
			for (uint32_t x = 0u; x < 16u; ++x)
				ati_r128_store_pixel(raster_vram + 0x8000u + (y * 128u + x) * 4u, 4u,
				                     0x00010000u | (y << 8u) | x);
		static uint8_t ov_expected[kRasterVramSize];
		memcpy(ov_expected, raster_vram, sizeof(ov_expected));
		for (int y = 7; y >= 0; --y)
			for (int x = 7; x >= 0; --x)
				memcpy(ov_expected + 0x8000u + ((y + 6) * 128u + (x + 6)) * 4u,
				       ov_expected + 0x8000u + ((y + 4) * 128u + (x + 4)) * 4u, 4u);
		const uint32_t ov_blit[] = {
		    0xc0089b00u, 0x52cc36ffu, ov_desc, ov_desc,
		    0x007f007fu, 0u, 0x007f007fu,
		    (4u << 16) | 4u, (6u << 16) | 6u, (8u << 16) | 8u};
		raster_launch(&d, &m, 0x60u, 0u, ov_blit, 10u);
		CHECK(d.pm4_2d_copy_accepted == 1u && memcmp(raster_vram, ov_expected, sizeof(raster_vram)) == 0);
		/* Atomic OOB reject on second rect leaves VRAM untouched. */
		const uint32_t bad_9b[] = {
		    0xc00b9b00u, 0x52cc36ffu, ov_desc, ov_desc,
		    0x0fff007fu, 0u, 0x0fff007fu,
		    (0u << 16) | 0u, (0u << 16) | 20u, (4u << 16) | 4u,
		    (0u << 16) | 0u, (0x8000u << 16) | 0u, (4u << 16) | 4u};
		raster_launch(&d, &m, 0x60u, 0u, bad_9b, 13u);
		CHECK(d.pm4_2d_copy_rejected == 1u && memcmp(raster_vram, ov_expected, sizeof(raster_vram)) == 0);

		/* 3. 0x9c (CNTL_TRANS_BITBLT) inline CLR_CMP_* + Type-0 CLR_CMP_* + SC_LEFT..SC_BOTTOM. */
		raster_device(&d, &m, true);
		const uint32_t t_src_desc = (0x8000u / 32u) | ((64u / 8u) << 21u);
		const uint32_t t_dst_desc = (0x10000u / 32u) | ((64u / 8u) << 21u);
		for (uint32_t y = 0u; y < 8u; ++y) {
			for (uint32_t x = 0u; x < 8u; ++x) {
				const uint32_t sv = ((x + y) & 1u) ? 0x00ff00ffu : 0x00112233u;
				ati_r128_store_pixel(raster_vram + 0x8000u + (y * 64u + x) * 4u, 4u, sv);
				ati_r128_store_pixel(raster_vram + 0x10000u + (y * 64u + x) * 4u, 4u, 0x00abcdefu);
			}
		}
		/* SRC_CMP_NE_COLOR (5): skip pixels matching 0x00ff00ff, copy 0x00112233; scissor SC_LEFT..SC_BOTTOM [1..6]x[1..6]. */
		const uint32_t trans_inline[] = {
		    0x1640u / 4u, 1u,
		    0x1644u / 4u, 6u,
		    0x1648u / 4u, 1u,
		    0x164cu / 4u, 6u,
		    0xc0089c00u, 0x42cc36f3u, t_src_desc, t_dst_desc,
		    0x01000005u, 0x00ff00ffu, 0x00ffffffu,
		    0x00000000u, 0x00000000u, 0x00080008u};
		raster_launch(&d, &m, 0x60u, 0u, trans_inline, sizeof(trans_inline) / sizeof(trans_inline[0]));
		CHECK(d.pm4_2d_reject_ledger_used == 0u);
		for (uint32_t y = 0u; y < 8u; ++y) {
			for (uint32_t x = 0u; x < 8u; ++x) {
				const uint32_t got = ati_r128_load_pixel(
				    raster_vram + 0x10000u + (y * 64u + x) * 4u, 4u);
				const bool in_clip = x >= 1u && x <= 6u && y >= 1u && y <= 6u;
				const bool transparent = ((x + y) & 1u) != 0u;
				const uint32_t want = (in_clip && !transparent) ? 0x00112233u : 0x00abcdefu;
				CHECK(got == want);
			}
		}
		/* Invalid compare function fails closed without mutating VRAM and without REJECT_UNIMPLEMENTED. */
		memcpy(before, raster_vram, sizeof(before));
		const uint32_t trans_bad[] = {
		    0xc0089c00u, 0x42cc36f3u, t_src_desc, t_dst_desc,
		    0x01000002u, 0u, 0xffffffffu,
		    0x00000000u, 0x00000000u, 0x00040004u};
		raster_launch(&d, &m, 0x60u, 0u, trans_bad, 10u);
		CHECK(memcmp(before, raster_vram, sizeof(before)) == 0);
		CHECK(d.pm4_2d_reject_ledger_used == 1u &&
		      d.pm4_2d_reject_ledger[0].opcode == 0x9cu &&
		      d.pm4_2d_reject_ledger[0].reason != ATI_RAGE128_2D_REJECT_UNIMPLEMENTED);
		/* Type-0 CLR_CMP_* + 3-word 0x9c body: unauthored compare fails closed; authored succeeds. */
		raster_device(&d, &m, true);
		for (uint32_t x = 0u; x < 4u; ++x) {
			ati_r128_store_pixel(raster_vram + 0x8000u + x * 4u, 4u,
			    x == 1u ? 0x00ff0000u : 0x00224466u);
			ati_r128_store_pixel(raster_vram + 0x10000u + x * 4u, 4u, 0x00abcdefu);
		}
		const uint32_t trans_type0_unauthored[] = {
		    0xc0059c00u, 0x62cc36f3u, t_src_desc, t_dst_desc,
		    0x00000000u, 0x00000000u, 0x00040001u};
		raster_launch(&d, &m, 0x60u, 0u, trans_type0_unauthored, 7u);
		CHECK(d.pm4_2d_blit_rejected == 1u);
		const uint32_t trans_type0_authored[] = {
		    ATI_RAGE128_CLR_CMP_CNTL / 4u, 0x01000005u,
		    ATI_RAGE128_CLR_CMP_CLR / 4u, 0x00ff0000u,
		    ATI_RAGE128_CLR_CMP_MSK / 4u, 0x00ffffffu,
		    0xc0059c00u, 0x62cc36f3u, t_src_desc, t_dst_desc,
		    0x00000000u, 0x00000000u, 0x00040001u};
		raster_launch(&d, &m, 0x60u, 0u, trans_type0_authored, 13u);
		CHECK(d.pm4_2d_blit_accepted == 1u &&
		      ati_r128_load_pixel(raster_vram + 0x10000u + 0u, 4u) == 0x00224466u &&
		      ati_r128_load_pixel(raster_vram + 0x10000u + 4u, 4u) == 0x00abcdefu &&
		      ati_r128_load_pixel(raster_vram + 0x10000u + 8u, 4u) == 0x00224466u);
	}
	{
		/* 4. Batch crossability flushes on VC_FPU_SETUP change and CONSTANT_COLOR_C change when read. */
		static AtiRage128ProbeDevice dev = {};
		static MockGuestMemory mem;
		MockPrim mp = {};
		MockPrimFlush pf = {};
		mem.base = 0x12000000u;
		const uint32_t gpu_off = 0x000cb000u;
		const uint32_t phys = mem.base + 0x4000u;
		AtiRage128ProbeInit(&dev);
		AtiRage128ProbeBindPM4Observer(&dev, true, mock_read_le32, &mem, NULL, NULL);
		AtiRage128ProbeBindPM43D(&dev, true, mock_prim32, &mp);
		AtiRage128ProbeBindPM43DFlush(&dev, mock_prim_flush, &pf);
		dev.pm4_vc_fpu_setup = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
		dev.pm4_vc_fpu_setup_valid = true;
		dev.pm4_constant_color = 0x11223344u;
		dev.pm4_constant_color_valid = true;
		dev.pm4_mc_src1_cntl = 0u;
		dev.pm4_mc_src1_cntl_valid = true;
		dev.pm4_3d_context_valid = ATI_RAGE128_CONTEXT_BASE_REQUIRED_MASK |
		    ATI_RAGE128_CONTEXT_Z_REQUIRED_MASK;
		dev.pm4_3d_context[ATI_RAGE128_CTX_DST_PITCH_OFFSET] = (640u / 8u) << 21u;
		dev.pm4_3d_context[ATI_RAGE128_CTX_GUI_MASTER_CNTL] = 6u << 8u;
		dev.pm4_3d_context[ATI_RAGE128_CTX_SC_TOP_LEFT] = 0u;
		dev.pm4_3d_context[ATI_RAGE128_CTX_SC_BOTTOM_RIGHT] = (479u << 16u) | 639u;
		dev.pm4_3d_context[ATI_RAGE128_CTX_Z_OFFSET] = 0x200000u;
		dev.pm4_3d_context[ATI_RAGE128_CTX_Z_PITCH] = (640u / 8u);
		dev.pm4_3d_context[ATI_RAGE128_CTX_Z_STEN_CNTL] = 0u;
		dev.pm4_3d_context[ATI_RAGE128_CTX_TEX_CNTL] = ATI_RAGE128_TEX_CNTL_TEXTURE_EN;
		dev.pm4_3d_context[ATI_RAGE128_CTX_MISC_3D_STATE] = 0u;
		dev.pm4_scale_3d_cntl = ATI_RAGE128_SCALE_SRC_3D_SEL;
		dev.pm4_scale_3d_cntl_valid = true;
		dev.pm4_3d_prim_tex[0] = 1u << 14u;
		dev.pm4_3d_prim_tex[1] = ATI_RAGE128_COMBINE_BLEND_CONST; /* reads CONSTANT_COLOR_C */
		dev.pm4_3d_prim_tex_valid = 0x3u;
		mock_write_le32(&mem, mem.base + (gpu_off >> 12) * 4u, phys | 1u);
		uint32_t pkts[40]; unsigned n = 0;
		auto emit_prim = [&]() {
			pkts[n++] = 0xc0022500u;
			pkts[n++] = ATI_RAGE128_681_VC_FORMAT_ALPHA_ST;
			pkts[n++] = ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING;
			pkts[n++] = 0u;
		};
		/* Draw 1 (queued), then changing VC_FPU_SETUP to front-only (0x015eu) MUST flush. */
		emit_prim();
		pkts[n++] = ATI_RAGE128_PM4_VC_FPU_SETUP / 4u;
		pkts[n++] = 0x0000015eu;
		/* Draw 2 (queued), repeating 0x015eu crosses without a flush. */
		emit_prim();
		pkts[n++] = ATI_RAGE128_PM4_VC_FPU_SETUP / 4u;
		pkts[n++] = 0x0000015eu;
		/* Draw 3 (queued with 2), changing CONSTANT_COLOR_C while BLEND_CONST is active MUST flush. */
		emit_prim();
		pkts[n++] = 0x00020000u | (ATI_RAGE128_CONSTANT_COLOR_C / 4u);
		pkts[n++] = 0x55667788u;
		pkts[n++] = 0u;
		pkts[n++] = 0u;
		/* Draw 4 (queued), repeating 0x55667788u crosses without a flush. */
		emit_prim();
		pkts[n++] = 0x00020000u | (ATI_RAGE128_CONSTANT_COLOR_C / 4u);
		pkts[n++] = 0x55667788u;
		pkts[n++] = 0u;
		pkts[n++] = 0u;
		emit_prim();
		for (unsigned i = 0u; i < n; ++i)
			mock_write_le32(&mem, phys + i * 4u, pkts[i]);
		AtiRage128ProbeWrite(&dev, dev.base + ATI_RAGE128_PCI_GART_PAGE, 4, pci_bus32(mem.base));
		AtiRage128ProbeWrite(&dev, dev.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(0x000101ceu));
		AtiRage128ProbeWrite(&dev, dev.base + ATI_RAGE128_PM4_FIFO_HI, 4, pci_bus32(gpu_off));
		AtiRage128ProbeWrite(&dev, dev.base + ATI_RAGE128_PM4_FIFO_LO, 4, pci_bus32(n));
		/* Expect 2 packet flushes (VC_FPU_SETUP change + CONSTANT_COLOR_C change) + 1 launch_exit. */
		CHECK(mp.calls == 5u &&
		      pf.reason[ATI_RAGE128_PRIM_FLUSH_PACKET] == 2u &&
		      pf.reason[ATI_RAGE128_PRIM_FLUSH_LAUNCH_EXIT] == 1u);
	}

	{
		/* 5. Wave 2B witness-proven Rage 128 Pro capabilities:
		 *    - Biased window-sized Z surface (AtiRage128ZSurfaceFitsScissor)
		 *    - GL 0x4159/0x415f FPU setup, GL_DECAL combine, and filter 5/1
		 *    - 0x9a explicit-clip with partial r2d_sc_valid=0xa
		 *    - 0x94 general32_upload with words=266 (swap=0 LE texel store) */
		const uint32_t z_base = 0x003ee000u;
		const uint32_t z_biased = z_base - (44u * 64u + 32u) * 2u;
		CHECK(AtiRage128ZSurfaceFitsScissor(
		    z_biased, 64u, 2u, false, 32u, 44u, 95u, 107u, 32u * 1024u * 1024u));
		CHECK(!AtiRage128ZSurfaceFitsScissor(
		    0xffffff00u, 64u, 2u, false, 32u, 44u, 95u, 107u, 32u * 1024u * 1024u));
		CHECK(!AtiRage128ZSurfaceFitsScissor(
		    z_biased, 64u, 2u, true, 32u, 44u, 95u, 107u, 32u * 1024u * 1024u));
		CHECK(!AtiRage128ZSurfaceFitsScissor(
		    z_base, 32u, 2u, false, 32u, 44u, 95u, 107u, 32u * 1024u * 1024u));
		CHECK(AtiRage128FpuSetupStateSupported(0x00004159u));
		CHECK(AtiRage128FpuSetupStateSupported(0x0000415fu));
		CHECK(!AtiRage128FpuSetupStateSupported(0x0000415cu));
		CHECK(AtiRage128CombineSupported(ATI_RAGE128_COMBINE_GL_DECAL));
		CHECK(AtiRage128TexFilterDecode((5u << 1u) | (1u << 4u)) == 2);
		CHECK(AtiRage128TexFilterDecode(0x010f0016u) == 3);
		CHECK(AtiRage128TexFilterDecode(0x010f0096u) < 0);
		const uint8_t argb4444[] = {0x3bu, 0x71u};
		CHECK(AtiRage128RenderTexelBytes(15u) == 2u);
		CHECK(AtiRage128DecodeTexel(argb4444, 15u) == 0x771133bbu);
		AtiRage128MipSelection mip = {};
		CHECK(AtiRage128SelectMips(0x00005666u, 0.75f, 1u, &mip, true));
		CHECK(mip.first_index == 0u && mip.second_index == 0u && mip.blend == 0.0f);
		CHECK(!AtiRage128SelectMips(0x00005666u, 0.75f, 1u, &mip));

		static AtiRage128ProbeDevice dev = {};
		static MockGuestMemory mem;
		raster_device(&dev, &mem, true);
		/* Write only SC_BOTTOM_RIGHT (0x1648/0x164c -> r2d_sc_valid=0xa) and
		 * launch 0x9a explicit-dst + explicit-clip (flags=0xa) over (2,2)->(6x4). */
		uint32_t p9a[] = {
			0x000005b3u, 0xffffffffu, /* DP_WRITE_MSK */
			0x000005bcu, 0x00100010u, /* SC_BOTTOM_RIGHT -> valid=0xa */
			0xc0069a00u, 0x12f036dau,
			((640u / 8u) << 21u) | (0x8000u / 32u),
			0x00000000u, 0x00100010u, 0x00123456u,
			(2u << 16u) | 2u, (6u << 16u) | 4u
		};
		g2d_launch(&dev, &mem, p9a, (uint32_t)(sizeof(p9a) / sizeof(p9a[0])));
		CHECK(dev.r2d_sc_valid == 0xau && dev.pm4_2d_paint_multi_accepted == 1u);
		const uint8_t *px22 = raster_vram + 0x8000u + (2u * 640u + 2u) * 4u;
		CHECK(px22[0] == 0x00u && px22[1] == 0x12u && px22[2] == 0x34u && px22[3] == 0x56u);

		/* 0x94 general32_upload with words=266 (16x16 @ 32bpp): verifies swap=0 LE store */
		raster_device(&dev, &mem, true);
		AtiRage128ProbeSetSplitHostdataExecution(&dev, true);
		AtiRage128ProbeSetGeneralHostdataExecution(&dev, true);
		uint32_t p94[2 + 266];
		memset(p94, 0, sizeof(p94));
		p94[0] = 0x000005b1u;
		p94[1] = ATI_RAGE128_HOST_BIG_ENDIAN_EN;
		p94[2 + 0] = (264u << 16u) | 0xc0009400u;
		p94[2 + 1] = 0x53cc36fau;
		p94[2 + 2] = ((16u / 8u) << 21u) | (0x00040000u / 32u);
		p94[2 + 4] = 0x08000800u;
		p94[2 + 8] = (16u << 16u) | 16u;
		p94[2 + 9] = 256u;
		for (unsigned k = 0u; k < 256u; ++k)
			p94[2 + 10u + k] = 0x78285ad2u;
		g2d_launch(&dev, &mem, p94, 2u + 266u);
		CHECK(dev.pm4_2d_hostdata_accepted == 1u &&
		      raster_vram[0x00040000u + 0u] == 0x78u &&
		      raster_vram[0x00040000u + 1u] == 0x28u &&
		      raster_vram[0x00040000u + 2u] == 0x5au &&
		      raster_vram[0x00040000u + 3u] == 0xd2u);
	}

	{
		/* 6. Clean-room textured triangle odd-left-edge clipping contract
		 *    (x=10 vs x=11) through the real Rage128 PM4 FIFO.
		 *    Verifies: untouched guard pixels outside [sc_left..sc_right] x
		 *    [sc_top..sc_bottom], exact column-10 suppression when sc_left=11,
		 *    byte-identical textured pixels for all x>=11 between x=10 and x=11,
		 *    and a consumed trailing FIFO marker proving zero FIFO stall. */
		struct OddClipSink {
			uint8_t *vram;
			size_t vram_size;
			uint32_t fb_w;
			uint32_t fb_h;
			unsigned calls;
			AtiPM4HostRenderOutcome last_outcome;
			AtiPM4HostFallbackReason last_reason;
		};
		auto cpu_prim_sink = [](
		    void *opaque, uint32_t format, uint32_t control,
		    const uint32_t *vertex_words, uint32_t vertex_word_count,
		    const uint32_t *ctx, uint16_t ctx_valid, uint32_t scale_3d_cntl,
		    uint32_t fpu_setup, bool fpu_setup_valid,
		    uint32_t constant_color, bool constant_color_valid,
		    uint32_t mc_src1_cntl, bool mc_src1_cntl_valid,
		    uint32_t prim_tex_cntl, uint32_t prim_tex_combine,
		    uint32_t tex_size_pitch, const uint32_t *tex_offsets,
		    uint16_t tex_offset_valid, const uint8_t *fog_table,
		    bool fog_table_valid) -> bool {
			OddClipSink *sink = (OddClipSink *)opaque;
			sink->calls++;
			AtiPM4HostRenderRequest req = {};
			req.format = format;
			req.control = control;
			req.vertex_words = vertex_words;
			req.vertex_word_count = vertex_word_count;
			req.context = ctx;
			req.context_valid = ctx_valid;
			req.scale_3d_cntl = scale_3d_cntl;
			req.fpu_setup = fpu_setup;
			req.fpu_setup_valid = fpu_setup_valid;
			req.constant_color = constant_color;
			req.constant_color_valid = constant_color_valid;
			req.mc_src1_cntl = mc_src1_cntl;
			req.mc_src1_cntl_valid = mc_src1_cntl_valid;
			req.prim_tex_cntl = prim_tex_cntl;
			req.prim_tex_combine = prim_tex_combine;
			req.tex_size_pitch = tex_size_pitch;
			req.tex_offsets = tex_offsets;
			req.tex_offset_valid = tex_offset_valid;
			req.fog_table = fog_table;
			req.fog_table_valid = fog_table_valid;
			req.vram = sink->vram;
			req.vram_size = sink->vram_size;
			req.framebuffer_width = sink->fb_w;
			req.framebuffer_height = sink->fb_h;
			sink->last_reason = ATI_PM4_HOST_FALLBACK_NONE;
			sink->last_outcome = AtiPM4HostRenderCpuOracle(&req, &sink->last_reason);
			return sink->last_outcome == ATI_PM4_HOST_RENDER_HANDLED;
		};
		auto float_bits = [](float v) -> uint32_t {
			uint32_t w = 0u;
			memcpy(&w, &v, sizeof(w));
			return w;
		};

		static const uint32_t kW = 64u, kH = 64u;
		static const uint32_t kColorBytes = kW * kH * 4u;
		static const uint32_t kDepthOff = kColorBytes;
		static const uint32_t kDepthBytes = kW * kH * 2u;
		static const uint32_t kTexOff = kDepthOff + kDepthBytes;
		static const uint32_t kTexBytes = kW * kH * 2u;
		static const uint32_t kGuardRgb = 0x00a55a3cu;
		static const uint32_t kScTop = 8u, kScRight = 22u, kScBottom = 20u;

		auto seed_vram = [&](uint8_t *buf, size_t len) {
			memset(buf, 0, len);
			for (uint32_t y = 0u; y < kH; ++y)
				for (uint32_t x = 0u; x < kW; ++x)
					ati_r128_store_pixel(buf + (y * kW + x) * 4u, 4u, kGuardRgb);
			memset(buf + kDepthOff, 0xff, kDepthBytes);
			/* Clean-room synthetic RGB565 texture with distinct per-column
			 * and per-row colors that never match kGuardRgb. */
			for (uint32_t ty = 0u; ty < kH; ++ty) {
				for (uint32_t tx = 0u; tx < kW; ++tx) {
					const uint16_t r5 = (uint16_t)((4u + ((tx * 3u) % 27u)) & 0x1fu);
					const uint16_t g6 = (uint16_t)((8u + ((ty * 5u + tx) % 52u)) & 0x3fu);
					const uint16_t b5 = (uint16_t)((3u + (((tx ^ ty) * 7u) % 25u)) & 0x1fu);
					const uint16_t texel = (uint16_t)((r5 << 11u) | (g6 << 5u) | b5);
					buf[kTexOff + (ty * kW + tx) * 2u + 0u] = (uint8_t)(texel & 0xffu);
					buf[kTexOff + (ty * kW + tx) * 2u + 1u] = (uint8_t)(texel >> 8u);
				}
			}
		};

		auto verify_clipped_vram = [&](const uint8_t *buf, uint32_t sc_left,
		                               bool marker_ok) -> bool {
			if (!marker_ok)
				return false;
			unsigned drawn_inside = 0u;
			for (uint32_t y = 0u; y < kH; ++y) {
				for (uint32_t x = 0u; x < kW; ++x) {
					const uint32_t got = ati_r128_load_pixel(
					    buf + (y * kW + x) * 4u, 4u);
					const uint16_t got_z = (uint16_t)buf[kDepthOff + (y * kW + x) * 2u] |
					    ((uint16_t)buf[kDepthOff + (y * kW + x) * 2u + 1u] << 8u);
					const bool in_scissor =
					    x >= sc_left && x <= kScRight &&
					    y >= kScTop && y <= kScBottom;
					if (!in_scissor) {
						if (got != kGuardRgb || got_z != 0xffffu)
							return false;
					} else if ((x - 4u) + (y - 6u) < 32u) {
						if (got == kGuardRgb)
							return false;
						drawn_inside++;
					}
				}
			}
			return drawn_inside > 0u;
		};

		auto run_fifo_clip_case = [&](uint32_t sc_left, uint8_t *vram_out,
		                              size_t vram_len, uint32_t marker_val,
		                              bool *marker_consumed_out) {
			seed_vram(vram_out, vram_len);
			static AtiRage128ProbeDevice dev = {};
			static MockGuestMemory mem;
			memset(&mem, 0, sizeof(mem));
			mem.base = 0x12000000u;
			const uint32_t gpu_off = 0x000cb000u;
			const uint32_t phys = mem.base + 0x2000u;
			OddClipSink sink = {vram_out, vram_len, kW, kH, 0u,
			                    ATI_PM4_HOST_RENDER_FALLBACK,
			                    ATI_PM4_HOST_FALLBACK_NONE};
			AtiRage128ProbeInit(&dev);
			AtiRage128ProbeBindPM4Observer(&dev, true, mock_read_le32, &mem,
			                               NULL, NULL);
			AtiRage128ProbeBindPM43D(&dev, true, cpu_prim_sink, &sink);
			mock_write_le32(&mem, mem.base + (gpu_off >> 12) * 4u, phys | 1u);

			uint32_t pkts[96];
			unsigned n = 0u;
			/* Core 3D setup via real Type-0 packets in the FIFO IB. */
			pkts[n++] = ATI_RAGE128_SCALE_3D_CNTL / 4u;
			pkts[n++] = ATI_RAGE128_SCALE_SRC_3D_SEL;
			pkts[n++] = ATI_RAGE128_PM4_VC_FPU_SETUP / 4u;
			pkts[n++] = ATI_RAGE128_PM4_VC_FPU_SETUP_BOTH_GOURAUD;
			pkts[n++] = 0x00020000u | (ATI_RAGE128_CONSTANT_COLOR_C / 4u);
			pkts[n++] = 0u;
			pkts[n++] = 0u;
			pkts[n++] = 0u;
			/* 12-register 3D context with explicit scissor [sc_left..22]x[8..20]. */
			const uint32_t ctx[ATI_RAGE128_3D_CONTEXT_DWORDS] = {
				(kW / 8u) << 21u,             /* DST_PITCH_OFFSET: base 0, pitch 64 */
				6u << 8u,                     /* GUI_MASTER_CNTL: 32-bit ARGB8888 */
				(kScTop << 16u) | sc_left,    /* SC_TOP_LEFT */
				(kScBottom << 16u) | kScRight,/* SC_BOTTOM_RIGHT */
				kDepthOff,                    /* Z_OFFSET */
				(kW / 8u),                    /* Z_PITCH: 16-bit linear */
				7u << 4u,                     /* Z_STEN_CNTL: always pass */
				ATI_RAGE128_TEX_CNTL_TEXTURE_EN | 0x13u, /* TEX_CNTL: tex + depth + persp */
				0x00540000u, 0u, 0u, 0u       /* MISC_3D_STATE: blend off */
			};
			pkts[n++] = 0x000b0720u;
			for (unsigned i = 0u; i < ATI_RAGE128_3D_CONTEXT_DWORDS; ++i)
				pkts[n++] = ctx[i];
			/* Primary texture block: 64x64 linear RGB565 at kTexOff, modulate. */
			pkts[n++] = 0x0003072cu;
			pkts[n++] = (4u << 16u);      /* PRIM_TEX_CNTL: RGB565, nearest */
			pkts[n++] = 0x0418d043u;      /* PRIM_TEX_COMBINE: modulate */
			pkts[n++] = 0x00006666u;      /* TEX_SIZE_PITCH: 64x64 */
			pkts[n++] = kTexOff;          /* TEX0_OFFSET: linear */
			/* Textured triangle straddling sc_left (x in [4..36], y in [6..38]). */
			const float verts[3][2] = {{4.0f, 6.0f}, {36.0f, 6.0f}, {4.0f, 38.0f}};
			pkts[n++] = 0xc0162500u;
			pkts[n++] = ATI_RAGE128_681_VC_FORMAT_ALPHA_ST;
			pkts[n++] = ATI_RAGE128_681_VC_CNTL_TRI_LIST3_RING;
			for (unsigned i = 0u; i < 3u; ++i) {
				pkts[n++] = float_bits(verts[i][0]);
				pkts[n++] = float_bits(verts[i][1]);
				pkts[n++] = float_bits(0.5f);
				pkts[n++] = float_bits(1.0f);
				pkts[n++] = 0xffffffffu;
				pkts[n++] = float_bits(verts[i][0] / (float)kW);
				pkts[n++] = float_bits(verts[i][1] / (float)kH);
			}
			/* Trailing FIFO marker proving FIFO advances cleanly past the draw. */
			pkts[n++] = 0x000005b8u; /* DEFAULT_OFFSET */
			pkts[n++] = marker_val;
			if ((n & 1u) != 0u)
				pkts[n++] = 0x80000000u; /* Type-2 NOP for even IB size */
			for (unsigned i = 0u; i < n; ++i)
				mock_write_le32(&mem, phys + i * 4u, pkts[i]);
			AtiRage128ProbeWrite(&dev, dev.base + ATI_RAGE128_PCI_GART_PAGE,
			                     4, pci_bus32(mem.base));
			AtiRage128ProbeWrite(&dev, dev.base + ATI_RAGE128_PM4_FIFO_LO,
			                     4, pci_bus32(0x000101ceu));
			AtiRage128ProbeWrite(&dev, dev.base + ATI_RAGE128_PM4_FIFO_HI,
			                     4, pci_bus32(gpu_off));
			AtiRage128ProbeWrite(&dev, dev.base + ATI_RAGE128_PM4_FIFO_LO,
			                     4, pci_bus32(n));
			CHECK(dev.pm4_launches == 1u && dev.pm4_gart_failures == 0u &&
			      dev.pm4_malformed == 0u && dev.pm4_3d_prim_accepted == 1u);
			CHECK(sink.calls == 1u &&
			      sink.last_outcome == ATI_PM4_HOST_RENDER_HANDLED &&
			      sink.last_reason == ATI_PM4_HOST_FALLBACK_NONE);
			*marker_consumed_out =
			    dev.pm4_default_offset_valid && dev.pm4_default_offset == marker_val;
		};

		static uint8_t vram_even[kColorBytes + kDepthBytes + kTexBytes];
		static uint8_t vram_odd[kColorBytes + kDepthBytes + kTexBytes];
		bool marker_even = false, marker_odd = false;
		run_fifo_clip_case(10u, vram_even, sizeof(vram_even), 0x0013570au, &marker_even);
		run_fifo_clip_case(11u, vram_odd, sizeof(vram_odd), 0x0013570bu, &marker_odd);

		CHECK(marker_even && marker_odd);
		CHECK(verify_clipped_vram(vram_even, 10u, marker_even));
		CHECK(verify_clipped_vram(vram_odd, 11u, marker_odd));

		/* Compare x=10 vs x=11 directly:
		 *  - Column x=10 inside [8..20] is textured in x=10 and guard in x=11.
		 *  - Column x=11 inside [8..20] is textured and byte-identical in both.
		 *  - All columns x>=11 across the entire framebuffer are byte-identical. */
		for (uint32_t y = 0u; y < kH; ++y) {
			for (uint32_t x = 0u; x < kW; ++x) {
				const uint32_t p10 = ati_r128_load_pixel(vram_even + (y * kW + x) * 4u, 4u);
				const uint32_t p11 = ati_r128_load_pixel(vram_odd + (y * kW + x) * 4u, 4u);
				if (x == 10u && y >= kScTop && y <= kScBottom) {
					CHECK(p10 != kGuardRgb && p11 == kGuardRgb);
				} else {
					CHECK(p10 == p11);
				}
			}
		}

		/* Explicit negative controls / mutant kills:
		 *  1. Even-aligned scissor mutant (x=11 wrongly rounded down to x=10)
		 *     must fail the x=11 guard-pixel check.
		 *  2. Unconsumed FIFO marker must fail the check even with valid pixels.
		 *  3. Single guard-pixel corruption outside the right border must fail. */
		CHECK(!verify_clipped_vram(vram_even, 11u, true));
		CHECK(!verify_clipped_vram(vram_odd, 11u, false));
		uint8_t vram_corrupt[kColorBytes + kDepthBytes + kTexBytes];
		memcpy(vram_corrupt, vram_odd, sizeof(vram_corrupt));
		ati_r128_store_pixel(vram_corrupt + (kScTop * kW + (kScRight + 1u)) * 4u,
		                     4u, kGuardRgb ^ 0x00000001u);
		CHECK(!verify_clipped_vram(vram_corrupt, 11u, true));
	}

	{
		/* 7. O(1) AtiRage128DepthClearFits exact equivalence with AtiRage128ClearDepth
		 *    across linear, tiled, complete_tiles, and narrow-pitch prev_tile_bottom. */
		static uint8_t zbuf[65536];
		memset(zbuf, 0xaa, sizeof(zbuf));

		/* Invalid arguments rejected cleanly. */
		CHECK(!AtiRage128DepthClearFits(sizeof(zbuf), 0u, 64u, 1u, false, 0, 0, 8, 8));
		CHECK(!AtiRage128DepthClearFits(sizeof(zbuf), 0u, 0u, 2u, false, 0, 0, 8, 8));
		CHECK(!AtiRage128DepthClearFits(sizeof(zbuf), 0u, 0x80000001u, 2u, false, 0, 0, 1, 1));
		CHECK(!AtiRage128DepthClearFits(sizeof(zbuf), 0u, 64u, 2u, false, 0, 0, 0, 8));
		CHECK(!AtiRage128DepthClearFits(sizeof(zbuf), 0u, 64u, 2u, false, 0, 0, 8, 0));
		CHECK(!AtiRage128DepthClearFits(sizeof(zbuf), 0u, 64u, 2u, false, 60, 0, 8, 8));
		CHECK(!AtiRage128DepthClearFits(1024u, 1025u, 64u, 2u, false, 0, 0, 1, 1));

		auto verify_equiv = [&](uint64_t ap, uint32_t off, uint32_t pitch,
		                        uint32_t bpp, bool tiled,
		                        uint16_t x, uint16_t y, uint16_t w, uint16_t h,
		                        uint32_t depth) {
			const bool fits = AtiRage128DepthClearFits(ap, off, pitch, bpp, tiled, x, y, w, h);
			const bool cleared = AtiRage128ClearDepth(zbuf, ap, off, pitch, bpp, tiled, x, y, w, h, depth);
			CHECK(fits == cleared);
			return fits;
		};

		/* Linear 16-bpp and 32-bpp exact fit vs 1-byte OOB. */
		CHECK(verify_equiv(100u + (9u * 32u + 20u) * 2u, 100u, 32u, 2u, false, 4, 2, 16, 8, 0xffffu));
		CHECK(!verify_equiv(100u + (9u * 32u + 20u) * 2u - 1u, 100u, 32u, 2u, false, 4, 2, 16, 8, 0xffffu));
		CHECK(verify_equiv(64u + (5u * 16u + 12u) * 4u, 64u, 16u, 4u, false, 2, 1, 10, 5, 0x12345678u));
		CHECK(!verify_equiv(64u + (5u * 16u + 12u) * 4u - 1u, 64u, 16u, 4u, false, 2, 1, 10, 5, 0x12345678u));

		/* Tiled complete_tiles (16-bpp 64x32, 32-bpp 32x32) exact fit vs 1-byte OOB. */
		CHECK(verify_equiv(4096u, 0u, 64u, 2u, true, 0, 0, 64, 32, 0xffffu));
		CHECK(!verify_equiv(4095u, 0u, 64u, 2u, true, 0, 0, 64, 32, 0xffffu));
		CHECK(verify_equiv(4096u, 0u, 32u, 4u, true, 0, 0, 32, 32, 0xffffffffu));
		CHECK(!verify_equiv(4095u, 0u, 32u, 4u, true, 0, 0, 32, 32, 0xffffffffu));

		/* Narrow-pitch tiled 16-bpp (pitch_pixels=8 -> pitch_bytes=16 < 64):
		 * y=0, height=17 -> y_bottom=16 (offset 270, end 272),
		 * prev_tile_bottom=15 (offset 974, end 976). */
		CHECK(!verify_equiv(272u, 0u, 8u, 2u, true, 0, 0, 8, 17, 0x5555u));
		CHECK(!verify_equiv(975u, 0u, 8u, 2u, true, 0, 0, 8, 17, 0x5555u));
		CHECK(verify_equiv(976u, 0u, 8u, 2u, true, 0, 0, 8, 17, 0x5555u));

		/* Narrow-pitch tiled 16-bpp spanning 3 tile rows (y=1, h=32 -> y_bottom=32,
		 * prev_tile_bottom=31 at offset 256 + 15*64 + 14 = 1230, end 1232). */
		CHECK(!verify_equiv(1231u, 0u, 8u, 2u, true, 0, 1, 8, 32, 0x1234u));
		CHECK(verify_equiv(1232u, 0u, 8u, 2u, true, 0, 1, 8, 32, 0x1234u));

		/* Narrow-pitch tiled 32-bpp (pitch_pixels=4 -> pitch_bytes=16 < 64):
		 * y=15, h=2 -> y_bottom=16 (offset 268, end 272),
		 * prev_tile_bottom=15 (offset 15*64 + 12 = 972, end 976). */
		CHECK(!verify_equiv(272u, 0u, 4u, 4u, true, 0, 15, 4, 2, 0x11223344u));
		CHECK(!verify_equiv(975u, 0u, 4u, 4u, true, 0, 15, 4, 2, 0x11223344u));
		CHECK(verify_equiv(976u, 0u, 4u, 4u, true, 0, 15, 4, 2, 0x11223344u));
	}

	printf("test_dev_ati_rage128_probe: %d checks passed\n", n_pass);
	return 0;
}
