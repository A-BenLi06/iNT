# Darwin 兼容层

[项目设计与验证计划](02-design.md) · [AArch64 转译器](03-translator.md) · [实现与单元测试](../src/darwin.rs)

Phase 2 的 [DarwinProcess](../src/runtime.rs) 使用统一的 16 KiB `VmSpace` 和 Dynarmic 执行真实 CLI。它实现了单进程启动所需的 BSD 调用、Mach 陷阱和一部分同步 MIG 请求。[集成测试](../tests/macho_loader_and_mig.rs) 使用客体 SVC 检查 `mach_msg2_trap`。装载器在 `apple[]` 中以 WSM 扩展键 `dyld_shared_cache_uuid` 提供缓存标识。

下文记录 Phase 0 的差分测试模型。每个 `Darwin` 实例只表示一个任务。它拥有两条标准输出缓冲区和一张端口表，使用调用方提供的 `Cpu` 和 `Memory`。可在仓库根目录运行 `cargo test --lib darwin` 复核下面的行为。这些单元测试直接操作寄存器和内存。

## 1. 调用入口与返回值

执行器先把 PC 推到下一条指令，再调用 `Darwin::svc`。只识别 `svc #0x80`，其他立即数报告执行错误。`x16` 低 32 位按有符号整数解释，负数选择 Mach 陷阱，BSD 调用取低 16 位编号。`x16` 为零时，BSD 编号改取 `x0`，参数从 `x1` 开始。

| BSD 编号 | 已实现行为 |
|---|---|
| 1 · `exit` | 把退出码交还执行器，由它结束本次运行 |
| 4 · `write`，397 · `write_nocancel` | 文件描述符 1、2 分别写入 `stdout`、`stderr`。检查长度与来宾地址，返回写入字节数。尚无阻塞和线程取消 |
| 20 · `getpid` | 返回测试用的固定 PID 100 |

正常返回时，BSD 把结果放在 `x0` 并清除 NZCV 的 C 位。失败时置 C 位，`x0` 返回正的 Darwin 错误码。两种情况都清零 `x1`。无效描述符、越界访存、长度超过 `INT_MAX`、未知调用分别返回 `EBADF`、`EFAULT`、`EINVAL`、`ENOSYS`。Mach 只改 `x0`，保留标志位，未实现的陷阱返回 `KERN_NOT_SUPPORTED`。

