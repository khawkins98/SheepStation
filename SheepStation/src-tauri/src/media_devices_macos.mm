#import <AVFoundation/AVFoundation.h>
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <stdlib.h>
#include <string.h>

static AVMediaType media_type_for_kind(int kind) {
    return kind == 1 ? AVMediaTypeVideo : AVMediaTypeAudio;
}

static int map_auth_status(AVAuthorizationStatus status) {
    switch (status) {
        case AVAuthorizationStatusAuthorized:
            return 3; // authorized
        case AVAuthorizationStatusDenied:
            return 2; // denied
        case AVAuthorizationStatusRestricted:
            return 1; // restricted
        case AVAuthorizationStatusNotDetermined:
        default:
            return 0; // not_determined
    }
}

extern "C" {

int ns_media_permission_status(int kind) {
    @autoreleasepool {
        AVAuthorizationStatus status = [AVCaptureDevice authorizationStatusForMediaType:media_type_for_kind(kind)];
        return map_auth_status(status);
    }
}

int ns_media_request_permission(int kind) {
    @autoreleasepool {
        AVMediaType mediaType = media_type_for_kind(kind);
        AVAuthorizationStatus current = [AVCaptureDevice authorizationStatusForMediaType:mediaType];
        if (current != AVAuthorizationStatusNotDetermined) {
            return map_auth_status(current);
        }
        __block BOOL granted = NO;
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [AVCaptureDevice requestAccessForMediaType:mediaType completionHandler:^(BOOL ok) {
            granted = ok;
            dispatch_semaphore_signal(sem);
        }];
        dispatch_semaphore_wait(sem, DISPATCH_TIME_FOREVER);
        AVAuthorizationStatus updated = [AVCaptureDevice authorizationStatusForMediaType:mediaType];
        if (updated != AVAuthorizationStatusNotDetermined) {
            return map_auth_status(updated);
        }
        return granted ? 3 : 2;
    }
}

char *ns_media_list_devices_json(int kind) {
    @autoreleasepool {
        AVMediaType mediaType = media_type_for_kind(kind);
        AVAuthorizationStatus auth = [AVCaptureDevice authorizationStatusForMediaType:mediaType];
        if (auth == AVAuthorizationStatusDenied || auth == AVAuthorizationStatusRestricted) {
            return strdup("[]");
        }
        NSMutableArray<AVCaptureDeviceType> *types = [NSMutableArray array];
        if (kind == 1) {
            [types addObject:AVCaptureDeviceTypeBuiltInWideAngleCamera];
            [types addObject:AVCaptureDeviceTypeExternal];
#ifdef __MAC_14_0
            if (@available(macOS 14.0, *)) {
                [types addObject:AVCaptureDeviceTypeContinuityCamera];
            }
#endif
        } else {
#ifdef __MAC_14_0
            if (@available(macOS 14.0, *)) {
                [types addObject:AVCaptureDeviceTypeMicrophone];
            } else
#endif
            {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
                [types addObject:AVCaptureDeviceTypeBuiltInMicrophone];
#pragma clang diagnostic pop
            }
            [types addObject:AVCaptureDeviceTypeExternal];
        }

        AVCaptureDeviceDiscoverySession *session =
            [AVCaptureDeviceDiscoverySession discoverySessionWithDeviceTypes:types
                                                                   mediaType:mediaType
                                                                    position:AVCaptureDevicePositionUnspecified];
        AVCaptureDevice *defaultDevice = [AVCaptureDevice defaultDeviceWithMediaType:mediaType];
        NSString *defaultId = defaultDevice ? defaultDevice.uniqueID : nil;

        NSMutableArray *items = [NSMutableArray array];
        for (AVCaptureDevice *dev in session.devices) {
            NSString *uid = dev.uniqueID ?: @"";
            NSString *name = dev.localizedName ?: uid;
            BOOL isDefault = (defaultId != nil && [uid isEqualToString:defaultId]);
            [items addObject:@{
                @"id": uid,
                @"name": name,
                @"is_default": @(isDefault)
            }];
        }

        NSData *jsonData = [NSJSONSerialization dataWithJSONObject:items options:0 error:nil];
        if (!jsonData) {
            return strdup("[]");
        }
        NSString *jsonStr = [[NSString alloc] initWithData:jsonData encoding:NSUTF8StringEncoding];
        if (!jsonStr) {
            return strdup("[]");
        }
        return strdup(jsonStr.UTF8String);
    }
}

void ns_media_free_string(char *ptr) {
    if (ptr) {
        free(ptr);
    }
}

} // extern "C"
