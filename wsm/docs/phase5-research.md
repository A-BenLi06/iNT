# Phase 5 预研 · 从登录画面到可交互会话

2026-12-20，Windows x64，PowerShell 7.7，WSApple 基线 `9d367cc`，WSM 导入点 `429c994`。

**结论**　本机已跑通合成客体的 Vulkan → DXGI 换帧，另有 6 条指令在当前 Dynarmic 构建上分别触发异常。建议优先补齐执行器兼容性，并行验证 Win32 到客体 HID 的输入链。[路线图](07-roadmap.md#phase-5系统服务显示输出hid-输入与图形登录)的四项服务验收有上游固件记录。第五项仍缺少同一次启动中从键鼠操作、进入用户图形会话到注销返回的证据。完整桌面应用、Winsock 桥接和性能优化留给 Phase 6。

## 验收证据

下表的固件结果来自上游 macOS 27.3（26C62，j313ap）[服务记录](phase5-services.md)和[图形记录](reims-vgpu.md#真实固件验证)。本轮没有配置 `WSM_RUNTIME_DIR`，也没有默认的 `wsm/runtime-out`。本机无固件测试无法确认系统作业、真实登录控件或登录状态。

| 验收项 | 上游记录 | 本机复测时要核对的证据 |
| --- | --- | --- |
| 完整系统服务集 | 423 个标签中注册 383 个，31 个禁用、9 个条件不符。通知与按需偏好服务往返成功，部分后台进程仍有异常 | [完整清单与按需测试](../tests/phase5_services.rs)分别引导。核对原始作业、未注册原因及跨客户端读回和落盘，按固件版本解释计数 |
| 网络配置 | 核心会话中写入并读回测试回环接口、地址和 DNS，修改 DNS 后收到通知并重新查询 | `network_configuration` 覆盖动态存储。接口自动发现和外网访问另验 |
| 目录认证 | 临时用户 `wsmtest` 为 UID 501，组查询及正反两种认证结果符合预期 | `directory_authentication` 用独立 Data 卷，目录服务通过后仍需图形认证 |
| 服务查询 | 核心会话的系统列表、notifyd 详情和进程状态一致 | [print_system_and_notifyd](../tests/phase5_launchctl.rs) 在同一会话核对标签、PID 和进程存活 |
| 图形登录 | 见到壁纸、时钟、账户和密码框。复用 LaunchServices 数据库的一轮有 678 帧连续约 251 秒的广域内容 | 独立复测冷启动、光标跟随、控件响应、用户会话、注销返回。现有 [window_server_desktop](../tests/phase5_graphics.rs) 只观察画面和可选位移 |

**如何读旧交接记录**　[第二份交接](phase5-handoff-2.md)描述的是较早的黑屏排查。当前 [IPC](../src/ipc.rs) 已为普通 OOL 数据建立发送时快照，[跨页回归](../tests/phase5_memory_entry.rs)覆盖了 Core Animation 内存条目的数据地址偏移。上游后来已有登录控件可见的记录。只有在本机重现黑屏、确认首个异常环节后，才值得重新追查旧日志中的事务。

## 本机基线与指令实验

在工作区根目录执行 `./test.ps1 -Suite WSM`。Rust 1.90.0，Dynarmic [fa4b9619](../../tools/wsm/sources.lock)。三后端示例通过。按 Cargo 每个顶层测试程序最后一次汇总统计，**237 通过、1 失败、17 忽略**。其中 11 个 `phase5_*.rs` 合计 **41 通过、0 失败、9 忽略**。直接累加日志会把 6 个子进程的结果重复计入，得到历史记录中的 243。忽略项不计为通过。

[组合用例](../tests/vm_and_dynarmic.rs)在 `0x100040008` 遇到 `XPACI` 后就返回 `UndefinedInsn`。为验证其后的指令，复用[共享 ABI 样例](../../integration/darwin.py)的 Mach-O 外壳，每个进程只跑一条待测指令，前后使用相同的寄存器准备和退出序列。

| 观察 | 指令 | 解释 |
| --- | --- | --- |
| 退出码 37，标准错误为空 | `NOP`、`PACIASP`、`AUTIASP`、`LDR`、`LDAPR`、`BLR`、`RET` | 对照路径可到达退出点。单独通过提示指令不能证明实现了其全部语义 |
| 退出码 1，`guest exception code=0` | `XPACI`、`PACGA`、`LDRAA`、`FJCVTZS`、`BLRAA`、`RETAA` | 六次 PC 均为 `0x10000008c`，日志中的指令字与各自输入相符 |

这些结果只定位当前构建的指令执行缺口。尚无本机固件启动轨迹能证明哪条指令最先阻塞启动。修复后仍要通过原始组合用例的寄存器、内存与分支断言，再跑[固件 CLI](../tests/phase2_firmware.rs)和[核心服务](../tests/phase4_firmware.rs)。

<details>
<summary>在工作区根目录复现 13 个独立样例</summary>

先运行 `./build.ps1 -Target WSM`。下面只使用 Python 标准库和仓库内的样例，可将最后一行的 Python 路径换成本机 Python 3。脚本逐条打印结果，退出码 37 属于客体。它不改变默认回归的通过条件。

```powershell
@'
import os, struct, subprocess, tempfile
from pathlib import Path
from integration.darwin import executable

host = Path("wsm/target/release/wsm.exe").resolve()
env = {k: v for k, v in os.environ.items()
       if not k.upper().startswith(("WSM_", "IUWP_", "DYLD_"))}
for name, op in [
    ("NOP", 0xd503201f), ("PACIASP", 0xd503233f), ("AUTIASP", 0xd50323bf),
    ("LDR", 0xf9400806), ("LDAPR", 0xf8bfc005), ("BLR", 0xd63f0260), ("RET", 0xd65f03c0),
    ("XPACI", 0xdac143ea), ("PACGA", 0x9acd318b), ("LDRAA", 0xf8202406),
    ("FJCVTZS", 0x1e7e000f), ("BLRAA", 0xd73f0a74), ("RETAA", 0xd65f0bff),
]:
    image = bytearray(executable())
    entry, = struct.unpack_from("<Q", image, 32 + 72 + 8)  # LC_MAIN.entryoff
    # x0 = sp, x19 and x30 = address of mov x0, #37
    struct.pack_into("<7I", image, entry, 0x910003e0, 0x10000073, 0x1000005e,
                     op, 0xd28004a0, 0xd2800030, 0xd4001001)
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        (root / "cache").mkdir()
        (root / "rootfs/bin").mkdir(parents=True)
        (root / "rootfs/bin/probe").write_bytes(image)
        r = subprocess.run([host, "run", "--runtime", root, "--phase5", "--", "/bin/probe"],
                           cwd=root, env=env, stdin=subprocess.DEVNULL, capture_output=True, timeout=30)
        print(name, hex(op), r.returncode, r.stderr.decode(errors="replace").splitlines()[:1])
'@ | & ./iNT/.venv/Scripts/python.exe -B -
```

</details>

## 图形桥与复测顺序

首次运行[图形桥构建脚本](../scripts/build-vgpu.ps1)在修改依赖前报 `Unexpected reims-vgpu Cargo.toml`。旧脚本用 37 位字符串和 [git hash-object](https://git-scm.com/docs/git-hash-object) 返回的完整 ID 比较。在[锁定的上游提交](https://github.com/steelbrain/reims-vgpu/blob/85d71eb0220e3e71d7670c792057a36fe324b54c/Cargo.toml)上，本机 `git rev-parse HEAD:Cargo.toml` 和原文件实算都是 `9d5c63eb330b1509c0022ad7a9a6ce6fe3a1028b`。补齐缺少的 `ce6` 后，两处路径替换得到预期的 `a829f7afe32f56e49f48f9af9bf33a3577c8d32e`。保持依赖版本、二次校验和客体资源校验不变。

本机用单独缓存的 Rust 1.98.1、MSVC 14.51 和 Windows SDK 10.0.26100.0 构建出 `wsm_reims.dll` 和客体图形插件。WSM 主工作区继续用 1.90.0。对基线编译出的测试程序单独启用 **5 个默认忽略的 GPU 用例，全部通过**。

| 位置 | 本机实测 |
| --- | --- |
| [wsm-vgpu](../crates/wsm-vgpu/src/lib.rs) | 控制请求和上下文生命周期通过。17×11、1280×720、1×1 的 BGRA 数据经 Vulkan 往返 |
| [wsm-display](../crates/wsm-display/src/lib.rs) | `reims_to_dxgi` 连续三次将 321×241 BGRA 数据经过 Vulkan 和 DXGI 后回读，逐字节一致 |
| [RGFX](../src/runtime/mach/iokit/rgfx.rs) | `surface_refs_completions_and_write_retirement` 通过，覆盖表面引用、完成和写入退役 |
| [phase5_iokit](../tests/phase5_iokit.rs) | `guest_swap` 在写入未退役时等待，退役后日志出现 `DXGI Present frame=1 pid=100 image=/bin/testprog IOSurfaceID=1 321x240`。仅更新光标时桌面帧保持不变 |

本轮合计 **242 通过、1 失败、12 项未运行**，其中 `phase5_*.rs` 为 42 通过、8 项未运行。合成客体的画面证明了换帧路径。真实首帧还必须把生产者 PID 和映像与固件中的 WindowServer 对上。

按[图形构建说明](reims-vgpu.md#构建与复测)准备 DLL 后，可在 `wsm/` 下用以下等价的 Cargo 命令复测。需要 Windows 图形桌面和 Vulkan，最后一项会打开测试窗口。

```powershell
$env:WSM_REIMS_DLL = (Resolve-Path ./target/wsm-vgpu/release/wsm_reims.dll).Path
try {
    cargo test --locked --release -p wsm-vgpu -p wsm-display --lib -- --ignored --nocapture --test-threads=1
    cargo test --locked --release -p wsm --lib -- surface_refs_completions_and_write_retirement --ignored --nocapture
    cargo test --locked --release --test phase5_iokit -- guest_swap --exact --ignored --nocapture
} finally {
    Remove-Item Env:WSM_REIMS_DLL
}
```

有固件后按以下顺序推进。每组用独立进程环境，启动前清除外部遗留的 `WSM_PHASE5`、`WSM_GRAPHICS_PROBE`、`WSM_LAUNCHSERVICES_PROBE` 和 `WSM_REIMS_DLL`，由对应测试选择启动策略。

1. 核对[静态信任缓存和内联文件](phase5-services.md#固件与静态信任缓存)，确认 CLI 与核心服务通过。先做无窗口的 LaunchServices、受保护目录诊断。
2. 依照[服务复测步骤](phase5-services.md)串行运行 `phase5_services` 和 `phase5_launchctl` 的 5 个固件用例。确认每轮可写卷隔离，单列异常退出作业。
3. 只在图形组设置 DLL 路径，按[图形探针](reims-vgpu.md#真实固件验证)复测真实 WindowServer、持续内容与光标。再用下述条件验收登录和注销。

## 键鼠和登录怎样验收

[启动配置](../src/runtime/boot.rs)只对 PID 1 的 `/sbin/launchd` 筛选系统作业。Core 只保留三个服务并强制启动 notifyd。GraphicsProbe 按原始策略展示核心、LaunchServices 和图形相关的 3 + 5 + 11 个候选标签。完整服务测试使用 Unfiltered。不能从这份 LaunchDaemons 清单直接推断用户域的 LaunchAgents 是否可用。

| 环节 | 已有观测 | 仍需补的验证 |
| --- | --- | --- |
| Win32 客户区到输入回调 | [Keys::message](../crates/wsm-display/src/input.rs) 把[客户区坐标](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-mousemove)归一化，用[扫描码和扩展位](https://learn.microsoft.com/en-us/windows/win32/inputdev/wm-keydown)区分按键。[隐藏窗口测试](../crates/wsm-display/src/lib.rs)检查按键、滚轮和点击 | 将同一组窗口事件接到下面的 HID 队列，增加边缘坐标、缩放、失焦释放和按键顺序检查 |
| 会话到客体 HID | [呈现器](../src/ipc/kernel/display.rs)在提交桌面时创建窗口并回调内核。[State::input](../src/ipc/kernel/hid.rs) 更新 EvGlobals，并向已打开、已映射且有通知端口的队列投递。该层单测使用合成输入 | 在同一会话核对通知、出队顺序、坐标和按下释放配对。单层回调或队列消费不能证明 UI 已响应 |
| 客体光标回传 | [SwapEnd](../src/runtime/mach/iokit/methods.rs) 回传独立光标层。[图形探针](../tests/phase5_graphics.rs)默认检查至少 3 帧广域内容并持续至少 5 秒，位移检查需打开 `WSM_REQUIRE_CURSOR_MOVEMENT=1` | 当前只要求同一生产者的可见等尺寸光标沿一轴偏离起点至少 32 像素，可以发生在画面稳定前。静止在第 3 帧也能满足时间条件 |

建议保留首帧探针，另建显式启用的登录测试。沿用每轮独立临时 Data 卷和[测试账户](../tests/common/directory.rs)，只在测试进程内保留当轮口令。启动会话前移除截图、原始 IPC、CA 抓取等诊断环境变量，尤其是 `WSM_CAPTURE_FRAMES_DIR`、`WSM_IPC_GRAPH` 和 `WSM_DUMP_CA_TXN`。[队列诊断](../src/ipc/kernel/queue.rs)按变量是否存在判断，设为 `0` 仍会打开。仅记录阶段、PID、帧序号和耗时，输入内容不进日志、截图或命令行。

1. **冷启动与稳定画面。** 先启动 launchd，待 logind 出现后只 kickstart WindowServer，由 logind 请求控制台 loginwindow。核对 RGFX 提交、DXGI Present、帧生产者和真实登录控件。记录是否复用了 LaunchServices 数据库。
2. **输入与反馈。** 稳定后重置光标基线，在本次会话的窗口客户区左右往返。每段都要有新的客体光标序号和同向位移，分别记录延迟。再用无敏感内容的控件观察点击、键盘焦点和撤销。排除仅有宿主指针移动的情况。
3. **进入用户会话。** 用本轮临时账户通过客体控件登录。对比登录前后的 `launchctl print gui/501`、新出现的用户图形作业及其有效 UID，并核实界面可操作。先用真实固件验证该用户域查询和输出格式。可用[任务身份测试](../tests/phase5_identity.rs)的审计令牌区分 EUID 与 AUID。[控制台节点](../src/vfs.rs)的固定属主、[默认 HOME](../src/main.rs) 和单张壁纸都不足以证明用户归属。
4. **正常注销。** 通过客体 UI 注销，在同一启动会话确认 PID 1 存活、旧用户图形作业退出、用户域状态改变、新帧中重新出现可操作的登录控件。允许重新识别 loginwindow 实例，不能沿用首帧探针中固定的首个 PID。查询超时或结束工作进程都不算注销成功。
