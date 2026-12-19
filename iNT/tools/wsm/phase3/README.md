# 可选 WSM 会话与跨任务 Mach IPC（Windows x64）

在仓库根目录使用 PowerShell 7.3 以上、Visual Studio MSVC x64、Rust 1.90 x86_64-pc-windows-msvc 及 Cargo。只构建 IPC 组件时无需 Dynarmic。下面的命令把会话服务和 DLL 复制到已有宿主旁。

```powershell
pwsh -NoProfile -File tools/wsm/phase3/build.ps1 -RuntimeOnly -OutputDirectory build
```

### 多服务目录与显式客户端授权

调试协调器可以用 `phase3-sessiond.exe --catalog PATH` 启动目录模式。JSON 中的 `services` 是 `{name, arguments}` 条目数组，`arguments` 是同目录原生 iNT 宿主的参数列表，包含固件、私有数据目录、来宾可执行文件及其参数。目录由可信 Windows 协调器编写。`clients` 是 `{id, services}` 条目数组，为每个客户端入口明确列出可以查询的名称。目录限 16 项服务和 32 个客户端入口。支持空查询授权、多个客户端入口共享同一服务和一个入口查询多个服务。

守护进程在启动管道返回客户端 ID 到会话凭据的 JSON 字典。协调器将对应凭据作为 `WSM_SESSION` 传给授权宿主，并在其 `IUWP_IPC_SERVICES` 中列出要经 WSM 查询的逗号分隔名称。名称列表仅控制路由，权限来自服务端按凭据绑定的授权。普通应用库启动会剥离这些环境变量。监听端凭据只发给各自受管进程。仅能登记自己的名称。已登记服务端口的权利仅限登记与授权查询产生，其他会话端口和一次性回复权仍可按既有 Mach 规则传递。符号 `phase3_named_service` 需要配套更新 DLL 和宿主。

第一个排队请求触发相应服务启动。崩溃时只回收该服务自己的连接，必要时由同名实例重新接收。如果服务启动预算耗尽，撤销该服务端口和后续查询。其他名字保有各自的任务、队列和代次。可信协调器可经标准输入发送一行 `retire 服务名`，撤销该名称、已有发送权和待处理消息并回收对应工作进程。关闭标准输入会回收整个目录的工作进程。旧 `--service` 客户端及剪贴板监督方式仍使用原单行凭据协议。当前授权使用可信启动协调器的会话凭据，未与 Windows 或跨用户凭据绑定。

使用 `tests/named_session.py <sysroot> --catalog` 复测原版 Foundation 的请求与回复、客户授权、撤销和其他服务继续运行。使用 `--on-demand` 复测旧单服务接口。

协调器发送 `revoke 客户端ID` 时，目录会撤销该客户端的连接授权和未交付请求。如果某项服务已没有任何客户端授权，目录立即撤销这个服务端口并回收工作进程。只要服务仍有一个授权客户端，就继续使用现有工作进程。

### 成组启动已授权的桌面应用

在 Manager 为每个待启动应用的当前安装版本选择「独立进程」剪贴板模式，再以可信 Windows 启动器传入已安装的 Bundle ID。

```powershell
python tools/ipa.py run-pasteboard-group --sysroot .cache/sysroot com.xsxs18.FileManager fr.catnotes.app
```

