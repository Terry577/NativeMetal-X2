#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the CPU-only subset of the upstream ObjC++ driver tests, one process per test.

Use the regular host-mock profile (Adreno 740). This checks regressions in the
shared front end, not X2-85 rendering. Never invoke the unfiltered executable.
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
WORK = ROOT.parent / ".build" / "objc-regression"
OBJC = ROOT / "objc/NativeAdrenoMetalV2"
TEST = OBJC / "tests/nmv2_objc_runtime_test.mm"
EXE = WORK / "nmv2_objc_runtime_test"

# The upstream filter is a substring. Check every name before launching any
# test, and fail closed when new or renamed cases require another review.
CASES = """
test_device_buffer_and_empty_command_buffer
test_base_limits_table
test_framebuffer_read_capability_reported
test_dynamic_attribute_stride_advertised
test_bytes_no_copy_unaligned_and_odd_length
test_tiled_subrect_texture_copy
test_failed_command_buffer_signals_events
test_fragmentless_pipeline_with_color_attachment
test_windowserver_linear_textures_all_geometries
test_protocol_selector_coverage
test_device_capability_answers
test_residency_set_roundtrip
test_protocol_fallback_scalar_only
test_linked_functions_groups_collection_and_dedup
test_preloaded_and_compile_option_libraries_link
test_library_specialized_function_cache
test_bindless_slice_covers_reflected_slots
test_pipeline_reflection_reported
test_imagefilter_compute_pipeline_links_through_driver_library
test_imagefilter_library_spi_fails_cleanly
test_direct_lease_scan_with_unrelated_host_imports
test_submit_and_pipeline_cache_not_blocked_by_shader_compile
test_async_compile_runs_at_caller_qos
test_realtime_executors_keep_queue_semantics
test_buffer_tracking_root_token_nocopy_and_small_slab
test_nonuniform_dispatch_threads_pm4_and_barrier_occupancy
test_bc1_to_bc7_textures_uploads_and_blits
test_cpu_error_preserves_shared_desc_arena
test_r4_purgeable_memory_chrome_and_gl_apis
test_r7_single_sample_and_staging_pool
test_depth_stencil_buffer_texture_copies
test_argument_encoder_tier2_encoding
test_r11b_mtlb_wrap_reflection_and_glir_path
test_r11c_gl_plugin_data_thresholds_and_yflip_viewport_scissor
test_r13_compute_bindless_skip_and_async_gl_commit
test_r14_batched_indexed_draws_did_modify_and_async_gl_flush
test_r15_64b_bindless_local_arena_and_compute_bundle
test_occlusion_query_validation_dedup_batching_and_lazy_scratch
""".split()
EXCLUDED = {
    "test_unified_log_errors_and_unsupported_notes_once": "OSLogStore",
    "test_shared_texture_handle_roundtrip": "MTLCreateSystemDefaultDevice",
    "test_imagefilter_request5_links_ci_kernel_main": "AIR compiler",
    "test_r5_unload_shader_caches_and_iosurface_lru": "global IOSurface",
    "test_r9_air_compiler_idle_teardown": "AIR compiler",
    "test_r11_gl_drawable_vendor_and_spi_surface": "IOSurface",
    "test_r12_vfd_bindless_skip_and_draw_bundle_scissor_clamp": "IOSurface",
    "bench_realtime_waiter_under_cpu_contention": "optional CPU contention benchmark",
}


def build(env):
    # Read source names only. Do not call the upstream main(), which always
    # runs the full suite unless a filter was supplied by the caller.
    pm4 = ROOT / "cpp/pm4-a740"
    names = runpy.run_path(str(ROOT / "tools/run_objc_tests.py"))["PM4_SOURCES"]
    sources = [OBJC / "NativeAdrenoMetalV2.mm", TEST, *(pm4 / f for f in names)]
    sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"],
                                  cwd=WORK, env=env, text=True).strip()
    clang = ["xcrun", "clang++", "-std=c++20", "-isysroot", sdk]
    flags = ["-Wall", "-Wextra", "-Wno-missing-field-initializers", "-Werror",
             "-DNM_V2_HOST_TEST=1", "-DNM_V2_NO_AIR_COMPILER=1",
             f"-I{ROOT / 'schema/include'}", f"-I{pm4 / 'include'}",
             f"-I{pm4 / 'third_party/mesa-registers/generated'}", f"-I{OBJC}"]

    def run(*args):
        subprocess.run(args, check=True, env=env, cwd=WORK)

    def compile_one(src):
        obj = WORK / (src.stem + ".o")
        extra = ["-fobjc-arc", "-Wno-deprecated-declarations"] if src.suffix == ".mm" else []
        run(*clang, *flags, *extra, "-c", src, "-o", obj)
        return obj

    run("cargo", "build", "--offline", "--locked", "--manifest-path", ROOT / "Cargo.toml",
        "-p", "native-metal-v2-ffi", "--features", "host-mock")
    with ThreadPoolExecutor(max_workers=2) as pool:
        objects = list(pool.map(compile_one, sources))
    run(*clang, f"-F{sdk}/System/Library/PrivateFrameworks", *objects,
        WORK / "target/debug/libnative_metal_v2_ffi.a",
        "-framework", "Foundation", "-framework", "Metal", "-framework", "IOSurface",
        "-framework", "IOKit", "-framework", "OSLog", "-Wl,-weak_framework,IOGPU", "-o", EXE)


