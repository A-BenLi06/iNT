# Aidoku 性能基线

2026-12-18 在 Windows 10 22H2 x64、Xeon E3-1275 v5、iOS 27.3、Aidoku 0.9-4、390×844 的独立 Win32 桌面验证。源基线为 `704fb25`，宿主 SHA-256 为 `FD91B231B705DB13D23CD23B819C329A7670F2FBBFB85F28B5CE5F8F0D2A3F9A`，UIKit 桥 SHA-256 为 `06A798DEA452C07E4DC1831DE2795C5B760C57478D5D65CA634BDDA02216EB01`。

| 指标（秒） | 第 1 轮 | 第 2 轮 | 第 3 轮 | 中位数 |
| --- | ---: | ---: | ---: | ---: |
| 进程启动至首次观察到客体提交 | 19.515 | 14.596 | 12.892 | 14.596 |
| 设置点击至客体提交 | 15.077 | 12.670 | 12.854 | 12.854 |
| 松开至开始合成 | 13.798 | 11.352 | 11.809 | 11.809 |
| 开始合成至客体提交 | 0.360 | 0.464 | 0.427 | 0.427 |
| 开始处理拖动至首次滚动提交 | 0.924 | 0.909 | 0.804 | 0.909 |
| 复用窗口至读回设定页画面 | 0.130 | 0.130 | 0.211 | 0.130 |
| 激活窗口至读回设定页画面 | 0.101 | 0.098 | 0.126 | 0.101 |

每轮设置页 RGB 哈希一致（`9f0142992a3b1939`），拖动后画面均有变化。360 毫秒拖动期间每轮客体提交数为 0。启动使用临时应用库和自然缓存，唤回未计入 Windows Shell 查找快捷方式。实际显示帧率须结合客体提交与 Windows 呈现测量。复测命令见[测试入口](TESTING.md)。原始日志为本地 `build/aidoku-0.5-baseline-704fb25-window.log`。

## Unicorn 翻译与执行分解

```powershell
.venv/Scripts/python.exe -B tests/aidoku_benchmark.py .cache/sysroot .cache/aidoku-local/Aidoku-v0.9-4.ipa --window-settings --profile-translation
```

该参数只对 Unicorn 生效。通过已有 UIKit 阶段标记报告累计耗时。Unicorn 2.1.4 的 `tb_gen_code` 用现有 QEMU 时钟记录代码生成及其中的取指、缓存和页表工作，包括异常退出。宿主另计来宾中断与系统调用、调度和阻塞等待。执行与分派为仿真时间扣除翻译和中断后的余额，仍包含块查找、翻译块链接、内存访问与相关回调。它尚未把宿主机器码执行和各项分派成本分开。启动计时从宿主进入应用执行函数开始，早于客体代码，晚于测试脚本创建进程。

一次 Windows 10 x64 隔离桌面测量采用 iOS 27.3、Aidoku 0.9-4、390×844。未开启逐 PC 采样或系统调用追踪。数字为秒，四舍五入。

| 区间 | 墙钟 | 翻译 | 翻译块数量 | 执行与分派 | 中断及系统调用 | 阻塞等待 | 调度与其他宿主工作 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 开始应用执行到首帧 | 17.679 | 4.698 | 395,960 | 11.671 | 1.183 | 0.000 | 0.128 |
| 点击取出到抬手处理结束 | 0.881 | 0.223 | 22,095 | 0.637 | 0.014 | 0.000 | 0.007 |
| 抬手到开始合成 | 14.316 | 1.600 | 134,050 | 11.993 | 0.591 | 0.000 | 0.131 |
| 开始合成到提交 | 0.413 | 0.047 | 4,251 | 0.295 | 0.068 | 0.000 | 0.003 |

首帧前翻译占所测区间的 26.6%。整个点击至提交的 15.610 秒中，翻译占约 12%。因此先用执行与分派的细分计数决定这部分的优化，再复测同一应用。单轮插桩用来建立耗时归因，尚未验证优化收益、时钟插桩开销或实际显示帧率。原始结果在同一工作树的 `build/aidoku-translation-cost.log`。

## CPU 与增量纹理像素对照

Windows 10 x64、iOS 27.3、Aidoku 0.9-4、390×844。以受控初始数据分别安装两次，使用同一宿主和 UIKit 桥，在两条路径均切换到设置页并等待两帧。仅增量组设置 `IUWP_RETAINED_WINDOWS=1`。对设置页的 329,160 个 RGB 像素逐点比较，差异为 0，双方 SHA-256 均为 `e8644945aac7fcf95cc4452e1a47eb2031efce019d0b2517c4f9ad25ee71c0b8`。

这里验证的是宿主抓取的应用画面，滚动过程中实际的 DWM 显示帧率另测。本地两份原始 BMP 保存于 `build/aidoku-layer-reference-32656`。

## Unicorn 分支查找分解

同一 Aidoku 基准可加 `--profile-dispatch`。诊断仅在启用后生成带计数的查找代码。BR、BLR 和 RET 含各自的认证变体。通用类包括通过查找进入的跨页直接跳转。快速命中表示原叶子助手命中，回退命中可经完整状态选择和任一缓存级，退回循环表示未找到可直接进入的块。外层 C 循环另计查找、未命中和尝试建链。已连接的直接跳转不会调用查找助手，也不会记为建链尝试。

在 Windows 10 22H2 x64、Xeon E3-1275 v5、iOS 27.3、Aidoku 0.9-4、390×844 隔离桌面上运行一轮。原始记录在工作树 `build/aidoku-dispatch-6f91554.log`。设置页 RGB SHA-256 前缀为 `e8644945aac7fcf9`。

| 区间 | 分支 | 快速命中 | 回退命中 | 退回循环 |
| --- | --- | ---: | ---: | ---: |
| 首帧前 | 通用 | 29,502 | 2,342 | 1,284 |
| 首帧前 | BR | 0 | 8,643,615 | 20,404 |
| 首帧前 | BLR | 0 | 1,358,510 | 8,575 |
| 首帧前 | RET | 14,213,436 | 889,935 | 165,106 |
| 抬手至合成 | 通用 | 647,239 | 4,010 | 278 |
| 抬手至合成 | BR | 0 | 17,054,786 | 3,906 |
| 抬手至合成 | BLR | 0 | 2,305,532 | 5,419 |
| 抬手至合成 | RET | 25,019,834 | 989,542 | 65,154 |

抬手至合成共约 4,610 万次生成代码查找，RET 的叶子助手命中率为 96.0%。BR 和 BLR 的目标几乎都经回退找到。该区间外层循环只有 227,247 次查找，含 134,003 次未命中与 112,755 次建链尝试。现有叶子助手会把动态 BTYPE 交给通用路径。在快路径复用 `cpu_get_tb_cpu_state` 的精确 BTYPE 选择应优先验证。计数没有给出单次调用耗时，插桩轮也受同期构建影响，不能用于推断提速或已建链跳转总数。

### AArch64 动态 BTYPE 快速查找

快速与通用查找共用 Unicorn 2.1.4 原有的 BTI 能力判断和动态 BTYPE 合成。快速路径逐项比对已有翻译块键并检查失效标志。调试与单步继续走原有完整状态计算。

同一应用和窗口任务的抬手至合成区间如下。设置页 RGB SHA-256 前缀仍为 `e8644945aac7fcf9`。

| 指标 | 原路径 | 共享 BTYPE 键 |
| --- | ---: | ---: |
| BR 快速命中 | 0 | 16,793,161（98.46%） |
| BLR 快速命中 | 0 | 2,191,474（94.98%） |
| BR 和 BLR 回退命中 | 19,360,318 | 369,037 |
| BR 和 BLR 退回循环 | 9,325 | 9,330 |
| RET 快速命中 | 25,019,834 | 24,999,231 |
| 外层循环查找 | 227,247 | 227,149 |

