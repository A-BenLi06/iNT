# iNT Windows 便携预览

将对应架构的 ZIP 解压到一个固定目录。x64 打开 `build/Library/iUWP.Library.exe`，ARM64 打开 `build/Library-arm64/iUWP.Library.exe`。在「目录设置」中选择已准备的 iOS 系统目录，然后导入可信的未加密 IPA。firmware 版 ZIP 随附对应架构的提取器，可在目录设置中选择「从 IPSW 准备…」。Windows 用户目录下的 `%LOCALAPPDATA%\iUWP` 配置及应用库默认路径沿用开发版。已有快捷方式继续指向原位置。移动解压目录后，可在新位置打开 iNT Manager 并重新创建快捷方式。

包内附带自包含的 .NET 10 Windows Desktop Runtime、CPython 和 Pillow。x64 与 ARM64 应用模式包含对应的 Windows 宿主、UIKit 桥和应用内剪贴板组件。Windows x64 可以额外打包独立进程剪贴板。固件、IPA、用户数据、构建工具和测试资产由包之外提供。开发预览只运行可信应用。

要让另一份 Manager 使用独立配置，可在其进程环境中将 `INT_MANAGER_PROFILE` 设为配置目录的绝对路径。该目录存放 `library.json` 和默认应用库 `Apps`。未设置时继续使用 `%LOCALAPPDATA%\iUWP`。

## 在开发环境打包

从 iNT 源码目录执行下面的命令。`-RuntimeBuild` 可指定已有的 `build` 目录。目录包含对应架构的宿主、`Runtime` 桥和 `x64` 或 `arm64` 下的 Unicorn 许可文本。`-Output` 可指定输出路径。

```powershell
./build.ps1 -Library
./tools/package-portable.ps1
./build.ps1 -Library -Arm64
./tools/package-portable.ps1 -Architecture arm64
```

默认输出为 `build/iNT-portable-win-x64.zip` 或 `build/iNT-portable-win-arm64.zip`。脚本通过 `dotnet publish` 使用固定版本 10.0.16 的 .NET 和 WPF 运行时，通过上游 SHA-256 校验对应架构的 CPython ZIP 和 Pillow wheel。发布前核对宿主、Manager、CPython、Pillow 原生模块及 .NET/WPF 原生库的 PE 架构。下载和 NuGet 缓存在 `build/portable-input`。打包清单 `package.json` 记录架构、构建用 SDK、打包源码状态和包内文件 SHA-256。

### 可选固件提取器

在开发环境中执行以下命令，生成附带提取器的 iNT 便携包。首次构建或更新提取器后重新生成对应源码归档。可通过 `-CacheDirectory` 复用另一个工作树的 Go SDK、模块和 iDroid 缓存，通过 `-ZigPath` 使用现有的 Zig。若运行时和提取器位于不同构建目录，可指定 `-RuntimeBuild` 和 `-FirmwareBuild`。

```powershell
./tools/build-firmware.ps1 -PrepareDistribution
./tools/package-portable.ps1 -IncludeFirmware
./tools/build-firmware.ps1 -Architecture arm64 -PrepareDistribution
./tools/package-portable.ps1 -Architecture arm64 -IncludeFirmware
```

