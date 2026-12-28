// SPDX-License-Identifier: MIT
// No assert(): Mesa links with NDEBUG, but these checks must always execute.
#include "air_to_nir/air_cache_cabi.h"
#include "native_metal/resource_contract.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); std::exit(1); \
} } while (0)

static_assert(NM_AIR_CHIP_ADRENO_X2_85 == NM_ADRENO_X2_85_CHIP_ID);
constexpr uint32_t x285 = NM_ADRENO_X2_85_CHIP_ID;
constexpr uint32_t a840 = 0x44050a31u; // iceland hardware, not the synthetic 0x44050a01

static std::vector<uint8_t> read_file(const std::string &path) {
    std::ifstream in(path, std::ios::binary);
    CHECK(in);
    return {std::istreambuf_iterator<char>(in), {}};
}

static void save(const std::string &path, const void *data, size_t size) {
    CHECK(data && size);
    std::ofstream out(path, std::ios::binary);
    out.write(static_cast<const char *>(data), size);
    out.close();
    CHECK(out);
}

static void check_shader(const NmAirCompiledShader &s, uint32_t chip, uint32_t stage) {
    const auto &r = s.reflection;
    CHECK(s.ir3_bytes && s.ir3_byte_count >= 8 && s.ir3_byte_count % 8 == 0);
    CHECK(s.ir3_byte_count == r.binary_bytes && r.sizedwords && r.instrlen_blocks);
    CHECK(r.chip_id == chip && r.stage == stage);
    CHECK(r.func_constant_count == 1 && r.func_constants[0].index == 7);
    CHECK(r.func_constants[0].specialized == 1);
    if (chip == x285) {
        CHECK(!r.num_sampler_prefetch && !(r.flags & NM_AIR_REFL_DOUBLE_THREADSIZE));
    }
    bool buffer = false, texture = false, sampler = false;
    for (uint32_t i = 0; i < r.binding_count; ++i) {
        const auto &b = r.bindings[i];
        std::printf("  binding %s kind=%u index=%u set=%u slot=%u\n",
                    b.name, b.kind, b.metal_index, b.desc_set, b.desc_slot);
        CHECK(b.metal_index == 0 && b.desc_set == stage);
        buffer |= b.kind == NM_AIR_BIND_BUFFER_CONSTANT && b.desc_slot == 0;
        texture |= b.kind == NM_AIR_BIND_TEXTURE && b.desc_slot == 32;
        sampler |= b.kind == NM_AIR_BIND_SAMPLER && b.desc_slot == 160;
    }
    if (stage == NM_AIR_STAGE_VERTEX) {
        CHECK(buffer && r.vs_pos_regid != NM_AIR_INVALID_REGID);
    } else {
        CHECK(texture && sampler && r.fs_mrt_written_mask == 1);
    }
}