BR 和 BLR 的回退命中减少约 98.1%。这两次插桩轮的同期负载不同，墙钟仅留在原始日志。候选原始记录位于工作树 `build/aidoku-btype-dispatch.log`。

随后关闭诊断，用 `--window-settings --compare <基线宿主> --repeat 2` 按下列顺序复测。使用相同桥、IPA 和固件，四轮各用独立临时应用库。持续和短时并行构建在不同阶段与测试重叠。四轮完整 RGB SHA-256 由测试逐一比对并通过。

| 顺序 | 宿主 | 进程启动至首帧（秒） | 抬手至提交（秒） |
| --- | --- | ---: | ---: |
| 1 | 基线 `e38c597` | 16.543 | 26.191 |
| 2 | BTYPE `818527b` | 28.786 | 20.164 |
| 3 | BTYPE `818527b` | 19.266 | 14.280 |
| 4 | 基线 `e38c597` | 16.065 | 12.324 |

首次启动两组趋势与设置操作首轮不同，设置操作两轮的差值方向也相反。当前证据确认 BR/BLR 查找路径改善，端到端耗时仍需在相同宿主负载下复测。原始结果位于工作树 `build/aidoku-btype-abba.log`。

## 首帧前的共享缓存文件读取

本机 iOS 27.3 有 87 个 dyld 缓存和子缓存文件及 119 段映射。23 个 slide-start 表总计 77,486 字节，最大 14,262 字节。原版路径一次按需获取 16 KiB 客体页，再为需要重定位的页读取一个 2 字节的 slide-start 项。原路径的诊断轮在首帧前累计执行 10,604 次整页读取，计时 1.730 秒。1,786 次 slide-start 读取只占 37.893 毫秒，因此先优化整页读取的定位开销。

共享缓存改用同步 Win32 文件句柄。按需读取的 64 位偏移直接交给 `ReadFile`，省去独立定位调用。范围校验、短读错误、认证和页权限沿用现有路径。 [Microsoft ReadFile 说明](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-readfile)

对照使用同一份 Aidoku v0.9-4、UIKit 桥、iOS 27.3 和 Unicorn 静态库，宿主两版只有文件读取实现有别。Windows 10 x64 隔离桌面为 390×844，每次重新安装应用并沿用自然系统缓存。计时覆盖同一线程内读取整页和 slide-start 项的调用。

| 顺序 | 宿主 | 整页读取次数 | 整页读取累计（毫秒） | 进程至首次观察到提交（秒） |
| --- | --- | ---: | ---: | ---: |
| 1 | 原路径 | 10,606 | 1,159.162 | 14.116 |
| 2 | 偏移读取 | 10,606 | 344.303 | 13.401 |
| 3 | 偏移读取 | 10,605 | 365.177 | 14.296 |
| 4 | 原路径 | 10,605 | 1,194.727 | 14.527 |

两个顺序下的整页读取累计耗时均下降约 70%。第一次对照的即时 Win32 抓帧摘要有差异，脚本在后续样本前退出。反向对照继续运行到设置页的稳定画面，两版完整 RGB 摘要一致，前缀为 `e8644945aac7fcf9`。反向对照与另一应用运行有重叠，首次提交的墙钟差值保留为观察值，端到端冷启动收益仍需独立验收。原始记录位于工作树 `build/aidoku-first-frame-cache-abba.log` 和 `build/aidoku-first-frame-cache-ba.log`。

## DirectComposition 的 Aidoku 功能对照

Windows 10 x64、Intel HD Graphics P530、iOS 27.3 24C69 和 Aidoku 0.9-4。开启保留的 UIWindow 纹理和 DirectComposition，在 Win32 窗口打开设置并持续拖动。设置页 RGB SHA-256 前缀仍为 `e8644945aac7fcf9`。一次跟踪跑在 1.610 秒的拖动中观察到两次客体提交，拖动期间兼用 Direct2D 预览。30 FPS 阶段门槛仍待验收。

```powershell
.venv/Scripts/python.exe -B tests/aidoku_benchmark.py .cache/sysroot .cache/aidoku-local/Aidoku-v0.9-4.ipa --window-settings --direct-composition --scroll --drag-ms 1600
```

`--direct-composition` 打开跟踪并检查至少有一帧实际经过合成表面，报告累计上传字节。原始记录在本地 `build/aidoku-dcomp-roadmap.log` 和 `build/aidoku-dcomp-integrated.log`。这两次跟踪跑用于行为检查，端到端耗时需要关闭跟踪后独立对照。

## 翻译块入口的客体 PC 同步

已有 Aidoku 客体采样的启动和交互阶段都频繁经过 libobjcMsgSend 的短块。用本机原版共享缓存核对了采样入口的分支与加载指令。iNT 的块入口会在预算与退出标志允许时跳过回调，可以把为回调准备的客体 PC 写入一起移到条件分支内。回调仍收到准确的块入口 PC，原版指令边界元数据继续用于故障恢复。

Windows 10 x64、iOS 27.3 和 Aidoku 0.9-4。在 390×844 隔离窗口下关闭诊断计数，同一宿主源码与 UIKit 桥分别链接原版入口和候选入口，两版使用独立临时应用库。首帧观测为 15.651 和 13.940 秒，抬手到设置页提交为 15.374 和 13.103 秒。两版最终设置页 RGB 摘要完全相同，前缀为 `e8644945aac7fcf9`。另一个应用的运行与本轮重叠，这组单轮墙钟结果仍需同负载复测。原始记录位于工作树 `build/aidoku-entry-pc-ab.log`。

## 打包宿主的三轮启动与点击

2026-12-19 使用 Windows 10 22H2 x64、iOS 27.3 24C69、原版 Aidoku 0.9-4 和 390×844 隔离 Win32 窗口。主工作树的宿主与 UIKit 桥与 `7816d72` 便携包清单逐项匹配，宿主 SHA-256 为 `e971556f1fa73e39e4fbea17e96f4371065303be654219391eb614a5de68cdb0`。同一基准运行 `--window-settings --repeat 3`，每轮新建临时应用库，沿用自然系统缓存和默认窗口显示路径。CPU 采样、翻译诊断与图形跟踪均关闭。

客体阶段保留现有 UIKit 标记。首次观察到提交和首次 Windows 读回均从测试创建宿主进程前计时。隔离窗口通过现有 `PrintWindow` 读取，发现选中标签后记录首屏或设置页内容，轮询间隔为 50 毫秒。设置页 Windows 延迟从投递鼠标抬手计时。DWM 实际上屏和物理屏幕刷新待单独验证。

| 指标（秒） | 第 1 轮 | 第 2 轮 | 第 3 轮 | 中位数 |
| --- | ---: | ---: | ---: | ---: |
| 进程启动至首次观察到客体提交 | 14.046 | 13.452 | 13.671 | 13.671 |
| 进程启动至首次 Windows 客户区内容读回 | 14.214 | 13.689 | 13.839 | 13.839 |
| 客体点击处理至设置页提交 | 15.035 | 12.988 | 12.945 | 12.988 |
| 客体处理抬手至开始合成 | 13.265 | 11.926 | 11.848 | 11.926 |
| 客体处理抬手至设置页提交 | 13.764 | 12.300 | 12.251 | 12.300 |
| Win32 投递鼠标抬手至设置页客户区读回 | 15.856 | 13.749 | 13.695 | 13.749 |
| 宿主观察到设置提交至设置页客户区读回 | 0.022 | 0.013 | 0.013 | 0.013 |

