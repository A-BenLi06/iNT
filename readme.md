# WSApple · Windows 上的 Apple 用户态运行环境

一个工作区包含两个可独立构建的宿主。**iNT** 负责 iOS 应用、UIKit 窗口和 iOS 系统服务。**WSM** 负责 macOS 命令行、系统会话和图形栈。两者通过同一个入口启动，共用原生依赖准备工具，并用同一份 ARM64 程序检查 Darwin ABI。

[架构与模块边界](ARCHITECTURE.md) · [iNT 应用与固件](iNT/README.md) · [WSM 构建与系统会话](wsm/README.md) · [变更记录](walkthrough.md)

## 在 Windows x64 上开始

使用 PowerShell 7.3 以上版本和 Git。iNT 需要 uv，由构建脚本准备 Python 和 Zig。WSM 和可选的 iNT 会话桥需要 Rust 1.90 的 MSVC x64 工具链、Visual Studio C++ 工具和 CMake。首次构建会下载固定版本的依赖。下列检查无需 Apple 固件。

```powershell
./build.ps1 -Target All
./test.ps1 -Suite Shared
./wsapple.ps1 ios ./iNT/build/hello "Windows"
./wsapple.ps1 macos
```

`hello` 会打印参数并主动返回 42。最后一条命令运行 WSM 的解释器、基线 JIT 和 Dynarmic 对照。共享测试另行生成一个最小 Mach-O，核对两个宿主的 Mach 任务端口、标准输出和退出码 37，并检查对错误 CPU 类型的拒绝。

| 任务 | 在工作区根目录执行 |
| --- | --- |
| 仅构建 iNT 并跑离线回归 | `./build.ps1 -Test` |
| 增加桌面应用库和 x64 会话桥 | `./build.ps1 -Library -Bridge` |
| 仅构建 WSM | `./build.ps1 -Target WSM` |
| 检查 iNT 模块依赖和启动器 | `./test.ps1 -Suite Quick` |
| 检查 iNT 进程、IPC 与系统启动 | `./test.ps1 -Suite SystemBoot` |
| 检查 WSM 工作区 | `./test.ps1 -Suite WSM` |
| 构建并执行两边及共享测试 | `./build.ps1 -Target All -Test` |

WSApple 上游没有附带定制的 Dynarmic 源码。目前固定版本可运行上面的无固件示例，但 WSM 完整指令测试在 `XPACI` 处报告 `UndefinedInsn`。完整回归会返回失败，详见 [WSM 验证边界](wsm/README.md)。真实 macOS 固件和图形登录仍需单独验证。

## 启动应用和系统

使用可信的本地固件及应用，按两个模块各自的说明准备目录。下面的路径相对调用时所在的目录。iNT 的 `--sysroot` 和 WSM 的 `--runtime` 采用不同格式，可写卷也分开存放。

```powershell
./wsapple.ps1 ipa --library ./.cache/apps list
./wsapple.ps1 ios --boot --sysroot ./.cache/ios --system-data ./.cache/ios-data
./wsapple.ps1 macos run --runtime ./wsm/runtime-out -- /bin/echo hello
```

根启动器将参数逐项传递给所选宿主，并返回它的退出码。运行各模块文档中的原生命令前，请先进入对应的 `iNT/` 或 `wsm/`。项目不分发 Apple 固件、应用或用户数据。运行范围见 [iNT 权限边界](iNT/docs/SECURITY_MODEL.md) 和 [WSM 设计](wsm/docs/02-design.md)。
