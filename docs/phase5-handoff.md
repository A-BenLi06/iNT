# Phase 5 交接记录

更新于 2026-12-19。工作区为 Windows x64 上的 `E:\wsm`，客体为本地官方 macOS 27.3（26C62，j313ap）。目标已暂停，**Phase 5 尚未完成**。验收依据为[路线图的 Phase 5](07-roadmap.md#phase-5系统服务显示输出hid-输入与图形登录)。

**接手先查登录窗口可见性和合成调度。** 在 frame72 这一轮中，固件的 `SecurityAgent` 已创建窗口、绑定图层并发送 Core Animation 事务。`WindowServer` 收到事务后仍在交换同一张黑色桌面，没有观察到新的 GPU 提交。桌面上短暂出现的图像仅为指针。当前没有成功进入测试用户图形会话或完成注销的证据。

## 验收清单

路线图要求五项集成测试，另须验证首帧来源、稳定画面及客体光标实时跟随。服务侧有五个测试函数，其中两个共同覆盖第一项。下表的通过结果来自已记录的测试轮次，合并最新改动后仍需全量回归。

| 验收项 | 通过条件 | 当前证据与结论 |
|---|---|---|
| 1. 完整系统服务集 | 使用固件原始清单和启动策略，取消三作业限制与强制启动 notifyd。逐项核对注册、运行或未启动原因，触发按需服务并验证响应。 | **已通过清单及按需测试**。423 个系统标签中 383 个注册，快照有 68 个活动 PID。其余 40 个中 31 个显式禁用，9 个条件不符。notifyd 通知及状态读回成功，cfprefsd 从休眠转为活动，偏好写入、读回、落盘与删除通过。部分独立作业另有异常，详见[服务记录](phase5-services.md)。 |
| 2. 网络配置 | 通过 configd 和 SystemConfiguration 读取接口、地址、DNS。修改配置后订阅者收到通知，独立查询读到新值。 | **已通过**。隔离动态存储中验证 lo0、127.0.0.1/8，DNS 从 192.0.2.53 改至 192.0.2.54。外网连通性属 Phase 6。 |
| 3. 目录认证 | 通过 opendirectoryd 查询用户、所属组，正确密码通过，错误密码拒绝。 | **已通过**。临时用户 wsmtest 为 UID 501，组为 20、12、61、100。dscl 正确口令退出 0，错误口令返回 eDSAuthFailed。 |
| 4. launchctl 查询 | 在同一客体会话执行 `launchctl print system` 与 `launchctl print system/com.apple.notifyd`，核对退出码、标签、运行状态及 PID。 | **已通过**。两次查询正常退出，运行状态和 PID 与独立进程观测一致。 |
| 5. 图形登录 | 在 Windows 客户区用键鼠操作真实 loginwindow，以临时账户登录，确认进入该用户的图形会话，注销后回到可交互的登录界面。 | **未通过**。尚未看到登录控件。目录认证通过、进程存活和首帧呈现均不能证明图形登录成功。 |
| 首帧来源 | 同一会话记录加速器匹配、RGFX、reims-vgpu、SwapEnd、DXGI 首次呈现。核对生产进程的路径和 PID。 | **已通过**。frame72 记录 WindowServer PID 130、IOSurface 4、1920×1080、Vulkan BGRA8 回读及 DXGI Present frame=1。 |
| 稳定画面与光标 | 稳定显示真实 macOS 登录界面或基础桌面背景。移动鼠标时客体光标实时跟随。 | **未通过**。frame66 可见光标从 (1182,32) 移到 (36,618)，只证明位置更新。缺持续画面和实时跟随的端到端证据。 |

## 最近的诊断结论

日志与图片在本机 `target/phase5/`，属于构建产物。下列编号表示独立测试轮次，PID、端口名、表面 ID 和时序可能随轮次变化。

1. **原先失败的 Mach 消息已修复。** `frame71.log` 中 40209 返回 `0x1000000f`。消息带一个含两个端口的 `MACH_MSG_OOL_PORTS_DESCRIPTOR` 和一个 12 字节普通 OOL 描述符。[客户端](../src/ipc.rs)、[描述符解析和复制](../src/ipc/message.rs)与[队列](../src/ipc/kernel/queue.rs)已支持逐个转换端口权利、发送失败回滚及接收端独立映射。`ipc72.log` 中 13 项测试全通过，其中 4 项为新增的双客户端测试。端口数组合计上限为 16,384 个名字。
2. **已观察到服务端收件和回包。** `frame72.log` 中 30263 → 30363 为创建窗口，30264 绑定图层上下文，30429 异步提交事务。40208 获取栅栏端口，40209 → 40309 应用栅栏事务，后续出现带端口的 40004。轮询接收时出现的 `0x10004003` 需结合收件和回包判断，不能据此认定发送失败。
3. **合成停在新事务之前。** `frame72.log` 第 35048–35059 行附近为最后一次 RGFX 提交、退役与换面，约在 token 2885。第 35558 行附近开始收到 SecurityAgent 的 40002，之后 1,268 次 SwapEnd 仍为 `desktop=4`，没有新 RGFX 提交或 IOSurface 创建。主线程采样显示 SecurityAgent 已进入 AppKit 事件循环，WindowServer 频繁查询前台应用类型。尚无证据证明 LaunchServices 死锁。
4. **截图排除了登录界面。** 535 秒内共 4,187 帧，68 帧非纯色。`frames72/` 中第 2538、2545、2601 帧一致，只有 284 个非黑像素，落在 24×33 的指针范围。这些帧早于 SecurityAgent 启动。该轮 `stable=false`。
5. **其他已验证修复。** `ls73.log` 中加强后的 `lsregister -dump` 测试通过，数据库有 20 个 Bundle、16 条 Claim、1,255 个 Type，mapdb 从等待转为活动。IOKit 的 SwapEnd 已对未退役写入进行有界等待，SwapCancel 校验连接和令牌。含 Vulkan 的 4 项 IOKit 测试通过。双层提交中若桌面已呈现而光标失败，已呈现的桌面无法回滚，该令牌会作废。

## 待修复项与验证顺序

### P0　确认登录窗口为何没有触发新合成

1. 先读暂停前已启动的 `frame74.log`。该轮使用 `target/phase5/check` 下的诊断构建，早于下文的广域画面检查。面板电源为 1，SecurityAgent PID 152，30264 显示窗口 ID 7、图层上下文 `0x014c1b9b`。30263 的 12 字节区域为 `[0x80000000, 2, 0x7fffffff]`，30429 含 19 字节内联数据，OOL 长度为 0。优先核实区域编码和后续尺寸更新。两次 RGFX 写回中 BAR 和共享表面均为纯色，差异行数为 0。交接时该轮结果尚未收齐，勿将其计为通过。
2. 对齐创建窗口回包、窗口 ID、可见区域、层级和 CA 上下文。26C62 的 30264 在偏移 `+0x20`、`+0x24` 携带窗口与上下文 ID。30429 的 `+0x34` 为标志，`+0x40` 为内联长度，`+0x44` 起为内联数据，`+0x1c` 和 `+0x28` 为 OOL 地址和长度。检查窗口是否进入当前显示器的可见层级。没有独立 order 消息时，仍须检查事务中是否带有排序操作。
3. 若窗口可见，沿栅栏回执、CA 唤醒、渲染调度和 GPU 提交顺序跟踪。先确认出现新的 RGFX 门铃，再检查完成事件、`0x10c` 写入登记、BAR 到 IOSurface 的复制、`0x9` 退役和 SwapEnd。用 [RGFX 实现](../src/runtime/mach/iokit/rgfx.rs) 与[帧缓冲方法](../src/runtime/mach/iokit/methods.rs)核对。修复后应看到与登录事务对应的新合成及实际登录画面。
4. 待查分支包括 IOMobileFramebuffer 的 `0x45` 色彩矩阵、IOSurfaceRoot 的 `0x20`、MenuBarAgent 与 AmbientDisplayAgent 的容器初始化异常。目前均未证明是根因。WindowManager 的固件作业限定 Aqua 会话，不能仅因 LoginWindow 域查找失败就强制加载。

### P1　验证稳定显示、键鼠输入、登录和注销

- [呈现统计](../src/ipc/kernel/display.rs)、[呈现结构](../src/surface.rs)和[图形测试](../tests/phase5_graphics.rs)新增 `widespread` 与累积计数，排除单个 256×256 以内的软件光标。暂停前只做了这三个文件的格式检查，**尚未编译和实测新判据**。更新 [GPU 文档](reims-vgpu.md)中稳定检查和额外截图的说明。
- 严格测试要求观察结束时连续至少 3 张广域内容帧，持续至少 5 秒，且轮询期间没有中断。光标检查要求同一 WindowServer 的同尺寸可见光标层沿任一轴移动至少 32 像素。以上均为自动筛查。另需查看真实画面，并连续移动鼠标核对轨迹和响应，记录输入及客体位置变化的时间。
- [临时账户](../tests/common/directory.rs)每轮生成随机口令，现有首帧测试丢弃返回值。补充独立的端到端登录测试，在测试进程内保留当轮口令，通过该会话的 Win32 客户区输入。禁止把口令写入日志、截图、命令行或交接记录。验证用户图形会话归属 UID 501，记录用户域、图形进程和可交互桌面，再通过客体 UI 注销，确认用户会话结束并返回登录界面。

### P2　清理诊断并回归

- 收集证据后移除临时采样和消息打印。涉及 `src/runtime.rs` 的 `WSM_SAMPLE_IMAGES`、`src/runtime/threads.rs` 的 `sample_stacks`、`src/runtime/mach.rs` 的 `gui-msg`、`src/ipc/kernel/queue.rs` 的 `WSM_IPC_GRAPH` 与窗口消息、`src/runtime/mach/iokit/methods.rs` 的面板电源打印。保留正常的错误返回及可选像素诊断。
- 保持默认 Phase 4 无图形路径独立。完整服务测试使用未筛选清单，图形探测使用单独的 GraphicsProbe。工作区有既存未提交修改，交接时未提交或重置。
- 前一轮 `workspace66.log` 的 226 项通过、17 项忽略早于端口数组、交换同步和画面判据变更。以重新运行的结果为准。保留新的日志、稳定画面证据、会话身份和注销返回记录后，再更新验收状态。

## 复测命令

在仓库根目录使用 PowerShell。固件测试串行执行，每次使用独立临时 Data 卷。同一目标目录的工作进程退出后再重新链接。先用无窗口测试检查基础功能。

```powershell
Remove-Item Env:WSM_REIMS_DLL -ErrorAction SilentlyContinue
cargo fmt --all -- --check
git diff --check
cargo test --workspace --locked --release --all-targets --no-fail-fast
cargo test --locked --release --test phase3_ipc
cargo test --locked --release --no-fail-fast --test phase5_launchctl --test phase5_services -- --ignored --nocapture --test-threads=1
cargo test --locked --release --test phase5_vault --test phase5_launchservices -- --include-ignored --nocapture --test-threads=1
```

在可交互 Windows 桌面执行以下检查。DLL 缺失时先按[构建说明](reims-vgpu.md#构建与复测)准备。在观察期内移动鼠标。截图只用于登录前的隔离测试，进入口令输入步骤前关闭截图和详细跟踪。

```powershell
$env:WSM_REIMS_DLL = (Resolve-Path .\target\wsm-vgpu\release\wsm_reims.dll).Path
cargo test --locked --release -p wsm-vgpu -p wsm-display -- --include-ignored --nocapture
cargo test --locked --release --test phase5_iokit -- --include-ignored --nocapture --test-threads=1
$run = Join-Path 'target/phase5' (Get-Date -Format 'yyyyMMdd-HHmmss')
$env:WSM_CAPTURE_FRAMES_DIR = (New-Item -ItemType Directory -Path $run -Force).FullName
$env:WSM_OBSERVE_SECONDS = '665'
$env:WSM_REQUIRE_STABLE_CONTENT = '1'
$env:WSM_REQUIRE_CURSOR_MOVEMENT = '1'
try {
    cargo test --locked --release --test phase5_graphics -- --ignored --nocapture *> "$run/graphics.log"
    if ($LASTEXITCODE -ne 0) { throw "图形检查未通过，请查看 $run/graphics.log" }
} finally {
    Remove-Item Env:WSM_CAPTURE_FRAMES_DIR, Env:WSM_OBSERVE_SECONDS, Env:WSM_REQUIRE_STABLE_CONTENT, Env:WSM_REQUIRE_CURSOR_MOVEMENT, Env:WSM_REIMS_DLL
}
```

## 本机运行目录

已从 `firmware/UniversalMac_27.3_26C62_Restore.ipsw` 补齐 `runtime-out/StaticTrustCache.bin` 和 `manifest.json`，核对 BuildManifest 中的 SHA-384。依赖本地 IPSW 来源可信，未独立验证 BuildManifest 的 Apple 签名。verify 记录 82 个共享缓存文件、542,284 条元数据、355 个注册表节点和 18,577 条静态信任记录。

旧解包器曾将 decmpfs 类型 9 的部分文件写为全零。已从原始扩展属性恢复 `runtime-out/rootfs` 下 32,792 个等长全零副本，另 136 个原本正确。`repair-verify.log` 显示 32,928 个内容正确，0 个冲突。原始 IPSW 和已有 Data 卷未改动。本机无需重复恢复。换环境时按[固件检查说明](phase5-services.md#固件与静态信任缓存)核对。