三轮稳定设置页完整 RGB SHA-256 一致，均为 `e8644945aac7fcf95cc4452e1a47eb2031efce019d0b2517c4f9ad25ee71c0b8`。以 Windows 读回口径对照 0.5 门槛，启动高于 8 秒目标 5.839 秒，设置点击高于 300 毫秒目标 13.449 秒。本次测量覆盖启动和设置点击。工作树的原始记录为 `build/aidoku-packaged-7816d72-window.log`，SHA-256 为 `89aae3060bcda20cf6bc7024a8627548bd9aa6abbdec66d692da7eeb7b3312ed`。

### 抬手至合成的指针认证样本

对同一 SHA-256 的打包 x64 宿主运行一轮现有 `--window-settings --profile-guest`，设置页画面摘要与三轮复测一致。抬手至合成的 6,364 个块入口样本中，Swift 核心库占 26.9%，CoreFoundation 占 14.2%，libobjc.A 占 10.8%，libobjcMsgSend 占 7.6%。

用原版 24C69 共享缓存和 Capstone 离线反汇编这些入口，每个窗口在第一个分支、调用、返回或 24 条指令处停止。重叠的指令类别各计一次，任一类按样本去重。

| 区间 | 总样本 | 含认证 | 含签名 | 含去除 PAC | 任一类 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 启动至首帧 | 6,398 | 801 | 434 | 254 | 1,264（19.8%） |
| 抬手至合成 | 6,364 | 907 | 559 | 263 | 1,416（22.3%） |

抬手至合成的 263 个去除 PAC 样本中，162 个位于 Swift 核心库。块入口采样适合定位指令组合。下一步需要宿主 PC 归因，区分地址范围计算、PAC 算法和生成代码的实际耗时，再决定共享地址参数计算是否值得优化。原始采样和分类分别在工作树 `build/aidoku-packaged-guest-pc.log` 与 `build/aidoku-current-guest-profile-classified.log`。

### 宿主 PC 归因与 AArch64 地址参数

同一已打包 Windows x64 宿主和 PDB，在 390×844 的 Aidoku 基准中复用 Windows 原生线程上下文采样。采样者只短暂停、读取和恢复本轮新建进程的客体线程，用已观察到的 UIKit 标记划分语义阶段。抬手至合成样本如下。设置页完整 RGB 摘要与此前打包宿主基准一致。

| 宿主 PC 归类 | 样本数 | 占比 |
| --- | ---: | ---: |
| PAC 辅助逻辑 | 604 | 17.49% |
| 虚拟地址参数 | 151 | 4.37% |
| QARMA | 49 | 1.42% |
| 生成代码所在的非映像可执行区 | 1,255 | 36.33% |
| 分支查找 | 423 | 12.25% |
| 翻译生成 | 297 | 8.60% |
| 其余宿主代码与模块 | 675 | 19.54% |

3,454 个样本中，`pauth_cached` 是 PAC 辅助组最大的单一符号（214）。虚拟地址参数组的 `aa64_va_parameters` 本身有 107 个样本，另有其内联的 TCR、TBI 和 TBID 读取。原始 PC 和符号表分别在工作树 `build/aidoku-native-pc.json` 和 `build/aidoku-native-pc-summary.log`。样本比例用于选择优化路径。

候选让 Unicorn 页表遍历与指针认证共用地址范围、TSZ 和 TBI/TBID 计算。PAC 指令直接取这三项，页表遍历继续读取 EPD、HPD 和页粒度。QARMA、已有的认证缓存、密钥和失败处理沿用原实现。用从固定上游和候选提取的函数对照 3,145,728 种组合，完整页表参数与 PAC 所用参数均逐项一致。五项现有共享缓存回归及三个 ARM64e ABI、认证返回和数据指针标签探针通过。

用同一 `ff144b0` 宿主前端和 UIKit 桥链接两个版本，关闭诊断，各次均使用独立临时应用库。两轮顺序为原路径、候选和候选、原路径。连续运行验证的 Aidoku 进程同时存活；在一段无输入的 4 秒内，长测 PID 35232 消耗 1.11 CPU 秒，约占一个逻辑核的 28%。四次设置页完整 RGB 摘要一致。

| 顺序 | 版本 | 进程至首次观察到提交（秒） | 客体抬手至设置提交（秒） |
| --- | --- | ---: | ---: |
| 1 | 原路径 | 15.928 | 14.691 |
| 2 | 共享地址参数 | 17.421 | 12.650 |
| 3 | 共享地址参数 | 14.176 | 13.163 |
| 4 | 原路径 | 14.584 | 14.047 |

两组设置交互均观察到缩短，中位数从 14.369 秒变为 12.907 秒。首次提交在两种顺序下方向不同。样本包含同机长测背景负载，阶段验收仍需在独立负载条件下重复。原始记录在本工作树 `build/aidoku-pac-va-ab.log` 和 `build/aidoku-pac-va-ba.log`。

### Aidoku 设置页无输入时的 CPU 归因

使用同一打包宿主、原版 Aidoku 0.9-4、24C69、默认窗口渲染和 390×844 隔离窗口。独立进程 PID 33688 进入设置页并完成最后一次交互补帧后，连续观测三个约 4 秒的无输入区间。只采集该进程内的 Unicorn 执行线程 PC，以进程及线程的 Windows 用户态、内核态 CPU 计数差值测量开销。正式两小时运行的进程只查阅已有日志。起止客户区完整 RGB 摘要均为 `e8644945aac7fcf95cc4452e1a47eb2031efce019d0b2517c4f9ad25ee71c0b8`。

| 区间 | 经过时间（秒） | 进程 CPU（秒） | Unicorn 执行线程 CPU（秒） | Win32 窗口线程 CPU（秒） | 客体提交 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 | 4.002 | 1.344 | 1.328 | 0.016 | 2 |
| 2 | 4.005 | 1.469 | 1.453 | 0.016 | 2 |
| 3 | 4.003 | 1.234 | 1.234 | 0.000 | 2 |

六次有效提交的客体 `compose→submitted` 全部落在 245–296 毫秒，合计 1.618 秒。每次两次可见区域栅格化合计 159–183 毫秒，额外的列表边缘捕获阶段占 72–106 毫秒。宿主观察到的六个合成区间也合计约 1.62 秒。即便把这些区间的经过时间全部计入执行线程 CPU，仍有约 2.4 CPU 秒来自区间外。六次提交和两端 RGB 一致可以同时成立，两端校验无法判定中间帧是否相同。

客体执行线程在合成区间外有 2,682 个样本，其中 2,104 个落在 `NtDelayExecution`，211 个位于非映像可执行区，其余包含分支查找、内存查找、PAC 和其他宿主逻辑。合成区间内有 416 个样本，其中 3 个落在 `NtDelayExecution`。PC 样本用于区分执行与等待，比例无法直接换算成 CPU 时间。该次记录无法拆分合成区间外的原版应用、系统框架与 iNT 桥分别在做的工作。

现有桥通过 30 Hz 客体主运行循环轮询 Windows 输入和选择器，另外按动态间隔截取应用自主更新的画面。实测表明只减少 Win32 绘制无法解决主要开销。CPU 执行及渲染路径沿用现有实现，待能判定应用自主更新及归因轮询唤醒后再变更调度。原始记录为独立工作树 `build/aidoku-idle-native-run.log`、`build/aidoku-idle-native-pc.json` 和 `build/aidoku-idle-native-symbols.txt`。PC 记录的 SHA-256 为 `4925ae1517af07ee6feed00fcb6d6c254843a71e9b1429c602e3eaec9b4871d7`。结果来自一次带 PC 采样的独立实例，无输入区间的归因不用于计量冷启动或点击性能。

## Aidoku 同窗口连续运行两小时

