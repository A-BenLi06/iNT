# Phase 5 交接记录 2（根因诊断与下一步）

更新于 2026-12-19 20:22。承接[第一份交接记录](phase5-handoff.md)。按用户要求已停止 `/goal` 自动续跑，**Phase 5 尚未完成**。本轮已完成对 `frame74.log` 与 macOS 27.3（26C62）共享缓存的四路并行深挖，排除了大部分非根因分支，将登录界面黑屏精准收窄到 **SkyLight `SLSTxn #2`（CA 内嵌窗口事务）与 Window 7 可见性/几何门控**，同时定位并部分修复了底层 Mach IPC 缺陷。

---

## 一、核心根因结论

### 1. 为什么登录界面始终纯黑（主根因定位）

综合对 `frame74.log` 与 26C62 `SkyLight`（`0x1826b1000`）、`QuartzCore`（`0x18decd000`）、`LoginUIKit`（`0x20b5a6000`）、`loginwindow.bundle` 的反汇编与日志对照，完整调用链如下：

1. **客户端（`loginwindow` → `authd` → `SecurityAgent`）已经正常走完登录 UI 创建与显示流程**：
   - `authd`（PID 149）依次跑完 `builtin:prelogin`、`builtin:policy-banner` 并调用 `loginwindow:login`（L30414），之后阻塞在 `dispatch_semaphore_wait` 等用户认证；`loginwindow`（PID 129）线程 5 阻塞在 `AuthorizationCopyRights` 等认证结果，均属正常。
   - `SecurityAgent`（PID 152）创建了 Window 7（`30263 __XCreateWindow`，初始区域为 `CoreGraphics!_the_empty_shape` `[0x80000000, 2, 0x7fffffff]`，属正常初始化）、绑定了 Window 7 专属 `CAContext` `0x014c1b9b`（`30264 __XSetWindowLayerContext`），设置了 `960×540` 约束（`30407 __XPackagesSetWindowConstraints`，即 `1920×1080 @ 2x`），并经 `distnoted` 发出了 `com.apple.SecurityAgent.consoleLogin.UIShown`（L33707，只有 `NSWindowDidBecomeKeyNotification` / `NSWindowDidOrderOnScreenNotification` 触发后才会发送），随后进入 `NSApplicationMain` 事件循环。
2. **26C62 中窗口形状、层级与排序不走独立 MIG，而是内嵌在 CA 提交中**：
   - `frame74.log` 中没有任何独立 `30010`（`OrderWindow`）、`30242`（`ShapeWindow`）、`30012`（`SetWindowLevel`）调用。
   - 唯一一次 `30429`（`__XTransactionCommitAsync`，`tx_id=1`，L31183，19 字节）已按 `PKGTransactionOpcodeInfos`（`0x1e2252c10`）逐字节解码：仅包含 `0x76 SetWindowTags`（`wid=7, tags=0x00800000_00000400`，不含 bit 30）与 `0x54 SetSurfaceLayerBackingOptions`，对应 `-[LUI2Window _commonInit]`，**没有设置尺寸，也没有 OrderWindow**。
   - 26C62 的 AppKit（`_NSCGSTransactionRunPreCommitActions_`）将 `SetWindowTags`（含 bit 30 `kCGSPermittedBeforeLoginTagBit`）、`SetWindowShape(960×540)`、`SetWindowLevel(-1)` 与 `OrderWindow(7)` 全部打包成 `@{@"SLSTxn": CFData, @"SLSTxnID": @(tx_id), @"SLSSID": @(sid)}` 负载，通过 `sls_transaction_commit_ca`（`0x18276a1fc`）发往进程级 **fencing `CAContext`**（`oid=180716`，SA `0x6303`）。
   - 因为 `SLSTransactionPostCommit` 无条件为每笔事务发 `30568`（`__XSetTransactionCompletion`），而整轮仅出现 `seed=1, 2, 3`，**Window 7 的所有形状与上屏操作必然落在 `SLSTxn #2`（L33455，发往 `oid=180716` 的 384B `40002`）中**。
