# Adreno Gen8 平台边界与 X2-85 首轮提交

源码审阅基于 `UniXNU-iceland@f77b02b` 的 `package/adreno840/`、`UniXNU/drivers/Adreno740@9bf9160` 和 `Surface-X2-Hackintosh@6c5b0e1` 的 `drivers/gpu/`。行号均指这些版本。本文未用真机验证。

**按芯片选编译器和 PM4，按内核服务选提交协议。** X2-85 的 Mesa ID 是 `0x44070031`。该 ID 本身不能证明另一台高通设备也采用 Surface 的队列、进程窗口或缓存语义。适配其他服务时需分别验证 ABI、地址空间、可见性、同步和恢复能力。未知组合拒绝提交。

## 六个 A840 源文件如何对应 X2

`package/build-iceland-adreno840.py` 第 241–285 行校验 gen80200 固件并编译通用 C 组件和板级代码。第 287–312 行复用 Adreno740 的内存、VM、提交、抢占和用户客户端等 12 个 C++ 文件，另编译下列六个文件。第 314–355 行的 IOAccelerator 绑定依赖特定系统 ABI。Surface 的 `firmware.py` 第 17–19 行列出 gen80100。两个平台可复用分层方式，各自保留已有内核初始化和服务发布。

| A840 源文件及关键行 | Surface 对应实现 | 可迁移的检查与差异 |
|---|---|---|
| `NativeAdrenoGpuContext.cpp` 17–80、84–160 | `GpuMemory.h` 393–398，`GpuNative.h` 43–51、297–338，`GpuTrial.h` 1811–1866 | A840 支持启用 TTBR0 切换、独立 ASID 和进程 VM。Surface 在同一图形页表分配应用槽。复用映射、同步、排空后回收的次序。应用槽只防地址冲突，不能当作进程间隔离。 |
| `NativeAdrenoCpInit.cpp` 19–55 | `GpuProtocol.h` 294–299，`GpuTrial.h` 564–593 | 两侧均有 10 字初始化包，先线程控制再 ME_INIT，掩码为 `0x14b`。Surface 已配置 SQE、AQE、环和读指针。初始化和受保护状态只由内核负责，用户 IB 不重放。 |
| `NativeAdrenoIrq.cpp` 46–47、72–117 | `GpuTrial.h` 229–260、1394–1449、1651–1711 | A840 配置 IRQ、清状态并区分 fence、CP、总线、UCHE 等错误。Surface 轮询 BV、BR 与结束写三个序号并检查健康和 MMU 故障。保留首错证据，禁止仅凭写入标志认定成功。 |
| `NativeAdrenoTimer.cpp` 6–17、31–47 | `NativeClient.h` 82–86，`NativeService.h` 214–232、496–500 | A840 用高、低、高三次读取避免计数器翻转。Surface 方法 7 返回主机运行时间纳秒。区分时钟域，勿按 GPU 频率换算或当成 GPU 耗时。 |
| `NativeAdrenoRing.cpp` 180–231、250–280、569–626 | `GpuNative.h` 150–229，`GpuTrial.h` 1598–1623、1733–1760 | 两侧都先同步线程再执行 IB，末尾 BR 等待 BV。A840 可附带换表、抢占与 IRQ。Surface 在判定新上下文时先等上一帧再复位，末尾禁用绘制状态组并另写完成字。外层帧由服务生成，用户 IB 仍须完成自身写回和屏障。 |
| `IcelandGpuPower.cpp` 273–277、550–608、1387–1510、1513–1572 | `SurfaceGPU.cpp` 88–146，`GpuTrial.h` 2014–2029，`X1ECpuMetal.cpp` 98–115、245–276 | A840 用写入测试验证 CP，再连接中断、计时器及服务。Surface 的工作线程与 IOAccelerator 分离。可借鉴先验证独立 BO 写入再渲染，保留现有服务、供电和固件。A840 的 18 MiB GMEM、UBWC 6 和 swizzle 6 不适用于 X2。 |

