// SPDX-License-Identifier: MIT
#include "device.hpp"

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc!=2 || (strcmp(argv[1],"--load") && strcmp(argv[1],"--host") && strcmp(argv[1],"--surface"))) {
            fprintf(stderr,"usage: x2-inspect --load|--host|--surface\n");
            return 2;
        }
        Class<NMAdrenoX285Offscreen> plugin = loadX2();
        if (!plugin) return 1;
        puts("loaded AdrenoX285MetalDevice");
        if (!strcmp(argv[1],"--load")) return 0;
        id<MTLDevice> dev=openX2(plugin,!strcmp(argv[1],"--host"));
        NmV2TelemetrySnapshot counters{};
        if (!dev || ![plugin snapshot:dev counters:&counters] || counters.submit_count ||
            counters.inflight_batches || [plugin cpuBlitAttempts] || [plugin unsupportedCalls] ||
            ![dev supportsTextureSampleCount:1] || [dev supportsTextureSampleCount:2] ||
            [dev supportsTextureSampleCount:4]) {
            fprintf(stderr,"X2-85 service, identity or compiler check failed\n");
            return 1;
        }
        if (!strcmp(argv[1],"--host")) {
            auto bad=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                       width:64 height:64 mipmapped:NO];
            if ([dev newTextureWithDescriptor:bad]) return 1;
            bad.pixelFormat=MTLPixelFormatBGRA8Unorm;
            bad.mipmapLevelCount=2;
            if ([dev newTextureWithDescriptor:bad]) return 1;
            bad.mipmapLevelCount=1;
            bad.textureType=MTLTextureType2DMultisample;
            bad.sampleCount=4;
            if ([dev newTextureWithDescriptor:bad]) return 1;
            puts("rejected float, mipmapped and multisample targets");
        }
        puts("device + Mesa target checked, no submissions");
        return 0;
    }
}
