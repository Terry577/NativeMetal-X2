// SPDX-License-Identifier: MIT
// x2-compare WIDTH HEIGHT FRAMES SCENE FORMAT < tightly-packed.raw
// Top-left origin. The only input is the renderer's pixel stream on stdin.
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>
#include <fcntl.h>
#include <zlib.h>

namespace {
using Pixel = std::array<uint8_t, 4>;
static_assert(sizeof(Pixel) == 4);
using Count = unsigned long long;

bool number(std::string_view s, unsigned min, unsigned max, unsigned &out) {
    const auto end = s.data() + s.size();
    const auto result = std::from_chars(s.data(), end, out);
    return result.ec == std::errc{} && result.ptr == end && out >= min && out <= max;
}

struct Reference {
    unsigned w, h, frames;
    std::string_view scene, format;

    bool configure(int argc, char **args) {
        if (argc != 6 || !number(args[1], 32, 2880, w) || !number(args[2], 32, 1920, h)
            || (w | h) & 1 || !number(args[3], 1, 1000, frames)) return false;
        scene = args[4];
        format = args[5];
        return (format == "rgba" || format == "bgra") &&
               (scene == "triangle" || scene == "texture" || scene == "blend" ||
                scene == "hole" || scene == "same" || scene == "split");
    }

    // The same permutation converts in either direction.
    Pixel convert(Pixel p) const {
        if (format == "bgra") std::swap(p[0], p[2]);
        return p;
    }

    void row(unsigned f, unsigned y, Pixel *out) const {
        Pixel c0{uint8_t(31 + 17*f), uint8_t(67 + 29*f), uint8_t(113 + 43*f), 255};
        Pixel c1{uint8_t(255-c0[0]), uint8_t(255-c0[1]), uint8_t(255-c0[2]), 255};
        unsigned edge = 0;  // hole reads slot 1, all C0
        if (scene == "triangle") {
            // x+y+1 < k+0.25 is equivalent to x < k-y for integer coordinates.
            const unsigned k = std::min(w,h)/2 + f%11;
            edge = y < k ? k-y : 0;
        } else if (scene == "texture") {
            edge = w/2;
            if (y < h/2) std::swap(c0, c1);
        } else if (scene == "blend") {
            // Half-opacity green over a different opaque destination every frame.
            c0 = {uint8_t((c0[0]+1)/2), uint8_t((c0[1]+256)/2), uint8_t((c0[2]+1)/2), 255};
        } else if (scene == "same" || scene == "split") {
            edge = 1 + (13*f + w/3) % (w-2);
            if (f & 1) {
                std::swap(c0[0], c0[2]);
                std::swap(c1[0], c1[2]);
            }
        }
        std::fill(out, out + edge, convert(c1));
        std::fill(out + edge, out + w, convert(c0));
    }
};

Pixel delta(Pixel a, Pixel b) {
    for (unsigned i = 0; i < 4; ++i) a[i] = uint8_t(std::abs(int(a[i])-int(b[i])));
    return a;
}

// read(2) never consumes any bytes from the following frame. On failure the
// upstream process sees a closed pipe even while we record the diagnostic.
size_t receive(void *dst, size_t bytes) {
    size_t got = 0;
    while (got < bytes) {
        const ssize_t n = read(STDIN_FILENO, static_cast<uint8_t *>(dst) + got, bytes - got);
        if (n > 0) got += size_t(n);
        else if (n < 0 && errno == EINTR) continue;
        else {
            if (!n) errno = 0;
            break;
        }
    }
    return got;
}

bool save(const std::string &name, const void *data, size_t n) {
    FILE *file = std::fopen(name.c_str(), "wb");
    if (!file) return false;
    const bool ok = !n || std::fwrite(data, 1, n, file) == n;
    return std::fclose(file) == 0 && ok;
}

// Save the first failing pixel's neighbourhood only. The three RGBA crops
// together occupy at most 192 KiB regardless of resolution or frame count.
bool capture(const Reference &r, const char *why, unsigned f, unsigned x, unsigned y,
             const Pixel *frame, size_t bytes, const Pixel *control) {
    close(STDIN_FILENO);
    char name[] = "x2-failure-XXXXXX";
    if (!mkdtemp(name)) return false;
    std::fprintf(stderr, "failure_dir=%s\n", name);
    const std::string dir = std::string(name) + "/";
    unsigned left = 0, top = 0, width = 0, height = 0;
    if (std::string_view(why) == "pixel" || control) {
        width = std::min(128u, r.w);
        height = std::min(128u, r.h);
        left = std::min(r.w-width, x > 64 ? x-64 : 0);
        top = std::min(r.h-height, y > 64 ? y-64 : 0);
        std::vector<Pixel> row(r.w), cpu(width*height), gpu(width*height), diff(width*height);
        for (unsigned j = 0; j < height; ++j) {
            r.row(f, top+j, row.data());
            for (unsigned i = 0; i < width; ++i) {
                const unsigned k = j*width+i;
                cpu[k] = r.convert(control ? control[(top+j)*r.w+left+i] : row[left+i]);
                gpu[k] = r.convert(frame[(top+j)*r.w+left+i]);
                diff[k] = delta(cpu[k], gpu[k]);
            }
        }
        const size_t n = width*height*sizeof(Pixel);
        if (!save(dir+"expected.rgba", cpu.data(), n) ||
            !save(dir+"actual.rgba", gpu.data(), n) ||
            !save(dir+"delta.rgba", diff.data(), n)) return false;
    } else {
        const size_t n = std::min(size_t(256), bytes);
        if (!save(dir+"stream-tail.raw", reinterpret_cast<const uint8_t *>(frame)+bytes-n, n))
            return false;
    }
    char report[768];
    const int n = std::snprintf(report, sizeof(report),
        "{\"reason\":\"%s\",\"scene\":\"%s\",\"format\":\"%s\",\"width\":%u,\"height\":%u,"
        "\"frames\":%u,\"frame\":%u,\"bytes_read_in_frame\":%zu,\"x\":%u,\"y\":%u,"
        "\"crop_x\":%u,\"crop_y\":%u,\"crop_width\":%u,\"crop_height\":%u}\n",
        why, r.scene.data(), r.format.data(), r.w, r.h, r.frames, f, bytes, x, y,
        left, top, width, height);
    return n > 0 && size_t(n) < sizeof(report) && save(dir+"report.json", report, size_t(n));
}
} // namespace