## Surface 应用客户端的提交条件

1. **辨认服务和芯片。** 在已有桌面会话识别唯一带 `SurfaceNativeRoute=1/2` 的 IOAccelerator，走 `0x4147` 的 NTNL 内联隧道。WindowServer 已占桌面席位且 24 个应用槽有空位才可连接。只存在 `SurfaceMetalABI` 时普通应用没有该通道。核对方法 1 的 ABI 2、方法 15 的精确芯片和 GMEM、方法 8 的零故障。连接成功本身不能证明 GPU 已就绪。见 `NativeClient.h` 116–176、219–240，`MetalBridge.h` 371，`NativeService.h` 306–333、502–509。
2. **核对几何和布局。** `GpuTrial.h` 2023–2025 读取切片掩码，结合固定族值计算几何 ID。仓库根目录的 `platform/acpi/AdrenoProbe.h` 147–155 明确它是派生值。预期 `M7 power` 中 `slices=7 chip=44060030 gmem=16515072`。ABI 未暴露原始芯片寄存器值，记作不可用。X2 为 3 切片、6 CCU、15.75 MiB GMEM，颜色和深度偏移分别为 `0xdb0000`、`0xc90000`。内核报告最高 bank 位 16、UBWC 5、swizzle 0。首轮只使用线性自有 BO。见 `GpuBlit.h` 41–49，`MetalBridge.h` 320–328，`GpuDriver.h` 1009–1013。
3. **检查每个地址。** 方法 1 仍报 32/36 位，实际图形 T0SZ 为 25，即 39 位，GMU 才保持 32 位。方法 15 给出 4 GiB 起、每槽 2 GiB 的应用窗口。所有指针、IB 和重定位保留高位。每个 BO 以 4 KiB 对齐，单个最多 256 MiB，每连接最多 2048 个。只映射读或读写，核对返回 IOVA。CPU 视图使用写合并，提交前和等待成功后执行内存屏障。见 `NativeService.h` 24–38、334–348、380–418，`NativeClient.h` 13–30、244–259。
4. **验证 IB 和依赖。** 方法 11 返回逻辑队列 1，方法 5 要求线上队列 0。保持 reserved 为 0，内嵌等待字段没有执行路径，依赖必须先用方法 6 满足。一次 1–128 个 IB，每个 1–`0xfffff` 个 32 位字，地址和长度均按 4 字节对齐。服务只验证入口范围与映射，提交方应检查嵌套 IB、资源范围和读写权限，限用受控工作负载。见 `NativeService.h` 423–439、510–515，`GpuTrial.h` 1733–1740。
5. **以完成和回读为准。** 每应用最多 2 个在途帧，所有应用合计 3 个。序号全局递增，其他应用可能插入。方法 6 单次最多 100 ms，超时只在原预算内继续等待同一 fence。非扫描帧约 4 秒无进展会触发服务故障。遇到提交结果不确定或故障，停止新提交，不提前复用映射，不重发原 IB。核对状态、BO 内容和边界哨兵，再验证离屏像素。见 `NativeService.h` 174–192、214–267，`GpuTrial.h` 1572–1573、1651–1711。

如有同会话的内核日志，已完成首次映射后可核对 `M7 kmd` 默认 `stages=1150`（`0x47e`）、`parts=15`、`miss=0`、`fail=0`。阶段 10 设置布局，阶段 7 跳过，11 为实验项。寄存器回读不符会计入 miss，方法 8 未返回该计数。应用提交和完成数看 `M7 task` 或 `M7 tasks`，`M7 kmd` 的提交计数只统计桌面。见 `GpuNative.h` 93–135，`GpuTrial.h` 1454–1517、1689–1701、1755–1757，`GpuDriver.h` 297–319、381–412。主机替身 `native/kmd_host.cpp` 312–375 仅模拟有限的单字操作，无法验证真实缓存、着色器执行和像素结果。
