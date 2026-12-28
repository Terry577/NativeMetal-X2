// SPDX-License-Identifier: MIT
// Included by pm4_a740_test.cpp to reuse the same command serialization fixtures.
#pragma once
#include "pm4_a740/x2_validate.hpp"

static void test_x2_85_blit_and_continuation() {
    constexpr uint64_t base = 0x123400000000ull;
    constexpr uint32_t width = 64, stride = width*4, bytes = stride*width;
    std::vector<NmResourceDescriptor> resources = {
        make_res(11, NM_RES_BUFFER, base, bytes, 1),
        make_res(12, NM_RES_BUFFER, base+bytes, bytes, 1),
        make_res(13, NM_RES_TEXTURE_2D, base+2*bytes, bytes, 1, NM_FMT_BGRA8_UNORM, width, width, stride),
        make_res(14, NM_RES_TEXTURE_2D, base+3*bytes, bytes, 1, NM_FMT_BGRA8_UNORM, width, width, stride),
    };
    std::vector<NmCommandRecord> cmds;
    auto cmd = [&](uint16_t op) -> NmCommandRecord & {
        auto &c = cmds.emplace_back();
        c.opcode = op;
        c.flags = NM_CMD_FLAG_SAFE_SPLIT_POINT;
        c.resource_count = op == NM_CMD_NOP ? 0 : static_cast<uint32_t>(resources.size());
        return c;
    };
    auto &fill = cmd(NM_CMD_BLIT_FILL_BUFFER);
    fill.inline_args[0] = base+12;
    fill.inline_args[1] = 4296;
    fill.inline_args[2] = 0x01020304;
    auto &copy = cmd(NM_CMD_BLIT_COPY_BUFFER);
    copy.inline_args[0] = base;
    copy.inline_args[1] = base+bytes;
    copy.inline_args[2] = bytes;
    const auto small = copy;
    cmd(NM_CMD_BLIT_COPY_BUFFER) = small;
    cmds.back().inline_args[2] = 8;
    auto &clr = cmd(NM_CMD_BLIT_CLEAR_TEXTURE);
    clr.inline_args[0] = base+2*bytes;
    clr.inline_args[1] = width | (uint64_t{width} << 32);
    clr.inline_args[2] = stride | (uint64_t{NM_FMT_BGRA8_UNORM} << 32);
    auto &tex = cmd(NM_CMD_BLIT_COPY_TEXTURE);
    tex.inline_args[0] = base+2*bytes;
    tex.inline_args[1] = base+3*bytes;
    tex.inline_args[2] = width | (uint64_t{width} << 32);
    tex.inline_args[3] = stride | (uint64_t{stride} << 32);
    tex.inline_args[4] = NM_FMT_BGRA8_UNORM | (uint64_t{NM_FMT_BGRA8_UNORM} << 16);

    NmBufferTextureCopyPayload region{};
    region.buf_va = base;
    region.tex_va = base+2*bytes;
    region.tex_size_bytes = bytes;
    region.buf_bytes_per_row = region.tex_bytes_per_row = stride;
    region.tex_width = region.tex_height = region.copy_width = region.copy_height = width;
    region.pixel_format = NM_FMT_BGRA8_UNORM;
    std::vector<uint8_t> payload(sizeof(region));
    std::memcpy(payload.data(), &region, sizeof(region));
    cmd(NM_CMD_BLIT_COPY_BUFFER_TO_TEXTURE).payload_bytes = sizeof(region);
    cmd(NM_CMD_BLIT_COPY_TEXTURE_TO_BUFFER).payload_bytes = sizeof(region);
    for (int i = 0; i < 1000; ++i) cmd(NM_CMD_NOP);
    cmd(NM_CMD_WRITE_TIMESTAMP).inline_args[0] = base;
    auto &signal = cmd(NM_CMD_SIGNAL_FENCE);
    signal.inline_args[0] = base+8;
    signal.inline_args[1] = 7;
    auto &wait = cmd(NM_CMD_WAIT_FENCE);
    wait.inline_args[0] = base+8;
    wait.inline_args[1] = 7;
    wait.inline_args[2] = 1;

    NmPm4EmitConfig cfg{1024, 256, 1024, 128, NM_ADRENO_X2_85_CHIP_ID, 0};
    NmPm4SegmentedResult out{};
    auto emit = [&](NmEmitStatus expected) {
        const auto bytes = build_batch(1, cmds, resources, {}, {}, payload);
        const auto status = nm_pm4_a740_emit_batch(bytes.data(), bytes.size(), 1, &cfg, &out);
        if (status != expected) {
            char site[160]{};
            uint32_t ci{}, op{};
            nm_pm4_a740_take_last_failure(site, sizeof(site), &ci, &op);
            std::fprintf(stderr, "X2 blit status %d, expected %d at %s command %u op %u\n",
                         status, expected, site, ci, op);
        }
        assert(status == expected);
        if (status != NM_EMIT_OK) assert(out.words == nullptr && !out.segment_count);
    };
    emit(NM_EMIT_OK);
    assert(out.segment_count >= 3 && !out.ib2_patch_count);
    bool saw_blit = false, saw_copy = false, saw_timer = false, saw_wait = false;
    for (uint32_t i = 0; i < out.segment_count; ++i) {
        const auto &seg = out.segments[i];
        assert(seg.flags & NM_IB_SEG_HAS_POST_BARRIER);
        if (i) assert(seg.flags & NM_IB_SEG_HAS_PRE_BARRIER);
        assert(seg.word_count <= cfg.max_dwords_per_ib);
        const std::span<const uint32_t> words(out.words+seg.word_offset, seg.word_count);
        assert(nm::pm4::x2::check_ib(words, resources) == NM_EMIT_OK);
        for (size_t j = 0; j < words.size();) {
            const auto h = words[j++];
            if (pkt_is_type4(h)) { j += type4_pkt_size(h); continue; }
            const auto op = cp_type7_opcode(h);
            saw_blit |= op == CP_BLIT;
            saw_copy |= op == CP_MEMCPY || op == CP_MEM_TO_MEM;
            saw_timer |= op == CP_REG_TO_MEM;
            saw_wait |= op == CP_WAIT_REG_MEM;
            j += type7_pkt_size(h);
        }
    }
    assert(saw_blit && saw_copy && saw_timer && saw_wait);
    std::printf("PASS: X2-85 blit/timestamp/fence, %u IB segments checked independently\n", out.segment_count);
    nm_pm4_a740_result_free(&out);
    cfg.max_segments = 1;
    emit(NM_EMIT_ERR_SEGMENT_LIMIT_EXCEEDED);
    cfg.max_segments = NM_MAX_IB_SEGMENTS_PER_SUBMIT;
    cmds[0].inline_args[1] = bytes; // Extends past the first BO into the adjacent allocation.
    emit(NM_EMIT_ERR_BOUNDS_OVERFLOW);
    cmds[0].opcode = NM_CMD_DISPATCH_COMPUTE;
    emit(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
    cmds[0].opcode = NM_CMD_PRESENT_SCANOUT;
    emit(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
    resources[0].gpu_addr.va = (1ull<<48) - bytes + 1;
    emit(NM_EMIT_ERR_BOUNDS_OVERFLOW);
}

static void test_adreno_x2_85() {
    using namespace nm::pm4;
    test_x2_85_blit_and_continuation();
    constexpr uint32_t chip = NM_ADRENO_X2_85_CHIP_ID;
    constexpr uint32_t a840 = 0x44050a31;
    constexpr uint32_t unsupported = 0x44070041; // X2-90: 8 CCUs, different layout.
    constexpr auto sys = gen8_cache(chip, false);
    constexpr auto gmem = gen8_cache(chip, true);
    static_assert(sys.bv == 0xf90000 && sys.attr == 0xed0000 && sys.pos == 0xe70000);
    static_assert(gmem.bv == 0xf90000 && gmem.attr == 0xf48000 && gmem.pos == 0xf24000);
    static_assert(gmem.color == 0xf0c000 && gmem.depth == 0xd8c000);
    static_assert(gen8_cache(unsupported, true).depth == 0);
    static_assert(gen8_cache(a840, false).color > NM_ADRENO_X2_85_GMEM_BYTES);

    constexpr uint64_t base = 0x120000000ull;
    NmA740TextureDescParams tex{};
    tex.gpu_va = base;
    tex.width = tex.height = 64;
    tex.mip_levels = tex.sample_count = tex.depth_or_layers = 1;
    tex.tex_type = NM_A740_TEX_2D;
    tex.pixel_format = NM_FMT_BGRA8_UNORM;
    tex.stride_bytes = 256;
    uint32_t d[16]{}, ref[16]{}, legacy[16]{};
    assert(nm_a840_pack_texture_descriptor(&tex, ref) == NM_EMIT_OK);
    assert(nm_pm4_pack_texture_descriptor(chip, &tex, d) == NM_EMIT_OK);
    assert(!std::memcmp(d, ref, sizeof(d)));
    assert(nm_pm4_pack_texture_descriptor(NM_ADRENO750_CHIP_ID, &tex, legacy) == NM_EMIT_OK);
    assert(std::memcmp(d, legacy, sizeof(d)));
    assert(nm_pm4_pack_texture_descriptor(unsupported, &tex, d) == NM_EMIT_ERR_UNSUPPORTED_FEATURE);
    tex.layout = NM_LAYOUT_UBWC_4;
    assert(nm_pm4_pack_texture_descriptor(chip, &tex, d) == NM_EMIT_ERR_UNSUPPORTED_FEATURE);
    tex.layout = NM_LAYOUT_LINEAR;
    const auto tex_va = tex.gpu_va;
    tex.gpu_va = (1ull << 48) - 4096;
    assert(nm_pm4_pack_texture_descriptor(chip, &tex, d) == NM_EMIT_ERR_BOUNDS_OVERFLOW);
    tex.gpu_va = tex_va;
    tex.stride_bytes = 192;
    assert(nm_pm4_pack_texture_descriptor(chip, &tex, d) == NM_EMIT_ERR_BOUNDS_OVERFLOW);
    tex.stride_bytes = 256;
    assert(nm_pm4_pack_buffer_descriptor(chip, (1ull<<48)-128, 256, d) == NM_EMIT_ERR_BOUNDS_OVERFLOW);
    assert(nm_pm4_pack_buffer_descriptor(chip, base, 1ull<<30, d) == NM_EMIT_ERR_BOUNDS_OVERFLOW);
    tex.sample_count = 4;
    assert(nm_pm4_pack_texture_descriptor_ex(chip, &tex, nullptr, 0.0f, d) == NM_EMIT_ERR_UNSUPPORTED_FEATURE);
    assert(nm_pm4_pack_buffer_descriptor(chip, base, 4096, d) == NM_EMIT_OK);
    assert(nm_a840_pack_buffer_descriptor(base, 4096, ref) == NM_EMIT_OK);
    assert(!std::memcmp(d, ref, sizeof(d)));
    assert(nm_pm4_pack_null_texture_descriptor(chip, d) == NM_EMIT_OK);
    assert(nm_pm4_pack_null_texture_descriptor(a840, ref) == NM_EMIT_OK);
    assert(!std::memcmp(d, ref, sizeof(d)));
    NmA740SamplerDescParams sampler{};
    sampler.max_anisotropy = 1;
    assert(nm_pm4_pack_sampler_descriptor(chip, &sampler, d) == NM_EMIT_OK);
    assert(nm_a840_pack_sampler_descriptor(&sampler, ref) == NM_EMIT_OK);
    assert(!std::memcmp(d, ref, sizeof(d)));

    for (const auto width : {64u, 2880u}) {
        const uint32_t height = width == 64 ? 64 : 1920;
        const uint32_t stride = width * 4, size = stride * height;
        std::vector<NmResourceDescriptor> res = {
            make_res(1, NM_RES_TEXTURE_2D, base, size, 1, NM_FMT_BGRA8_UNORM, width, height, stride),
            make_res(2, NM_RES_TEXTURE_2D, base + 0x2000000, size, 1, NM_FMT_RGBA8_UNORM, width, height, stride),
            make_res(3, NM_RES_SHADER_BINARY, base + 0x4000000, 4096, 1),
            make_res(4, NM_RES_SHADER_BINARY, base + 0x4001000, 4096, 1),
            make_res(5, NM_RES_DESCRIPTOR_POOL, base + 0x4002000, 4096, 1),
            make_res(6, NM_RES_BUFFER, 0x123412000000ull, 4096, 1),
        };
        std::vector<NmCommandRecord> cmds;
        std::vector<NmRelocEntry> rels;
        std::vector<uint8_t> payload;
        auto append = [&](const auto &v, NmCommandRecord &c) {
            c.payload_offset = static_cast<uint32_t>(payload.size());
            c.payload_bytes = sizeof(v);
            payload.resize(payload.size() + sizeof(v));
            std::memcpy(payload.data()+c.payload_offset, &v, sizeof(v));
        };
        auto cmd = [&](uint16_t op, uint32_t pass) -> NmCommandRecord& {
            auto &c = cmds.emplace_back();
            c.opcode = op;
            c.pass_id = pass;
            c.flags = pass && op != NM_CMD_END_PASS ? NM_CMD_FLAG_IN_UNSPLITTABLE_PASS
                                                    : NM_CMD_FLAG_SAFE_SPLIT_POINT;
            return c;
        };
        auto reloc = [&](uint32_t idx, uint32_t flags) {
            auto &c = cmds.back();
            if (!c.resource_count++) c.resource_start = idx;
            rels.push_back({static_cast<uint32_t>(cmds.size()-1), idx, 0, res[idx].gpu_addr.va, flags, 0});
        };
        NmRenderPassBeginPayload rp{};
        for (uint32_t pass = 1; pass <= 2; ++pass) {
            if (pass == 2) {
                auto &bar = cmd(NM_CMD_BARRIER, 0);
                bar.flags |= NM_CMD_FLAG_REQUIRES_CACHE_FLUSH | NM_CMD_FLAG_REQUIRES_CACHE_INVALIDATE;
                bar.inline_args[0] = NM_STAGE_COLOR_OUTPUT;
                bar.inline_args[1] = NM_STAGE_FRAGMENT;
                reloc(0, 1);
            }
            const auto &target = res[pass-1];
            rp.render_mode = NM_RENDER_MODE_SYSMEM;
            rp.sample_count = rp.color_count = 1;
            rp.render_width = width;
            rp.render_height = height;
            auto &att = rp.colors[0];
            att.va = target.gpu_addr.va;
            att.width = width;
            att.height = height;
            att.size_bytes = att.array_pitch_bytes = size;
            att.stride_bytes = stride;
            att.pixel_format = target.pixel_format;
            att.load_action = NM_LOAD_ACTION_CLEAR;
            att.store_action = NM_STORE_ACTION_STORE;
            att.clear_value[3] = 0x3f800000u;
            auto &begin = cmd(NM_CMD_BEGIN_PASS, pass);
            begin.inline_args[0] = pass;
            begin.inline_args[1] = 1;
            append(rp, begin);
            reloc(pass-1, 2);

            NmRenderPipelinePayload pso{};
            pso.vs_va = res[2].gpu_addr.va;
            pso.fs_va = res[3].gpu_addr.va;
            pso.vs_instrlen = 2;
            pso.fs_instrlen = pass + 1;
            pso.vs_full_regs = pso.fs_full_regs = 4;
            pso.vs_out_count = 1;
            pso.vpc_stride = 4;
            pso.psize_loc = 255;
            pso.vfd_instance_regid = 0xfc;
            pso.vs_out_reg[0] = 0xf00;
            pso.sample_count = 1;
            pso.mrt0_format = target.pixel_format;
            pso.color_write_mask = 15;
            pso.blend_enable = pass == 2;
            pso.src_rgb_factor = NM_BLEND_SRC_ALPHA;
            pso.dst_rgb_factor = NM_BLEND_ONE_MINUS_SRC_ALPHA;
            pso.src_alpha_factor = NM_BLEND_ONE;
            pso.dst_alpha_factor = NM_BLEND_ONE_MINUS_SRC_ALPHA;
            append(pso, cmd(NM_CMD_BIND_RENDER_PIPELINE, pass));
            reloc(2, 4);
            reloc(3, 4);

            NmViewportScissorPayload vp{};
            vp.width = vp.scissor_w = width;
            vp.height = vp.scissor_h = height;
            vp.zfar = 1.0f;
            append(vp, cmd(NM_CMD_SET_VIEWPORT_SCISSOR, pass));
            if (pass == 2) {
                auto &bind = cmd(NM_CMD_SET_GRAPHICS_BINDLESS, pass);
                bind.inline_args[0] = 1;
                bind.inline_args[1] = res[4].gpu_addr.va;
                reloc(4, 1);
                auto &ubo = cmd(NM_CMD_SET_SHADER_UBO, pass);
                ubo.inline_args[0] = 4;
                ubo.inline_args[2] = res[5].gpu_addr.va;
                ubo.inline_args[3] = 128;
                reloc(5, 1);
                auto &constants = cmd(NM_CMD_SET_GRAPHICS_CONSTANTS, pass);
                constants.inline_args[2] = res[5].gpu_addr.va;
                constants.inline_args[3] = 4;
                reloc(5, 1);

                NmVertexInputPayload vi{};
                vi.binding_count = vi.attr_count = 1;
                vi.bindings[0].va = res[5].gpu_addr.va;
                vi.bindings[0].size_bytes = 256;
                vi.bindings[0].stride = 16;
                vi.attrs[0] = {0u, 0u, NM_VTX_FMT_FLOAT2, (0xfu << 8)};
                append(vi, cmd(NM_CMD_SET_VERTEX_BUFFERS, pass));
                reloc(5, 1);

                auto &idx = cmd(NM_CMD_DRAW_INDEXED_PRIMITIVES, pass);
                idx.inline_args[0] = res[5].gpu_addr.va;
                idx.inline_args[1] = NM_PRIM_TRIANGLE_LIST | (uint64_t{NM_INDEX_TYPE_UINT16} << 32);
                idx.inline_args[2] = 3ull | (1ull << 32);
                idx.inline_args[4] = 6;
                reloc(5, 1);
            } else {
                auto &draw = cmd(NM_CMD_DRAW_PRIMITIVES, pass);
                draw.inline_args[0] = NM_PRIM_TRIANGLE_LIST;
                draw.inline_args[1] = 3ull << 32;
                draw.inline_args[2] = 1;
            }
            cmd(NM_CMD_END_PASS, pass).inline_args[0] = pass;
        }
        NmPm4EmitConfig config{};
        config.chip_id = chip;
        NmPm4SegmentedResult out{};
        auto emit = [&](NmEmitStatus expected) {
            (void)nm_pm4_a740_take_last_failure(nullptr, 0, nullptr, nullptr);
            const auto batch = build_batch(1, cmds, res, rels, {}, payload);
            const auto status = nm_pm4_a740_emit_batch(batch.data(), batch.size(), 1, &config, &out);
            if (status != expected) {
                char site[160]{};
                uint32_t ci{}, op{};
                nm_pm4_a740_take_last_failure(site, sizeof(site), &ci, &op);
                std::fprintf(stderr, "x2 status=%d expected=%d at %s command=%u opcode=%u\n",
                             status, expected, site, ci, op);
            }
            assert(status == expected);
            if (status != NM_EMIT_OK) assert(!out.words && !out.segment_count);
        };
        emit(NM_EMIT_OK);
        assert(out.segment_count == 1 && out.ib2_patch_count == 0);
        assert(out.segments[0].flags & NM_IB_SEG_HAS_POST_BARRIER);
        std::vector<uint32_t> words(out.words, out.words+out.word_count);
        nm_pm4_a740_result_free(&out);
        uint32_t rv = 0;
        assert(::last_reg_value(words, 0x88e5, &rv) && rv == 0xcc900db0);
        assert(::last_reg_value(words, 0x9315, &rv) && rv == sys.attr);
        assert(::last_reg_value(words, 0x9317, &rv) && rv == sys.pos);
        assert(::last_reg_value(words, 0x9319, &rv) && rv == sys.bv);
        assert(::last_reg_value(words, REG_A6XX_RB_MRT_BASE(0), &rv) && rv == uint32_t(res[1].gpu_addr.va));
        assert(::last_reg_value(words, REG_A6XX_RB_MRT_BASE(0)+1, &rv) && rv == 1);
        assert(::last_reg_value(words, REG_A6XX_SP_VS_BASE, &rv) && rv == uint32_t(res[2].gpu_addr.va));
        assert(::last_reg_value(words, REG_A6XX_SP_PS_BASE, &rv) && rv == uint32_t(res[3].gpu_addr.va));
        unsigned draws = 0;
        bool clean = false, waited = false, inv = false, wfm = false;
        for (size_t i = 0; i < words.size();) {
            const uint32_t h = words[i++];
            if (pkt_is_type4(h)) { i += type4_pkt_size(h); continue; }
            assert(pkt_is_type7(h));
            const auto op = cp_type7_opcode(h);
            if (op == CP_DRAW_INDX_OFFSET) {
                if (draws == 1) assert(clean && waited && inv && wfm);
                ++draws;
            } else if (draws == 1) {
                if (op == CP_EVENT_WRITE7 && (words[i]&255) == CCU_CLEAN_COLOR) clean = true;
                if (clean && op == CP_WAIT_FOR_IDLE) waited = true;
                if (waited && op == CP_EVENT_WRITE7 && (words[i]&255) == CACHE_INVALIDATE7) inv = true;
                if (inv && op == CP_WAIT_FOR_ME) wfm = true;
            }
            i += type7_pkt_size(h);
        }
        assert(draws == 2);
        assert(x2::check_ib(words, res) == NM_EMIT_OK);
        assert(words.back() == pm4_pkt7_hdr(CP_WAIT_FOR_ME, 0));
        assert(x2::check_ib(std::span<const uint32_t>(words).first(words.size()-1), res)
               == NM_EMIT_ERR_INVALID_ARGUMENT);
        for (uint32_t reg : std::initializer_list<uint32_t>{REG_A6XX_SP_VS_BASE, REG_A6XX_SP_PS_BASE, REG_A6XX_RB_MRT_BASE(0),
                             REG_A7XX_SP_GFX_BINDLESS_BASE(1), REG_A6XX_RB_A2D_DEST_BUFFER_BASE}) {
            words.insert(words.end(), {pm4_pkt4_hdr(reg, 2), 0, 0x4000});
            assert(x2::check_ib(words, res) != NM_EMIT_OK);
            words.resize(words.size()-3);
        }
        // Valid packet headers, but reserved registers, stale A7XX aliases,
        // unsupported stages or invalid values. Both write paths must reject.
        auto reject_reg = [&](uint32_t reg, uint32_t value) {
            const auto size = words.size();
            words.insert(words.end(), {pm4_pkt4_hdr(reg, 1), value});
            assert(x2::check_ib(words, res) != NM_EMIT_OK);
            words.resize(size);
            words.insert(words.end(), {pm4_pkt7_hdr(CP_CONTEXT_REG_BUNCH, 2), reg, value});
            assert(x2::check_ib(words, res) != NM_EMIT_OK);
            words.resize(size);
        };
        for (uint32_t reg : {0x8001u, 0x8010u, 0x8104u, 0x8817u, 0x8893u, 0x88e6u,
                             0x8c23u, 0x9308u, 0x9309u, 0x9b07u, 0x9816u, 0xa050u,
                             0xab22u, 0xafffu, 0xb2c5u, 0xbfffu})
            reject_reg(reg, 0);
        for (uint32_t reg : {0x8090u, 0x8818u, 0x8827u, 0x8871u, 0x8880u, 0x8900u,
                             0x8903u, 0x8937u, 0x8c20u, 0x9313u, 0x980bu, 0xa012u,
                             0xa08eu, 0xa834u, 0xa83bu, 0xa85du, 0xa898u, 0xb2cau})
            reject_reg(reg, 1);
        reject_reg(0x8822, 0x30 | A7XX_RB_MRT_BUF_INFO_LOSSLESSCOMPEN);
        reject_reg(0x8c17, A6XX_RB_A2D_DEST_BUFFER_INFO_FLAGS);
        reject_reg(0xb2c0, A7XX_TPL1_A2D_SRC_TEXTURE_INFO_TILE_MODE__MASK);
        // A PKT4 cannot extend a permitted run into the next register.
        words.insert(words.end(), {pm4_pkt4_hdr(0x8804, 2), 0, 0});
        assert(x2::check_ib(words, res) != NM_EMIT_OK);
        words.resize(words.size()-3);
        // Last slots of all hardware arrays used by this ABI.
        words.insert(words.end(), {pm4_pkt4_hdr(0x832f, 1), 0, pm4_pkt4_hdr(0x88cf, 1), 0,
                                   pm4_pkt4_hdr(0x885f, 1), 0, pm4_pkt4_hdr(0xa08e, 1), 0,
                                   pm4_pkt4_hdr(0xa0af, 1), 0, pm4_pkt4_hdr(0xa0df, 1), 0});
        assert(x2::check_ib(words, res) == NM_EMIT_OK);
        words.resize(words.size()-12);
        words[0] ^= 1u << 15;
        assert(x2::check_ib(words, res) != NM_EMIT_OK);
        words[0] ^= 1u << 15;
        words.push_back(pm4_pkt7_hdr(CP_MEM_WRITE, 3));
        assert(x2::check_ib(words, res) == NM_EMIT_ERR_BOUNDS_OVERFLOW);
        words.insert(words.end(), {uint32_t(base)+size, 1, 0xaaaaaaau});
        assert(x2::check_ib(words, res) == NM_EMIT_ERR_BOUNDS_OVERFLOW);
        words.resize(words.size()-4);
        words.insert(words.end(), {pm4_pkt4_hdr(0x88e5, 1), 0xced00ff0u});
        assert(x2::check_ib(words, res) != NM_EMIT_OK);
        std::printf("PASS: X2-85 %ux%u PM4, %zu dwords, 2 SYSMEM draws, CCU/VPC and barriers\n",
                    width, height, words.size()-2);

        // Exercise the same borrowed/no-reloc ABI used by the submit backend,
        // including a zero checksum in-process blob with immutable input.
        config.flags = NM_PM4_EMIT_FLAG_NO_RELOC_TABLES;
        auto inproc = build_batch(1, cmds, res, rels, {}, payload);
        std::memset(inproc.data()+offsetof(NmCommandBatchHeader, checksum), 0, sizeof(uint32_t));
        const auto original = inproc;
        assert(nm_pm4_a740_emit_batch_inprocess_borrowed(inproc.data(), inproc.size(), 1, &config, &out)
               == NM_EMIT_OK);
        assert(inproc == original && out.word_count == words.size()-2);
        assert(!std::memcmp(out.words, words.data(), out.word_count * sizeof(uint32_t)));
        nm_pm4_a740_release_borrowed();
        out = {};
        config.flags = 0;

        NmA740GmemTilePlan plan{};
        assert(nm_a740_plan_gmem_tiles_mrt_for_chip(chip, &rp, nullptr, 0, &plan) == NM_EMIT_OK);
        assert(plan.gmem_bytes_used <= gmem.depth);
        assert(nm_a740_plan_gmem_tiles_mrt_for_chip(unsupported, &rp, nullptr, 0, &plan)
               == NM_EMIT_ERR_UNSUPPORTED_FEATURE);

        config.chip_id = unsupported;
        emit(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        config.chip_id = chip;
        cmds[1].inline_args[2] = base;
        cmds[1].inline_args[3] = 1;
        emit(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        cmds[1].inline_args[2] = cmds[1].inline_args[3] = 0;
        res[0].layout = NM_LAYOUT_UBWC_4;
        emit(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        res[0].layout = NM_LAYOUT_LINEAR;
        res[0].gpu_addr.size_bytes = size-1;
        emit(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        res[0].gpu_addr.size_bytes = size;

        NmRenderPassBeginPayload original_pass{};
        std::memcpy(&original_pass, payload.data()+cmds[0].payload_offset, sizeof(original_pass));
        auto set_begin = [&](const NmRenderPassBeginPayload &p) {
            std::memcpy(payload.data(), &p, sizeof(p));
        };
        rp.render_mode = NM_RENDER_MODE_GMEM;
        set_begin(rp);
        emit(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        rp.render_mode = NM_RENDER_MODE_SYSMEM;
        rp.sample_count = 4;
        set_begin(rp);
        emit(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        rp.sample_count = 1;
        rp.colors[0] = {}; // nil color attachment, pipeline still declares output.
        set_begin(rp);
        emit(NM_EMIT_OK);
        nm_pm4_a740_result_free(&out);

        // Legacy Gen8 uses the same packets but a different physical GMEM boundary.
        config.chip_id = a840;
        emit(NM_EMIT_OK);
        words.assign(out.words, out.words + out.word_count);
        assert(::last_reg_value(words, 0x88e5, &rv) && rv == 0xced00ff0);
        assert(::last_reg_value(words, 0x9315, &rv) && rv == 0x1110000);
        nm_pm4_a740_result_free(&out);

        if (width != 64) continue;
        // Exercise the full command ABI arrays through actual emission, including
        // the translated A8XX viewport/scissor register runs.
        struct FullPipeline {
            NmRenderPipelinePayload pso;
            NmRenderPipelineMrtExtPayload mrt;
            NmRenderPipelineLinkageExtPayload link;
        } full{};
        std::memcpy(&full.pso, payload.data()+cmds[1].payload_offset, sizeof(full.pso));
        rp = original_pass;
        cmds.clear();
        rels.clear();
        payload.clear();
        config.chip_id = chip;
        rp.color_count = full.mrt.mrt_count = 8;
        full.mrt.fs_depth_regid = full.mrt.fs_smask_regid = 0xfc;
        full.pso.vs_out_count = 32;
        full.pso.vs_full_regs = 32;
        full.pso.fs_full_regs = 8;
        full.pso.vpc_stride = 128;
        full.link.sp_out_reg_count = 16;
        full.link.sp_vpc_dst_count = 8;
        full.link.fs_stencilref_regid = full.link.fs_face_regid = 0xfc;
        full.link.fs_sample_id_regid = full.link.fs_sample_mask_in_regid = 0xfc;
        full.link.fs_coord_xy_regid = full.link.fs_coord_zw_regid = 0xfc;
        for (auto &regid : full.link.fs_ij_regid) regid = 0xfc;
        full.link.layer_loc = full.link.viewport_loc = full.link.primid_loc = full.link.viewid_loc = 0xff;
        auto &begin = cmd(NM_CMD_BEGIN_PASS, 1);
        begin.inline_args[0] = begin.inline_args[1] = 1;
        for (uint32_t i = 0; i < 8; ++i) {
            const auto va = base + 0x8000000 + i*size;
            auto &att = rp.colors[i];
            att = original_pass.colors[0];
            att.va = va;
            res.push_back(make_res(i+7, NM_RES_TEXTURE_2D, va, size, 1, att.pixel_format, width, height, stride));
            reloc(i+6, 2);
            auto &m = full.mrt.mrts[i];
            m.pixel_format = att.pixel_format;
            m.color_write_mask = 15;
            m.blend_enable = 1;
            m.src_rgb_factor = m.src_alpha_factor = NM_BLEND_ONE;
            m.dst_rgb_factor = m.dst_alpha_factor = NM_BLEND_ZERO;
            m.ps_output_regid = i*4;
            full.link.vs_vpc_dst[i] = 0x0c080400u + 0x10101010u*i;
        }
        append(rp, begin);
        NmViewportScissorPayload view[16]{};
        NmVertexInputPayload vi{};
        vi.binding_count = vi.attr_count = 16;
        for (uint32_t i = 0; i < 16; ++i) {
            full.link.vs_out_reg[i] = 0x0f040f00u + 0x00080008u*i;
            view[i].viewport_index = i;
            view[i].width = view[i].scissor_w = width;
            view[i].height = view[i].scissor_h = height;
            view[i].zfar = 1.0f;
            vi.bindings[i].va = res[5].gpu_addr.va+i*256;
            vi.bindings[i].size_bytes = 256;
            vi.bindings[i].stride = 16;
            vi.attrs[i] = {i, 0u, NM_VTX_FMT_FLOAT4, (0xfu << 8) | (4*i)};
        }
        append(full, cmd(NM_CMD_BIND_RENDER_PIPELINE, 1));
        reloc(2, 4);
        reloc(3, 4);
        append(view, cmd(NM_CMD_SET_VIEWPORT_SCISSOR, 1));
        append(vi, cmd(NM_CMD_SET_VERTEX_BUFFERS, 1));
        reloc(5, 1);
        for (uint32_t i = 0; i < 8; ++i) {
            auto &bind = cmd(NM_CMD_SET_GRAPHICS_BINDLESS, 1);
            bind.inline_args[0] = i;
            bind.inline_args[1] = res[4].gpu_addr.va;
            reloc(4, 1);
        }
        auto &draw = cmd(NM_CMD_DRAW_PRIMITIVES, 1);
        draw.inline_args[0] = NM_PRIM_TRIANGLE_LIST;
        draw.inline_args[1] = 3ull << 32;
        draw.inline_args[2] = 1;
        cmd(NM_CMD_END_PASS, 1).inline_args[0] = 1;
        emit(NM_EMIT_OK);
        words.assign(out.words, out.words+out.word_count);
        nm_pm4_a740_result_free(&out);
        assert(x2::check_ib(words, res) == NM_EMIT_OK);
        for (uint32_t reg : {0x80dfu, 0x825fu, 0x828fu, 0x832fu, 0x8859u, 0x88bfu, 0x88cfu,
                             0xa04fu, 0xa0afu, 0xa0dfu, 0xa812u, 0xa81au, 0xab19u})
            assert(::last_reg_value(words, reg, &rv));
        std::printf("PASS: X2-85 16 viewports, 16 vertex inputs, 32 VS outputs, 8 MRTs and 8 bindless slots\n");
    }
}
