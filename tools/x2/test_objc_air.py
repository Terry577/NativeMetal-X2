#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the two upstream AIR-only ObjC++ tests with the host-mock transport.

Run tools/x2/build.py first to produce the shared AIR objects and local Mesa
archives. The test frontend and Rust transport use the upstream Adreno 740
host profile. Neither test requires a GPU, plugin installation or XPC.
"""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import resource
import runpy
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT.parent / ".build"
WORK = OUT / "objc-regression/air"
OBJC = ROOT / "objc/NativeAdrenoMetalV2"
TEST = OBJC / "tests/nmv2_objc_runtime_test.mm"
EXE = WORK / "nmv2_objc_air_test"
CASES = {
    "test_r9_air_compiler_idle_teardown": ("PASS: test_r9_air_compiler_idle_teardown",),
    "test_imagefilter_request5_links_ci_kernel_main": (
        "MTLCompiler init path=", "newLibraryWithCIFilters called count=2",
        "PASS: image-filter request 5 links ciKernelMain from this driver's functions",
    ),
}


def build(env):
    upstream = runpy.run_path(str(ROOT / "tools/run_objc_tests.py"))
    pm = ROOT / "cpp/pm4-a740"
    air = ROOT / "cpp/air-to-nir"
    air_objects = []
    for src in sorted((air / "src").glob("*.cpp")):
        obj = OUT / "x2-obj" / (src.name + ".o")
        if not obj.is_file() or obj.stat().st_mtime_ns < src.stat().st_mtime_ns:
            raise SystemExit(f"Run tools/x2/build.py first (missing or stale {obj.name})")
        air_objects.append(obj)
    mesa = [OUT / "mesa-host" / lib for lib in (*upstream["MESA_LIBS"],
            "src/freedreno/fdl/libfreedreno_layout.a", "src/compiler/spirv/libvtn.a",
            "src/util/libxmlconfig.a")]
    if not air_objects or not all(lib.is_file() for lib in mesa):
        raise SystemExit("Missing AIR or Mesa artifacts. Run tools/x2/prepare.py and tools/x2/build.py")
    sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"],
                                  cwd=WORK, env=env, text=True).strip()
    clang = ["xcrun", "clang++", "-arch", "arm64", "-mmacosx-version-min=27.2",
             "-std=c++20", "-isysroot", sdk]

    def run(*args):
        subprocess.run(args, check=True, cwd=WORK, env=env)

    def compile_one(src):
        obj = WORK / (src.name + ".o")
        objc = ["-fobjc-arc", "-Wno-deprecated-declarations"] if src.suffix == ".mm" else []
        run(*clang, "-Werror", "-Wall", "-Wextra", "-Wno-missing-field-initializers",
            "-DNM_V2_HOST_TEST=1", "-I", ROOT / "schema/include", "-I", pm / "include",
            "-I", pm / "third_party/mesa-registers/generated", "-I", OBJC, "-I", air / "include",
            *objc, "-c", src, "-o", obj)
        return obj

    run("cargo", "build", "--offline", "--locked", "--manifest-path", ROOT / "Cargo.toml",
        "-p", "native-metal-v2-ffi", "--features", "host-mock")
    sources = [OBJC / "NativeAdrenoMetalV2.mm", TEST, *(pm / name for name in upstream["PM4_SOURCES"])]
    with ThreadPoolExecutor(max_workers=2) as pool:
        objects = list(pool.map(compile_one, sources))
    run(*clang, f"-F{sdk}/System/Library/PrivateFrameworks", *objects, *air_objects,
        WORK / "target/debug/libnative_metal_v2_ffi.a", *mesa, "-lz", "-framework", "Foundation",
        "-framework", "Metal", "-framework", "IOSurface", "-framework", "IOKit", "-framework", "OSLog",
        "-Wl,-weak_framework,IOGPU", "-o", EXE)


def run_case(name, env):
    log = WORK / (name + ".log")
    try:
        with log.open("wb") as out:
            result = subprocess.run([EXE], env=dict(env, NMV2_OBJC_TEST_FILTER=name),
                                    cwd=WORK, stdout=out, stderr=subprocess.STDOUT, timeout=60)
    except subprocess.TimeoutExpired:
        print(f"TIMEOUT {name} (see {log})", flush=True)
        return False
    text = log.read_text(errors="replace")
    # The upstream image-filter test prints SKIP and exits 0 if no MSL
    # compiler is available. Require the real compile and link in this suite.
    if (result.returncode or "SKIP:" in text or "FAIL:" in text or text.count("PASS:") != 1 or
            "ALL NMV2 OBJC++ HOST RUNTIME TESTS PASSED" not in text or
            not all(marker in text for marker in CASES[name])):
        print(f"FAIL {name} (rc={result.returncode}, see {log})\n{text[-1536:]}", flush=True)
        return False
    print(f"PASS {name}", flush=True)
    return True


def main():
    if sys.platform != "darwin":
        raise SystemExit("An arm64 macOS host and SDK are required")
    for folder in ("tmp", "home", "cache", "modules"):
        (WORK / folder).mkdir(parents=True, exist_ok=True)
    dirs = dict(TMPDIR=str(WORK / "tmp") + "/", XDG_CACHE_HOME=str(WORK / "cache"),
                CLANG_MODULE_CACHE_PATH=str(WORK / "modules"), CFFIXED_USER_HOME=str(WORK / "home"))
    build(dict(os.environ, **dirs, CARGO_HOME=str(OUT / "cargo"),
               CARGO_TARGET_DIR=str(WORK / "target"), CARGO_BUILD_JOBS="2"))
    registered = re.findall(r"^\s+NMV2_RUN_TEST\((\w+)", TEST.read_text(), re.M)
    binary = EXE.read_bytes()
    for name in CASES:
        if [c for c in registered if name in c] != [name] or name.encode() + b"\0" not in binary:
            raise SystemExit(f"Missing or ambiguous AIR test: {name}")
    for option in ("NM_V2_HOST_LOCAL_COMPILER", "CLANG_MODULE_CACHE_PATH"):
        if option.encode() + b"\0" not in binary:
            raise SystemExit(f"Missing host isolation option: {option}")
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    env = dict(dirs, HOME=str(WORK / "home"),
               NATIVE_METAL_DISABLE_DISK_CACHE="1", MESA_SHADER_CACHE_DISABLE="true",
               NM_V2_HOST_LOCAL_COMPILER="1", NATIVE_METAL_COMPILER_WORKERS="2",
               NM_V2_HOST_LOCAL_EVENTS="1", OS_ACTIVITY_MODE="disable")
    failed = [name for name in CASES if not run_case(name, env)]
    print(f"ObjC++ AIR host-mock: {len(CASES) - len(failed)} passed, {len(failed)} failed")
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main())
