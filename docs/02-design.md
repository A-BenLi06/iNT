# WSM 总体设计与验收

[技术调研](01-research.md) · [AArch64 转译器](03-translator.md) · [Darwin 兼容层](04-darwin.md) · [架构取舍](05-tradeoffs.md) · [开发路线图](07-roadmap.md)

## 1. 启动到哪一层

**WSM 要在 Windows x64 上启动 Apple Silicon 版 macOS 的用户空间。** Windows 内核调度线程、管理宿主资源。WSM 翻译 arm64 和 arm64e 用户态程序，提供它们向 XNU 请求的 Darwin 服务。目标是由真实的 `launchd` 建立会话，WindowServer 合成桌面，在一个 Windows 窗口内操作 Finder、Dock 和 Terminal。

项目参考 [iDroid 的分层](https://github.com/tiann/iDroid/blob/834398f123d02d449437b4c7cfeef511346d1b64/docs/architecture.md)，独立实现 Windows 运行时。不启动虚拟机，不模拟整台 Mac，不执行苹果固件、XNU 或内核驱动。构建和运行均不依赖 reims-vGPU 的代码、工具、驱动或设备协议。QEMU 用户态可用作独立的性能对照，运行 WSM 无需安装它。

## 2. 原型与目标架构

后续按[第三方执行器选型](05-tradeoffs.md)和[iDroid 参考范围](06-idroid.md)细分模块。Phase 2 使用 `x86sim/dynarmic` 执行真实单进程 Mach-O，下面记录的原型只用于回顾早期试验。

当前原型是一个 Rust crate。输入限于自编的 A64 指令字序列和独立数据区。尚不能装载 Mach-O、运行 macOS 系统服务或显示桌面。代码路径如下。

| 模块 | 当前职责 |
|---|---|
| [arm.rs](../src/arm.rs) | 解码已支持的指令，提供逐条解释执行的参考结果 |
| [jit.rs](../src/jit.rs) | 用 iced-x86 生成遵循 Win64 调用约定的 x86-64 机器码，按基本块缓存 |
| [lib.rs](../src/lib.rs) | 管理 CPU 状态、受检数据访问和执行循环 |
| [darwin.rs](../src/darwin.rs) | 处理单任务的 `svc #0x80`，支持有限的 Mach 端口操作、同任务内联消息、标准流写入、模拟 PID 与退出 |

iDroid 可以在 ARM64 宿主上直接执行多数用户指令，借助 Linux 的系统调用拦截机制进入兼容层。Windows x64 无法直接执行 A64。WSM 的转译器在生成代码时就能识别 `svc`，把控制权交给 Darwin 分派器。这样既能保留调用点和寄存器，也无需移植 Linux 的信号处理路径。

Phase 3 的 [会话服务](../src/session.rs) 为每个 Darwin 任务分配独立名称表。`wsm run` 创建 Windows 工作进程，在进程内执行指令、访问私有内存，由[会话内核](../src/ipc/kernel.rs)协调跨任务操作。每个工作进程都需要建立映射、初始化转译器。下面是后续系统启动和显示阶段的目标结构。

```text
Windows x64
  WSM 会话服务   任务、Mach 权利、消息队列、共享内存对象
    ├─ 工作进程   launchd + dyld + 转译器 + Darwin 调用入口
    ├─ 工作进程   WindowServer + 同一运行时
    ├─ 工作进程   Finder、Dock、Terminal 等各占一个进程
    └─ 显示与输入   IOSurface → Windows 窗口，键鼠 → IOHID
```

系统准备阶段（`wsm-fwprep`）作为启动前的前置管线，固定目标构建号、Mach-O 切片、共享缓存 UUID 与适配规则。用户需在本地提供官方 Apple Silicon macOS IPSW 固件（或由本地工具从官方 CDN 拉取），经离线解包提取只读 `System` 卷与 `Cryptex1,SystemOS`（将 `dyld_shared_cache_arm64e` 预处理至 slide 0 并适配 TLS/PAC），编译 `DeviceTree` 为 IOKit `registry.bin`，并将用户写入保存在独立可写 `Data` 目录。每次启动由 WSM 建立初始任务和端口，映射 `dyld` 与 `launchd`，将后者设为客体 PID 1，从 `dyld` 入口开始执行。随后由 `launchd` 按服务依赖请求创建任务。

每个工作进程维护独立客体地址空间，每个线程有自己的 ARM 寄存器。发送 Mach 消息时，会话服务按发送任务解释端口名、校验权利，在接收任务中分配名字。进程退出后回收权利并唤醒等待者。传递大块图像时共享底层内存，消息只携带引用和同步信息。

## 3. 桌面最早可能卡在哪里

**Windows 能显示一块像素缓冲区，仍需验证 WindowServer 在没有 Metal 设备时会不会生成这块缓冲区。** iDroid 有[无 GPU 时的呈现路径](https://github.com/tiann/iDroid/blob/834398f123d02d449437b4c7cfeef511346d1b64/kernel/iokit.cpp#L1785-L1797)，但 [Mac 版 QuartzCore 的处理](https://github.com/tiann/iDroid/blob/834398f123d02d449437b4c7cfeef511346d1b64/kernel/loader.cpp#L647-L653)与手机版不同，其 [Mac 图形插件](https://github.com/tiann/iDroid/blob/834398f123d02d449437b4c7cfeef511346d1b64/scripts/build-gpu.sh#L135-L141)也依赖 reims-vGPU。WSM 将分三步验证。

1. **先测表面传递。** 两个测试任务用 Mach 端口共享 IOSurface，交替写入带帧号的 BGRA8 测试图。在 Windows 端核对行距、颜色、帧顺序与引用回收，覆盖生产者提前退出的情况。
2. **再测真实合成。** 实现 [IOMobileFramebuffer 显示服务](https://github.com/tiann/iDroid/blob/834398f123d02d449437b4c7cfeef511346d1b64/tools/fwprep/macos.go#L331-L353)及 IOHID 事件队列，先不发布加速器。记录 WindowServer 设备查询、交换请求、像素格式与呈现结果。用键鼠改变窗口内容，扣除[独立光标层](https://github.com/tiann/iDroid/blob/834398f123d02d449437b4c7cfeef511346d1b64/kernel/iokit.cpp#L3661-L3676)后比较前后图像。
3. **按失败位置决定图形工作。** 若已有交换请求却黑屏，先查格式、共享映射和帧同步。若确认合成器必须有 Metal 设备才能出帧，优先实现 WSM 用户态图形插件、IOKit 用户客户端与自有命令协议。用 D3D12 回放桌面需要的资源绑定、着色器、混合与同步操作，逐项核对回读。Metal 4 另按实际能力验收。

这一步要单独记录像素布局。iDroid 的 [Mac 显示偏好](https://github.com/tiann/iDroid/blob/834398f123d02d449437b4c7cfeef511346d1b64/tools/fwprep/macos.go#L1980-L1983)指出 WindowServer 可能输出双平面 10 位格式 `b3a8`。第一版显示端只接受单平面 BGRA8 时，应在帧记录中明确标出不支持的格式，并保留宽高、行距、平面数和提交者。呈现端读完后再允许生产者复用该帧，对等待超时及进程退出分别测试。

## 4. 依次验收

| 阶段 | 必须拿到的证据 |
|---|---|
| 执行原型 | 同一输入下解释器和 JIT 的寄存器、数据、输出、退出原因一致，异常定位到客体指令 |
| 程序装载 | 从自编静态 Mach-O 过渡到由 dyld 装载的动态程序，验证 16 KiB 页、arm64e 认证指针、线程与文件访问 |
| 多任务 | 两个任务传递端口和共享内存，销毁接收权后检查失效通知、等待者与资源回收 |
| 系统会话 | 记录真实 launchd 创建服务、一次完整 XPC 请求与响应、登录会话和 WindowServer 存活 |
| 交互桌面 | 通过 Dock 打开 Finder，拖动窗口，在 Terminal 写入带试验编号的文件。结束整个会话后重新启动并核对文件摘要 |

每轮记录系统构建号、执行器版本、各阶段耗时、首次失败的任务与客体 PC。首帧、可交互桌面、GPU 加速分别报告。性能比较单列首次翻译和热缓存结果，详见[转译器验证方法](03-translator.md)。
