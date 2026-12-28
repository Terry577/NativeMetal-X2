// SPDX-License-Identifier: MIT
// Offline replay only. No GPU service connection or submission.
#include "pm4_a740/x2_validate.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

static bool read_bytes(const std::string &path, std::vector<uint8_t> &dst, size_t max_len) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    const auto n = f.tellg();
    if (n <= 0 || static_cast<size_t>(n) > max_len) return false;
    dst.resize(n);
    return bool(f.seekg(0).read(reinterpret_cast<char *>(dst.data()), n));
}

static bool replay(const std::string &path) {
    if (!path.ends_with(".info")) return false;
    const auto prefix = path.substr(0, path.size() - 5);
    NmPm4EmitConfig cfg{};
    std::string magic;
    std::ifstream f(path);
    uint32_t version, skip, count;
    if (!(f >> magic >> version >> std::hex >> cfg.chip_id >> std::dec >> cfg.max_dwords_per_ib
            >> cfg.max_bo_refs_per_ib >> cfg.max_relocs_per_ib >> cfg.max_segments >> skip >> count)
        || magic != "NMX2" || version != 1 || cfg.chip_id != NM_ADRENO_X2_85_CHIP_ID
        || skip > 1 || !count || count > cfg.max_segments || count > NM_MAX_IB_SEGMENTS_PER_SUBMIT)
        return false;
    cfg.flags = skip ? NM_PM4_EMIT_FLAG_NO_RELOC_TABLES : 0;
    std::vector<uint8_t> bytes;
    if (!read_bytes(prefix + ".batch", bytes, NM_COMMAND_BATCH_MAX_BYTES)) return false;
    NmCommandBatchHeader hdr{};
    if (bytes.size() < sizeof(hdr)) return false;
    std::memcpy(&hdr, bytes.data(), sizeof(hdr));
    NmPm4SegmentedResult out{};
    const auto status = nm_pm4_a740_emit_batch(bytes.data(), bytes.size(), hdr.address_space_generation,
                                                &cfg, &out);
    if (status != NM_EMIT_OK) {
        std::fprintf(stderr, "Re-emission failed with status %d\n", status);
        return false;
    }
    std::vector<NmResourceDescriptor> resources(hdr.resource_count);
    if (!resources.empty()) std::memcpy(resources.data(), bytes.data()+hdr.resources_offset, hdr.resources_bytes);
    bool ok = out.segment_count == count;
    for (uint32_t i = 0; ok && i < count; ++i) {
        const auto &seg = out.segments[i];
        const size_t size = sizeof(uint32_t) * seg.word_count;
        ok = read_bytes(prefix + "." + std::to_string(i) + ".pm4", bytes, size) && bytes.size() == size;
        if (!ok) break;
        std::vector<uint32_t> captured(seg.word_count);
        std::memcpy(captured.data(), bytes.data(), size);
        ok = nm::pm4::x2::check_ib(captured, resources) == NM_EMIT_OK &&
             !std::memcmp(captured.data(), out.words + seg.word_offset, size);
    }
    if (ok) std::printf("PASS: %s, %u segments, %u dwords, packet checks and identical re-emission\n",
                        path.c_str(), count, out.word_count);
    nm_pm4_a740_result_free(&out);
    return ok;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: x2-85-replay <capture.info> ...\n");
        return 2;
    }
    unsetenv("NM_X2_PM4_CAPTURE_DIR");
    for (int i = 1; i < argc; ++i) {
        if (!replay(argv[i])) {
            std::fprintf(stderr, "FAIL: %s\n", argv[i]);
            return 1;
        }
    }
    return 0;
}
