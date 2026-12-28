# NativeMetal X2-85 开发进度

当前分支 `surface/x2-85-bringup` 基于 `5620c196`。按后续指示，只向 fork 的实验分支推送，保留 main。仅用工作目录里的独立产物，Surface 及其他参考仓库只读。所有 Surface 验证均未执行。

| 阶段 | 主机状态 | 下一步 |
| --- | --- | --- |
| M0 | 已复现原版失败，公开 Mesa 兼容对照通过 | 原样构建仍需缺失的可选 NIR 优化和原附件 |
| M1 | 主机编译及插件加载通过 | Surface 真实芯片信息与服务连接待验 |
| M2 | 主机协议、哨兵与故障测试通过 | 真实 GPU 写入、等待与回收待验 |
| M3 | 线性 SYSMEM 主机矩阵和离线回放通过 | 真机原生与 Turnip 对照、GPU 像素及内核状态待验 |

## M0 复现

- 在工作目录根部的 `sources.lock.json` 记录原始版本。Surface 为 `6c5b0e19`，iceland 为 `f77b02bb`，UniXNU 为 `45d3308c`。首次实验只构建 arm64 普通进程。arm64e 的系统插件切换不在本轮。
- 主机 macOS 27.2.1 (26B131) arm64，Xcode 27.2 27B52，Rust 1.91.1，Python 3.14。局部环境在工作目录根的 `.build/`，原始日志在 `.build/logs/`。
- Mesa `85fda3b36405` 原树与锁定清单一致。在独立副本上顺序应用 UniXNU 清单中的 39 项补丁，构建 14 个编译器静态库（509 步）。`tools/verify_mesa_pin.py` 逐字节验证 11 个生成头。只链接编译库。
- 原版 Rust schema、metal-plan、backend-xnu-adreno 73 项通过。全工作区 host-mock 构建缺两个符号，7 个 E0425，见 base-rust.log。实验分支从 fork 的 `6e484f52` 仅移入缺失的时间戳写入和冻结批次读取函数，原断言保留。6 项既有 FFI 断言失败见 base-host.log。回环分帧测试单独执行通过。
- `tools/x2/build.py --reference` 编译未改动的 NativeMetal-A840，ir3_pipeline.cpp 第 498 行调用公开依赖中没有的 nir_lower_small_const_arrays，见 reference-build.log。原版 PM4 回归在 WFI 和 SDS 计数处失败。未宣称原版通过。
- 配套原版 x285_host_probe.py 未提供。工作区内另建同用途探针，在原版服务上重现队列冲突。主机模拟不能证明真实 GPU 像素、同步或稳定性。

主机探针实跑通过（baseline-probe.log）。同一映射和 IB 下，队列 1 被原版 Submit 拒绝，队列 0 接受，显式 wait 完成。应用 VA 从 4 GiB 起。直接调用 Mesa 的 fd6_calc_gmem_cache_offsets 得到 X2 颜色 0xdb0000、深度 0xc90000、分块上限 0xd8c000。原版 A840 对应 0xff0000、0xed0000、0xfcc000。此为独立复现，不是原附件的输出。

从 NativeMetal-X2 目录按顺序运行下列命令。所有输出都在相邻的 .build 目录中。

```sh
python3.14 tools/x2/prepare.py
python3.14 tools/x2/x285_host_probe.py
python3.14 tools/x2/build.py --reference
```

## M1 设备、编译器与加载

