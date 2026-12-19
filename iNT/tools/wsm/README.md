# 在 Windows x64 用 WSM 和 Dynarmic 启动 iOS 应用

实验宿主通过 Rust 动态库复用 [WSM 的 VmSpace、DynarmicCpu 和时钟](https://github.com/teamCreating/wsm/tree/96c22aeba8762a130d89309ddf49d7514894b38a)，共用 iUWP 的 Mach-O 加载器、Darwin 接口、IPA 启动器和 Win32 窗口。已在 Windows 10 x64 配合 iOS 27.3 的 dyld、共享缓存和 UIKit 启动 TapLamp 和 Aidoku v0.9-4。日常运行和桌面应用库仍默认使用 Unicorn。

## 运行

准备 PowerShell 7、uv、Visual Studio 的 MSVC x64 工具集和 Windows CMake 工具、Rust 1.90 x86_64-pc-windows-msvc 及 Cargo。从项目根目录执行下列命令。脚本在子进程中设置构建环境，输出在 `.cache/wsm-probe`。

```powershell
./build.ps1 -Test
pwsh -NoProfile -File ./tools/wsm/build.ps1
```

首次运行下载 [sources.lock](../../../tools/wsm/sources.lock) 指定的源码归档，按 SHA-256 校验。Rust 依赖由 Cargo.lock 固定。保留同目录下的 `probe.exe` 和 `iuwp_wsm.dll`。只运行可信程序，实验宿主不提供用于隔离不可信代码的安全边界。

构建脚本会跑 Rust 测试和不需要固件的双后端对照。可按需复测。运行后半组命令前，按[主说明](../../README.md)准备系统目录与 UIKit 资源。

```powershell
$py = '.venv/Scripts/python.exe'
$wsm = '.cache/wsm-probe/probe.exe'
& $py -B tools/wsm/compare.py
& $py -B tests/runtime.py --host $wsm

& $py -B tools/wsm/compare.py --sysroot .cache/sysroot --uikit
& $py -B tests/arm64e_threads.py .cache/sysroot --host $wsm -v
& $py -B tests/runtime.py --host $wsm Runtime.test_windows_file_watch
& $py -B tests/file_watch.py .cache/sysroot --host $wsm -v
& $py -B tests/network.py --sysroot .cache/sysroot --host $wsm -v
& $py -B tests/lifecycle.py .cache/sysroot --host $wsm -v Lifecycle.test_print_client
```

离线对照覆盖写时复制、文件共享、工作队列与经典事件队列的文件监听、Mach 重映射、内存快照与发送权传递、IPC、无系统调用的死循环、三种 arm64e 链式修复、返回地址认证和半精度比较。有系统目录时再检查 Foundation 中英文转换、工作队列、线程和定时器。加上 `--uikit` 后，脚本会临时安装 TapLamp，核对真实按钮回调、点亮后的黄色区域和两份完整 RGB 画面，保存 `build/wsm-taplamp.png`。

准备好 [ioswine 本地源码](../../README.md#应用内命名-xpc-服务)后，可运行 Foundation 命名服务测试。有原版 `trustd` 及其系统信任资源时，还可使用[本地保存的证书链](../../README.md#公网-https-与系统信任根)复测五项证书评估，包含同一应用的两个线程同时提交请求。应用和服务各自使用独立的 Dynarmic 实例。

```powershell
& $py -B tests/named_listener.py .cache/sysroot --host $wsm -v
& $py -B tests/pasted.py .cache/sysroot --host $wsm -v
& $py -B tests/pasted.py .cache/sysroot --host $wsm --client -v
& $py -B tests/board.py .cache/sysroot --host $wsm -v
& $py -B tests/public_trust.py .cache/sysroot --chain .cache/public-chain.plist --host $wsm -v
```

以下命令从独立应用库启动原版 TapLamp。省略 `--host $wsm` 即可切回默认宿主。

```powershell
$apps = '.cache/wsm-apps'
& $py tools/ipa.py --library $apps install build/TapLamp.ipa
& $py tools/ipa.py --library $apps run --host $wsm --window --uikit --sysroot .cache/sysroot --display 360x780 org.ioswine.fixture.taplamp
```

若已有原版 Aidoku v0.9-4，可比较两端的临时安装、首帧耗时和切换三次标签后的最终画面。测试不接触个人应用库，固件和 IPA 均需自行准备。

```powershell
& $py -B tests/aidoku_benchmark.py .cache/sysroot .cache/aidoku-local/Aidoku-v0.9-4.ipa --host $wsm --compare build/iuwp.exe --tabs
```

在 Windows 10 x64、iOS 27.3、390×844 无窗口模式下，另外采集了这次运行的中间画面。两个宿主选中的标签依次为第 1、4、2、1 个。去掉重复帧后，四个状态的 RGB 像素各自完全一致。上面的基准命令只自动核对最终画面。下表各取一次完整运行，期间有其他测试并行，耗时仅作本机参考。

| 宿主 | 启动到首帧 | 启动到完成三次切换 |
| --- | ---: | ---: |
| Unicorn | 33.48 秒 | 85.45 秒 |
| WSM 与 Dynarmic | 76.55 秒 | 222.83 秒 |

## 复用范围

- WSM 的 [构建配置](https://github.com/teamCreating/wsm/blob/96c22aeba8762a130d89309ddf49d7514894b38a/crates/wsm-dynarmic-sys/CMakeLists.txt) 要求外部提供 vendor/dynarmic。这里选用 [x86sim/dynarmic fa4b9619](https://github.com/x86sim/dynarmic/tree/fa4b961903e5fbaea7e2dd21b43779b7cc9e7f12)，保留 LSE 支持，避开新版对 Linux 专用内存映射的依赖。没有证据表明这是 WSM 作者所用的同一修订。
- [build.ps1](build.ps1) 仅在缓存内适配依赖。复用 WSM 的 Boost 兼容头，按 16 KiB 索引 A64 客体页，按 Win64 约定传递 CAS 参数。翻译缓存预留 512 MiB，Windows 按需提交内存。
- [bridge.rs](bridge.rs) 将与原文件相同的 Mach-O 整页交给 WSM 文件映射，可写页首次写入时分离。已修复的段、段尾和零填充区另行分配。共享文件和 Mach 别名使用 [Windows 共享视图](shared.ps1)，生命周期由 iUWP 管理。CASP 在单个客体 CPU 上串行执行，跨进程原子性没有保证。
- [probe.cpp](probe.cpp) 使用 iUWP 的 Process 和 Memory 接口。工作线程、pthread 和主线程共用一颗 CPU，按[翻译块计数](ticks.ps1)轮转，指令上限的检查精度为一个块。共享缓存首次访问缺页后，从触发访问的指令重试。
- [pauth.hpp](pauth.hpp) 复用加载器的独立 Unicorn 实例，直接调用 Unicorn 的 PAC、AUT 和 PACGA 函数。每次认证都保留密钥和异常检查，省去单独启动模拟循环的开销。Dynarmic 缺少的寄存器型浮点和 SIMD 指令可交给另一个隔离实例单步执行。两者都不映射应用内存。主体翻译和线程上下文由 Dynarmic 负责。实验仅覆盖 Windows x64，未覆盖所有指令、应用和系统服务。
- WSM 以 GPL-3.0-only 发布，该实验按此许可提供。Dynarmic 主体采用 0BSD，各依赖的许可证随源码保存在缓存中。
