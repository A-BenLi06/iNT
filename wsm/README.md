# WSM · 适用于 Windows 的 macOS 子系统

WSM 研究如何在 Windows x64 上执行 Apple Silicon 版 macOS 用户程序。项目借鉴 iDroid 的用户态架构，独立实现 AArch64 执行器和 Darwin 内核接口。运行无需虚拟机或 WSL。无图形模式独立运行，Phase 5 的窗口呈现使用 [reims-vgpu](docs/reims-vgpu.md)。**当前自带测试指令片段无需固件，但 WSM 正式运行 macOS 用户空间必须由用户在本地提供官方 Apple Silicon macOS IPSW 固件**（用于提取 `/usr/lib/dyld`、`dyld_shared_cache`、`launchd`、`WindowServer` 与系统框架），仓库本身不分发任何 Apple 专有文件。

**上游 WSM 的 Phase 0 至 Phase 4 已通过阶段验收。** WSM 内置解释器、基线 JIT 和 **`x86sim/dynarmic`**（`0BSD`），支持 16 KiB 客体虚拟内存、ARM64 Commpage v3、24 MHz QPC 时钟、`GuestVfs` 与 Mach-O / `dyld_shared_cache` 装载。每个 Darwin 工作进程可通过会话服务传递 Mach 端口权和共享内存。上游曾用真实 `/usr/lib/dyld` 与 `libSystem.B.dylib` 运行官方 macOS arm64e 的 `/bin/echo`、`/bin/pwd` 和 `/bin/ls`。

## 在 Windows x64 运行

在工作区根目录使用 PowerShell 7.3 以上、Rust 1.90.0 的 `x86_64-pc-windows-msvc` 工具链和带 CMake 工具的 Visual Studio。首次运行需要下载依赖，可复用本机已有的归档与 Cargo 缓存。

```powershell
pwsh -NoProfile -File ./wsm/scripts/build.ps1 -Test
```

构建脚本按 [iNT 与 WSM 共用的版本锁](../tools/wsm/sources.lock)校验 Dynarmic 和六个依赖的 SHA-256，在 `wsm/vendor` 单独展开源码，并应用 Windows x64 调用约定与 16 KiB 客体页适配。两边分别编译自己的桥，WSM 沿用调度器的时间片。此版本 Dynarmic 仅支持纯 JIT，调用方须传入零解释阈值。WSM 的解释器和基线 JIT 可独立使用。

产物 `wsm.exe`、`wsm-sessiond.exe` 和 `wsm-fwprep.exe` 位于 `wsm/target/release`。省略 `-Test` 只构建，传入 `-Test` 会运行三后端对照及无需固件的工作区测试。可以用 `-Jobs` 控制编译并行度，用 `-RustBin` 和 `-CargoHome` 指定工具链目录与 Cargo 缓存。

**当前工作区的验证边界。** WSApple 导入的 WSM 没有随附 `vendor/dynarmic`。共用版本 `fa4b9619` 通过三后端对照，仍缺少部分 arm64e 指令。原始 [vm_and_dynarmic 测试](tests/vm_and_dynarmic.rs)中的 `dynarmic_lse_atomics_ldapr_pauth_fjcvtzs_tls_and_cntvct` 在执行 `XPACI` 时报告 `UndefinedInsn`。因此 `-Test` 会运行其余测试并返回失败。下文的 macOS 固件和图形验收记录来自上游，本工作区尚未复现。

以下命令均以 `wsm/` 为工作目录。完成首次准备后，也可以在 Visual Studio x64 开发者 PowerShell 直接使用 Cargo。

```powershell
cargo run --release
cargo test --workspace --release --all-targets
cargo run --release --example loop
```

第一条运行[三后端对照示例](src/main.rs)（`Interpreter` / `Baseline Jit` / `x86sim/dynarmic`），第二条运行工作区常规测试，覆盖固件预处理、转译、装载、Mach IPC 和 Darwin 运行时，第三条测量倒计时循环。依赖本地 Apple 固件的测试需单独启用。

## Phase 5 系统服务与图形登录（开发中）

在合并后的 WSApple 工作区复测时，先看[Phase 5 预研](docs/phase5-research.md)。下文的固件结果来自上游。预研记录了本机逐条指令实验、图形桥构建和从键鼠输入到注销返回的验收方法。

**系统服务、网络配置、目录认证和 `launchctl print` 已通过固件测试。** 在 macOS 27.3（26C62，j313ap）上，`launchd` 注册了 383 个系统作业和 686 个 Mach 端点。`cfprefsd` 按需启动后，第二个 `defaults` 客户端成功读回随机值，测试也核对了磁盘上的 plist。部分后台进程仍出现客体内存故障或断点。详见[服务与网络实测](docs/phase5-services.md)。

