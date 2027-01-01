/*
 *	utils_macosx.mm - Mac OS X utility functions.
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

#include <Cocoa/Cocoa.h>
#include <dlfcn.h>
#include <objc/runtime.h>
#include "sysdeps.h"
#include "my_sdl.h"
#include "utils_macosx.h"
#include "dock_icons_data.h"

#if SDL_VERSION_ATLEAST(2, 0, 0) && !SDL_VERSION_ATLEAST(3, 0, 0)
#include <SDL_syswm.h>
#endif

#include <sys/sysctl.h>
#include <Metal/Metal.h>
#if SDL_VERSION_ATLEAST(3, 0, 0)
#include <CoreVideo/CoreVideo.h>
#include <QuartzCore/QuartzCore.h>
#endif

#if SDL_VERSION_ATLEAST(2, 0, 0)

void disable_SDL2_macosx_menu_bar_keyboard_shortcuts() {
	for (NSMenuItem * menu_item in [NSApp mainMenu].itemArray) {
		if (menu_item.hasSubmenu) {
			for (NSMenuItem * sub_item in menu_item.submenu.itemArray) {
				sub_item.keyEquivalent = @"";
				sub_item.keyEquivalentModifierMask = 0;
			}
		}
		if ([menu_item.title isEqualToString:@"View"]) {
			[[NSApp mainMenu] removeItem:menu_item];
			break;
		}
	}
}

static NSWindow *get_nswindow(SDL_Window *window) {
#if SDL_VERSION_ATLEAST(3, 0, 0)
	SDL_PropertiesID props = SDL_GetWindowProperties(window);
	return (NSWindow *)SDL_GetPointerProperty(props, "SDL.window.cocoa.window", NULL);
#else
	SDL_SysWMinfo wmInfo;
	SDL_VERSION(&wmInfo.version);
	return SDL_GetWindowWMInfo(window, &wmInfo) ? wmInfo.info.cocoa.window : nil;
#endif
}

bool is_fullscreen_osx(SDL_Window * window)
{
	if (!window) {
		return false;
	}
	
	const NSWindowStyleMask styleMask = [get_nswindow(window) styleMask];
	return (styleMask & NSWindowStyleMaskFullScreen) != 0;
}

#endif // SDL_VERSION_ATLEAST(2, 0, 0)

#if SDL_VERSION_ATLEAST(3, 0, 0)

static NSWindow *s_transparent_observed_window = nil;
static id s_transparent_become_key_observer = nil;
static id s_transparent_resign_key_observer = nil;

static void remove_transparent_observers(NSWindow *cocoaWindow, bool force)
{
	if (!force && s_transparent_observed_window && s_transparent_observed_window != cocoaWindow) {
		return;
	}
	NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
	if (s_transparent_become_key_observer) {
		[nc removeObserver:s_transparent_become_key_observer];
		[s_transparent_become_key_observer release];
		s_transparent_become_key_observer = nil;
	}
	if (s_transparent_resign_key_observer) {
		[nc removeObserver:s_transparent_resign_key_observer];
		[s_transparent_resign_key_observer release];
		s_transparent_resign_key_observer = nil;
	}
	s_transparent_observed_window = nil;
}

static void ssSetLayerTreeOpaque(CALayer *layer, BOOL opaque)
{
	if (!layer) {
		return;
	}
	[layer setOpaque:opaque];
	for (CALayer *sub in [layer sublayers]) {
		ssSetLayerTreeOpaque(sub, opaque);
	}
}

static void ssSetViewTreeLayersOpaque(NSView *view, BOOL opaque)
{
	if (!view) {
		return;
	}
	ssSetLayerTreeOpaque([view layer], opaque);
	for (NSView *subview in [view subviews]) {
		ssSetViewTreeLayersOpaque(subview, opaque);
	}
}

static void ssSetContentLayersOpaque(NSWindow *cocoaWindow, BOOL opaque)
{
	ssSetViewTreeLayersOpaque([cocoaWindow contentView], opaque);
}

// Adapted from https://github.com/zydeco/macemu/tree/rootless/ (Jesús A. Álvarez,
// GPL-2.0-or-later) for opt-in seamless / chromakey borderless transparent window overlays.
void make_window_transparent(SDL_Window *window)
{
	if (!window || ![NSThread isMainThread]) {
		return;
	}
	NSWindow *cocoaWindow = get_nswindow(window);
	if (!cocoaWindow || ![cocoaWindow isKindOfClass:[NSWindow class]]) {
		return;
	}

	[cocoaWindow setOpaque:NO];
	[cocoaWindow setBackgroundColor:[NSColor clearColor]];
	[cocoaWindow setHasShadow:NO];
	ssSetContentLayersOpaque(cocoaWindow, NO);
	cocoaWindow.level = NSMainMenuWindowLevel + 1;

	if (s_transparent_observed_window != cocoaWindow) {
		remove_transparent_observers(nil, true);
		NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
		s_transparent_observed_window = cocoaWindow;
		s_transparent_become_key_observer = [[nc addObserverForName:NSWindowDidBecomeKeyNotification
		                                                     object:cocoaWindow
		                                                      queue:[NSOperationQueue mainQueue]
		                                                 usingBlock:^(NSNotification * _Nonnull note) {
			NSWindow *w = (NSWindow *)note.object;
			w.level = NSMainMenuWindowLevel + 1;
		}] retain];
		s_transparent_resign_key_observer = [[nc addObserverForName:NSWindowDidResignKeyNotification
		                                                     object:cocoaWindow
		                                                      queue:[NSOperationQueue mainQueue]
		                                                 usingBlock:^(NSNotification * _Nonnull note) {
			NSWindow *w = (NSWindow *)note.object;
			// Lower behind newly activated macOS windows without hiding the guest window.
			w.level = NSNormalWindowLevel;
		}] retain];
	}
}

void ns_restore_window_opaque(SDL_Window *window)
{
	if (![NSThread isMainThread]) {
		return;
	}
	if (!window) {
		remove_transparent_observers(nil, true);
		return;
	}
	NSWindow *cocoaWindow = get_nswindow(window);
	remove_transparent_observers(cocoaWindow, cocoaWindow == nil);
	if (!cocoaWindow || ![cocoaWindow isKindOfClass:[NSWindow class]]) {
		return;
	}
	[cocoaWindow setOpaque:YES];
	[cocoaWindow setBackgroundColor:[NSColor blackColor]];
	[cocoaWindow setHasShadow:YES];
	[cocoaWindow setIgnoresMouseEvents:NO];
	ssSetContentLayersOpaque(cocoaWindow, YES);
	cocoaWindow.level = NSNormalWindowLevel;
}

bool ns_macosx_seamless_mouse_local_point(SDL_Window *window, float *out_x, float *out_y)
{
	if (!window || !out_x || !out_y || ![NSThread isMainThread]) {
		return false;
	}
	NSWindow *cocoaWindow = get_nswindow(window);
	if (!cocoaWindow || ![cocoaWindow isKindOfClass:[NSWindow class]]) {
		return false;
	}
	NSView *cv = [cocoaWindow contentView];
	if (!cv) {
		return false;
	}
	const NSPoint screenPt = [NSEvent mouseLocation];
	const NSRect winRect = [cocoaWindow convertRectFromScreen:NSMakeRect(screenPt.x, screenPt.y, 0.0, 0.0)];
	const NSPoint local = [cv convertPoint:winRect.origin fromView:nil];
	*out_x = (float)local.x;
	*out_y = (float)([cv isFlipped] ? local.y : (cv.bounds.size.height - local.y));
	return true;
}

void set_mouse_ignore(SDL_Window *window, int flag) {
	if (!window || ![NSThread isMainThread]) {
		return;
	}
	NSWindow *cocoaWindow = get_nswindow(window);
	if (cocoaWindow && [cocoaWindow isKindOfClass:[NSWindow class]]) {
		cocoaWindow.ignoresMouseEvents = flag ? YES : NO;
	}
}

#endif // SDL_VERSION_ATLEAST(3, 0, 0)

void set_menu_bar_visible_osx(bool visible)
{
	[NSMenu setMenuBarVisible:(visible ? YES : NO)];
}

namespace {

enum SSDockOsFamily {
	SSDockOsClassic = 0,
	SSDockOs7,
	SSDockOs8,
	SSDockOs9,
	SSDockOs93,
};

typedef CFTypeRef (*SSLSGetCurrentApplicationASN_fn)(void);
typedef OSStatus (*SSLSSetApplicationInformationItem_fn)(int, CFTypeRef, CFStringRef, CFTypeRef, CFDictionaryRef *);

static NSString *g_lastDockDisplayName = nil;
static NSInteger g_lastDockIconFamily = -1;
static BOOL g_dockOsLockedTo93 = NO;
static NSMutableDictionary<NSNumber *, NSImage *> *g_dockIconCache = nil;

static BOOL ssDockPresentationAllowed(void) {
	const char *hide = getenv("NS_SDL_HIDE_WINDOW");
	if (hide && strcmp(hide, "1") == 0) {
		return NO;
	}
	const char *driver = getenv("SDL_VIDEODRIVER");
	if (driver && (strcmp(driver, "dummy") == 0 || strcmp(driver, "offscreen") == 0)) {
		return NO;
	}
	return YES;
}

static SSDockOsFamily ssParseDockOsFamily(NSString *raw) {
	if (!raw) {
		return SSDockOsClassic;
	}
	NSString *trimmed = [raw stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
	if ([trimmed length] == 0) {
		return SSDockOsClassic;
	}
	NSString *lower = [trimmed lowercaseString];
	const char *s = [lower UTF8String];
	if (!s) {
		return SSDockOsClassic;
	}

	// Scan for first major.minor sequence (e.g. "9.2.2", "9.3", "8.6", "7.5.5").
	for (const char *p = s; *p; ++p) {
		if (*p >= '7' && *p <= '9' && p[1] == '.' && p[2] >= '0' && p[2] <= '9') {
			const int major = *p - '0';
			const int minor = p[2] - '0';
			if (major == 9) {
				return (minor >= 3) ? SSDockOs93 : SSDockOs9;
			}
			return (major == 8) ? SSDockOs8 : SSDockOs7;
		}
	}

	if ([lower containsString:@"newworld"] || [lower containsString:@"os 9"] || [lower isEqualToString:@"9"]) {
		return SSDockOs9;
	}
	if ([lower containsString:@"oldworld"] || [lower containsString:@"os 8"] || [lower isEqualToString:@"8"]) {
		return SSDockOs8;
	}
	if ([lower containsString:@"system 7"] || [lower containsString:@"os 7"] || [lower isEqualToString:@"7"]) {
		return SSDockOs7;
	}
	return SSDockOsClassic;
}

static NSImage *ssLoadDockIcon(SSDockOsFamily family) {
	if (!g_dockIconCache) {
		g_dockIconCache = [[NSMutableDictionary alloc] init];
	}
	NSNumber *key = [NSNumber numberWithInt:(int)family];
	NSImage *cached = [g_dockIconCache objectForKey:key];
	if (cached) {
		return cached;
	}

	// Embedded Base64 WebP payloads (decoded natively by NSImage on macOS 11+)
	// keep bare dev builds and packaged .app bundles identical with zero
	// runtime asset-path coupling (generated from SheepStation/assets/dock-icons/).
	const char *b64 = kSSDockIconBootWebpB64;
	switch (family) {
		case SSDockOs7:
			b64 = kSSDockIconSystem7WebpB64;
			break;
		case SSDockOs8:
			b64 = kSSDockIconMacOs8WebpB64;
			break;
		case SSDockOs9:
			b64 = kSSDockIconMacOs9WebpB64;
			break;
		case SSDockOs93:
			b64 = kSSDockIconOs93WebpB64;
			break;
		case SSDockOsClassic:
		default:
			break;
	}

	NSString *b64Str = [NSString stringWithUTF8String:b64];
	NSData *data = b64Str
	    ? [[[NSData alloc] initWithBase64EncodedString:b64Str
	                                           options:NSDataBase64DecodingIgnoreUnknownCharacters] autorelease]
	    : nil;
	NSImage *img = data ? [[[NSImage alloc] initWithData:data] autorelease] : nil;
	if (img) {
		[img setSize:NSMakeSize(256.0, 256.0)];
		[g_dockIconCache setObject:img forKey:key];
	}
	return img;
}

static void ssApplyDockDisplayNameOnMain(NSString *name) {
	if (!name || [name length] == 0) {
		return;
	}
	if (g_lastDockDisplayName && [g_lastDockDisplayName isEqualToString:name]) {
		return;
	}
	// Resolve LaunchServices runtime display-name SPI via dlsym so there is no
	// private header/link dependency and a missing symbol degrades cleanly.
	static BOOL resolved = NO;
	static SSLSGetCurrentApplicationASN_fn getASN = NULL;
	static SSLSSetApplicationInformationItem_fn setItem = NULL;
	static CFStringRef *displayNameKeyPtr = NULL;
	if (!resolved) {
		resolved = YES;
		void *ls = dlopen(
		    "/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/LaunchServices",
		    RTLD_LAZY);
		if (ls) {
			getASN = (SSLSGetCurrentApplicationASN_fn)dlsym(ls, "_LSGetCurrentApplicationASN");
			setItem = (SSLSSetApplicationInformationItem_fn)dlsym(ls, "_LSSetApplicationInformationItem");
			displayNameKeyPtr = (CFStringRef *)dlsym(ls, "_kLSDisplayNameKey");
		}
	}
	if (getASN && setItem && displayNameKeyPtr && *displayNameKeyPtr) {
		CFTypeRef asn = getASN();
		if (asn) {
			setItem(-2 /* kLSDefaultSessionID */, asn, *displayNameKeyPtr, (CFStringRef)name, NULL);
		}
	}
	[g_lastDockDisplayName release];
	g_lastDockDisplayName = [name copy];
}

