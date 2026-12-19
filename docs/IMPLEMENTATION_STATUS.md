# iNT 0.5 实施状态

初始核对基线为主线 `704fb25`、System Mode `3e1d7c4`。最新合入并复测的完整用户态检查点为 `990b970`。下表记录各项验收需要的证据和现有覆盖范围。测试详情和实际提交见 [walkthrough.md](../walkthrough.md)。阶段状态仍在开发中。

本轮功能和性能验收使用本机 Windows 10 x64 实体机。Windows 11 虚拟机结果保留为历史参考。Windows 11 和 ARM64 真机运行覆盖随设备分别更新。

| 验收项 | 现有证据 | 仍需验证或实现 |
| --- | --- | --- |
| launchd 启动真实客体子进程 | Windows 10 x64 主线 `f4ab28b` 使用同版原版 iOS 27.3（24C69）固件和独立数据卷，实际启动 fsck 和两个 mount 工作进程。第二个 mount 在同一客体 PID 执行 apfs_boot_util 成功。随后完成 cc_fips_test、dirs_cleaner 和 launchd_cache_loader，创建 `user/501`。启动检查通过 SpringBoard 请求检查点。 | 原版 SpringBoard 进程和图形会话，Windows 11 x64 与 Windows ARM64 实机。 |
| 系统启动链中的真实系统服务 | 原版 launchd_cache_loader 通过跨任务 Mach 内存项验证 2,775,895 字节配置。原版 xpcproxy 与 launchd 通过私有 WSM 端口收发消息。本机定向夹具验证普通 `execve` 和 `POSIX_SPAWN_SETEXEC` 后，同一客体 PID 保留其活跃的 bootstrap 发送权并用新审计代数继续请求回复。已清空的槽在新映像中保持为空。原版 24C69 重跑通过 SpringBoard 请求在内的 41 个检查点。应用模式的原版 trustd 已有独立进程和证书请求回复。 | UserEventAgent 的受保护替换仍需授权的 bootstrap 端口动作及 Jetsam 等资源约束。端口空间软限额与诊断交付待验收。backboardd 的代理启动请求返回 ENOTSUP。SpringBoard 直接请求仍待实现资源和 conclave 附加属性。原版常驻服务登记待验证。 |
| 系统进程活动状态 | Windows 10 x64 原版 24C69 的 launchd 已通过 `PROC_DIRTYCONTROL_GET` 查询实际 fsck、mount 等子进程，读到确切的未跟踪状态。定向夹具验证工作进程启用跟踪、设置活动状态、同 PID `exec` 保留状态以及父进程回收后的查询拒绝。 | `phys_footprint` 账本、Jetsam 内存限额、退出策略和 ARM64 真机。 |
| Jetsam 进程优先级查询 | Windows 10 x64 本机的原版 launchd 读取了 102 条 24 字节 `MEMORYSTATUS_CMD_GET_PRIORITY_LIST` 单进程记录，原版 xpcproxy 的查询返回实际继承的优先级 210。客体回归覆盖启动挂起、跟踪状态、跨 `exec` 活动变化、非特权调用和进程回收后的拒绝。 | 全会话枚举、动态优先级、`phys_footprint`、高水位和强制内存限额。 |
| 系统进程 BSD 摘要 | Windows 10 x64 本机原版 24C69 的 launchd 读回 192 字节含标识摘要一次、64 字节短摘要 27 次。禁网启动态复现 42 个早期检查点。客体回归验证普通 `execve` 和 `POSIX_SPAWN_SETEXEC` 后保留进程唯一标识、父进程标识和启动时间，同时更新映像名称与执行代数。 | 其他 PID 的 BSD 摘要、更多实际资源状态和 ARM64 真机。 |
| System Mode 版本发布 | Windows 10 x64 原版 24C69 的 launchd 通过 `sysctl` 成功发布 `kern.osproductversion` 和 `kern.osreleasetype`。客体父子进程回归验证按名解析、数字 OID 读取、子孙进程共用版本及重复发布和子进程写入拒绝。原版启动仍通过 42 个早期检查点。 | `kern.osversion`、IORegistry 构建版本、ARM64 真机。 |
| 系统进程签名元数据 | Windows 10 x64 上，原版 launchd 通过普通 `csops` 读回自身和直接子进程的原始 DER 权限声明。System Mode 的签名快照和 Mach 发送审计身份带有进程代数。定向测试确认，同 PID 成功 `exec` 后旧令牌被拒，新令牌可通过受限的 `csops_audittoken` 查询。原版 24C69 的 launchd 在早期启动中自行将上下文中的令牌复制到请求对象，其中 PID 为 1、代数为 0。当前任务代数为 1，查询因此返回 ESRCH。 | 确认上下文中代数 0 的初始化方及真实服务的认证路径。相关服务启动及 ARM64 真机待验收。 |
| 多进程 Mach IPC | Windows x64 上标准 Mach、Foundation XPC、一次性回复权和任务身份。未授权的查找被拒绝。原版 FileManager 和 OpenNotes 的各自任务经原版 Pasteboard.framework 和 Foundation XPC 访问同一个 iNT 文本剪贴板工作进程。System Mode 受控进程以私有 WSM 通道继承 bootstrap 端口权。 | 两个真实应用访问同一 Apple 原版守护进程及 ARM64 验证。 |
| Hybrid 原版通知服务 | Windows 10 x64 上 `notifyd-registration` 用 iOS 27.3 (24C69) 原版 libnotify 验证未授权拒绝、原版 `notifyd` 登记、请求入队和工作进程回收。FileManager 与 OpenNotes 分别获得同一服务的发送权并经标准 Mach 路由发出请求。撤销 FileManager 调用方后，客体结束等待并出现与对照一致的首帧，OpenNotes 的授权及进程仍存活。 | `notifyd-roundtrip` 在原版事件发布器初始化阶段等待，尚无令牌或业务回复。OpenNotes 在获授权的这一轮尚未出首帧。状态读写、通知投递、服务故障重连，以及 System Mode 接管已有服务待验证。 |
| Hybrid 继承单一服务发送权 | 受信宿主可把同一 WSM 会话中已取得的通知服务发送权交给单个客体任务，标准 bootstrap 查找保留本地命名空间。Windows 10 x64 上两次独立启动使用原版 CoreFoundation，经同一 WSM 测试端口得到一次性回复和实际回调。协调器可单独撤销一份继承授权，清理请求并结束同步等待，另一授权可继续请求和回复。 | 由原版 launchd 发布实际发送权，Manager 按安装版本绑定租约，以及多服务组合。 |
| 原版 trustd 调用者身份 | Windows 10 x64 在握手和评估请求入队时记录调用者 PID。受控夹具在出队前更换通道身份，两个审计尾部均保留原始调用方。原版 24C69 离线并发测试区分有效与错误名称，缺中间证书测试也通过，审计 PID 与真实客户端一致。 | 两个独立应用共用同一个原版 worker，按调用方授权与撤销。 |
| 原版 trustd 的共享进程与真实客户端 | 实验分支上两个独立 PublicTrust 客体经 WSM 使用同一个原版 24C69 worker。实测撤销仍在运行的一个客户端后，其下一次评估被拒，另一客户端继续从同一原版进程取得结果。原版 Downloader 1.1.0 (2) 与 Aidoku 0.9 (4) 的四次真实 SSL 评估允许 Keychain 和网络取证，均由各自的原版 trustd 回复。历史原版 UTM Remote 在私有模式触发了 Basic X.509 评估。 [单客户端撤销](https://github.com/A-BenLi06/iNT/commit/040c34729a4a2ccd5c50a10ebd94f475b7b52cf0) · [两款原版应用的请求记录](https://github.com/A-BenLi06/iNT/commit/2345206e0b6cff871c785c4b92eb636dff2d50b3) | 两款真实 IPA 的生产共享服务、按安装版本的授权与撤销接入、ARM64 真机。 |
| System Mode 进程预算 | Windows 10 x64 受控树验证默认 9、显式 2 和 3。上限为 2 时子进程已占用唯一 Windows Job 名额，孙进程收到 EAGAIN，上限为 3 时孙进程成功写入其 PID 和 PPID。三个进程读取一致的 `kern.maxproc`。原版 24C69 使用上限 16，完成 41 个早期启动检查点，日志实际出现 15 个子进程记录占满。 | 原版常驻服务及图形会话需要继续验证进程资源、启动策略和运行预算。 |
| 原版 dyld 映像信息登记 | Windows 10 x64 上原版 24C69 的 PID 1 和多个真实子进程成功通过 `proc_info` 登记映像表。定向客体从 `TASK_DYLD_INFO` 读回更新后的地址、大小及 64 位格式，并确认拒绝其他 PID、无效范围和重复替换。包含该项的原版启动复测达到 42 个检查点。 | ARM64 真机和跨进程调试器消费映像信息。 |
| System Mode 子进程退出原因 | Windows 10 x64 的客体父进程可在回收前读取显式 abort 的原因、标志、描述和二进制载荷。受控夹具覆盖基本与完整 ABI、短缓冲区拒绝、自查权限和回收后查询，关键子进程策略及等待语义也通过回归。 | 信号、系统资源终止等其他退出原因及 ARM64 真机。 |
| 服务自动启动、重连与回收 | 单服务 WSM 会话可按需启动、强退替代和原代理重连。Manager 可为单个安装版本保留私有剪贴板，也可显式选择两个当前安装版本开启一次共享纯文本会话。CLI 已验证目录撤销单个客户端并清除其未投递消息，另一客户端继续收到原工作进程的回复。组结束后回收工作进程。Windows 10 x64 本机通过 Manager 启动原版 FileManager 和 OpenNotes，运行时关闭单个应用的剪贴板授权，两个窗口仍可正常关闭。 | 通用服务依赖、Apple 原版共享守护进程和 ARM64 验证。 |
| 多应用权限与数据隔离 | 私有数据目录、服务会话入口、文件身份与重解析点回归。Windows 10 x64 默认组启动验证 FileManager 与 OpenNotes 使用各自的私有板。共享模式为显式授权的两个当前安装版本开放普通纯文本，并隔离具名剪贴板及文档容器。撤销的版本无法再次使用原授权启动。 | 更通用的共享服务授权、跨 Windows 用户访问控制和 Windows 宿主沙箱完整验收。 |
| 通用共享内存和跨任务传输 | 16 MiB OOL、VM_COPY 内存项、Mach 消息辅助向量及强退回收。System Mode 的原版配置加载器通过受限注册端口收到实时共享段。 | 常见多应用混合负载、更多注册端口动作及架构矩阵。 |
| 两种模式共用底层 | 共用 CPU、Darwin、Windows Job 和客体 PID/等待实现。受控安装应用使用原版 dyld，从同一版本 Bundle 启动独立 Windows 助手进程，并共享该应用私有数据、继承禁网设置。 | 实际第三方应用助手及跨进程 XPC 权限。需补原版系统服务和真实应用的共同底层联测。 |
| 五款 IPA 完成主要操作 | Windows 10 x64 已验证六款原版 IPA 的代表性主要流程。Aidoku 续读、Calculator 运算历史、BlindRSS 本机订阅、OpenNotes 正文、FileManager 文本和 Downloader 下载状态均经独立重启复核。 | 各应用扩展能力和 Windows ARM64 复测。版本和范围见下表。 |
| 两个不同应用并行 | Windows 10 x64 上原版 Aidoku 与 UTM Remote 曾在同桌面显示，强退 UTM 后 Aidoku 打开设置并正常关闭。原版 FileManager 将实际编辑器文本写入共享纯文本板，OpenNotes 读取并插入自己的正文。撤销并结束 FileManager 后，OpenNotes 在同一工作进程上再次读写并保存。帧捕获使用分阶段关闭后的原流程通过，UIKit 确认进入后台，OpenNotes 客体和宿主都退出 0，随后目录和工作进程回收。另经 Manager 在本机独立 Windows 桌面验证共享组窗口的正常关闭。 | 两款应用共用同一 Apple 原版守护进程、共享组在物理前台的复测和 UTM 远端业务。 |
| 原版 Objective-C、Swift、UIKit 和 SwiftUI | iOS 27.3 原版运行时和控件通过部分探针及 Aidoku。 | 两种宿主架构和更多实际框架工作流。 |
| 网络 / 文件 / 偏好 / 数据库 | URLSession、SQLite、持久化和 Aidoku 本机 HTTP 有回归。 | 多应用和发行物复测。 |
| 正常关闭 / 异常退出 / 重启恢复 | Aidoku 正常关闭后续读，WSM 受控强退回收。Windows 10 x64 上，原版 Calculator 的计算历史落盘后强退宿主，正式启动器传回退出码。新进程读回相同偏好字节，并在原版历史界面显示同一计算。 | 应用在保存过程中崩溃的恢复，以及其他应用和 ARM64 的复测。 |
| 冷启动 ≤8 s | x64 便携宿主三轮窗口首屏读回中位数 13.839 s，范围 13.689–14.214 s。显式页偏移让首帧前的累计缓存读取耗时下降约 70%。最新原版 Aidoku 四轮交替对照中，Unicorn 的普通 64 位直达写入优化把首帧提交中位数从 11.737 s 降到 11.245 s，设置页完整 RGB 一致。见[性能记录](PERFORMANCE.md)。 | 8 秒门槛、最新便携包及实际屏幕显示时刻仍待验收。 |
| 窗口唤回 ≤1 s | Windows 10 x64 上，Manager 在初始化 WPF 前尝试唤回已安装应用。原版 Calculator 对照中，同一窗口的进程创建至可见中位数由 401 ms 降为 182 ms。隔离桌面的 Shell 端到端中位数由 1.851 s 降为 1.581 s，恢复画面一致。 | 1 s 门槛待验收。本机隔离桌面的原生激活链接也耗时 1.555 s，中位数 1.396 s 在进程创建前。 |
| 点击 ≤300 ms | x64 便携宿主三轮投递抬手至 Windows 读回中位数 13.749 s。最新 Unicorn 四轮交替对照中，客体抬手至设置页提交中位数从 10.394 s 降为 9.770 s，设置页完整 RGB 一致。独立栈诊断中，84.9% 的抬手到合成样本位于客体主线程，SwiftUI 和 AttributeGraph 路径占据大量样本。见[性能记录](PERFORMANCE.md)。 | 需继续缩短合成前的执行开销，并复测最新便携包端到端读回。 |
| 真实滚动 ≥30 FPS / GPU 增量合成 | Windows x64 上原版 Aidoku 的客体滚轮提交在已有 DirectComposition 纹理内复用 647 行，每方向上传量由 1,166,880 降至 159,120 字节。150% DPI 下，实际合成的设置页和正反滚动与参考逐像素一致。宿主预览约 60 笔事务/秒。 | 双向滚轮每方向两次客体提交，1.606 秒直线拖动仅三次。客体滚动 ≥30 FPS、物理显示节奏、通用 CALayer 和 ARM64 真机待验收。 |
| 连续运行两小时 | Windows 10 x64 的 Aidoku 同一进程在 7,203.075 s 内完成 12 次标签切换并正常退出。13 个样本的两种界面摘要固定，最后 11 个样本的提交内存约 1,300 MiB、句柄数 513–515。见[性能记录](PERFORMANCE.md)。 | 多应用持续负载和 Windows ARM64 待复测。 |
| GUI 运行环境与 IPA 管理 | Windows 10 x64 便携版 Manager 从完整 Apple iOS 27.3 24C69 IPSW 准备新运行目录，保存、重开并核验后通过 Manager 导入和操作原版 Calculator。Calculator 还通过 GUI 卸载、归档恢复及重新导入。通过 Manager 文件选择器和更新确认，将原版 FileManager 从 1.3.2 (26) 更新到 1.3.3 (27)。原 Manager 窗口保持选中同一应用并立即显示新版本，原快捷方式曾验证启动新版并读回同一文本与主题偏好。 | Windows 11 和 Windows ARM64 实测。 |
| 开始菜单及任务栏 | Windows 10 x64 本机两份同 Bundle ID 的原版 Calculator 安装，各自有不同的开始菜单登记和任务栏按钮。从实际 `shell:AppsFolder` 打开两份安装并看到原版计算器界面。再次打开其中一份时唤回同一 HWND。用非复用入口给该安装增加一个窗口后，Explorer 实际显示该组两个窗口，另一安装仍为独立单窗口组。进程级 AUMID 与安装一致，两份正常窗口的 Shell 窗口级属性均为 `VT_EMPTY`。临时条目已清理。 | 直接点击真实开始菜单条目、不同物理 DPI 和升级后的任务栏固定项。 |
| 鼠标 / 键盘 / 触摸 / 中文输入 | Windows 10 x64 本机前台的微软拼音随 UIKit 的实际插入点显示预编辑和候选。两种窗口尺寸及 150% DPI 的定位均通过实测，失焦或客体退出编辑后恢复原设置。空格提交“你好”时，原版 UIKit 目标文本框收到匹配的六个 UTF-8 字节。已有鼠标和键盘回归覆盖正常编辑。 | UIKit 应用内标记文本、其他输入法和真机触摸。 |
| 系统剪贴板 | Windows 10 22H2 x64 本机独立窗口站的原版 UIKit EditProbe 通过真实 `CF_UNICODETEXT` 的 ASCII、中文及表情粘贴与复制。诊断宿主用同线程实际活动窗口模拟前台资格，队列中的 Ctrl+X 在失焦并重新激活后仍被取消，客体文本及剪贴板内容、所有者和版本保持原状。选中安全字段后的 Ctrl+C 也保留原剪贴板。历史 Windows 11 24H2 x64 交互桌面验收覆盖前台键盘往返及安全字段。Windows 10 x64 可选便携包验证解包后的 WSM 独立进程剪贴板，覆盖 Unicode 及 192/256 KiB 跨进程传输。干净 `cd5913e` 便携包的实际 Manager 保存独立模式后，经原 `.lnk` 启动的原版 Calculator 使用包内 WSM 守护进程，两者正常退出。 | Windows 10 物理前台的快捷键和系统前台窗口判定，Windows ARM64 真机。 |
| 拖放及选择 | Windows 10 x64 原生文件选择器将只读副本交给原版 UIKit，DocumentPickerProbe 核对精确字节。照片选择有定向探针。资源管理器拖入应用窗口继续复制到私有 `Documents/Inbox`，声明支持的类型由原版 UIKit 交给目标活动场景打开，传统应用委托也有定向验收。原版 Aidoku 0.9 (3) 将中文 AIB 导入自己的备份目录，从官方第 3 版原位更新到第 4 版后，3701 个原始字节仍完整。第 4 版在本机通过原版备份界面恢复同一份 AIB 的外观设置，两项设置写回并在重开后保持。未声明的 DAT 对照留在 Inbox。隔离桌面另查明仅复制与整组拒绝目录。 | 通用 `UIDropInteraction`、完整系统 UTI 注册、应用拖出及授权分享、Windows ARM64 实机。 |
| 用户故障诊断 | Manager 和快捷方式入口提供可选取的有界错误输出和手动重试，重试使用默认权限。Windows 10 x64 自包含便携构建运行原版 Classipod 时，显示真实客体的 Metal 初始化错误及 ARM64 异常库名和偏移。两种入口重试均产生新的宿主进程。Manager 首次的一次性剪贴板权限没有续用，关闭错误对话框后应用库仍可使用。之前通过空运行目录启动原版 Calculator 也能显示缺少 `/usr/lib/dyld`。 | 运行中崩溃后的应用数据恢复，以及 Windows ARM64 实测。 |
| 窗口尺寸与 DPI | Windows 10 x64 的实际 Win32 窗口报告 144 DPI、Per-Monitor V2。TapLamp 的 1×、1.25×、1.5×、2× 客体倍率和八种客户区通过等比呈现、黑边拒绝和点击验证。原版 Calculator 在两个不同客户区之间缩放后保留数字并继续输入。 | 更多物理显示器 DPI、跨屏 DPI 切换和 Windows 11、ARM64 窗口矩阵。 |
| Windows 10 x64 / Windows 11 x64 / ARM64 | 本机 Windows 10 x64 的 `8592a8d` 自包含便携包启用固件与独立剪贴板选项，完整核对 579 个文件和 17 个原生组件。解包后在 System32-only PATH 下完成 Manager 导入、原版 UIKit 首帧和独立剪贴板。Windows 11 24H2 x64 有较早的 Manager 导入及 EditProbe 首帧历史记录。`8592a8d` ARM64 固件便携包的 572 个文件与 14 个原生组件完成静态核验，翻译和实验原生宿主均在本机交叉链接。 | Windows 11 物理设备、ARM64 真机，以及无开发工具的独立 ARM64 运行环境。 |

## 真实应用兼容性

[机器可读兼容性记录](compatibility.json)收录真实发布版本、验证环境、成果、限制和证据提交。

| 应用 | Bundle ID | 版本 | 参考环境 | 当前等级 |
| --- | --- | --- | --- | --- |
| Aidoku | `app.aidoku.Aidoku` | 0.9-4 | Windows 10 x64，Unicorn，CPU 渲染，iOS 27.3 24C69 | B。书源、阅读、设置及续读已覆盖。性能、在线同步和其余宿主待验证。 |
| Calculator | `com.c12n.calculator` | 1.1.1 (3) | Windows 10 x64，Unicorn，iOS 27.3 24C69 | B。禁网的独立 Win32 鼠标运算、正常关闭、重启历史、Manager 卸载归档恢复及重导入数据隔离通过。部分 Liquid Glass 底色、转换器和 ARM64 待验收。 |
| OpenNotes | `fr.catnotes.app` | 0.1.0 (36) | Windows 10 x64，Unicorn，iOS 27.3 24C69 | B。创建、增页、正文保存和重启恢复通过。原版文本框产生的正文区域重启前后像素相同。笔迹和共享扩展待验证。 |
| FileManager | `com.xsxs18.FileManager` | 1.3.3 (27) | Windows 10 x64，Unicorn，iOS 27.3 24C69 | B。禁网创建目录和文本文件，正常关闭后在新进程打开、编辑并核对精确文件内容。由 1.3.2 (26) 经 Manager GUI 原位更新时，保留文本、红黑主题和旧快捷方式。PDF 和共享待验证。 |
| Downloader | `com.c12n.downloadmanager` | 1.1.0 (2) | Windows 10 x64，Unicorn，iOS 27.3 24C69 | B。通过 HTTP Range 完整下载 1,310,720 字节，文件摘要和禁网重启记录均通过。较新版后台下载与 WebKit 待验收。 |
| BlindRSS | `org.serrebidev.BlindRSS` | 0.1.36 (36) | Windows 10 x64，Unicorn，iOS 27.3 24C69 | C。真实本机订阅、文章列表、禁网重启通过。默认进入文章时触发原版 ImagePlayground 断点。 |
| BlindRSS | `org.serrebidev.BlindRSS` | 0.1.16 (16) | Windows 10 x64，Unicorn，iOS 27.3 24C69 | B。回环订阅、正文和重启已读状态通过。首次完整流程用到 16,567 个共享缓存页。 |
| UTM Remote | `com.utmapp.UTM-Remote` | 5.0.9 (132) | Windows 10 x64，Unicorn，iOS 27.3 24C69 | C。已验证回环服务发现、PKCS#12 身份和原版 TLS 1.3 连接。指纹确认、远程会话和持久化待验收。 |
| Yattee | `stream.yattee.app` | 2.0.0 beta.278 | Windows 10 x64，Unicorn，iOS 27.3 | D。已越过 GnuTLS 随机设备初始化。CloudKit 异常阻止首帧。 |
| SpeedyNote | `org.speedynote.speedynote` | 1.6.3 | Windows 10 x64，Unicorn，iOS 27.3 | D。Qt 线程初始化通过，提交的画面仍为黑色，需继续验证 Metal/IOSurface。 |
| ClassiPod | `com.adeeteya.classipod` | 2.1.0 (27) | Windows 10 x64，Unicorn，iOS 27.3 24C69 | D。原版 Flutter 已加载，Metal 的 IOMainPort 请求失败后在首帧前退出。 |
| iSH | 见[离线核对脚本](../tests/ish.py) | 494 | 本地 IPA 仅做离线核对 | U。运行需要有效来源与可用样本。 |

UTM Remote 维护者发布的原始 IPA SHA-256 为 `1b0911ebb7675312518c6e592a9d8d478688f893b5d500125ed2d5d434f69c0b`。三次全新安装到首帧为 13.303、17.631 和 15.436 秒，RGB 一致。应用通过原版 Security 和独立 `trustd` 导入 PKCS#12，并在本次进程的 Keychain 保存证书与私钥。显式回环提供者完成 PTR、SRV/TXT 和 lo0 地址查询，原版客户端随后通过 `connectx` 连接真实本地监听器。监听器记录 TLS 1.3，应用提示核对服务端证书指纹。远程 RPC、虚拟机操作和重启后身份复用仍待验收。与 Aidoku 的并行窗口和强退已验证。[官方发布](https://github.com/utmapp/UTM/releases/tag/v5.0.9-2)

Yattee 为官方维护者发布的原始 ARM64 IPA，SHA-256 `144be06eed90a11b38a8866e9d236a4e4580777dc5b594857d9ade84981f94c1`。未运行媒体播放。启动日志显示原版客户端的 `csops_audittoken` 状态和 DER 权限查询缺失，随后发生 CloudKit 异常。[官方发布](https://github.com/yattee/yattee/releases/tag/2.0.0-beta.278)

SpeedyNote 的原始 IPA 经过发布摘要及 ARM64 未加密检查。原版固件资源、`hw.machine` 和 Darwin 匿名管道让 Qt 越过先前的 ARM64 异常并启动事件循环。原版应用提交窗口帧并正常退出。1024×768 的初始与后续捕获均为黑色。日志显示 Metal 加速服务和 IOSurface 失败，界面及编辑流程仍待验证。[官方发布](https://github.com/alpha-liu-01/SpeedyNote/releases/tag/v1.6.3)

Aidoku 测试分别使用本地书库和受控本机 HTTP，IPA 摘要由[测试](../tests/aidoku.py)核对。受控客体与 ioswine 探针不计入真实应用数量。新增证据时在此表记录版本、环境、任务覆盖和提交，保留原始日志及指标。
