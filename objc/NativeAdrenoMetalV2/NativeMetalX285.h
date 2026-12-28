// SPDX-License-Identifier: MIT
#pragma once
#import <Metal/Metal.h>
#include <IOKit/IOKitLib.h>
#include "NativeMetalV2FFI.h"

// Process-local bundle entry point. Obtain the principal class from the
// bundle, supply a retained service from your platform and explicitly choose
// its NmV2TransportProfile. The caller releases the service after this call.
// Registration with Metal or WindowServer is neither needed nor supported.
// Device creation requires NM_ADRENO_X2_85=offscreen and returns nil if the
// service and Mesa do not identify a supported X2-85. Counters for attempts
// at unsupported operations and deferred CPU blits are process-wide.
@protocol NMAdrenoX285Offscreen
+ (id<MTLDevice>)newDeviceWithService:(io_service_t)port transportProfile:(uint32_t)profile
    __attribute__((objc_method_family(none))) NS_RETURNS_RETAINED;
+ (uint64_t)unsupportedCalls;
+ (uint64_t)cpuBlitAttempts;
+ (BOOL)snapshot:(id<MTLDevice>)device counters:(NmV2TelemetrySnapshot *)counters;
@end
