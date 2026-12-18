# WSM Phase 3 跨任务验证（Windows x64）

先完成[现有实验宿主构建](../README.md)，再从仓库根目录运行。需要 PowerShell 7.3 以上。

```powershell
pwsh -NoProfile -File tools/wsm/phase3/build.ps1
# 需要复核上游三个测试集时增加 -UpstreamTests
```

脚本校验 [WSM 875f781](https://github.com/teamCreating/wsm/tree/875f7815d13b744dede55eb4701d214bb811a7cf) 归档 SHA-256，在 `.cache/wsm-phase3` 内构建。它用 Git HEAD 的 src 副本生成两份临时宿主。日常宿主、原有 Dynarmic DLL 与 sources.lock 保持不变。仅限可信测试程序。

- DLL 和独立守护进程直接编译上游 session、ipc（含 kernel、queue 和 message）、shared 与 vm，复用 wsm-sessiond 入口。每次验证由 Session 启动服务，两个 Windows 进程用同一会话分别运行同一个 ARM64 Mach-O，交换角色后再执行。两端分别返回 77 和 78，观察连接确认任务、端口、消息、映射和等待者计数恢复。
- 客体通过实验 SVC -20001 显式选择共享服务。每个 Process 独占一个 Client 和暂存 VmSpace。只接收固定服务名和 28 字节内联消息，接收缓冲再含 8 字节尾部。消息由 Client::mach_msg 处理。普通 Mach 陷入仍交给本地 Ports，未引入上游 runtime/mach.rs 对 CPU 和运行时的依赖。同步接收会阻塞该宿主线程。
- 映射按初始 R、最大 RW 建立。原 probe_map 将当前权限同时当作上限，直接切换新版 VM 会阻止合法的 R→RW。迁移时需要从 Process 的 Page.maximum 单独传递上限。未调整旧的 CPU 桥，也未放宽上游权限检查。
- 上游测试单独链接已有 Dynarmic 静态库，适配缓存内的构建脚本。16 MiB OOL、强退死亡通知和系统句柄回收只在上游测试覆盖。本地仍需桥接真实客体 OOL 地址、端口生命周期和标准 mach_msg 路由。尚未验证 Windows ARM64，也不提供不可信应用隔离。

WSM 及本实验采用 GPL-3.0-only。本目录 Cargo.lock 固定 IPC 层依赖。Windows x64 的 Cargo 元数据显示依赖均可选 MIT，unicode-ident 另含 Unicode-3.0。分发时需保留相应许可、声明以及 GPL 对应源码。CPU 宿主相关依赖沿用[原实验说明](../README.md)。
