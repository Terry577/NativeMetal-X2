// SPDX-License-Identifier: MIT
#pragma once

#include "pm4_a740/mesa_a740_regs.hpp"

#include <cstddef>
#include <cstdint>

namespace nm::pm4::x2 {

// Offsets are dwords, after translation to the A8XX variant in Mesa
// src/freedreno/registers/adreno/a6xx.xml. Only admit the state emitted by
// the linear, single-sample SYSMEM and A2D paths. In particular, XML entries
// for other generations at the same offset are NOT additional permissions.
// CCU and VPC/PC buffer registers need exact device values and are handled
// separately by check_ib. VA pairs also require a resource span there.
namespace regs {
struct Rule {
    uint16_t first, last;
    uint32_t mask = 0, value = 0;
};
constexpr Rule fixed(uint16_t reg, uint32_t value) { return {reg, reg, UINT32_MAX, value}; }
constexpr Rule clear(uint16_t first, uint16_t last) { return {first, last, UINT32_MAX, 0}; }
constexpr Rule disabled(uint16_t reg, uint32_t mask) { return {reg, reg, mask, 0}; }

inline constexpr Rule rules[] = {
    // GRAS clip, setup, LRZ and rasterization. No quality-buffer VA.
    {0x8080, 0x8080}, clear(0x8086, 0x8089), {0x808a, 0x808c}, clear(0x808d, 0x8092),
    {0x80c0, 0x80df}, // VIEWPORT_ZCLAMP[16]
    {0x8102, 0x8103}, fixed(0x8109, 0), fixed(0x810b, 0), fixed(0x8110, 0),
    fixed(0x8130, 0x09510840), fixed(0x8131, 0x00000a62), // quality lookup table
    {0x8200, 0x8201}, {0x8204, 0x8205}, clear(0x8206, 0x8208), {0x8209, 0x820e},
    {0x8211, 0x8211}, fixed(0x8212, 0), fixed(0x8213, 2), clear(0x8228, 0x822d),
    {0x8230, 0x8230}, fixed(0x8231, 0x30000000), fixed(0x8232, 0), fixed(0x8233, 4),
    {0x8234, 0x8236}, fixed(0x8237, 0),
    {0x8240, 0x825f}, {0x8270, 0x828f}, {0x82d0, 0x832f}, // scissors and viewports[16]
    {0x8500, 0x8508}, // GRAS_A2D_BLT_CNTL through SCISSOR_BR

    // RB. The MRT array is checked separately by field below.
    fixed(0x8800, 0x30000000), fixed(0x8801, 0), fixed(0x8802, 0),
    fixed(0x8803, 4), fixed(0x8804, 0),
    {0x8809, 0x880e}, clear(0x880f, 0x8810), fixed(0x8811, 0x10), fixed(0x8812, 0x3ff),
    clear(0x8813, 0x8815), // DEPTH, STENCIL and RESOLVE GMEM dimensions
    clear(0x8818, 0x881e), // RB_UNKNOWN reset writes
    {0x881f, 0x881f}, {0x8860, 0x8863}, fixed(0x8864, 0), {0x8865, 0x8866},
    fixed(0x8870, 0),
    disabled(0x8871, A6XX_RB_DEPTH_CNTL_Z_TEST_ENABLE | A6XX_RB_DEPTH_CNTL_Z_WRITE_ENABLE |
                     A6XX_RB_DEPTH_CNTL_Z_READ_ENABLE),
    fixed(0x8872, 0), {0x8878, 0x8879},
    disabled(0x8880, A6XX_RB_STENCIL_CNTL_STENCIL_ENABLE | A6XX_RB_STENCIL_CNTL_STENCIL_ENABLE_BF),
    fixed(0x8881, 0), {0x8887, 0x8889}, fixed(0x8890, 0), clear(0x8898, 0x8899),
    {0x88b0, 0x88cf}, // RB_VIEWPORT_ZCLAMP_MIN/MAX[16]
    clear(0x88d3, 0x88d4), fixed(0x88e4, 0), fixed(0x88f1, 1), clear(0x88f4, 0x88f5),
    clear(0x8900, 0x891a), // depth and color flag buffers
    clear(0x8930, 0x8937), // MRT_GMEM_DIMENSION[8]
    {0x8c00, 0x8c01}, // RB_A2D
    disabled(0x8c17, A6XX_RB_A2D_DEST_BUFFER_INFO_TILE_MODE__MASK | A6XX_RB_A2D_DEST_BUFFER_INFO_FLAGS |
                     A6XX_RB_A2D_DEST_BUFFER_INFO_SAMPLES__MASK | A6XX_RB_A2D_DEST_BUFFER_INFO_MUTABLEEN),
    {0x8c18, 0x8c1a}, clear(0x8c20, 0x8c22), {0x8c2c, 0x8c2f}, fixed(0x8c34, 0),

    // VPC and PC, no stream-out, tessellation or GS state.
    fixed(0x90c1, 0), fixed(0x9180, 0), {0x9240, 0x924f}, {0x9252, 0x9255},
    {0x9300, 0x9300}, {0x9303, 0x9303}, fixed(0x9304, 0), fixed(0x9305, 1),
    {0x9306, 0x9307}, {0x930a, 0x930a}, {0x930d, 0x9310},
    clear(0x9312, 0x9313), fixed(0x931a, 6),
    fixed(0x980b, 0x00800280), // PC_UNKNOWN_980B, A8XX initialization
    {0x9812, 0x9812}, fixed(0x9814, 0x20000), fixed(0x9815, 0x2000),
    {0x9b00, 0x9b02}, {0x9b06, 0x9b06}, fixed(0x9b08, 0), fixed(0x9b09, 6),
    fixed(0x9b0b, 0), {0x9b0c, 0x9b0c}, fixed(0x9b12, 0), {0x9b15, 0x9b15},

    // VFD. The command ABI limits the 32-slot hardware arrays to 16.
    {0xa000, 0xa009}, {0xa00e, 0xa00f}, {0xa010, 0xa04f},
    {0xa090, 0xa0af}, {0xa0d0, 0xa0df},

    // SP VS, output[16], VPC_DEST[8] and private memory.
    {0xa800, 0xa800}, {0xa802, 0xa81a}, fixed(0xa81b, 0), {0xa81c, 0xa821},
    {0xa823, 0xa825}, {0xa827, 0xa827}, {0xa82d, 0xa82d},
    // HS, DS and GS base, config and const_config may only be cleared.
    clear(0xa834, 0xa835), fixed(0xa83b, 0), fixed(0xa83f, 0),
    clear(0xa85c, 0xa85d), fixed(0xa863, 0), fixed(0xa867, 0),
    clear(0xa88d, 0xa88e), fixed(0xa894, 0), fixed(0xa898, 0),
    // SP PS, blending, bindless[8], shared shader state.
    {0xa980, 0xa980}, fixed(0xa982, 0), {0xa983, 0xa989}, fixed(0xa98a, 0),
    {0xa98b, 0xa99e}, fixed(0xa9a8, 0), {0xa9a9, 0xa9aa}, {0xa9ac, 0xa9ac},
    fixed(0xa9ad, 0), {0xa9ae, 0xa9ae}, {0xa9bf, 0xa9bf}, {0xa9c6, 0xa9cb},
    {0xaa01, 0xaa0b}, fixed(0xaa0c, 0),
    {0xab00, 0xab00}, fixed(0xab01, 0), {0xab02, 0xab05}, clear(0xab06, 0xab07),
    {0xab09, 0xab19}, {0xab1f, 0xab1f}, fixed(0xab23, 0),

    // TPL1 PS, linear A2D source and texture processor mode.
    fixed(0xb182, 4), fixed(0xb183, 0),
    disabled(0xb2c0, A7XX_TPL1_A2D_SRC_TEXTURE_INFO_TILE_MODE__MASK | A7XX_TPL1_A2D_SRC_TEXTURE_INFO_FLAGS |
                     A7XX_TPL1_A2D_SRC_TEXTURE_INFO_SAMPLES__MASK | A7XX_TPL1_A2D_SRC_TEXTURE_INFO_MUTABLEEN),
    {0xb2c1, 0xb2c4}, clear(0xb2ca, 0xb2cc), fixed(0xb2d1, 0), {0xb2d2, 0xb2d2},
    fixed(0xb2d6, 0), fixed(0xb300, 0), fixed(0xb301, 4), fixed(0xb304, 0),
    fixed(0xb307, 0), {0xb309, 0xb309}, fixed(0xb310, 0),
};

static_assert([] {
    uint32_t last = 0;
    for (const Rule &r : rules) {
        if (r.first <= last || r.last < r.first || (r.value & ~r.mask)) return false;
        last = r.last;
    }
    return true;
}());

constexpr bool allowed(uint32_t reg, uint32_t value) {
    if (reg >= 0x8820 && reg <= 0x885f) {
        // RB_MRT[8] stride 8. Only linear RGBA8/BGRA8, or a cleared slot.
        switch ((reg - 0x8820) % 8) {
        case 2: return value == 0 || value == 0x30 || value == 0x2030; // BUF_INFO
        case 7: return value == 0; // BASE_GMEM
        default: return true; // CONTROL, BLEND_CONTROL, PITCH, ARRAY_PITCH, BASE
        }
    }
    if (reg >= 0xa050 && reg <= 0xa08f)
        return (reg & 3) == 2 && value == 0; // VFD_VERTEX_BUFFER[16..31].SIZE reset
    std::size_t lo = 0, hi = sizeof(rules) / sizeof(rules[0]);
    while (lo < hi) {
        std::size_t i = lo + (hi - lo) / 2;
        if (reg < rules[i].first) hi = i;
        else if (reg > rules[i].last) lo = i + 1;
        else return (value & rules[i].mask) == rules[i].value;
    }
    return false;
}
} // namespace regs
} // namespace nm::pm4::x2
