// SPDX-License-Identifier: MIT
// Host-only MSL -> MTLB fixture generator. Uses the same in-process request 13
// protocol as NativeAdrenoMetalV2.mm. Does not create a device or submit work.
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <dlfcn.h>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>

using Reply = void (^)(int32_t, const void *, size_t, const char *);
using Create = void *(*)(const char *);
using Build = void (*)(void *, void *, uint32_t, const void *, size_t, Reply);

static void *load_compiler() {
    const char *base = "/System/Library/PrivateFrameworks/MTLCompiler.framework/";
    if (auto lib = dlopen((std::string(base) + "MTLCompiler").c_str(), RTLD_NOW)) return lib;
    // Some releases expose only a versioned install name in the shared cache.
    // Use the path referenced by the linked Metal framework, as the frontend does.
    const std::string prefix = std::string(base) + "Versions/";
    for (unsigned i = 0; i < _dyld_image_count(); ++i) {
        auto path = _dyld_get_image_name(i);
        if (!path || !std::strstr(path, "/Metal.framework/")) continue;
        unsigned long n = 0;
        auto mh = reinterpret_cast<const mach_header_64 *>(_dyld_get_image_header(i));
        auto strings = reinterpret_cast<const char *>(getsectiondata(mh, "__TEXT", "__cstring", &n));
        for (size_t pos = 0; strings && pos < n;) {
            const char *str = strings + pos;
            const auto len = strnlen(str, n - pos);
            if (len == n - pos) break;
            std::string_view name(str, len);
            if (name.starts_with(prefix) && name.ends_with("/MTLCompiler")) {
                if (auto lib = dlopen(str, RTLD_NOW)) return lib;
            }
            pos += len + 1;
        }
    }
    return nullptr;
}

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s input.metal output.metallib\n", argv[0]);
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    const std::string source{std::istreambuf_iterator<char>(in), {}};
    if (source.empty() || source.find('\0') != std::string::npos) return 2;
    auto lib = load_compiler();
    auto create = lib ? reinterpret_cast<Create>(dlsym(lib, "MTLCodeGenServiceCreate")) : nullptr;
    auto build = lib ? reinterpret_cast<Build>(dlsym(lib, "MTLCodeGenServiceBuildRequest")) : nullptr;
    auto service = (create && build) ? create("nm-host-air") : nullptr;
    if (!service) {
        std::fprintf(stderr, "MTLCompiler unavailable; use Xcode Metal Toolchain instead.\n");
        return 1;
    }
    // Keep module artifacts under the caller's working directory.
    constexpr char opts[] = "--driver-mode=metal -x metal -std=metal3.1 -ffast-math -fmodules-cache-path=./msl-modules";
    const uint64_t src_size = (source.size() + 4) & ~uint64_t{3};
    const uint64_t opt_size = sizeof(opts);
    std::vector<uint8_t> request(16 + src_size + opt_size);
    memcpy(request.data(), &src_size, 8);
    memcpy(request.data() + 8, &opt_size, 8);
    memcpy(request.data() + 16, source.data(), source.size());
    memcpy(request.data() + 16 + src_size, opts, opt_size);
    __block bool ok = false;
    build(service, nullptr, 13, request.data(), request.size(),
          ^(int32_t status, const void *data, size_t size, const char *reason) {
        if (status || !data || size < 16) {
            std::fprintf(stderr, "MTLCompiler error %d: %s\n", status, reason ? reason : "invalid reply");
            return;
        }
        const auto *p = static_cast<const uint8_t *>(data);
        uint32_t header, warnings;
        memcpy(&header, p + 8, 4);
        memcpy(&warnings, p + 12, 4);
        const size_t pos = size_t(header) + warnings;
        if (header < 16 || pos + 4 > size || memcmp(p + pos, "MTLB", 4)) return;
        if (warnings) fwrite(p + header, 1, warnings, stderr);
        std::ofstream out(argv[2], std::ios::binary);
        out.write(reinterpret_cast<const char *>(p + pos), size - pos);
        out.close();
        ok = out.good();
    });
    if (!ok) std::fprintf(stderr, "Unable to create MTLB fixture.\n");
    return ok ? 0 : 1;
}
