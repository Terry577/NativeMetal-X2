// SPDX-License-Identifier: MIT
#pragma once

#include "pm4_a740/fail_site.hpp"
#include "pm4_a740/ib_writer.hpp"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <string>
#include <unistd.h>

namespace nm::pm4::x2 {

// Diagnostic opt-in, called only for validated X2-85 output. Keep command
// metadata separate from the actual raw IBs so external packet tools can
// inspect individual segments. No BO contents or host pointers are read.
inline NmEmitStatus capture(const uint8_t *bytes, size_t len, NmCommandBatchHeader hdr,
                            const IbLimits &limits, const SegmentedBatch &batch) {
    const char *dir = std::getenv("NM_X2_PM4_CAPTURE_DIR");
    if (!dir || !*dir || batch.segments.empty()) return NM_EMIT_OK;
    static std::atomic<uint32_t> next{0};
    const auto id = next.fetch_add(1, std::memory_order_relaxed);
    if (id >= 16) {
        if (id == 16) std::fprintf(stderr, "[X2-85] PM4 capture limit reached (16 batches)\n");
        return NM_EMIT_OK;
    }
    const auto base = std::string(dir) + "/x2-85-" + std::to_string(getpid()) + "-" + std::to_string(id);
    auto save = [&](const std::string &suffix, const void *data, size_t size) {
        const auto path = base + suffix;
        const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0) {
            std::perror(path.c_str());
            return false;
        }
        auto write_all = [&](const void *src, size_t n) {
            auto *p = static_cast<const uint8_t *>(src);
            while (n) {
                const auto k = write(fd, p, n);
                if (k < 0 && errno == EINTR) continue;
                if (k <= 0) return false;
                p += k;
                n -= static_cast<size_t>(k);
            }
            return true;
        };
        bool ok = suffix != ".batch" || write_all(&hdr, sizeof(hdr));
        if (ok) ok = write_all(data, size);
        if (close(fd) || !ok) {
            std::perror(path.c_str());
            return false;
        }
        return true;
    };
    // The in-process serializer omits CRC32. Supply it on the exported
    // header only, leaving the caller's immutable blob unchanged.
    const auto crc = nm_command_batch_compute_checksum(bytes, len);
    if (hdr.checksum && hdr.checksum != crc) return NM_EMIT_FAIL(NM_EMIT_ERR_CHECKSUM_MISMATCH);
    hdr.checksum = crc;
    if (!save(".batch", bytes + sizeof(hdr), len - sizeof(hdr)))
        return NM_EMIT_FAIL(NM_EMIT_ERR_OUT_OF_CAPACITY);
    for (size_t i = 0; i < batch.segments.size(); ++i) {
        const auto &seg = batch.segments[i];
        if (!save("." + std::to_string(i) + ".pm4", batch.words.data() + seg.word_offset,
                  seg.word_count * sizeof(uint32_t))) return NM_EMIT_FAIL(NM_EMIT_ERR_OUT_OF_CAPACITY);
    }
    // Last file is the commit marker. There is no successful capture without it.
    char meta[192];
    const int n = std::snprintf(meta, sizeof(meta), "NMX2 1 %08x %u %u %u %u %u %zu\n",
                                limits.chip_id, limits.max_dwords_per_ib, limits.max_bo_refs_per_ib,
                                limits.max_relocs_per_ib, limits.max_segments, limits.skip_reloc_tables,
                                batch.segments.size());
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(meta) || !save(".info", meta, n))
        return NM_EMIT_FAIL(NM_EMIT_ERR_OUT_OF_CAPACITY);
    std::fprintf(stderr, "[X2-85] validated PM4 capture %s.info (%zu segments)\n",
                 base.c_str(), batch.segments.size());
    return NM_EMIT_OK;
}

} // namespace nm::pm4::x2