编号与调用约定参照 Apple XNU 固定提交 `f6217f8` 的 [BSD 调用表](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/kern/syscalls.master)、[ARM64 返回路径](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/dev/arm/systemcalls.c#L468-L531) 和 [Mach 陷阱表](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/osfmk/kern/syscall_sw.c#L122-L186)。该提交用来核对接口，未确认其与目标系统构建逐项相同。

## 2. 端口名与权利

端口名是当前任务内的 32 位值。本版按顺序分配，不复用已经释放的名字。涉及目标任务的操作只接受有效的自身任务端口。

| 陷阱 | 本版范围 |
|---|---|
| -26 · `mach_reply_port` | 每次创建带接收权的新端口 |
| -27、-28、-29 | 分别取线程、任务、宿主自身端口。同一对象重复获取时增加发送权的用户引用计数 |
| -16 · `allocate` | 创建接收权、端口集或失效名称。只保留端口集的名称与类型 |
| -21 · `insert_right` | 仅支持同名 `MAKE_SEND`（20）与 `COPY_SEND`（19） |
| -18 · `deallocate`，-19 · `mod_refs` | 释放一次发送权或失效名称引用，或按指定类型调整引用计数 |
| -76 · `type` | 向来宾内存写入 32 位权利掩码 |

例如，端口既有接收权又有两个发送引用。执行 `mod_refs(RECEIVE, -1)` 后，队列随接收权销毁，原名保留两个失效引用。两次 `deallocate` 后查询该名称会返回 `KERN_INVALID_NAME`。参见 [端口类型](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/osfmk/mach/port.h) 与 [端口操作](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/osfmk/ipc/mach_kernelrpc.c)。

## 3. 同任务消息

`-31` 对应 `mach_msg_trap`。`x0` 至 `x6` 依次为缓冲区地址、选项、发送长度、接收容量、接收端口名、超时值及通知端口。支持发送（1）、接收（2）和先发后收（3）。发送阶段完成后，接收失败不会撤回发送。

- 发送只接受 `COPY_SEND`，要求 24 字节头、总长按 4 字节对齐，回复端口和 voucher 均为零。长度以陷阱参数为准。每条最多 64 KiB，每端口最多 5 条，先进先出。
- 接收时把目的端口名写入 `msgh_local_port`，`msgh_remote_port` 清零，`msgh_bits` 变为 `17 << 8`。消息 ID 与正文保持原样。24 字节头加 4 字节正文的 `msgh_size` 为 28，另有 8 字节格式 0 尾部，接收容量至少要 36 字节。容量不足返回 `MACH_RCV_TOO_LARGE` 并消费该消息。
- 零超时发送用 `0x11`，零超时接收用 `0x102`。队列满或空时分别报告发送或接收超时。未指定超时且必须等待时返回 `KERN_NOT_SUPPORTED`。非零定时等待、通知、复杂描述符、附带权利和其他选项均未实现。

可用单元测试 `inline_messages_are_copied_and_received_in_order` 检查队列寿命。先发送一条消息，再修改源缓冲区并发送第二条。第一次接收应读到修改前的正文。随后释放最后一个发送引用，只要接收权仍在，第二条消息就能正常读出。再次接收时，零超时请求应立即报告队列为空。

协议字段与错误码见 [XNU message.h](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/osfmk/mach/message.h)。以上长度和队列限制描述 WSM 当前实现。

## 4. Phase 3 会话与端口生命周期

[会话服务](../src/session.rs)通过本机回环连接收发有长度上限的控制消息，启动时为会话生成随机令牌。每个连接对应一个任务，服务端分配客体 PID 和独立的端口名称表。单命令模式下，`wsm run` 在父进程托管服务，通过 Windows 的 `std::process::Command` 创建工作进程。多任务模式由宿主调用 `Session::start` 启动独立的 `wsm-sessiond`，再用 `Session::configure` 向各工作进程提供连接信息。测试使用 `publish` 和 `lookup` 交换初始发送权，客体 `launchd` 的服务发现留到 Phase 4。

[端口内核](../src/ipc/kernel.rs)持有任务和端口对象。发送时根据当前任务的权利解析目的地、回复端口和端口描述符。权利变更与消息入队一起生效。端口集可以重叠，接收时选择各成员队首中最早入队的消息，并返回实际成员名。接收方写入客体内存失败时，服务端回收此次交付的权利。断连检测和阻塞等待分别运行，工作进程遭到强杀时，服务端仍可清理队列、递归销毁队列里的接收权、唤醒等待者，并向登记方发送 `MACH_NOTIFY_DEAD_NAME`。

[共享映射](../src/shared.rs)使用具备随机名称的 Windows 文件映射。控制消息携带映射引用，客体只看到自己地址空间里的指针。对于 `MACH_MSG_VIRTUAL_COPY`，WSM 将页对齐、整页且可读写的普通范围提升为双向共享映射。再次发送同一完整范围会沿用该映射。非整页、只读、现有映射的部分区间和物理复制使用字节快照。接收方打开映射并确认后，服务端释放中转引用。每个进程保留自己的视图，直到最后一个别名解除。

[Mach 分派](../src/runtime/mach.rs)处理 `mach_msg`、`mach_msg_overwrite` 和 `mach_msg2`。用户端口按队列收发，内核端口按同步 MIG 处理。支持常用主机和任务信息、时钟、信号量、匿名 VM 分配与映射、同任务重映射。内联消息上限为 64 KiB，默认队列长度为 5。当前每个工作进程只有一条客体执行线程，尚未提供延迟内核回复、跨任务任意地址重映射或完整 voucher 支持。
