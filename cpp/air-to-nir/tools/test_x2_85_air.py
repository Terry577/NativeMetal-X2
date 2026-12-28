#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build and execute the native X2-85 compiler tests with a real macOS AIR library."""

import argparse
import concurrent.futures
import os
from pathlib import Path
import subprocess
import tempfile

AIR = Path(__file__).resolve().parents[1]
REPO = AIR.parents[1]
ARCHIVES = (
    "freedreno/ir3/libfreedreno_ir3.a", "freedreno/isa/libir3encode.a",
    "freedreno/isa/libir3decode.a", "freedreno/common/libfreedreno_common.a",
    "freedreno/fdl/libfreedreno_layout.a", "compiler/spirv/libvtn.a",
    "compiler/nir/libnir.a", "compiler/libcompiler.a", "compiler/isaspec/libisaspec.a",
    "util/libmesa_util.a", "c11/impl/libmesa_util_c11.a", "util/libmesa_util_simd.a",
    "util/blake3/libblake3.a", "util/libxmlconfig.a",
)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--mesa-src", type=Path, required=True)
    ap.add_argument("--mesa-build", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--msl-compiler", choices=("xcrun", "in-process"), required=True)
    ap.add_argument("--sanitize", action="store_true", help="Build host tests with ASan and UBSan")
    args = ap.parse_args()
    out = args.out.resolve()
    out.mkdir(exist_ok=True, parents=True)
    src, build = args.mesa_src.resolve(), args.mesa_build.resolve()
    archives = [build / "src" / archive for archive in ARCHIVES]
    for item in [src / "src/freedreno/common/freedreno_dev_info.h", *archives]:
        if not item.is_file():
            ap.error(f"required Mesa input missing: {item}")

    def run(*cmd):
        subprocess.run(cmd, cwd=out, check=True, env=dict(os.environ, TMPDIR=str(out),
                       CLANG_MODULE_CACHE_PATH=str(out / "clang-modules")))

    cpp = ["clang++", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O2"]
    if args.sanitize:
        cpp += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-fno-omit-frame-pointer"]
    source = AIR / "tests/x2_85_air.metal"
    mtlb = out / "x2_85.metallib"
    print(f"MSL compiler: {args.msl_compiler}; source: {source.name}", flush=True)
    if args.msl_compiler == "xcrun":
        run("xcrun", "-sdk", "macosx", "metal", "-std=metal3.1", "-c", source, "-o", "x2_85.air")
        run("xcrun", "-sdk", "macosx", "metallib", "x2_85.air", "-o", mtlb)
    else:
        run(*cpp, "-fblocks", "-framework", "Metal", AIR / "tools/compile_msl_host.cpp",
            "-o", "compile_msl_host")
        run(out / "compile_msl_host", source, mtlb)

    cpp += ["-I", AIR / "include", "-I", AIR / "src", "-I", REPO / "schema/include"]
    sources = sorted((AIR / "src").glob("*.cpp"))
    run("clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", AIR / "include",
        "-c", AIR / "tests/test_x2_85_parser.c", "-o", "parser.o")
    run(*cpp, "-O0", *sources, "parser.o", "-o", "test_x2_85_parser")
    run(out / "test_x2_85_parser")

    cpp += ["-DNDEBUG", "-DNM_AIR_HAS_MESA=1"]
    for base, includes in ((src, ["include", "src", "src/compiler", "src/compiler/nir",
                                 "src/freedreno", "src/freedreno/common", "src/freedreno/ir3"]),
                           (build, ["src", "src/compiler", "src/compiler/nir", "src/freedreno/ir3",
                                    "src/freedreno/isa"])):
        for inc in includes:
            cpp.extend(("-isystem", base / inc))

    def compile_obj(file):
        obj = out / (file.stem + ".o")
        run(*cpp, "-c", file, "-o", obj)
        return obj

    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        objs = list(pool.map(compile_obj, sources))
    binary = out / "test_x2_85_air"
    run(*cpp, AIR / "tests/test_x2_85_air.cpp", *objs, *archives, "-lpthread", "-lz", "-o", binary)
    # Each run starts with an empty cache, so a missing store cannot be masked
    # by a previous execution. Leave shader binaries in the output for inspection.
    with tempfile.TemporaryDirectory(prefix="cold-", dir=out) as cache:
        run(binary, mtlb, cache)


if __name__ == "__main__":
    main()