3. **关键事实：`WindowServer` 收到了所有 CA 提交，也执行了 409 次强制 GPU 重合成，但 Window 7 始终不在可见窗口集合中**：
   - WindowServer 的 CA 服务端线程（`CA::Render::Server::server_thread`，tid 7）完整取出了 SecurityAgent 的全部 29 条 CA 消息（含 `40002`/`40003`/`40004`、`40209 → 40309 → 'rlfg'`），并触发了全部 3 次 `30568` 完成回执（`seed=2, 3` 仅能由 `PKGTransactionDecodeCAPayload` `0x182a82d00` 触发）。
   - 然而，Window 7 绑定上下文 `0x014c1b9b`（`oid=187596`）上的 4 次大提交（L33535 `14,196B`、L33772 `9,740B`、L33822 `8,860B`、L45487 `9,348B`）**一次也没有触发 RGFX 渲染**；而且在 L46005 显示窗口关闭导致 `SwapEnd` 失败、WindowServer 连续执行 **409 次强制 GPU 合成（`seq=7..415`）** 期间，WindowServer 未创建任何新 `IOSurface`（全轮始终停留在 6 个）或 Metal 纹理/管线，输出的 409 帧依然全部纯黑。
   - 对 `SkyLight` 反汇编查明了**静默吞错机制**：
     - **`PKGTransactionCommit`（`0x182a8266c`）与 `_PKGTransactionDecodeCAPayload`（`0x182a82d00`）**：即便 `SLSTxn` 为空、解码遇到非法 opcode 中止、或单个 handler 内部权限/门控失败，仍然会调用 `SLSeedResolverBase::markSeed(tx_id)` 完成 `30568`！因此 `seed=2/3` 完成**不能**证明里面的 `SetWindowShape`/`OrderWindow` 成功执行。
     - **登录前标签门控（`CGXOrderWindowListSpaceSwitchOptions` `0x182a26904..0x182a26bd8`）**：在 `[session+0x48] & 1 == 0`（登录前会话）时，若窗口未先设置 **bit 30（`kCGSPermittedBeforeLoginTagBit = 0x40000000`）**，`OrderWindow` 会以 `0x3f2` 静默拒绝（`PKGTransactionOrderWindow` 仍返回 `true`），窗口不会加入可见窗口数组。
     - **几何/显示交集门控（`CGXWindow::intersecting_displays` `0x182a225f8` 与 `WS::Updater::prepare_coreanimation` `0x1827b441c`）**：若 Window 7 仍保持空区域 `_the_empty_shape` 或坐标与显示区域不相交，`_WSScheduleUpdateForCAContextChange` 不会调度渲染，且 `prepare_coreanimation` 跳过该窗口。
     - **待一步实测确认的二选一分叉**：只需抓到 `SLSTxn #2`（384B `40002`）与 Window 7 首笔 `40003` OOL 提交的原始字节，即可立刻判定究竟是（A）`SLSTxn #2` 缺/错 bit 30、shape 或 order opcode，还是（B）`SLSTxn #2` 正常但被 WindowServer 门控拒绝，抑或（C）`40003` OOL 因下方 Bug #2 损坏了 Window 7 初始图层树。

### 2. 同期发现的两个真实 WSM Mach IPC 缺陷

