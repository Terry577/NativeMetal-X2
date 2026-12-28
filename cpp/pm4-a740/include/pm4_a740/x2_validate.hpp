// SPDX-License-Identifier: MIT
#pragma once

#include "pm4_a740/fail_site.hpp"
#include "pm4_a740/gen8_cache.hpp"
#include "pm4_a740/ib_writer.hpp"
#include "pm4_a740/x2_registers.hpp"

#include <cstring>
#include <span>

namespace nm::pm4::x2 {

// Additional checks for the Adreno X2-85 path. The preceding common
// validator covers serialization, offsets, generations and reloc identity.
// An inline VA still has to fall inside a live resource for this batch.
using Resources = std::span<const NmResourceDescriptor>;

inline bool contains(Resources resources, uint64_t va, uint64_t bytes) {
    if (!bytes) return false;
    for (const auto &r : resources) {
        const auto &a = r.gpu_addr;
        if (va >= a.va && bytes <= a.size_bytes && va - a.va <= a.size_bytes - bytes)
            return true;
    }
    return false;
}

inline bool color(uint32_t format) {
    return format == NM_FMT_BGRA8_UNORM || format == NM_FMT_RGBA8_UNORM;
}

inline NmEmitStatus check_resources(Resources resources) {
    // Upper bound of the shared Adreno VA contract. The backend also
    // checks the service's per-application window at map time.
    constexpr uint64_t limit = NM_ADRENO740_VA_START + NM_ADRENO740_VA_SIZE;
    for (const auto &r : resources) {
        if (r.layout != NM_LAYOUT_LINEAR ||
            (r.pixel_format != NM_FMT_NONE && !color(r.pixel_format)) ||
            r.token.kind == NM_RES_EXTERNAL_IOSURFACE || r.token.kind == NM_RES_EXTERNAL_DMABUF)
            return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        const auto &a = r.gpu_addr;
        if (!a.va || a.va >= limit || !a.size_bytes || a.size_bytes > limit - a.va)
            return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
    }
    return NM_EMIT_OK;
}

inline bool surface_fits(Resources resources, uint64_t va, uint32_t w, uint32_t h,
                         uint32_t stride) {
    const uint64_t row = 4ull * w;
    return w && h && w <= 16384u && h <= 16384u && stride >= row &&
           contains(resources, va, static_cast<uint64_t>(h - 1u) * stride + row);
}

template<class T>
inline bool read_payload(T &out, const NmCommandRecord &cmd, const uint8_t *payload) {
    if (cmd.payload_bytes < sizeof(T)) return false;
    std::memcpy(&out, payload + cmd.payload_offset, sizeof(T));
    return true;
}

inline NmEmitStatus check_command(const NmCommandRecord &cmd, const uint8_t *payload,
                                  Resources resources) {
    const auto &a = cmd.inline_args;
    switch (cmd.opcode) {
    case NM_CMD_BEGIN_PASS: {
        if (!cmd.payload_bytes) break; // Generic pass without a render descriptor.
        NmRenderPassBeginPayload p{};
        if (!read_payload(p, cmd, payload)) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
        if (p.render_mode != NM_RENDER_MODE_SYSMEM || p.has_depth_stencil ||
            p.color_count > 8 || p.reserved > 1 || p.sample_count > 1 || a[3] ||
            (a[2] & NM_BEGIN_PASS_FLAG_RASTER_ORDER_FEEDBACK))
            return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        for (uint32_t i = 0; i < p.color_count; ++i) {
            const auto &att = p.colors[i];
            if (att.pixel_format == NM_FMT_NONE) continue;
            if (!color(att.pixel_format) || att.layout != NM_LAYOUT_LINEAR ||
                att.sample_count > 1 || (att.flags & NM_ATT_FLAG_HAS_RESOLVE_TARGET))
                return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
            if (att.width < p.render_width || att.height < p.render_height ||
                !p.render_height || (uint64_t{p.render_height - 1u} * att.stride_bytes +
                                      4ull * p.render_width) > att.size_bytes ||
                !contains(resources, att.va, att.size_bytes) ||
                !surface_fits(resources, att.va, p.render_width, p.render_height, att.stride_bytes))
                return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        }
        break;
    }
    case NM_CMD_BIND_RENDER_PIPELINE: {
        NmRenderPipelinePayload p{};
        if (!read_payload(p, cmd, payload)) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
        // Inline pipeline packets only. Do not follow opaque external draw-state IBs.
        if (a[2] || a[3] || p.sample_count > 1 || ((p.fs_flags >> 8) & 0xffu) ||
            (p.mrt0_format != NM_FMT_NONE && !color(p.mrt0_format)))
            return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        if (!contains(resources, p.vs_va, 128ull * (p.vs_instrlen ? p.vs_instrlen : 1)) ||
            !contains(resources, p.fs_va, 128ull * (p.fs_instrlen ? p.fs_instrlen : 1)))
            return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    }
    case NM_CMD_SET_VERTEX_BUFFERS: {
        NmVertexInputPayload p{};
        if (!read_payload(p, cmd, payload) || p.binding_count > 16)
            return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
        for (uint32_t i = 0; i < p.binding_count; ++i) {
            const auto &b = p.bindings[i];
            if ((b.va || b.size_bytes) && !contains(resources, b.va, b.size_bytes))
                return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        }
        break;
    }
    case NM_CMD_SET_GRAPHICS_BINDLESS:
        if (!contains(resources, a[1], 64)) return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    case NM_CMD_SET_SHADER_UBO:
        if (a[0] != 0 && a[0] != 4) return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        if (a[3] > UINT64_MAX - 15 || !contains(resources, a[2], (a[3] + 15) & ~15ull))
            return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    case NM_CMD_SET_GRAPHICS_CONSTANTS:
        if (a[0] != 0 && a[0] != 4) return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        if (!cmd.payload_bytes && a[3] &&
            (a[3] > UINT32_MAX || !contains(resources, a[2], a[3] * 16)))
            return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    case NM_CMD_DRAW_INDEXED_PRIMITIVES:
        if (!contains(resources, a[0], a[4])) return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    case NM_CMD_BLIT_FILL_BUFFER:
        if (!contains(resources, a[0], a[1])) return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    case NM_CMD_BLIT_COPY_BUFFER:
        if (!contains(resources, a[0], a[2]) || !contains(resources, a[1], a[2]))
            return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    case NM_CMD_BLIT_CLEAR_TEXTURE:
        if ((a[2] >> 48) != NM_LAYOUT_LINEAR || !color((a[2] >> 32) & 0xffffu))
            return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        if (!surface_fits(resources, a[0], a[1], a[1] >> 32, a[2]))
            return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    case NM_CMD_BLIT_COPY_TEXTURE: {
        if ((a[4] >> 32) != 0 || !color(a[4] & 0xffffu) || !color((a[4] >> 16) & 0xffffu))
            return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        NmTextureCopyRegionPayload p{};
        bool region = read_payload(p, cmd, payload);
        if (!surface_fits(resources, a[0], region ? p.src_width : a[2],
                          region ? p.src_height : a[2] >> 32, a[3]) ||
            !surface_fits(resources, a[1], region ? p.dst_width : a[2],
                          region ? p.dst_height : a[2] >> 32, a[3] >> 32))
            return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    }
    case NM_CMD_BLIT_COPY_BUFFER_TO_TEXTURE:
    case NM_CMD_BLIT_COPY_TEXTURE_TO_BUFFER: {
        NmBufferTextureCopyPayload p{};
        if (!read_payload(p, cmd, payload)) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
        if (!color(p.pixel_format) || p.tex_layout != NM_LAYOUT_LINEAR)
            return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        if (!surface_fits(resources, p.buf_va, p.copy_width, p.copy_height, p.buf_bytes_per_row) ||
            !surface_fits(resources, p.tex_va, p.tex_width, p.tex_height, p.tex_bytes_per_row))
            return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    }
    case NM_CMD_SIGNAL_FENCE:
    case NM_CMD_WAIT_FENCE:
        if (a[0] && !contains(resources, a[0], 8)) return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    case NM_CMD_WRITE_TIMESTAMP:
        if (!contains(resources, a[0], 8)) return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        break;
    case NM_CMD_SET_DEPTH_STENCIL_STATE: {
        NmDepthStencilPayload p{};
        if (!read_payload(p, cmd, payload)) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
        if (p.depth_test_enable || p.depth_write_enable || p.stencil_enable)
            return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        break;
    }
    case NM_CMD_NOP:
    case NM_CMD_END_PASS:
    case NM_CMD_SET_VIEWPORT_SCISSOR:
    case NM_CMD_SET_BLEND_COLOR:
    case NM_CMD_SET_DEPTH_BIAS:
    case NM_CMD_BARRIER:
    case NM_CMD_DRAW_PRIMITIVES:
        break;
    default:
        // In particular, reject compute/indirect dispatch, scanout, visibility
        // queries, FS prefetch, mip generation and unrecognized operations.
        return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
    }
    return NM_EMIT_OK;
}

// Validate the *emitted* IB independently of the command payload decoder.
// Each IB starts with the same 10 cache registers, including continuation IBs.
// Register numbers are from Mesa's A8XX variant in a6xx.xml.
struct PacketLocation {
    uint32_t ib = 0, word = 0, header = 0;
};

inline NmEmitStatus check_ib(std::span<const uint32_t> words, Resources resources,
                             PacketLocation *location = nullptr) {
    // X2-85 cannot rely on a kernel prologue supplied by an A840 driver.
    // Each IB, including a continuation, starts by invalidating on both pipes.
    const uint32_t prefix[] = {
        pm4_pkt7_hdr(CP_SET_MODE, 1), 0,
        pm4_pkt7_hdr(CP_THREAD_CONTROL, 1), CP_THREAD_CONTROL_0_THREAD(CP_SET_THREAD_BOTH),
        pm4_pkt7_hdr(CP_EVENT_WRITE7, 1), CCU_INVALIDATE_COLOR,
        pm4_pkt7_hdr(CP_EVENT_WRITE7, 1), CCU_INVALIDATE_DEPTH,
        pm4_pkt7_hdr(CP_EVENT_WRITE7, 1), LRZ_CACHE_INVALIDATE,
        pm4_pkt7_hdr(CP_EVENT_WRITE7, 1), CACHE_INVALIDATE7,
        pm4_pkt7_hdr(CP_WAIT_FOR_IDLE, 0),
    };
    if (words.size_bytes() < sizeof(prefix) || std::memcmp(words.data(), prefix, sizeof(prefix)))
        return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
    constexpr auto c = gen8_cache(NM_ADRENO_X2_85_CHIP_ID, false);
    const uint32_t ccu = A8XX_RB_CCU_CACHE_CNTL_DEPTH_OFFSET(c.depth) |
                         A8XX_RB_CCU_CACHE_CNTL_DEPTH_CACHE_SIZE(CCU_CACHE_SIZE_THREE_QUARTER) |
                         A8XX_RB_CCU_CACHE_CNTL_COLOR_OFFSET(c.color) |
                         A8XX_RB_CCU_CACHE_CNTL_COLOR_CACHE_SIZE(CCU_CACHE_SIZE_FULL);
    constexpr uint32_t vpc[] = {c.attr_size, c.attr, c.pos_size, c.pos, c.bv_size, c.bv};
    constexpr uint32_t pc[] = {c.attr_size, c.pos_size, c.bv_size};
    unsigned seen = 0;
    auto check_reg = [&](uint32_t r, uint32_t value) {
        if (r == 0x88e5u) {
            seen |= 1u;
            return value == ccu;
        }
        if (r >= 0x9314u && r <= 0x9319u) {
            seen |= 2u << (r - 0x9314u);
            return value == vpc[r - 0x9314u];
        }
        if (r >= 0x9b16u && r <= 0x9b18u) {
            seen |= 128u << (r - 0x9b16u);
            return value == pc[r - 0x9b16u];
        }
        return regs::allowed(r, value);
    };
    auto va = [](const uint32_t *p) { return uint64_t{p[0]} | (uint64_t{p[1]} << 32); };
    // All VA registers are emitted as consecutive LO/HI pairs, either in
    // a PKT4 run or as two entries of a CP_CONTEXT_REG_BUNCH packet.
    enum class Address { None, Mrt, Shader, Private, Bindless, Vertex, Blit };
    auto address = [](uint32_t r) {
        if (r >= REG_A6XX_RB_MRT_BASE(0) && r <= REG_A6XX_RB_MRT_BASE(7) &&
            (r - REG_A6XX_RB_MRT_BASE(0)) % 8 == 0) return Address::Mrt;
        if (r == REG_A6XX_SP_VS_BASE || r == REG_A6XX_SP_PS_BASE) return Address::Shader;
        if (r == REG_A6XX_SP_VS_PVT_MEM_BASE || r == REG_A6XX_SP_PS_PVT_MEM_BASE)
            return Address::Private;
        if (r >= REG_A7XX_SP_GFX_BINDLESS_BASE(0) && r <= REG_A7XX_SP_GFX_BINDLESS_BASE(7)
            && !(r & 1)) return Address::Bindless;
        if (r >= REG_A6XX_VFD_VERTEX_BUFFER_BASE(0) && r <= REG_A6XX_VFD_VERTEX_BUFFER_BASE(31)
            && !(r & 3)) return Address::Vertex;
        if (r == REG_A6XX_RB_A2D_DEST_BUFFER_BASE || r == 0xb2c2u /* TPL1_A2D_SRC_TEXTURE_BASE */)
            return Address::Blit;
        return Address::None;
    };
    auto check_regs = [&](const uint32_t *p, uint32_t count, uint32_t base, bool bunch) {
        auto reg = [&](uint32_t i) { return bunch ? p[2*i] : base+i; };
        auto value = [&](uint32_t i) { return bunch ? p[2*i+1] : p[i]; };
        for (uint32_t i = 0; i < count; ++i) {
            const auto r = reg(i);
            if ((bunch && (r & 0x400u)) || !check_reg(r, value(i)) || address(r-1) != Address::None)
                return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            // SIZE must be zero unless consumed together with the VA below.
            if (r >= REG_A6XX_VFD_VERTEX_BUFFER_SIZE(0) && r <= REG_A6XX_VFD_VERTEX_BUFFER_SIZE(15) &&
                (r & 3) == 2 && value(i)) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            const auto kind = address(r);
            if (kind == Address::None) continue;
            if (i+1 >= count || reg(i+1) != r+1) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            uint64_t addr = uint64_t{value(i)} | (uint64_t{value(i+1)} << 32);
            ++i;
            uint32_t bytes = 4;
            if (kind == Address::Vertex) {
                if (i+1 >= count || reg(i+1) != r+2) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
                bytes = value(++i);
                if (!addr && !bytes) continue;
            } else if (kind == Address::Bindless) {
                if ((addr & 63) != BINDLESS_DESCRIPTOR_64B)
                    return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ALIGNMENT);
                addr &= ~63ull;
                bytes = 64;
            } else if (kind == Address::Shader) {
                bytes = 128;
            } else if (!addr && (kind == Address::Mrt || kind == Address::Private)) {
                continue;
            }
            if (!contains(resources, addr, bytes)) return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        }
        return NM_EMIT_OK;
    };
    // A final color write must complete a conservative drain before IB
    // return. An intervening invalidation can require a second WFI.
    enum class Drain { Idle, Dirty, ColorClean, CacheClean, WaitWrites, WaitIdle };
    auto drain = Drain::Idle;
    const size_t total = words.size();
    while (!words.empty()) {
        const uint32_t h = words.front();
        if (location) {
            location->word = static_cast<uint32_t>(total - words.size());
            location->header = h;
        }
        words = words.subspan(1);
        const bool reg_write = pkt_is_type4(h);
        if (!reg_write && (!pkt_is_type7(h) || (h & 0x4000u)))
            return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
        const uint32_t n = reg_write ? type4_pkt_size(h) : type7_pkt_size(h);
        if (n > words.size()) return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        const auto *p = words.data();
        words = words.subspan(n);
        if (reg_write) {
            if (!n) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            const auto st = check_regs(p, n, type4_pkt_offset(h), false);
            if (st != NM_EMIT_OK) return st;
            continue;
        }
        switch (cp_type7_opcode(h)) {
        case CP_CONTEXT_REG_BUNCH: {
            if (!n || (n & 1u)) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            const auto st = check_regs(p, n/2, 0, true);
            if (st != NM_EMIT_OK) return st;
            break;
        }
        case CP_SET_DRAW_STATE:
            if (n != 3 || p[0] != CP_SET_DRAW_STATE__0_DISABLE_ALL_GROUPS || va(p+1))
                return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
            break;
        case CP_SET_MARKER:
            if (n != 1 || (p[0] != A8XX_CP_SET_MARKER_0_MODE(RM6_DIRECT_RENDER) &&
                           p[0] != A8XX_CP_SET_MARKER_0_MODE(RM6_BLIT2DSCALE)))
                return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
            break;
        case CP_MEM_WRITE:
            if (n < 3 || !contains(resources, va(p), (n-2)*4ull))
                return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
            break;
        case CP_MEMCPY:
        case CP_MEM_TO_MEM: {
            if (n != 5) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            const uint64_t bytes = cp_type7_opcode(h) == CP_MEMCPY
                ? 4ull * p[0] : ((p[0] & CP_MEM_TO_MEM_0_DOUBLE) ? 8 : 4);
            if (!contains(resources, va(p+1), bytes) || !contains(resources, va(p+3), bytes))
                return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
            break;
        }
        case CP_BARRIER:
            if (n != 1 || p[0] != 1) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            break;
        case CP_REG_TO_MEM:
            if (n != 3 ||
                p[0] != CP_REG_TO_MEM_0(.reg = REG_A8XX_CP_ALWAYS_ON_COUNTER, .cnt = 2, ._64b = true).value)
                return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
            if (!contains(resources, va(p+1), 8))
                return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
            break;
        case CP_WAIT_REG_MEM:
            if (n != 6 || p[0] != (CP_WAIT_REG_MEM_0_FUNCTION(WRITE_GE) |
                                     CP_WAIT_REG_MEM_0_POLL(POLL_MEMORY)) ||
                p[4] != UINT32_MAX || !contains(resources, va(p+1), 4))
                return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
            break;
        case CP_LOAD_STATE6_FRAG:
        case CP_LOAD_STATE6_GEOM: {
            if (n < 3) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            const auto block = cp_type7_opcode(h) == CP_LOAD_STATE6_GEOM ? SB6_VS_SHADER : SB6_FS_SHADER;
            const auto src = p[0] & CP_LOAD_STATE6_0_STATE_SRC__MASK;
            const auto type = p[0] & CP_LOAD_STATE6_0_STATE_TYPE__MASK;
            const uint32_t units = p[0] >> CP_LOAD_STATE6_0_NUM_UNIT__SHIFT;
            const uint32_t off = p[0] & CP_LOAD_STATE6_0_DST_OFF__MASK;
            if (!units || (p[0] & CP_LOAD_STATE6_0_STATE_BLOCK__MASK) != CP_LOAD_STATE6_0_STATE_BLOCK(block))
                return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
            if (src == CP_LOAD_STATE6_0_STATE_SRC(SS6_DIRECT) && va(p+1))
                return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            if (type == CP_LOAD_STATE6_0_STATE_TYPE(ST6_CONSTANTS) && off+units <= 512) {
                if (src == CP_LOAD_STATE6_0_STATE_SRC(SS6_INDIRECT)) {
                    if (n != 3 || (va(p+1) & 63) || ((off|units) & 3) ||
                        !contains(resources, va(p+1), 16ull * units))
                        return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
                } else if (src != CP_LOAD_STATE6_0_STATE_SRC(SS6_DIRECT) || n != 3 + 4*units) {
                    return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
                }
            } else if (type == CP_LOAD_STATE6_0_STATE_TYPE(ST6_UBO) && off < 16 &&
                       src == CP_LOAD_STATE6_0_STATE_SRC(SS6_DIRECT) && n == 5 && units == 1) {
                const auto addr = uint64_t{p[3]} | (uint64_t{p[4] & A6XX_UBO_1_BASE_HI__MASK} << 32);
                if ((addr & 15) || !contains(resources, addr, 16ull * (p[4] >> A6XX_UBO_1_SIZE__SHIFT)))
                    return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
            } else return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
            break;
        }
        case CP_DRAW_INDX_OFFSET:
            if (seen != 0x3ffu || (n != 3 && n != 7))
                return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            if (!p[1] || !p[2] || (p[0] & CP_DRAW_INDX_OFFSET_0_SOURCE_SELECT__MASK) !=
                CP_DRAW_INDX_OFFSET_0_SOURCE_SELECT(n == 7 ? DI_SRC_SEL_DMA : DI_SRC_SEL_AUTO_INDEX))
                return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            drain = Drain::Dirty;
            if (n == 7) {
                const auto size = p[0] & CP_DRAW_INDX_OFFSET_0_INDEX_SIZE__MASK;
                if (size != CP_DRAW_INDX_OFFSET_0_INDEX_SIZE(INDEX4_SIZE_32_BIT) &&
                    size != CP_DRAW_INDX_OFFSET_0_INDEX_SIZE(INDEX4_SIZE_16_BIT))
                    return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
                const uint64_t bytes = size == CP_DRAW_INDX_OFFSET_0_INDEX_SIZE(INDEX4_SIZE_32_BIT) ? 4 : 2;
                if (p[3] || p[2] > p[6] || va(p+4) % bytes || !contains(resources, va(p+4), bytes * p[6]))
                    return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
            }
            break;
        case CP_EVENT_WRITE7:
            if (n != 1) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            if (drain == Drain::Dirty && p[0] == CCU_CLEAN_COLOR) drain = Drain::ColorClean;
            if (drain == Drain::ColorClean && p[0] == CACHE_CLEAN) drain = Drain::CacheClean;
            switch (p[0]) {
            case CCU_INVALIDATE_DEPTH:
            case CCU_INVALIDATE_COLOR:
            case CCU_RESOLVE_CLEAN:
            case CCU_CLEAN_DEPTH:
            case CCU_CLEAN_COLOR:
            case LRZ_CACHE_INVALIDATE:
            case LRZ_Q_CACHE_INVALIDATE:
            case CACHE_CLEAN:
            case CACHE_INVALIDATE7:
                break;
            default:
                return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
            }
            break;
        case CP_SET_MODE:
        case CP_SKIP_IB2_ENABLE_GLOBAL:
        case CP_SKIP_IB2_ENABLE_LOCAL:
            if (n != 1 || p[0]) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            break;
        case CP_SET_VISIBILITY_OVERRIDE:
            if (n != 1 || p[0] != 1) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            break;
        case CP_THREAD_CONTROL:
            if (n != 1 || (p[0] != CP_THREAD_CONTROL_0_THREAD(CP_SET_THREAD_BOTH) &&
                           p[0] != (CP_THREAD_CONTROL_0_THREAD(CP_SET_THREAD_BR) |
                                    CP_THREAD_CONTROL_0_CONCURRENT_BIN_DISABLE)))
                return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            break;
        case CP_BLIT:
            if (seen != 0x3ffu || n != 1 || p[0] != CP_BLIT_0(.op = BLIT_OP_SCALE).value)
                return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            drain = Drain::Dirty;
            break;
        case CP_CCHE_INVALIDATE:
        case CP_WAIT_MEM_WRITES:
        case CP_WAIT_FOR_IDLE:
        case CP_WAIT_FOR_ME:
            if (n) return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
            if (cp_type7_opcode(h) == CP_WAIT_MEM_WRITES && drain == Drain::CacheClean) drain = Drain::WaitWrites;
            if (cp_type7_opcode(h) == CP_WAIT_FOR_IDLE && drain == Drain::WaitWrites) drain = Drain::WaitIdle;
            if (cp_type7_opcode(h) == CP_WAIT_FOR_ME && drain == Drain::WaitIdle) drain = Drain::Idle;
            break;
        case CP_NOP:
            break;
        default: // No uninspected indirect buffers or non-M3 commands.
            return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
        }
    }
    if (seen != 0x3ffu || drain != Drain::Idle)
        return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
    return NM_EMIT_OK;
}