static void ssApplyDockIdentityOnMain(NSString *displayName, NSString *osVersion, BOOL fromGuestSysv) {
	if (!ssDockPresentationAllowed()) {
		return;
	}
	if (!NSApp) {
		[NSApplication sharedApplication];
	}
	if (displayName && [displayName length] > 0) {
		ssApplyDockDisplayNameOnMain(displayName);
	}

	if (osVersion != nil || g_lastDockIconFamily < 0) {
		const SSDockOsFamily family = ssParseDockOsFamily(osVersion);

		// SheepStation OS 9.3 runs over a 9.2.2 System file whose Gestalt sysv still
		// reports 0x0922; never let guest [SYSV] downgrade a host-known OS 9.3 icon.
		if (fromGuestSysv && g_dockOsLockedTo93 && family == SSDockOs9) {
			return;
		}
		if (!fromGuestSysv && osVersion && [osVersion length] > 0) {
			g_dockOsLockedTo93 = (family == SSDockOs93);
		}

		if (g_lastDockIconFamily != (NSInteger)family) {
			NSImage *icon = ssLoadDockIcon(family);
			if (icon) {
				[NSApp setApplicationIconImage:icon];
				g_lastDockIconFamily = (NSInteger)family;
			}
		}
	}
}

} // namespace

void ns_macosx_set_dock_identity(const char *display_name, const char *os_version)
{
	if (!ssDockPresentationAllowed()) {
		return;
	}
	@autoreleasepool {
		NSString *nameStr = (display_name && display_name[0])
		    ? [[NSString stringWithUTF8String:display_name] copy]
		    : nil;
		NSString *osStr = (os_version && os_version[0])
		    ? [[NSString stringWithUTF8String:os_version] copy]
		    : nil;
		if ([NSThread isMainThread]) {
			ssApplyDockIdentityOnMain(nameStr, osStr, NO);
			[nameStr release];
			[osStr release];
		} else {
			dispatch_async(dispatch_get_main_queue(), ^{
				@autoreleasepool {
					ssApplyDockIdentityOnMain(nameStr, osStr, NO);
				}
				[nameStr release];
				[osStr release];
			});
		}
	}
}

void ns_macosx_notify_guest_os_version(int major, int minor, int patch)
{
	if (!ssDockPresentationAllowed() || major < 7 || major > 9) {
		return;
	}
	@autoreleasepool {
		NSString *osStr = [[NSString stringWithFormat:@"%d.%d.%d", major, minor, patch] copy];
		if ([NSThread isMainThread]) {
			ssApplyDockIdentityOnMain(nil, osStr, YES);
			[osStr release];
		} else {
			dispatch_async(dispatch_get_main_queue(), ^{
				@autoreleasepool {
					ssApplyDockIdentityOnMain(nil, osStr, YES);
				}
				[osStr release];
			});
		}
	}
}

#if SDL_VERSION_ATLEAST(3, 0, 0)

static NSString *const SSToolbarIdentifier = @"SheepStationMachineToolbar";
static NSToolbarItemIdentifier const SSToolbarPowerId = @"SSToolbarPower";
static NSToolbarItemIdentifier const SSToolbarDevicesId = @"SSToolbarDevices";
static NSToolbarItemIdentifier const SSToolbarLockResId = @"SSToolbarLockResolution";
static NSToolbarItemIdentifier const SSToolbarResolutionId = @"SSToolbarResolution";
static NSToolbarItemIdentifier const SSToolbarMuteId = @"SSToolbarMute";
static NSToolbarItemIdentifier const SSToolbarPointerId = @"SSToolbarPointer";
static NSToolbarItemIdentifier const SSToolbarCpuId = @"SSToolbarCpu";
static NSToolbarItemIdentifier const SSToolbarLibraryId = @"SSToolbarLibrary";

static NSImage *ssSymbolImage(NSString *symbolName, NSString *accessibilityLabel) {
	if (@available(macOS 11.0, *)) {
		NSImage *img = [NSImage imageWithSystemSymbolName:symbolName
		                         accessibilityDescription:accessibilityLabel];
		if (img) {
			[img setTemplate:YES];
			return img;
		}
	}
	return nil;
}

static NSString *ssJsonString(NSDictionary *dict, NSString *key) {
	id val = [dict objectForKey:key];
	if ([val isKindOfClass:[NSString class]]) {
		return (NSString *)val;
	}
	return nil;
}

static BOOL ssJsonBool(NSDictionary *dict, NSString *key, BOOL fallback) {
	id val = [dict objectForKey:key];
	if ([val isKindOfClass:[NSNumber class]]) {
		return [(NSNumber *)val boolValue];
	}
	return fallback;
}

// Observer-only AppKit state: no drawing/layout requests or image contents.
static void ssTraceToolbarView(const char *role, NSView *view) {
	NSRect frame = [view frame], bounds = [view bounds];
	fprintf(stderr, "[TOOLBAR-STATE] view role=%s ptr=%p class=%s window=%p super=%p "
	        "frame=%.1f,%.1f,%.1f,%.1f bounds=%.1f,%.1f,%.1f,%.1f hidden=%d alpha=%.3f\n",
	        role, (void *)view, view ? class_getName([view class]) : "nil", (void *)[view window],
	        (void *)[view superview], frame.origin.x, frame.origin.y, frame.size.width, frame.size.height,
	        bounds.origin.x, bounds.origin.y, bounds.size.width, bounds.size.height,
	        (int)[view isHidden], (double)[view alphaValue]);
	if ([view isKindOfClass:[NSButton class]]) {
		NSButton *button = (NSButton *)view;
		NSImage *image = [button image];
		NSSize size = [image size];
		NSCell *cell = [button cell];
		fprintf(stderr, "[TOOLBAR-STATE] button=%p title='%s' image=%p image_size=%.1f,%.1f "
		        "image_position=%ld enabled=%d state=%ld cell=%p cell_class=%s cell_title='%s' cell_image=%p\n",
		        (void *)button, [[button title] UTF8String], (void *)image, size.width, size.height,
		        (long)[button imagePosition], (int)[button isEnabled], (long)[button state],
		        (void *)cell, cell ? class_getName([cell class]) : "nil",
		        [[cell title] UTF8String], (void *)[cell image]);
	}
}

@interface SSManagedChromeController : NSObject <NSToolbarDelegate> {
	NSWindow *_window;
	NSToolbar *_toolbar;
	NSMenu *_mainMenu;

	// Dynamic menu references updated on chrome sync.
	NSMenuItem *_restartMenuItem;
	NSMenuItem *_saveSnapshotMenuItem;
	NSMenuItem *_suspendMenuItem;
	NSMenuItem *_muteMenuItem;
	NSMenuItem *_pointerMenuItem;
	NSMenuItem *_lockResolutionMenuItem;
	NSMenuItem *_seamlessMenuItem;
	NSMenuItem *_fullscreenMenuItem;
	NSMenuItem *_opticalParentItem;
	NSMenu *_opticalMenu;
	NSMenuItem *_workDiskParentItem;
	NSMenu *_workDiskMenu;
	NSMenuItem *_sharedFolderParentItem;
	NSMenu *_sharedFolderMenu;
	NSMenuItem *_stageFolderMenuItem;
	NSMenu *_windowMenu;
	NSInteger _windowStaticCount;

	// Toolbar controls & dynamic toolbar menus.
	NSMenu *_toolbarPowerMenu;
	NSMenuItem *_toolbarRestartItem;
	NSMenuItem *_toolbarSuspendItem;
	NSMenu *_toolbarDevicesMenu;
	NSButton *_lockResolutionButton;
	NSButton *_resolutionButton;
	NSButton *_muteButton;
	NSButton *_pointerButton;
	NSButton *_libraryButton;
	NSTextField *_cpuLabel;

	// Current state.
	NSManagedChromeCallbacks _callbacks;
	BOOL _resolutionLocked;
	BOOL _seamless;
	BOOL _hostMuted;
	BOOL _mouseGrabbed;
	BOOL _fullscreen;
	BOOL _canRestart;
	BOOL _snapshotBusy;
	int _cpuPct;
	NSString *_vmId;
	NSString *_macName;
	NSString *_resolutionLabel;
	NSSize _preFullscreenContentSize;
	unsigned _toolbarTraceSnapshots;
}

- (instancetype)initWithWindow:(NSWindow *)window callbacks:(const NSManagedChromeCallbacks *)callbacks;
- (BOOL)matchesWindow:(NSWindow *)window;
- (void)install;
- (void)teardown;
- (void)updateFromJson:(NSString *)jsonStr;
- (void)setCpuPercent:(int)cpuPct;
- (void)setFullscreenHidden:(BOOL)fullscreen;
- (void)setResolutionLocked:(BOOL)locked;
- (void)setSeamlessHidden:(BOOL)seamless;
- (void)traceToolbarState:(const char *)phase;
@end

static SSManagedChromeController *g_managedChrome = nil;
static void ssUpdateSeamlessStatusBar(NSWindow *window, BOOL visible, NSString *macName,
                                      const NSManagedChromeCallbacks *callbacks);

