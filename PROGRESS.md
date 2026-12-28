# NativeMetal X2-85 开发进度

当前分支 `surface/x2-85-bringup` 基于 `5620c196`。保留 fork 的 `main`，不向远程推送。仅用工作目录里的独立产物，Surface 及其他参考仓库只读。所有 Surface 验证均未执行。

| 阶段 | 主机状态 | 下一步 |
| --- | --- | --- |
| M0 | 原版基线已复现，完整 A840 构建阻塞 | 确认公开 Mesa 的 IR3 接口，保留失败记录 |
| M1 | 开发中 | 真实 AIR 与冷、热缓存，独立进程加载 |
| M2 | 开发中 | 普通和预备提交、显式等待与哨兵 |
| M3 | 开发中 | 布局、实际命令流和动态像素测试程序 |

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