先按下方 Phase 1 步骤准备固件。已有运行目录可[单独补齐静态信任缓存](docs/phase5-services.md#固件与静态信任缓存)。下面第二条命令串行运行 5 个固件测试，每次引导使用独立的临时可写卷，默认从 `runtime-out/` 读取系统文件。

```powershell
cargo test --locked --release --test phase5_surface --test phase5_iokit
cargo test --locked --release --no-fail-fast --test phase5_launchctl --test phase5_services -- --ignored --nocapture --test-threads=1
```

手动启动完整服务集可运行 `cargo run --locked --release -- run --runtime .\runtime-out --phase5 --trace-exec /sbin/launchd`。该命令使用现有 `Data/` 及其中的服务设置。省略 `--phase5` 时沿用 Phase 4 核心服务配置。窗口呈现另需完成[图形后端构建步骤](docs/reims-vgpu.md)。

[WindowServer 图形测试](tests/phase5_graphics.rs)已在 26C62 隔离会话中确认真实 WindowServer 通过 reims-vgpu 和 DXGI 呈现 1920×1080 登录画面。Windows 前台的 `WSM — macOS` 窗口可见壁纸、时钟、测试账户和密码框。参见[图形实测](docs/reims-vgpu.md#真实固件验证)。键鼠登录、进入用户桌面和注销返回仍待验证。

## Phase 4 核心服务启动与 XPC 验收

在 Windows x64 上可先运行无需固件的测试，检查事件、线程、文件、进程派生和会话回收。

```powershell
cargo test --locked --release --test phase4_events --test phase4_threads --test phase4_files --test phase4_spawn --test phase4_session --test phase4_notifications --test phase4_mktimer
```

按下方 Phase 1 步骤准备 `runtime-out/`，再运行[固件集成测试](tests/phase4_firmware.rs)。如果预处理结果位于其他目录，先将 `WSM_RUNTIME_DIR` 设为该目录。启动会写入 `Data/`，请避免多个会话同时使用同一目录。

```powershell
cargo test --locked --release --test phase4_firmware -- --ignored --nocapture
```

测试让真实的 `/sbin/launchd` 以客体 PID 1 运行，并按 PID 核对 `xpcproxy` 到 `notifyd`、`configd` 和 `opendirectoryd` 的映像切换。随后独立的 `/usr/bin/notifyutil` 通过 XPC 引导端口查找通知服务，向 `notifyd` 写入并读回 `org.wsm.phase4` 的状态值 `4198461`，发布并接收一次通知。测试在往返后再等待 25 秒，检查 PID 1 与三个原始服务进程仍存活，最后回收整个会话。

要单独观察启动过程，可运行以下命令，用 Ctrl+C 结束。另开一次 `wsm run` 会创建新会话，无法查询已有会话的服务。

```powershell
cargo run --locked --release -- run --runtime .\runtime-out --trace-exec /sbin/launchd
Get-Content .\runtime-out\Data\private\var\log\com.apple.xpc.launchd\launchd.log -Tail 30
```

每个客体进程占用一个 Windows 工作进程。为限制内存占用，Phase 4 默认配置只向 PID 1 展示上述三个系统作业，并让通常按需启动的 `notifyd` 在加载时运行。预处理目录中的原始 plist 保持不变。Phase 4 验收覆盖[核心服务启动与查询](docs/04-darwin.md#8-核心服务启动与查询)。完整系统服务集、网络配置、目录认证、`launchctl print` 和图形登录已列入 [Phase 5 集成测试范围](docs/07-roadmap.md#phase-5-集成测试范围)。

## Phase 3 跨任务 Mach IPC 验收

在 Windows x64 上运行以下测试，无需固件。Cargo 会同时构建 `wsm-sessiond.exe`。

```powershell
cargo test --locked --release --test phase3_ipc --test phase3_abi --test macho_loader_and_mig
```

- [双进程测试](tests/phase3_ipc.rs) 让两个工作进程通过 ARM64 客体陷阱传递发送权、一次性回复权、16 MiB OOL 快照和同一源区间的共享内存端口。连续三轮强杀阻塞中的接收方，逐轮检查唯一的死亡通知、端口与队列回收、映射释放和守护进程句柄数。
- [ABI 测试](tests/phase3_abi.rs) 按 iDroid 固定版本记录的 macOS 结果独立复现端口集 18 条、信号量 45 条观测，覆盖直接调用、独立会话服务和合成 Mach-O 的客体 SVC 路径。
- [MIG 测试](tests/macho_loader_and_mig.rs) 覆盖内核端口分派、时钟、任务与主机信息、信号量和虚拟内存映射。

`wsm run` 自动托管会话并启动独立工作进程。多任务调用方可用 [Session::start 和 Session::configure](src/session.rs) 将多个工作进程接到同一守护进程。当前支持同步内核 MIG、匿名 `vm_map` 和同任务 `mach_vm_remap`，跨任务共享可通过 `mach_make_memory_entry_64` 和 `mach_vm_map` 完成。详见[会话与端口生命周期](docs/04-darwin.md#4-phase-3-会话与端口生命周期)。

## Phase 2：运行真实 macOS arm64e 命令行程序

使用 `wsm-fwprep` 从本地官方 IPSW 预处理得到 `runtime-out/` 后，可通过 `wsm run` 启动真实 `/usr/lib/dyld` 与 `libSystem.B.dylib`：

```powershell
cargo run --release -- run --runtime .\runtime-out /bin/echo "hello from real macOS arm64e on x86sim/dynarmic!"
cargo run --release -- run --runtime .\runtime-out --cwd /System/Library /bin/pwd -P
cargo run --release -- run --runtime .\runtime-out /bin/ls /bin
```

### Phase 2 发布验收

在 Windows x64 上运行常规测试，再用本机 [固件集成测试](tests/phase2_firmware.rs) 检查提交版的真实装载链路。该测试默认跳过。若预处理结果位于其他目录，先设置环境变量 `WSM_RUNTIME_DIR`。

```powershell
cargo test --locked --workspace --release --all-targets
cargo test --locked --release --test phase2_firmware -- --ignored
```

第二条命令会启动三个独立的 `wsm run` 进程，逐个检查退出码、`echo hello` 和 `pwd -P` 的精确输出，以及 `ls /bin` 与 `rootfs/bin` 的非隐藏文件名。每个进程最多运行 30 秒。已验证 macOS 27.3（26C62，j313ap）。静态入口使用[合成 Mach-O](tests/loader_semantics.rs) 验证。

## Phase 1：官方固件拉取与离线预处理（`wsm-fwprep`）

仓库内置纯 Rust 离线固件预处理工具链 `crates/wsm-fwprep` 与官方 Apple CDN 拉取脚本 `scripts/fetch-ipsw.ps1`（全程无需外部二进制依赖、无需 Windows 管理员或开发者模式）：

```powershell
# 1. 拉取官方 Apple Silicon macOS IPSW 固件并自动核验 SHA-256 / SHA-1
powershell -ExecutionPolicy Bypass -File .\scripts\fetch-ipsw.ps1 -Device MacBookAir10,1 -OutDir .\firmware

# 2. 用实际下载的文件名替换示例，提取系统文件、共享缓存、设备注册表和静态信任缓存，初始化 Data/
$ipsw = '.\firmware\UniversalMac_27.3_26C62_Restore.ipsw'
cargo run --locked -p wsm-fwprep --release -- install --ipsw $ipsw --board j313ap --out .\runtime-out

# 3. 按 manifest.json 核对缓存、文件索引、设备注册表和 Data/ 初始化状态
cargo run --locked -p wsm-fwprep --release -- verify --dir .\runtime-out
```

旧版运行目录可直接运行 `cargo run --locked -p wsm-fwprep --release -- trust-cache --ipsw $ipsw --dir .\runtime-out`，然后重复第 3 步。命令从同版本、同构建号、同板型的 IPSW 提取 `StaticTrustCache.bin`，把 SHA-256 写入 `manifest.json`，保留现有 `rootfs/`、`cache/` 和 `Data/`。

## 设计资料

- [开发路线图与阶段规划（Phase 0 – Phase 6）](docs/07-roadmap.md)定义从固件准备管线、Mach-O 装载、跨任务 Mach IPC 到桌面合成的里程碑与验收标准。
- [iDroid 的参考范围与工作分配](docs/06-idroid.md)列出可沿用的调研结论、ABI 观测和未来的并行任务。
- [架构取舍与本机数据](docs/05-tradeoffs.md)说明已作出的决定、候选方案和改选条件。
- [源码调研](docs/01-research.md)与[总体设计](docs/02-design.md)说明项目范围和桌面验收标准。
- [AArch64 转译器](docs/03-translator.md)与[Darwin 兼容层](docs/04-darwin.md)分别记录执行器设计和当前支持的调用。

## 许可证

本项目采用 [GNU General Public License v3.0 (GPL-3.0)](LICENSE) 开源协议。