@implementation SSManagedChromeController

- (instancetype)initWithWindow:(NSWindow *)window callbacks:(const NSManagedChromeCallbacks *)callbacks {
	self = [super init];
	if (self) {
		_window = [window retain];
		if (callbacks) {
			_callbacks = *callbacks;
		}
		_canRestart = YES;
		_cpuPct = -1;
		_vmId = [@"" retain];
		const char *envDockName = getenv("NS_DOCK_NAME");
		if (envDockName && envDockName[0]) {
			NSString *initialName = [NSString stringWithUTF8String:envDockName];
			_macName = [(initialName && [initialName length] > 0) ? initialName : @"SheepStation Machine" copy];
		} else {
			_macName = [@"SheepStation Machine" retain];
		}
		_resolutionLabel = [@"Display" retain];
		_preFullscreenContentSize = NSZeroSize;
		_toolbarTraceSnapshots = 0;
	}
	return self;
}

- (void)dealloc {
	[self teardown];
	[_vmId release];
	[_macName release];
	[_resolutionLabel release];
	[super dealloc];
}

- (BOOL)matchesWindow:(NSWindow *)window {
	return _window != nil && _window == window;
}

- (NSMenuItem *)makeMenuItemWithTitle:(NSString *)title
                               action:(SEL)sel
                       representedObj:(id)obj
                              enabled:(BOOL)enabled {
	NSMenuItem *item = [[[NSMenuItem alloc] initWithTitle:(title ? title : @"")
	                                               action:sel
	                                        keyEquivalent:@""] autorelease];
	[item setKeyEquivalentModifierMask:0];
	[item setTarget:self];
	[item setRepresentedObject:obj];
	[item setEnabled:enabled];
	return item;
}

- (NSMenuItem *)makeActionItem:(NSString *)title actionId:(NSString *)actionId enabled:(BOOL)enabled {
	return [self makeMenuItemWithTitle:title
	                            action:@selector(handleMenuAction:)
	                    representedObj:actionId
	                           enabled:enabled];
}

- (NSMenuItem *)makeDisabledInfoItem:(NSString *)title {
	NSString *text = (title && [title length] > 0) ? title : @"Unavailable";
	NSMenuItem *item = [[[NSMenuItem alloc] initWithTitle:text
	                                               action:nil
	                                        keyEquivalent:@""] autorelease];
	[item setKeyEquivalentModifierMask:0];
	[item setEnabled:NO];
	return item;
}

- (NSButton *)makeToolbarButtonWithSymbol:(NSString *)symbol
                            fallbackTitle:(NSString *)fallback
                                  tooltip:(NSString *)tooltip
                                   action:(SEL)sel
                               toggleMode:(BOOL)toggle {
	NSButton *btn = [[[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 32, 26)] autorelease];
	[btn setButtonType:(toggle ? NSButtonTypePushOnPushOff : NSButtonTypeMomentaryPushIn)];
	if (@available(macOS 11.0, *)) {
		[btn setBezelStyle:NSBezelStyleToolbar];
	} else {
		[btn setBezelStyle:NSBezelStyleTexturedRounded];
	}
	NSImage *img = ssSymbolImage(symbol, tooltip ? tooltip : fallback);
	if (img) {
		[btn setImage:img];
		[btn setImagePosition:NSImageOnly];
	} else {
		[btn setTitle:(fallback ? fallback : @"")];
	}
	[btn setToolTip:(tooltip ? tooltip : @"")];
	[btn setTarget:self];
	[btn setAction:sel];
	[btn sizeToFit];
	NSRect f = [btn frame];
	if (f.size.width < 28.0) {
		f.size.width = 28.0;
		[btn setFrame:f];
	}
	return btn;
}

- (void)emitAction:(NSString *)actionId {
	if (_callbacks.emit_menu_action && actionId) {
		_callbacks.emit_menu_action([actionId UTF8String]);
	}
}

- (void)handleMenuAction:(NSMenuItem *)sender {
	NSString *actionId = [sender representedObject];
	if ([actionId isKindOfClass:[NSString class]]) {
		[self emitAction:actionId];
	}
}

- (void)handleCloseRequested:(id)sender {
	(void)sender;
	if (_callbacks.emit_close_requested) {
		if (_callbacks.emit_close_requested()) {
			return;
		}
	}
	[self emitAction:@"mac.shutdown"];
}

- (void)handleAbout:(id)sender {
	[NSApp orderFrontStandardAboutPanel:sender];
}

- (void)handleHideApp:(id)sender {
	[NSApp hide:sender];
}

- (void)handleToggleLockResolution:(id)sender {
	(void)sender;
	_resolutionLocked = !_resolutionLocked;
	if (_callbacks.set_resolution_locked) {
		_callbacks.set_resolution_locked(_resolutionLocked);
	}
	[self syncInteractiveControls];
	[self emitAction:@"view.lock_resolution"];
}

- (void)handleToggleSeamless:(id)sender {
	(void)sender;
	const BOOL prev = _seamless;
	const BOOL next = !prev;
	if (_callbacks.set_seamless) {
		if (!_callbacks.set_seamless(next ? true : false)) {
			[self syncInteractiveControls];
			return;
		}
	} else {
		[self setSeamlessHidden:next];
	}
	[self syncInteractiveControls];
	if (_seamless != prev) {
		[self emitAction:(_seamless ? @"view.seamless_entered" : @"view.seamless_exited")];
	}
}

- (void)handleToolbarResolution:(id)sender {
	(void)sender;
	[self emitAction:@"view.resolution"];
}

- (void)handleToolbarMute:(id)sender {
	(void)sender;
	// Keep toggle state bound to authoritative synced state rather than AppKit's click-flip.
	[self syncInteractiveControls];
	[self emitAction:@"mac.mute"];
}

- (void)handleToolbarPointer:(id)sender {
	(void)sender;
	// Keep toggle state bound to authoritative synced state rather than AppKit's click-flip.
	[self syncInteractiveControls];
	[self emitAction:@"mac.pointer_grab"];
}

- (void)handleToolbarLibrary:(id)sender {
	(void)sender;
	[self emitAction:@"window.library"];
}

- (void)buildMainMenu {
	NSMenu *bar = [[NSMenu alloc] initWithTitle:@""];
	[bar setAutoenablesItems:NO];

	// 1. Application menu
	NSMenuItem *appBarItem = [[[NSMenuItem alloc] initWithTitle:@"SheepStation Machine" action:nil keyEquivalent:@""] autorelease];
	NSMenu *appMenu = [[[NSMenu alloc] initWithTitle:@"SheepStation Machine"] autorelease];
	[appMenu setAutoenablesItems:NO];
	[appMenu addItem:[self makeMenuItemWithTitle:@"About SheepStation Machine" action:@selector(handleAbout:) representedObj:nil enabled:YES]];
	[appMenu addItem:[NSMenuItem separatorItem]];
	[appMenu addItem:[self makeActionItem:@"Settings…" actionId:@"mac.settings" enabled:YES]];
	[appMenu addItem:[self makeActionItem:@"Show Library" actionId:@"window.library" enabled:YES]];
	[appMenu addItem:[NSMenuItem separatorItem]];
	[appMenu addItem:[self makeMenuItemWithTitle:@"Hide Mac Display" action:@selector(handleHideApp:) representedObj:nil enabled:YES]];
	[appMenu addItem:[NSMenuItem separatorItem]];
	[appMenu addItem:[self makeMenuItemWithTitle:@"Quit Mac…" action:@selector(handleCloseRequested:) representedObj:nil enabled:YES]];
	[appBarItem setSubmenu:appMenu];
	[bar addItem:appBarItem];

	// 2. File menu
	NSMenuItem *fileBarItem = [[[NSMenuItem alloc] initWithTitle:@"File" action:nil keyEquivalent:@""] autorelease];
	NSMenu *fileMenu = [[[NSMenu alloc] initWithTitle:@"File"] autorelease];
	[fileMenu setAutoenablesItems:NO];
	[fileMenu addItem:[self makeActionItem:@"New Mac…" actionId:@"file.newmac" enabled:YES]];
	[fileMenu addItem:[self makeActionItem:@"Import Mac…" actionId:@"file.import" enabled:YES]];
	[fileMenu addItem:[NSMenuItem separatorItem]];
	[fileMenu addItem:[self makeMenuItemWithTitle:@"Close Window" action:@selector(handleCloseRequested:) representedObj:nil enabled:YES]];
	[fileBarItem setSubmenu:fileMenu];
	[bar addItem:fileBarItem];

	// 3. Machine menu
	NSMenuItem *machineBarItem = [[[NSMenuItem alloc] initWithTitle:@"Machine" action:nil keyEquivalent:@""] autorelease];
	NSMenu *machineMenu = [[[NSMenu alloc] initWithTitle:@"Machine"] autorelease];
	[machineMenu setAutoenablesItems:NO];
	[machineMenu addItem:[self makeActionItem:@"Shut Down…" actionId:@"mac.shutdown" enabled:YES]];
	_restartMenuItem = [[self makeActionItem:@"Restart…" actionId:@"mac.restart" enabled:YES] retain];
	[machineMenu addItem:_restartMenuItem];
	[machineMenu addItem:[NSMenuItem separatorItem]];
	_saveSnapshotMenuItem = [[self makeActionItem:@"Save Snapshot" actionId:@"mac.savesnapshot" enabled:YES] retain];
	[machineMenu addItem:_saveSnapshotMenuItem];
	_suspendMenuItem = [[self makeActionItem:@"Suspend & Close" actionId:@"mac.suspend" enabled:YES] retain];
	[machineMenu addItem:_suspendMenuItem];
	[machineMenu addItem:[NSMenuItem separatorItem]];
	[machineMenu addItem:[self makeActionItem:@"Force Stop…" actionId:@"mac.forcestop" enabled:YES]];
	[machineMenu addItem:[NSMenuItem separatorItem]];
	_muteMenuItem = [[self makeActionItem:@"Mute Audio" actionId:@"mac.mute" enabled:YES] retain];
	[machineMenu addItem:_muteMenuItem];
	_pointerMenuItem = [[self makeActionItem:@"Capture Pointer" actionId:@"mac.pointer_grab" enabled:YES] retain];
	[machineMenu addItem:_pointerMenuItem];
	[machineMenu addItem:[self makeActionItem:@"Take Screenshot" actionId:@"mac.screenshot" enabled:YES]];
	[machineMenu addItem:[NSMenuItem separatorItem]];
	[machineMenu addItem:[self makeActionItem:@"Mac Settings…" actionId:@"mac.settings" enabled:YES]];
	[machineBarItem setSubmenu:machineMenu];
	[bar addItem:machineBarItem];

	// 4. View menu
	NSMenuItem *viewBarItem = [[[NSMenuItem alloc] initWithTitle:@"View" action:nil keyEquivalent:@""] autorelease];
	NSMenu *viewMenu = [[[NSMenu alloc] initWithTitle:@"View"] autorelease];
	[viewMenu setAutoenablesItems:NO];
	_lockResolutionMenuItem = [[self makeMenuItemWithTitle:@"Lock Resolution"
	                                               action:@selector(handleToggleLockResolution:)
	                                       representedObj:@"view.lock_resolution"
	                                              enabled:YES] retain];
	[viewMenu addItem:_lockResolutionMenuItem];
	[viewMenu addItem:[self makeActionItem:@"Display & Resolution…" actionId:@"view.resolution" enabled:YES]];
	_seamlessMenuItem = [[self makeMenuItemWithTitle:@"Seamless Mode"
	                                         action:@selector(handleToggleSeamless:)
	                                 representedObj:@"view.seamless"
	                                        enabled:YES] retain];
	[viewMenu addItem:_seamlessMenuItem];
	_fullscreenMenuItem = [[self makeActionItem:@"Enter Full Screen" actionId:@"view.fullscreen" enabled:YES] retain];
	[viewMenu addItem:_fullscreenMenuItem];
	[viewBarItem setSubmenu:viewMenu];
	[bar addItem:viewBarItem];

	// 5. Devices menu (3 parent submenu items ALWAYS enabled)
	NSMenuItem *devicesBarItem = [[[NSMenuItem alloc] initWithTitle:@"Devices" action:nil keyEquivalent:@""] autorelease];
	NSMenu *devicesMenu = [[[NSMenu alloc] initWithTitle:@"Devices"] autorelease];
	[devicesMenu setAutoenablesItems:NO];

	_opticalParentItem = [[NSMenuItem alloc] initWithTitle:@"Optical Drive" action:nil keyEquivalent:@""];
	[_opticalParentItem setEnabled:YES];
	_opticalMenu = [[NSMenu alloc] initWithTitle:@"Optical Drive"];
	[_opticalMenu setAutoenablesItems:NO];
	[_opticalParentItem setSubmenu:_opticalMenu];
	[devicesMenu addItem:_opticalParentItem];

	_workDiskParentItem = [[NSMenuItem alloc] initWithTitle:@"Work Disk" action:nil keyEquivalent:@""];
	[_workDiskParentItem setEnabled:YES];
	_workDiskMenu = [[NSMenu alloc] initWithTitle:@"Work Disk"];
	[_workDiskMenu setAutoenablesItems:NO];
	[_workDiskParentItem setSubmenu:_workDiskMenu];
	[devicesMenu addItem:_workDiskParentItem];

	_sharedFolderParentItem = [[NSMenuItem alloc] initWithTitle:@"Shared Folder" action:nil keyEquivalent:@""];
	[_sharedFolderParentItem setEnabled:YES];
	_sharedFolderMenu = [[NSMenu alloc] initWithTitle:@"Shared Folder"];
	[_sharedFolderMenu setAutoenablesItems:NO];
	[_sharedFolderParentItem setSubmenu:_sharedFolderMenu];
	[devicesMenu addItem:_sharedFolderParentItem];

	[devicesMenu addItem:[NSMenuItem separatorItem]];
	_stageFolderMenuItem = [[self makeActionItem:@"Insert Folder…" actionId:@"devices.stage" enabled:YES] retain];
	[devicesMenu addItem:_stageFolderMenuItem];
	[devicesBarItem setSubmenu:devicesMenu];
	[bar addItem:devicesBarItem];

	// 6. Window menu
	NSMenuItem *windowBarItem = [[[NSMenuItem alloc] initWithTitle:@"Window" action:nil keyEquivalent:@""] autorelease];
	_windowMenu = [[NSMenu alloc] initWithTitle:@"Window"];
	[_windowMenu setAutoenablesItems:NO];
	[_windowMenu addItem:[self makeActionItem:@"Show Library" actionId:@"window.library" enabled:YES]];
	[_windowMenu addItem:[NSMenuItem separatorItem]];
	_windowStaticCount = [_windowMenu numberOfItems];
	[windowBarItem setSubmenu:_windowMenu];
	[bar addItem:windowBarItem];

	// 7. Help menu
	NSMenuItem *helpBarItem = [[[NSMenuItem alloc] initWithTitle:@"Help" action:nil keyEquivalent:@""] autorelease];
	NSMenu *helpMenu = [[[NSMenu alloc] initWithTitle:@"Help"] autorelease];
	[helpMenu setAutoenablesItems:NO];
	[helpMenu addItem:[self makeActionItem:@"SheepStation Help" actionId:@"help.faq" enabled:YES]];
	[helpMenu addItem:[self makeActionItem:@"Create Bug Report…" actionId:@"help.bug_report" enabled:YES]];
	[helpBarItem setSubmenu:helpMenu];
	[bar addItem:helpBarItem];

	_mainMenu = bar;
	[NSApp setMainMenu:_mainMenu];
}

