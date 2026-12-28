// SPDX-License-Identifier: MIT
#pragma once
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <cstdio>
#include <cstring>
#include "../../objc/NativeAdrenoMetalV2/NativeMetalX285.h"

// Use the bundle next to the harness. No system discovery or default-device fallback.
#ifndef X2_TURNIP_REFERENCE
static Class<NMAdrenoX285Offscreen> loadX2() {
    NSString *base = NSBundle.mainBundle.executablePath.stringByDeletingLastPathComponent;
    NSBundle *bundle = [NSBundle bundleWithPath:[base stringByAppendingPathComponent:@"NativeMetalX285.bundle"]];
    NSError *error = nil;
    if (!bundle || ![bundle loadAndReturnError:&error]) {
        fprintf(stderr, "bundle load failed: %s\n", error.description.UTF8String ?: "missing bundle");
        return Nil;
    }
    Class cls = bundle.principalClass;
    if (![NSStringFromClass(cls) isEqual:@"AdrenoX285MetalDevice"] ||
        ![cls respondsToSelector:@selector(newDeviceWithService:transportProfile:)] ||
        ![cls respondsToSelector:@selector(snapshot:counters:)] ||
        ![cls respondsToSelector:@selector(unsupportedCalls)] ||
        ![cls respondsToSelector:@selector(cpuBlitAttempts)] ||
        ![[NSBundle bundleForClass:cls].bundlePath isEqual:bundle.bundlePath]) return Nil;
    return cls;
}
static id<MTLDevice> openX2(Class<NMAdrenoX285Offscreen> plugin, bool host) {
    if (!plugin) return nil;
    setenv("NM_ADRENO_X2_85", "offscreen", 1);
    setenv("NATIVE_METAL_FENCE_WAIT_TIMEOUT_MS", "5000", 1);
    setenv("NATIVE_METAL_DISABLE_SEED_CACHE", "1", 1);
    if (!getenv("NATIVE_METAL_CACHE_DIR")) setenv("NATIVE_METAL_DISABLE_DISK_CACHE", "1", 1);
    io_service_t service = IO_OBJECT_NULL;
    if (host) {
        // Test symbol comes only from the separate host fixture. Never enumerate or open a real GPU.
        auto simulated = (io_service_t (*)())dlsym(RTLD_DEFAULT, "nm_x2_simulated_service");
        if (!simulated || (service=simulated()) != 0x5ad0e001u) return nil;
    } else {
        if (getenv("DYLD_INSERT_LIBRARIES") || getenv("KMD_APP")) return nil;
        io_iterator_t it = IO_OBJECT_NULL;
        if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOAccelerator"), &it)) return nil;
        while (io_service_t candidate = IOIteratorNext(it)) {
            id prop = CFBridgingRelease(IORegistryEntryCreateCFProperty(candidate,
                CFSTR("SurfaceNativeRoute"), kCFAllocatorDefault, 0));
            if ([prop isKindOfClass:NSNumber.class] && ([prop unsignedIntValue]==1 || [prop unsignedIntValue]==2)) {
                if (service) {
                    IOObjectRelease(candidate);
                    IOObjectRelease(service);
                    IOObjectRelease(it);
                    return nil;
                }
                fprintf(stderr, "profile=SurfaceNativeRoute route=%u\n", [prop unsignedIntValue]);
                service = candidate;
            } else IOObjectRelease(candidate);
        }
        const bool valid=IOIteratorIsValid(it);
        IOObjectRelease(it);
        if (!valid) {
            if (service) IOObjectRelease(service);
            return nil;
        }
    }
    if (!service) return nil;
    id<MTLDevice> dev = [plugin newDeviceWithService:service transportProfile:NM_V2_SURFACE];
    IOObjectRelease(service);
    if (![NSStringFromClass([dev class]) isEqual:@"NMV2AdrenoX285Device"] ||
        ![dev.name isEqual:@"Qualcomm Adreno X2-85 (NativeMetal V2)"]) return nil;
    fprintf(stderr,"backend=%s driver=%s class=%s\n",host ? "host-service" : "native",
            dev.name.UTF8String,NSStringFromClass([dev class]).UTF8String);
    return dev;
}
#endif
