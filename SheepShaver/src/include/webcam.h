/*
 *  webcam.h - Opt-in host webcam capture and paravirtual F-line bridge
 *
 *  SheepStation (C) 2026 Contributors
 *  GPL-2.0-or-later
 */

#ifndef WEBCAM_H
#define WEBCAM_H

#include <stddef.h>
#include <stdint.h>

// F-line gate selector for Classic Mac OS QuickTime Video Digitizer ('vdig').
static constexpr uint16 NS_GUEST_WEBCAM_OPCODE = 0xfe7fu;
static constexpr uint32 NS_GUEST_WEBCAM_MAGIC = 0x4e53434du;    // 'NSCM'
static constexpr uint32 NS_GUEST_WEBCAM_REPLY_OK = 0x4e534f4bu; // 'NSOK'

enum : uint32 {
	NS_WEBCAM_OP_QUERY = 0u,
	NS_WEBCAM_OP_OPEN = 1u,
	NS_WEBCAM_OP_CLOSE = 2u,
	NS_WEBCAM_OP_GRAB = 3u,
};

enum : uint32 {
	NS_WEBCAM_FMT_ARGB32 = 0x41524742u, // 'ARGB' (big-endian 32-bit xRGB/ARGB)
	NS_WEBCAM_FMT_RGB555 = 0x35353542u, // '555B' (big-endian 16-bit 555 RGB)
	NS_WEBCAM_FMT_2VUY   = 0x32767579u, // '2vuy' (UYVY 4:2:2 component video)
};

static constexpr uint16 NS_WEBCAM_DEFAULT_WIDTH = 320u;
static constexpr uint16 NS_WEBCAM_DEFAULT_HEIGHT = 240u;
static constexpr uint16 NS_WEBCAM_MIN_DIM = 16u;
static constexpr uint16 NS_WEBCAM_MAX_WIDTH = 640u;
static constexpr uint16 NS_WEBCAM_MAX_HEIGHT = 480u;
static constexpr uint32 NS_WEBCAM_MAX_ROWBYTES = 8192u;

static constexpr const char *NS_WEBCAM_TEST_PATTERN_DEVICE = "__test_pattern__";

extern bool WebcamFeatureEnabled(void);
extern void WebcamInit(void);
extern void WebcamExit(void);
extern void webcam_stop_capture(void);
extern void webcam_reset(void);

extern bool webcam_set_runtime_capture(bool enabled, const char *device_name);
extern void webcam_get_runtime_capture(bool *enabled, bool *active,
                                       char *device_out, size_t device_cap);

extern bool webcam_handle_guest_fline(uint32 op, uint32 a0,
                                      uint32 *d0, uint32 *d1,
                                      uint32 *d2, uint32 *d3);

#if defined(__APPLE__) && defined(HAVE_FRAMEWORK_AVFOUNDATION) && defined(HAVE_FRAMEWORK_COREMEDIA)
extern "C" {
bool ns_webcam_macos_is_authorized(void);
bool ns_webcam_macos_open(const char *device_name);
void ns_webcam_macos_close(void);
bool ns_webcam_macos_copy_latest_frame(int dst_w, int dst_h, uint8_t *bgra_out);
}
#endif

#endif