Windows 10 x64、原版 Aidoku 0.9-4、iOS 27.3 24C69、与 7816d72 便携包一致的宿主。原进程 PID 35232 在 390×844 隔离 Win32 窗口连续运行，到 7,203.075 秒为止完成 12 次 Library 和 Settings 切换，随后正常退出。13 个样本中各标签的 RGB SHA-256 保持一致。后 11 个样本的提交内存区间为 1,363,369,984–1,363,439,616 字节，峰值提交为 1,369,108,480 字节，句柄数 513–515。

运行命令见 [测试说明](TESTING.md)。本地日志为 build/aidoku-stability-7200-b687386.log，SHA-256 为 bebc2bd7ebd1109166ca7d1b6c9c2a49214be3d58231fe1f546f3e20af249ad6。此项验收覆盖一个真实应用的定时交互和关闭。并行负载、ARM64 和物理显示待单独验收。

### Windows 客体定时等待的交替对照

同一 Windows 10 22H2 x64 工作站、iOS 27.3 24C69、原版 Aidoku 0.9-4 和 390×844 隔离 Win32 窗口。两版都由主线 `0d198d8` 构建，使用相同的 PAC 版 Unicorn 和 UIKit 桥。候选只把无就绪线程时的普通定时等待改为可重用的 Win32 高精度定时器，保留现有 Mach 服务、子进程等待及取消检查。高精度定时器采用相对时间，旧路径由 Zig 的 libc++ 将剩余等待向上取整至整毫秒。[Windows 定时器创建](https://learn.microsoft.com/windows/win32/api/synchapi/nf-synchapi-createwaitabletimerexw) · [相对到期时间](https://learn.microsoft.com/windows/win32/api/synchapi/nf-synchapi-setwaitabletimer)

| 顺序 | 宿主 | 首次客体提交（秒） | 抬手至设置页提交（秒） | 约 12 秒无输入的进程 CPU（秒） | 无输入客体提交 |
| --- | --- | ---: | ---: | ---: | ---: |
| 1 | 原等待 | 14.672 | 12.505 | 4.375 | 6 |
| 2 | 高精度定时器 | 14.087 | 13.105 | 4.094 | 5 |
| 3 | 高精度定时器 | 13.801 | 12.062 | 3.813 | 6 |
| 4 | 原等待 | 13.427 | 11.838 | 4.109 | 6 |

每轮使用新安装的应用容器。UIKit 报告动作完成后采集三个 4 秒区间的 Windows 进程 CPU。四轮设置页与各自无输入结束后的完整 RGB 都匹配既有摘要。原等待的首帧中位数 14.050 秒，候选 13.944 秒，两种顺序的变化方向不同。抬手至提交中位数从 12.172 秒升至 12.583 秒。空闲样本有约 0.29 秒的 CPU 差值，其中一轮还少一次合成。候选没有满足减少真实交互延迟的目的，保留原有调度路径。

候选通过已有 Mach 端口与定时器、工作队列、工作时间窗、初始线程退休、执行预算、通信页时钟和 TLS 回归。原始记录在本工作树 `build/aidoku-host-deadline-abba.log`，SHA-256 为 `de13391de0a603e6ffc5efb86facf5c465d3b22eff1b21056f9a6baac7d097df`。

### DirectComposition 的鼠标滚轮与拖动预览

Windows 10 22H2 x64、Intel HD Graphics P530、iOS 27.3 24C69、原版 Aidoku 0.9-4 和 390×844 隔离窗口。试验从已上传的窗口纹理裁出固定栏及移动带，并使用 UIKit 随帧发送的真实边缘行。首次需要边缘表面时上传一次；同一份纹理后续位移只提交 DirectComposition 裁剪与坐标。边缘行不全时沿用已有位图路径。

| 真实窗口操作 | 宿主 DirectComposition 预览事务 | 首末预览事务之间 | 宿主事务节奏 | UIKit 客体提交 |
| --- | ---: | ---: | ---: | ---: |
| 向下滚轮 | 8 | 116.623 ms | 60.0 次/秒 | 从客体取出输入到稳定共 2 次，0.900 s |
| 向上滚轮 | 9 | 133.183 ms | 60.1 次/秒 | 从客体取出输入到稳定共 2 次，0.936 s |
| 1.606 s 的直线拖动 | 1 | 单次事务 | 整段 0.62 次/秒 | 投递鼠标抬手前观察到 3 次，约 1.87 次/秒 |

滚轮节奏按首末两次事务之间的间隔计算。向下首笔上传 51,480 B，向上首笔上传 81,120 B，随后的 15 笔变换上传量均为零。直线拖动的首笔到达 -33 像素边界，之后同一偏移无需重复提交。设置页完整 RGB 摘要仍为 `e8644945aac7fcf95cc4452e1a47eb2031efce019d0b2517c4f9ad25ee71c0b8`，滚轮前进、倒退及直线拖动均通过画面对照。宿主统计来自实际成功的 DirectComposition Commit 调用，像素参考读自 PrintWindow。物理屏幕显示节奏和客体 30 FPS 尚待验收。

复测可运行 `tests/aidoku_benchmark.py <系统目录> <官方 Aidoku IPA> --window-settings --direct-composition --scroll --drag-ms 1600`，也可将拖动参数换成 `--wheel`。独立工作树原始滚轮跟踪 `build/dcomp-aidoku-dcomp-wheel.log` 的 SHA-256 为 `ec5160ca7c2f0a6092ffec5a65e589a8d6dea0cf3077eb4c193bc7288597ffdd`，原始拖动跟踪 `build/dcomp-aidoku-dcomp-scroll.log` 的 SHA-256 为 `3f0d5cab4dde1c40856fe5929647edc41123136fe0128a8bf541caa36ee78cf`。

### WSM/Dynarmic 实验后端的 SIMD 上下文开销

使用 iNT `10bf655` 的窗口宿主、Windows 10 22H2 x64、iOS 27.3 24C69、原版 Aidoku 0.9-4 和 390×844 独立窗口。WSM 固定为 `96c22ae`，Dynarmic 固定为 `fa4b961`。桥配置了以 16 KiB 客体页索引的 38 位稀疏页表。具备读写权限且不需要 COW 的匿名页和共享宿主页可以内联访问。其余映射及跨页访问沿用检查型回调，Dynarmic 的 `fastmem_pointer` 保持默认空值。[WSM 固定版本](https://github.com/teamCreating/wsm/tree/96c22aeba8762a130d89309ddf49d7514894b38a) · [Dynarmic 固定版本](https://github.com/x86sim/dynarmic/tree/fa4b961903e5fbaea7e2dd21b43779b7cc9e7f12)

单次归因约每 3 毫秒读取当前基准自建进程内客体线程的 x64 PC，通过同一构建的 EXE、DLL 和 PDB 归类，以宿主读到的 `iUWPFrame` 标记划分阶段。采样运行的首次提交为 60.124 秒，客体抬手至合成为 68.405 秒，合成至提交为 1.239 秒。设置页绘制和正常关闭通过。采样数据用于归因，与下方关闭采样的对照分别记录。

| 宿主 PC 归类 | 启动至首帧 | 抬手至合成 |
| --- | ---: | ---: |
| 逐向量上下文复制 | 3,017 / 15,208（19.84%） | 4,724 / 17,542（26.93%） |
| 非映像可执行区 | 1,357 / 15,208（8.92%） | 1,978 / 17,542（11.28%） |
| 带权限检查的已识别内存回调 | 374 / 15,208（2.46%） | 377 / 17,542（2.15%） |
| 已识别的认证辅助函数 | 369 / 15,208（2.43%） | 523 / 17,542（2.98%） |

PC 按当前指令及内联符号分类。该方法未展开调用栈，内存回调、PAC、CAS 和 FP16 回退的完整调用成本无法从这些比例得出。固定版本对不支持的认证指令使用带密钥和失败处理的 Unicorn 辅助路径。128 位 CASP 由单个客体 CPU 在现有检查路径上处理，普通 CAS 保留 Windows ABI 和缺页重试；部分 FP16/SIMD 指令进入独立的单指令执行环境。

批量候选复用 Dynarmic 的 `GetVectors` 和 `SetVectors`，运行或单步的进出 JIT 阶段各调用一次，传递完整的 512 字节向量寄存器组。此前每次进入或离开各做 32 次 FFI 调用。复用同一个客体寄存器布局与同一静态 Dynarmic 库，访存、调度及陷入路径按现有实现执行。已有 ARM64e、FP16 和映射回归通过，另外用跨 SVC 的读写验证全部 32 个寄存器的高低通道。[固定版向量接口](https://github.com/x86sim/dynarmic/blob/fa4b961903e5fbaea7e2dd21b43779b7cc9e7f12/src/dynarmic/backend/x64/a64_interface.cpp)

关闭采样，使用同一个宿主 EXE，以及分别用同一 MSVC 和 Rust 工具链基于同一固定源码和静态库构建的 WSM DLL。按旧版、批量版运行，分别新建临时应用库，两次均正常退出并逐像素对照完整设置页 RGB。自然系统缓存保持可用。

| 指标 | 逐向量旧版 | 批量候选 | 本次缩短 |
| --- | ---: | ---: | ---: |
| 启动至首次观察到客体提交 | 56.174 s | 42.015 s | 25.2% |
| 客体抬手至开始合成 | 63.351 s | 43.484 s | 31.4% |
| 客体抬手至设置页提交 | 64.553 s | 44.580 s | 30.9% |

设置页进程峰值提交由 1,991.0 MiB 变为 1,988.5 MiB，完整 RGB 对照一致，测试输出的 SHA-256 前缀为 `e8644945aac7fcf9`。这是一次固定顺序的实验后端对照，启动结果可能包含系统缓存升温影响。正式阶段验收仍按默认 Unicorn 的口径单独记录。Windows ARM64 未运行本实验。

复测可以在两个工作树运行 `pwsh -NoProfile -File tools/wsm/build.ps1`，为旧实现与批量实现分别生成 WSM 宿主及其相邻 DLL。使用同版本的正常 x64 宿主构建产物，再让两个 WSM 宿主使用同一个固件、UIKit 桥和 IPA。下例每版运行一次，自动比较最终完整 RGB。原生 PC 归因可在窗口流程中单独采样宿主执行线程，并使用匹配的 EXE/DLL/PDB 对相对地址符号化。

```powershell
.venv/Scripts/python.exe -B tests/aidoku_benchmark.py $sysroot $ipa --window-settings --compare $before --host $after
```

采样 PC 原始记录为独立工作树 `build/wsm-aidoku-native-pc.json`，SHA-256 为 `e3bdb499b5f484b4720b7f77a1035515495030aa4a0289b733c343005bcca725`，符号归类记录为 `build/wsm-aidoku-native-symbols.log`，SHA-256 为 `6f31b5bef516e39bf15ab783c37ce3946c5cf92d5c9676f22a4eae78c3320129`。

无采样对照原始记录 `build/wsm-vector-aidoku-ab.log` 的 SHA-256 为 `4b7dbd5de011fbb59722a56c29d94616a91a57aa2544063f1b980bd0290acb78`。共同的宿主 EXE 为 `3a118fd766bd9be2edff104d16e82000ebae17508f645eeeb7dd7ecec59b6cf1`，旧版 DLL 为 `f69dd043df78e8c2e89687c52932fdad58f561091c593ebe4c76a3afea1adaf6`，候选 DLL 为 `7f29a4d92ba5117eeec8918cc93aa40c7808cb1ce85eba347c9cdc279d79f031`。

### Unicorn 翻译块键的合并比较实验

早先 Aidoku 的抬手至合成样本中，翻译块查找约占 12.25%，其中翻译块键比较 `iuwp_tb_match` 为 231 / 3,454 个样本。检查 `14ea777` 现有 x64 宿主对象，编译器已内联该函数。实验将非空块的 PC、CS base、状态、跟踪配置和编译标志的差异按位合并。x64 热路径验证键的条件跳转从五次变为一次。空块、失效标志、权限、调试状态和慢路径仍按原定义处理。

从两版实际 C 头提取匹配函数。用 10,000 个不同的键检查正常命中、空块和每一位单独不同，共 2,260,000 项。两版 Windows x64 宿主均通过既有分支、指令和时间上限、可执行重映射和客体读写／取指故障测试。

在同一 Windows 10 22H2 x64 工作站，以原版 Aidoku 0.9-4、iOS 27.3 24C69、同一 UIKit 桥和 390×844 隔离窗口复测。两版复用同一组桌面宿主对象与其余 Unicorn 对象，仅用同配置重编 `cpu-exec.c` 和 `tcg-runtime.c`。四次分别建立临时应用库，关闭采样和跟踪，沿用自然文件缓存和默认显示路径。

| 顺序 | 版本 | 启动至观察到首次提交 | 点击送达客体至设置页提交 | 客体抬手至合成 | 客体抬手至提交 |
| --- | --- | ---: | ---: | ---: | ---: |
| 1 | 原路径 | 16.174 s | 13.183 s | 12.050 s | 12.422 s |
| 2 | 合并比较 | 13.080 s | 12.281 s | 11.219 s | 11.603 s |
| 3 | 合并比较 | 13.598 s | 12.144 s | 11.104 s | 11.472 s |
| 4 | 原路径 | 13.397 s | 14.229 s | 13.174 s | 13.559 s |

两种运行顺序下，设置抬手后的合成和提交均提前。抬手至提交中位数从 12.990 秒降至 11.537 秒（11.2%）。首帧差值随顺序变号，冷启动收益尚待复测。四轮正常退出，完整设置页 RGB 逐点一致（摘要前缀 `e8644945aac7fcf9`）。Windows ARM64 的两个翻译单元交叉编译通过，真机表现及 0.5 的端到端延迟仍待验收。

复测运行 `tests/aidoku_benchmark.py $sysroot $ipa --window-settings --compare $before --host $after --repeat 2`。原始日志为独立工作树 `build/dispatch-analysis/aidoku-abba.log`，SHA-256 为 `856cbded3a6db52a2dab44368c460ccdb217b8936bae84a6fa638d1b773bd606`。原路径和候选的宿主 SHA-256 分别为 `072739639abb5c80945905807c8314002086aa61bdc696e0c19075cca17ca384`、`b8d5fc8f907359c87f1531cffdfea4adb192b1d43e2fdd2a0cded4099c4b1410`。

### Windows Shell 快捷方式唤回

Windows 10 22H2 x64 在 `e8190bc` 宿主和 iOS 27.3 24C69 上安装原版 Calculator 1.1.1（3）。用 `tools/desktop-shortcut.ps1` 为隔离应用库创建 Unicode `.lnk`。Shell 读取到安装对应的 `AppUserModelID`。在隔离桌面进程调用 Windows Shell 的 `open`，实测同一 390×844 窗口最小化后的恢复。记录窗口可见和数字区域读回时刻。三次 Shell 唤回和三次直接调用 `--activate-window` 均保持原 PID、HWND 及数字区域，最后正常退出。

| 唤回方式 | 可见中位数（范围） | 相同数字区域读回中位数（范围） |
| --- | ---: | ---: |
| Shell 打开 `.lnk` | 1.933 s（1.912–2.084 s） | 2.032 s（1.980–2.136 s） |
| 直接调用宿主激活入口 | 0.107 s（0.105–0.108 s） | 0.213 s（0.155–0.217 s） |

Shell 计时包含启动调用进程，其打开操作在 1.598–1.714 秒返回。这组 Windows 10 隔离桌面测试未分解 Shell 调度与启动器的耗时。实际开始菜单、Manager 生成的快捷方式及物理上屏待测。原始日志为 `build/shell-link-e8190bc/verification-repeated.log`，SHA-256 为 `705e51e28cd5c4ebce8a1a5d88f045e1ec9a9d5804510ad4a5a12f5404e9b988`。

后续以 `a0920ef` 的原版 x64 便携包作为基线，在同一个包根并排放置新版 Manager。两版用同一正式 `AddToStartMenu` 入口向临时 Programs 写链接，Shell 读回相同参数、图标与 AppUserModelID。原版 Calculator 1.1.1（3）在同一个 390×844 窗口输入数字 2，每次最小化后通过实际 `ShellExecuteExW` 恢复，核对 PID、HWND 和数字区域。最后一次恢复的完整 RGB 与输入后的画面相同。新路径在加载 WPF 之前尝试调用原有宿主激活入口，首次启动和普通打开仍进入原有 Manager 流程。

初次交替对照每版四次，从 Shell 调用到可见的中位数为 1.861 和 1.757 秒，样本受顺序影响。第二轮加入直接指向宿主激活入口的链接作为对照，按旧、新、原生、原生、新、旧、新、原生、旧的顺序各测三次。Shell 起点在独立桌面调用进程中计时。进程创建时刻由 `GetProcessTimes` 取得，终点是窗口恢复至非最小化。第二轮首次启动附近与另一个短构建重叠。

| 链接目标 | Shell 到目标进程创建 | 目标进程创建到可见 | Shell 到可见 | Shell 到相同数字区域读回 |
| --- | ---: | ---: | ---: | ---: |
| 包内原版 Manager | 1.443 s | 0.401 s | 1.851 s | 1.940 s |
| 提前检查现有窗口的 Manager | 1.408 s | 0.182 s | 1.581 s | 1.626 s |
| 宿主原生激活入口 | 1.396 s | 0.156 s | 1.555 s | 1.607 s |

各列为独立中位数。仅启动 Manager 进程后，三次旧版为 397–408 ms，三次新版为 173–185 ms。隔离桌面的 Shell 进程创建前耗时仍高于整条 1 秒门槛。物理任务栏和开始菜单操作待验收。第二轮完整 JSON 为 `build/manager-reactivation-study/0fa253eb2de846c88712aa93a531412a/optimization.json`，SHA-256 为 `20d3b407e0c389e8ba33465b50cdcfcdda9003c7eb383d2f0a3d36c6508a2493`。

### Aidoku 反向滚轮共用布局实验

Windows 10 22H2 x64、iOS 27.3 24C69、原版 Aidoku 0.9-4、390×844 隔离窗口。两版使用同一 Unicorn 宿主，以 `dc63faa` 的 UIKit 桥为基线。候选把恢复列表展开标题时的偏移修正接入绘制器已有布局阶段。只有连续输入需要旧几何，或者修正本身改变偏移时，才执行额外的同步布局。启用 DirectComposition，四轮独占运行按原版、候选、候选、原版顺序比较。

| 顺序 | 版本 | 向下输入至首个客体提交 | 向上输入至首个客体提交 | 向上输入至稳定 |
| --- | --- | ---: | ---: | ---: |
| 1 | 原路径 | 508 ms | 461 ms | 883 ms |
| 2 | 共用布局 | 492 ms | 453 ms | 861 ms |
| 3 | 共用布局 | 519 ms | 450 ms | 853 ms |
| 4 | 原路径 | 504 ms | 435 ms | 849 ms |

反向输入至首提交的两对差值方向相反。候选提前了设置偏移的标记，耗时主要移到随后的 UIKit 布局。候选撤回，保留原布局路径。原版向下的两轮中，首个客体提交的布局耗时约 245–247 ms，主窗口栅格化约 158–164 ms。此次实验未显示首提交或提交节奏的可重复改善。

四轮均正常退出。向下和恢复原位的稳定窗口各自逐像素一致，完整 RGB 摘要分别为 `25b8b5e5cc4681dc0b5cccb000deb658809e3de167cc7975ac173261031d20e8` 和 `e8644945aac7fcf95cc4452e1a47eb2031efce019d0b2517c4f9ad25ee71c0b8`。每轮每方向均观察到两次客体提交，向下和向上另有 8 次和 9 次成功的 DirectComposition 预览事务。每个手势只有首笔预览上传边缘像素。客体持续 30 FPS 仍待验收。

标准基准 `tests/aidoku_benchmark.py <系统目录> <官方 Aidoku IPA> --window-settings --direct-composition --wheel` 现在报告各方向的客体提交跨度、稳定 RGB、成功宿主预览笔数、跨度及上传量。实验日志 `build/wheel-layout-abba.log` 的 SHA-256 为 `c72eaded323081d3fc7613655a6c40acedee30192953a5d05430f14b311c772e`，暂存的候选差异 `build/wheel-layout-candidate.patch` 为 `479361f27e65650bd8aa20dc8bed48780e2ce2751e840a379ec8939e930dd087`。

标准入口的功能冒烟记录到向下 6 次独立预览坐标日志、8 次成功的 DirectComposition 事务及 2 次客体提交。向上有 9 次成功事务和 2 次客体提交。两方向稳定 RGB 与交替实验一致，程序退出 0。冒烟与其他任务并行，时长仅用于核对输出。日志 `build/wheel-benchmark-smoke.log` 的 SHA-256 为 `1dba9f9fc09916634c7ef0bce9e8b8a1ef865e7119e62966109eddbe1704ba64`。

### Unicorn AArch64 译码器与 TCG 指令生成的同单元编译

既有首帧归因中，翻译占 17.679 秒中的 4.698 秒。iNT 在 Windows x64 上用固定 Unicorn 2.1.4 的 AArch64 译码器生成 TCG 中间指令。将译码器和频繁调用的 TCG 指令生成函数放入同一 C 编译单元，让现有 Zig/Clang 在生成 IR 的宿主路径内联。两份 C 源预处理后进行对照，除断言中的文件路径拼写，两个函数体集合完全一致。

反汇编中，一组常用生成函数的静态调用点由 750 降至 12。该项是静态代码统计。实验二进制增加 18,432 字节，约 0.46%。两版均通过分支、执行上限、可执行重映射和访存故障共四项定向回归。

Windows 10 22H2 x64 上对比以 `32be4a5` 的同一宿主前端链接的两版。在 iOS 27.3 24C69、原版 Aidoku 0.9-4 和 390×844 隔离桌面上，四轮各新建临时应用库，使用相同 UIKit 桥和自然文件缓存。仅启用 `--profile-translation` 的阶段计数，关闭逐 PC 采样和系统调用跟踪。

| 顺序 | 编译方式 | 进程至首次观察到客体提交 | 首帧前翻译累计 | 首帧前翻译块数 | 客体抬手至设置页提交 |
| --- | --- | ---: | ---: | ---: | ---: |
| 1 | 独立单元 | 14.928 s | 4.460 s | 395,979 | 13.325 s |
| 2 | 同一单元 | 14.058 s | 4.138 s | 395,932 | 11.975 s |
| 3 | 同一单元 | 12.854 s | 3.863 s | 395,974 | 11.587 s |
| 4 | 独立单元 | 12.992 s | 3.909 s | 395,953 | 11.573 s |

两顺序的首帧翻译时间均缩短。翻译中位数从 4.184 秒降至 4.000 秒，首次提交从 13.960 秒降至 13.456 秒。点击到提交的差值随顺序改变，尚无重复改善证据。四轮都正常退出，完整设置页 RGB 核对一致，摘要前缀为 `e8644945aac7fcf9`。此轮纳入测量的时间来自带阶段计数的构建，仍需独立验收发布包的 0.5 性能目标。

复测使用 `tests/aidoku_benchmark.py $sysroot $ipa --window-settings --profile-translation --compare $before --host $after --repeat 2`。原始日志 `build/translation/aidoku-profile-abba.log` 的 SHA-256 为 `2341071f0229b89b4876c095113604afd81c5f7f0335794dc3e481f9c53b3769`。两版 Windows x64 宿主的 SHA-256 为 `1965f1ced60da7d0fa2454b9f2c1a0752a47ec1b60dbd6be49156758f8c0d5b4` 和 `010b7ba83397973c06cd3b0ee2604bfc108cf8eaf06c0d301f2f6a202102dcfe`。另外单次关闭计数的候选冒烟正常退出，设置页摘要相同。

另以 `tools/build-unicorn.ps1 -Architecture x64` 从独立的固定源码树完整重建。归档成员核对确认 `translate-a64` 包含 TCG 指令生成代码，重复运行命中构建缓存。用生成的标准静态库重新链接 x64 宿主，分支、执行限额、可执行重映射与访问故障四项定向回归均通过。标准归档 SHA-256 为 `e551f85384bca87b9cbf6b2dd9de21864fa63c25784cc73800f1fbb58b548a9d`，链接后的宿主为 `58f7e3c54e1618ad103b6694b0a24c64385953e03d5fd82f21ff0a57183ae0bd`。此构建用于工程验证。


### Aidoku 设置页的 SwiftUI 调用栈

在 `a85e64d` 的默认 Unicorn 宿主上，以原版 Aidoku 0.9-4、iOS 27.3 24C69 和现有 `--window-settings --profile-guest` 为基础做一次诊断。沿用原采样点，另外读取线程、LR 及至多 14 个校验过边界的 AArch64 帧指针。阶段从客体抬手标记起算，到第一次 UIKit 合成为止。用共享缓存镜像的 Mach-O 映射及函数起始表归因，只有在符号表与函数起始地址吻合时才标注具体函数。

| 观察量 | 样本数 |
| --- | ---: |
| 抬手至合成的全部客体块样本 | 11,543 |
| 客体主线程 | 9,804（84.9%） |
| 栈中出现 SwiftUICore | 4,046 |
| 栈中出现 SwiftUI | 3,044 |
| 栈中出现 AttributeGraph | 2,400 |
| 当前指令位于 Swift 核心库 | 3,146 |
| 当前指令位于 Swift 核心库且调用栈出现 SwiftUICore | 1,562 |

栈中库的计数可以重叠。Swift 核心库的运行位置包含泛型元数据解析、类型查找和引用计数。相同版本公开源码的设置标签首次创建包含 NavigationStack 的 UIHostingController，SettingsView 使用 SwiftUI List 和 ForEach，设置定义会枚举字体及排序本地化语言。个别设置行与函数的独占耗时仍待分解。同期另有 1,003 个含 WebKit 的栈样本。[Aidoku 0.9-4 标签控制器](https://github.com/Aidoku/Aidoku/blob/v0.9-4/Aidoku/App/Root/TabBarController.swift) [设置视图](https://github.com/Aidoku/Aidoku/blob/v0.9-4/Aidoku/Features/Settings/SettingsView.swift) [设置定义](https://github.com/Aidoku/Aidoku/blob/v0.9-4/Aidoku/Features/Settings/Settings.swift)

此次诊断的应用画面检查及退出通过。栈读取和文件日志开销明显，期间也有并行负载，数据只作归因。独立工作树 `build/aidoku-guest-stacks.log` SHA-256 为 `7400cf334a71883da107d307e97e8a98ffb43c656e323ed194ca193a28c9d843`，`build/guest-stack-functions.log` SHA-256 为 `0c6e316ca8bc6fad133dae1fcb707af07657a6e894afa549269fe03fffa4d638`。栈诊断差异位于 `build/guest-stack-diagnostic.patch`，SHA-256 为 `9f115b62a662b254fbb07a3638e92aaa542154101f066292d0a7841fe9c91446`。

### Windows x64 Unicorn 的 8 字节存储退出检查

iNT 的 Unicorn 实例由一个工作线程管理。窗口关闭、宿主执行限额和关键客体子进程退出沿用块入口检查。窗口线程通过这些状态通知工作线程，工作线程使用无 Unicorn 异步计时器的 `uc_emu_start`。此模式允许 x64 生成的普通小端 64 位存储在直接命中 TLB 时省去逐存储停止检查。缺页、含写入钩子的页和其他慢路径仍调用原内存助手，并在返回客体前检查退出请求。公共 Unicorn 默认实例、加载、其他访问宽度和 ARM64 实现沿用原路径。每笔写入的粒度和页保护沿用既有语义。

在 Windows 10 22H2 x64、iOS 27.3 24C69、原版 Aidoku 0.9-4 和同一 UIKit 桥上，使用 `a85e64d` 的宿主源码与 390×844 隔离窗口进行四轮独占对照。每轮新建临时应用库，同样使用默认显示路径和自然文件缓存，关闭 PC 和 TCG 采样。

| 顺序 | 版本 | 进程至首帧提交 | 抬手至 UIKit 合成 | 抬手至设置页提交 |
| --- | --- | ---: | ---: | ---: |
| 1 | 原路径 | 11.865 s | 10.299 s | 10.706 s |
| 2 | 直达写入 | 11.370 s | 9.474 s | 9.789 s |
| 3 | 直达写入 | 11.119 s | 9.442 s | 9.751 s |
| 4 | 原路径 | 11.610 s | 9.758 s | 10.082 s |

抬手至提交的中位数从 10.394 秒降至 9.770 秒（6.0%），首帧中位数从 11.737 秒降至 11.245 秒（4.2%）。两组相反顺序的首次提交和设置页提交均改善。四轮正常退出，测试逐轮核对完整设置页 RGB，一致的摘要前缀为 `9f0142992a3b1939`。本次每版两个样本，0.5 的 8 秒冷启动和 300 毫秒点击响应仍待达到。

两版 x64 宿主各通过分支、执行限额、窗口生命周期、可执行重映射、访存故障、最大页权限及首线程退场七项定向测试。独立 [Unicorn 停止回归](../tests/unicorn_store_exit.c) 验证普通 64 位写入的钩子中途请求停止时，客体 PC 和首次写入结果保持一致，下一笔写入未执行。公共引擎的异步计时仍触发退出。使用标准 `tools/build-unicorn.ps1 -Architecture x64` 构建后，可用同一 Zig 编译并运行该回归。

```powershell
$zig = '.venv/Lib/site-packages/ziglang/zig.exe'
& $zig cc -target x86_64-windows-gnu -O2 -Ibuild/x64/include tests/unicorn_store_exit.c build/x64/unicorn.a -lwinmm -o build/unicorn-store-exit.exe
./build/unicorn-store-exit.exe
```

复测用 `tests/aidoku_benchmark.py $sysroot $ipa --window-settings --compare $before --host $after --repeat 2`。独立工作树原始日志 `build/store/aidoku-abba.log` 的 SHA-256 为 `b4d44e2ab5e09c0b85d6a8b383d45b32edc16f291c2f8596b1dc059d0305af5c`。两个宿主摘要为 `26b70663e4553da245c41d1455973538e22d843b4201527e4902f3fcd61d6fbb` 和 `7541ac5f2deb7b085e2ed87d888e58212ffcacfa4d0e39ed644b6d07cd7cabdb`。

另用标准 ARM64 Unicorn 入口构建并链接同源翻译宿主，PE 机器类型为 0xaa64。宿主 SHA-256 为 69397eb8331a44be1fcb78f008c7ad311fba497ad158ca38c3b71cab70c34f9d。ARM64 真机待验证。


### DirectComposition 复用客体滚轮提交中的完整纹理行

固定版 ioswine 用实际像素判断光栅缓存是否还能复用，并在 op20 场景中引用留存的纹理。iNT 沿用同一思路，在 DirectComposition 路径复用现有 Direct2D 的逐像素滚动检验和分带合并。已绘制的底层纹理使用 `IDCompositionSurface::Scroll` 平移客体提交中可复用的部分，再把有变化及新暴露的像素分带上传。固定栏、局部内容变化、跳过绘制和保留纹理失效均按完整客体帧计算。拒绝复用时按实际差异更新。原始客体帧也供 Direct2D 和 CPU 回退使用。[ioswine 6abc931e 光栅缓存](https://github.com/dipa-studio/ioswine/blob/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/libsystem_kernel/src/ca_layer_capture.c#L8195-L8246) [DirectComposition 表面滚动](https://learn.microsoft.com/en-us/windows/win32/api/dcomp/nf-dcomp-idcompositionsurface-scroll)

Windows 10 22H2 x64、Intel HD Graphics P530、iOS 27.3 24C69、原版 Aidoku 0.9-4，同一个 `7469490` 宿主基线、同一 UIKit 桥、390×844 客体。两版通过实际 Win32 双向滚轮、稳定设置页 RGB 对照和正常退出。每个方向的首个滚轮客体提交，底层窗口纹理在 DirectComposition 内复用 647 行，分别移动 −52 和 +52 行。另一层和随后内容相同的客体提交均沿用留存纹理。

| 输出指标 | 原有 DirectComposition | 表面滚动及分带更新 |
| --- | ---: | ---: |
| 首个向下滚轮客体提交的上传量 | 1,166,880 B | 159,120 B |
| 首个向上滚轮客体提交的上传量 | 1,166,880 B | 159,120 B |
| 25 次宿主绘制总上传量 | 6,416,280 B | 4,400,760 B |
| 向下和向上已提交的宿主预览事务 | 8 / 9 | 8 / 9 |
| 向下和向上的 UIKit 客体提交 | 2 / 2 | 2 / 2 |

滚轮客体提交上传量下降 86.4%，各阶段宿主总量下降 31.4%。本次记录验证画面和上传路径，运行时有并行负载，未作时延 A/B 验收。客体持续 30 FPS 与显示器上屏节奏仍待验收。

另在正常 Windows 桌面、150% DPI 用 Windows Graphics Capture 只捕获测试自己的 HWND。原版 Aidoku 设置、向下滚动和向上恢复三个 585×1266 合成画面与相同范围的 PrintWindow 参照均为零 RGB 像素差。向下实际合成摘要为 `4be934e85d6686d04b8b4ebdeb52cf9c50da388840a6accd548b5113ed3141f9`，设置和返回均为 `2041cdd5eca70593de8af2415512dee19af13dc84a4558f37b3adda88f7a6912`。同一方法对照 480×720 夹具的原版与候选四个阶段，合成像素一致。夹具的正反滚动分别搬运 340 行、上传 26,000 B，过时的偏移提示走普通 460,800 B 更新。测试窗口均正常关闭。[按 HWND 获取 Windows Graphics Capture](https://learn.microsoft.com/en-us/windows/win32/api/windows.graphics.capture.interop/nf-windows-graphics-capture-interop-igraphicscaptureiteminterop-createforwindow)

复测使用 `tests/aidoku_benchmark.py $sysroot $ipa --window-settings --direct-composition --wheel --compare $before --host $after`。独立工作树 `build/layers/aidoku-graphics.log` SHA-256 为 `8d1fa0bfb7f30f6a933bcd7fb9f15688f951454a16a3db34966bbbb16049634c`，`iuwp-before-aidoku.trace` 与 `iuwp-after-aidoku.trace` 分别为 `7dc7b5a53b695499f10fb2e55da3c5e2366b7ea28b6d5389abd99f59eb090152` 和 `065d2f56d3619ec4e9dc545de24da2988286a6b531126d270d5d46af7078af90`。实际合成的 `build/layers/aidoku-wgc.log` SHA-256 为 `fbdb0153ec38c94bf7673add84d434a8bdc589a10b9fc54d612d73b5bd1d30ba`。

补充回归对维持 +18 行预览的测试窗口强制重绘。该 WM_PAINT 确实走 DirectComposition 且上传 0 字节。旧实现报告的相同位置提交数从 1 次增加到 2 次，修正后保持 1 次。滚动补区和三层纹理实际更新的定向测试同样通过。此前原版 Aidoku 的上传量、客体提交和截图数据保留为原实测记录。


### Unicorn 热 TLB 槽紧凑布局实验

在 `387c260` 的原版 Aidoku 基准上，重新查看前述 6,364 个抬手至合成的客体块入口。按缓存映射反汇编至第一个控制转移或第 24 条指令，3,096 个入口邻域含常见读或写，2,730 个含读取。2,197 个含普通非栈读取，387 个含栈上的成对读取。类别可重叠，统计用于选择要验证的访存路径。

候选把固定版 Unicorn 的 TLB 热槽从 64 B 缩小到 32 B。客体物理页号放到已有的慢路径 IOTLB 项，和主槽及牺牲槽同步迁移。生成码仍验证原有虚拟标记和内存权限，TLB 尺寸策略、失效和停止语义沿用原实现。两版各通过七项定向回归。公共 Unicorn 4 KiB 和 16 KiB 客体页测试均通过地址冲突、牺牲槽、物理地址回调、刷新后重映射和拒绝物理只读页写入。

同一 Windows 10 22H2 x64、官方发布的 Aidoku 0.9-4 及原版 iOS 27.3 24C69，同源宿主仅链接的 Unicorn 库有差异。沿用默认窗口路径和自然文件缓存，每轮建立新的应用数据目录，关闭性能插桩。

| 条件 | 顺序 | 首帧 | 抬手至设置页提交 |
| --- | --- | ---: | ---: |
| 有其他客体并行 | 原版 | 14.574 s | 11.592 s |
| 有其他客体并行 | 候选 | 12.127 s | 11.529 s |
| 有其他客体并行 | 候选 | 14.800 s | 11.762 s |
| 有其他客体并行 | 原版 | 14.143 s | 15.074 s |
| 其他测试客体退出后 | 候选 | 15.322 s | 11.011 s |
| 其他测试客体退出后 | 原版 | 12.615 s | 11.216 s |

六轮设置页完整 RGB 一致，均正常退出。并行对照的交互中位数从 13.333 s 到 11.645 s，数值主要受第四轮原版影响。反序复核只观察到 205 ms（1.8%）的交互差值，候选首帧较慢。撤回紧凑布局候选。

使用 `tests/aidoku_benchmark.py $sysroot $ipa --window-settings --compare $before --host $after --repeat 2` 复测。交换两个宿主并省略 `--repeat 2` 可复现单组反序。原始记录在独立工作树的 `build/tlb`。`aidoku-abba.log` SHA-256 为 `8626eee627502e8aaf13708621e8f23b3cba67bb67145b67330e967b7c0dd3d1`，`aidoku-reverse.log` 为 `3816faa8738dc96ae8eb41483ac2d719d862facf27498c4e1c65637ee3b47113`，候选差异 `compact-tlb-candidate.patch` 为 `d0c34eaab9a2db373ded548a171d769165f73b93b20596c9c3882f786f7fa8a7`。