- X2-85 使用独立的精确芯片 ID。740、750、840 的设备行为保留。通用驱动不以某款计算机名称判断 GPU，特定设备的服务选择在测试工具中完成。
- Mesa 实际查表为 `0xffff44070031`，Gen8 Gen2，6 CCU、3 slices。公开 Mesa 不含一加分支引用的私有 NIR 优化，编译期探测后使用既有的间接数组降低路径。没有替换芯片或改用其他渲染器。
- 真实 AIR 2.9 两阶段 × 两组函数常量 × 四种芯片，16 次 IR3 冷编译、热缓存逐字节比较及错误目标拒绝通过，ASan/UBSan 复测通过。C11 无 Mesa 负例、缺失常量、未知 ID、跨芯片链接负例均执行。见 m1-air-verified.log、m1-air-sanitized.log、m1-schema.log。
- arm64 独立 bundle 编译、签名、依赖检查及加载通过。类名为 AdrenoX285MetalDevice。主机替身设备查询返回 0x44070031，VA 从 4 GiB 开始，打开和关闭各一次，未提交任务。该次集成使用正在开发的 M2/M3 工作树，见 m1-adreno.log 与 m1-device.log。原始硬件 ID 在服务 ABI 中不可见，真机需另行比对。
- Xcode 缺少独立 metal 工具。已在主机经系统 MTLCompiler 生成测试库，不要求安装额外系统组件。所有新增工具按独立进程调用，未替换注册插件。

```sh
python3.14 cpp/air-to-nir/tools/test_x2_85_air.py --msl-compiler in-process --mesa-src ../.build/mesa-src --mesa-build ../.build/mesa-host --out ../.build/air-tests
python3.14 tools/x2/build.py
../.build/surface/x2-inspect --load
```

### 回归修复

已定位 M0 的 6 项历史 FFI 失败。仅 740/750 使用已验证的导入种子去重，840 和 X2 仍保守处理。恢复压缩块行跨度和视图边界检查。对照 86e2e33 的硬件标记，校验整个非空 UBWC 标志平面为 0x1f。原 heap 测试的 65536 字节仅够像素，按现有接口精确检查规划失败及空令牌，并增测完整大小的分配和释放。显式测试非一致性映射，保留一致性场景。修复前所有失败原文在 base-host.log，复测 ffi-integrated.log 为 39/39。未启用 X2 压缩路径。

## M2 平台传输与显式等待

- 通过独立的 XnuAdrenoProfile 显式选择平台。即使 GPU 为 X2-85，标准 ABI 也保留原队列。只有选定 Surface 应用客户端时才转换提交头。保留逻辑队列 1，普通和预备提交写入队列 0，先用方法 6 满足依赖。禁止未通告的提交扩展。见 [平台对应与六个 A840 实现](docs/adreno-platform.md)。
- 31 项后端单元测试通过。原版服务的拒绝连接、错误队列及正常队列对照均符合预期。应用槽 1、24、2 各 100 次交替普通与预备提交，使用独立 4 KiB BO，仅写中间 256 B，图样、两端哨兵、资源回收均通过。第一组检查捕获的 6400 次写入，另两组追踪在途 IB，第三组设置 120 ms 模拟延迟覆盖等待分片。日志为 m2-status.log 及 m2-host*.log。原始轮询现在也校验 GET_STATUS 恰为 16 字节，短回复、越长和错误都拒绝。方法 8 不能证明内核已回收所有映射，仍需检查同会话任务日志。以上是主机模拟，GPU 实测仍待完成。
- 测试命令为 `python3.14 rust/backend-xnu-adreno/tests/run_surface_host.py`。只构建并运行主机替身，输出 arm64 真机工具至相邻 .build/surface。先用独立 x2-inspect 检查服务，再运行 surface_bo。失败时保留日志并停止，不重发结果未知的提交。

## 共用前端回归

- 从 6e484f52 恢复 9 个仅限 NM_V2_HOST_TEST 的测试符号和 AIR 反射类型声明。原测试的能力值按同一版本的 6 项精确断言校验。工作集根据物理内存精确计算。按 1f675f9 显式测试 1x 模式、关闭开关和默认 4x 模式。65b072c 已允许直传的子区域另加同一资源内不重叠的复制，继续要求两个中转分配都回池并复用。
- python3.14 tools/x2/test_objc_host.py 使用 740 模拟后端，严格编译、链接，38 个用例连续三轮全部通过。事件仅用进程内部实现，R4 显式启用可清理内存。原失败及复测在 .build/objc-regression。跳过系统日志、真机句柄、IOSurface、两个另需 AIR 编译器的用例及压力基准。Rust host-mock FFI 构建仍有 20 个警告。
- Rust 工作区 host-mock 130 项非联网用例通过，另外 3 项本机回环测试复测通过。未提供两套上游 740 参考像素及跟踪数据，明确过滤对应测试。可用 NM_CFFDUMP 指定工作区内的外部解码器，此次没有该工具，只校验 Frame2 命令生成。日志 m3-rust-local.log、m3-loopback.log。