def check_filters():
    registered = re.findall(r"^\s+NMV2_RUN_TEST\((\w+)", TEST.read_text(), re.M)
    changes = set(registered) ^ (set(CASES) | set(EXCLUDED))
    if changes or len(registered) != len(CASES) + len(EXCLUDED):
        raise SystemExit(f"Review upstream test registrations before running: {changes}")
    # A filter with zero matches still exits successfully. Check the literal
    # generated by NMV2_RUN_TEST(#fn) in the compiled program as well.
    binary = EXE.read_bytes()
    for key in ("NM_V2_HOST_LOCAL_EVENTS", "NM_V2_HOST_MSL_CACHE_DIR", "CLANG_MODULE_CACHE_PATH"):
        if key.encode() + b"\0" not in binary:
            raise SystemExit(f"Missing host isolation option: {key}")
    for name in CASES:
        if [s for s in registered if name in s] != [name] or name.encode() + b"\0" not in binary:
            raise SystemExit(f"Missing or ambiguous compiled test: {name}")


def run_case(name, env):
    log = WORK / (name + ".log")
    if name == "test_r4_purgeable_memory_chrome_and_gl_apis":
        # R4 checks for a reproducible .mtlb path. Keep even that cache local.
        # Since bd92010, releasing volatile backing requires explicit opt-in.
        print("R4 host-mock only: NATIVE_METAL_ENABLE_VOLATILE_PURGE=1", flush=True)
        env = dict(env, NATIVE_METAL_DISABLE_DISK_CACHE="0", NATIVE_METAL_ENABLE_VOLATILE_PURGE="1",
                   NM_V2_HOST_MSL_CACHE_DIR=str(WORK / "cache"))
    try:
        with log.open("wb") as out:
            result = subprocess.run([EXE], cwd=WORK, env=dict(env, NMV2_OBJC_TEST_FILTER=name),
                                    stdout=out, stderr=subprocess.STDOUT, timeout=60)
    except subprocess.TimeoutExpired:
        print(f"TIMEOUT {name} (see {log})", flush=True)
        return False
    text = log.read_text(errors="replace")
    # r11b and r11c have assertions but no per-case PASS line upstream.
    passes = 0 if name.startswith(("test_r11b_", "test_r11c_")) else 1
    if (result.returncode or "SKIP:" in text or "FAIL:" in text or
            text.count("PASS:") != passes or
            "ALL NMV2 OBJC++ HOST RUNTIME TESTS PASSED" not in text):
        print(f"FAIL {name} (rc={result.returncode}, see {log})\n{text[-1024:]}", flush=True)
        return False
    print(f"PASS {name}", flush=True)
    return True


def main():
    if sys.platform != "darwin":
        raise SystemExit("macOS and its host SDK are required")
    for folder in ("tmp", "home", "cache", "modules"):
        (WORK / folder).mkdir(parents=True, exist_ok=True)
    dirs = dict(TMPDIR=str(WORK / "tmp") + "/", XDG_CACHE_HOME=str(WORK / "cache"),
                CLANG_MODULE_CACHE_PATH=str(WORK / "modules"))
    build(dict(os.environ, **dirs, CARGO_HOME=str(WORK.parent / "cargo"),
               CARGO_TARGET_DIR=str(WORK / "target"), CARGO_BUILD_JOBS="2"))
    check_filters()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    # Do not inherit host GPU, debug, trace, cache or driver overrides.
    env = dict(dirs, HOME=str(WORK / "home"), CFFIXED_USER_HOME=str(WORK / "home"),
               NM_V2_HOST_LOCAL_EVENTS="1", NATIVE_METAL_DISABLE_DISK_CACHE="1",
               NATIVE_METAL_CACHE_DIR=str(WORK / "cache"), OS_ACTIVITY_MODE="disable")
    for name, reason in EXCLUDED.items():
        print(f"EXCLUDED {name} ({reason})")
    failed = [case for case in CASES if not run_case(case, env)]
    print(f"ObjC++ host-mock: {len(CASES) - len(failed)} passed, {len(failed)} failed, "
          f"{len(EXCLUDED)} excluded (including benchmark)")
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main())