- (void)buildToolbarMenusAndControls {
	_toolbarPowerMenu = [[NSMenu alloc] initWithTitle:@"Power"];
	[_toolbarPowerMenu setAutoenablesItems:NO];
	[_toolbarPowerMenu addItem:[self makeActionItem:@"Shut Down…" actionId:@"mac.shutdown" enabled:YES]];
	_toolbarRestartItem = [[self makeActionItem:@"Restart…" actionId:@"mac.restart" enabled:YES] retain];
	[_toolbarPowerMenu addItem:_toolbarRestartItem];
	_toolbarSuspendItem = [[self makeActionItem:@"Suspend & Close" actionId:@"mac.suspend" enabled:YES] retain];
	[_toolbarPowerMenu addItem:_toolbarSuspendItem];
	[_toolbarPowerMenu addItem:[NSMenuItem separatorItem]];
	[_toolbarPowerMenu addItem:[self makeActionItem:@"Force Stop…" actionId:@"mac.forcestop" enabled:YES]];

	_toolbarDevicesMenu = [[NSMenu alloc] initWithTitle:@"Devices"];
	[_toolbarDevicesMenu setAutoenablesItems:NO];

	_lockResolutionButton = [[self makeToolbarButtonWithSymbol:@"lock.open"
	                                             fallbackTitle:@"Lock"
	                                                   tooltip:@"Lock Resolution"
	                                                    action:@selector(handleToggleLockResolution:)
	                                                toggleMode:YES] retain];

	_resolutionButton = [[self makeToolbarButtonWithSymbol:@"display"
	                                         fallbackTitle:@"Display"
	                                               tooltip:@"Display & Resolution…"
	                                                action:@selector(handleToolbarResolution:)
	                                            toggleMode:NO] retain];
	[_resolutionButton setImagePosition:NSImageLeft];
	[_resolutionButton setTitle:@"Display"];
	[_resolutionButton sizeToFit];

	_muteButton = [[self makeToolbarButtonWithSymbol:@"speaker.wave.2.fill"
	                                   fallbackTitle:@"Mute"
	                                         tooltip:@"Mute Audio"
	                                          action:@selector(handleToolbarMute:)
	                                      toggleMode:YES] retain];

	_pointerButton = [[self makeToolbarButtonWithSymbol:@"computermouse"
	                                      fallbackTitle:@"Pointer"
	                                            tooltip:@"Capture Pointer"
	                                             action:@selector(handleToolbarPointer:)
	                                         toggleMode:YES] retain];

	_libraryButton = [[self makeToolbarButtonWithSymbol:@"square.grid.2x2"
	                                      fallbackTitle:@"Library"
	                                            tooltip:@"Show Library"
	                                             action:@selector(handleToolbarLibrary:)
	                                         toggleMode:NO] retain];
	[_libraryButton setImagePosition:NSImageLeft];
	[_libraryButton setTitle:@"Library"];
	[_libraryButton sizeToFit];

	_cpuLabel = [[NSTextField labelWithString:@"CPU --%"] retain];
	[_cpuLabel setFont:[NSFont monospacedDigitSystemFontOfSize:11.0 weight:NSFontWeightMedium]];
	[_cpuLabel setTextColor:[NSColor secondaryLabelColor]];
	[_cpuLabel setAlignment:NSTextAlignmentCenter];
	[_cpuLabel sizeToFit];
	NSRect cf = [_cpuLabel frame];
	if (cf.size.width < 66.0) {
		cf.size.width = 66.0;
		[_cpuLabel setFrame:cf];
	}
}