1. **`MACH_RCV_LARGE_IDENTITY`（`0x8`）未实现（已在本轮修复）**
   - 位置：[src/ipc/kernel/queue.rs](file:///e:/wsm/src/ipc/kernel/queue.rs#L390-L395)、[src/ipc.rs](file:///e:/wsm/src/ipc.rs#L844-L860)。
   - 原因：`CA::Render::Server::server_thread`（`0x18df195f8`）使用 `options=0x0300080e`（含 `MACH_RCV_LARGE | MACH_RCV_LARGE_IDENTITY`）和 16 KiB 缓冲接收端口集。返回 `0x10004004` 时，CA 会从 `recv+12` 读 `msgh_local_port` 并针对该成员端口重收。旧代码只写了 `recv+4` 的 `msgh_size`，导致任何 `>16,332B` 的内联 CA 提交重收时返回 `0x10004002`。
   - 状态：**已修复并补充测试**（[tests/phase3_ipc.rs](file:///e:/wsm/tests/phase3_ipc.rs#L483-L493)，`phase3_ipc` 13/13 通过）。

2. **`MACH_MSG_VIRTUAL_COPY`（`copy=1, dealloc=0`）被当作实时可变共享内存（尚未修改，需谨慎处理）**
   - 位置：[src/ipc.rs](file:///e:/wsm/src/ipc.rs#L902-L915)、[src/vm.rs](file:///e:/wsm/src/vm.rs#L1431-L1495)。
   - 原因：`let share = d[9] == 1 && d[8] == 0;` 在发送方地址与长度均为 16 KiB 页对齐时，把 `MACH_MSG_VIRTUAL_COPY` + `deallocate=0` 升级为发送方与接收方共享的**实时可写**内存，而非 XNU 语义的写时复制快照（COW）。`CA::Render::Encoder::send_message` 发送 `40003` OOL 命令缓冲（正是 L33467 上 Window 7 的首笔 CA 提交！）时使用 `copy=1, dealloc=0`；若发送方在 WindowServer 读完前复用或清零缓冲，接收端会读到被改写的数据。
   - **暂未直接改为快照的原因**：[tests/phase3_ipc.rs](file:///e:/wsm/tests/phase3_ipc.rs#L100-L103)（`cross_process_ool_and_forced_exit`）明确使用 `0x01000100`（`copy=1, dealloc=0`）并断言接收方的反向写入对发送方可见（`a.vm.shared_mapping(MEM, SIZE).is_some()`）。后续修复需决定是实现真正的写时复制语义并更新 Phase 3 测试（按真实 XNU 语义改用 `mach_vm_remap` 测反向共享），还是先通过 `WSM_DUMP_CA_TXN=1` 验证 `40003` OOL 内容是否确实被踩坏。

---

## 二、已排除的非根因分支（勿重复排查）

| 分支 | 验证结论与证据 |
|---|---|
| `IOMobileFramebufferShim` 报错与缺失属性 | **已排除**。逐项反汇编 26C62 `IOMobileFramebuffer` 与上游 `ReimsGraphicsMobile.cpp`：`0x45`（`SwapSetColorMatrix`）、`0x4e`（`SetBlock` ICC）、`0x44`（`SetParameter`）、`0x58` 返回 `0xe00002c7` 与原生 `IOMobileFramebufferLegacy` 一致，不会导致黑屏；面板电源为 `1`；`seq=3` 已在同样返回值下成功渲染并写回 299 个非黑光标像素（`frames74/wsm-9476-frame-002332.bmp`）。 |
| `IOSurfaceRoot` `0x20` / `RgfxAccelerator` `type=5 sel=5` | **已排除**。`0x20` 为 `_IOSurfaceGetGraphicsCommPageAddress`，调用方遇错误安全返回 0；`type=5 sel=5` 为 `_IOGPUDeviceCreateWithOptions` 可选查询，上游驱动同样返回 `UNSUPPORTED`。SecurityAgent 仅执行 `0x205`/`0x23d` 是 `RgfxMetalDevice` 初始化 `RgfxCopyReserve` 的正常行为。 |
| `reims-vgpu` / `metal2vulkan` / BAR 2 写回 | **已排除**。415 次写回 `mismatched_rows: 0`，`seq=3` 完整跑通 `IOSurface → Vulkan → BAR 2 → writeBack → DXGI`。 |
| `frame74.log` L46005 后的 409 次 RGFX 提交风暴 | **已查明为演示窗口被关闭的副产物**。L46005 `WSM display window closed`（Win32 `WM_CLOSE`）导致 `SwapEnd` 返回 `Err(5)`，WindowServer 每次调用 `0x34 SwapCancel` 并触发一次强制重合成（`seq=7..415`），但全为空场景清屏。 |
| `WSM_GRAPHICS_PROBE=1` 服务过滤与登录握手 | **已排除**。26C62 `LoginWindow` 域应常驻的 5 个 LaunchAgent 全部拉起；`Wallpaper`、`WindowManager`、`fontd`、`Dock`、`SystemUIServer` 在原生固件中均限定 `Aqua`，不在 `LoginWindow` 运行；`com.apple.fonts` 失败后 SecurityAgent 仍正常发出多笔 9–14 KB CA 图层提交。`loginwindow` / `authd` / `SecurityAgent` 三方握手已完成。 |
| `MenuBarAgent` / `AmbientDisplayAgent` 退出 1 | **次要问题（非登录框黑屏根因）**。整批 30 个进程中仅 `secinitd` 与这 2 个带 `com.apple.security.app-sandbox = true`，容器初始化在 `containermanagerd_system` 查询 `AppleKeyStore` 返回空后退出 1；且 `launchd` 对 `MenuBarAgent` 3s 节流未能自动解禁。仅影响顶部菜单栏与环境白点，不影响 `SecurityAgent` 登录面板。 |
| 显示遮罩 / `CinematicBoot` / `DisplayFade` / `alpha=0` | **已排除**。无 `33019 DisplayFade` 调用；`LUI2MultiWindowController showWindows` 传入 `animate=NO` 跳过 `alpha=0` 渐显；`session_filters_out_window` 仅在 `WindowManager` 活跃时生效。 |

---

## 三、当前工作区状态

`git status --short` 仅有以下 3 个已修改文件（均为本轮新增，未提交）：

1. [src/ipc.rs](file:///e:/wsm/src/ipc.rs)：`Reply::TooLarge(u32, Option<u32>)`，支持 `MACH_RCV_LARGE_IDENTITY` 回填 `msgh_local_port`（`recv+12`）。
2. [src/ipc/kernel/queue.rs](file:///e:/wsm/src/ipc/kernel/queue.rs)：
   - `TooLarge` 携带 `(options & 8 != 0).then_some(member)`（正式修复，保留）。
   - 新增受 `WSM_DUMP_CA_TXN=1` 控制的临时抓包打印（`ca-txn-dump` / `ca-txn-dump-ool`，P2 清理时与 `WSM_IPC_GRAPH` 一并移除）。
3. [tests/phase3_ipc.rs](file:///e:/wsm/tests/phase3_ipc.rs)：为 `MACH_RCV_LARGE_IDENTITY` 新增断言，已运行 `cargo test --locked --release --test phase3_ipc` **13 passed, 0 failed**。

其他说明：
- 所有临时 swarm 子代理已全部终止，本机无残留 `wsm.exe` / `wsm-sessiond.exe` 进程。
- `target/phase5/frame75.log` 因停止任务时刚跑到约 120s 尚未拉起 `SecurityAgent`，**不含 `ca-txn-dump` 输出**，下次直接重跑即可。
- 已有现成的 `SLSTxn` 离线解码脚本（支持 26C62 全部 144 条 `PKGTransactionOpcodeInfos`）：
  `C:\Users\linyushu520\.gemini\antigravity\brain\e7262225-1526-4667-8396-65b9ded04503\scratch\slstxn_decoder.py`

---

## 四、接手后第一步（直接闭环根因）

### 1. 跑一次带 `WSM_DUMP_CA_TXN=1` 的完整探针（注意不要关闭弹出的 Windows 窗口）

```powershell
$env:WSM_REIMS_DLL = (Resolve-Path .\target\wsm-vgpu\release\wsm_reims.dll).Path
$run = 'target/phase5/frame76'
$env:WSM_CAPTURE_FRAMES_DIR = (New-Item -ItemType Directory -Path "$run-frames" -Force).FullName
$env:WSM_IPC_GRAPH = '1'
$env:WSM_DUMP_CA_TXN = '1'
$env:WSM_TRACE_RGFX_PIXELS = '1'
$env:WSM_OBSERVE_SECONDS = '450'
try {
    cargo test --locked --release --test phase5_graphics -- --ignored --nocapture *> "$run.log"
} finally {
    Remove-Item Env:WSM_REIMS_DLL, Env:WSM_CAPTURE_FRAMES_DIR, Env:WSM_IPC_GRAPH, Env:WSM_DUMP_CA_TXN, Env:WSM_TRACE_RGFX_PIXELS, Env:WSM_OBSERVE_SECONDS
}
```

### 2. 解码 `SLSTxn #2` 与 `40003` OOL，直接定位精确故障点

从 `target/phase5/frame76.log` 提取 `ca-txn-dump` / `ca-txn-dump-ool`：
- **检查 `oid` 为 fencing context（首次 `40202`）的 ~384B `40002`（`SLSTxn #2`）**：用 `slstxn_decoder.py` 解码内嵌 `SLSTxn` `CFData`，核对：
  1. 是否包含 `0x76 SetWindowTags` 且设置了 bit 30（`0x40000000`）？且是否在 `0x01 OrderWindow` 之前？
  2. 是否包含 `0x0b SetWindowShape`，其 `CGSRegion` 矩形是否为有效非空屏幕坐标（如 `(0, 0, 960, 540)`）？
  3. 是否包含 `0x01 OrderWindow`（或 `0x02 OrderWindowGroup`），参数是否有效？
  4. 若 `SLSTxn #2` 三者齐全且合法，则在 `WindowServer` 侧追踪为什么 `CGXOrderWindowListSpaceSwitchOptions` / `PKGTransactionCommit` 未将 Window 7 放入可见列表（重点查 `session+0x48`、空间初始化 `_PKGInitializeWindowSpaces_NotWM`、或 `CGSRegion` 编码/坐标与 `IOMFB` 逻辑显示尺寸是否一致）。
- **检查 Window 7 上下文的首笔 `40003` OOL（`ca-txn-dump-ool`）**：检查 `ool_hex` 是合法的 CA 命令流还是全零/被覆盖数据。若数据异常，即为 `MACH_MSG_VIRTUAL_COPY` 实时共享 bug 所致，需按 COW 快照修复 [src/ipc.rs](file:///e:/wsm/src/ipc.rs#L902-L915) 并调整 [tests/phase3_ipc.rs](file:///e:/wsm/tests/phase3_ipc.rs)。

### 3. 根因修复后的剩余 Phase 5 验收项

与[交接记录 1](phase5-handoff.md) P1 / P2 一致：
1. **稳定登录画面与光标跟随**：用 `WSM_REQUIRE_STABLE_CONTENT=1`、`WSM_REQUIRE_CURSOR_MOVEMENT=1` 验证连续 ≥3 帧广域非黑内容持续 ≥5s 及光标 ≥32px 实时跟随，目视确认真实登录控件，并更新 [docs/reims-vgpu.md](file:///e:/wsm/docs/reims-vgpu.md)。
2. **端到端图形登录与注销**：新增独立登录集成测试（测试进程内保留当轮随机口令、禁止落日志/截图/命令行），通过 Win32 客户区键鼠登录 `wsmtest`（UID 501），确认进入用户图形会话后通过客体 UI 注销返回登录界面。
3. **清理临时诊断并全量回归**：移除 `WSM_DUMP_CA_TXN`、`WSM_IPC_GRAPH`、`window-info`、`gui-msg`、`WSM_SAMPLE_IMAGES`、`sample_stacks`、面板电源打印，按交接记录 1 的复测命令跑完全量工作区与全部 Phase 5 固件回归。
