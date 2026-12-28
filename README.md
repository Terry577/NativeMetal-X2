# NativeMetal · Qualcomm Adreno X2-85

实验分支提供 macOS arm64 普通进程中的原生 Metal 离屏路径。主机回归已经覆盖 M0–M3。GPU 像素、真实缓存可见性、fence 和系统稳定性仍待真机验证。保留系统的默认 Metal 驱动及桌面插件。

- **GPU** 按精确芯片 ID 选择 AIR → NIR → IR3 编译目标、描述符和 Gen8 命令。X2-85 为 `0x44070031`，与 740、750、840 的缓存分开。首轮支持 1×、线性、RGBA8/BGRA8、SYSMEM 离屏绘制。
- **平台** 由调用方传入 IOService 和提交协议。标准 NativeAdrenoABI 与应用通道分别选择。模型名称、屏幕尺寸、桌面路由不决定 GPU 的 ISA。见 [Objective-C 入口](objc/NativeAdrenoMetalV2/NativeMetalX285.h) 及 [平台分析](docs/adreno-platform.md)。
- **验证** 真实前端产生提交数据，主机替身核验 ABI 和资源。原生测试进程拒绝加载 Vulkan 和软件 ICD。Turnip 和 CPU 期望值各在独立进程中处理。[开发报告](docs/x2-report.md) · [进度与阻塞](PROGRESS.md) · [首轮真机步骤](docs/x2-first-run.md)

## 从源码验证

在独立工作区内并列放置本仓库、`mesa`、`UniXNU` 和其 `drivers/Adreno740` 子模块。版本见 [输入清单](manifests/x2_85_sources.json)。使用 arm64 macOS 27.2、Xcode 27.2、Rust 1.91 和 Python 3.14。所有产物写入相邻的 `.build`。首次准备会下载缺失的 Python 依赖及 Bison。

```sh
python3.14 tools/x2/prepare.py
python3.14 tools/x2/verify.py
```

只编译插件和独立工具可在准备完成后运行 `python3.14 tools/x2/build.py`。选用应用协议的主机集成测试还需要清单中的 `NativeMetal-A840` 和 `Surface-X2-Hackintosh` 参考树，仅作为测试输入。

```sh
python3.14 tools/x2/verify.py --platform-host --bo-capture
python3.14 tools/x2/package.py
```

第二组命令同样不访问真机。生成的 ZIP 用于本地传送，包含带签名的 bundle、测试工具、着色器和逐步指南。分支历史名称只标识首个测试平台。独立 bundle 不能安装为桌面驱动。

---

## 上游 NativeMetal 740 说明

以下是上游驱动的历史说明。740 的显示、内核和扩展能力不属于本分支的 X2-85 验收范围。

Standalone native **Metal → Adreno 740** GPU driver for Xiaomi Pad 6S Pro (`sheng`, Qualcomm SM8550, Adreno 740 `chip_id = 0x43050a01`, `3048×2032 @ 120 Hz`) running macOS on UniXNU — with **zero** `metal2vulkan`, Vulkan/Turnip runtime, or `libLLVM` dependency.

## Architecture

```
macOS Metal API (WindowServer / QuartzCore / RenderBox / CoreImage / MPS / Apps)
        │
        ▼
objc/NativeAdrenoMetalV2/        arm64e Objective-C++ Metal frontend bundle (+ PAC trampoline)
        │
        ├──► cpp/air-to-nir/     Direct Apple AIR 2.9 → Mesa NIR → Adreno 740 IR3 compiler + atomic Format-v3 disk cache
        │
        ▼
rust/native-metal-v2-ffi/        Checked C ABI bridge (offset-based batch serialization, zero raw pointers)
        │
        ▼
rust/metal-plan/                 Platform-agnostic render-pass / GMEM / UBWC4 / hazard / residency / fence planner
        │
        ├──► cpp/pm4-a740/       Adreno 740 PM4 command-stream emitter (pinned upstream Mesa XML register headers)
        │
        ├──► rust/backend-xnu-adreno/   macOS/XNU NativeAdrenoABI v2 (`AGXAccelerator`) + `GopFramebuffer` scanout backend
        └──► rust/backend-linux-msm/    Linux `/dev/dri/renderD128` (`drm/msm`) hardware test backend
```

