# Walkthrough

## 2026-12-19T17:23:50+08:00 Import iNT under /iNT

Import A-BenLi06/iNT at f1da472727e4a0c861e0e11670fee032a949e8e9 from codex/ios27-userspace. Keep the original Git tree intact under iNT and retain the source commit as the second parent so its history remains available. The existing root readme.md stays unchanged.

## 2026-12-20T01:06:12+08:00 Import WSM under /wsm

Import teamCreating/wsm main at 429c99477066133dc453f884d4fed467cc7fdd5f as a subtree. Retain the upstream commit as a second parent and verify that iNT and the root readme remain unchanged.

[iNT 过往开发记录](iNT/walkthrough.md)

## 2026-12-20 01:26:29 UTC+08:00 · 合并 WSApple 的 iNT 系统分支和 WSM 历史

将 https://github.com/teamCreating/WSApple.git 接为 wsapple，保留 origin 指向 iNT，集成分支跟踪 wsapple/main。以本地 3ac86eb 和 WSApple ab4bb7d 为两个父提交。远端 iNT/ 等同于 f1da472，先用 Git 三方合并还原到同一目录，逐项协调启动、端口和测试冲突。原样纳入 wsm/ 的 429c994 源码和许可。上游两份导入记录可用 git show ab4bb7d:walkthrough.md 和 git show ab4bb7d:iNT/walkthrough.md 查看。

保留桌面 IPA、独立服务授权、审计版本和跨 exec 签名校验。接入受信服务代理的映像替换、独立 bootstrap 与注册端口、启动树内 POSIX 共享内存、只读可清除内存条目、子进程身份快照、显示尺寸和进程资源限制。两条分支对凭据及进程活跃标记的模型不同，沿用主线受控派生和 dirty 语义，未启用旧分支的任意运行时 UID/GID 改写。拒绝未知 exec 约束的测试使用单独数据卷，确保命中预期检查。

本机 Windows x64 上，WSM 兼容桥 Rust 测试 9 项、iNT runtime 39 项、IPA 42 项、cache 55 项通过。原版固件显示回归验证 393×852@3 和 360×780。新增 integration/darwin.py，用相同无固件 ARM64 Mach-O 验证两个宿主的 task_self、write、退出码 37 和拒绝异构映像。WSM 宿主使用开发中的原生依赖适配构建，完整工作区验证单独记录。

## 2026-12-20 01:38:45 UTC+08:00 · 对齐 WSApple 目录并验证两端构建

将 iNT 的源码、构建入口和历史记录移到 iNT/。把平铺的 C++ 宿主拆成 runtime、execution、loader、darwin、ipc、vfs、network、security、services、windows，抽出 Memory、Mounts、执行入口和信任服务声明。增加跨模块循环检查。WSM 和 iNT 共用带版本锁的 Dynarmic 准备过程，独立编译原生桥。根入口负责构建、测试、启动和会话隔离。修正子目录下 Git 应用补丁时跳过带 diff 头的文件。

实测确认挂载检查会拒绝经过目录连接的映像，已移除临时连接，改用实体构建目录和独立虚拟环境。Quick、SystemBoot 五组、共享 ABI、三后端示例、实验桥及两种 ARM64 交叉链接通过。WSM 的 243 项测试成功，1 项在 XPACI 报 UndefinedInsn，17 项忽略。上游缺少定制 vendor，保留原始断言。Windows ARM64 未真机执行。后续主项目使用以 teamCreating/WSApple 为 origin 的独立检出。

## 2026-12-20 03:06:50 UTC+08:00 · 修复 Phase 5 图形桥的首次构建检查

在固定的 reims-vgpu 85d71eb 上首次运行 wsm/scripts/build-vgpu.ps1，复现 Unexpected reims-vgpu Cargo.toml。原脚本只写了 37 位对象 ID，原始清单无法进入本地依赖替换分支。用上游文件和本机 git rev-parse HEAD:Cargo.toml 交叉核对，补齐缺少的 ce6。保留锁定提交、补丁后清单及客体资源校验。

用 git hash-object 复算，原始清单为 9d5c63eb330b1509c0022ad7a9a6ce6fe3a1028b，替换两项 metal2vulkan 依赖后为 a829f7afe32f56e49f48f9af9bf33a3577c8d32e。重跑脚本已进入 Cargo 构建。图形测试与指令兼容性结果在后续预研记录中单列。

## 2026-12-20 03:35:00 UTC+08:00 · WSM Phase 5 预研与本机验证

新增 [Phase 5 预研](wsm/docs/phase5-research.md)，从 WSM README 链入。依照路线图分开核对系统服务、网络配置、目录认证、launchctl 和图形登录。对照旧交接记录与当前 OOL 发送快照、跨页内存条目和输入队列实现。给出从稳定画面、双向光标反馈到 UID 501 用户图形作业和正常注销返回的验证顺序。

Windows x64 上执行 ./test.ps1 -Suite WSM，按顶层程序汇总，排除重复的子进程结果后为 237 通过、1 失败、17 忽略。原始组合用例仍在 XPACI 失败。使用 integration/darwin.py 的最小 Mach-O 单独运行 13 条样例，7 条对照正常退出，XPACI、PACGA、LDRAA、FJCVTZS、BLRAA、RETAA 各自在目标 PC 报异常。复跑报告中的脚本得到相同结果。未改运行时或放宽断言。

以项目缓存中的 Rust 1.98.1 和显式 MSVC、SDK 路径构建图形桥，首次及重复构建均成功，生成 DLL 与图形插件。Rust 1.90.0 构建的测试程序另启用 5 项 GPU 测试，全部通过，包含 /bin/testprog 的 321×240 DXGI 首帧。合计 242 通过、1 失败、12 项未运行。Phase 5 文件内 42 通过、8 项未运行。本机未配置 macOS 运行目录，真实固件、键鼠登录与注销待验。已核对 Markdown 本地链接及 PowerShell 语法。

仓库现有 post-commit 钩子在上一次提交时将 origin 的 codex/wsapple-modules 从 643c3dd 推进至 e41a00a。报告仅提交到本地，本次提交单独指定空钩子目录，不更改仓库配置。
