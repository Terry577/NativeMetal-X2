// SPDX-License-Identifier: MIT
// Validate C11 linkage and the device gate in a parser-only build.
#include "air_to_nir/air_to_nir_cabi.h"
#include <stdio.h>

int main(void) {
    NmAirCompiler *compiler = NULL;
    NmAirTargetInfo target = {0};
    if (nm_air_compiler_create(NM_AIR_CHIP_ADRENO_X2_85, &compiler) != NM_AIR_ERR_BACKEND_UNAVAILABLE ||
        compiler != NULL || nm_air_compiler_target(NULL, &target) != NM_AIR_ERR_INVALID_ARGUMENT)
        return 1;
    if (nm_air_compiler_create(NM_AIR_CHIP_ADRENO_740, &compiler) != NM_AIR_OK ||
        !compiler || nm_air_compiler_has_mesa_backend(compiler) ||
        nm_air_compiler_target(compiler, &target) != NM_AIR_ERR_BACKEND_UNAVAILABLE)
        return 1;
    nm_air_compiler_destroy(compiler);
    puts("PASS parser-only build refuses X2-85 and cannot claim a Mesa target");
    return 0;
}
