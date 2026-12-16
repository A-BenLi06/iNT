# WSM · 适用于 Windows 的 macOS 子系统

WSM 研究如何在 Windows x64 上执行 Apple Silicon 版 macOS 用户程序。项目借鉴 iDroid 的用户态架构，独立实现 AArch64 执行器和 Darwin 内核接口。运行无需虚拟机、WSL 或 reims-vGPU；**当前自带测试指令片段无需固件，但 WSM 正式运行 macOS 用户空间必须由用户在本地提供官方 Apple Silicon macOS IPSW 固件**（用于提取 `/usr/lib/dyld`、`dyld_shared_cache`、`launchd`、`WindowServer` 与系统框架），仓库本身不分发任何 Apple 专有文件。

**目前能运行内置的自编 ARM64 指令片段。** 示例通过 `svc #0x80` 取得任务端口、写出一行文字并退出，Windows x64 上会对比解释器和 JIT 的执行结果。当前只有一个任务，取指区与数据区分离。尚不能装载 Mach-O、执行 arm64e 系统程序或启动 macOS 桌面。

## 在 Windows x64 运行

本机使用 Rust 1.90.0 和 MSVC x64 工具链验证。在仓库根目录执行以下命令。

```powershell
cargo run --locked --release
cargo test --workspace --locked --release --all-targets
cargo run --locked --release --example loop
```

第一条运行[示例程序](src/main.rs)，第二条覆盖 Phase 0 解码、端口、消息、[双执行器对照测试](tests/execution.rs)以及 Phase 1 `wsm-fwprep` 全链路合成夹具测试，第三条测量两条 A64 指令构成的倒计时循环。其他平台仅提供解释执行，测量结果不能代表真实应用或 QEMU TCG 的性能。

## Phase 1：官方固件拉取与离线预处理（`wsm-fwprep`）

仓库内置纯 Rust 离线固件预处理工具链 `crates/wsm-fwprep` 与官方 Apple CDN 拉取脚本 `scripts/fetch-ipsw.ps1`（全程无需外部二进制依赖、无需 Windows 管理员或开发者模式）：

```powershell
# 1. 拉取官方 Apple Silicon macOS IPSW 固件并自动核验 SHA-256 / SHA-1
powershell -ExecutionPolicy Bypass -File .\scripts\fetch-ipsw.ps1 -Device MacBookAir10,1 -OutDir .\firmware

# 2. 执行一键式离线预处理（提取 rootfs/ + fsmeta.bin、Slide-0 重定位与 arm64e PAC/TLS 改写、生成 registry.bin 与 Data/）
cargo run -p wsm-fwprep --release -- install --ipsw .\firmware\<固件名>.ipsw --out .\runtime-out

# 3. 离线核验 manifest.json 及全部产物哈希
cargo run -p wsm-fwprep --release -- verify --dir .\runtime-out
```

## 设计资料

- [开发路线图与阶段规划（Phase 0 – Phase 6）](docs/07-roadmap.md)定义从固件准备管线、Mach-O 装载、跨任务 Mach IPC 到桌面合成的里程碑与验收标准。
- [iDroid 的参考范围与工作分配](docs/06-idroid.md)列出可沿用的调研结论、ABI 观测和未来的并行任务。
- [架构取舍与本机数据](docs/05-tradeoffs.md)说明已作出的决定、候选方案和改选条件。
- [源码调研](docs/01-research.md)与[总体设计](docs/02-design.md)说明项目范围和桌面验收标准。
- [AArch64 转译器](docs/03-translator.md)与[Darwin 兼容层](docs/04-darwin.md)分别记录执行器设计和当前支持的调用。

## 许可证

本项目采用 [GNU General Public License v3.0 (GPL-3.0)](LICENSE) 开源协议。