成组启动适用于 2–16 个不同应用，沿用标准 x64 宿主和安装库。一个监督器在应用请求通用板时按需启动对应的 pasted 工作进程。各工作进程使用独立的服务名、持有者和来宾剪贴板。单独打开应用并选择「独立进程」时，由单服务监督器负责。运行中撤销保存的权限或切换安装版本时，启动器下次检查会撤销相应名称和工作进程。其余应用继续运行。目录的应用和 pasted 工作进程以禁网模式启动。按 Ctrl+C 时，启动器先通过正常的 Win32 窗口关闭流程结束应用，再结束服务监督器。没有窗口或无法在关闭期限内结束的宿主由启动器回收。[Windows 进程组说明](https://learn.microsoft.com/en-us/windows/win32/procthread/process-creation-flags)

### 独立 trustd 的专用会话

新版 x64 宿主在首次受支持的证书评估时启动工作进程。需要同时更新宿主和 DLL。运行 `tests/public_trust.py` 的离线回放时，传入含有原版 trustd 和证书资源的系统目录及已保存的公开证书链。测试核对两个 Windows PID 和 WSM 任务号，连续请求复用同一个服务。无需另启 phase3-sessiond。

`private.patch` 让 WSM 875f781 的会话帧支持继承的管道句柄。`trust.rs` 在工作进程内创建独立的 WSM Kernel，服务任务登记 com.apple.trustd。应用侧的 Client 通过管道接入另一个任务。此会话没有 TCP 监听端口，不读取 WSM_SESSION。桥使用 COPY_SEND 和 MAKE_SEND_ONCE 发出请求，服务以 MOVE_SEND_ONCE 回复。两端检查消息类型、接收端口和发送任务。应用中的异步队列保留客体原始回复权和截止时间。当前只中转原有 ioswine 信任桥支持的内联 op 8，未将客体的完整引导端口空间跨应用共享。

### System Mode 启动端口权

`phase3_boot_root_v3` 创建独立的 System Mode WSM 内核。`phase3_boot_copy_send_v3` 把宿主已持有的普通发送权复制到新任务，随 Windows 进程启动传递专用管道和新任务自己的端口名。`phase3_boot_attach` 校验该任务确实持有发送权。Windows 启动器通过显式句柄列表传递管道，在客体 dyld 启动前安装 bootstrap 端口或继承登记槽。

当登记槽和 bootstrap 指向两个不同的接收端口时，`phase3_boot_copy_send_v4` 在同一把锁下校验两个发送权和子进程的审计身份，再为同一个新任务分配两个独立别名。任一授权失败时，工作进程不取得任何新权利。该版桥提供队列长度查询，宿主可在接收权移交前检查就绪状态并保留待收消息。单端口仍可使用 v3 接口。

宿主创建任务时绑定客体 PID、UID、GID 和审计代数。成功 exec 时，`phase3_boot_exec` 只更新该 worker 已绑定任务的代数。调用通过宿主继承的私有管道传递，TCP 接口拒绝此请求。Mach 审计尾部保留入队时的身份。`phase3_boot_received_audit_v2` 将快照传给宿主，System Mode 需配套更新宿主和 DLL。WSM 传输任务号继续用于连接与端口权利。审计登录会话待实现。

x64 的 `tests/cache.py SystemRoot` 在独立 Windows 子进程验证标准 Mach 请求、一次性回复和退出。凭据夹具通过消息的审计尾部查询子进程签名，核对成功 exec 后旧令牌失效、新令牌可用。

### Hybrid 单服务授权

`phase3_boot_grant_service_v1` 复用发送权复制、任务审计身份和继承管道，并将租约交给受信协调器。应用得到自己的发送权和管道，租约留在协调器。释放租约时复用 WSM 的任务撤销，移除该应用的权利与未投递请求。私有管道在收到撤销后的请求时结束。应用在下一次同步接收轮询或发送权健康检查时感知关闭。其他授权仍通过同一工作进程服务。`build/trust_ports.exe --hybrid-notify` 用配套 DLL 核对等待、空闲和接入前撤销。

完整验证需要先完成[实验宿主构建](../README.md)。

```powershell
pwsh -NoProfile -File tools/wsm/phase3/build.ps1
# 需要复核上游三个测试集时增加 -UpstreamTests
```

## 按需启动单个应用服务

可信启动器通过私有管道运行 `phase3-sessiond.exe --service <服务名> <监听宿主参数…>`。参数原样交给守护进程同目录下的 `iuwp.exe`。服务名使用与宿主相同的 ASCII 范围，不接受 com.apple 命名空间。标准输出第一行是仅供客户端使用的 WSM_SESSION，启动器只向授权客户端传入该值和 IUWP_IPC_SERVICE。请勿记录管道内容。标准错误包含监听进程的诊断和启停 PID，关闭标准输入会结束会话及仍在运行的监听进程。

守护进程在启动监听端之前将自身加入一个私有 Windows 作业对象，启用 `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`。作业句柄仅由守护进程持有，监听端从创建时起即属于该作业。若作业创建或加入失败，启动器不会收到就绪信号。独立客户端不加入此作业。传输断开时，宿主停止轮询失效会话，清理远程权利并保留本地接收权。单个 Mach 请求错误不会触发整条连接的清理。

`managed.patch` 复用 WSM 的认证、任务空间和条件变量。服务端单独使用另一个认证入口，两者共享一个内核。普通客户端的 Publish、CheckIn 和无关名称查询由内核拒绝。仅当保留的服务队列有消息且当前没有监听进程时，`managed.rs` 才启动一个工作进程。对同一未消费消息最多启动三次，连续三次短时异常退出也会终止监督。当前按入口分配角色，不验证程序签名，不提供完整沙箱。不要把监听端的参数交给客体控制。

## 接入与边界

- [WSM 875f781](https://github.com/teamCreating/wsm/tree/875f7815d13b744dede55eb4701d214bb811a7cf) 归档以 SHA-256 校验。脚本在 `.cache/wsm-phase3` 内编译上游 session、ipc（含 kernel、queue、message）、shared、vm 和 wsm-sessiond 入口。sender.patch 让内核在入队时附加会话任务号，接收时传给 audit trailer。DLL 与守护进程需要一起更新。
- `restart.patch` 在同一 WSM 内核中增加原子 CheckIn。守护进程可用 `IUWP_KEEP_SERVICE` 指定一个完全匹配的服务名。接收任务断开时，若仍有其他任务，守护进程暂存该服务的接收权和原队列。其他端口正常销毁，显式销毁服务端口不触发保留。重复登记和携带同一端口别名的接管请求会失败。最后一个任务离开时递归释放队列和在途权利。该功能要求宿主、DLL、sessiond 一同更新。服务名限制不验证新监听者的身份，只能在互信的专用会话内使用。
- 每次运行由 Session 启动服务，Session::configure 为子宿主传入临时 WSM_SESSION。宿主按 IUWP_IPC_SERVICE 精确匹配服务。独立剪贴板模式额外将 com.apple.pasteboard.pasted 的查询映射到 org.iuwp.private-pasted，监听进程只能登记后者。不要将会话参数写入命令行或日志。服务名限 127 字节以内的 ASCII 字母、数字、点、连字符和下划线，排除 com.apple 系统服务和宿主显示服务。仅限可信程序。共享会话不提供不可信包的隔离边界。
- 复用 iUWP 的 launchd check-in、lookup、mach_msg、mach_msg2、端口集、kqueue、接收超时和 MIG 连接归属检查。各进程独立分配客体端口名，WSM 处理跨任务权利与传输。服务端通过消息获得连接的接收权，客户端保留发送权。常规本地消息沿用原本的队列。支持普通内联消息、一次性回复和 XPC 握手的端口描述符。共享端口每 3 毫秒非阻塞轮询，非零发送超时由 WSM 处理。暂未覆盖完整通知语义或 Windows ARM64。
- 自带 echo.c 不使用私有 SVC。它通过任务特殊端口获取 bootstrap，发送 ioswine 格式的注册和查找字典，跨进程交换不同长度的消息，校验私有回环、端口类型、发送者和一次性权利消费。Unicorn 和 Dynarmic 各自承担服务端及客户端角色。verify.exe 还会等待未读的跨进程消息同时持有 OOL 映射与接收权，再强制结束服务端。客体经端口集接收一次 MACH_NOTIFY_DEAD_NAME，查询未订阅的转移端口并复用取消订阅时取回的一次性回复权。验证器检查任务、端口、消息、映射和等待者计数回到基线，并核对 sessiond 句柄数没有增加。
- `generation.patch` 在托管服务断开或销毁时更新实例编号。剪贴板快捷键首次授权时允许服务尚未启动，执行传输时要求同一实例持有接收权。请同时重建宿主、DLL 和守护进程。
- vectors.patch 用 WSM Packet 携带 mach_msg2 的辅助向量，校验 8 到 1024 字节的长度和保留字段。宿主与桥通过 phase3_v3_message 传递向量，需配套更新。VM_COPY 内存项通过 WSM OOL 快照传输，接收端重建本地内存项和原始保护位，不向客体暴露内部标志。每个内存项在传输时额外占用 4 字节描述符空间，仍受 64 KiB 消息上限约束。
- 跨任务 OOL 每条消息最多 16 MiB，最多 64 个非空区段。先校验客体地址和权限，再将内容快照到 WSM 的 SharedMapping，提交成功后才按 deallocate 标志释放源页。接收方直接映射完整页区段，非整页长度则复制到独立的零填充页。映射按客体内存预算分配，只允许读写，支持部分解除映射。普通 OOL 不暴露发送方原始内存，也不保留其页内偏移。echo.c 检查 16 MiB 逐页内容、失败回滚、源端隔离、17 字节尾页和回收。
- DLL 暂存区初始 R、最大 RW。原 probe_map 将上限设为当前权限，直接切换新版 VM 会阻止合法的 R→RW。迁移 CPU 桥时需要从 Page.maximum 单独传递上限。原 CPU 桥与 sources.lock 保持原版本。
- 上游三个测试集单独链接已有 Dynarmic 静态库。强退死亡通知和系统句柄回收也在上游测试覆盖。

WSM 及本组件采用 GPL-3.0-only。Cargo.lock 固定 IPC 层依赖。Windows x64 的 Cargo 元数据显示依赖均可选 MIT，unicode-ident 另含 Unicode-3.0。分发时需保留相应许可、声明和 GPL 对应源码。CPU 宿主相关依赖沿用[原实验说明](../README.md)。
