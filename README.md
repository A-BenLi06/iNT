# WSM · 适用于 Windows 的 macOS 子系统

WSM 研究如何在 Windows x64 上执行 Apple Silicon 版 macOS 用户程序。项目借鉴 iDroid 的用户态架构，独立实现 AArch64 执行器和 Darwin 内核接口。运行原型无需虚拟机、WSL、reims-vGPU 或 Apple 系统文件。

**目前能运行内置的自编 ARM64 指令片段。** 示例通过 `svc #0x80` 取得任务端口、写出一行文字并退出，Windows x64 上会对比解释器和 JIT 的执行结果。当前只有一个任务，取指区与数据区分离。尚不能装载 Mach-O、执行 arm64e 系统程序或启动 macOS 桌面。

## 在 Windows x64 运行

本机使用 Rust 1.90.0 和 MSVC x64 工具链验证。在仓库根目录执行以下命令。

```powershell
cargo run --locked --release
cargo test --locked --release --all-targets
cargo run --locked --release --example loop
```

第一条运行[示例程序](src/main.rs)，第二条覆盖解码、端口、消息和[双执行器对照测试](tests/execution.rs)，第三条测量两条 A64 指令构成的倒计时循环。其他平台仅提供解释执行，测量结果不能代表真实应用或 QEMU TCG 的性能。

## 设计资料

- [iDroid 的参考范围与工作分配](docs/06-idroid.md)列出可沿用的调研结论、ABI 观测和未来的并行任务。
- [架构取舍与本机数据](docs/05-tradeoffs.md)说明已作出的决定、候选方案和改选条件。
- [源码调研](docs/01-research.md)与[总体设计](docs/02-design.md)说明项目范围和桌面验收标准。
- [AArch64 转译器](docs/03-translator.md)与[Darwin 兼容层](docs/04-darwin.md)分别记录执行器设计和当前支持的调用。
