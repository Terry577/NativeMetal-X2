// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include "native_metal/resource_contract.h"

namespace nm::pm4 {

// Mesa 85fda3b36405, freedreno_devices.py (a8xx_gen2, 6 CCUs) and
// fd6_gmem_cache.h. The VPC and CCU regions descend from the physical
// end of GMEM even for a purely SYSMEM render pass. Sizes are per CCU.
struct Gen8Cache {
    uint32_t bv_size, attr_size, pos_size;
    uint32_t bv, attr, pos, color, depth;
};

constexpr Gen8Cache gen8_cache(uint32_t chip, bool gmem) {
    const uint32_t capacity = NM_IS_ADRENO_X2_85_CHIP_ID(chip) ? NM_ADRENO_X2_85_GMEM_BYTES
                            : NM_IS_ADRENO840_CHIP_ID(chip) ? 18u << 20 : 0u;
    constexpr uint32_t per_kib = 6u * 1024u;
    const uint32_t bv = 32, attr = gmem ? 48 : 128, pos = gmem ? 24 : 64;
    const uint32_t color = gmem ? 16 : 128, depth = gmem ? 256 : 192;
    if (capacity < per_kib * (bv + attr + pos + color + depth)) return {};
    Gen8Cache c{bv * 1024u, attr * 1024u, pos * 1024u, 0, 0, 0, 0, 0};
    c.bv = capacity - per_kib * bv;
    c.attr = c.bv - per_kib * attr;
    c.pos = c.attr - per_kib * pos;
    c.color = c.pos - per_kib * color;
    c.depth = c.color - per_kib * depth;
    return c;
}

static_assert(gen8_cache(NM_ADRENO840_CHIP_ID, false).color == 0xff0000u);
static_assert(gen8_cache(NM_ADRENO840_CHIP_ID, false).depth == 0xed0000u);
static_assert(gen8_cache(NM_ADRENO840_CHIP_ID, true).depth == 0xfcc000u);
static_assert(gen8_cache(NM_ADRENO_X2_85_CHIP_ID, false).color == 0xdb0000u);
static_assert(gen8_cache(NM_ADRENO_X2_85_CHIP_ID, false).depth == 0xc90000u);
static_assert(gen8_cache(NM_ADRENO_X2_85_CHIP_ID, true).depth == 0xd8c000u);

} // namespace nm::pm4
