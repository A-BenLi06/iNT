# WSM Phase 3 跨任务验证（Windows x64）

先完成[现有实验宿主构建](../README.md)，再从仓库根目录运行。需要 PowerShell 7.3 以上。

```powershell
pwsh -NoProfile -File tools/wsm/phase3/build.ps1
# 需要复核上游三个测试集时增加 -UpstreamTests
```

脚本校验 [WSM 875f781](https://github.com/teamCreating/wsm/tree/875f7815d13b744dede55eb4701d214bb811a7cf) 归档 SHA-256，在 `.cache/wsm-phase3` 内构建。它用 Git HEAD 的 src 副本生成两份临时宿主。日常宿主、原有 Dynarmic DLL 与 sources.lock 保持不变。仅限可信测试程序。

- DLL 和独立守护进程直接编译上游 session、ipc（含 kernel、queue 和 message）、shared 与 vm，复用 wsm-sessiond 入口。每次验证由 Session 启动服务，两个 Windows 进程用同一会话分别运行同一个 ARM64 Mach-O，交换角色后再执行。两端分别返回 77 和 78，观察连接确认任务、端口、消息、映射和等待者计数恢复。
- 实验 SVC -20001 仅供分配共享收件端口、发布和查找固定服务。收发走标准 mach_msg (-31) 和 mach_msg2 (-47)。两者复用 Ports 的参数解析，每个进程在本地名字空间预留共享端口别名，转换后调用 WSM Client::mach_msg。分配、发送和接收都不把 WSM 原始端口号交给客体。成功发送回复后移除一次性别名。
- 客户端用 mach_msg2 寄存器头一次发送并接收，服务端用 mach_msg 分别接收和发送。每个任务也在同一会话内测试本地端口回环。本地消息仍走原队列。共享请求不能携带本地回复权，也不能把两种队列合并在一次调用里。仅支持 28 字节内联请求与回复、8 字节尾部和同步等待。接收会阻塞宿主线程。
- 映射按初始 R、最大 RW 建立。原 probe_map 将当前权限同时当作上限，直接切换新版 VM 会阻止合法的 R→RW。迁移时需要从 Process 的 Page.maximum 单独传递上限。未调整旧的 CPU 桥，也未放宽上游权限检查。
- 上游测试单独链接已有 Dynarmic 静态库，适配缓存内的构建脚本。16 MiB OOL、强退死亡通知和系统句柄回收只在上游测试覆盖。本地尚未桥接客体 OOL 地址、向量、完整端口生命周期和通用服务发现。尚未验证 Windows ARM64，也不提供不可信应用隔离。

WSM 及本实验采用 GPL-3.0-only。本目录 Cargo.lock 固定 IPC 层依赖。Windows x64 的 Cargo 元数据显示依赖均可选 MIT，unicode-ident 另含 Unicode-3.0。分发时需保留相应许可、声明以及 GPL 对应源码。CPU 宿主相关依赖沿用[原实验说明](../README.md)。