int main(int argc, char **argv) {
    CHECK(argc == 3);
    setvbuf(stdout, nullptr, _IONBF, 0);
    auto bytes = read_file(argv[1]);
    const char *cache = argv[2];
    NmAirFunctionDesc *entries = nullptr;
    uint32_t count = 0;
    CHECK(nm_air_metallib_list_functions(bytes.data(), bytes.size(), 1, &entries, &count) == NM_AIR_OK);
    CHECK(count == 2);
    for (uint32_t i = 0; i < count; ++i) {
        std::printf("AIR %u.%u %s stage=%u bytes=%llu\n", entries[i].air_major,
                    entries[i].air_minor, entries[i].name, entries[i].stage,
                    static_cast<unsigned long long>(entries[i].bitcode_size));
        CHECK(entries[i].bitcode_size > 0);
    }
    nm_air_metallib_free_functions(entries);

    for (uint32_t bad : {0u, 0x44070030u, 0x44070041u, 0xdeadbeefu}) {
        NmAirCompiler *none = nullptr;
        CHECK(nm_air_compiler_create(bad, &none) == NM_AIR_ERR_UNSUPPORTED_CHIP && !none);
        std::printf("rejected unsupported target 0x%08x\n", bad);
    }

    std::set<std::string> keys;
    for (uint32_t chip : {x285, a840, NM_AIR_CHIP_ADRENO_740, NM_AIR_CHIP_ADRENO_750}) {
        NmAirCompiler *compiler = nullptr;
        CHECK(nm_air_compiler_create(chip, &compiler) == NM_AIR_OK && compiler);
        CHECK(nm_air_compiler_has_mesa_backend(compiler));
        NmAirTargetInfo info{};
        CHECK(nm_air_compiler_target(compiler, &info) == NM_AIR_OK);
        std::printf("chip=0x%08x Mesa=0x%012llx %s gen=%u ccu=%u slices=%u reg_size_vec4=%u "
                    "prefetch=%u gfx_preamble=%u\n", info.chip_id,
                    static_cast<unsigned long long>(info.mesa_chip_id), info.mesa_name, info.gen,
                    info.num_ccu, info.num_slices, info.reg_size_vec4, info.has_fs_tex_prefetch,
                    info.load_gfx_consts_via_preamble);
        CHECK(chip == info.chip_id && chip == static_cast<uint32_t>(info.mesa_chip_id));
        CHECK(info.gen == (NM_IS_GEN8_CHIP_ID(chip) ? 8u : 7u));
        if (chip == x285) {
            CHECK(info.mesa_chip_id == 0xffff44070031ull);
            CHECK(std::strcmp(info.mesa_name, "Adreno (TM) X2-85") == 0);
            CHECK(info.num_ccu == 6 && info.num_slices == 3 && info.reg_size_vec4 == 128);
            CHECK(!info.has_fs_tex_prefetch && info.load_gfx_consts_via_preamble);
        }

        std::vector<uint8_t> first[2];
        for (unsigned flip = 0; flip < 2; ++flip) {
            NmAirCompiledShader cold[2]{}, warm[2]{};
            for (unsigned stage = 0; stage < 2; ++stage) {
                NmAirCompileRequest req{};
                req.metallib_bytes = bytes.data();
                req.metallib_size = bytes.size();
                req.function_name = stage == NM_AIR_STAGE_VERTEX ? "x285_vs" : "x285_fs";
                req.flags = NM_AIR_FLAG_VERIFY_MTLB_SHA | NM_AIR_FLAG_BINDLESS | NM_AIR_FLAG_ALLOW_FP16;
                if (stage == NM_AIR_STAGE_FRAGMENT) req.flags |= NM_AIR_FLAG_FS_DESC_SET_1;
                if (chip == x285 && !flip) {
                    NmAirCompiledShader missing{};
                    CHECK(nm_air_compile(compiler, &req, &missing) == NM_AIR_ERR_MISSING_REQUIRED_FC);
                    CHECK(!missing.ir3_bytes && missing.error_detail_utf8);
                    nm_air_shader_free(&missing);
                }
                NmAirFuncConstValue fc{};
                fc.index = 7;
                fc.type = NM_AIR_FC_BOOL;
                fc.size = 1;
                fc.data[0] = flip;
                req.func_constant_count = 1;
                req.func_constants = &fc;
                NmAirCacheKey key{};
                CHECK(nm_air_cache_compute_key(chip, &req, &key) == NM_AIR_OK);
                CHECK(keys.insert(key.hex).second);
                auto &s = cold[stage];
                int hit = -1;
                auto status = nm_air_compile_cached(compiler, cache, &req, &s, &hit);
                if (status != NM_AIR_OK) {
                    std::fprintf(stderr, "%s failed (%d): %s\n", req.function_name, status,
                                 s.error_detail_utf8 ? s.error_detail_utf8 : "");
                }
                CHECK(status == NM_AIR_OK && hit == 0);
                check_shader(s, chip, stage);
                auto &w = warm[stage];
                CHECK(nm_air_compile_cached(compiler, cache, &req, &w, &hit) == NM_AIR_OK && hit == 1);
                CHECK(w.ir3_byte_count == s.ir3_byte_count &&
                      std::memcmp(s.ir3_bytes, w.ir3_bytes, s.ir3_byte_count) == 0);
                // Compare every serialized scalar and array in the two reflection records.
                const auto entry = std::string(cache) + "/" + std::string(key.hex, 2) + "/" +
                                   std::string(key.hex + 2, 2) + "/" + key.hex + ".nmir3";
                auto before = read_file(entry);
                CHECK(nm_air_cache_store(cache, &key, &w) == NM_AIR_CACHE_STORED);
                CHECK(before == read_file(entry));
                NmAirCompiledShader wrong{};
                CHECK(nm_air_cache_load(cache, chip == x285 ? a840 : x285, &key, &wrong)
                      == NM_AIR_CACHE_ERR_MISMATCH);
                const std::vector<uint8_t> binary(s.ir3_bytes, s.ir3_bytes + s.ir3_byte_count);
                if (!flip) first[stage] = binary;
                else CHECK(binary != first[stage]);
                std::printf("  %s fc7=%u IR3=%zuB cold=miss warm=hit key=%s sha256=",
                            req.function_name, flip, binary.size(), key.hex);
                for (auto b : s.reflection.binary_sha256) std::printf("%02x", b);
                std::printf("\n");
                if (chip == x285) {
                    // Recompile with instrumentation outside the cache. Keep
                    // the generated NIR, IR3 and disassembly for inspection.
                    NmAirCompiledShader debug{};
                    req.flags |= NM_AIR_FLAG_CAPTURE_NIR | NM_AIR_FLAG_CAPTURE_DISASM;
                    CHECK(nm_air_compile(compiler, &req, &debug) == NM_AIR_OK);
                    CHECK(debug.ir3_byte_count == binary.size() &&
                          std::memcmp(debug.ir3_bytes, binary.data(), binary.size()) == 0);
                    const std::string stem = std::string(req.function_name) + "-" + std::to_string(flip);
                    save(stem + ".ir3", binary.data(), binary.size());
                    save(stem + ".nir", debug.nir_utf8, debug.nir_bytes);
                    save(stem + ".disasm", debug.disasm_utf8, debug.disasm_bytes);
                    nm_air_shader_free(&debug);
                }
            }
            NmAirVsFsLinkage link{}, warm_link{};
            CHECK(nm_air_link_vs_fs(&cold[0].reflection, &cold[1].reflection, &link) == NM_AIR_OK);
            CHECK(nm_air_link_vs_fs(&warm[0].reflection, &warm[1].reflection, &warm_link) == NM_AIR_OK);
            CHECK(link.stride_in_vpc && link.num_nonpos_var && link.pos_loc != 0xff);
            CHECK(std::memcmp(&link, &warm_link, sizeof(link)) == 0);
            if (chip == x285) {
                auto mismatched = warm[1].reflection;
                mismatched.chip_id = a840;
                CHECK(nm_air_link_vs_fs(&warm[0].reflection, &mismatched, &warm_link)
                      == NM_AIR_ERR_UNSUPPORTED_CHIP);
            }
            std::printf("  VS/FS link stride=%u pos=%u vars=%u\n",
                        link.stride_in_vpc, link.pos_loc, link.num_nonpos_var);
            for (auto &s : cold) nm_air_shader_free(&s);
            for (auto &s : warm) nm_air_shader_free(&s);
        }
        nm_air_compiler_destroy(compiler);
    }
    std::printf("PASS %zu real AIR-to-IR3 compiles, warm hits and cross-chip rejects\n", keys.size());
}
