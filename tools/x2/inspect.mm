// SPDX-License-Identifier: MIT
#include "device.hpp"

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc!=2 || (strcmp(argv[1],"--load") && strcmp(argv[1],"--host") && strcmp(argv[1],"--surface"))) {
            fprintf(stderr,"usage: x2-inspect --load|--host|--surface\n");
            return 2;
        }
        Class<X2Offscreen> plugin = loadX2();
        if (!plugin) return 1;
        puts("loaded AdrenoX285MetalDevice");
        if (!strcmp(argv[1],"--load")) return 0;
        id<MTLDevice> dev=openX2(plugin,!strcmp(argv[1],"--host"));
        NmV2TelemetrySnapshot counters{};
        if (!dev || ![plugin snapshot:dev counters:&counters] || counters.submit_count) {
            fprintf(stderr,"X2-85 service, identity or compiler check failed\n");
            return 1;
        }
        puts("device + Mesa target checked, no submissions");
        return 0;
    }
}
