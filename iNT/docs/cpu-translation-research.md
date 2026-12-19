# iUWP 执行性能与后端并行研究指南

2026-12-18 · Windows 桌面 x64 / ARM64 · 基线 `01f27a4`。本文整理研究方向，记录的是当时的证据。开始前用当前提交核对实现，尤其是主线已经调整的缓存和内存保护。本文没有启用新后端。

## 先选任务

目标是打开、点击和滚动真实 IPA 时接近本机应用的体验。优先衡量 Aidoku 首帧、点击设置到提交、滚动响应和退出后重启。项目方向为日常冷启动 5 秒内、已运行窗口唤回 1 秒内、点击 100 毫秒内和滚动 60 FPS。临时安装首帧、进程重启、已有窗口唤回分别报告。

首次分工建议 A、B、C 并行。A 负责所有人共用的耗时拆分，B、C 先独立验证现有实现。D、E 可先只读分析，等 A 的数据出来再决定是否改代码。F 与 G 分别需要独立原型和 ARM64 真机。各项实验都允许得出不值得继续的结论。

| 任务 | 从哪里开始 | 最小实验与决策依据 |
|---|---|---|
| A · 解释 12 秒 | [基准](../tests/aidoku_benchmark.py)、[Unicorn 宿主](../src/execution/unicorn.cpp) | 分开记录首帧、输入处理、抬手到成功合成、合成到提交。用宿主采样区分新代码翻译、已翻译代码执行、宿主回调和等待。输出各阶段最大成本和误差。 |
| B · 调用与返回 | [Unicorn 补丁](../tools/unicorn/arm64-hotpaths.patch)、下文 Dynarmic 源码 | 分开统计 RET、间接调用和普通跳转的查询次数、未命中及耗时。若返回占比高，在独立构建中试每线程返回目标缓存，比较真实切页耗时。 |
| C · Dynarmic 复测 | [WSM 说明](../tools/wsm/README.md)、[Rust 桥](../tools/wsm/bridge.rs)、[宿主](../tools/wsm/probe.cpp) | 先核对实际启用的页表、Fastmem、快速派发及返回预测。记录 PAC、CASP、浮点、SIMD 处理次数和累计时间。只调整成本最高的一项，用同版 Unicorn 对照。 |
| D · 预翻译与持久化 | [共享缓存访问入口](../src/execution/unicorn.cpp)、[版本锁](../tools/wsm/sources.lock) | 先保存模块标识和热点偏移，在新进程定向预热一个高频库。分别报告准备成本、首次执行、二次启动及缓存体积。若翻译耗时占比低，暂停机器码持久化。 |
| E · 宿主原生函数 | A 的热点及调用次数 | 从经采样确认的纯内存操作中选一个，用现有客体内存接口比较原路径与批量处理。算入边界检查和跨架构调用。确认重叠、跨页、只读页、缺页及错误行为一致。 |
| F · 其他 x64 后端 | [现有 CPU 执行路径](../src/execution/unicorn.cpp)、[双后端对照](../tools/wsm/compare.py) | 核查 ARMeilleure 可取得的源码版本、许可证、.NET 嵌入成本、ARM64e 和异常接口。先跑现成 ARM64 小程序，再考虑 TapLamp。LLVM 分层翻译仅在重复热点足以摊销编译时立项。 |
| G · Windows ARM64 原生 | [主说明](../README.md) 中的 `iuwp-native-arm64.exe` | 真机先核对现有基础用例，再分别验证线程寄存器、系统调用、PAC、dyld 和共享缓存。交叉编译成功只说明能产出目标文件。 |

## 已有证据与容易误判的地方

数据来自 [研发记录](../walkthrough.md) 和 [WSM 对照](../tools/wsm/README.md)，可按提交号追溯。Windows 10 x64、iOS 27.3、Aidoku 0.9-4。不同日期、窗口模式和任务的结果不能相除估算加速比。

| 记录 | 观察 | 对下一步的意义 |
|---|---|---|
| `fdd8166` | 固定部分固件目录句柄后，临时安装首帧单次 15.231 → 13.538 秒，RGB 一致，未清系统文件缓存 | 文件访问也占时间。重新测量时记录系统缓存状态。 |
| `d91cefe` | 设置点击至提交 12.011 秒，其中抬手至成功合成开始 11.001 秒，约 91.6% | 这段含布局、客体执行、等待及推迟合成。剩余 1.010 秒还包括输入处理，不能全算作 GPU 时间。 |
| 间接跳转计数试验 | 一级未命中从 8.50% 降至 4.55%，二级仍未命中次数变化很小。该次采样未见整个翻译缓存清空 | 先分清跳转目标查找、机器码重译、地址翻译 TLB 和 dyld 文件缓存。四者的失效原因不同。 |
| `36f9cd8` | 双槽跳转缓存改善交替调用微基准，Aidoku 首帧和点击没有改善，已撤回 | 不重复此方案，保留代码重映射正确性检查。 |
| `01f27a4` | 稀疏二级页表在微测中更快，Aidoku 两次切页均较慢，已撤回。主线只保留整段校验后跳过相同权限更新的改动 | 重新测量 TLB 失效时沿用新基线，避免重复相同的页表实验。 |
| 早期无窗口三次切页 | Unicorn 首帧 33.48 秒、累计 85.45 秒。WSM/Dynarmic 分别 76.55 和 222.83 秒。单轮且有并行负载 | 仅说明当时集成路径较慢。当前默认仍用 Unicorn。需同批复测后才能决定切换。 |

