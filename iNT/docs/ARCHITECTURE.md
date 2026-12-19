# iNT 架构

Application Mode 默认运行单个 IPA，按需启动依赖服务，由 Windows 管理窗口和授权。System Mode 启动原版 launchd，逐步运行原版系统进程树和图形会话。两种模式共用执行、加载、Darwin ABI、进程模型及 Mach IPC。System Mode 验证真实系统行为并将兼容性成果回流。

宿主与客体的权限边界、现有测试及发行前待验收项见[开发预览权限边界](SECURITY_MODEL.md)。

[Hybrid 执行与合成实验](HYBRID_EXPERIMENTS.md)记录区域编译、公共代码复用、Windows 图层事务和异步滚动的原型、测量与准入条件。

| 层次 | 共用接口 | 现有实现与演进 |
| --- | --- | --- |
| Windows 产品层 | 启动、包和容器、窗口身份、文件与输入授权 | `tools/ipa.py`、`src/library`、`src/windows/desktop.cpp`。保留已安装应用的数据目录和快捷方式身份。 |
| Apple 用户态 | 原版 Mach-O、dyld、运行时及框架 | `src/loader/link.hpp`、`src/loader/cache.hpp`、`src/loader/sysroot.hpp`。可信固件目录按需挂载。 |
| 服务 | bootstrap、按需启动、权限、失败回收 | `tools/wsm/phase3`、`src/ipc/session_ipc.hpp`、`src/services/trust_process.hpp`。目前独立 pasted 和 trustd；扩展共享服务时依据应用及角色授权。 |
| Darwin 兼容 | Mach IPC/VM、BSD/VFS、调度、pthread 和系统调用 | `src/ipc/ports.hpp`、`src/ipc/ports_session.inc`、`src/darwin/process.hpp`、`src/vfs/files.hpp`。应用和系统进程通过相同的装载入口建立各自的进程状态。 |
| 执行与合成 | Unicorn、ARM64 原生、后续可换后端、共享表面和 Windows 合成 | `src/execution/unicorn.cpp`、`src/execution/native.cpp`、`src/guest`、`third_party/ioswine`。先保留 CPU 渲染对照，再逐步接入远程图层和 GPU。 |

## 源码依赖

[工作区架构](../../ARCHITECTURE.md)说明 WSM 与 iNT 的进程边界。iNT 继续使用 C++20 的多翻译单元构建。目录划分表示源码依赖和维护职责，进程内传递对象和回调，不增加 DLL 边界。

| 目录 | 主要职责 |
| --- | --- |
| [runtime](../src/runtime) | `backend.hpp` 声明执行入口，`memory.hpp` 定义地址空间接口，`mounts.hpp` 传递启动配置、服务和窗口回调。窗口及加载器可以只引用配置，独立于进程实现。 |
| [loader](../src/loader) 和 [security](../src/security) | Mach-O、共享缓存、链接与系统目录，签名、信任缓存和启动策略。映像替换前重新核验目标。 |
| [vfs](../src/vfs) 和 [network](../src/network) | 虚拟卷、文件描述符、目录监听和启动树内共享内存，另由网络模块处理 socket、DNS 与 NECP。 |
| [services](../src/services) 和 [ipc](../src/ipc) | 服务协议、Mach 权利、MIG 消息及会话传输。注册槽与 bootstrap 端口可以独立继承，使用同一份宿主审计身份。 |
| [darwin](../src/darwin) | 系统调用、子进程、资源限制、线程与工作队列。`system_process.hpp` 持有启动树共享状态，进程替换保留 PID 并更新审计版本。 |
| [execution](../src/execution) | Unicorn 和 Windows ARM64 原生后端。每个宿主链接一种 `run` 实现，实验 WSM 探针遵守同一声明。 |
| [windows](../src/windows)、[guest](../src/guest) 和 [library](../src/library) | Win32 输入与合成、客体 UIKit 桥和桌面应用库。客体与宿主通过 `guest/present.h` 交换显示及输入消息。 |

`src/main.cpp` 负责组合宿主。运行 `./test.ps1 -Suite Quick` 会检查本地头文件路径、跨模块循环和反向依赖。新增执行器应实现 `runtime/memory.hpp` 并接入 `runtime/backend.hpp`，无需让窗口或 Darwin 层包含执行器私有头文件。

## 上游复用

核对源码、测试、版本、许可和 Windows 依赖后，优先提取通用逻辑并跑原测试。固定版本、适配位置和许可文件见[上游来源与 Windows 适配](UPSTREAM.md)。

| 上游 | 用途 |
| --- | --- |
| [iDroid](https://github.com/tiann/iDroid) | Darwin ABI、Mach-O、系统启动和进程模型。 |
| [ioswine](https://github.com/dipa-studio/ioswine) | UIKit 客体桥、XPC、服务和图层协议。当前 Foundation 与剪贴板参照 `6abc931e`。 |
| [WSM](https://github.com/teamCreating/wsm) | Mach 权利、内存与会话，生产实验 IPC 桥使用 `875f781`，具体补丁见[构建目录](../tools/wsm/phase3/README.md)。 |
| [Megler](https://github.com/Computershik73/megler-w10m) | Windows 应用集成与 ARM 原生执行参考。 |
| [XNU](https://github.com/apple-oss-distributions/xnu)、[dyld](https://github.com/apple-oss-distributions/dyld)、[libpthread](https://github.com/apple-oss-distributions/libpthread) | 系统调用、启动协议与 ABI 行为参考。 |
| [Unicorn](https://github.com/unicorn-engine/unicorn) 与 Dynarmic | Unicorn 默认翻译和正确性参考。Dynarmic 实验参照 [WSM 构建说明](../tools/wsm/README.md)。 |
| [metal2vulkan](https://github.com/UniXNU/metal2vulkan) | Metal、AIR 到 SPIR-V 和 Vulkan 运行时移植研究。 |
