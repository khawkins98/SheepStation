/*
 *  webcam_macos.mm - Opt-in macOS AVFoundation camera capture backend
 *
 *  SheepStation (C) 2026 Contributors
 *  GPL-2.0-or-later
 */

#include "sysdeps.h"

#if defined(__APPLE__) && defined(HAVE_FRAMEWORK_AVFOUNDATION) && defined(HAVE_FRAMEWORK_COREMEDIA)

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#if __has_feature(objc_arc)
#define WEBCAM_RETAIN(x) (x)
#define WEBCAM_RELEASE(x) do { } while (0)
#else
#define WEBCAM_RETAIN(x) [(x) retain]
#define WEBCAM_RELEASE(x) [(x) release]
#endif

@interface NsWebcamSampleDelegate : NSObject <AVCaptureVideoDataOutputSampleBufferDelegate>
@end

namespace {

struct WebcamMacosState {
	std::mutex session_mutex;
	std::mutex frame_mutex;
	std::vector<uint8_t> latest_bgra;
	int latest_w = 0;
	int latest_h = 0;
	bool has_frame = false;
	bool is_open = false;

	AVCaptureSession *session = nil;
	AVCaptureDeviceInput *input = nil;
	AVCaptureVideoDataOutput *output = nil;
	NsWebcamSampleDelegate *delegate = nil;
	dispatch_queue_t queue = nil;
};

WebcamMacosState g_webcam_macos;

AVCaptureDevice *find_camera_device(const char *device_name) {
	NSMutableArray<AVCaptureDeviceType> *types = [NSMutableArray array];
	[types addObject:AVCaptureDeviceTypeBuiltInWideAngleCamera];
#ifdef __MAC_14_0
	if (@available(macOS 14.0, *)) {
		[types addObject:AVCaptureDeviceTypeExternal];
		[types addObject:AVCaptureDeviceTypeContinuityCamera];
	}
#endif
	AVCaptureDeviceDiscoverySession *discovery =
	    [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:types
	                                                           mediaType:AVMediaTypeVideo
	                                                            position:AVCaptureDevicePositionUnspecified];

	if (device_name && device_name[0] != '\0') {
		NSString *wanted = [NSString stringWithUTF8String:device_name];
		if (wanted) {
			for (AVCaptureDevice *dev in discovery.devices) {
				if ([dev.uniqueID isEqualToString:wanted] ||
				    [dev.localizedName isEqualToString:wanted]) {
					return dev;
				}
			}
			return nil;
		}
	}
	AVCaptureDevice *def = [AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeVideo];
	if (def)
		return def;
	return discovery.devices.firstObject;
}

void teardown_session_unlocked(void) {
	AVCaptureVideoDataOutput *output = g_webcam_macos.output;
	AVCaptureSession *session = g_webcam_macos.session;
	AVCaptureDeviceInput *input = g_webcam_macos.input;
	NsWebcamSampleDelegate *delegate = g_webcam_macos.delegate;
	dispatch_queue_t queue = g_webcam_macos.queue;

	{
		std::lock_guard<std::mutex> flock(g_webcam_macos.frame_mutex);
		g_webcam_macos.is_open = false;
		g_webcam_macos.has_frame = false;
		g_webcam_macos.latest_w = 0;
		g_webcam_macos.latest_h = 0;
		g_webcam_macos.latest_bgra.clear();
	}
	g_webcam_macos.output = nil;
	g_webcam_macos.delegate = nil;
	g_webcam_macos.input = nil;
	g_webcam_macos.session = nil;
	g_webcam_macos.queue = nil;

	if (output) {
		[output setSampleBufferDelegate:nil queue:nil];
	}
	if (session) {
		if (session.running) {
			[session stopRunning];
		}
		if (input) {
			[session removeInput:input];
		}
		if (output) {
			[session removeOutput:output];
		}
	}
	if (input) {
		WEBCAM_RELEASE(input);
	}
	if (output) {
		WEBCAM_RELEASE(output);
	}
	if (delegate) {
		WEBCAM_RELEASE(delegate);
	}
	if (session) {
		WEBCAM_RELEASE(session);
	}
	if (queue) {
#if !__has_feature(objc_arc)
		dispatch_release(queue);
#endif
	}
}

}  // namespace

@implementation NsWebcamSampleDelegate

