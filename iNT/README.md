# iNT · Windows 上的 Darwin 用户态兼容子系统

本文中的命令均在 `iNT/` 目录执行。跨运行时构建和启动见 [WSApple 工作区](../readme.md)，macOS 运行时见 [WSM](../wsm/README.md)。

把 IPA 导入一次，之后从 Windows 直接打开应用，在独立窗口中操作，重启或更新后保留数据。宿主面向 **Windows 桌面 x64 和 ARM64**，以 iOS 27.3 为参考。原 UWP、AppX 和 AppContainer 实验保存在研究分支 `codex/uwp-research`（`e6216e7`），可用 `git show codex/uwp-research:README.md` 查阅原部署流程。

[Roadmap 2.0](docs/ROADMAP.md) · [iNT 0.5 实施状态](docs/IMPLEMENTATION_STATUS.md) · [架构](docs/ARCHITECTURE.md) · [统一测试入口](docs/TESTING.md) · [双架构离线验证](#双架构离线验证)

## 用真实 IPA 验证书库、设置和阅读

Windows 10 x64 上已使用 iOS 27.3（24C69）和 [Aidoku v0.9-4](https://github.com/Aidoku/Aidoku/releases/tag/v0.9-4) 验证全新安装、重启后保留设置、添加本地书源、打开 CBZ、滑动翻页、直接关闭 Windows 窗口保存进度和重启续读。内置 Suwayomi 和外部 WebAssembly 书源也已通过[本机 HTTP 阅读检查](#通过本机-http-读取章节)。本机全新安装后，宿主启动到首帧的[三次测量中位数](#测量-aidoku-首帧)为 35.57 秒。公网书源、同步和长时间后台运行尚未验证。

先按下文准备本地系统目录，提取 `tools/firmware/uikit.paths` 列出的字体、CoreGlyphs 和其他显示资源。运行 `./build.ps1 -Test -Library` 后，可以将自行取得的 IPA 导入桌面应用库，或在 PowerShell 7 中运行以下命令。文件名按本地路径替换。

```powershell
$ipa = '.cache/aidoku-local/Aidoku-v0.9-4.ipa'
$apps = '.cache/aidoku-local/desktop'
.venv/Scripts/python.exe tools/ipa.py --library $apps install $ipa
.venv/Scripts/python.exe tools/ipa.py --library $apps run --window --auto-uikit --sysroot .cache/sysroot --display 390x844 app.aidoku.Aidoku
```

在桌面应用库中选择 Aidoku，点击「应用数据」旁的「打开文件夹」，将自己的样本放入 `Documents/Local/书名/Chapter 1.cbz`。可在同一目录放置 `cover.png`。在 Aidoku 的 Browse 页点右上角的加号，选择 Local Files 的 GET，点 Done。等界面返回 Browse 后，打开 Local Files → 书名 → Start Reading Ch.1。若上一次抓帧打断了自动刷新，重启时可能出现 Library Refresh Interrupted，可点 Cancel 关闭提示。

默认从右往左阅读。用鼠标在正文向右拖动进入下一页，向左拖动返回。关闭无痕模式，等底栏显示新的页码后，可直接点 Windows 窗口的关闭按钮。应用会在场景退到后台时保存进度。等应用库显示已关闭，再打开同一章节即可续读。也可以先点阅读器左上角的 × 退出章节，在章节列表确认页码。

自动测试检查指定版本的 SHA-256，在六个临时目录分别安装。测试不接触个人应用库，IPA 和固件不随仓库分发。整套检查会启动应用十四次，在 x64 翻译模式下可能需要二十分钟以上。

```powershell
# 全部检查
.venv/Scripts/python.exe -B tests/aidoku.py .cache/sysroot $ipa -v
# 在独立 Win32 桌面打开无痕模式，关窗后重启并检查开关和数据库
.venv/Scripts/python.exe -B tests/aidoku.py .cache/sysroot $ipa -v Aidoku.test_window_settings
# 在独立 Win32 桌面打开添加书源面板，关闭后切到设置页
.venv/Scripts/python.exe -B tests/aidoku.py .cache/sysroot $ipa -v Aidoku.test_window_source_sheet
# 在独立 Win32 桌面滑动翻页后直接关窗，再启动续读
.venv/Scripts/python.exe -B tests/aidoku.py .cache/sysroot $ipa -v Aidoku.test_close_window_cbz
# 只验证默认滑动和重启续读
.venv/Scripts/python.exe -B tests/aidoku.py .cache/sysroot $ipa -v Aidoku.test_swipe_cbz
# 只验证点按翻页和已读标记
.venv/Scripts/python.exe -B tests/aidoku.py .cache/sysroot $ipa -v Aidoku.test_local_cbz
```

- 书库与设置检查核对原始主程序、Info.plist 和 AsyncDisplayKit。三个进程依次打开书库、开启 Incognito Mode、重启后回到设置。开关变绿可能早于偏好落盘，因此第二次启动使用 `--close-after-frame`。检查偏好文件、开关颜色、SQLite WAL、数据库完整性与存储标识。截图写入 `build/aidoku-check-{library,toggle,settings}.png`。
- 窗口设置检查在全新安装中确认开关初始关闭，投递鼠标消息开启无痕模式，发送 `WM_CLOSE` 并等待 UIKit 退后台和终止。重开后只进入设置，核对开关仍为绿色、偏好仍为真，两份数据库标识不变。窗口截图写入 `build/aidoku-check-window-settings.png`。
- 设置页还检查底部五个标签图标是否可见，以及下方列表的图标和文字是否穿透标签栏。CPU 绘制暂时用纯色替代系统默认标签栏的背景模糊，仅在系统背景效果可见时生效。滚动边缘的透明状态、应用设置的背景图片和自定义底色保留原样。
- 添加书源面板检查从真实窗口读取 Browse 页，点击加号，核对导入按钮和四个 GET 按钮，点击 × 后逐像素比对 Browse 页，再进入设置。面板截图写入 `build/aidoku-check-add-source.png`。这项检查覆盖打开和关闭后的状态，中间帧另用 [ModalProbe](#弹窗和模态转场) 验证。
- 滑动检查用客体 UIKit 生成三页 CBZ。第一次启动添加本地书源，第二次打开章节并向右滑动一次，点 × 后只读核对 SQLite 中的第 2 页、未读完标记和阅读时间。第三次重新进入同一章节，不发送滑动或指定页码，核对缓存图片和第二页正文的像素。截图写入 `build/aidoku-check-{swipe-sources,swipe-closed,swipe-resumed}.png`。
- 关窗检查使用同样的三页样本。第二次启动在不可见桌面上创建真实窗口，投递鼠标消息打开章节并向右拖动。保持阅读器打开，发送 `WM_CLOSE`，等 UIKit 退后台和终止，然后核对数据库。第三次启动后核对续读页面。截图写入 `build/aidoku-check-{window-sources,window-resumed}.png`。
- 点按检查使用两页 CBZ。第一次启动添加本地书源，第二次进入章节并点击左侧翻页。测试比较解包文件和原始字节，将第二页屏幕区域与预期缩放图比较，检查章节完成标记和阅读时间。截图写入 `build/aidoku-check-{sources,page2}.png`。

Aidoku 默认关闭点按翻页。要在窗口里用鼠标点按翻页，可将下面的阅读参数放在应用标识符后面。它们只在本次启动生效。打开两页章节后，点击正文左侧三分之一区域进入第二页，点击中央可切换工具栏。

```powershell
.venv/Scripts/python.exe tools/ipa.py --library $apps run --window --uikit --sysroot .cache/sysroot --display 390x844 app.aidoku.Aidoku -Reader.readingMode rtl -Reader.tapZones left-right -Reader.disableDoubleTap YES -Reader.animatePageTransitions NO
```

点按检查还在临时库中关闭隐身模式，以核对已读标记。列表封面是异步加载的，可能比书名晚几帧出现。当前详情页的 SwiftUI 封面仍可能显示占位图。

### 测量 Aidoku 首帧

运行以下命令可复测当前宿主。每次用新的临时应用库安装指定版本的 IPA，准备好运行时后才开始计时。脚本以 10 毫秒间隔检查首帧 BMP 是否已有数据，并核对各次运行结束时画面的 RGB 像素。

```powershell
.venv/Scripts/python.exe -B tests/aidoku_benchmark.py .cache/sysroot $ipa --repeat 3
```

加上 `--compare 旧版宿主路径` 可按轮次交替先后顺序对比两个版本。加上 `--tabs` 可同时统计从启动到三次标签切换完成并退出的总耗时，此时像素比对针对切换后的画面。

在 Windows 上也可改用 `--window-settings`。脚本在隔离桌面启动应用，首次提交画面后点击设置标签，等待后续两帧并检查选中的标签。它复用现有 IPA 和 UIKit 桥，开启 `IUWP_FRAME_TIMING`，不需要完整系统调用跟踪。

```powershell
.venv/Scripts/python.exe -B tests/aidoku_benchmark.py .cache/sysroot $ipa --window-settings
```

给 `--window-settings` 加上 `--shortcut build/Library/iUWP.Library.exe` 可检查快捷方式的热启动路径。ARM64 使用 `build/Library-arm64/iUWP.Library.exe`。脚本依次通过完整宿主命令、宿主激活命令和应用库 `--open` 恢复最小化的设置页，检查原进程、窗口尺寸和选中标签。计时从创建各自的启动进程开始，到读回设置页为止，不包含 Windows 查找快捷方式的耗时。应用库遇到已运行的桌面窗口时先按数据目录尝试激活，命中后跳过 Python 和 UIKit 准备工作，运行中的应用继续沿用原有权限和尺寸。

给 `--window-settings` 加上 `--profile-guest` 可在 Unicorn 宿主中按阶段统计 ARM64 执行热点。脚本设置宿主环境变量 `IUWP_PROFILE_GUEST=1`，复用指令预算的时钟检查，约每 2 毫秒向标准错误写入一次翻译块入口地址和库名。默认关闭。输出依次覆盖启动至首次提交、首次输入至抬手事件处理完毕、到成功合成开始之前、合成至提交四段。中间推迟的合成计入第三段。各段还列出采样最密集的四个 4 KiB 地址区间及各自出现次数最多的翻译块入口。这里的区间用于聚合相邻代码，不对应客体页大小或函数边界。

每段按样本数列出前六项。库名按共享缓存内前一个镜像起始地址估算，跳板和镜像间隙可能归属不准。`outside-cache` 包含应用和其他独立映像。采样会扰动执行，比例仅反映所观察到的客体代码分布，不含阻塞期间的连续采样。比较实际延迟时请关闭采样。

窗口模式的 `first` 从准备隔离桌面到观测到首次提交，含启动与轮询开销。`tap-to-release` 和 `tap-to-submit` 都从桥首次取到按下事件开始，分别到抬手处理结束和设置页第一帧提交。`release-to-compose` 从 UIKit 处理完抬手到成功提交的那次合成开始，`compose-to-submit` 是该次合成耗时。两者之和 `release-to-submit` 不含 Windows 到 UIKit 的输入传递和提交后的上屏延迟。比较时保持窗口大小、系统缩放及桌面环境一致。

给 `--window-settings` 追加 `--scroll` 可以在同一窗口上滑设置列表。脚本检查设置标签和列表区域的像素变化，跨构建仍按拖动前的 RGB 比较。Windows x64 上 `04e2952` 单次测得，从准备拖动到 UIKit 处理完抬手前共提交 0 帧，随后 0.207 秒提交首帧。从发起拖动到观测到抬手后第三次提交共 3.004 秒，包含约 350 毫秒模拟手势、输入排队、后续刷新和轮询。提交次数不代表上屏帧率。

桌面 UIKit 窗口支持垂直滚轮。将光标移到列表上即可上下滚动，步长跟随 Windows 滚动行数，每行按屏幕高度的 1/40 换算，一次最多滚动一页。同一位置的连续增量会合并。列表可预览时，窗口先平移缓存画面，最终位置由 UIKit 决定。暂不处理分页视图、模态窗口、横向滚轮、按住 Ctrl 或 Shift 的滚轮，以及拖动或减速中的列表。用 `--window-settings --wheel` 检查 Aidoku 设置页下滚和返回，运行时需在 Windows 启用垂直滚轮滚动。

滚轮预览沿用拖动时的纹理和位移限制。启用 Windows 客户区动画时，先移动一步，再按 60 Hz 的时间点逐渐减速，约 133 毫秒内到达目标。窗口只在预览运动期间使用高分辨率单次计时器，错过时间点时按实际经过的时间追赶，无法使用时回退到窗口计时器。关闭动画时直接显示预览位置。收到已取走滚轮输入的画面、列表几何变化、取消操作或改变窗口大小都会结束预览。标题收起后，短列表仍可按已记录的标题展开位置向回预览。

滚轮直接修改 UIKit 的列表位置，首帧保持全分辨率。没有其他输入或动画时，约 100 毫秒后再安排一次刷新来补齐布局和列表边缘。点击和键盘事件仍保留两次补帧。滚轮基准的 `frames` 统计从位置变化到补帧结束的提交次数，`input-to-settled` 从桥取到输入计到最后一次补帧，不包含此后的空闲刷新。

使用 `--window-settings --wheel-preview` 可在双向滚动时额外验证，UIKit 提交前图标列应按滚动方向移动，底部标签栏应保持原位。`observed-at` 表示投递滚轮消息到取回窗口客户区图像的时间，包含主动等待和读图开销，不能据此推算显示器帧率。

开启 `IUWP_FRAME_TIMING=1` 时，宿主在预览绘制结束后记录 `iUWPWheel`，后两列为本次预览开始以来的微秒数和列表位移像素。滚轮基准的 `preview-paints` 统计位移改变的绘制次数，`first` 和 `last` 是首末次绘制耗时，`median-gap` 和 `max-gap` 是相邻绘制间隔的中位数和最大值。这些数据不含消息排队时间，也不代表 UIKit 的实际渲染帧率或显示器上屏时间。

使用 `--window-settings --wheel-inflight` 可分别检查首次滚动在设置偏移、布局和绘制期间反向的情况。设置偏移后，若焦点窗口未变且队首是同一坐标的非零滚轮输入，UIKit 会重新命中测试并在合成前再处理一批。若输入稍晚到达，布局结束时还可推迟一次绘制。两种处理不会在同一帧叠加。相同位置的滚轮增量先合并再限幅。窗口收到只包含前一次滚动的新画面时，依据更新后的列表范围预览尚未提交的一批移动。遇到遮挡、尺寸变化或无法确定输入顺序时交回 UIKit。

使用 `--window-settings --wheel-overlap` 可在首次下滚的补帧绘制期间立即反向滚动。窗口会接收这张补帧的像素。如果 UIKit 尚未取走新的滚轮输入，且列表边界和剩余行程不变，窗口会保留反向预览。测试检查补帧到达后图标列已经向下移动，以及 UIKit 完成反向滚动后列表回到顶部。

绘完可见窗口后，UIKit 桥在绘制列表边缘前检查桌面输入队列。已有输入等待时直接提交可见画面，日志显示 `refresh=skip-edges`。队列为空或旧宿主不支持查询时继续绘制边缘，显示 `refresh=edges`。`painted-to-pickup` 从补帧最后一个可见图层绘完计到桥取走反向滚轮输入，包含提交和等待下一轮事件处理的时间。

持续拖动可用 `--window-settings --scroll --drag-ms 1600` 复测，默认仍为 350 毫秒。`before-Win32-up` 统计发送抬手消息前已读到的提交，`before-scroll-release` 统计 UIKit 处理完抬手前的提交。交互窗口收到至少两个移动点且本批没有后续排队输入时，复用转场缩放逻辑绘制拖动预览，停下后恢复正常分辨率。x64 实测 1.6 秒拖动期间提交两次，350 毫秒快滑仍可能在 UIKit 首次提交前结束。

在 `--window` 启动参数中加 `--guest-env IUWP_DIRECT_COMPOSITION=1` 可试用 D3D11/DirectComposition。该路径让每个 UIWindow 纹理对应独立的合成表面，保留同一套层序和预乘透明度。可同时开启 `IUWP_RETAINED_WINDOWS=1` 让应用桥仅发送变化的纹理。滚动预览有完整边缘纹理时，DirectComposition 通过裁剪和平移同一张列表纹理移动可见内容，沿用固定栏和边缘像素。边缘不足或合成设备故障由原有画面路径处理。`--trace` 输出 `backend=dcomp` 和提交的纹理字节数。[DirectComposition 表面更新](https://learn.microsoft.com/en-us/windows/desktop/api/dcomp/nf-dcomp-idcompositionsurface-begindraw)

在 `run --window --uikit` 的应用标识符前加 `--guest-env IUWP_LAYER_SERVER=1` 即可试用 [X4 图层服务器和 X5 异步滚动](docs/HYBRID_EXPERIMENTS.md)。这个开关包含上面的保留窗口和 DirectComposition。完整覆盖的全宽列表可在 Windows 上直接跟随拖动或执行滚轮动画，UIKit 继续处理真实输入并确认最终位置。只在已验证的图层和缓存范围内生效。用 `--trace` 查看 `DirectComposition list` 的位移、动画时长和上传量。

Windows 还会用最近一次画面做短距离拖动预览。UIKit 桥提供全屏纵向 UITableView 或 UICollectionView 的可见范围和剩余行程。宿主仅平移列表区域内的缓存像素，最多移动可见区域高度的 1/12，新露出的区域优先使用列表图层中被固定栏遮住的内容。空闲刷新时，UIKit 桥将上下两段像素随当前帧提交，合计仍受 64 MiB 限制。首帧和输入后的首次重绘跳过额外绘制。Direct2D 在拖动时按需上传这张纹理，CPU 和 PrintWindow 在临时副本上使用相同的行范围。缺少可用行时沿用边缘底色。有模态控制器、上层窗口像素遮挡或几何条件不满足时跳过预览。拖动取消、新画面到达或松手 1.2 秒后撤销。应用仍由 UIKit 命中测试并决定实际滚动，固定分区标题、自定义手势和动态栏可能造成预览与最终位置不同。

在 Windows x64 的 Aidoku 设置列表中，350 毫秒快滑松手前，Library 图标由 y=297 移到 264，窗口变化仅在 y=148 至 794。此时客体提交数仍为零，宿主预览不计入 UIKit 帧率。可用 `tests/lifecycle.py <sysroot> Lifecycle.test_list_preview` 验证限幅、固定栏、反向拖动、透明混合、取消和遮挡。

用 `--window-settings --drag-preview` 可验证持续拖动时的反向移动。收到 UIKit 的半尺寸画面后，窗口以客体取走的最后一个触点为基准，预览后续尚未绘制的移动。若列表已到边界，预览只允许向列表内部返回。取消手势会恢复最近的客体画面。该测试在下一帧提交前读回图标列的位移，耗时包含主动等待和读图，不代表上屏帧率。

窗口拖动时，每轮最多处理两批同一触点的移动记录。收到至少两个移动点后可在同一轮派发紧邻的抬手并开始重绘。`input-to-release` 和 `input-to-first-submit` 都从 UIKit 桥取到拖动的首个输入开始，分别到完成抬手和首次提交。持续拖动时，首次提交可能早于抬手。这两项都不含宿主排队或上屏时间。

Windows 10 x64、iOS 27.3、Aidoku v0.9-4 在 390×844 窗口的单次测量如下。各次设置页 RGB 一致。数据来自不同轮次的开发，未控制 Windows 文件缓存和机器负载。

| 宿主 | 首次提交 | 抬手至开始合成 | 合成至提交 | 抬手至提交 |
| --- | ---: | ---: | ---: | ---: |
| `b13131e` | 23.153 秒 | 21.822 秒 | 0.606 秒 | 22.428 秒 |
| `3ce51a5` | 19.491 秒 | 18.328 秒 | 0.540 秒 | 18.868 秒 |
| 翻译块内累计预算（试验构建） | 19.185 秒 | 17.505 秒 | 0.500 秒 | 18.005 秒 |
| 复用指针认证的轮次修饰值 | 19.856 秒 | 16.421 秒 | 0.485 秒 | 16.906 秒 |
| 内存访问后内联检查退出标志 | 18.730 秒 | 14.503 秒 | 0.432 秒 | 14.935 秒 |
| 访存退出检查保留临时寄存器 | 17.452 秒 | 14.764 秒 | 0.416 秒 | 15.179 秒 |
| 按指令地址重排跳转缓存 | 17.160 秒 | 13.856 秒 | 0.453 秒 | 14.308 秒 |

本机 Windows 10 x64，iOS 27.3，无窗口 390×844。与 `55c4688` 的宿主各跑三次，首帧中位数由 44.19 秒降到 35.57 秒，六次画面完全一致。这组数据包含宿主的页面保护和 Unicorn 优化，期间还有其他测试并行运行。临时安装不会清空 Windows 文件缓存，耗时会随机器和负载变化。

随后以 `858e6f7` 为基线，同机依次运行旧版和启用指针认证计算缓存的新版各一次。首帧从 30.537 秒降至 26.993 秒，RGB 完全一致。新版另跑一次 `--tabs`，首帧 23.912 秒，启动、三次切换及退出合计 59.492 秒。单轮数据用于选择优化方向，尚未测出滚动帧率或单次点击延迟。

### 通过本机 HTTP 读取章节

使用同一份 IPA、系统目录和 `./build.ps1 -Test` 的产物。下面的测试在临时库中安装应用，只为本次运行启用 `--network loopback`。测试书目、章节和图片由本机提供，无需漫画站点或账号。脚本会实际操作界面，x64 翻译模式下每项测试需要数分钟。

```powershell
# 从 Suwayomi 设置页输入地址，再从 Browse 打开第一章
.venv/Scripts/python.exe -B tests/aidoku_online.py .cache/sysroot $ipa --verbose-http -v Online.test_suwayomi

# 首次联网准备锁定版本的 Rust 依赖，此后书源在本机离线编译
.venv/Scripts/python.exe -B tests/aidoku_plugin --prepare
.venv/Scripts/python.exe -B tests/aidoku_online.py .cache/sysroot $ipa --plugin --verbose-http -v Online.test_plugin
```

- **内置书源**使用 [Suwayomi 测试服务](tests/aidoku_server.py) 提供 Aidoku 实际调用的 GraphQL 接口。应用保存服务器地址，获取书目、封面、章节及三张由客体 UIKit 绘制的图片。
- **外部书源**使用 [Aidoku 官方 Rust 开发包](tests/aidoku_plugin/README.md) 构建测试书源。启动参数指定索引和语言，应用在添加书源页自行下载和解包 `.aix`。测试核对已安装的 `main.wasm`，再重启应用，通过该模块请求书目、详情、章节和两页图片。
- 两项测试都检查 SQLite、HTTP 请求和每页图片的缓存文件，并将阅读器显示的第一页与原图缩放后的像素比对。截图保存在 `build/aidoku-check-suwayomi.png` 和 `build/aidoku-check-plugin-reader.png`。另一次实测中，应用重启后能从缓存加载图片，并滑动到第二页。

系统 `UIWebView` 可用 WebKitLegacy 和 WebCore 处理可信应用包内的 HTML。已验证用 Foundation 读取 HTML，调用 `loadHTMLString:baseURL:` 后按相对路径加载独立脚本，在主线程收到加载完成回调并读回脚本修改后的 DOM。此路径无需开启下面的 WKWebView 脚本桥。直接用 `loadRequest:` 打开文件仍会失败。

对可信本地应用，`--guest-env IUWP_WEBKIT_BUNDLE_DOM=1` 可让 `WKWebView` 在自己的视图中嵌入上述系统页面。应用调用 `loadFileURL:allowingReadAccessToURL:` 时，首个参数须指向主应用包内的 UTF-8 `.html` 文件，第二个参数须为主应用包根目录 URL。只授权单个文件或子目录时桥会拒绝加载。该选项与下方空白页 JS 开关独立。

在 iOS 27.3 上已验证加载状态、导航完成回调、外部脚本、DOM 回读、单击变色和原生消息回调。桥使用 WebKitLegacy 的内部上下文，其他系统版本可能不兼容。返回的导航对象仅用于匹配回调。静止单击按视口比例转换为 DOM `click()`，不生成可信浏览器事件。在调用 `loadFileURL` 前注册的消息处理器可以接收主文档初始化脚本、外部脚本和定时器发出的消息。消息在 UIKit 主线程交付。处理器再次调用 `loadFileURL` 时，桥丢弃旧页尚未交付的消息。若系统缺少对应的 WebKitLegacy 窗口回调，桥会尝试在加载完成时接入，可能错过初始化消息。尚未覆盖子框架消息、完整触摸序列、网页自行跳转和历史导航。

**仅用于可信内容。** 这个选项没有 WebContent 进程隔离。入口文件检查不限制页面加载的每个子资源，脚本与客体应用共享文件和网络权限。请勿为不可信应用或包含外部内容的页面开启。

在 iOS 27.3 测试镜像上，需要从同版 OS Cryptex 补充 WebCore 框架信息。缺少它时 WebCore 后台线程可能崩溃。按下文准备好系统目录并设置 `$ipsw` 后执行以下命令。

```powershell
./build/iuwp-firmware.exe -volume 'Cryptex1,SystemOS' -paths -out .cache/sysroot $ipsw System/Library/PrivateFrameworks/WebCore.framework/Info.plist
.venv/Scripts/python.exe -B tests/firmware.py .cache/sysroot Firmware.test_webcore_dom
```

部分应用会在发起图片请求前，用空白 `WKWebView` 查询 `navigator.userAgent`。显示桥默认只处理这条查询，优先采用应用指定的值，必要时调用系统 WebCore 的默认生成器。回调在主队列异步执行。尚未实现 WebContent 服务、通用网络页面导航和网页登录流程。

可信本地应用可显式传入 `--guest-env IUWP_WEBKIT_LOCAL_JS=1`。未导航且没有加载中的页面时，客体桥可在主队列用系统 JavaScriptCore 执行脚本。每个视图有独立的 JSContext，支持字符串、数字、布尔值、null、undefined、普通对象与连续数组。结构化结果限 16 层、1024 个节点，键和字符串合计最多 65536 个 UTF-16 单元。循环引用、稀疏数组、访问器等不支持的结果返回 WKErrorDomain 5。限制只适用于回传值，代理对象仍可能执行脚本。没有 DOM、独立脚本超时或 WebContent 进程隔离，长脚本会阻塞客体主线程。

启用本地脚本后，可通过 `window.webkit.messageHandlers[name].postMessage(body)` 调用普通的 WKUserContentController 消息处理器。每个视图最多积压 16 条消息，超出时脚本会收到异常。桥对象提供 `name`、`body` 和 `webView`，尚未实现完整 WKScriptMessage、frameInfo、隔离脚本环境或带回复的处理器。

可信 UIKit 应用若在主程序签名的 XML 权利声明中列出了应用组，可在应用库详情的「显示方式」旁点击「私有应用组」。默认关闭。选一个组并保存后，下次从应用库、开始菜单或快捷方式启动时生效。更新保留选择，只有当前版本仍声明该名称时才启用。关闭后保留已有文件。这里仅提取候选名称，不验证签名信任，也不提供跨应用共享。

命令行可用 `tools/ipa.py private-group --name 组名 应用标识` 保存选择，或用 `private-group --clear 应用标识` 清除。本次启动也可显式指定一个组名，例如 `--guest-env IUWP_PRIVATE_APP_GROUP=group.app.ish.iSH`。客体的 NSFileManager 将该名称映射到当前安装的 `/Data/Library/SharedResources/AppGroups/<组名>`，沿用 ioswine 的目录布局。不同安装使用各自的数据目录，即使组名相同也不会共享数据。同名的 `NSUserDefaults` 偏好由系统 Foundation 写到该安装的 `/Data/Library/Preferences/<组名>.plist`。正常关闭窗口时，UIKit 桥会在原有退出时限内同时检查应用和指定组的偏好是否写完。强制结束进程、超时或存储失败仍可能丢失最近的修改。这项设置不授予系统权限，也不代表 iSH 已能运行。

## 从桌面应用库打开 IPA

已有宿主构建产物时，可以打包并在其他 Windows x64 环境解压运行。见 [便携预览打包与运行](docs/PORTABLE.md)。

在 Windows 上准备 PowerShell 7、Git、uv、.NET 10 SDK 和下文的 iOS 系统目录。桌面宿主没有系统级沙箱，请只导入来源可信的未加密开发包。

```powershell
./build.ps1 -Library -Arm64
./build/Library/iUWP.Library.exe
```

ARM64 机器使用 `build/Library-arm64/iUWP.Library.exe`。只构建 x64 时可省略 `-Arm64`。应用库依赖相应架构的 .NET 10 Windows Desktop 运行时、项目内的 Python 环境和桌面宿主。只改动 WPF 界面时可用 `./tools/build-library.ps1 -Arm64` 重新发布。

1. 在「目录设置」中选应用库和系统目录。默认使用 `%LOCALAPPDATA%\iUWP\Apps` 和项目内的 `.cache/sysroot`。设置保存在 `%LOCALAPPDATA%\iUWP\library.json`。可用「检查运行环境」让宿主解析 dyld、共享缓存及其子文件，并检查 UIKit 桥是否存在。若 `build/iuwp-firmware.exe` 可用，也可以点击「从 IPSW 准备」，选择可信的本地固件和保存位置。工具在新目录中提取应用模式需要的资源，核验通过后点击「保存」即可使用。首次构建提取器可运行 `./tools/build-firmware.ps1`。应用库请选择普通目录，避免目录联接和符号链接。客体文件打开路径还会拒绝多重硬链接，包括应用包、运行库和系统目录中的文件。制作本地测试目录时请使用独立副本。
2. 点击「导入 IPA」或把文件拖到窗口中。也可以把 IPA 路径作为程序参数。导入后选中应用，双击或点击「打开」。按 Ctrl+F 搜索名称或标识，按 F5 刷新。
   应用默认离线。需要联网时，先勾选「仅本次启动允许联网」。这会允许访问局域网和互联网。切换应用或启动时勾选自动清除，启动失败也不会保留。快捷方式不继承这个选项。
   UIKit 应用还可以在「剪贴板（仅本次）」选择「应用内」或「独立进程」。后者需要 x64 主机和配套的 WSM 组件。两个选项互斥，均与联网权限独立。[应用内剪贴板](#应用内剪贴板)的内容在进程退出时清空。
3. 在详情中选窗口尺寸，点击「添加到开始菜单」将应用放入当前用户的「iNT」文件夹，或用「创建快捷方式」自选位置。同名文件不会被覆盖。再次导入相同标识的包需要确认，更新后保留数据目录。快捷方式记录库路径、系统目录、应用标识和尺寸，应用已退出时读取当前版本。

   Windows 按应用数据目录的卷号和文件 ID 分配任务栏身份。新建的开始菜单项和快捷方式与对应窗口使用相同的 AppUserModelID。更新 IPA 保留原有分组。同一 IPA 安装在两个独立应用库中会分为两组。旧快捷方式仍可启动，若要关联任务栏分组需重新创建。通过脚本在安装前生成的链接没有数据目录标识。可用 `--window --trace` 查看宿主从 Windows 读回的 `desktop app-id`。

   从应用库或新建的快捷方式再次打开正在运行的应用，会尝试恢复同一数据目录的原窗口，保留所在页面、窗口尺寸和原有权限。应用库回到前台时会检查所选应用的窗口，保持前台时每秒刷新一次。从快捷方式启动的窗口也会显示「切回应用」，并清除和禁用本次联网与剪贴板选项。若切回时窗口已经退出，应用库会提示失败，需再次点击「打开」才能重新启动。更改联网或剪贴板选项、应用更新后，请关闭原窗口再打开以使用新设置或版本。Windows 可能限制窗口抢占前台。命令行可给 `run --window` 加上 `--reuse-window` 启用同样的行为。
4. 关闭应用后，在应用数据一栏点击「卸载」。iNT 将安装包和数据一起移到应用库下的 `.removed-<应用目录名>-<归档标识>`，完成后显示归档位置。同一应用重新导入时会创建新数据目录。若还没有重新导入，可将归档目录改回原应用目录名，再刷新应用库。归档仍占用磁盘空间，之前创建的快捷方式可在 Windows 中手动移除。

要复用下文的样例库，可执行 `./build/Library/iUWP.Library.exe --library .cache/desktop-apps --sysroot .cache/sysroot`。这两个参数只覆盖本次启动。加上 `--open` 和应用标识可直接启动应用。

图标支持独立 PNG 和 Apple CgBI 文件。安装时将主图标重新编码为 16 到 256 像素的多尺寸 `shell.ico`，保存在应用数据目录旁。窗口标题栏、Alt+Tab、开始菜单和自选位置的快捷方式使用同一份图标。更新包时沿用文件路径，资源管理器的图标缓存可能需要一段时间才刷新。旧安装可重新导入 IPA 并重新创建快捷方式。仅有 Assets.car 或找不到图标时会显示名称首字符。界面使用命令行的 `run --auto-uikit`，根据当前可执行文件是否定义 `_iuwp_submit_frame` 选择显示方式。移除了该符号的自带显示程序可以用下文的命令行显式选择模式。导入成功只表示安装完成，应用依赖的系统服务仍可能缺失。

## 启动未链接显示代码的 IPA

使用 `IUWPLocalApplication` 的桌面应用随窗口运行。最小化时，宿主通过已连接的 FrontBoard 会话移除当前场景的前台标记，UIKit 负责通知应用退到后台。还原窗口会恢复前台标记，普通切换焦点不会触发退后台。最小化期间停止抓帧，客体主循环仍可处理状态变化。

触摸屏或触控笔可通过 Windows 主指针操作应用。按下时忽略画面外的黑边，拖出画面时将位置限制在边缘。窗口按时间顺序处理系统合并的移动点，沿用鼠标拖动的列表预览。系统取消触点或转移捕获时取消手势。一次只处理一个触点，暂不支持双指缩放、笔压或笔侧键。输入转换已用合成记录验证，触摸屏和触控笔尚未实机验证。

窗口把鼠标按下事件立即交给 UIKit。若鼠标保持静止且 300 毫秒后仍未松开，窗口开始绘制按压状态。这样正常点击可以在两次整屏绘制之间完成，拖动仍会进入手势识别。松开或输入文字后，窗口会在首帧之后再采样两次，捕捉延迟生效的变化。大面积转场可以在这期间插入动画帧。滑动减速期间每次最多额外等 500 毫秒。无窗口的 `--frame` 与 `--wait-frames` 保持原有节奏。

已有画面时点击 Windows 关闭按钮，窗口先关闭。UIKit 进入后台后，桥继续运行主循环约一秒，给应用处理保存任务的时间。如果应用自己的持久化偏好和磁盘上的 plist 仍有差异，最多再等约七秒，再请求 UIKit 正常终止。检查只读取应用偏好，写入由 Foundation 负责。若应用无响应，宿主在约 12 秒后请求停止执行。启动时还没有画面可直接取消。强制终止、超时或应用本身不保存时，进度可能丢失。

无窗口的 `--frame` 默认在指定帧保存后结束。测试应用保存行为时，可给使用本地 UIKit 运行库的脚本加 `--close-after-frame`，保留最后一张前台画面，再走与关窗相同的退后台和终止流程。关闭超时会返回失败，原有的总时间和指令限制仍然生效。用 `tests/lifecycle.py` 中的 `Lifecycle.test_close_after_frame` 检查默认抓帧不写检查点、点击后退后台保存 B 页、重启后无需再次点击即可恢复同一画面。

目前没有 RunningBoard 提供后台执行时长，因此应用对象对后台任务接口的能力查询返回否，直接申请也会得到 UIKit 的 `UIBackgroundTaskInvalid`。可用 `Firmware.test_desktop_foreground` 验证此行为。

构建后运行以下命令可独立检查窗口行为。脚本在不可见的独立 Win32 桌面上运行 [ioswine 的 SceneLifecycleProbe](third_party/ioswine/SceneLifecycleProbe/README.md)，验证启动中取消、短按、最小化保存 B、恢复后按住再松开改为 C、直接关窗保存 C、重新启动读回 C 和从最小化状态退出。只检查应用主动写入的文件，未验证系统归档的 `NSUserActivity` 恢复。脚本还会在 [EditProbe](third_party/ioswine/EditProbe/README.md) 中用 Windows 字符消息输入 Mango 和一个表情，然后退格，通过 UIKit 编辑回调确认表情被完整删除。

```powershell
.venv/Scripts/python.exe -B tests/lifecycle.py .cache/sysroot -v
```

测试还会通过 `PrintWindow` 读取独立桌面上的测试窗口。它把 TapLamp 客户区调宽，验证点击两侧黑边不会触发按钮，再检查[弹窗和模态转场](#弹窗和模态转场)。

在 Windows 10 x64 上已用 [ioswine 的 TapLamp](third_party/ioswine/TapLamp/README.md) 验证。运行原始应用入口、场景委托与按钮回调。打开蓝底白字的 OFF 画面后，点击窗口中央，按钮切换到黄底黑字的 ON 状态，再次点击恢复。

需要 PowerShell 7、Git、uv 和下文的本地 iOS 系统目录，包括 SFUI 字体和 CoreUI 颜色资源。先构建一次，安装后只需重复运行最后一行。

```powershell
./build.ps1 -Test -Sysroot .cache/sysroot
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps install build/TapLamp.ipa
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps run --uikit --window --sysroot .cache/sysroot --display 360x540 org.ioswine.fixture.taplamp
```

安装后也可以生成快捷方式。

```powershell
./tools/desktop-shortcut.ps1 -UIKit -Identifier org.ioswine.fixture.taplamp -Library .cache/desktop-apps -Sysroot .cache/sysroot -Display 360x540 -Output build/TapLamp.lnk
```

同一次构建还会生成 [ioswine 的 ControlProbe](third_party/ioswine/ControlProbe/README.md)。点击蓝色按钮，标题变为 **Button tapped**。打开开关，背景由白色变为绿色，再次点击恢复。点击下方的 **Right**，选中标记移到右侧。控件通过 UIKit 自身的命中测试和事件回调工作。

```powershell
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps install build/ControlProbe.ipa
./tools/desktop-shortcut.ps1 -UIKit -Identifier org.ioswine.fixture.controlprobe -Library .cache/desktop-apps -Sysroot .cache/sysroot -Display 360x480 -Output build/ControlProbe.lnk
Start-Process ./build/ControlProbe.lnk
```

[ioswine 的 EditProbe](third_party/ioswine/EditProbe/README.md) 用于验证文本编辑。打开后点击 **Destination**，用 Windows 键盘输入文字、按退格，观察下方选区起点随光标移动。首次聚焦会加载额外的系统框架，在 x64 翻译模式下可能需要数十秒。

```powershell
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps install build/EditProbe.ipa
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps run --uikit --window --sysroot .cache/sysroot --display 360x780 org.ioswine.fixture.editprobe
```

键盘事件与点击按顺序送到 UIKit 主线程，当前取得焦点的控件处理文字、退格、回车和 Esc。Windows 输入法负责选词，提交后才把文字送入应用。收到输入法开始组合消息后，窗口会把方向键、Home、End 和 Delete 留给输入法，直到组合结束。暂不支持在 UIKit 控件内预览输入法组合文本。

| Windows 快捷键 | UIKit 文本控件中的行为 |
| --- | --- |
| ← / → | 在 UIKit 文本框中移动光标，有选区时收起选区。 |
| Home / End | 移至整段文本开头或末尾，多行文本也按整个文档处理。Ctrl+Home 和 Ctrl+End 同样有效。 |
| Shift + 方向键（左、右）、Home 或 End | 从原来的光标位置扩展或缩小选区。 |
| Delete | 删除选中的文字或光标后的一个组合字符。只读控件不执行删除。 |
| Ctrl+A | 全选当前控件的文字。可选择的只读文本框也支持单击后全选。 |
| Ctrl+C | 把当前选区复制为 Windows 纯文本。 |
| Ctrl+X | Windows 接受选区内容后，才在可编辑控件中删除该选区。 |
| Ctrl+V | 把 Windows 纯文本作为一次编辑插入光标位置或替换选区。 |
| Ctrl+Shift+C | 选择「应用内」或「独立进程」后，把应用通用剪贴板的文字复制到 Windows，替换 Windows 剪贴板的内容。 |
| Ctrl+Shift+V | 选择「应用内」或「独立进程」后，把 Windows 剪贴板的文字复制到应用内通用剪贴板，不在当前控件中插入文字。 |

复制和剪切遵循控件的操作权限，密码框禁止导出。每次快捷键只允许一次对应的传输，窗口失焦、剪贴板被其他应用更新或占用时将取消操作。单次最多传输 16,384 个 UTF-16 代码单元。宿主转换 Windows 与 UIKit 的换行格式。应用通过 `UIPasteboard` 自行读写的内容可使用下方的[应用内剪贴板](#应用内剪贴板)。

若输入后光标移动但文字缺失，请确认已按下文清单提取同版苹方和 Apple Color Emoji 字体。可单独验证 UIKit 能否把“中”和“文”绘制成不同的字形，以及在剪切和粘贴后能否显示彩色表情。

```powershell
.venv/Scripts/python.exe tests/firmware.py .cache/sysroot Firmware.test_system_font_fallback Firmware.test_mixed_text
```

`--uikit` 适用于可信、未加密的 UIKit 开发应用。启动器将独立签名的 ARM64 动态库放入本次进程的只读 `/Runtime`，由客体 dyld 加载。使用默认主应用类时，启动器为缺少 `NSPrincipalClass` 的程序生成临时 Info.plist 视图，选择本地绘制。IPA、安装目录和系统框架保持原样。应用自定义主类与显式传给 `UIApplicationMain` 的类仍优先，依赖远程合成器的程序可能无法启动。

运行库在应用激活后，从主线程收集可见窗口，借助 UIKit 和 QuartzCore 呈现内容，投递单指输入。目前采用 CPU 绘制，空闲时降低刷新频率。尚未支持通用的远程 Core Animation 合成或多点触摸。需要跟踪加载与触摸时，可附加 `--trace`。

如需无窗口测试，用 `--frame` 保存首帧。加上 `--tap` 后，运行库在抬起事件后的下一轮主循环提交画面，让 UIKit 先处理延迟回调。`--tap`、`--swipe`、`--wait-frames`、`--type-text` 和 `--key` 可重复使用，按命令行顺序执行。可以先点击输入框、输入服务器地址，再点击确认并等候下一帧。`--key` 支持 `select-all`、`copy`、`cut`、`paste`、`backspace`、`delete`、`enter` 和 `escape`。移动光标可用 `left`、`right`、`home` 和 `end`，加上 `shift-` 前缀可调整选区，例如 `--key shift-left`。无窗口模式的剪贴板仅在本次进程内有效，初始内容为空。命令行参数可见，请勿输入隐私内容。

```powershell
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps run --uikit --sysroot .cache/sysroot --display 360x780 --frame build/edit.bmp --tap 0.2,0.4 --type-text Mango --key select-all --key cut --key paste --instruction-limit 2200000000 org.ioswine.fixture.editprobe
```

默认总限时 180 秒和 6 亿条指令，EditProbe 测试将指令上限单独提高到 22 亿。下面的命令验证三款应用的画面、控件回调和 TapLamp 安装文件的一致性。

```powershell
.venv/Scripts/python.exe tests/firmware.py .cache/sysroot Firmware.test_unmodified_taplamp Firmware.test_scene_delegate_window Firmware.test_text_field Firmware.test_secure_field_shortcuts Firmware.test_readonly_field_shortcuts
```

### 弹窗和模态转场

在 Windows x64 和 iOS 27.3 用户态上，已用 ioswine 的两个原版应用检查可见画面与 UIKit 回调。构建后可单独运行。

```powershell
.venv/Scripts/python.exe -B tests/lifecycle.py .cache/sysroot -v Lifecycle.test_dialog_actions Lifecycle.test_modal_motion
```

- [DialogProbe](third_party/ioswine/DialogProbe/README.md) 分别打开居中提醒和底部操作菜单，检查标题、按钮和选择结果，截图保存在 `build/DialogProbe-{alert,sheet}.png`。CPU 绘制无法还原背景模糊。运行库在系统弹窗已有的圆角区域内临时填充纯色，绘制后恢复原值。文字、按钮和回调仍由 UIKit 提供。
- [ModalProbe](third_party/ioswine/ModalProbe/README.md) 展示并关闭橙色面板和紫色全屏页。四次操作各自要求至少一个中间帧位于总行程的 10% 至 90% 之间，并核对完成回调。截图保存在 `build/ModalProbe-{sheet,full}-{present,dismiss}.png`。

桌面窗口只在输入后的短时间内采样 QuartzCore 的 `presentationLayer`。图层有自定义复制初始化方法或层级过深时，保留原有的静态绘制路径。大面积动画期间，宽高均为偶数且不小于 320 像素时，临时按一半宽高绘制，停稳后恢复原分辨率。帧率取决于宿主负载。

### 从 Windows 选择文档

使用 [ioswine 的 DocumentPickerProbe](third_party/ioswine/DocumentPickerProbe/README.md) 验证 `UIDocumentPickerViewController` 的复制导入。运行 `./build.ps1 -Test` 生成样例后，首次安装并启动。

```powershell
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps install build/DocumentPickerProbe.ipa
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps run --uikit --window --sysroot .cache/sysroot --display 360x780 org.ioswine.fixture.documentpickerprobe
```

点击上方 **Files**，Windows 会根据应用请求的类型显示文件筛选器。第一次请选择一个本地 `.txt` 文件，或点击「取消」。选取后，UIKit 将应用专属目录 `/Data/tmp/Inbox/<请求目录>/<原文件名>` 下的只读副本作为文件 URL 交给委托。点击中间的 **Presenter taps** 可以确认主界面恢复响应。第二次请求原地打开多个文件，宿主返回取消。第三次应用没有设置委托。

应用以复制模式打开文档并启用 `allowsMultipleSelection` 时，可在 Windows 对话框中按住 Ctrl 或 Shift 选择多个文件。每次最多 16 个普通文件，总计不超过 1 GiB，每个文件名编码后最多 255 个 UTF-8 字节。UIKit 按 Windows 返回的顺序一次交付整组 URL。每个只读副本单独存放，同名文件互不覆盖。应用没有启用多选时只能选一个文件。

文件类型使用系统提供的首选扩展名，没有首选扩展名时允许所有文件。复制前会检查整组的文件类型、大小和访问权限。任何一项失败或复制时关窗，宿主都会取消整组并清理尚未交付的副本。成功导入的副本保留在应用数据目录中。暂不支持网络共享、重解析点、文件夹、导出和原地修改。

无窗口测试可在 `--frame` 模式下指定 `--pick-file <本地文件>` 或 `--cancel-picker`，等选择器关闭后再完成截图。重复参数如 `--pick-file Z/笔记.txt --pick-file A/笔记.txt` 表示按参数顺序同时选择两个文件，仅用于首次选择请求。如果应用只允许单选、请求原地打开或选择照片，这组文件按取消处理。应用没有发起选择请求时会等到运行限时。截图输出不能与任一输入文件相同，指向同一文件的硬链接也会被拒绝。

测试脚本用 `--guest-env NAME=VALUE` 显式传入应用自己的校验开关，宿主不会自动转发 Windows 环境变量。命令行和诊断跟踪可能包含文件名，请使用测试数据。

定位窗口响应延迟时，可在宿主的应用路径前加 `--guest-env IUWP_FRAME_TIMING=1`，使用新构建的 UIKit 桥。无需开启全量 `--trace`。标准错误中的 `iUWPFrame` 行以桥加载为零点，时间单位为微秒。相邻标记可区分以下阶段。

- `input` 记录主循环取出事件的时刻，`released` 记录交互窗口处理完抬手的时刻。二者均晚于 Windows 收到鼠标消息。
- `compose` 到 `layout` 包括窗口收集，`layout` 到 `sample` 包括事务刷新与布局。每对 `paint` 和 `painted` 对应一个可见窗口。
- `submit` 到 `submitted` 包含显示请求、释放缓冲区和退出合成函数。宿主异步绘制，提交完成时间不能当成屏幕显示时间。`deferred` 表示本轮没有成功提交，包含等待动画和绘制失败。

```powershell
.venv/Scripts/python.exe -B tests/firmware.py .cache/sysroot -k document_picker -v
.venv/Scripts/python.exe -B tests/window_picker.py .cache/sysroot WindowPicker.test_shell -v
```

第一条命令运行原版样例和从它派生的多选样例，检查同名中文文件的内容、顺序、只读属性，以及拒绝多选或原地打开后是否留下副本。第二条在独立桌面上操作真实 Windows 文件对话框，检查单选、多选、超限和取消。

### 从 Windows 拖入文件

从文件资源管理器拖放普通文件到已打开的 UIKit 应用窗口。窗口标题会短暂显示复制结果。成功时，文件保存在目标应用的 `/Data/Documents/Inbox/`，应用可以按自己的文档功能读取或修改副本。在 iNT Manager 中也可以打开该应用的数据目录，再进入 `Documents\Inbox` 查找文件。

每次可拖入最多 16 个本地普通文件，合计不超过 1 GiB。宿主在复制完成后确认拖放结果。夹带目录、网络路径或重解析点时会拒绝整组。每个文件保留原名并放在独立子目录中。应用间拖出和 UIKit 放置回调仍待实现。

### 从 Windows 选择照片

在桌面应用库中启动使用 UIKit 桥的应用。让窗口保持在前台，点击应用中的选图按钮，在 Windows 打开文件对话框里选择一张 PNG 或 JPEG。宿主在应用的 `/Data/tmp/Inbox/` 中保存一份只读副本，应用不会收到 Windows 源文件的路径。取消或窗口不在前台时，应用收到空结果或取消回调。选图不授予访问整个图库的权限。

可以用 [ioswine 的原版 PhotoPickerProbe](third_party/ioswine/PhotoPickerProbe/README.md) 试用。运行 `./build.ps1 -Test` 后执行以下命令。

```powershell
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps install build/PhotoPickerProbe.ipa
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps run --auto-uikit --window --sysroot .cache/sysroot --display 360x780 org.ioswine.fixture.photopickerprobe
```

- 蓝色上半区打开 `PHPickerViewController`。系统返回一个 `PHPickerResult`，应用可在关闭选择器后通过 `NSItemProvider` 读取原图数据。样例固定请求 PNG。用其他图片测试时，它的字节比对只会对内置的 1×1 PNG 报告完全一致。
- 黑色下半区打开 `UIImagePickerController`。应用收到媒体类型、`UIImage` 和只读副本的文件 URL。回调结束后可以再次点击两个区域。

目前每次最多一张，文件大小上限为 64 MiB，扩展名为 `.png`、`.jpg`、`.jpeg`。宿主复制前检查文件头，客体再用 UIKit 读取图片。支持普通图片筛选或无筛选。预选项目、要求至少两张、仅视频、编辑及特殊照片筛选按取消处理。尚未接入相机、照片写入或 PhotoKit 图库服务。桥使用的框架私有接口已在 iOS 27.3 验证，其他版本需要复测。

无窗口运行时，`--pick-file` 只供首次选择使用，后续请求按取消处理。`--cancel-picker` 取消全部请求。可在 `--tap` 之后加入 `--wait-picker` 等待对应的回复，再点击下一个按钮。第 N 个等待对应第 N 次回复，应用未提出相应请求时会等待到运行超时。文件和照片选择器共用这一规则。

```powershell
.venv/Scripts/python.exe -B tests/firmware.py .cache/sysroot -v Firmware.test_photos_provider Firmware.test_photos_legacy Firmware.test_photos_cancel Firmware.test_photos_reject_invalid_file
.venv/Scripts/python.exe -B tests/window_picker.py .cache/sysroot -v
```

第一组用原版 IPA 检查图片字节、回调对象、连续打开、取消、拒绝错误文件和原文件不变。第二组使用不可见的 Win32 桌面，独立测试程序调用宿主共用的文件对话框和复制逻辑，正式宿主则验证后台请求会被拒绝。前台应用与对话框的完整联动仍需在可见桌面复测。

## 运行内置显示接口的桌面样例

在 Windows 10 x64 上使用 PowerShell 7、Git 和 uv。无需注册应用包、开启开发者模式或为每个应用复制系统目录。仅运行可信的未加密开发应用，桌面宿主没有提供系统级安全隔离。

先按下文准备一次 iOS 系统目录，再执行以下命令。没有系统目录时，可先试用下文的命令行示例和计数器 IPA。

```powershell
./build.ps1 -Test -Arm64 -Sysroot .cache/sysroot
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps install build/uikit.ipa
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps run --window --sysroot .cache/sysroot --display 520x340 org.iuwp.uikit
```

鼠标左键点击柱条可切换橙色选中状态。拖动时预览落点，松开时保存。关闭后再次运行最后一条命令，应用会从自己的 `/Data/bars` 恢复选择。桌面应用库和旧版 UWP 的 LocalState 分开保存。启动器按 Windows 原生架构选择宿主，也可给 `run` 指定 `--host <exe>`。

客体调用 iOS 27.3 的 `UIApplicationMain`，通过 FrontBoard 建立前台场景，创建 `UIWindow` 和根控制器。激活后由 QuartzCore 和 CoreGraphics 绘制，Win32 窗口优先使用 Direct2D 硬件绘制，失败时回退到 CPU 合成和 GDI。调整窗口大小会等比缩放画面。应用在主线程轮询输入，通过 IOKit 构建手指事件，再由 UIKit 命中测试和 `UIApplication sendEvent:` 投递。本示例已链接显示和输入代码，启动时直接运行，不加 `--uikit`。

多窗口时沿用 ioswine 的窗口收集和从后到前的绘制顺序。每个可见 UIWindow 由来宾 QuartzCore 绘制成一张屏幕大小的预乘 BGRA8 纹理。宿主使用本地 Mach 显示消息一次接收整组像素，上限 64 层、合计 64 MiB。超过字节预算时来宾仍可合为一张位图。单窗口继续只提交一张图。当前没有拆分窗口内部的 CALayer，也没有实现通用 IWM2 命令流。

加上 `--window --trace` 可在标准错误查看 `desktop paint`、图层数及实际后端 `d2d` 或 `cpu`。Direct2D 在同一窗口内按层保留位图，比较相邻帧的实际像素，每层沿高度最多分成 8 个区段，只上传各段内包围变化像素的矩形。合并相邻更新额外传输不超过 4 KiB 时共用一次上传。缩放重绘可复用原纹理。列表滚动后，若上一帧已上传、底层更新估计至少 64 KiB，宿主会按列表偏移比较平移后的像素。预计上传量至少减半时，Direct2D 使用一张额外的同尺寸位图复制原纹理中的行，再上传变化区域。偏移不准时仍按新帧修正，复制失败则沿用原上传路径。用 `Lifecycle.test_list_texture_scroll` 检查双向滚动和错误偏移。尺寸改变或渲染目标失效时重建。`upload` 是本次传给 Direct2D 的像素字节数，不包含来宾绘制、Mach 传送或驱动内部操作。无窗口 `--frame` 使用 CPU 合成。可用 `tests/lifecycle.py .cache/sysroot Lifecycle.test_layer_stack` 检查真实窗口，用 `tests/firmware.py .cache/sysroot Firmware.test_window_layers` 检查相同的三层像素和非法请求。

### 创建本地快捷方式

安装后可生成一个指向当前应用库的快捷方式。以下命令把文件放在构建目录中。双击即可启动窗口，更新同一应用后仍会读取最新的安装记录。脚本拒绝覆盖已有文件，移动项目目录后需要重新创建。

```powershell
./tools/desktop-shortcut.ps1 -Identifier org.iuwp.uikit -Library .cache/desktop-apps -Sysroot .cache/sysroot -Display 520x340 -Output build/UIKit.lnk
```

## 静态画面和无窗口测试

```powershell
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps install build/views.ipa
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps run --window --sysroot .cache/sysroot org.iuwp.views
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps run --sysroot .cache/sysroot --display 360x540@1.25 --frame build/preview.bmp --timeout-ms 120000 org.iuwp.views
```

`views.ipa` 绘制七个圆角子视图后退出，窗口保留最后一帧。无窗口模式下，`--frame` 配合 `--display` 将最新一帧保存为 BMP。加上 `--tap 0.25,0.75` 可以在首帧后模拟一次点击，坐标从图像左上角起算，范围是 `[0, 1)`。重复传入 `--tap` 时，宿主在应用消费完上一次点击并提交新画面后才发送下一次。客体提交的每帧上限为 64 MiB，每边上限为 16384 像素。

无窗口测试可用 `--swipe X1,Y1,X2,Y2` 模拟 350 毫秒的单指直线滑动。起点和终点需不同，坐标范围与点击相同。例如 `--swipe 0.17,0.52,0.86,0.52` 从画面中部偏左向右拖动。与窗口鼠标拖动共用移动队列，保留开始和结束各两个采样位置，供 UIKit 识别拖动并计算释放速度。

本地 UIKit 桥会在拖动跟踪时继续接收抬手事件。参考 [ioswine](third_party/ioswine/README.md) 的软件显示链接实现，桥接层在原运行循环模式中为主线程的 `UIScrollView` 提供计时。每次更新最多推进两个刷新周期，避免一次耗时的截图跳过翻页完成回调。UIKit 自己决定滚动位置和停止时机。定时器目标为 60 Hz，实际画面采集速度取决于宿主负载。此路径依赖 iOS 27.3 的私有滚动方法，尚未覆盖通用显示同步和其他动画。

用下面的固件测试检查滚动偏移、连续两次翻页的起止回调和最终页的横向整行像素。

```powershell
.venv/Scripts/python.exe -B tests/firmware.py .cache/sysroot -v Firmware.test_scroll_paging Firmware.test_page_controller_paging
```

应用异步加载图片或切换页面时，可以在操作前、两次操作之间或最后加 `--wait-frames N`，等待客体再提交 N 帧，期间不发送输入。例如 `--tap 0.3,0.9 --wait-frames 2 --tap 0.5,0.2 --wait-frames 1` 会在第一次点击的响应画面之后多等两帧，第二次点击的响应画面之后再多等一帧。N 必须为正整数。应用提前退出会报告未到达指定帧。文字和编辑按键在所有点击、滑动与等待之后发送。以上操作需要 `--frame`，不能和 `--window` 同用。

## 运行开发原型

已在 Windows x64 通过 Unicorn 执行自编译的 ARM64 iOS Mach-O。构建需要 PowerShell 7、Git 和 uv。首次构建自动在项目虚拟环境中安装 Zig，从 [Unicorn 2.1.4 固定提交](https://github.com/unicorn-engine/unicorn/tree/8028ec436f2d9376525352dd38ed9ed6b9f6be10) 提取头文件和许可证，只编译 ARM64 客体所需的代码。x64 和 ARM64 桌面宿主均静态链接该引擎，无需安装 Python 的 Unicorn 包或复制 DLL。后续构建按架构、工具版本、脚本和产物哈希复用缓存。

测试优先使用 PATH 中的 ld64.lld。找不到时从 Rust 1.87.0 官方 Windows x64 归档获取 LLVM 链接器，验证 SHA-256 后仅提取 rust-lld.exe 到 .cache。

```powershell
./build.ps1 -Test
./build/iuwp.exe ./build/hello iUWP
$LASTEXITCODE
```

预期依次显示 `Hello from ARM64 iOS!`、`iUWP` 和退出码 `42`。测试会交叉编译客体，运行 iDroid 的命令表测试，再验证客体的输出、错误返回、内存权限和无效文件处理。

默认直接调用 `LC_MAIN`，只适用于可信、无动态绑定依赖的 ARM64 测试程序。支持参数、标准输出和错误输出、退出、进程 ID，以及 16 KiB 匿名私有内存的映射、保护与释放。无窗口模式下，翻译后端默认每次进入客体最多执行 1,000 万条指令，所有初始化器和主程序合计最多运行 5 秒。通过 dyld 和共享缓存启动时，整个进程按基本块预扣最多 1 亿条指令，限时 15 秒。宿主错误返回 125。Windows ARM64 真机仍待验证。

在 x64 上可执行 `./build/iuwp.exe --dyld ./build/linker-probe ./build/hello iUWP` 测试动态加载器入口。`--dyld` 显式指定 ARM64 MH_DYLINKER 文件，宿主映射到主程序上方，按 LC_UNIXTHREAD 设置 PC 并在栈上提供 KernelArgs。随测试构建的探针只检查启动约定并转交主程序，不做符号绑定。

动态加载器的 Apple 参数包括启动路径、栈范围、主程序与加载器的文件标识、主线程端口和随机种子。Windows 系统随机数生成器同时为客体 getentropy 和 ARM64e 模拟密钥提供随机数据。当前任务、宿主和主线程端口支持查询发送权及释放引用。

x64 命令行可加 `--cache <主缓存路径>`，子缓存按主文件声明的后缀从同一目录读取。客体可用 shared_region_check_np 查询起始地址，按需访问 16 KiB 页。已用合成的 ARM64 dyld_v1 双文件样本验证映射、slide v5 普通指针与带认证的代码和数据指针。真实共享缓存的动态配置区使用原文件的标识和客体路径。dyld 修改整个数据段的权限时，宿主先验证完整范围，只为尚未载入的页面记录进程私有权限，首次访问时再读取并重定位页面。

如已有自行解包的系统目录，可运行 `./build/iuwp.exe --sysroot <目录> <Mach-O>` 或 `.venv/Scripts/python tools/ipa.py run --sysroot <目录> <包标识>`。目录应含程序 LC_LOAD_DYLINKER 指向的加载器（通常为 `usr/lib/dyld`），以及原始 dyld 共享缓存和对应子文件。按 iDroid 的目录顺序查找 Cryptex、Preboot 和 System/Library 中的 ARM64e 或 ARM64 缓存，可以用 `--dyld` 和 `--cache` 分别指定文件。这里需要保留重定位数据和原始指令的文件。不要使用已为其他宿主重写过的缓存。

也可从可信的本地 IPSW 或 Apple 恢复镜像 HTTPS 地址按需准备这两项。以下命令适用于系统缓存位于 OS Cryptex 的镜像。先将 `$ipsw` 设为路径或网址，输出放在支持硬链接的 NTFS 目录中。

```powershell
./tools/build-firmware.ps1
$resources = Get-Content ./tools/firmware/uikit.paths
./build/iuwp-firmware.exe -paths -out .cache/sysroot $ipsw @resources
$lib = 'usr/lib/libobjc-trampolines.dylib'
./build/iuwp-firmware.exe -volume 'Cryptex1,SystemOS' -out ".cache/sysroot/$lib" $ipsw $lib
$dir = 'System/Library/Caches/com.apple.dyld'
./build/iuwp-firmware.exe -volume 'Cryptex1,SystemOS' -cache-set -out ".cache/sysroot/System/Cryptexes/OS/$dir" $ipsw $dir
```

#### Experimental iOS userspace boot

Use the same trusted IPSW for the OS files and the Cryptex cache set above. To start the system's own PID 1 without installing an app, run

```powershell
./build/iuwp-firmware.exe -paths -out .cache/sysroot $ipsw sbin/launchd sbin/fsck sbin/mount usr/libexec/cc_fips_test usr/libexec/dirs_cleaner usr/libexec/launchd_cache_loader usr/libexec/xpcproxy private/etc/master.passwd private/etc/passwd private/etc/group System/Library/CoreServices/SpringBoard.app/SpringBoard System/Library/CoreServices/SpringBoard.app/Info.plist System/Library/LaunchDaemons System/Library/Filesystems/apfs.fs/apfs_boot_util usr/lib/dyld System/Library/CoreServices/SystemVersion.plist System/Library/xpc/launchd.plist System/Library/xpc/launchd.plist.sig
./build/iuwp-firmware.exe -static-trust-cache -device d27ap -out .cache/sysroot/StaticTrustCache $ipsw
New-Item -ItemType Directory -Path .cache/boot-var -Force
./build/iuwp.exe --boot --sysroot .cache/sysroot --system-data .cache/boot-var --trace --timeout-ms 30000 --instruction-limit 2000000000
```

The host loads `/sbin/launchd` through the firmware's dyld with guest PID 1, parent PID 0, root credentials and no inherited bootstrap port. The system tree stays read-only. Guest credentials do not change Windows permissions. The usual app launcher keeps its own bootstrap services. This entry point exercises early startup through the mobile user domain and the first service proxy launches.

The x64 Unicorn host creates translated system children with guest PIDs separate from the Windows process IDs. The host reads executables under the configured system directory. Supported spawn attributes include start suspended, process groups, sessions, signal masks and close-on-exec by default. The host accepts the published XNU 248-byte layout and the verified iOS 27.3 256-byte layout. A caller with a verified signed entitlement can request that a child’s normal nonzero exit stop the guest boot and clean up its children. Launch constraints, special process types, other crash policies, task security options and unsupported fields are checked before creating the Windows process. File actions can open synthetic console and null descriptors and close, duplicate or retain existing synthetic descriptors. A parent can resume a stopped child with SIGCONT and collect the exit via `wait4`. An EVFILT_PROC exit note retains the wait status even if disabled until after reaping. Run `tests/cache.py SystemRoot` to check these flows with a controlled ARM64 child. With the matching x64 WSM bridge, a parent can delegate the send right held by its task bootstrap slot to the Windows child through dedicated inherited pipes. The child retrieves the right through the standard Mach interface. The SystemRoot test verifies two child processes and two Mach request and reply rounds. Boot tasks still need the translation from WSM sender identity to Darwin audit credentials and real firmware service validation. Opening arbitrary files through spawn actions and inheriting real handles remain unsupported.

Use the device class from your IPSW in place of `d27ap` for other hardware. The tool checks the static trust cache against the BuildManifest digest. The runtime verifies executable pages and checks their CodeDirectory hashes against the supplied cache. Use a trusted local sysroot. This does not authenticate the firmware signing chain.

On Windows x64, build the matching WSM IPC bridge with `./tools/wsm/phase3/build.ps1 -RuntimeOnly -OutputDirectory ./build`. Run `./test.ps1 -Suite SystemBoot -BootSysroot $bootRoot` with the complete firmware directory. The original-boot case uses an isolated guest data volume and records the early checkpoint and runtime exit separately. With iOS 27.3 (24C69), launchd creates its system domain and runs `/sbin/fsck`, which skips the OS container check. The first mount task exits successfully. The second executes apfs_boot_util in the same worker. With one target-specific Jetsam profile under LaunchDaemons, launchd reads that profile and the original cc_fips_test completes its self-tests. The directory cleaner exits zero. PID 1 then creates a shared Mach memory entry for its configuration and requests launchd_cache_loader. The worker inherits a live Windows section in its first Mach registered port slot and reads the detached configuration signature. The runtime checks the requested CodeDirectory hash against the mounted trust cache and verifies the signed pages. On 24C69 the loader exits zero, launchd completes early boot and creates the mobile user domain. An original xpcproxy worker exchanges Mach messages with launchd through its inherited registered right. The private broker includes the host-assigned Darwin PID and guest UID/GID in the audit trailer. The direct SpringBoard request passes the credential and foreground-role checks and stops at additional resource and conclave attributes.

Pass `--system-data` with a separate empty directory dedicated to the guest. The host mounts it at `/private/var` and `/var`. The translated host supports up to eight live descendants across the boot session. Workers share a PID allocator and inherit Job membership. Each parent waits on its own children. Orphan adoption, general descriptor inheritance and shared bootstrap services remain incomplete.

#### 系统信任根

系统模式需要检查原版平台二进制时，可从同一份 IPSW 提取对应设备的原始静态信任缓存。该命令按 BuildManifest 选择设备和组件，校对 SHA-384 后复制 IM4P。本地验证只覆盖组件与所选清单的一致性。文件应保存在本地固件目录之外，供系统模式后续加载或分析。

```powershell
./build/iuwp-firmware.exe -static-trust-cache -device d27ap -out .cache/StaticTrustCache.im4p $ipsw
./build/codesign.exe --static-trust .cache/StaticTrustCache.im4p .cache/sysroot/sbin/launchd
```

系统启动模式从可信系统目录的 `StaticTrustCache` 读取匹配固件的原版 IM4P。宿主使用实际加载的映像检查签名页和缓存条目，报告 CS_OPS_STATUS 与 CS_OPS_IDENTITY。Windows 子进程通过继承的只读句柄读取同一映像和缓存映射。可用 `./build.ps1 -Test` 构建独立诊断工具。宿主拒绝系统可执行文件上的多重硬链接，验证目录请使用普通文件副本。缓存验证没有实现完整启动约束，也不独立验证 Apple 信任链。

若要使用系统信任根，再从同一份 IPSW 加入 [trustd 和证书资源](tools/firmware/trust.paths)。下例使用 iPhone14,7 的 iOS 27.3 24C69。最后一步仅适用于这一构建，校验可执行文件、服务配置和证书包的本地摘要，并交叉核对 152 个系统根的索引。不会修改 Windows 证书库，也不验证整套系统的 Apple 签名。请使用可信系统目录，并将它和可写的应用数据目录分开，两者不能互相包含。

```powershell
$assets = Get-Content ./tools/firmware/trust.paths
./build/iuwp-firmware.exe -device d27ap -paths -out .cache/sysroot $ipsw @assets
.venv/Scripts/python.exe -B tests/trust_assets.py .cache/sysroot
```

工具复用 iDroid 的 fwprep 和 blacktop 的 go-apfs，按 BuildManifest 选择卷。多机型镜像可用 `-device` 指定 DeviceClass。省略 `-out` 和 `-cache-set` 可列出目录。支持 ZIP 内直接存储的可寻址卷。处理 AEA 时会联网访问 Apple 公开恢复服务，包括使用本地 IPSW 时。远程读取检查 HTTP 范围并缓存到 `.cache/ipsw`，不会验证完整 IPSW 或 APFS 系统卷签名。重复提取会逐文件比对 SHA-256，遇到内容不同的文件会报错。不同版本应使用不同输出目录。

实测 iPhone14,7 的 iOS 27.3（24C69）提取 dyld 和 87 个共享缓存文件，共约 6 GiB，网络读取约 2 GiB，另需预留分段缓存空间。这些文件仅供本地测试，仓库不含 Apple 固件。

`-paths` 只打开一次指定的卷，按[资源清单](tools/firmware/uikit.paths)保留每个文件和目录的相对路径。目录与单独使用 `-files` 时相同，仅复制顶层普通文件，跳过子目录和符号链接。清单可随固件版本调整。仅需加载器时可用 `./build/iuwp-firmware.exe -out .cache/sysroot/usr/lib/dyld $ipsw usr/lib/dyld`。

上例同时准备了 CoreEmoji 数据、字体和 CoreUI 颜色表。CoreText 使用 SFUI.ttf 绘制英文按钮。CoreUI 从同一系统版本的 DesignLibrary 读取系统颜色。缺少这些资源时，使用默认标签颜色的文字可能变成全透明，例如 ControlProbe 的两个分段标题。独立的 Objective-C 和 CoreGraphics 测试无需这些界面资源。

文本编辑还需要 ICU、语言识别数据与相应字体。已经按旧清单准备好系统目录时，可从相同版本的恢复镜像补齐以下资源。

```powershell
./build/iuwp-firmware.exe -paths -out .cache/sysroot $ipsw usr/share/icu usr/share/langid/langid.inv System/Library/PrivateFrameworks/FontServices.framework/CorePrivate/PingFangUI.ttc System/Library/Fonts/CoreAddition/AppleColorEmoji-160px.ttc
```

SwiftUI 和 UIKit 的系统图标需要同版 SF Symbols 资源。已准备旧目录时，可按新清单补齐。普通框架目录的提取只复制顶层文件，清单会分别列出图标包及元数据目录。

```powershell
$symbols = Get-Content ./tools/firmware/uikit.paths | Where-Object { $_ -like '*/SFSymbols.framework*' }
./build/iuwp-firmware.exe -paths -out .cache/sysroot $ipsw @symbols
```

系统字体解析会逐层查询路径。宿主为 Darwin 的 `getattrlist` 提供名称、设备号、对象类型和标识，文件身份与 `stat64` 一致。当前只处理这组通用属性，尚未实现卷属性或扩展属性。

`--sysroot` 把所选目录以只读方式提供给客体的绝对路径访问，应用包和数据目录仍单独挂载。路径中的 Windows 重解析点会被拒绝。只应选择可信的系统目录和开发应用。已在 Windows x64 上用 iOS 27.3 的原版 dyld、libSystem 和 libobjc 完成下列测试。

```powershell
./build.ps1 -Test -Arm64 -Sysroot .cache/sysroot
./build/iuwp.exe --sysroot .cache/sysroot ./build/system 你好
./build/iuwp.exe --sysroot .cache/sysroot ./build/foundation 'Straße 你好'
./build/iuwp.exe --sysroot .cache/sysroot ./build/dispatch
./build/iuwp.exe --sysroot .cache/sysroot ./build/after
./build/iuwp.exe --sysroot .cache/sysroot ./build/runloop
```

预期输出 `IUWPProbe 42 - 你好`。程序通过动态绑定调用 Apple 的内存分配、主线程查询、格式化和输出函数。它注册 Objective-C 根类和方法，通过 objc_msgSend 验证回调、类初始化和返回值。测试用的 TBD 只有符号声明。指定 `-Sysroot` 还会安装计数器 IPA 并连续运行两次，验证同一个数据目录中的计数递增。已有构建时可单独运行 `.venv/Scripts/python tests/firmware.py .cache/sysroot`。排查问题时加 `--trace` 可在标准错误流查看 x64 宿主的客体系统调用、寄存器和中止原因，日志可能含应用数据。

第二个程序用 Objective-C 的自动释放池和 Foundation 的 NSString 转换大小写，预期输出 `STRASSE 你好`。翻译后端用 Unicorn 虚拟 TLB 把离散的共享缓存页映射到连续分配的内存，按客体虚拟页检查访问权限。

第三个程序通过 libdispatch 的全局队列提交两次异步回调，用信号量检查结果，并核对工作线程与主线程的身份、端口和线程局部存储。预期输出 `dispatch ok`。翻译后端在同一颗虚拟 CPU 上轮转主线程、最多 32 个工作队列线程和 32 个普通 pthread。已支持工作线程复用、用户事件、部分 Mach 端口与工作循环事件、进程内 ulock 和私有 psynch 互斥锁。跨进程同步和内核级优先级继承仍待实现。

`Firmware.test_pthread_create_join` 使用原版 libpthread 创建两个同时存活的普通线程，等待它们退出，再连续创建和回收 40 次。每次启动都使用 libpthread 提供的栈和线程局部存储，并分配新的 Mach 端口和线程 ID。当前支持正常启动和 join，尚不支持挂起启动或由主线程先退出的程序。

可通过 `.venv/Scripts/python.exe tests/firmware.py .cache/sysroot Firmware.test_firstfit_mutex` 验证真实锁竞争。主线程持锁，把任务提交给 libdispatch 工作线程。工作线程等到主线程解锁后更新共享值，通过 Mach 信号量通知主线程。回归测试还覆盖互斥锁的提前唤醒与公平排队、信号量的超时与销毁，以及工作循环按等待线程端口唤醒。

`Firmware.test_pthread_condition` 使用真实 libpthread 和三个工作线程，验证私有条件变量的单次唤醒、广播、超时及重新加锁。等待中的客体线程会让出虚拟 CPU。暂不支持进程间共享的条件变量。

第四个程序用 `dispatch_after_f` 安排半秒后的回调。主线程通过 ulock 等待，工作线程确认到达截止时间后唤醒主线程，预期输出 `after ok`。工作队列定时器可使用相对间隔、日历时间和 Mach 时钟。当前实现没有模拟设备休眠或节能合并策略。

第五个程序在原版 CoreFoundation 主运行循环中注册 250 毫秒的一次性定时器。测试验证回调在主循环内按期触发一次，调用 `CFRunLoopStop` 后循环返回停止状态，预期输出 `runloop ok`。

如果系统目录含独立的 `usr/lib/libobjc-trampolines.dylib`，固件测试还会运行 `build/trampoline`。程序将带捕获变量的 Block 转为 Objective-C 方法，在原栈帧返回后调用并释放它，预期输出 `trampoline 42`。缺少该库时单独跳过此项。加载时会核对嵌入 CodeDirectory 的 SHA-256 代码页哈希，不验证 CMS 证书链、签名者身份或授权。仍需自备可信文件。

指定 `-Sysroot` 还会运行 `tests/system/graphics.c`，调用原版 CoreGraphics 绘制 128 × 128 的离屏位图。测试读取 BGRA 像素，检查圆内外颜色、边缘混合和面积，并将原始像素加上 BMP 文件头保存到 `build/coregraphics.bmp`。这个程序不创建屏幕窗口。

`tests/system/offscreen.m` 通过原版 UIKit 的 `UIColor`、`UIRectFill` 和 `UIBezierPath` 绘制矩形和圆形。客体抓取 `UIImage` 并调用 `UIImagePNGRepresentation` 编码。固件测试用 Pillow 独立解码并检查颜色、几何和覆盖面积，将客体的 PNG 原样保存到 `build/uikit.png`。这条路径无需启动应用场景。

固件测试 `test_uikit_image` 将同一张 PNG 放到临时数据目录。第二个客体进程分别从文件和 NSData 创建 UIImage，检查两者都能重新编码，再通过 UIImageView 的图层绘制内存中的图像。测试逐一核对 4096 个 RGBA 像素，输出 `build/uikit-image.png`。这样可以捕获 ImageIO 读到宽高却无法解码像素的回归。

Windows 宿主预先分配应用的 HOME，客体以 `/Data` 访问。没有启动 Apple 的 launchd、MobileContainerManager 或其他系统守护进程。已支持部分 Mach 时钟、信号量、voucher、线程注册及内存接口。只读挂载中的文件支持只读 `MAP_SHARED`，包括 CoreEmoji 的位图资源。翻译后端支持[应用数据的共享读写](#应用数据与数据库)。同进程 Mach 消息支持向量、辅助数据、一次性回复权、阻塞接收和内联端口描述符，可传递接收权和普通发送权。已覆盖无发送者、端口销毁、死亡名称、队列恢复可写和未用发送一次权的通知。应用间消息外部缓冲区、跨进程转移和完整 XPC 服务仍待实现。

`--window` 默认提供 390 × 844 逻辑点的屏幕，按系统 DPI 设置像素比例。可用 `--display 390x844@3` 指定宽、高及缩放比例，省略 `@比例` 时为 1，两个参数都未提供时无屏幕。测试程序 `build/display` 通过 iOS 27.3 的 BackBoardServices 客户端发起 XPC 查询。启用屏幕后，QuartzCore 的 CASGetDisplays 和 FrontBoard 场景返回同一主屏标识，供 UIKit 创建显示链接。尚未实现完整合成器或硬件垂直同步。`build/cas` 验证主屏标识、接收缓冲区过小时的重试，以及每份列表独立的内存和释放行为。

同一程序带 `views` 参数时，用 `UIView` 创建父视图和圆角子视图，完成布局后通过 `CALayer renderInContext:` 离屏绘制图层树。测试检查子视图的覆盖范围、圆角和背景，保存为 `build/views.png`。

已安装的 IPA 会从安装记录传入原包的 `CFBundleIdentifier`。有应用标识和屏幕时，宿主提供进程内的 FrontBoard 连接，处理应用初始化、工作区握手和单个前台场景的创建消息。场景使用窗口可绘制区域和实际缩放比例，不预留手机状态栏空间。直接启动 Mach-O 时可用 `--bundle-id` 指定场景标识。`build/frontboard` 通过原版 libSystem 验证两个独立的 XPC 通道、回调端口、场景身份和几何信息。

BackBoard 的 HID 服务使用独立的连接，能接受事件投递管理器和观察器的连接请求，记录延迟投递状态的订阅与取消。测试让两条连接复用相同的逻辑通道编号，验证注销和重连互不影响。这里只处理观察器的握手。

测试构建生成的 `uikit.ipa` 带有 `Info.plist`，Foundation 能从应用包读取标识。应用子类选择本地绘制，在激活回调中枚举场景的可见窗口，通过 QuartzCore 的 `renderInContext:` 绘制。固件测试检查启动回调顺序、画面大小和七个子视图的颜色、位置及高度。可单独运行以下命令。

```powershell
.venv/Scripts/python tools/ipa.py --library .cache/probes install build/uikit.ipa
.venv/Scripts/python tools/ipa.py --library .cache/probes run --sysroot .cache/sysroot --display 320x480@1 --frame build/window.bmp --timeout-ms 180000 --instruction-limit 400000000 org.iuwp.uikit --snapshot
.venv/Scripts/python tools/ipa.py --library .cache/probes run --sysroot .cache/sysroot --display 320x480@1 --frame build/tapped.bmp --tap 0.4,0.5 --timeout-ms 180000 --instruction-limit 400000000 org.iuwp.uikit --until-tap
```

`--snapshot` 在提交第一帧后退出。`--until-tap` 等到视图收到抬起事件并提交变化后的画面再退出。上例会切换第三根柱条。固件测试使用临时应用目录，依次检查初始图、回调顺序、变化区域和重启后的完整位图。两次截图保留在 `build/window.bmp` 和 `build/tapped.bmp`。

翻译后端可通过 `--timeout-ms` 和 `--instruction-limit` 分别指定总时限和指令数。上例给 UIKit 留出 180 秒和 4 亿条指令。桌面窗口默认持续运行到客体退出或用户关闭窗口。显式提供的限制在窗口模式下同样有效，等待输入不会重置限额。

### Windows x64 上的 Dynarmic 实验

[WSM 实验后端](tools/wsm/README.md) 已接入真实 dyld、共享缓存按需加载、UIKit 和 Win32 窗口。Windows 10 x64 上，TapLamp 点击后的 360×780 画面与默认宿主逐像素一致，也能启动原版 Aidoku v0.9-4。Dynarmic 负责主体执行，指针认证和部分浮点、SIMD 指令复用独立的 Unicorn 实例。默认宿主和桌面应用库继续使用 Unicorn。

先执行 `./build.ps1 -Test` 和 `pwsh -NoProfile -File tools/wsm/build.ps1`。之后给 `tools/ipa.py run` 添加 `--host .cache/wsm-probe/probe.exe` 即可单次试用。使用本机系统目录复测时执行 `.venv/Scripts/python.exe -B tools/wsm/compare.py --sysroot .cache/sysroot --uikit`。

### TCP 与连接式 UDP 客户端

翻译宿主、`tools/ipa.py run` 和桌面快捷方式默认关闭来宾网络。启动单个应用时可在程序名或应用标识前加 `--network loopback`，仅允许 IPv4 的 127.0.0.0/8 和 IPv6 的 ::1。快捷方式脚本使用 `-Network loopback`。本机其他服务也可能监听这些地址。对需要普通域名解析或其他目标地址的可信应用可显式选 `--network client`，该选项允许访问局域网和公网，来宾查询的名称可能发送给 Windows 配置的解析服务。桌面应用库的「仅本次启动允许联网」对应 `--network client`。

可用 `dotnet run --file tests/library-network.cs --artifacts-path .cache/library-ui` 离线检查中英文界面、联网及应用内剪贴板两个选项的重置行为和启动参数。测试使用临时目录和本地启动脚本替身。

已接入 Darwin TCP 客户端的连接、地址查询、部分套接字选项、阻塞与非阻塞收发、`poll`、`select`、半关闭和 `dup`。等待数据时会让出虚拟 CPU。Network.framework 可通过 NECP 查询路径，再由工作队列报告连接、可读和可写事件。回环接口为 `lo0`。`client` 模式还可向 Windows 查询指定数字 IP 的路由和 MTU，不向来宾列出宿主网卡。

来宾的只读 `/etc/hosts` 提供 `localhost` 的 IPv4、IPv6 记录。进程内的 `/var/run/mDNSResponder` 还会就地解析以 `.localhost` 结尾的名称。`loopback` 不向 Windows 提交查询。只有 `client` 才会为普通名称异步查询 A 和 AAAA 记录。原版 libSystem 通过经典 `kqueue` 和 `kevent` 等待结果，Network.framework 走工作队列。两条路径都可以逐项取消请求。每个宿主最多同时处理 32 个 Windows 查询，单次查询限时 5 秒。

DNS-SD 浏览可显式接到可信的 IPv4 回环提供器。启动应用前设置宿主环境变量 `INT_DNSSD_LOOPBACK_PORT` 为提供器的 UDP 端口，并用 `--network loopback` 启动。来宾环境变量无法配置这个端口。宿主只向 127.0.0.1 上指定端口发送查询，按权威 PTR 应答报告服务新增和撤回。来宾可查询同一连接已发现服务的 TXT 记录，宿主保留二进制值。取消或关闭描述符时停止查询。运行 `.venv/Scripts/python.exe -B tests/network.py -v Network.test_local_dns_browse_and_cancel` 可复现回环服务的发布、撤回与取消。此路径覆盖 DNS-SD 浏览和 TXT 查询，SRV 解析及局域网 Bonjour 发现仍待接入。

当前接受 ASCII 主机名和已编码的国际化域名，不支持服务发现、组播和任意 DNS 记录类型。Windows 返回的地址没有原始 DNS 生存时间，来宾收到的有效期暂定为 60 秒。针对指定出口或要求避开计费网络的查询不会交给无此保证的 Windows 解析接口。以下测试在回环地址创建临时 HTTP 服务，另用本机计算机名核对解析结果，用文档示例地址查询路由。不会向这两类地址发起 TCP 连接。

```powershell
.venv/Scripts/python.exe tests/network.py
.venv/Scripts/python.exe tests/network.py --sysroot .cache/sysroot
```

第二条命令加载 iOS 27.3 系统库，验证 libSystem 和 libdispatch 的并发收发。[预连接流测试](tests/system/stream.m)把已经连到本机的 TCP 套接字交给 `CFStreamCreatePairWithSocket`。[URLSession 测试](tests/system/urlsession.m)让 Apple 框架自行连接 `127.0.0.1`、`[::1]` 和 `localhost`。服务端检查 HTTP 请求行和 Host 头，分两次写入响应。来宾在完成回调中检查 HTTP 200，再由 NSJSONSerialization 解析和核对 JSON。另有用例检查未监听端口的连接错误。

`Network.test_urlsession_redirect` 检查同一个任务从数字地址收到 HTTP 302 后，能否自行解析 `localhost`、连接第二个端口并读完分块编码的 JSON。`Firmware.test_installed_urlsession` 将测试程序封装成 IPA，验证安装后通过 `localhost` 请求 JSON。`Firmware.test_installed_stream` 验证默认启动时禁用网络，指定 `--network loopback` 的一次启动可以读取 JSON，下次普通启动恢复禁用。

目前已验证本机 HTTP、Aidoku 两种本机书源、通过 Windows 解析计算机名、部分 Network.framework 接口和一次公网 HTTPS 请求。连接式 UDP 客户端沿用相同联网权限。IPv4 与 IPv6 回环已验证空数据报、分散读写、短读截断、非阻塞读取和 MSG_PEEK。暂不支持未连接的逐包寻址、接收端返回来源地址、组播服务和监听服务。实验性原生宿主不能启用网络。

### 公网 HTTPS 与系统信任根

Windows x64 上，未修改的 [ioswine NetProbe](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/NetProbe) 通过 iOS 27.3 的 URLSession 访问 `https://jsonplaceholder.typicode.com/todos/1`，收到 HTTP 200，全部 83 字节符合预期。该次连接由同一个原版 `trustd` 完成三次服务端证书评估。

系统目录含 `usr/libexec/trustd` 时，翻译宿主在应用首次提交受支持的请求时启动该程序。它在独立的 Windows 子进程内运行，拥有自己的来宾内存、端口和认证密钥，只读访问系统目录。启动器不向它传递应用数据目录、网络权限或已有的 WSM 会话。子进程创建时即归入专用 Windows 作业对象，应用退出时回收。每个应用使用自己的服务实例。默认宿主已验证能打开系统锚点清单及固件随附的有效性数据库。没有在线更新和实时吊销查询，尚未验证证书透明度或吊销策略的完整行为。

当前桥接只接受内联的 SSL 服务端评估请求。Windows x64 宿主旁安装了配套的 [WSM IPC 桥](tools/wsm/phase3/README.md) 时，两个进程通过匿名管道建立专用的双任务 WSM 会话。服务桥登记 `com.apple.trustd`，应用桥按名称查询，使用 Mach 一次性回复权传送 XPC 消息体。应用侧保留原始客体端口权并复核回复格式。未安装 DLL 时，独立宿主直接在管道上传送带长度的消息体。已选择 WSM 后遇到组件不匹配、断连或消息错误会拒绝请求。

应用可以同时提交多个请求，`trustd` 按顺序评估。等待回复的线程可以让出 CPU，其他来宾线程继续运行。每个应用最多保留 16 份未取回的请求，每份从提交开始计时，期限为 30 秒。进程本身的执行期限仍然生效。

应用侧保留各自的 Mach 单次发送权。服务结束后，调度器把结果放入对应的回复端口，再交给原有的 Mach 接收和 kqueue 路径。端口已销毁时丢弃该份回复。服务关闭或后续请求超时时，仍按顺序交付此前已按时完成的回复。服务异常、超时或遇到不支持的消息时，对未完成的请求返回错误，不会切换到宿主验证路径。系统目录不含 `trustd` 时可使用下述私有 CA 模式。

先运行 `./build.ps1 -Test`。以下两条 Git 命令用于第一次准备上游源码。测试只读取固定提交，默认离线校验资源、构建 NetProbe 并将 IPA 安装到临时应用库。加上 `--live` 才通过 `tools/ipa.py run` 启动应用并发起公网请求。响应内容由外部服务提供，可能变化。

```powershell
git init .cache/ioswine
git -C .cache/ioswine fetch --depth=1 https://github.com/dipa-studio/ioswine.git 6abc931e37d9c687ef03eb7d73f2ecf081ef236a
.venv/Scripts/python.exe -B tests/public_https.py .cache/sysroot --live -v
```

另可用 Python 3.13 以上版本通过已验证的 HTTPS 连接采集同一站点提供的证书。第一次运行指定 `--fetch`，只保存公开证书链和验证时间，不覆盖已有文件。后续可离线回放。每个用例单独启动应用和服务，关闭来宾网络。正常证书链由系统根验证，错误主机名返回 `-67602`，缺少中间证书返回 `-25318`，过期返回 `-67818`。

第五项检查让应用的主线程和另一个 pthread 分别验证正确、错误的主机名。测试确认应用在首份回复送达前已向同一个 `trustd` 提交两份请求，并核对各自的回复端口和验证结果。Windows 10 x64 上的 Unicorn 宿主在这五项检查中还核对应用和服务 PID，安装 IPC 桥时另检查每条消息的 WSM 发送方、任务和接收端口。独立进程版本尚待用 [WSM 实验宿主](tools/wsm/README.md)复测。

```powershell
.venv/Scripts/python.exe -B tests/public_trust.py .cache/sysroot --fetch --chain .cache/public-chain.plist -v
.venv/Scripts/python.exe -B tests/public_trust.py .cache/sysroot --chain .cache/public-chain.plist -v
# 只检查两个并发请求
.venv/Scripts/python.exe -B tests/public_trust.py .cache/sysroot --chain .cache/public-chain.plist -v PublicTrust.test_parallel
```

### 应用内临时 Keychain

原版 Security.framework 可经 Mach/XPC 查询当前应用进程的临时 Keychain。通用密码以 account 和 service 两项匹配，支持写入、重复检查、读回、更新和删除。密码数据只保存在应用宿主的内存里，退出后清空。服务拒绝显式访问组、硬件密钥和身份导入。应用查询空身份时可收到原版 API 的项目未找到状态。此路径尚未提供跨进程共享、跨启动持久化或 UTM TLS 客户端身份。

使用含 iOS 27.3 系统库的本机系统目录和已准备的 ioswine 源码缓存运行 `.venv/Scripts/python.exe -B tests/secitem.py .cache/sysroot -v`。测试复用 ioswine KeychainProbe，核对二进制密码的增查改删，以及同一数据目录新进程无法读回上一次的记录。

### HTTPS 与应用指定的信任根

准备好本地系统目录和 OpenSSL 3 或更高版本后，可以运行 `.venv/Scripts/python.exe tests/tls.py .cache/sysroot -v`。脚本优先使用 Git for Windows 附带的 OpenSSL，临时签发仅用于本机的测试证书。Windows 端的对照客户端单独加载测试根证书后可取得 HTTP 200，未加载测试根或主机名不匹配时会拒绝连接。脚本不会修改系统信任库。

Windows x64 上，iOS 27.3 的 [URLSession 测试](tests/system/urlsession.m)对 `localhost` 和 `127.0.0.1` 都能完成 TLS 1.3 握手，收到 HTTP 200 并验证 JSON。服务器提供中间证书的三层链也通过了测试。应用仅对当前连接的原始 `serverTrust` 指定临时 CA，验证通过后才返回凭据。使用错误的 CA 会终止连接。

同一份测试 IPA 安装后启动两次。首次显式指定 CA，验证成功。再次启动时，CA 文件仍在应用的 Documents 目录中，使用默认策略的 URLSession 拒绝同一证书并返回 `-1202`。

测试还会创建临时系统目录，先验证私有 CA 能通过宿主检查，再在同一个临时目录加入损坏的 `trustd`。第二次必须拒绝并返回 `-4`。另检查应用数据和系统目录相同或彼此嵌套时拒绝启动。

[SecTrust 测试](tests/system/trust.m)在网络关闭时验证同一张证书。正确的根和名称通过，缺少签发者返回 `-25318`，错误名称返回 `-67602`，验证时间超过有效期返回 `-67818`。另检查同名异钥、仅限客户端用途、缺少 SAN 和自签叶证书。

精简系统目录未提供 `trustd` 时，宿主复用 ioswine 的请求解析和回包格式，通过 Windows 离线验证证书链、服务端用途和名称，并逐张核对证书来源。这条路径仅支持显式指定的独立根、RSA 或 EC 密钥和精确匹配的 DNS 或 IP 备用名称。不会将 Windows 用户根当作 Apple 公共根。

### 应用内剪贴板

应用需要通过 `UIPasteboard.generalPasteboard` 或命名剪贴板读写文本时，在桌面应用库的「剪贴板（仅本次）」勾选「应用内」。这个选项默认关闭。用命令行打开已安装的 EditProbe 时，可以加上 `--local-pasteboard`。

在应用详情点「默认值…」可为当前安装版本保留剪贴板模式，桌面快捷方式同样读取该设置。选择「关闭」可撤销下次启动的默认授权。更新 IPA 会创建新安装版本，其剪贴板默认关闭，应用数据保留。「仅本次」优先于保存的模式。命令行可用 `--no-pasteboard` 仅在本次启动忽略保存的模式。

```powershell
.venv/Scripts/python.exe tools/ipa.py --library .cache/desktop-apps run --uikit --window --local-pasteboard --sysroot .cache/sysroot --display 360x780 org.ioswine.fixture.editprobe
```

Windows x64 上也可以选择「独立进程」，命令行使用 `--isolated-pasteboard`。请先构建配套的 x64 宿主、运行库和应用库，再运行下列命令。应用库启动时检测组件，缺少时隐藏该选项。

```powershell
.venv/Scripts/python.exe -B tests/bridge.py
pwsh -NoProfile -File tools/wsm/phase3/build.ps1 -RuntimeOnly -OutputDirectory build
.venv/Scripts/python.exe -B tests/pasted.py .cache/sysroot --isolated -v
```

此模式为单次启动建立专用 WSM 会话。应用首次使用剪贴板时，守护进程启动独立的 iUWPPasted 客体，使用临时数据目录并关闭联网。应用退出时回收服务。剪贴板不跨应用共享。即使服务重启后沿用原端口，旧实例的传输授权也会失效。此选项不提供不可信代码沙箱。

需要在两款应用间共享纯文本时，在各自的剪贴板「默认值…」中选择「独立进程」，并关闭它们的窗口。从其中一款应用的详情打开「共享剪贴板文字…」，确认另一款应用和两个当前版本，再点击「打开两款应用」。两款应用使用同一个通用文本板，具名剪贴板和应用数据各自独立。运行时可在任一应用的「默认值…」中关闭其剪贴板授权，另一款应用继续运行。更新应用会使旧版本的共享授权失效。

在 Windows x64 上运行 `.venv/Scripts/python.exe -B tests/pasted.py .cache/sysroot --parallel -v` 可验证强退隔离。测试把同一个受控客户端以两个应用标识安装到临时应用库。两个客户端分别在空通用板上完成 192 KiB 往返后，测试核对进程父子关系，强退第一个客户端，等待它的守护进程和服务退出。第二个客户端再核对原文及修改计数，继续测试 256 KiB 和超限后的恢复。测试使用独立数据目录里的空文件放行第二个客户端，文字经 XPC 传输。此测试尚未覆盖两个不同的真实应用，也未验证不可信代码隔离。

每次启动都从空剪贴板开始。进程退出后内容即消失。当前支持一个通用板、最多 16 个命名板和单项纯文本。服务按需读取文本，每份数据最多 256 KiB。超限后修改计数可能增加，但读取时拿不到文本。文件、URL 类型、富文本和图片暂不支持。

在 iOS 27.3 上，`tests/pasted.py --client` 检查中文、换行和表情，连续写入并读回 65,536 个汉字（UTF-8 为 192 KiB）和 256 KiB 的 ASCII 文本。再加一个字节后，测试检查服务是否拒绝返回内容，以及下一次普通写入能否正常读回。大文本通过 Mach 内存快照在应用与服务之间经 XPC 传递。Windows 快捷键仍限 16,384 个 UTF-16 代码单元。

应用内和 Windows 剪贴板不会自动同步。选择「应用内」或「独立进程」并打开应用窗口后，按 **Ctrl+Shift+C** 从应用内通用板导出文字到 Windows，按 **Ctrl+Shift+V** 从 Windows 导入文字到应用内通用板。这两个操作无需选中文本，不改变当前控件或命名板。导入后，应用就可以读取这段文字。导出后的文字会保留在 Windows 剪贴板中。普通 Ctrl+C、Ctrl+X 和 Ctrl+V 仍操作当前控件。每个快捷键只允许一次指定方向的传输，窗口失焦、服务实例更换或其他应用改写 Windows 剪贴板时会取消传输。

`--frame` 脚本可用 `--key export-pasteboard` 和 `--key import-pasteboard` 复测，数据只在来宾通用板与脚本的临时剪贴板间传输。使用默认宿主和选定的系统目录启动已安装的 UIKit 应用时，这两个操作可沿用当前安装版本保存的剪贴板授权。也可为本次脚本显式指定 `--local-pasteboard` 或 `--isolated-pasteboard`。用 `.venv/Scripts/python.exe tests/board.py .cache/sysroot --isolated -v` 可验证独立进程模式。`tests/board.py` 通过真实按钮写入、覆盖并读回文字，逐个核对 UTF-16 码元和修改计数。没有导入操作的对照组应只读到覆盖后的值。[Windows 系统剪贴板验收状态](docs/IMPLEMENTATION_STATUS.md)

两种模式复用 [ioswine 的数据提供程序](third_party/ioswine/pasted/README.md)。在「应用内」模式下，宿主校验并挂载独立的 `iUWPPasteboard.dylib`，来宾的 dyld 加载它。只有启用时才允许在进程内登记 `com.apple.pasteboard.pasted`。原版 Pasteboard.framework 负责调用，服务通过匿名 XPC 连接按需读取文本。

按[下节](#应用内命名-xpc-服务)准备好系统目录和 ioswine 源码后，可以离线验证。第一条使用上游自带的服务，第二条用独立客户端测试 iUWP 的服务，并在同一应用库中启动两次检查通用板隔离。第三条把服务和显示、输入运行库一起加载并检查 UIKit 编辑回调。

```powershell
.venv/Scripts/python.exe -B tests/pasted.py .cache/sysroot -v
.venv/Scripts/python.exe -B tests/pasted.py .cache/sysroot --client -v
.venv/Scripts/python.exe -B tests/firmware.py .cache/sysroot Firmware.test_local_pasteboard_edit Firmware.test_explicit_pasteboard_transfer
.venv/Scripts/python.exe -B tests/board.py .cache/sysroot -v
```

### 应用内命名 XPC 服务

在 Windows 10 x64 上，Unicorn 和 [WSM/Dynarmic](tools/wsm/README.md) 都已通过 ioswine 的 [NamedListenerProbe](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/NamedListenerProbe)。原版 Foundation 通过 `NSXPCListener` 登记服务，`NSXPCConnection` 用名称查找并调用代理。测试核对监听委托、服务端收到的随机数、客户端收到的回复和调用次数。

先运行 `./build.ps1 -Test`，按[公网 HTTPS 与系统信任根](#公网-https-与系统信任根)中的两条 Git 命令准备 ioswine 源码。以下测试只读本地 Git 对象，关闭来宾网络，使用普通系统目录即可。

```powershell
.venv/Scripts/python.exe -B tests/named_listener.py .cache/sysroot -v
```

默认情况下名称仅在当前来宾进程内可见。每个进程可登记 64 个名称，每个最长 127 字节。除显式启用的应用内剪贴板外，`com.apple`、其子域及 `org.iuwp.display` 留给系统和宿主。首次领取接收权后服务才可查找，转交接收权期间可继续排队。服务销毁后可以重新登记，旧连接不会匹配新实例。通用跨进程服务发现和启动仍待实现。

### 两个 Windows 进程之间的 Foundation XPC

Windows x64 的可选会话使用 [WSM 875f781 的 IPC 和会话服务](tools/wsm/phase3/README.md)。在上述本机测试准备完成后，使用 PowerShell 7.3 或更高版本和 Rust 工具链执行以下命令。

```powershell
pwsh -NoProfile -File tools/wsm/phase3/build.ps1 -RuntimeOnly -OutputDirectory build
.venv/Scripts/python.exe -B tests/named_session.py .cache/sysroot --daemon build/phase3-sessiond.exe
.venv/Scripts/python.exe -B tests/named_session.py .cache/sysroot --daemon build/phase3-sessiond.exe --kill-client
.venv/Scripts/python.exe -B tests/named_session.py .cache/sysroot --daemon build/phase3-sessiond.exe --restart-server
.venv/Scripts/python.exe -B tests/named_session.py .cache/sysroot --daemon build/phase3-sessiond.exe --keep-service
.venv/Scripts/python.exe -B tests/named_session.py .cache/sysroot --on-demand
.venv/Scripts/python.exe -B tests/named_session.py .cache/sysroot --kill-daemon
.venv/Scripts/python.exe -B tests/named_session.py .cache/sysroot --private
```

脚本只改写临时目录中的 ioswine NamedListenerProbe。两个宿主各有独立数据目录，分别运行原版 Foundation 监听端和客户端，仅为这对进程启用 `org.ioswine.test.named-listener`。脚本核对 Windows PID、会话任务编号、服务登记和查询、MIG 3240 连接校验、握手与双向消息的编号、长度、发送者、随机数和断连。用 `--logs build/my-xpc-run` 可在新目录保留双方 PID、输出和路由日志。会话编号仅在当前会话内有效。

`--restart-server` 在第一轮回复后强退监听进程，在同一会话中启动新的同名服务。原客户端必须收到一次 Foundation 中断回调，等新服务登记后显式创建新的 NSXPCConnection，完成第二轮独立请求。测试通过客户端私有目录中的空文件同步就绪状态，消息和回复都经过 Mach IPC。

`--on-demand` 由桌面宿主旁的 phase3-sessiond 按需启动监听进程。首次查询只分配服务端口，首条握手消息入队后才运行 iuwp.exe。测试强退第一个监听进程，原代理再次发起请求时，守护进程自动启动第二个监听进程。客户端和监听端分别使用不同的会话入口，客户端不能登记服务。此模式仍需由可信启动器明确配置一个服务，普通桌面应用默认不加入。

`--kill-daemon` 在客户端收到首轮回复后强退守护进程。测试用同一 Windows 进程句柄确认监听端已经退出，再验证客户端收到一次中断、旧代理返回 NSCocoaErrorDomain 4099，且同一客户端仍能创建私有监听端并完成新的 Foundation 请求。守护进程本身退出后，共享会话无法自动恢复。

`--keep-service` 只在会话守护进程指定一个需保留的服务名。服务进程强退后，原 NSXPCConnection 和原代理收到一次中断，libxpc 通过同一服务端口重新握手。测试在确认第二次请求已入队后才启动新监听进程，期间客户端不访问就绪文件。新监听端接管队列并答复。已验证进程退出后的新请求，尚未实现中途丢失请求的重放或应用库自动拉起服务。此模式仅用于同一信任范围内的私有会话。

`--kill-client` 在 Foundation 验证回复后直接结束客户端进程，要求监听端收到无发送者通知及断连回调。`--private` 不开启共享，客户端应报告 NSCocoaErrorDomain 4099。用 `--other-service` 可验证同一会话中只获准使用另一名称的客户端也无法连接此服务。桌面应用库不会自动给所有应用共享服务。现阶段仅可用于可信程序，未验证 Windows ARM64 或不可信包隔离。

### Windows ARM64

在 Windows x64 构建机上执行 `./build.ps1 -Test -Arm64` 可额外交叉编译两个桌面宿主。默认的 `build/iuwp-arm64.exe` 与 x64 共用 Unicorn 翻译后端，支持相同的系统目录和窗口参数。上游在 Windows 上为按需分配翻译缓存生成 x86 异常回调。构建 ARM64 版时，[补丁](tools/unicorn/veh-arm64.patch)改用 [ARM64 指令](tools/unicorn/veh-arm64.S)传递引擎指针，保留上游的内存分配与释放逻辑。离线检查会核对回调指令，完整执行仍需真机验证。

### 双架构离线验证

在完成 `./build.ps1 -Test -Arm64` 的构建机上运行下面的命令，生成 `build/iUWP-desktop-check.zip`。它包含测试宿主、十七个自编译的 ARM64 Mach-O 程序、一个 ARM64e 测试模板及配套动态库、验证脚本和第三方说明。验证无需 IPA 或 Apple 固件。解压后可另行运行 `python tests/network.py` 做 TCP 和 UDP 回环、进程内套接字对、NECP、经典事件队列和 DNS-SD 测试。

```powershell
.venv/Scripts/python.exe tests/arm64.py --pack
```

在目标 Windows 电脑上完整解压后，进入解压目录执行 `python tests/arm64.py`，只需 Python 3 标准库。脚本核对二进制架构，使用与启动器相同的逻辑识别本机架构，然后逐项比较标准输出、错误输出和退出码。

| 电脑 | 实际执行的宿主 | 验证状态 |
| --- | --- | --- |
| Windows x64 | `iuwp.exe` | 已通过参数、内存、匿名共享映射、Mach 虚拟内存、内存快照、端口、端口通知、向量读写、工作间隔、工作队列及经典事件队列文件监听和三种 ARM64e 认证调用测试。 |
| Windows ARM64 | `iuwp-arm64.exe` 与 `iuwp-native-arm64.exe` | 已交叉编译并检查 PE，待真机执行。翻译宿主执行和 x64 相同的用例。实验性原生宿主缺少工作队列调度和 PAC，只运行前八项。 |

认证测试在临时目录中生成 ARM64E、ARM64E_USERLAND 和 ARM64E_USERLAND24 三种链式修复样本。加载器完成指针签名，客体认证调用配套的 `libadd.dylib` 并返回。三次预期退出码均为 56。

可用 `run --host build/iuwp-native-arm64.exe` 选择实验性的同架构执行方式。该后端不支持 dyld、共享缓存或 ARM64e，只能在客体调用系统接口时处理关闭请求。原生后端参考 [Megler 的 ARM64 异常分派](https://github.com/Computershik73/megler-w10m/blob/ad2bdf224ae2675acd364f791052a5f4926804bd/core/src/arm64/mg_patch_arm64.c)，仅用于本项目以 `-mno-red-zone` 构建的可信测试客体，共用宿主地址空间，不具备隔离或指令限额。

加载器和客体 ABI 复用 [iDroid 源码及测试](third_party/idroid/README.md)。两种架构的动态翻译引擎由[同一脚本](tools/build-unicorn.ps1)构建，仓库不提交二进制文件。

`./build/iuwp.exe ./build/environment` 验证两张客体只读通信页、24 MHz Mach 时基、gettimeofday 和主线程本地存储。成功退出码为 0。x64 后端可用 TPIDRRO_EL0 读取当前客体线程指针，原生 Windows ARM64 后端暂未提供这项能力。

`./build/iuwp.exe ./build/sysctl` 验证按名称和编号读取系统参数、长度探测和缓冲区错误。页大小、启动时间、CPU 数量、内存与缓存行大小来自客体通信页。ARM 能力位描述当前启用的基础 SIMD 与指针认证。此接口仅提供已实现的只读项，未指定的设备与固件字段返回 ENOENT。

`./build/iuwp.exe ./build/machvm` 验证 Mach 与 BSD 接口共用页表。支持当前任务的 mach_vm_allocate、匿名 mach_vm_map、mach_vm_protect 和 mach_vm_deallocate，涵盖地址提示、对齐掩码、固定空闲地址、按标签选择分配区、降低最大权限和跨空洞释放。分配限于非可执行内存。

`./build/iuwp.exe ./build/mementry` 验证同一任务内的 `mach_make_memory_entry_64` 快照。使用 `MAP_MEM_VM_COPY` 时只保留请求的可读字节，最后一页的剩余部分清零。发送方可释放源地址，接收方通过 `mach_vm_map(copy=true)` 获取独立副本。测试覆盖复制或移动发送权、丢弃未读回复、只读映射、偏移边界和多次映射的写入隔离。每个进程最多保留 256 个条目，按 16 KiB 页对齐后总计最多 64 MiB。暂不支持跨任务传递、父条目或通过条目建立共享可写映射。

`./build/iuwp.exe ./build/anonshared` 验证 ImageIO 使用的 `MAP_ANON | MAP_SHARED`。按 XNU 的约定，匿名映射的 fd 可传 VM 标签和分配标志，-1 表示无标志。同一任务的线程共享这些页。带 `VM_FLAGS_PURGABLE` 的整段映射共用一份状态，显式置为 EMPTY 时清零。匿名页仍禁止执行。未实现跨进程共享或因系统内存压力自动回收。

`./build/iuwp.exe ./build/ports` 在同一个客体任务内分配端口，通过 `mach_msg` 和 `mach_msg2` 传递内联消息，成功后输出 `ipc ok`。支持单个消息向量和独立接收缓冲区。队列满或空时立即返回超时，已支持部分内核回复中的端口描述符，尚无阻塞调度和跨任务传递。

内核消息支持宿主页大小、基本信息和 TASK_DYLD_INFO。运行 `.venv/Scripts/python tests/runtime.py Runtime.test_task_dyld_info` 会在客体里查询加载器的 __all_image_info 节，按 iDroid 的 ABI 记录核对旧版与新版回复，以及受限任务名称端口的权限。测试依赖 `./build.ps1 -Test` 生成的加载器探针。

## ARM64e 指针认证

两个翻译宿主都在构建时应用 [Unicorn 补丁](tools/unicorn/arm64-hotpaths.patch)。取指先完成原有的地址转换与权限检查，再利用软件 TLB 的 RAM 偏移定位代码。指针认证并行处理同一次变换的 16 个四位单元，保留全部轮次。正向计算的五个修饰值仅在本次运算内保存，供反向轮次按倒序使用。在默认构建目录运行 `.venv/Scripts/python.exe -B tests/unicorn_pauth.py` 可从固定版本源码分别编译原始和修改后的函数，比对 262,144 组单行输入、65,536 组修饰值序列和相应的完整计算。

Unicorn 的 32,768 项跳转缓存按 A64 指令地址折叠索引。一个 16 KiB 页内的 4,096 个指令地址各占不同的槽位。使页失效时清理对应的连续槽位和可能跨页的前一页。用 `Runtime.test_executable_remap` 和 `Cache.test_executable_remap` 可分别检查普通映射与共享缓存模式的跨页代码替换。Windows x64 临时计数版本各运行一次 Aidoku，前 134,217,728 次间接跳转查找的一级缓存未命中率由 8.50% 降至 4.55%。未命中时仍会查询翻译块哈希表。

生成翻译块时，按代码覆盖的虚拟页定位软件 TLB 主表项并更新写保护标记。被替换的表项可能在关联缓存中，仍逐项检查。A64 块入口直接累计指令和块数，触及进程预算、轮转或时钟检查边界时调用宿主。每个块仍检查 Unicorn 的退出标志，收到退出请求时走原有退出及程序计数器恢复逻辑。启用 iUWP 预算后，无延迟槽的访存退出检查使用独立的 TCG 操作。它同步客体状态，保留正常路径上的临时寄存器，只在实际退出时准备宿主调用参数。

`Runtime.test_execution_limits` 使用 `blockbudget` 检查指令预算。程序执行 260 轮循环，跨过 32767 条指令和 256 个块，再通过 Darwin 的 `getpid` 返回应用。预算为 33805 条指令时应返回 42，少一条时应报告超限。

翻译后端在启用缓存或加载 ARM64e 程序时使用 Unicorn 的 ARM64 MAX CPU 和每次启动生成的密钥。加载器与客体各有独立 CPU 实例，共用密钥和 47 位虚拟地址配置，数据指针保留高字节标记。通过 dyld 启动时，按照主程序的 ARM64 或 ARM64e 子类型选择 A 密钥策略，系统库的 B 密钥保持启用。支持 ARM64E、ARM64E_USERLAND 和 ARM64E_USERLAND24 链式修复。测试使用 Clang 编译的认证调用与返回指令，链表由测试脚本从 LLD 输出的 PTR_64 样本转换。此验证仅覆盖这些 ABI 样本。Windows ARM64 的直接执行后端尚未支持 PAC。

## 导入测试 IPA

`-Test` 生成一个无需系统框架的 ARM64 计数器。下列命令用项目内的临时应用库安装并启动它。第二次启动时计数应加一。

```powershell
./.venv/Scripts/python.exe tools/ipa.py --library build/apps install build/counter.ipa
./.venv/Scripts/python.exe tools/ipa.py --library build/apps run org.iuwp.counter
```

省略 `--library` 时，安装位置为 `%LOCALAPPDATA%\iUWP\Apps`。导入工具复用 iDroid 的 IPA 预检，解析 XML 或二进制 Info.plist，选择未加密的 ARM64 切片。更新时先准备完整的新目录，再切换当前版本记录。旧版本目录暂时保留。运行时首次访问只读挂载中的文件后，宿主会保留应用包、系统目录或运行库相应的根目录及上级目录句柄，直到进程退出。此时 Windows 可能拒绝移动或删除这些目录。版本切换仍可写入新目录，应用下次启动使用新版本。导入成功只说明包通过预检，具体应用依赖的框架和系统服务仍需逐项验证。

客体通过 `/App/` 只读访问包内文件，通过 `/Data/` 或相对路径访问按包标识区分的可写目录。支持基本的 open、read、write、lseek、close、pread、stat64、lstat64 和 fstat64。getdirentries64 分批返回 Darwin 格式的目录项，支持 UTF-8 名称、目录定位和结束标志。文件标识、大小和时间取自 Windows，access 和 faccessat 按客体所属用户、挂载方式和文件权限检查访问。当前导入工具直接启动相应架构的桌面宿主，仅用于可信开发包，不提供系统级安全隔离。

客体可用 MAP_PRIVATE 读取按页对齐的文件区间，以 MAP_FIXED 替换自己预留的动态映射。普通文件内容在映射时复制，只有最后一页允许不足一页，写入私有页不改原文件。翻译后端允许从只读应用包和系统目录映射可执行代码。原生后端尚不支持动态加载代码。

同一任务的 `mach_vm_remap` 和 `mach_vm_remap_new` 支持复制可读页面、保留源页权限限制和按字节偏移返回地址。可执行目标只能来自允许执行的源映射。Unicorn 下的普通可写数据页支持 `copy=false` 共享映射，任一地址解除映射后另一方仍有效。原生后端、可执行页、永久页、可清除页和媒体页尚不支持这种共享。

应用模式下可以加载包内的 ARM64 动态库。支持 `@executable_path`、`@loader_path`、主程序及当前库的 `@rpath`，按依赖顺序执行初始化器。支持经典 LC_DYLD_INFO 指针重定位与绑定、普通导出符号、重导出，以及 PTR_64 和 PTR_64_OFFSET 链式修复。暂不支持弱符号合并。切片选择和指针修复逻辑来自 [ioswine](third_party/ioswine/README.md)，命令结构复用 [x86Sim](third_party/x86sim/README.md)。

`tools/ipa.py run --cache <主缓存路径> <包标识>` 启用缓存依赖解析。未指定 `--dyld` 时，内置链接器按绝对安装名和路径别名查找库，读取跨文件的导出表，按库地址去重并执行初始化器。指定 `--dyld` 时由客体加载器处理依赖。可用 `.venv/Scripts/python tests/cache.py` 在测试构建后复测合成缓存。

使用系统 dyld 和共享缓存时，单进程的客体私有映射预算为 1 GiB，已载入的共享缓存页另限 512 MiB。简单直接执行模式的私有映射和可选缓存各限 256 MiB。单个映像与单次 `mmap` 请求仍各限 256 MiB。框架可以为原本可读写的缓存数据申请私有、永久保留的零页，继续受当前最大保护权限约束。已载入缓存页在当前进程结束时回收。

为减少启动时的重复查找，宿主按需固定只读固件的 `/System`、`/System/Library`、其下的 `Frameworks` 和 `PrivateFrameworks`，以及 `/System/Cryptexes` 和其下的 `OS/System/Library` 各级目录。应用运行期间 Windows 可能拒绝移动或删除这些目录，更新固件前请先关闭使用它的应用。单个框架、资源文件及查找失败的结果不会被固定。

只读私有资源可使用 `MAP_RESILIENT_MEDIA`，越过文件末尾的部分和无法读取的介质页按零填充。启用 dyld 共享缓存的翻译后端会在首次读取时按 16 KiB 页加载只读挂载中的这类资源。文件描述符关闭后映射仍然有效。映射总长有独立的 256 MiB 上限，包括尚未读取的页。解除映射时释放对应额度。这类映射不授予写入或执行权限。

## 应用数据与数据库

安装时和旧版本首次启动时，应用库会补齐 Documents、tmp，以及 Library 下的 Application Support、Caches、Preferences 和 SharedResources。两个应用使用各自的数据目录。客体的 `HOME` 与 `CFFIXED_USER_HOME` 为 `/Data`，`TMPDIR` 为 `/Data/tmp/`。这些变量由启动器保留。

Foundation 可在数据目录中递归建目录、写入临时文件、刷盘并原子替换已有文件。目录操作按 Windows 句柄逐级定位，拒绝重解析点和多重硬链接文件。客体的 `statfs64` 使用所在卷的真实容量和可用空间，仅返回客体挂载名。

Unicorn 后端直接映射 Windows 文件视图，用于 SQLite WAL 的共享索引。共享区间必须覆盖完整的 16 KiB 客体页并位于文件内。多个视图共享改动，关闭文件描述符不影响映射，数据页不能转成可执行页。文件区间锁在同一 Windows 登录会话内的 iUWP 宿主间协调，每个文件最多 512 段。其他程序不参与该锁协议，请在应用退出后再用外部程序检查数据库。

同时挂载系统目录和应用数据时，客体 libc 可从只读的虚拟账户文件查到 `mobile`（UID 501，主目录 `/Data`）。原版 Foundation 使用各应用的 `Library/Preferences` 存储偏好。已有域的更新可能延迟落盘，强制退出时最后一次更改可能丢失。

应用可以用 `O_EVTONLY` 打开目录或普通文件，再通过 libdispatch 的 `DISPATCH_SOURCE_TYPE_VNODE` 监听变化。这类描述符仅可查询元数据，不能读取文件内容。目录支持监听目录项增删、目录改名和删除。普通文件可监听内容写入、长度增加、只读等属性变化、硬链接数变化、改名和删除。文件改名后，监听仍跟随原文件。在旧路径创建新文件不会转移监听。

直接使用 `kqueue` 的应用可通过 `kevent` 或 `kevent64` 注册 `EVFILT_VNODE`，用 `poll` 或 `select` 检查队列是否可读。每个队列保留自己的事件掩码。仅查询可读性或写回失败不会消耗事件。关闭文件描述符后再复用同一编号，原监听随之失效。这些本地操作可在 `--network off` 下使用，套接字访问仍受网络选项限制。

可在监听掩码中包含 `NOTE_REVOKE`。现有挂载不支持强制卸载，普通文件删除、改名和关闭均不会触发撤销事件。实验性 ARM64 原生宿主仅支持能立即返回的查询，需要挂起等待时返回 `ENOTSUP`。

应用自己写入或截断文件时，宿主按卷和文件标识匹配已注册的监听，写入方无需先关闭文件。Windows 侧的改动通过采样元数据发现。工作队列每 50 毫秒采样一次，经典队列在查询事件时采样。短时间内多次变化可能合并，外部程序的同大小写入需等到文件修改时间更新才能发现。尚未覆盖内存映射写入的完整通知语义。

用 `.venv/Scripts/python.exe -B tests/file_watch.py .cache/sysroot -v` 验证 iOS 27.3 的实际 libdispatch 注册、覆盖、追加、改名、删除和取消回调。用 `.venv/Scripts/python.exe -B tests/runtime.py Runtime.test_windows_file_watch` 验证 Windows 进程对同一文件发起的修改。

在 `./build.ps1 -Test` 之后，可使用本机系统目录分别验证 dyld 的直接和嵌套依赖加载、三次独立启动的 Foundation 存档、两个应用间的 NSUserDefaults 隔离，以及 [ioswine 的 SQLite 测试](third_party/ioswine/SQLite/README.md)。最后一项用两个客体连接验证写锁竞争和提交，再用 Python 重开数据库核对记录及完整性。

```powershell
.venv/Scripts/python.exe tests/frameworks.py .cache/sysroot
.venv/Scripts/python.exe tests/persistence.py .cache/sysroot
.venv/Scripts/python.exe tests/defaults.py .cache/sysroot
.venv/Scripts/python.exe tests/sqlite.py .cache/sysroot
```

## 项目目标与验收

- **宿主平台**只支持 Windows 桌面 x64 和 ARM64，共用窗口、输入、应用库和 Darwin 兼容层。
- **目标系统**直接面向 iOS 27 和 Golden Gate（讨论中指 macOS 27）。两者可以共享 Darwin 兼容层，但需要分别验证应用框架和桌面服务。首版覆盖程度尚未确定。
- **项目定位**参考 iDroid 与 Megler，探索在 Windows 用户态运行现有 Apple 应用二进制的方式。原创贡献需要能通过实验单独验证。

当前排期与验收条件见 [Roadmap 2.0](docs/ROADMAP.md)。下列早期记录保留用于理解历史实现。

### 早期开发优先级

日常体验参考 WSLg、Chromebook 的 Android 应用和 Megler。用户通过图形界面准备环境、导入一次 IPA，之后从开始菜单或快捷方式直接启动。每个应用有独立 Win32 窗口和任务栏身份，可用 Alt+Tab 切换、缩放、键鼠和触摸操作。多个应用可以并行运行、交换数据，关闭和更新后保留状态。日常操作无需命令行或完整 SpringBoard。

| 顺序 | 工作与验收 |
| --- | --- |
| P0 | 先测 Aidoku 首帧、滚动和点击到可见变化的延迟。日常冷启动目标 5 秒内、热启动 1 秒内、滚动 60 FPS、点击 100 毫秒内。以实测趋势指导优化。 |
| P1 | 复用 ioswine 的服务、网络和输入，至少让五个真实应用完成各自的主要操作。 |
| P2 | 完善开始菜单、任务栏、系统剪贴板、中文输入法和文件拖放。 |
| P3 | 完善多进程、公共服务和隔离。各阶段都要明确权限边界，隔离落实前只运行可信包。 |
| P4 | 扩展 Metal、WebKit 和音视频兼容性。 |
| P5 | 完善图形化部署、更新和故障诊断。 |

P0 沿用[首帧基准](#测量-aidoku-首帧)和 [WSM 的 Dynarmic、写时复制对照](tools/wsm/README.md)。首帧基准使用临时安装，不能代替日常冷、热启动计时。图形路径优先复用 [ioswine 图层协议](https://github.com/dipa-studio/ioswine/blob/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/gpu/metal-plugin/layer_scene.h)，按绘制顺序传输图层，保留 CPU 回退。协议头为 MIT，[Vulkan 助手](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/gpu/metal-helper)为 GPL-2.0-or-later，Android 显示通路和套接字接口需要适配 Windows。完整 Metal 支持另行评估 [UniXNU 的 AIR 到 SPIR-V 转换和 Vulkan 运行时](https://github.com/UniXNU/metal2vulkan)（GPL-2.0-or-later 或 LGPL-3.0-or-later）。

### 实现路线

优先用 iOS 27 验证共用核心。先参考 iDroid，保留 Apple 的动态加载器、系统框架和必要服务，在 Windows 用户态实现它们依赖的 Darwin 内核接口。再借鉴 Megler 的应用集成方式，逐步把窗口、输入、剪贴板和文件选择交给 Windows。

这样可以先建立一个能运行测试应用的参照环境，再逐项验证哪些系统服务可以省去或替换。能显示 SpringBoard 可以帮助排查兼容性问题，最终验收看用户能否独立使用应用。

| 目标 | 验收方式 | 当前进展 |
| --- | --- | --- |
| 双架构执行 | 两个桌面架构运行相同的 ARM64 程序，核对输出和退出码 | [离线验证](#双架构离线验证)已在 x64 运行。ARM64 待真机复测。 |
| Darwin 兼容 | 启动原版 dyld，测试系统调用、线程、虚拟内存和 Mach IPC | x64 上已运行 iOS 27.3 的 libSystem 和 Foundation 样例。已验证[应用内命名 XPC 服务](#应用内命名-xpc-服务)和独立 [trustd 客体](#公网-https-与系统信任根)的异步请求与回复。通用跨进程 Mach IPC 尚未完成。 |
| 网络 | 由应用发起请求并验证响应与证书错误 | 已验证本机 HTTP、重定向、名称解析、[指定信任根的 HTTPS](#https-与应用指定的信任根)及 [NetProbe 公网请求](#公网-https-与系统信任根)。默认关闭网络。 |
| 图形和交互 | 应用在独立窗口启动，输入后能看到画面变化和应用回调 | 已用 ioswine 样例验证点击、控件、文本编辑、[弹窗和模态转场](#弹窗和模态转场)。已验证 Win32 鼠标连续翻页。[Aidoku](#用真实-ipa-验证书库设置和阅读) 可保留设置、打开本地 CBZ、滑动翻页、重启续读和点按完成章节。已通过[本机 HTTP 书源](#通过本机-http-读取章节)读取章节。通用远程合成待实现。 |
| Windows 集成 | 导入一次即可从桌面打开，更新后保留各应用的数据 | 已有应用库、快捷方式和独立数据目录。已验证[文档单选和批量导入](#从-windows-选择文档)、[单张照片选择](#从-windows-选择照片)和[应用内剪贴板](#应用内剪贴板)。Windows 系统剪贴板读写仍待隔离环境验证。 |

## 值得验证的原创方向

| 研究问题 | 如何判断有效 |
| --- | --- |
| 如何在 Windows NT 上实现 Darwin 的系统调用和内存语义？ | 对照参考环境运行相同的 ABI 测试，比较返回值、错误码和内存保护行为，重点覆盖 16 KiB 客体页。 |
| 如何在 Windows 用户态实现虚拟进程与 Mach IPC？ | 验证端口权限、跨进程消息、异常退出后的清理和隔离，测量消息延迟与吞吐量。 |
| 能否按应用依赖启动必要服务？ | 用同一批应用对比完整环境与精简环境，记录功能回归、服务数量、峰值内存和冷启动耗时。 |

## 待定范围

- **macOS** 需要另行验证 AppKit、WindowServer 和桌面应用启动路径，再确定与 iOS 的交付顺序。
- **兼容范围** 主要验证组合为 Windows 10 x64、iOS 27.3、Unicorn 翻译、Direct2D 窗口和 GDI 回退。可选的 [WSM 与 Dynarmic 实验](tools/wsm/README.md)已通过 TapLamp 和 Aidoku 标签切换对照，速度较慢。最低 Windows 版本、更多固件版本及图形加速能力仍需测试。
- **华东 OS 赛** 可从共用核心中提取 Mach-O 加载、跨架构执行、虚拟内存与 IPC 实验。赛道、资格及是否参赛均待确认，比赛原型可独立验收。