默认输出为 `build/iNT-portable-win-x64-firmware.zip` 或 `build/iNT-portable-win-arm64-firmware.zip`。ZIP 包含 `build/iuwp-firmware.exe`，以及与该二进制绑定的 `source/firmware-source.zip`。ARM64 提取器的构建输入位于 `build/arm64`，x64 位于 `build`。源码包提供适配器、Go 模块源码、AEA、所用 Zig 运行时源码、许可证和重建说明。打包时验证两份 SHA-256，`package.json` 记录工具链、上游版本和 `go version -m` 确认的实际链接模块。固件和 IPA 由用户提供，Go 和 Zig 仅用于重建。[Go 许可](https://go.dev/LICENSE) · [iDroid 源码](https://github.com/tiann/iDroid/tree/a64df1cec9600a74c423cf9f0f61a056b09be953/tools/fwprep/aea) · [lzfse-cgo](https://github.com/blacktop/lzfse-cgo/tree/v1.3.0) · [MinGW-w64 许可](https://github.com/ziglang/zig/blob/0.14.1/lib/libc/mingw/COPYING)

### Windows x64 独立进程剪贴板

使用 PowerShell 7.3 以上、MSVC x64、Rust 1.90.0 x86_64-pc-windows-msvc、Zig 0.14.1 和 `tests/ld64.py` 的固定 Darwin 链接器。工作区已含对应的桌面宿主和 UIKit 桥时，运行以下命令。

```powershell
./tools/build-isolated-pasteboard.ps1
./tools/package-portable.ps1 -Architecture x64 -IncludeIsolatedPasteboard
```

可用 `-RustBin` 指定现有 Rust 工具链，`-CargoHome` 指定已有公共依赖缓存。构建输入也可以用 `-Python`、`-Zig` 或 `-DarwinLinker` 显式定位。默认产物是 `build/iNT-portable-win-x64-pasteboard.zip`，也可与 `-IncludeFirmware` 合用。打包器从 `build/isolated-pasteboard` 读组件和发行清单，可以用 `-IsolatedPasteboardBuild` 指定另外的目录。普通包仍含应用内剪贴板。独立进程组件只提供 Windows x64 版。

该选项加入 `phase3-sessiond.exe`、`iuwp_phase3.dll` 和 `Runtime/iUWPPasted`。源代码 ZIP 包含固定 WSM 源、补丁、实际构建的 Rust 源、Cargo 的锁文件与离线依赖、原版 ioswine 派生客体代码、适用许可证和重建命令。打包清单绑定三个组件、源码 ZIP 和说明的 SHA-256。运行版使用静态 MSVC CRT。对应源码位于 `source/pasteboard-source.zip`，说明位于 `licenses/isolated-pasteboard-NOTICE.txt`。[WSM GPL-3.0-only 源](https://github.com/teamCreating/wsm/tree/875f7815d13b744dede55eb4701d214bb811a7cf) · [ioswine MIT 源](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a)

已有用于构建验证的固定 ioswine 检出时，可以给解包验证提供临时客体探针。探针和固件保存在本机。

```powershell
./.venv/Scripts/python.exe tests/pasted.py --package-probe build/PasteboardSmoke.ipa
./.venv/Scripts/python.exe tests/portable.py build/iNT-portable-win-x64-pasteboard.zip .cache/sysroot --pasteboard-probe build/PasteboardSmoke.ipa
```

验证用解包版的 Python、启动器和宿主拉起专用会话，检查独立来宾剪贴板的初始空板、Unicode、192 KiB、256 KiB 与替换。

### 包内运行时来源

- [.NET 10.0.16 发布记录](https://github.com/dotnet/core/blob/main/release-notes/10.0/10.0.16/10.0.16.md)及 [WPF 源码](https://github.com/dotnet/wpf/tree/v10.0.16)。许可与 notices 位于 `licenses`。
- [CPython 3.14.11 Windows 版本清单](https://www.python.org/ftp/python/3.14.11/windows-3.14.11.json)。Python 许可位于 `python/LICENSE.txt`。
- [Pillow 13.0.0 wheel](https://pypi.org/project/pillow/13.0.0/#files)。Pillow 和随 wheel 提供的第三方许可位于 `python/packages/pillow-13.0.0.dist-info`。
- [Unicorn 2.1.4](https://github.com/unicorn-engine/unicorn/tree/8028ec436f2d9376525352dd38ed9ed6b9f6be10)，项目构建脚本将它静态链接到桌面宿主。Unicorn 补丁在源码目录 `tools/unicorn`，iDroid 和 ioswine 来源见项目源码的 `third_party`。

### 本地预览验收

下表的本地打包快照为 `45ccf4c`。包含独立 Manager 配置目录、Manager 提前唤回现有窗口和 DirectComposition 滚动预览。Windows 10 22H2 x64 上，从 Unicode 解压目录打开 Manager，通过原生文件和目录对话框选择完整的 iPhone 14 iOS 27.3（24C69）IPSW，准备并保存新运行目录。重开 Manager 后检查环境，导入并启动原版 Calculator，实际点击显示数字 `2`。ARM64 包通过完整文件和原生组件架构校验。[原版固件资料与 SHA-256](https://ipsw.me/download/iPhone14,7/24C69/)

| 架构 | 本地文件 | 包 SHA-256 | 验证 |
| --- | --- | --- | --- |
| x64 | `build/iNT-portable-win-x64-firmware-45ccf4c.zip` | `6a953137acbd85a8bdd1c6c3aebee46a2569f1bf947644c40cbc290c3aaa0271` | 574 项内容、15 项原生组件、完整 IPSW 的首次 GUI 准备与原版应用实跑 |
| ARM64 | `build/iNT-portable-win-arm64-firmware-45ccf4c.zip` | `d09201e8fee7ba90f02bc6774f1be40be943b5505dacfa6a8fdfad9c68d76855` | 572 项内容、14 项原生组件，真机运行待验证 |

可用 `./test.ps1 -Suite Platform -PortableZip <ZIP>` 检查归档文件和原生组件 PE。传入 `-Sysroot <目录>` 后，匹配架构的机器会再运行包内 TapLamp 和 Manager。Windows 10 x64 已完成运行复测。Windows 11 24H2 x64 在断网 Hyper-V 中通过便携 Manager 导入和 EditProbe 首帧实跑。ARM64 真机仍待验收。

将解包后的 iOS 系统目录放在支持 Windows 文件标识的卷上，例如 NTFS。若检查运行环境时提示无法获取加载器文件标识，请选择磁盘上的已解包目录。
