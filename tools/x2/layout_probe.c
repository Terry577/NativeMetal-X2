// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include "common/fd6_gmem_cache.h"

static void check(uint64_t chip, unsigned size, unsigned color, unsigned depth, unsigned limit) {
    const struct fd_dev_id id = {.chip_id = chip};
    const struct fd_dev_info *info = fd_dev_info_raw(&id);
    assert(info && info->chip == 8 && info->num_ccu == 6 && info->num_slices == 3);
    struct fd6_gmem_config g = {0}, s = {0};
    unsigned usable = fd6_calc_gmem_cache_offsets(info, size, &g, &s);
    printf("Mesa %#llx bytes=%#x sysmem color/depth=%#x/%#x VPC bv/attr/pos=%#x/%#x/%#x GMEM usable=%#x\n",
        (unsigned long long)chip, size, s.color_ccu_offset, s.depth_ccu_offset,
        s.vpc_bv_pos_buf_offset, s.vpc_attr_buf_offset, s.vpc_pos_buf_offset, usable);
    assert(s.color_ccu_offset == color && s.depth_ccu_offset == depth && usable == limit);
}
int main(void) {
    check(0xffff44050a31ULL,0x1200000,0xff0000,0xed0000,0xfcc000);
    check(0xffff44070031ULL,0xfc0000,0xdb0000,0xc90000,0xd8c000);
}