- (void)captureOutput:(AVCaptureOutput *)captureOutput
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
           fromConnection:(AVCaptureConnection *)connection {
	(void)captureOutput;
	(void)connection;
	CVImageBufferRef img = CMSampleBufferGetImageBuffer(sampleBuffer);
	if (!img)
		return;
	if (CVPixelBufferLockBaseAddress(img, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess)
		return;
	const size_t w = CVPixelBufferGetWidth(img);
	const size_t h = CVPixelBufferGetHeight(img);
	const size_t src_stride = CVPixelBufferGetBytesPerRow(img);
	const uint8_t *src = static_cast<const uint8_t *>(CVPixelBufferGetBaseAddress(img));
	if (src && w >= 16 && h >= 16 && w <= 4096 && h <= 4096 && src_stride >= w * 4) {
		std::lock_guard<std::mutex> lock(g_webcam_macos.frame_mutex);
		if (g_webcam_macos.is_open) {
			g_webcam_macos.latest_bgra.resize(w * h * 4);
			for (size_t y = 0; y < h; ++y) {
				std::memcpy(g_webcam_macos.latest_bgra.data() + y * w * 4,
				            src + y * src_stride, w * 4);
			}
			g_webcam_macos.latest_w = static_cast<int>(w);
			g_webcam_macos.latest_h = static_cast<int>(h);
			g_webcam_macos.has_frame = true;
		}
	}
	CVPixelBufferUnlockBaseAddress(img, kCVPixelBufferLock_ReadOnly);
}

@end

extern "C" {

bool ns_webcam_macos_is_authorized(void) {
	@autoreleasepool {
		return [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo] ==
		       AVAuthorizationStatusAuthorized;
	}
}

bool ns_webcam_macos_open(const char *device_name) {
	@autoreleasepool {
		if ([AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeVideo] !=
		    AVAuthorizationStatusAuthorized) {
			return false;
		}
		std::lock_guard<std::mutex> lock(g_webcam_macos.session_mutex);
		teardown_session_unlocked();

		AVCaptureDevice *dev = find_camera_device(device_name);
		if (!dev)
			return false;

		NSError *err = nil;
		AVCaptureDeviceInput *input = [AVCaptureDeviceInput deviceInputWithDevice:dev error:&err];
		if (!input || err)
			return false;

		AVCaptureSession *session = [[AVCaptureSession alloc] init];
		if ([session canSetSessionPreset:AVCaptureSessionPreset320x240]) {
			session.sessionPreset = AVCaptureSessionPreset320x240;
		} else if ([session canSetSessionPreset:AVCaptureSessionPreset640x480]) {
			session.sessionPreset = AVCaptureSessionPreset640x480;
		}

		if (![session canAddInput:input]) {
			WEBCAM_RELEASE(session);
			return false;
		}
		[session addInput:input];

		AVCaptureVideoDataOutput *output = [[AVCaptureVideoDataOutput alloc] init];
		output.alwaysDiscardsLateVideoFrames = YES;
		output.videoSettings = @{
			(NSString *)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA)
		};
		if (![session canAddOutput:output]) {
			[session removeInput:input];
			WEBCAM_RELEASE(output);
			WEBCAM_RELEASE(session);
			return false;
		}
		[session addOutput:output];

		NsWebcamSampleDelegate *delegate = [[NsWebcamSampleDelegate alloc] init];
		dispatch_queue_t queue = dispatch_queue_create("com.khawkins.sheepstation.webcam",
		                                               DISPATCH_QUEUE_SERIAL);
		[output setSampleBufferDelegate:delegate queue:queue];

		g_webcam_macos.session = WEBCAM_RETAIN(session);
		g_webcam_macos.input = WEBCAM_RETAIN(input);
		g_webcam_macos.output = WEBCAM_RETAIN(output);
		g_webcam_macos.delegate = WEBCAM_RETAIN(delegate);
		g_webcam_macos.queue = queue;
		{
			std::lock_guard<std::mutex> flock(g_webcam_macos.frame_mutex);
			g_webcam_macos.is_open = true;
			g_webcam_macos.has_frame = false;
		}

		WEBCAM_RELEASE(session);
		WEBCAM_RELEASE(output);
		WEBCAM_RELEASE(delegate);

		[g_webcam_macos.session startRunning];
		if (!g_webcam_macos.session.running) {
			teardown_session_unlocked();
			return false;
		}
		return true;
	}
}

void ns_webcam_macos_close(void) {
	@autoreleasepool {
		std::lock_guard<std::mutex> lock(g_webcam_macos.session_mutex);
		teardown_session_unlocked();
	}
}

bool ns_webcam_macos_copy_latest_frame(int dst_w, int dst_h, uint8_t *bgra_out) {
	if (!bgra_out || dst_w <= 0 || dst_h <= 0)
		return false;
	std::lock_guard<std::mutex> lock(g_webcam_macos.frame_mutex);
	if (!g_webcam_macos.is_open)
		return false;
	if (!g_webcam_macos.has_frame || g_webcam_macos.latest_w <= 0 || g_webcam_macos.latest_h <= 0) {
		std::memset(bgra_out, 0, static_cast<size_t>(dst_w) * static_cast<size_t>(dst_h) * 4u);
		return true;
	}
	const int src_w = g_webcam_macos.latest_w;
	const int src_h = g_webcam_macos.latest_h;
	const uint8_t *src = g_webcam_macos.latest_bgra.data();
	for (int y = 0; y < dst_h; ++y) {
		const int sy = (y * src_h) / dst_h;
		const uint8_t *src_row = src + static_cast<size_t>(sy) * static_cast<size_t>(src_w) * 4u;
		uint8_t *dst_row = bgra_out + static_cast<size_t>(y) * static_cast<size_t>(dst_w) * 4u;
		for (int x = 0; x < dst_w; ++x) {
			const int sx = (x * src_w) / dst_w;
			std::memcpy(dst_row + static_cast<size_t>(x) * 4u,
			            src_row + static_cast<size_t>(sx) * 4u, 4u);
		}
	}
	return true;
}

}  // extern "C"

#endif
