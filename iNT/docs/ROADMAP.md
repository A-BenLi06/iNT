# iNT Roadmap 2.0

iNT 是 Windows NT 上的 Darwin 用户态兼容子系统。近期目标是在 Windows 10/11 桌面 x64 和 ARM64 上运行未经修改的 iOS 27.x 应用，使用 iOS 27.3 作为参考系统。日常用户图形化准备运行环境并导入一次 IPA，之后可从开始菜单、任务栏和桌面启动，每个应用拥有独立窗口。macOS 27 Golden Gate 和 AppKit 属于后续阶段。Xbox 保留扩展可能，Windows 10 Mobile 属于远期实验。UWP 实验留在 `codex/uwp-research`。

[架构与复用](ARCHITECTURE.md) · [实施状态与验收证据](IMPLEMENTATION_STATUS.md) · [测试入口](TESTING.md)

## 系统实施范围

| 层 | 近期实施与验收 |
| --- | --- |
| OS-0 Windows 宿主 | 统一 x64 和 ARM64 的内存、句柄、进程线程、时钟、等待、共享内存、网络、窗口与设备接口。用 Job Object 验证异常退出和资源回收。 |
| OS-1 CPU | 测 ARM64/ARM64e、PAC、TBI、NEON、原子、异常、TLS 和权限。对比 Unicorn、WSM/Dynarmic、ARM64 原生和翻译后备。依据同一 ABI、框架和真实应用证据确定生产后端。 |
| OS-2 内存与加载 | 16 KiB 客体页、Mach VM、COW、共享缓存、Mach-O/Fat、原版 dyld、chained fixups、按需分页、内存项和 OOL。量化多进程共用只读资源。 |
| OS-3 Darwin ABI | Mach Task、Thread、IPC、VM 和 BSD 进程、信号、VFS、网络、pthread、workqueue、kqueue 与 IOKit。对照 XNU 和 libpthread 验证。 |
| OS-4 进程与启动 | 实现 posix_spawn、exec、PID/PPID、等待、描述符和端口继承、bootstrap 命名空间、进程组与异常回收。原版 launchd 由系统域和启动任务推进到子进程、真实守护服务、图形会话和 SpringBoard。应用模式复用进程模型并按需管理服务。 |
| OS-5 隔离 | 虚拟根、只读固件、Bundle、Data、App Groups、路径和文件身份、锁、网络、设备及跨应用授权。验收正常访问、越权拒绝、撤销、更新和崩溃恢复。隔离验收前仅运行可信应用。 |
| OS-6 服务 | 统一注册、发现、启动、重连、权限和回收。明确每个服务的作用域、身份、依赖和异常行为。覆盖 launchd、FrontBoard、BackBoard、cfprefsd、trustd、pasted、notifyd、securityd、containermanagerd、networkd、mediaserverd 和 WindowServer。 |
| OS-7 框架 | 依次验证 dyld/libSystem、ObjC/dispatch、Swift/Foundation、SQLite/Security、CoreGraphics/QuartzCore、UIKit/SwiftUI、CFNetwork、WebKit、媒体、Metal、AppKit。区分加载、初始化、核心 API、异步、真实应用和性能。 |
| OS-8 图形 | 保留 CPU 像素对照。优先复用 ioswine 的 CoreAnimation 图层和资源协议，通过 Direct3D/DirectComposition 增量合成，处理 DPI 与设备恢复。Metal 单独验证渲染、纹理、计算、同步和 AIR 转换。 |
| OS-9 桌面 | 场景、活跃和挂起、多窗口、输入和中文 IME、剪贴板、文件拖放与选择、分享和通知、应用状态、开始菜单、任务栏和多显示器。 |
| OS-10 设备 | 以 Winsock、WASAPI、Media Foundation、Vulkan 或 Direct3D、Windows Capture、Location、蓝牙、Pointer/IME、GameInput 和 Windows Shell 为基础。WebKit、媒体与 Metal 分别验收。 |

## 工程要求

