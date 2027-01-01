/*
 *	utils_macosx.h - Mac OS X utility functions.
 *
 *  Copyright (C) 2011 Alexei Svitkine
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

#ifndef UTILS_MACOSX_H
#define UTILS_MACOSX_H

struct SDL_Window;

#if defined(USE_SDL) && defined(SDL_VERSION_ATLEAST)
#if SDL_VERSION_ATLEAST(2,0,0)
void disable_SDL2_macosx_menu_bar_keyboard_shortcuts();
bool is_fullscreen_osx(SDL_Window * window);
#endif
#if SDL_VERSION_ATLEAST(3,0,0)
struct NSManagedChromeCallbacks {
	void (*emit_menu_action)(const char *action);
	bool (*emit_close_requested)(void);
	void (*set_resolution_locked)(bool locked);
	bool (*set_seamless)(bool enabled);
};

void ns_macosx_install_managed_chrome(SDL_Window *window, const NSManagedChromeCallbacks *callbacks);
void ns_macosx_remove_managed_chrome(SDL_Window *window);
void ns_macosx_update_managed_chrome(const char *json);
void ns_macosx_chrome_set_cpu_percent(int cpu_pct);
void ns_macosx_chrome_set_fullscreen(bool fullscreen);
void ns_macosx_chrome_set_resolution_locked(bool locked);
void ns_macosx_chrome_set_seamless(bool seamless);
void ns_macosx_seamless_status_item_set(SDL_Window *window, bool visible, const char *mac_name, const NSManagedChromeCallbacks *callbacks);
void ns_macosx_raise_window(SDL_Window *window);
bool ns_macosx_yield_activation_to_pid(int target_pid);
bool ns_macosx_has_managed_chrome(SDL_Window *window);
void ns_macosx_set_window_aspect(SDL_Window *window, int width, int height);
bool ns_macosx_set_window_content_size(SDL_Window *window, int width, int height);
void ns_restore_window_opaque(SDL_Window *window);
bool ns_macosx_seamless_mouse_local_point(SDL_Window *window, float *out_x, float *out_y);
void *ns_frame_buffer_create_osx(int width, int height);
void *ns_frame_buffer_lock_osx(void *buffer, int *pitch);
void ns_frame_buffer_unlock_osx(void *buffer);
void ns_frame_buffer_release_osx(void *buffer);
#endif
#endif

void set_menu_bar_visible_osx(bool visible);

void ns_macosx_set_dock_identity(const char *display_name, const char *os_version);
void ns_macosx_notify_guest_os_version(int major, int minor, int patch);

void set_current_directory();

bool MetalIsAvailable();

void make_window_transparent(SDL_Window *window);
void set_mouse_ignore(SDL_Window *window, int flag);

void *ns_macosx_current_runloop(void);
int ns_macosx_run_main_runloop_once(double seconds);
void ns_macosx_stop_runloop(void *runloop);

#endif
