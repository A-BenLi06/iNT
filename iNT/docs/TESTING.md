# 测试与验收

在 PowerShell 7.3 或更新版本下，从仓库运行 `./build.ps1 -Test -Library` 准备 x64 宿主、客体探针和应用库。构建 ARM64 离线验证包时加 `-Arm64`，按 [README 固件说明](../README.md#运行开发原型)准备可信系统目录。需要跨进程服务时，另按 [WSM 构建说明](../tools/wsm/phase3/README.md)安装配套的桥和会话守护程序。

`test.ps1` 使用已有探针和构建产物。每次调用生成唯一的 `build/test-results/<ID>/results.json` 及各用例日志。使用 `-Case` 可在所选套件中限定用例名称。结果区分 `passed`、`failed` 和 `unavailable`。进程返回 0 表示所有选定用例成功，1 表示至少一项失败，2 表示没有失败但部分用例缺少条件。报告记录检出的源提交，二进制来源还需查对应构建记录。

当前交互和发行物实测在本机 Windows 10 x64 上进行。验证前台键鼠、文件拖放或输入法时使用项目自己的测试应用和临时应用库。报告标明实际平台、DPI 及测试路径。

```powershell
./test.ps1 -Suite Quick
./test.ps1 -Suite Kernel
./test.ps1 -Suite Framework -Sysroot .cache/sysroot
./test.ps1 -Suite Services -Sysroot .cache/sysroot -TrustSysroot .cache/trust-launch-24C69 -TrustChain .cache/public-netprobe/public-chain.plist
./test.ps1 -Suite Performance -Sysroot .cache/sysroot -AidokuIpa .cache/aidoku-local/Aidoku-v0.9-4.ipa
./test.ps1 -Suite SystemBoot
./test.ps1 -Suite SystemBoot -BootSysroot $bootRoot
./test.ps1 -Suite Platform
./test.ps1 -Suite Platform -PortableZip build/iNT-portable-win-x64-firmware.zip -Sysroot .cache/sysroot
```

| 套件 | 覆盖与运行条件 |
| --- | --- |
| Quick | T0 IPA 启动选项，需已有 Python 虚拟环境。 |
| Kernel | T1 Mach-O、Mach、VM、BSD、缓存及路径。 |
| Framework | T2 原版系统库与持久化，需系统目录及客体构建。 |
| Applications | T4 完整 Aidoku 回归、Aidoku/UTM Remote 并行强退，以及 Calculator 的 Win32 鼠标运算和重启历史。使用 `-AidokuIpa`、`-UtmIpa`、`-CalculatorIpa` 提供各自的固定版本。 |
| Services | T5 Foundation 自动重连、多服务授权、Hybrid 原版通知服务登记、并行独立剪贴板、临时 SecItem 和离线 trustd。各用例需对应的本地资产，WSM 会话用例要求 x64。 |
| Performance | T6 默认三轮 Aidoku 首帧，并保留原始指标。窗口交互需要运行下文的专用基准。 |
| SystemBoot | T8 验证客体 PID 1、启动授权、关键退出、独立可写数据卷、嵌套 PID、会话进程上限、exec 替换及父进程签名查询、注册共享内存、Jetsam 配置和 coalition 成员关系。x64 另执行私有 WSM bootstrap 继承探针。传入 `-BootSysroot` 后，额外用该完整固件根复测原版 launchd 启动检查点。 |
| Platform | T7 双架构 PE 和当前机器适用的运行测试。x64 上只验证 ARM64 的 PE 架构。 |
| Full | 上述所有套件。它是现有回归的集合，iNT 0.5 对照 [验收状态](IMPLEMENTATION_STATUS.md)逐项核对。 |

在包含 `/usr/sbin/notifyd` 的 iOS 27.3 固件上，可单独验收 Hybrid 登记。用 `tests/notify.py` 构建原版 libnotify 的调用探针。默认位置为 `build/notify/Bundle/notify`，可通过 `-NotifyProbe` 指定其他位置。测试在禁网的独立 WSM 目录中启动固件原版程序，核对组外拒绝、授权客体的公开查找、原版服务登记、请求入队和退出回收。

```powershell
./test.ps1 -Suite Services -Case notifyd-registration -Sysroot $systemRoot -NotifyProbe $notifyProbe
./test.ps1 -Suite Services -Case notifyd-revoke -Sysroot $systemRoot -NotifyProbe $notifyProbe
./test.ps1 -Suite Services -Case notifyd-roundtrip -Sysroot $systemRoot -NotifyProbe $notifyProbe
```

`notifyd-revoke` 在当前缺少事件发布器的独立目录中，确认原版 libnotify 等待同步回复后撤销调用方授权。验收要求客体收到 Mach send-once 通知、libnotify 返回服务不可用，以及原版工作进程被回收。

`notifyd-roundtrip` 按需单独执行。该用例要求两个授权探针通过同一个原版工作进程写入并读回状态，监听方实际收到通知。原版服务尚在等待事件发布器初始化时，报告保留已完成的登记证据并返回失败。

给 Platform 套件传入 `-PortableZip` 时，额外核验 ZIP 中每个文件的 SHA-256 和原生组件 PE 架构。在匹配架构的机器上同时提供 `-Sysroot`，会将本地 TapLamp IPA 传给隔离桌面上的解包版 Manager，确认该应用实际进入临时应用库。然后用包内 Python 启动同一个安装并核对首帧。运行验证需要 `build/TapLamp.ipa`，子进程的 PATH 仅含 Windows System32。

`$bootRoot` 指向包含原版 `/sbin/launchd`、`/usr/lib/dyld` 和启动所需系统服务的完整只读固件目录。x64 的原版启动回归使用已有 WSM 桥，关闭来宾网络，在本次总报告的 `original-boot/var` 创建可写卷。`original-boot/boot.json` 记录实际宿主摘要、固件 launchd UUID、预算、进程退出码和早期检查点结果。原始输出保存在同目录。只跑原版启动时，可直接调用 `tests/userspace.py` 并传入 `--evidence-dir`、`--timeout-ms 180000` 和 `--instruction-limit 1500000000`。完整桌面启动另由实际服务与图形会话的证据验收。

默认 System Mode 进程预算为 9，包含 PID 1。测试较大进程树时可给统一入口传入 `-BootProcessLimit 16`，或给原版启动探针和宿主传入 `--boot-process-limit 16`。有效范围为 2 到 64。预算减去 PID 1 后成为 Windows Job 的并发进程上限，客体父子进程通过 `kern.maxproc` 读取同一会话预算。报告的 `bootProcessLimit` 记录是否显式给了上限。[Windows Job 进程上限](https://learn.microsoft.com/windows/win32/api/winnt/ns-winnt-jobobject_basic_limit_information)

使用 `--evidence-dir` 时，`boot.json` 的 `observedMilestones` 按实际检查顺序保留已完成检查点。`spawnDiagnostics` 按已记录的拒绝原因、扩展编号和子进程表饱和比例列出计数，可随原始日志比较不同引导设置。每个计数对应一次日志事件，常驻服务的就绪状态需另有客体验收证据。

构建剪贴板探针后，运行 `./build/clipboard.exe --isolated-logon` 可在标准权限下要求通过真实 Win32 剪贴板往返。该模式使用新的临时登录会话和非交互窗口站，校验这些对象后才访问其剪贴板。创建失败时返回错误。它覆盖 Unicode 文本、换行转换、数据大小限制和剪贴板版本变化。应用前台焦点和键盘快捷键需要独立的交互桌面验收。[Windows 窗口站](https://learn.microsoft.com/windows/win32/winstation/window-station-and-desktop-creation)

查看真实窗口交互时，将下列基准跑在测试脚本创建的独立 Windows 桌面上，保留每轮数据，并分别看客体提交和宿主重绘。不同运行时、应用版本、显示尺寸或缓存条件的样本应分别报告。

```powershell
.venv/Scripts/python.exe -B tests/aidoku_benchmark.py .cache/sysroot .cache/aidoku-local/Aidoku-v0.9-4.ipa --window-settings --scroll --reactivate --repeat 3
```

运行连续两小时验收时，在同一隔离窗口每 10 分钟切换一次 Library 和 Settings，核对选中标签并记录进程提交内存、峰值、句柄数量及画面摘要。最后从窗口正常关闭应用。输出中的 `aidoku-stability` 行可按 JSON 读取。

```powershell
.venv/Scripts/python.exe -B tests/aidoku_benchmark.py .cache/sysroot .cache/aidoku-local/Aidoku-v0.9-4.ipa --window-settings --stability-seconds 7200 *> build/aidoku-stability.log
```

单独复测两款真实应用同桌面运行和强退后存活，可运行 `.venv/Scripts/python.exe -B tests/parallel_apps.py .cache/sysroot <Aidoku IPA> <UTM Remote IPA>`。测试临时安装两个固定公开版本，关闭网络，检查两个窗口的进程身份，在强退 UTM Remote 后验证 Aidoku 设置页并正常关闭。

T3 图形正确性可用 `tests/firmware.py`、`tests/lifecycle.py` 和 `tests/board.py` 按改动选择用例。系统启动、文件隔离和应用数据修改应使用临时目录及现有安全回归。输出保留在本地，固件、IPA 或应用私有数据不进入 Git。
