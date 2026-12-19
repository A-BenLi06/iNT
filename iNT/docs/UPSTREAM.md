# 上游来源与 Windows 适配

构建入口和随附许可文件记录实际使用的版本。更新依赖时，沿用现有固定版本、归档摘要和针对性回归入口。分发快照的 .NET、Python、Pillow 与固件提取器依赖见[便携包清单](PORTABLE.md)。

| 上游与固定版本 | iNT 中的使用方式 | 适配及核对入口 |
| --- | --- | --- |
| iDroid `a64df1c` | 复用 Darwin ABI、Mach-O 布局、MIG 名称、IPA 预检和固件读取组件。原版固件文件由用户环境提供。 | VFS、计时、进程、地址空间及文件提取使用 Windows 宿主接口。见[适配记录及 GPL v3 许可](../third_party/idroid/README.md)和[提取器构建入口](../tools/build-firmware.ps1)。 |
| ioswine `6abc931e` | 复用 UIKit 触控和键盘桥、XPC 消息、信任服务桥、图层格式及上游应用探针。 | 客体图层由 Windows 窗口显示。现行 DirectComposition 路径处理窗口纹理及纵向滚动增量。MIT 代码与具体改动见[适配记录](../third_party/ioswine/README.md)。 |
| WSM `875f781` | Windows x64 的可选 IPC 桥复用会话、Mach 权利、消息队列、内存对象和共享映射。 | 本地补丁添加私有管道、服务授权和私有启动审计身份。正常桌面 CPU 后端继续由 Unicorn 提供。见[固定构建、补丁和 GPL-3.0-only 说明](../tools/wsm/phase3/README.md)。 |
| WSM `96c22ae` 与 x86sim/Dynarmic `fa4b9619` | Windows x64 实验执行后端复用 WSM 内存模型、Dynarmic 和时钟。 | 固定依赖归档摘要，保留 Win64 ABI、16 KiB 客体页和后端对照。Dynarmic 主体采用 0BSD，依赖清单见[版本锁](../../tools/wsm/sources.lock)及[实验构建说明](../tools/wsm/README.md)。 |
| Unicorn `8028ec4`（2.1.4） | Windows x64、ARM64 的默认翻译后端。 | 本地补丁随构建应用，两个架构使用同一份固定源码。[构建脚本和许可文件入口](../tools/build-unicorn.ps1) · [性能验收](PERFORMANCE.md) |
| x86sim `b46f5e1` | 复用未修改的 Mach-O 装载命令结构与常量。 | [文件出处与 GPL v3 许可](../third_party/x86sim/README.md) |
| Apple XNU `f6217f8`、libpthread `42d026d`、launchd `d448a1c` | 用于 Darwin 系统调用、进程属性、线程和服务协议的行为对照。 | 主线执行由可信本地固件提供的原版 dyld、框架与服务。[已核对的 ABI 来源](../third_party/idroid/README.md) |
| Megler `ad2bdf2` | Windows 文件选择器线程策略和实验 ARM64 原生异常分派的参考。 | [选择器适配](../third_party/ioswine/README.md) · [ARM64 异常分派参考](https://github.com/Computershik73/megler-w10m/blob/ad2bdf224ae2675acd364f791052a5f4926804bd/core/src/arm64/mg_patch_arm64.c) |

Metal 的后续研究继续跟踪 ioswine 的 Vulkan 助手和 UniXNU 的 Metal 转换层。移植前核对 Android 或 Darwin 宿主依赖，并在各自许可范围内选择可用组件。Windows 图层合成的现有验收见[实施状态](IMPLEMENTATION_STATUS.md)。[ioswine Vulkan 助手](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/gpu/metal-helper) · [UniXNU/metal2vulkan](https://github.com/UniXNU/metal2vulkan)
