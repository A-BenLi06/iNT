# Windows x64 上的 Dynarmic 与写时复制验证

这个实验宿主通过 Rust 动态库直接使用 [WSM 的 VmSpace、DynarmicCpu 和 C++ 接口](https://github.com/teamCreating/wsm/tree/96c22aeba8762a130d89309ddf49d7514894b38a)。iUWP 继续负责解析 Mach-O、构造启动栈、检查 Darwin 内存权限、处理系统调用和 Mach 消息。默认构建与桌面应用库仍使用 Unicorn。

## 运行

准备 PowerShell 7、uv、Visual Studio 的 MSVC x64 工具集和 Windows CMake 工具、Rust 1.90 x86_64-pc-windows-msvc 及 Cargo。从项目根目录执行下列命令。脚本在子进程中设置构建环境，输出在 `.cache/wsm-probe`。

```powershell
./build.ps1
pwsh -NoProfile -File ./tools/wsm/build.ps1
```

首次运行下载 [sources.lock](sources.lock) 指定的源码归档，按 SHA-256 校验。Rust 依赖由 Cargo.lock 固定。已有构建可单独运行 `.venv/Scripts/python.exe tools/wsm/compare.py`。只执行自有可信、可独立运行的 ARM64 测试程序。对照脚本给每个进程设置 20 秒超时。

## 复用范围

- WSM 的 [构建配置](https://github.com/teamCreating/wsm/blob/96c22aeba8762a130d89309ddf49d7514894b38a/crates/wsm-dynarmic-sys/CMakeLists.txt) 要求外部提供 vendor/dynarmic。这里选用 [x86sim/dynarmic fa4b9619](https://github.com/x86sim/dynarmic/tree/fa4b961903e5fbaea7e2dd21b43779b7cc9e7f12)，保留 LSE 支持，避开新版对 Linux 专用内存映射的依赖。没有证据表明这是 WSM 作者所用的同一修订。
- [build.ps1](build.ps1) 仅在缓存内适配依赖。复用 WSM 的 Boost 兼容头，按 16 KiB 索引 A64 客体页，使用 C++20 原子存储和单调时钟，按 Win64 约定传递 CAS 参数。只使用纯 JIT 模式。
- [bridge.rs](bridge.rs) 将完整的 Mach-O 文件页交给 WSM 文件映射。可写页在首次写入时分离。段尾不满一页的内容和零填充区单独分配。Rust 测试用 ARM64 指令检查两份映射、文件原文、写保护异常和 64 位 CAS。
- [probe.cpp](probe.cpp) 使用 iUWP 的 Process 和 Memory 接口。线程只在系统调用边界协作调度，尚无指令预算抢占。验证范围限于单架构 ARM64 直接执行，未接入 arm64e 指针认证、真实 dyld、共享缓存缺页、UIKit 和 Windows ARM64。不可依据这些用例推断应用性能或通用兼容性。
- WSM 以 GPL-3.0-only 发布，该实验按此许可提供。Dynarmic 主体采用 0BSD，各依赖的许可证随源码保存在缓存中。