- (void)install {
	[NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
	ns_macosx_set_dock_identity(getenv("NS_DOCK_NAME"), getenv("NS_DOCK_OS"));
	[self buildMainMenu];
	[self buildToolbarMenusAndControls];

	// Seed default Devices submenus before first sync arrives.
	[self rebuildSubmenusWithState:@{}];
	[self syncInteractiveControls];

	_toolbar = [[NSToolbar alloc] initWithIdentifier:SSToolbarIdentifier];
	[_toolbar setDelegate:self];
	[_toolbar setDisplayMode:NSToolbarDisplayModeIconOnly];
	[_toolbar setAllowsUserCustomization:NO];
	[_toolbar setAutosavesConfiguration:NO];
	[_toolbar setVisible:!_fullscreen];

	[_window setToolbar:_toolbar];
	if (@available(macOS 11.0, *)) {
		[_window setToolbarStyle:NSWindowToolbarStyleUnifiedCompact];
	}

	NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
	[nc addObserver:self
	       selector:@selector(windowWillEnterFullScreen:)
	           name:NSWindowWillEnterFullScreenNotification
	         object:_window];
	[nc addObserver:self
	       selector:@selector(windowDidEnterFullScreen:)
	           name:NSWindowDidEnterFullScreenNotification
	         object:_window];
	[nc addObserver:self
	       selector:@selector(windowDidExitFullScreen:)
	           name:NSWindowDidExitFullScreenNotification
	         object:_window];
}

- (void)clearMenuTargets:(NSMenu *)menu {
	if (!menu) {
		return;
	}
	for (NSMenuItem *item in [menu itemArray]) {
		[item setTarget:nil];
		if ([item hasSubmenu]) {
			[self clearMenuTargets:[item submenu]];
		}
	}
}

- (void)teardown {
	[[NSNotificationCenter defaultCenter] removeObserver:self];
	ssUpdateSeamlessStatusBar(nil, NO, nil, NULL);
	if (_window) {
		if ([_window toolbar] == _toolbar) {
			[_window setToolbar:nil];
		}
		[_window release];
		_window = nil;
	}
	if (_toolbar) {
		[_toolbar setDelegate:nil];
		[_toolbar release];
		_toolbar = nil;
	}
	[_lockResolutionButton setTarget:nil];
	[_resolutionButton setTarget:nil];
	[_muteButton setTarget:nil];
	[_pointerButton setTarget:nil];
	[_libraryButton setTarget:nil];
	[self clearMenuTargets:_mainMenu];
	[self clearMenuTargets:_toolbarPowerMenu];
	[self clearMenuTargets:_toolbarDevicesMenu];
	if (_mainMenu && [NSApp mainMenu] == _mainMenu) {
		[NSApp setMainMenu:nil];
	}
	[_restartMenuItem release]; _restartMenuItem = nil;
	[_saveSnapshotMenuItem release]; _saveSnapshotMenuItem = nil;
	[_suspendMenuItem release]; _suspendMenuItem = nil;
	[_muteMenuItem release]; _muteMenuItem = nil;
	[_pointerMenuItem release]; _pointerMenuItem = nil;
	[_lockResolutionMenuItem release]; _lockResolutionMenuItem = nil;
	[_seamlessMenuItem release]; _seamlessMenuItem = nil;
	[_fullscreenMenuItem release]; _fullscreenMenuItem = nil;
	[_opticalParentItem release]; _opticalParentItem = nil;
	[_opticalMenu release]; _opticalMenu = nil;
	[_workDiskParentItem release]; _workDiskParentItem = nil;
	[_workDiskMenu release]; _workDiskMenu = nil;
	[_sharedFolderParentItem release]; _sharedFolderParentItem = nil;
	[_sharedFolderMenu release]; _sharedFolderMenu = nil;
	[_stageFolderMenuItem release]; _stageFolderMenuItem = nil;
	[_windowMenu release]; _windowMenu = nil;
	[_mainMenu release]; _mainMenu = nil;

	[_toolbarPowerMenu release]; _toolbarPowerMenu = nil;
	[_toolbarRestartItem release]; _toolbarRestartItem = nil;
	[_toolbarSuspendItem release]; _toolbarSuspendItem = nil;
	[_toolbarDevicesMenu release]; _toolbarDevicesMenu = nil;
	[_lockResolutionButton release]; _lockResolutionButton = nil;
	[_resolutionButton release]; _resolutionButton = nil;
	[_muteButton release]; _muteButton = nil;
	[_pointerButton release]; _pointerButton = nil;
	[_libraryButton release]; _libraryButton = nil;
	[_cpuLabel release]; _cpuLabel = nil;
}

- (void)windowWillEnterFullScreen:(NSNotification *)note {
	(void)note;
	[self traceToolbarState:"will-enter"];
	if (_window && (([_window styleMask] & NSWindowStyleMaskFullScreen) == 0)) {
		_preFullscreenContentSize = [[_window contentView] bounds].size;
	}
}

- (void)windowDidEnterFullScreen:(NSNotification *)note {
	(void)note;
	[self setFullscreenHidden:YES];
	[self traceToolbarState:"did-enter"];
}

- (void)windowDidExitFullScreen:(NSNotification *)note {
	(void)note;
	const NSSize restoreSize = _preFullscreenContentSize;
	_preFullscreenContentSize = NSZeroSize;
	[self setFullscreenHidden:NO];
	[self traceToolbarState:"did-exit"];
	if (restoreSize.width > 0.0 && restoreSize.height > 0.0) {
		[self retain];
		dispatch_async(dispatch_get_main_queue(), ^{
			if (g_managedChrome == self && _window &&
			    (([_window styleMask] & NSWindowStyleMaskFullScreen) == 0)) {
				const NSSize cur = [[_window contentView] bounds].size;
				if (!NSEqualSizes(cur, restoreSize)) {
					[_window setContentSize:restoreSize];
				}
				[self traceToolbarState:"after-deferred-restore"];
			}
			[self release];
		});
	} else {
		[self traceToolbarState:"after-restore-not-scheduled"];
	}
}

- (void)traceToolbarState:(const char *)phase {
	// Two fullscreen round trips at most. Read getters only: repainting or
	// rebuilding here would erase the post-transition failure being measured.
	const char *trace = getenv("NS_HOST_INPUT_TRACE");
	if (!trace || !trace[0] || trace[0] == '0' || ![NSThread isMainThread] ||
	    _toolbarTraceSnapshots >= 8) return;
	const unsigned snapshot = ++_toolbarTraceSnapshots;
	fprintf(stderr, "[TOOLBAR-STATE] snapshot=%u limit=8 phase=%s controller=%p window=%p "
	        "toolbar=%p installed_toolbar=%p visible=%d display_mode=%ld items=%lu fullscreen=%d\n",
	        snapshot, phase, (void *)self, (void *)_window, (void *)_toolbar, (void *)[_window toolbar],
	        (int)[_toolbar isVisible], (long)[_toolbar displayMode], (unsigned long)[[_toolbar items] count],
	        (int)(([_window styleMask] & NSWindowStyleMaskFullScreen) != 0));
	for (NSToolbarItem *item in [_toolbar items]) {
		NSString *identifier = [item itemIdentifier];
		NSView *retained = nil;
		if ([identifier isEqualToString:SSToolbarLockResId]) retained = _lockResolutionButton;
		else if ([identifier isEqualToString:SSToolbarResolutionId]) retained = _resolutionButton;
		else if ([identifier isEqualToString:SSToolbarMuteId]) retained = _muteButton;
		else if ([identifier isEqualToString:SSToolbarPointerId]) retained = _pointerButton;
		else if ([identifier isEqualToString:SSToolbarCpuId]) retained = _cpuLabel;
		else if ([identifier isEqualToString:SSToolbarLibraryId]) retained = _libraryButton;
		NSView *installed = [item view];
		NSImage *image = [item image];
		NSSize size = [image size];
		fprintf(stderr, "[TOOLBAR-STATE] item id='%s' ptr=%p class=%s installed_view=%p retained_view=%p "
		        "same_view=%d label='%s' title='%s' image=%p image_size=%.1f,%.1f\n",
		        [identifier UTF8String], (void *)item, class_getName([item class]), (void *)installed,
		        (void *)retained, (int)(installed == retained), [[item label] UTF8String],
		        [[item title] UTF8String], (void *)image, size.width, size.height);
		ssTraceToolbarView("installed", installed);
		if (retained && retained != installed) ssTraceToolbarView("retained", retained);
	}
	if (snapshot == 8) fprintf(stderr, "[TOOLBAR-STATE] snapshot limit reached; observer stops for this controller\n");
}

- (void)setFullscreenHidden:(BOOL)fullscreen {
	if (fullscreen && !_fullscreen && _window &&
	    (([_window styleMask] & NSWindowStyleMaskFullScreen) == 0) &&
	    _preFullscreenContentSize.width <= 0.0) {
		_preFullscreenContentSize = [[_window contentView] bounds].size;
	}
	_fullscreen = fullscreen;
	// AppKit owns fullscreen toolbar presentation. Toggling visibility here
	// left button content blank after exit in an AppKit-only macOS 27 witness.
	// Keep fullscreen state and size restoration independent of that visibility.
	if (!fullscreen && _window &&
	    (([_window styleMask] & NSWindowStyleMaskFullScreen) == 0) &&
	    _preFullscreenContentSize.width > 0.0 && _preFullscreenContentSize.height > 0.0) {
		[_window setContentSize:_preFullscreenContentSize];
	}
	if (_fullscreenMenuItem) {
		[_fullscreenMenuItem setTitle:(fullscreen ? @"Exit Full Screen" : @"Enter Full Screen")];
	}
}

- (void)setResolutionLocked:(BOOL)locked {
	_resolutionLocked = locked;
	[self syncInteractiveControls];
}

- (void)setSeamlessHidden:(BOOL)seamless {
	_seamless = seamless;
	// Borderless seamless windows cannot host an NSToolbar, and macOS 26/27 AppKit
	// leaves toolbar button images blank if toggled via -[NSToolbar setVisible:].
	// Detach before borderless entry and re-attach only once titled style is restored.
	if (seamless) {
		if (_window && _toolbar && [_window toolbar] == _toolbar) {
			[_window setToolbar:nil];
		}
	} else {
		ssUpdateSeamlessStatusBar(nil, NO, nil, NULL);
		if (_window && _toolbar && [_window toolbar] != _toolbar &&
		    (([_window styleMask] & NSWindowStyleMaskTitled) != 0)) {
			[_window setToolbar:_toolbar];
			if (@available(macOS 11.0, *)) {
				[_window setToolbarStyle:NSWindowToolbarStyleUnifiedCompact];
			}
			[_toolbar setVisible:!_fullscreen];
		}
	}
	[self syncInteractiveControls];
}

- (void)setCpuPercent:(int)cpuPct {
	if (cpuPct < 0) {
		_cpuPct = -1;
	} else if (cpuPct > 999) {
		_cpuPct = 999;
	} else {
		_cpuPct = cpuPct;
	}
	if (_cpuLabel) {
		NSString *text = (_cpuPct >= 0)
		    ? [NSString stringWithFormat:@"CPU %d%%", _cpuPct]
		    : @"CPU --%";
		[_cpuLabel setStringValue:text];
	}
}

- (void)syncInteractiveControls {
	if (_restartMenuItem) {
		[_restartMenuItem setEnabled:_canRestart];
	}
	if (_toolbarRestartItem) {
		[_toolbarRestartItem setEnabled:_canRestart];
	}
	if (_saveSnapshotMenuItem) {
		[_saveSnapshotMenuItem setEnabled:!_snapshotBusy];
	}
	if (_suspendMenuItem) {
		[_suspendMenuItem setEnabled:!_snapshotBusy];
	}
	if (_toolbarSuspendItem) {
		[_toolbarSuspendItem setEnabled:!_snapshotBusy];
	}
	if (_muteMenuItem) {
		[_muteMenuItem setState:(_hostMuted ? NSControlStateValueOn : NSControlStateValueOff)];
	}
	if (_pointerMenuItem) {
		[_pointerMenuItem setState:(_mouseGrabbed ? NSControlStateValueOn : NSControlStateValueOff)];
	}
	if (_lockResolutionMenuItem) {
		[_lockResolutionMenuItem setState:(_resolutionLocked ? NSControlStateValueOn : NSControlStateValueOff)];
	}
	if (_seamlessMenuItem) {
		[_seamlessMenuItem setState:(_seamless ? NSControlStateValueOn : NSControlStateValueOff)];
		[_seamlessMenuItem setTitle:(_seamless ? @"Exit Seamless Mode" : @"Seamless Mode")];
	}
	if (_fullscreenMenuItem) {
		[_fullscreenMenuItem setTitle:(_fullscreen ? @"Exit Full Screen" : @"Enter Full Screen")];
	}
	if (_lockResolutionButton) {
		[_lockResolutionButton setState:(_resolutionLocked ? NSControlStateValueOn : NSControlStateValueOff)];
		NSString *sym = _resolutionLocked ? @"lock.fill" : @"lock.open";
		NSString *tip = _resolutionLocked ? @"Unlock Resolution" : @"Lock Resolution";
		NSImage *img = ssSymbolImage(sym, tip);
		if (img) {
			[_lockResolutionButton setImage:img];
		}
		[_lockResolutionButton setToolTip:tip];
	}
	if (_resolutionButton) {
		NSString *label = ([_resolutionLabel length] > 0) ? _resolutionLabel : @"Display";
		[_resolutionButton setTitle:label];
		[_resolutionButton setToolTip:[NSString stringWithFormat:@"Display & Resolution (%@)", label]];
		[_resolutionButton sizeToFit];
	}
	if (_muteButton) {
		[_muteButton setState:(_hostMuted ? NSControlStateValueOn : NSControlStateValueOff)];
		NSString *sym = _hostMuted ? @"speaker.slash.fill" : @"speaker.wave.2.fill";
		NSString *tip = _hostMuted ? @"Unmute Audio" : @"Mute Audio";
		NSImage *img = ssSymbolImage(sym, tip);
		if (img) {
			[_muteButton setImage:img];
		}
		[_muteButton setToolTip:tip];
	}
	if (_pointerButton) {
		[_pointerButton setState:(_mouseGrabbed ? NSControlStateValueOn : NSControlStateValueOff)];
		[_pointerButton setToolTip:(_mouseGrabbed ? @"Release Pointer" : @"Capture Pointer")];
	}
}

- (void)appendGuestToolsToMenu:(NSMenu *)menu state:(NSDictionary *)dict {
	// Admission and build/update status come from the parent's shared Guest Tools
	// readiness. Missing initial state stays disabled; insertion rechecks in Rust.
	BOOL enabled = ssJsonBool(dict, @"guest_tools_enabled", NO);
	NSString *label = ssJsonBool(dict, @"guest_tools_update_available", NO)
	    ? @"Insert SheepStation Disc (Update Available)" : @"Insert SheepStation Disc";
	NSString *reason = ssJsonString(dict, @"guest_tools_reason");
	NSMenuItem *item = [self makeActionItem:label actionId:@"devices.optical.guesttools" enabled:enabled];
	if ([reason length] > 0) [item setToolTip:reason];
	[menu addItem:item];
	if ([reason length] > 0) [menu addItem:[self makeDisabledInfoItem:reason]];
}

- (void)rebuildSubmenusWithState:(NSDictionary *)dict {
	NSString *opticalReason = [ssJsonString(dict, @"optical_reason") stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
	NSString *workDiskReason = [ssJsonString(dict, @"work_disk_reason") stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
	NSString *sharedFolderReason = [ssJsonString(dict, @"shared_folder_reason") stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
	BOOL canUseOptical = ssJsonBool(dict, @"can_use_optical", YES);
	// Insert Folder stages a folder onto the optical drive (ATA device 1), so disable it whenever
	// optical insertion is refused (including while UnClassic occupies device 1).
	BOOL canInsertFolder = ([opticalReason length] == 0) && canUseOptical;
	[_stageFolderMenuItem setEnabled:canInsertFolder];
	BOOL hasDisc = ssJsonBool(dict, @"has_disc", NO);
	NSString *opticalLabel = ssJsonString(dict, @"optical_label");
	BOOL canUseWritable = ssJsonBool(dict, @"can_use_writable_volumes", YES);
	BOOL hasWorkDisk = ssJsonBool(dict, @"has_work_disk", NO);
	BOOL workDiskOnMac = ssJsonBool(dict, @"work_disk_on_the_mac", NO);

	// 1. Optical Drive submenu (parent ALWAYS enabled).
	[_opticalParentItem setEnabled:YES];
	[_opticalMenu removeAllItems];
	if ([opticalReason length] > 0) {
		[_opticalMenu addItem:[self makeDisabledInfoItem:opticalReason]];
	} else if (canUseOptical) {
		[_opticalMenu addItem:[self makeActionItem:@"Insert Optical Disc…" actionId:@"devices.optical.insert" enabled:YES]];
		if (hasDisc) {
			NSString *ejectTitle = ([opticalLabel length] > 0)
			    ? [NSString stringWithFormat:@"Eject %@", opticalLabel]
			    : @"Eject Optical Disc";
			[_opticalMenu addItem:[self makeActionItem:ejectTitle actionId:@"devices.optical.eject" enabled:YES]];
		}
		[_opticalMenu addItem:[self makeActionItem:@"Software Library…" actionId:@"devices.optical.library" enabled:YES]];
	} else {
		[_opticalMenu addItem:[self makeDisabledInfoItem:@"Optical Drive Unavailable"]];
	}

	[self appendGuestToolsToMenu:_opticalMenu state:dict];

	// 2. Work Disk submenu (parent ALWAYS enabled).
	[_workDiskParentItem setEnabled:YES];
	[_workDiskMenu removeAllItems];
	if ([workDiskReason length] > 0) {
		[_workDiskMenu addItem:[self makeDisabledInfoItem:workDiskReason]];
	} else if (canUseWritable) {
		if (workDiskOnMac) {
			[_workDiskMenu addItem:[self makeActionItem:@"Open Work Disk" actionId:@"devices.workdisk.open" enabled:YES]];
			[_workDiskMenu addItem:[self makeActionItem:@"Detach Work Disk" actionId:@"devices.workdisk.detach" enabled:YES]];
		} else {
			NSString *attachTitle = hasWorkDisk ? @"Attach Work Disk" : @"Create Work Disk…";
			[_workDiskMenu addItem:[self makeActionItem:attachTitle actionId:@"devices.workdisk.attach" enabled:YES]];
			[_workDiskMenu addItem:[self makeActionItem:@"Attach Writable Disk Image…" actionId:@"devices.workdisk.attachimage" enabled:YES]];
		}
	} else {
		[_workDiskMenu addItem:[self makeDisabledInfoItem:@"Work Disk Unavailable"]];
	}

	// 3. Shared Folder submenu (parent ALWAYS enabled).
	[_sharedFolderParentItem setEnabled:YES];
	[_sharedFolderMenu removeAllItems];
	if ([sharedFolderReason length] > 0) {
		[_sharedFolderMenu addItem:[self makeDisabledInfoItem:sharedFolderReason]];
	}
	[_sharedFolderMenu addItem:[self makeActionItem:@"Open Shared Folder Settings…" actionId:@"devices.sharedfolder.open" enabled:YES]];

	// Populate a detached menu: refilling one already attached to NSMenuToolbarItem
	// lets AppKit hide its first real item as the popup title. Assign only after
	// every item is present, leaving any menu currently being tracked untouched.
	if (_toolbarDevicesMenu) {
		NSMenu *nextMenu = [[NSMenu alloc] initWithTitle:@"Devices"];
		[nextMenu setAutoenablesItems:NO];
		if ([opticalReason length] > 0) {
			[nextMenu addItem:[self makeDisabledInfoItem:opticalReason]];
		} else if (canUseOptical) {
			[nextMenu addItem:[self makeActionItem:@"Insert Optical Disc…" actionId:@"devices.optical.insert" enabled:YES]];
			if (hasDisc) {
				NSString *ejectTitle = ([opticalLabel length] > 0)
				    ? [NSString stringWithFormat:@"Eject %@", opticalLabel]
				    : @"Eject Optical Disc";
				[nextMenu addItem:[self makeActionItem:ejectTitle actionId:@"devices.optical.eject" enabled:YES]];
			}
			[nextMenu addItem:[self makeActionItem:@"Software Library…" actionId:@"devices.optical.library" enabled:YES]];
		} else {
			[nextMenu addItem:[self makeDisabledInfoItem:@"Optical Drive Unavailable"]];
		}
		[self appendGuestToolsToMenu:nextMenu state:dict];
		[nextMenu addItem:[NSMenuItem separatorItem]];
		if ([workDiskReason length] > 0) {
			[nextMenu addItem:[self makeDisabledInfoItem:workDiskReason]];
		} else if (canUseWritable) {
			if (workDiskOnMac) {
				[nextMenu addItem:[self makeActionItem:@"Open Work Disk" actionId:@"devices.workdisk.open" enabled:YES]];
			} else {
				[nextMenu addItem:[self makeActionItem:(hasWorkDisk ? @"Attach Work Disk" : @"Create Work Disk…")
				                                         actionId:@"devices.workdisk.attach"
				                                          enabled:YES]];
			}
		} else {
			[nextMenu addItem:[self makeDisabledInfoItem:@"Work Disk Unavailable"]];
		}
		[nextMenu addItem:[self makeActionItem:@"Open Shared Folder Settings…" actionId:@"devices.sharedfolder.open" enabled:YES]];
		[nextMenu addItem:[NSMenuItem separatorItem]];
		[nextMenu addItem:[self makeActionItem:@"Insert Folder…" actionId:@"devices.stage" enabled:canInsertFolder]];

		// Initial seeding precedes toolbar creation. Later syncs replace every
		// installed Devices item before releasing our ownership of the old menu.
		if (@available(macOS 10.15, *)) {
			for (NSToolbarItem *item in [_toolbar items]) {
				if ([[item itemIdentifier] isEqualToString:SSToolbarDevicesId] &&
				    [item isKindOfClass:[NSMenuToolbarItem class]]) {
					[(NSMenuToolbarItem *)item setMenu:nextMenu];
				}
			}
		}
		[_toolbarDevicesMenu release];
		_toolbarDevicesMenu = nextMenu;
	}

	// Rebuild Window menu open Macs list.
	if (_windowMenu) {
		while ([_windowMenu numberOfItems] > _windowStaticCount) {
			[_windowMenu removeItemAtIndex:([_windowMenu numberOfItems] - 1)];
		}
		id openMacsObj = [dict objectForKey:@"open_macs"];
		if ([openMacsObj isKindOfClass:[NSArray class]]) {
			for (id entry in (NSArray *)openMacsObj) {
				if (![entry isKindOfClass:[NSDictionary class]]) {
					continue;
				}
				NSDictionary *entryDict = (NSDictionary *)entry;
				NSString *entryId = ssJsonString(entryDict, @"id");
				NSString *entryName = ssJsonString(entryDict, @"name");
				if ([entryId length] == 0 || [entryName length] == 0) {
					continue;
				}
				NSMenuItem *winItem = [self makeActionItem:entryName
				                                  actionId:[NSString stringWithFormat:@"window.focus:%@", entryId]
				                                   enabled:YES];
				if ([entryId isEqualToString:_vmId]) {
					[winItem setState:NSControlStateValueOn];
				}
				[_windowMenu addItem:winItem];
			}
		} else if ([_vmId length] > 0 && [_macName length] > 0) {
			NSMenuItem *winItem = [self makeActionItem:_macName
			                                  actionId:[NSString stringWithFormat:@"window.focus:%@", _vmId]
			                                   enabled:YES];
			[winItem setState:NSControlStateValueOn];
			[_windowMenu addItem:winItem];
		}
	}
}

- (void)updateFromJson:(NSString *)jsonStr {
	if (!jsonStr || [jsonStr length] == 0) {
		return;
	}
	NSData *data = [jsonStr dataUsingEncoding:NSUTF8StringEncoding];
	if (!data) {
		return;
	}
	NSError *err = nil;
	id parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:&err];
	if (![parsed isKindOfClass:[NSDictionary class]]) {
		return;
	}
	NSDictionary *dict = (NSDictionary *)parsed;
	NSString *nextVmId = ssJsonString(dict, @"vm_id");
	if (nextVmId) {
		[_vmId release];
		_vmId = [nextVmId copy];
	}
	NSString *nextName = ssJsonString(dict, @"mac_name");
	if (nextName && [nextName length] > 0) {
		[_macName release];
		_macName = [nextName copy];
	}
	NSString *nextOsVersion = ssJsonString(dict, @"os_version");
	if ((nextName && [nextName length] > 0) || (nextOsVersion && [nextOsVersion length] > 0)) {
		ns_macosx_set_dock_identity(
		    (nextName && [nextName length] > 0) ? [nextName UTF8String] : NULL,
		    (nextOsVersion && [nextOsVersion length] > 0) ? [nextOsVersion UTF8String] : NULL);
	}
	NSString *nextResLabel = ssJsonString(dict, @"resolution_label");
	if (nextResLabel && [nextResLabel length] > 0) {
		[_resolutionLabel release];
		_resolutionLabel = [nextResLabel copy];
	}
	_resolutionLocked = ssJsonBool(dict, @"resolution_locked", _resolutionLocked);
	_hostMuted = ssJsonBool(dict, @"host_muted", _hostMuted);
	_mouseGrabbed = ssJsonBool(dict, @"mouse_grabbed", _mouseGrabbed);
	_canRestart = ssJsonBool(dict, @"can_restart", _canRestart);
	_snapshotBusy = ssJsonBool(dict, @"snapshot_busy", _snapshotBusy);
	BOOL nextFullscreen = ssJsonBool(dict, @"fullscreen", _fullscreen);
	if (nextFullscreen != _fullscreen) {
		[self setFullscreenHidden:nextFullscreen];
	}
	BOOL nextSeamless = ssJsonBool(dict, @"seamless", _seamless);
	if (nextSeamless != _seamless) {
		[self setSeamlessHidden:nextSeamless];
	}
	if (_seamless) {
		ssUpdateSeamlessStatusBar(_window, YES, _macName, &_callbacks);
	} else {
		ssUpdateSeamlessStatusBar(nil, NO, nil, NULL);
	}
	[self rebuildSubmenusWithState:dict];
	[self syncInteractiveControls];
}

#pragma mark - NSToolbarDelegate

- (NSArray<NSToolbarItemIdentifier> *)toolbarDefaultItemIdentifiers:(NSToolbar *)toolbar {
	(void)toolbar;
	return @[
		SSToolbarPowerId,
		SSToolbarDevicesId,
		SSToolbarLockResId,
		SSToolbarResolutionId,
		SSToolbarMuteId,
		SSToolbarPointerId,
		NSToolbarFlexibleSpaceItemIdentifier,
		SSToolbarCpuId,
		SSToolbarLibraryId,
	];
}

- (NSArray<NSToolbarItemIdentifier> *)toolbarAllowedItemIdentifiers:(NSToolbar *)toolbar {
	return [self toolbarDefaultItemIdentifiers:toolbar];
}

- (NSToolbarItem *)toolbar:(NSToolbar *)toolbar
     itemForItemIdentifier:(NSToolbarItemIdentifier)itemIdentifier
 willBeInsertedIntoToolbar:(BOOL)flag {
	(void)toolbar;
	(void)flag;
	if ([itemIdentifier isEqualToString:SSToolbarPowerId]) {
		if (@available(macOS 10.15, *)) {
			NSMenuToolbarItem *item = [[[NSMenuToolbarItem alloc] initWithItemIdentifier:itemIdentifier] autorelease];
			[item setLabel:@"Power"];
			[item setPaletteLabel:@"Power"];
			[item setToolTip:@"Power"];
			[item setShowsIndicator:YES];
			[item setMenu:_toolbarPowerMenu];
			NSImage *img = ssSymbolImage(@"power", @"Power");
			if (img) {
				[item setImage:img];
			} else {
				[item setTitle:@"Power"];
			}
			return item;
		}
		NSToolbarItem *item = [[[NSToolbarItem alloc] initWithItemIdentifier:itemIdentifier] autorelease];
		[item setLabel:@"Power"];
		[item setPaletteLabel:@"Power"];
		[item setToolTip:@"Power"];
		return item;
	}
	if ([itemIdentifier isEqualToString:SSToolbarDevicesId]) {
		if (@available(macOS 10.15, *)) {
			NSMenuToolbarItem *item = [[[NSMenuToolbarItem alloc] initWithItemIdentifier:itemIdentifier] autorelease];
			[item setLabel:@"Devices"];
			[item setPaletteLabel:@"Devices"];
			[item setToolTip:@"Devices & Media"];
			[item setShowsIndicator:YES];
			[item setMenu:_toolbarDevicesMenu];
			NSImage *img = ssSymbolImage(@"opticaldiscdrive", @"Devices");
			if (img) {
				[item setImage:img];
			} else {
				[item setTitle:@"Devices"];
			}
			return item;
		}
		NSToolbarItem *item = [[[NSToolbarItem alloc] initWithItemIdentifier:itemIdentifier] autorelease];
		[item setLabel:@"Devices"];
		[item setPaletteLabel:@"Devices"];
		[item setToolTip:@"Devices & Media"];
		return item;
	}
	if ([itemIdentifier isEqualToString:SSToolbarLockResId]) {
		NSToolbarItem *item = [[[NSToolbarItem alloc] initWithItemIdentifier:itemIdentifier] autorelease];
		[item setLabel:@"Lock Resolution"];
		[item setPaletteLabel:@"Lock Resolution"];
		[item setToolTip:@"Lock Resolution"];
		[item setView:_lockResolutionButton];
		return item;
	}
	if ([itemIdentifier isEqualToString:SSToolbarResolutionId]) {
		NSToolbarItem *item = [[[NSToolbarItem alloc] initWithItemIdentifier:itemIdentifier] autorelease];
		[item setLabel:@"Display"];
		[item setPaletteLabel:@"Display & Resolution"];
		[item setToolTip:@"Display & Resolution"];
		[item setView:_resolutionButton];
		return item;
	}
	if ([itemIdentifier isEqualToString:SSToolbarMuteId]) {
		NSToolbarItem *item = [[[NSToolbarItem alloc] initWithItemIdentifier:itemIdentifier] autorelease];
		[item setLabel:@"Mute"];
		[item setPaletteLabel:@"Mute Audio"];
		[item setToolTip:@"Mute Audio"];
		[item setView:_muteButton];
		return item;
	}
	if ([itemIdentifier isEqualToString:SSToolbarPointerId]) {
		NSToolbarItem *item = [[[NSToolbarItem alloc] initWithItemIdentifier:itemIdentifier] autorelease];
		[item setLabel:@"Pointer"];
		[item setPaletteLabel:@"Capture Pointer"];
		[item setToolTip:@"Capture Pointer"];
		[item setView:_pointerButton];
		return item;
	}
	if ([itemIdentifier isEqualToString:SSToolbarCpuId]) {
		NSToolbarItem *item = [[[NSToolbarItem alloc] initWithItemIdentifier:itemIdentifier] autorelease];
		[item setLabel:@"CPU"];
		[item setPaletteLabel:@"CPU Utilization"];
		[item setToolTip:@"Emulator CPU Utilization"];
		[item setView:_cpuLabel];
		return item;
	}
	if ([itemIdentifier isEqualToString:SSToolbarLibraryId]) {
		NSToolbarItem *item = [[[NSToolbarItem alloc] initWithItemIdentifier:itemIdentifier] autorelease];
		[item setLabel:@"Library"];
		[item setPaletteLabel:@"Show Library"];
		[item setToolTip:@"Show Library"];
		[item setView:_libraryButton];
		return item;
	}
	return nil;
}

@end

@interface SSSeamlessDotView : NSView
@end

@implementation SSSeamlessDotView
- (NSView *)hitTest:(NSPoint)point {
	(void)point;
	return nil;
}
@end

// Parallels Coherence-style status bar indicator shown only while Seamless mode is active.
@interface SSSeamlessStatusBarController : NSObject {
	NSStatusItem *_statusItem;
	NSWindow *_window;
	NSString *_macName;
	NSManagedChromeCallbacks _callbacks;
	NSMenu *_menu;
	NSMenuItem *_headerItem;
	NSMenuItem *_settingsItem;
	NSMenuItem *_shutdownItem;
	NSMenuItem *_actionSepItem;
}
- (void)updateWithWindow:(NSWindow *)window macName:(NSString *)macName callbacks:(const NSManagedChromeCallbacks *)callbacks;
- (void)teardown;
@end

static SSSeamlessStatusBarController *g_seamlessStatusBar = nil;

@implementation SSSeamlessStatusBarController

- (instancetype)init {
	self = [super init];
	if (self) {
		_macName = [@"SheepStation Machine" retain];
		_statusItem = [[[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength] retain];
		NSStatusBarButton *button = [_statusItem button];
		if (button) {
			NSImage *img = ssSymbolImage(@"macwindow.on.rectangle", @"SheepStation Seamless Mode");
			if (img) {
				[button setImage:img];
			} else {
				[button setTitle:@"Mac"];
			}
			// Render a small accent dot at bottom-right to signal active Seamless mode.
			const NSRect b = [button bounds];
			const CGFloat bw = (b.size.width >= 20.0 ? b.size.width : 26.0);
			const CGFloat bh = (b.size.height >= 16.0 ? b.size.height : 22.0);
			const BOOL flipped = [button isFlipped];
			const CGFloat dotY = flipped ? (bh - 8.0) : 2.0;
			SSSeamlessDotView *dot = [[[SSSeamlessDotView alloc] initWithFrame:NSMakeRect(bw - 7.0, dotY, 6.0, 6.0)] autorelease];
			[dot setWantsLayer:YES];
			[[dot layer] setCornerRadius:3.0];
			[[dot layer] setBackgroundColor:[[NSColor systemBlueColor] CGColor]];
			[[dot layer] setBorderWidth:0.75];
			[[dot layer] setBorderColor:[[NSColor windowBackgroundColor] CGColor]];
			[dot setAutoresizingMask:(NSViewMinXMargin | (flipped ? NSViewMinYMargin : NSViewMaxYMargin))];
			[button addSubview:dot];
		}

		_menu = [[NSMenu alloc] initWithTitle:@"Seamless Mode"];
		[_menu setAutoenablesItems:NO];

		_headerItem = [[NSMenuItem alloc] initWithTitle:@"SheepStation — Seamless Mode" action:nil keyEquivalent:@""];
		[_headerItem setEnabled:NO];
		[_menu addItem:_headerItem];
		[_menu addItem:[NSMenuItem separatorItem]];

		NSMenuItem *exitItem = [[[NSMenuItem alloc] initWithTitle:@"Exit Seamless Mode"
		                                                    action:@selector(handleExitSeamless:)
		                                             keyEquivalent:@""] autorelease];
		[exitItem setTarget:self];
		[exitItem setEnabled:YES];
		[_menu addItem:exitItem];

		NSMenuItem *frontItem = [[[NSMenuItem alloc] initWithTitle:@"Bring Classic Windows to Front"
		                                                     action:@selector(handleBringToFront:)
		                                              keyEquivalent:@""] autorelease];
		[frontItem setTarget:self];
		[frontItem setEnabled:YES];
		[_menu addItem:frontItem];

		_actionSepItem = [[NSMenuItem separatorItem] retain];
		[_menu addItem:_actionSepItem];

		_settingsItem = [[NSMenuItem alloc] initWithTitle:@"Mac Settings…"
		                                           action:@selector(handleMacSettings:)
		                                    keyEquivalent:@""];
		[_settingsItem setTarget:self];
		[_menu addItem:_settingsItem];

		_shutdownItem = [[NSMenuItem alloc] initWithTitle:@"Shut Down…"
		                                           action:@selector(handleShutDown:)
		                                    keyEquivalent:@""];
		[_shutdownItem setTarget:self];
		[_menu addItem:_shutdownItem];

		[_statusItem setMenu:_menu];
	}
	return self;
}

- (void)dealloc {
	[self teardown];
	[_macName release];
	[super dealloc];
}

- (void)updateWithWindow:(NSWindow *)window macName:(NSString *)macName callbacks:(const NSManagedChromeCallbacks *)callbacks {
	if (window != _window) {
		[_window release];
		_window = [window retain];
	}
	if (macName && [macName length] > 0 && ![macName isEqualToString:_macName]) {
		[_macName release];
		_macName = [macName copy];
	}
	if (callbacks) {
		_callbacks = *callbacks;
	}
	NSString *header = [NSString stringWithFormat:@"%@ — Seamless Mode", _macName];
	[_headerItem setTitle:header];
	[[_statusItem button] setToolTip:header];

	const BOOL hasManagedActions = (_callbacks.emit_menu_action != NULL);
	[_actionSepItem setHidden:!hasManagedActions];
	[_settingsItem setHidden:!hasManagedActions];
	[_settingsItem setEnabled:hasManagedActions];
	[_shutdownItem setHidden:!hasManagedActions];
	[_shutdownItem setEnabled:hasManagedActions];
}

- (void)handleExitSeamless:(id)sender {
	(void)sender;
	// Defer teardown/transition until NSMenu tracking finishes unwinding.
	[self retain];
	dispatch_async(dispatch_get_main_queue(), ^{
		if (g_seamlessStatusBar == self) {
			BOOL exited = YES;
			if (_callbacks.set_seamless) {
				exited = _callbacks.set_seamless(false) ? YES : NO;
			} else if (g_managedChrome) {
				[g_managedChrome setSeamlessHidden:NO];
			}
			if (exited && _callbacks.emit_menu_action) {
				_callbacks.emit_menu_action("view.seamless_exited");
			}
		}
		[self release];
	});
}

- (void)handleBringToFront:(id)sender {
	(void)sender;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
	[NSApp activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
	if (_window) {
		[_window makeKeyAndOrderFront:nil];
	}
}

- (void)handleMacSettings:(id)sender {
	(void)sender;
	if (_callbacks.emit_menu_action) {
		_callbacks.emit_menu_action("mac.settings");
	}
}

- (void)handleShutDown:(id)sender {
	(void)sender;
	if (_callbacks.emit_menu_action) {
		_callbacks.emit_menu_action("mac.shutdown");
	}
}

- (void)teardown {
	if (_menu) {
		for (NSMenuItem *item in [_menu itemArray]) {
			[item setTarget:nil];
		}
	}
	if (_statusItem) {
		[[NSStatusBar systemStatusBar] removeStatusItem:_statusItem];
		[_statusItem release];
		_statusItem = nil;
	}
	[_window release]; _window = nil;
	[_headerItem release]; _headerItem = nil;
	[_settingsItem release]; _settingsItem = nil;
	[_shutdownItem release]; _shutdownItem = nil;
	[_actionSepItem release]; _actionSepItem = nil;
	[_menu release]; _menu = nil;
}

@end

static void ssUpdateSeamlessStatusBar(NSWindow *window, BOOL visible, NSString *macName,
                                      const NSManagedChromeCallbacks *callbacks) {
	if (!visible) {
		if (g_seamlessStatusBar) {
			[g_seamlessStatusBar teardown];
			[g_seamlessStatusBar release];
			g_seamlessStatusBar = nil;
		}
		return;
	}
	if (!g_seamlessStatusBar) {
		g_seamlessStatusBar = [[SSSeamlessStatusBarController alloc] init];
	}
	[g_seamlessStatusBar updateWithWindow:window macName:macName callbacks:callbacks];
}

void ns_macosx_install_managed_chrome(SDL_Window *window, const NSManagedChromeCallbacks *callbacks) {
	if (!window || ![NSThread isMainThread]) {
		return;
	}
	NSWindow *nswindow = get_nswindow(window);
	if (!nswindow) {
		return;
	}
	if (([nswindow styleMask] & NSWindowStyleMaskTitled) == 0 &&
	    ([nswindow styleMask] & NSWindowStyleMaskFullScreen) == 0) {
		return;
	}
	@autoreleasepool {
		if (g_managedChrome && [g_managedChrome matchesWindow:nswindow]) {
			return;
		}
		if (g_managedChrome) {
			[g_managedChrome teardown];
			[g_managedChrome release];
			g_managedChrome = nil;
		}
		g_managedChrome = [[SSManagedChromeController alloc] initWithWindow:nswindow callbacks:callbacks];
		[g_managedChrome install];
	}
}

void ns_macosx_remove_managed_chrome(SDL_Window *window) {
	if (![NSThread isMainThread] || !g_managedChrome) {
		return;
	}
	if (window != NULL) {
		NSWindow *nswindow = get_nswindow(window);
		if (nswindow && ![g_managedChrome matchesWindow:nswindow]) {
			return;
		}
	}
	@autoreleasepool {
		[g_managedChrome teardown];
		[g_managedChrome release];
		g_managedChrome = nil;
	}
}

void ns_macosx_update_managed_chrome(const char *json) {
	if (!json || ![NSThread isMainThread] || !g_managedChrome) {
		return;
	}
	@autoreleasepool {
		NSString *str = [NSString stringWithUTF8String:json];
		if (str) {
			[g_managedChrome updateFromJson:str];
		}
	}
}

void ns_macosx_chrome_set_cpu_percent(int cpu_pct) {
	if (![NSThread isMainThread] || !g_managedChrome) {
		return;
	}
	@autoreleasepool {
		[g_managedChrome setCpuPercent:cpu_pct];
	}
}

void ns_macosx_chrome_set_fullscreen(bool fullscreen) {
	if (![NSThread isMainThread] || !g_managedChrome) {
		return;
	}
	@autoreleasepool {
		[g_managedChrome setFullscreenHidden:(fullscreen ? YES : NO)];
	}
}

void ns_macosx_chrome_set_resolution_locked(bool locked) {
	if (![NSThread isMainThread] || !g_managedChrome) {
		return;
	}
	@autoreleasepool {
		[g_managedChrome setResolutionLocked:(locked ? YES : NO)];
	}
}

void ns_macosx_chrome_set_seamless(bool seamless) {
	if (![NSThread isMainThread] || !g_managedChrome) {
		return;
	}
	@autoreleasepool {
		[g_managedChrome setSeamlessHidden:(seamless ? YES : NO)];
	}
}

void ns_macosx_seamless_status_item_set(SDL_Window *window, bool visible, const char *mac_name,
                                        const NSManagedChromeCallbacks *callbacks) {
	if (![NSThread isMainThread]) {
		return;
	}
	@autoreleasepool {
		NSWindow *nswindow = window ? get_nswindow(window) : nil;
		NSString *nameStr = (mac_name && mac_name[0]) ? [NSString stringWithUTF8String:mac_name] : nil;
		ssUpdateSeamlessStatusBar(nswindow, visible ? YES : NO, nameStr, callbacks);
	}
}

void ns_macosx_raise_window(SDL_Window *window) {
	if (!window || ![NSThread isMainThread]) {
		return;
	}
	@autoreleasepool {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
		[NSApp activateIgnoringOtherApps:YES];
#pragma clang diagnostic pop
		NSWindow *nswindow = get_nswindow(window);
		if (nswindow) {
			[nswindow makeKeyAndOrderFront:nil];
		}
	}
}

bool ns_macosx_yield_activation_to_pid(int target_pid) {
	if (target_pid <= 0 || ![NSThread isMainThread]) {
		return false;
	}
	@autoreleasepool {
		NSRunningApplication *target =
		    [NSRunningApplication runningApplicationWithProcessIdentifier:(pid_t)target_pid];
		if (!target) {
			return false;
		}
		if (@available(macOS 14.0, *)) {
			[NSApp yieldActivationToApplication:target];
		}
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
		[target activateWithOptions:(NSApplicationActivateAllWindows |
		                             NSApplicationActivateIgnoringOtherApps)];
#pragma clang diagnostic pop
		return true;
	}
}

bool ns_macosx_has_managed_chrome(SDL_Window *window) {
	if (!window || ![NSThread isMainThread] || !g_managedChrome) {
		return false;
	}
	return [g_managedChrome matchesWindow:get_nswindow(window)] ? true : false;
}

void ns_macosx_set_window_aspect(SDL_Window *window, int width, int height) {
	if (window && [NSThread isMainThread]) {
		if (width > 0 && height > 0) {
			[get_nswindow(window) setContentAspectRatio:NSMakeSize(width, height)];
			return;
		}
		// AppKit's NSWindow.aspectRatio contract cancels the constraint with
		// unit increments. A 0:0 ratio can yield a NaN height on Spaces exit.
		[get_nswindow(window) setResizeIncrements:NSMakeSize(1.0, 1.0)];
	}
}

bool ns_macosx_set_window_content_size(SDL_Window *window, int width, int height) {
	if (!window || width <= 0 || height <= 0 || ![NSThread isMainThread]) {
		return false;
	}
	@autoreleasepool {
		NSWindow *nswindow = get_nswindow(window);
		if (!nswindow || (([nswindow styleMask] & NSWindowStyleMaskFullScreen) != 0)) {
			return false;
		}
		// SDL_SetWindowSize calls +[NSWindow frameRectForContentRect:styleMask:]
		// which excludes NSToolbar height and shrinks contentView by 32 px. The
		// instance -[NSWindow setContentSize:] sizes the exact content rect.
		[nswindow setContentSize:NSMakeSize((CGFloat)width, (CGFloat)height)];
		return true;
	}
}

// Derived from ibraud/SheepRazor (Isaac Braud, SheepRazor/src/MacOSX/utils_macosx.mm, GPL-2.0-or-later).
// Allocates an IOSurface-backed, Metal-compatible 32-bit BGRA CVPixelBufferRef
// so SDL3 Metal textures can wrap host frame memory without staging copies.
void *ns_frame_buffer_create_osx(int width, int height)
{
	if (width <= 0 || height <= 0) {
		return NULL;
	}
	@autoreleasepool {
		NSDictionary *attrs = @{
			(id)kCVPixelBufferIOSurfacePropertiesKey: @{},
			(id)kCVPixelBufferMetalCompatibilityKey: @YES,
		};
		CVPixelBufferRef pb = NULL;
		const CVReturn rc = CVPixelBufferCreate(
			kCFAllocatorDefault,
			(size_t)width,
			(size_t)height,
			kCVPixelFormatType_32BGRA,
			(CFDictionaryRef)attrs,
			&pb);
		if (rc != kCVReturnSuccess || !pb) {
			return NULL;
		}
		return (void *)pb;
	}
}

void *ns_frame_buffer_lock_osx(void *buffer, int *pitch)
{
	if (!buffer) {
		if (pitch) {
			*pitch = 0;
		}
		return NULL;
	}
	CVPixelBufferRef pb = (CVPixelBufferRef)buffer;
	if (CVPixelBufferLockBaseAddress(pb, 0) != kCVReturnSuccess) {
		if (pitch) {
			*pitch = 0;
		}
		return NULL;
	}
	if (pitch) {
		*pitch = (int)CVPixelBufferGetBytesPerRow(pb);
	}
	return CVPixelBufferGetBaseAddress(pb);
}

void ns_frame_buffer_unlock_osx(void *buffer)
{
	if (!buffer) {
		return;
	}
	CVPixelBufferUnlockBaseAddress((CVPixelBufferRef)buffer, 0);
}

void ns_frame_buffer_release_osx(void *buffer)
{
	if (!buffer) {
		return;
	}
	CVPixelBufferRelease((CVPixelBufferRef)buffer);
}

#endif // SDL_VERSION_ATLEAST(3, 0, 0)

void *ns_macosx_current_runloop(void)
{
	return (void *)CFRunLoopGetCurrent();
}

int ns_macosx_run_main_runloop_once(double seconds)
{
	const CFRunLoopRunResult res = CFRunLoopRunInMode(kCFRunLoopDefaultMode, seconds, true);
	if (res == kCFRunLoopRunFinished)
		return 0;
	if (res == kCFRunLoopRunHandledSource)
		return 1;
	return 2;
}

void ns_macosx_stop_runloop(void *runloop)
{
	if (runloop)
		CFRunLoopStop((CFRunLoopRef)runloop);
}

void set_current_directory()
{
	NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
	chdir([[[[NSBundle mainBundle] bundlePath] stringByDeletingLastPathComponent] UTF8String]);
	[pool release];
}

bool MetalIsAvailable() {
	const int EL_CAPITAN = 15; // Darwin major version of El Capitan
	char s[16];
	size_t size = sizeof(s);
	int v;
	if (sysctlbyname("kern.osrelease", s, &size, NULL, 0) || sscanf(s, "%d", &v) != 1 || v < EL_CAPITAN) return false;
	id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
	bool r = dev != nil;
	[dev release];
	return r;
}