inline NmEmitStatus check_batch(const SegmentedBatch &batch, Resources resources,
                                PacketLocation *location = nullptr) {
    if (!batch.ib2_words.empty() || !batch.ib2_patches.empty() || batch.segments.size() > NM_MAX_IB_SEGMENTS_PER_SUBMIT)
        return NM_EMIT_FAIL(NM_EMIT_ERR_UNSUPPORTED_FEATURE);
    const std::span<const uint32_t> words(batch.words);
    size_t cursor = 0;
    uint32_t index = 0;
    for (const auto &seg : batch.segments) {
        if (location) *location = {index, 0, 0};
        if (seg.ib_index != index || !(seg.flags & NM_IB_SEG_HAS_POST_BARRIER) ||
            (index && !(seg.flags & NM_IB_SEG_HAS_PRE_BARRIER)))
            return NM_EMIT_FAIL(NM_EMIT_ERR_INVALID_ARGUMENT);
        if (!seg.word_count || seg.word_count > 0xfffff || seg.word_offset != cursor ||
            seg.word_count > words.size() - cursor)
            return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
        const auto st = check_ib(words.subspan(cursor, seg.word_count), resources, location);
        if (st != NM_EMIT_OK) return st;
        cursor += seg.word_count;
        ++index;
    }
    if (cursor != words.size()) return NM_EMIT_FAIL(NM_EMIT_ERR_BOUNDS_OVERFLOW);
    return NM_EMIT_OK;
}

} // namespace nm::pm4::x2