## M3 离屏实验

- 设备入口协议放在 objc/NativeAdrenoMetalV2/NativeMetalX285.h。调用方提供设备服务并指定传输模式。公共设备层没有按机型选服务的逻辑。测试启用仅限普通进程。未知芯片、非线性附件、非 RGBA8/BGRA8、MSAA、UBWC、GMEM 绘制、计算分派、跳过着色器的调试选项都拒绝。X2 不报告虚构的 8 核。
- Rust 规划器和 PM4 编码器按已知型号与容量分别计算 Gen8 布局。独立检查每个 IB 的 CCU/VPC、地址和包，按 A8XX XML 复核 800 个允许的寄存器字。仅覆盖实验子集，不作为任意命令的安全验证器。
- 公开 Mesa 的 A840 对照已另行构建。仅在 .build/base-compat-obj 内的临时 ir3_pipeline.cpp 为缺失的可选优化加入编译期判断。构建和签名验证通过，日志 reference-compat.log。原始构建失败记录仍有效。
- 真实编译路径的 2 项 ObjC 测试又分别跑了三轮，确认 AIR 编译器回收重建及进程内 MTLCompiler 请求 13、5 的编译链接。共 40 项通过，剩 5 项系统集成检查和 1 项可选 CPU 争用基准未运行。
- 首轮完整主机记录见 m3-final-matrix.log。48 组、4800 帧、5600 次完成、6400 个 SYSMEM 通道，抽取 768 批逐字重编码，另核查 1344 次绘制状态。主机不光栅化，未进行 GPU 像素、真机 fence 或桌面检查。

## 本轮交付与恢复点

| 提交 | 作用 |
| --- | --- |
| 4f3edec | M0 主机基线、探针与初始修复 |
| d546c94、80a214a | M1 精确芯片、实际编译、独立设备与 FFI 回归 |
| 236b845、3af97ee | M2 显式传输协议、BO 和状态长度检查 |
| 1a41fb4、67dbaad | M3 共用前端回归、Gen8 PM4、绘制与捕获验证 |

- 最终主机日志在工作区 .build/logs/x2-verified.log、.build/logs/checks-y_s4jba5/。矩阵为 .build/m3-runs/tmpxf_0dthv/，诊断为 .build/bo-audit/tmp5g0nioqo/。首轮集成因 Rust 专用 NM_CFFDUMP 泄入打包检查而按预期拒绝，已将变量限制在 Rust 子进程，全部重跑通过。高地址应用槽另测 8 批，连同 768 批矩阵共回放 776 批，逐字一致。
- 常规服务未修改。单独诊断副本仅把 RD 导出上限从 2 MiB 调到 4 MiB，检查 24 组顶点、18 组颜色、6 次采样和 2 组纹理上传。先检查原始文件 SHA，再对照原服务 texture 两帧共同区域。此副本不进入真机包。
- Xcode 下载 Metal Toolchain 27B47 时自动写入系统 MobileAsset 缓存并导出到 .build。未挂载、安装或替换系统工具链。实际构建用进程内 MTLCompiler。
- 继续工作先读 [报告](docs/x2-report.md)、[48 组结果](docs/x2-host-results.json) 与 [首轮步骤](docs/x2-first-run.md)。复跑命令为下列两行。第一个命令中的路径仅指本次本地诊断录制。新环境改用 --bo-capture。第二个命令要求已有对应提交的干净源码和已验证产物。

```sh
python3.14 tools/x2/verify.py --platform-host --verify-bo ../.build/bo-audit/tmp5g0nioqo
python3.14 tools/x2/package.py
```

- 下一步仅在目标设备上手动按 --check、--probe、--bo、--smoke、--full 顺序逐项放行。保留当前 Turnip 桌面。真实原始芯片 ID 的来源、GPU 可见性、栅栏、像素、内核回收和稳定性仍为待验项。失败时保留第一现场，停止新提交。