## 可复现的最小流程

在仓库根目录用 PowerShell 7。沿用 [Aidoku 环境准备](../README.md#用真实-ipa-验证书库设置和阅读)，使用自行准备的可信 IPA、固件和已构建的宿主。仅运行与本任务相关的命令。

```powershell
$py = '.venv/Scripts/python.exe'
$ipa = '.cache/aidoku-local/Aidoku-v0.9-4.ipa'
$sysroot = '.cache/sysroot'
git rev-parse HEAD

# 常规窗口计时
& $py -B tests/aidoku_benchmark.py $sysroot $ipa --window-settings

# A 的单独采样轮，不能和未采样轮直接比较性能
& $py -B tests/aidoku_benchmark.py $sysroot $ipa --window-settings --profile-guest

# C 的双后端对照，需要事先构建 WSM，使用同一组三次切页任务
$wsm = '.cache/wsm-probe/probe.exe'
& $py -B tests/aidoku_benchmark.py $sysroot $ipa --host $wsm --compare build/iuwp.exe --tabs
```

- 客体采样约每 2 毫秒记录翻译块入口，4 KiB 区间只用于汇总。用 Windows 宿主 CPU 采样和线程等待记录补齐时间线。不要把客体样本数换算成编译耗时，或把多线程累计 CPU 时间与墙钟时间直接相加。
- 若某阶段可消除的串行工作占总时间比例为 f，理论加速上限为 1/(1−f)。例如新翻译只占 10% 时，完全消除它也只能获得约 1.11 倍加速。该数字是例子。
- 初筛复用已有记录，候选方案只跑相关小测和一个真实操作。决定合入前对有收益的方案交替运行基线和候选，记录原始值、波动、画面或回调一致性、峰值提交内存。并行开发时错开正式计时，避免争抢 CPU 和同名输出文件。

## Rosetta 2 能借鉴到什么程度

[Apple 架构说明](https://support.apple.com/guide/security/rosetta-2-on-a-mac-with-apple-silicon-secebb113be1/web)确认 JIT、AOT 和译码产物与原始映像身份绑定。Rosetta 2 将 x86-64 翻译到 ARM64，iUWP 在 x64 上方向相反，还需提供 Darwin 接口。Apple 的实现和硬件条件不能直接移植。下列设计均为待验证方案。

1. **按需预热，再决定是否保存机器码。** 热点清单只存映像 UUID、内容哈希和相对地址，加载后重新解析地址。预热仍需重新翻译。跨进程复用机器码还要处理宿主地址重定位、异常恢复元数据、CPU 特性、后端和桥接 ABI、固件及构建版本。拒绝不可信或失配产物，回退正常翻译。不要直接落盘 Unicorn 进程内的翻译块或函数指针。共享只读代码与各进程可写数据分离，COW 不能代替代码重定位。
2. **用已有返回预测实现做对照。** [公开技术分析](https://dougallj.wordpress.com/2022/11/09/why-is-rosetta-2-fast/)讨论返回预测。锁定的 Dynarmic 已提供 [ReturnStackBuffer 和 FastDispatch](https://github.com/x86sim/dynarmic/blob/fa4b961903e5fbaea7e2dd21b43779b7cc9e7f12/src/dynarmic/interface/optimization_flags.h)及 [x64 实现](https://github.com/x86sim/dynarmic/blob/fa4b961903e5fbaea7e2dd21b43779b7cc9e7f12/src/dynarmic/backend/x64/a64_emit_x64.cpp)。核实当前配置。按实际客体返回地址和映射代次校验，异常展开、跨线程恢复、PAC、权限变更和代码重映射时允许失配回退。不能机械地把 BL/RET 替换成宿主 CALL/RET。
3. **少走重复路径。** [Unicorn FAQ](https://github.com/unicorn-engine/unicorn/blob/master/docs/FAQ.md) 与 [QEMU TCG 文档](https://www.qemu.org/docs/master/devel/tcg.html)解释插桩、块链接和失效。先读现有预算内联补丁。Fastmem 要保留 16 KiB 客体页、权限、COW 与缺页语义。保持指令预算和故障恢复，不能通过关闭检查制造加速。
4. **有证据再增加编译层。** [Ryujinx PPTC 使用说明镜像](https://git.aocro.com/mirrors/Ryubing/wiki/Setup-%26-Configuration-Guide)提供持久化思路。[HQEMU](https://experts.umn.edu/en/publications/hqemu-a-multi-threaded-and-retargetable-dynamic-binary-translator/)研究后台优化热点，[LCTES 2024 共享库加速论文](https://doi.org/10.1145/3652032)研究宿主函数复用。它们没有给出 iUWP 的预期收益。

## 并行交付

默认使用独立构建和日志目录。A 维护计时口径，B 负责 Unicorn，C 负责 WSM，D 至 G 优先在独立目录做原型。需共同改动加载器、基准或补丁时先协调归属。每轮注明引入源码的上游版本与许可，保留默认后端。按仓库约定更新根目录研发记录，避免替换其他人的条目。

建议每项调查提交下列简报，便于其他人复查和决定是否继续。

```text
任务编号 / 负责人 / 基线和候选提交
假设及能推翻它的观察
设备 / 系统 / 固件 / IPA / 后端选项 / 缓存状态
最小复现命令和原始数据位置
分阶段耗时 / 画面与行为 / 内存 / 失败样例
结论（保留、撤回或证据不足）及下一步
```