- **E0** 统一构建、固定依赖、固件校验、离线包、构建矩阵、崩溃诊断及许可。测试资产与发行代码分开。
- **E1** 渐进拆分 CPU、内存、Darwin Process、Mach Transport、Session Service、System Runtime Loader、显示和 Windows 宿主边界。
- **E2** T0 参数与单元、T1 ABI、T2 原版系统库、T3 UIKit/图形、T4 真实 IPA、T5 多进程/隔离、T6 性能/稳定性、T7 ARM64 真机、T8 完整启动按风险选跑。已有测试通过统一入口执行。
- **E3** 分别量化翻译、执行、系统调用、IPC、调度、缺页、固件 I/O、布局和显示，记录内存和句柄。保持固件、应用、硬件、显示条件一致，分别统计安装、冷启动、重启和窗口唤回。日常至少三轮，阶段验收建议五轮，报告原始样本、中位数、范围及画面和行为对照。
- **E4** 记录真实应用的 bundle ID、版本、IPA SHA-256、运行时、宿主/CPU/GPU、服务、权限、功能、缺陷、性能和提交。等级 S 为日常可用，A 为核心完整，B 为主要流程可完成，C 为有限界面交互，D 为部分初始化，E 为无法启动，U 为未验收。自编译样例和上游探针单独统计。
- **E5** iNT Manager 负责运行环境、应用库与权限、导入和更新、数据备份、运行中应用与服务、性能、兼容性及诊断。

## 排期和并行工作

M0 工程基础 → M1 Darwin Core → M2 Apple Runtime → M3 真实 IPA。M4 进程和服务、M5 性能和图形与应用开发并行，同时支撑 System Mode。M6 桌面融合、M7 五款应用和 M8 高级框架逐步合入，之后是 M9 稳定发行和 M10 macOS Runtime。

| Track | 首批任务 | 近期验收 |
| --- | --- | --- |
| A 内核与 System Mode | CORE-001 双分支整合 → CORE-002 共用加载器 → KERN-001 spawn → KERN-002 等待/终止 → BOOT-001 系统子进程 | 原版 launchd 创建真实客体子进程，至少一项原版系统服务登记并请求回复。 |
| B 多进程与服务 | IPC-001 多服务和授权 → IPC-002 通用权利及内存对象 → IPC-003 双应用 | 两款真实应用并行使用独立或授权共享服务，关闭或强退后服务和另一应用正常。 |
| C CPU 与性能 | INF-002 基线 → PERF-001 归因 → PERF-002 热点优化。ARM-001 真机离线包 → ARM-002 原版 dyld/系统库。 | 真实应用主要交互延迟首轮降低至少 30%，重复对照。 |
| D 图形与窗口 | GFX-001 ioswine 图层原型 → GFX-002 GPU 增量合成 → GFX-003 真实应用对照 | 真实 UIKit 应用增量呈现和滚动，带像素和性能证据。 |
| E 应用和桌面 | APP-001 固化 Aidoku，APP-002 第二款，APP-003 第三至第五款。DESK-001 IME/系统剪贴板，DESK-002 拖放/应用间分享。 | 阅读器、终端或开发工具、原生工具、网络客户端、多媒体应用各取可信样本，完成各自主流程。 |
| F Infra | INF-001 路线图/架构/状态，INF-002 统一回归与基线。 | 新环境可构建并按级别产生可读、可机器解析的报告，缺少资产与真实失败分开。 |

## iNT 0.5 验收

完整清单与证据维护在[实施状态](IMPLEMENTATION_STATUS.md)。性能阶段门槛为日常冷启动 ≤8 秒、窗口唤回 ≤1 秒、普通点击 ≤300 毫秒、真实应用滚动 ≥30 FPS、GPU 增量图层合成及连续两小时运行。长期目标为冷启动 5 秒、点击 100 毫秒、滚动 60 FPS、连续 8 小时。

当前实测在本机 Windows 10 x64 桌面完成，记录实际 DPI、窗口尺寸、运行环境与便携包启动结果。Windows 11 x64 和 Windows ARM64 仍在目标平台范围内。现有 Windows 11 虚拟机结果保留为历史证据，其他运行覆盖随对应设备补充。

## 后续版本

0.3 为 Darwin 和原版 UIKit 原型。0.4 为双模式及多进程基础。0.5 为可交互的多应用开发预览。0.6 扩展 GPU 合成、WebKit、音频和应用范围。0.7 推进 Metal、视频和设备。0.8 强化隔离与稳定性。0.9 验收部署和发行候选。1.0 面向日常使用。macOS 27 与 AppKit 单独验收。

每次独立改动前核对远端和上游，保留并行成果。以 A-BenLi06 <ben_li06@outlook.com> 提交并推送，在根目录 walkthrough.md 记录 UTC 偏移、设计和实际验证。固件、第三方 IPA 和用户数据保留在本地。