int main(int argc, char **argv) {
    Reference ref{};
    if (!ref.configure(argc, argv)) {
        std::fprintf(stderr, "usage: x2-compare WIDTH HEIGHT FRAMES "
                     "triangle|texture|blend|hole|same|split bgra|rgba\n");
        return 2;
    }
    const bool ack = std::getenv("NM_X2_FRAME_ACK") != nullptr;
    if (ack) alarm(100);
    const unsigned tolerance = ref.scene == "blend" ? 1 : 0;
    std::vector<Pixel> frame(ref.w*ref.h), row(ref.w);
    const size_t bytes = frame.size()*sizeof(Pixel);
    Count different = 0, by_one = 0, outside = 0;
    // Exact CPU matches imply equal streams. Only blend has a tolerance, so
    // compare that case directly with the independent Turnip run as well.
    const char *mode = std::getenv("NM_X2_BLEND_REF");
    const bool record = mode && !std::strcmp(mode, "record");
    const bool verify = mode && !std::strcmp(mode, "verify");
    gzFile stream = nullptr;
    std::vector<Pixel> control;
    if (mode) {
        if (!tolerance || (!record && !verify)) return 2;
        const auto fd = open("control.raw.gz", O_NOFOLLOW | (record ? O_WRONLY|O_EXCL|O_CREAT : O_RDONLY), 0600);
        if (fd < 0 || !(stream = gzdopen(fd, record ? "wb1" : "rb"))) {
            std::perror("blend control");
            return 3;
        }
        if (verify) control.resize(frame.size());
    }
    Count control_diff = 0;
    unsigned control_max = 0;
    unsigned largest = 0, completed = 0;
    auto summary = [&](bool pass) {
        std::fprintf(stderr, "%s compare scene=%s format=%s width=%u height=%u frames=%u "
            "expected_frames=%u pixels=%llu different=%llu by_one=%llu largest=%u "
            "tolerance=%u outside=%llu\n", pass ? "PASS" : "FAIL",
            ref.scene.data(), ref.format.data(), ref.w, ref.h, completed, ref.frames,
            Count(completed)*ref.w*ref.h, different, by_one, largest, tolerance, outside);
    };
    auto fail = [&](const char *reason, unsigned f, unsigned x, unsigned y, size_t got) {
        summary(false);
        const Pixel *source = std::string_view(reason)=="turnip" ? control.data() : nullptr;
        if (capture(ref, reason, f, x, y, frame.data(), got, source)) return 1;
        std::fprintf(stderr, "FAIL saving comparison evidence (%s)\n", std::strerror(errno));
        return 3;
    };
    for (unsigned f = 0; f < ref.frames; ++f) {
        const size_t got = receive(frame.data(), bytes);
        if (got != bytes) {
            const int error = errno;
            std::fprintf(stderr, "%s frame=%u got=%zu expected=%zu error=%d\n",
                         error ? "read_error" : "short_read", f, got, bytes, error);
            return fail(error ? "read_error" : "short_read", f,
                        unsigned(got/4)%ref.w, unsigned(got/4)/ref.w, got);
        }
        unsigned first_x = 0, first_y = 0;
        for (unsigned y = 0; y < ref.h; ++y) {
            ref.row(f, y, row.data());
            const Pixel *actual = frame.data() + y*ref.w;
            if (!std::memcmp(actual, row.data(), ref.w*sizeof(Pixel))) continue;
            for (unsigned x = 0; x < ref.w; ++x) {
                const Pixel diff = delta(row[x], actual[x]);
                const unsigned worst = *std::max_element(diff.begin(), diff.end());
                if (!worst) continue;
                largest = std::max(largest, worst);
                by_one += worst == 1;
                const bool first_bad = worst > tolerance && outside++ == 0;
                if (first_bad) { first_x = x; first_y = y; }
                if (++different == 1 || first_bad) {
                    const Pixel a = ref.convert(row[x]), b = ref.convert(actual[x]);
                    std::fprintf(stderr, "%s frame=%u x=%u y=%u expected_rgba=%02x%02x%02x%02x "
                        "actual_rgba=%02x%02x%02x%02x error=%u\n",
                        first_bad ? "first_mismatch" : "first_difference", f, x, y,
                        a[0],a[1],a[2],a[3], b[0],b[1],b[2],b[3], worst);
                }
            }
        }
        ++completed;
        if (outside) return fail("pixel", f, first_x, first_y, bytes);
        if (record && gzwrite(stream, frame.data(), unsigned(bytes))!=int(bytes))
            return fail("control_write", f, 0, 0, bytes);
        if (verify) {
            if (gzread(stream, control.data(), unsigned(bytes))!=int(bytes))
                return fail("control_read", f, 0, 0, bytes);
            if (std::memcmp(control.data(), frame.data(), bytes)) {
                for (unsigned k = 0; k < frame.size(); ++k) {
                    const Pixel d = delta(control[k],frame[k]);
                    const unsigned worst = *std::max_element(d.begin(),d.end());
                    control_diff += worst!=0;
                    control_max = std::max(control_max, worst);
                    if (worst > tolerance) {
                        std::fprintf(stderr, "turnip_mismatch frame=%u x=%u y=%u error=%u\n",f,k%ref.w,k/ref.w,worst);
                        return fail("turnip", f, k%ref.w, k/ref.w, bytes);
                    }
                }
            }
        }
        // The renderer may recycle a frame slot only after a successful comparison.
        if (ack) {
            alarm(40);
            if (write(STDOUT_FILENO, "a", 1) != 1) return fail("ack", f, 0, 0, bytes);
        }
    }
    if (receive(frame.data(), 1)) {
        std::fprintf(stderr, "trailing_data first_extra_byte=%02x\n", frame[0][0]);
        return fail("trailing_data", ref.frames, 0, 0, 1);
    }
    if (errno) {
        std::fprintf(stderr, "read_error checking EOF error=%d\n", errno);
        return fail("read_error", ref.frames, 0, 0, 0);
    }
    if (verify && (gzread(stream,frame.data(),1)!=0 || !gzeof(stream)))
        return fail("control_length",ref.frames,0,0,0);
    if (stream && gzclose(stream)!=Z_OK) return fail("control_close",ref.frames,0,0,0);
    if (verify) std::fprintf(stderr,"turnip_different=%llu turnip_largest=%u\n",control_diff,control_max);
    summary(true);
    return 0;
}