## Repository Layout

- `schema/`: Cross-language binary contracts (`command_batch.schema`, `resource_contract.schema`, `fence_contract.schema`, `rpc_protocol.schema`) and verified C/C++ + Rust ABI headers.
- `manifests/`: Reproducible hardware, register, and Mesa pin manifests (`mesa_pin.json`, `xnu_mesa_audit.json`, `rd_170_manifest.json`).
- `rust/metal-plan/`: Platform-agnostic Metal execution planner, `O(1)` hazard tracker, aliasing domains, GMEM tile planner, and fence/retirement state machine.
- `rust/native-metal-v2-ffi/`: FFI glue between the macOS Metal bundle, `metal-plan`, `pm4-a740`, and `backend-xnu-adreno`.
- `rust/backend-xnu-adreno/`: XNU `NativeAdrenoABI v2` kernel transport and `GopFramebuffer` presentation backend.
- `rust/backend-linux-msm/`: Linux `drm/msm` ioctl backend plus `devfreq`/OPP/thermal/performance-counter readers for direct silicon verification.
- `rust/runner-tablet/`: Static `musl` BusyBox executor (`pm4-runner`) for live Adreno 740 hardware tests.
- `rust/harness-host/`: Host-side hardware regression and microbenchmark harness (`smoke-3d`, `smoke-frame2`, GMEM/FP16 probes).
- `cpp/pm4-a740/`: Adreno 740 PM4 emitter (Sysmem, GMEM, UBWC4, MSAA 4×, multi-MRT, indirect draws, primitive restart, per-tile state management) using pinned upstream Mesa headers (`85fda3b36405`).
- `cpp/air-to-nir/`: Direct Apple AIR bitcode → Mesa NIR → Adreno 740 IR3 compiler (`air-to-nir-v9`), stitching graph lowering, and atomic POSIX disk cache.
- `cpp/compiler-shim/`: Thin C ABI shader compilation shim.
- `objc/NativeAdrenoMetalV2/`: macOS `arm64e` Metal bundle (`MTLDevice`, queues, command buffers, render/compute/blit encoders, `IOSurface` import + 32B-pitch GPU shadow backing, `RustPacBoundary.c`).
- `linux-busybox/`: Minimal BusyBox initramfs and scripts for RAM-only live Linux `drm/msm` silicon testing.
- `tools/`: Offline ABI/schema checkers, C++ ASan/UBSan + Mesa `cffdump` runners, and Rust↔C++ end-to-end verification scripts.

## Offline Verification

```bash
python3 tools/verify_schemas.py
python3 tools/run_cpp_tests.py
RUSTFLAGS="-D warnings" cargo test --workspace
python3 tools/verify_rust_cpp_e2e.py
python3 cpp/air-to-nir/tools/run_air_tests.py
python3 tools/run_objc_tests.py   # macOS only: ObjC++ runtime against the host-mock FFI
```

## Design Principles

1. **Zero translation runtime**: No `metal2vulkan`, Vulkan ICD/Turnip runtime, or `libLLVM` in any runtime crate, library, or macOS bundle.
2. **Checked cross-language boundaries**: No raw pointers across Rust ↔ C++ or Host ↔ Tablet boundaries; all batch/resource/fence tables use checked relative offsets and generation-tagged GPU addresses.
3. **Hardware-first verification**: Register layouts are pinned directly to upstream Mesa Adreno XML and validated via Mesa `cffdump`, live Linux `drm/msm` silicon regressions, and macOS desktop runs on `sheng`.
