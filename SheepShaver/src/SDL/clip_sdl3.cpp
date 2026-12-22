/*
 *  clip_sdl3.cpp - Clipboard handling via SDL3 (Linux / non-Carbon SDL3 builds)
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#include "sysdeps.h"
#include "my_sdl.h"

#include <atomic>
#include <cstdio>
#include <string>

#include "clip.h"
#include "clip_sdl3_codec.h"
#include "prefs.h"

#define DEBUG 0
#include "debug.h"

static clip_sdl3::ClipboardState g_clip;

#if SDL_VERSION_ATLEAST(3, 0, 0)

static constexpr Uint64 CLIPBOARD_MAIN_TIMEOUT_MS = 2000;

struct ClipboardMainCtx {
	std::atomic<bool> done{false};
	std::atomic<int> refcount{2};
	bool is_set = false;
	std::string text;
	bool ok = false;

	bool release_if_last()
	{
		return refcount.fetch_sub(1, std::memory_order_acq_rel) == 1;
	}
};

static void clipboard_on_main(void *userdata)
{
	ClipboardMainCtx *ctx = static_cast<ClipboardMainCtx *>(userdata);
	if (ctx->is_set) {
		ctx->ok = SDL_SetClipboardText(ctx->text.c_str());
	} else {
		char *raw = SDL_GetClipboardText();
		if (raw) {
			ctx->text.assign(raw);
			SDL_free(raw);
			ctx->ok = true;
		} else {
			ctx->ok = false;
		}
	}
	ctx->done.store(true, std::memory_order_release);
	if (ctx->release_if_last())
		delete ctx;
}

// SDL3 clipboard calls require the SDL main thread. When #3812 runs emul_func()
// on a worker thread, marshal with a bounded refcounted wait (matching
// video_sdl3.cpp) so teardown cannot hang the CPU thread.
static bool run_clipboard_on_main(bool is_set, std::string &text)
{
	if ((SDL_WasInit(SDL_INIT_VIDEO) & SDL_INIT_VIDEO) == 0)
		return false;

	if (SDL_IsMainThread()) {
		if (is_set)
			return SDL_SetClipboardText(text.c_str());
		char *raw = SDL_GetClipboardText();
		if (!raw)
			return false;
		text.assign(raw);
		SDL_free(raw);
		return true;
	}

	ClipboardMainCtx *ctx = new ClipboardMainCtx();
	ctx->is_set = is_set;
	if (is_set)
		ctx->text = text;

	if (!SDL_RunOnMainThread(clipboard_on_main, ctx, false)) {
		delete ctx;
		return false;
	}

	const Uint64 deadline = SDL_GetTicks() + CLIPBOARD_MAIN_TIMEOUT_MS;
	while (!ctx->done.load(std::memory_order_acquire)) {
		if (SDL_GetTicks() >= deadline) {
			if (ctx->release_if_last())
				delete ctx;
			return false;
		}
		SDL_Delay(1);
	}

	const bool ok = ctx->ok;
	if (ok && !is_set)
		text = ctx->text;
	if (ctx->release_if_last())
		delete ctx;
	return ok;
}

static bool sdl3_read_host_clipboard(std::string &out_utf8)
{
	return run_clipboard_on_main(false, out_utf8);
}

static bool sdl3_write_host_clipboard(const std::string &utf8)
{
	std::string copy = utf8;
	return run_clipboard_on_main(true, copy);
}

#else

static bool sdl3_read_host_clipboard(std::string &)
{
	return false;
}

static bool sdl3_write_host_clipboard(const std::string &)
{
	return false;
}

#endif

void ClipInit(void)
{
	const bool disabled = PrefsFindBool("noclipboard");
	g_clip.init(!disabled);
	if (disabled) {
		fprintf(stderr, "[CLIPBOARD] host sharing disabled by noclipboard\n");
	} else {
		fprintf(stderr, "[CLIPBOARD] host sharing enabled backend=sdl3\n");
	}
}

void ClipExit(void)
{
	g_clip.init(false);
}

bool ClipImportStage(uint32 guest_a5, uint32 guest_sp, uint32 guest_ticks)
{
	clip_sdl3::ClipboardState::StageInfo info;
	const bool staged = g_clip.stage(guest_a5, guest_sp, guest_ticks,
	                                 sdl3_read_host_clipboard, &info);
	if (info.nested_refused) {
		static unsigned nested = 0;
		if (++nested <= 4)
			fprintf(stderr, "[CLIPBOARD] host import: GetScrap re-entered during a replay; not staged\n");
	} else if (info.stale_reset) {
		static unsigned stale = 0;
		if (++stale <= 8)
			fprintf(stderr, "[CLIPBOARD] host import: earlier replay abandoned before FINISH "
			        "(%s, %lu staged); state reset\n",
			        info.prev_active ? "replaying" : "staged",
			        static_cast<unsigned long>(info.prev_staged));
	}
	return staged;
}

uint32 ClipImportConvert(int32, int32)
{
	return g_clip.convert();
}

uint32 ClipImportNextLength(void)
{
	return g_clip.next_length();
}

const uint8 *ClipImportCurrent(uint32 *type, uint32 *length)
{
	return g_clip.current(type, length);
}

void ClipImportFilled(bool copied, bool allocated)
{
	g_clip.filled(copied, allocated);
}

void ClipImportPutResult(int32 err)
{
	g_clip.put_result(err);
}

void ClipImportFinish(void)
{
	clip_import::Stats s;
	size_t staged = 0;
	unsigned long text_bytes = 0, utxt_bytes = 0;
	if (!g_clip.finish(s, staged, text_bytes, utxt_bytes))
		return;

	static unsigned imports = 0;
	if (++imports <= 64) {
		fprintf(stderr, "[CLIPBOARD] host import #%u backend=sdl3 text=%lu utxt=%lu "
		        "staged=%lu put=%u put_err=%u skipped=%u echo_swallowed=%u depth=stub\n",
		        imports, text_bytes, utxt_bytes, static_cast<unsigned long>(staged),
		        s.put_ok, s.put_failed, s.skipped_alloc + s.skipped_fill, s.swallowed);
	} else if (imports == 65) {
		fprintf(stderr, "[CLIPBOARD] host import receipts suppressed after 64 imports (later imports still run)\n");
	}
}

void ZeroScrap()
{
	D(bug("ZeroScrap\n"));
	g_clip.zero_scrap();
}

void PutScrap(uint32 type, void *scrap, int32 length)
{
	D(bug("PutScrap type %08lx, data %p, length %ld\n", (unsigned long)type, scrap, (long)length));
	std::string export_utf8;
	if (g_clip.put_scrap(type, scrap, length, export_utf8))
		sdl3_write_host_clipboard(export_utf8);
}
