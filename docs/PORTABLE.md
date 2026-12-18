# iNT Windows x64 便携预览

将 ZIP 解压到一个固定目录，打开 `build/Library/iUWP.Library.exe`。在「目录设置」中选择已准备的 iOS 系统目录，然后导入可信的未加密 IPA。Windows 用户目录下的 `%LOCALAPPDATA%\iUWP` 配置及应用库默认路径沿用开发版。已有快捷方式继续指向原位置。移动解压目录后，可在新位置打开 iNT Manager 并重新创建快捷方式。

包内附带自包含的 .NET 10 Windows Desktop Runtime、CPython 和 Pillow。ZIP 只含 Windows x64 应用模式运行所需的文件，例如 Windows 宿主、UIKit 桥和应用内剪贴板组件。固件、IPA、用户数据、构建工具、测试资产和独立进程剪贴板组件均由包之外提供。开发预览只运行可信应用。

## 在开发环境打包

从 iNT 源码目录执行以下命令。`-RuntimeBuild` 可指定已有的 `build` 目录，其中包含 `iuwp.exe`、`Runtime` 桥和 `x64` 下的 Unicorn 许可文本。`-Output` 可指定输出路径。

```powershell
./build.ps1 -Library
./tools/package-portable.ps1
```

默认输出为 `build/iNT-portable-win-x64.zip`。脚本通过 `dotnet publish` 使用固定版本 10.0.16 的 x64 .NET 和 WPF 运行时，通过对应上游 SHA-256 校验 CPython ZIP 和 Pillow wheel。下载和 NuGet 缓存放在 `build/portable-input`，重复打包会重新核对两个 Python 归档。打包清单 `package.json` 记录构建用 SDK、打包源码状态和包内文件 SHA-256。预编译宿主与桥的精确版本由其文件 SHA-256 标识。

- [.NET 10.0.16 发布记录](https://github.com/dotnet/core/blob/main/release-notes/10.0/10.0.16/10.0.16.md)及 [WPF 源码](https://github.com/dotnet/wpf/tree/v10.0.16)。许可与 notices 位于 `licenses`。
- [CPython 3.14.11 Windows 版本清单](https://www.python.org/ftp/python/3.14.11/windows-3.14.11.json)。Python 许可位于 `python/LICENSE.txt`。
- [Pillow 13.0.0 wheel](https://pypi.org/project/pillow/13.0.0/#files)。Pillow 和随 wheel 提供的第三方许可位于 `python/packages/pillow-13.0.0.dist-info`。
- [Unicorn 2.1.4](https://github.com/unicorn-engine/unicorn/tree/8028ec436f2d9376525352dd38ed9ed6b9f6be10)，项目构建脚本将它静态链接到桌面宿主。Unicorn 补丁在源码目录 `tools/unicorn`，iDroid 和 ioswine 来源见项目源码的 `third_party`。

发布范围限于本地便携预览。Windows 11 和 ARM64 运行包仍需分别验证。
