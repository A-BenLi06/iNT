# X6 · Darwin 主线程指针读取

当前原生后端的 `WindowsMemory` 没有提供线程指针。这个独立探针用已有的 [environment 客体](../../../tests/guest/environment.c) 验证一条最小路径。客体两次经 Darwin 系统调用设置不同的线程指针，每轮都以 `MRS Xt, TPIDRRO_EL0` 和系统调用分别读回。

在 Windows 上先按项目说明构建对应平台的翻译宿主。实验使用同一份 Zig 工具链、x64 上已有的静态 Unicorn 库和项目的 Python 虚拟环境。在仓库根目录运行

```powershell
.venv/Scripts/python.exe -B tools/experiments/arm64/run.py
```

脚本重新构建并嵌入这份自有的无依赖 ARM64 夹具，先通过默认翻译宿主确认原始客体退出 0。实验进程仅在 Mach-O 指令区中把线程寄存器读取改为独立的 UDF 陷阱，沿用 `WindowsMemory` 的系统调用陷阱和页面保护，以及 `Process` 的线程指针设置与查询。对照组强制读取返回零，应在第一次比较时退出 10。实验组须退出 0，并记录两次设置、两次 MRS 和两次查询。

- x64 用 Unicorn 执行映射后的指令，以 Windows ARM64 上下文结构测试同一分派函数。另交叉构建并核对 ARM64 PE。报告中 `native_executed` 为 `false`，未验证 Windows ARM64 的异常投递、恢复或速度。
- Windows ARM64 直接调用嵌入的客体入口，并用 Windows 向量异常处理器分派已记录的陷阱。脚本在本机选择该路径，或可在真机上单独运行交叉构建的 `build/arch-arm64/tls-arm64.exe`。

产物和 `verification.json` 保存在 `build/arch-arm64/`。探针不接收外部程序，不提供隔离或多线程调度。真机通过也只验证本夹具的主线程路径。原版 IPA 的启动和交互仍需单独验证 dyld、共享缓存、ARM64e 等能力。生产后端保持原状。
