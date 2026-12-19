# iUWP 项目记录

## 2026-12-15 18:56:50 UTC+08:00

根据《探讨iUWP可行性》的八轮讨论建立项目目标文档，并在空项目目录初始化本地 Git 仓库。

- 在 README.md 中记录 ARM64 / x64 宿主范围和 iOS 27、Golden Gate 目标，将实施顺序、Xbox 扩展与竞赛设想标为建议或待定项。
- 以同一个 ARM64 Mach-O 在两种宿主上的输出和退出码作为建议的首个验收点，方便在引入图形框架和系统服务前单独排查执行差异。
- 为 Darwin 接口、虚拟进程与 Mach IPC、按需启动服务列出可重复比较的指标，便于后续区分原创实现和上游复用成果。

本次仅整理目标与验证思路，尚未实现或测试运行时。

## 2026-12-15 19:15:53 UTC+08:00

在 Windows x64 上实现首个可执行原型。直接复用 iDroid 的 Mach-O 命令读取、Darwin 常量、页处理和原始测试。Megler 的 ARM64 适配依赖 Android 线程与调用约定，暂不移植。先用 Unicorn 的 ARM64 动态翻译验证公共加载器，内存操作由独立接口提供，方便后续接入其他执行后端。

使用 Zig 交叉编译无需外部符号的 iOS 客体。通过 LC_MAIN 传入参数，处理 Darwin SVC、错误进位标志、标准流及匿名页。当前只验证无需动态加载的测试文件。

执行 `./build.ps1 -Test` 通过 21 个上游断言和 4 组宿主端到端测试。实测 hello 携带参数输出并返回 42，memory 验证跨页、权限、取消映射和错误码后通过 exit 返回 17。未进行 ARM64 真机和 AppContainer 验证。

## 2026-12-15 19:18:39 UTC+08:00

接入 iDroid 的 XNU 调用编号表和从 ipc.h 提取的消息声明，避免重复维护编号及消息字段。分离 Mach 与 BSD 返回约定，增加间接 BSD 调用、任务内端口权限和有界 FIFO 消息队列。客体内存读写先验证权限，不将客体指针直接转换为宿主地址。

执行 `./build.ps1 -Test` 通过 21 个上游断言和 5 组端到端测试。新增 ARM64 客体验证无发送权拒绝、复制及移动发送权、接收缓冲区不足时保留消息、队列顺序、标量 mach_msg2 和释放接收权。尚未支持阻塞等待、复杂消息和跨任务 IPC。

## 2026-12-15 19:20:16 UTC+08:00

用 Windows AppContainer 复测 x64 动态翻译、内存和端口。测试创建独立临时配置，仅授权读取和执行临时文件副本，显式限制继承的句柄为三个标准流。通过 TokenIsAppContainer 核验运行环境，完成后删除测试配置。

`./build.ps1 -Test -AppContainer` 通过。hello、memory、ports 在容器内分别返回 42、17、0，标准输出和错误流均符合预期。测试结束后没有遗留测试配置目录。尚未测试完整 UWP 包。

## 2026-12-15 21:08:06 UTC+08:00

增加 Windows ARM64 原生测试后端。参考 Megler 的 ARM64 异常路径，校验 Mach-O 指令节，记录 Darwin SVC 位置并交给已有系统调用分派处理。原生测试使用专用 Windows 线程，客体编译关闭红区。该后端只面向自有可信程序。

首次跨区映射测试发现多块独立预留区无法一次提交，改为按 Windows 分配粒度分别提交、保护和释放。执行 `./build.ps1 -Test -Arm64 -AppContainer` 通过，x64 上实际测试了原生地址映射、调用位置、权限及回收，并验证 Windows ARM64 PE 架构。当前无 ARM64 主机，原生执行测试明确跳过，保留 tests/arm64.py 用于真机验收。

## 2026-12-15 21:11:07 UTC+08:00

参考 iDroid kernel/loader.cpp 的启动流程，为 x64 增加显式指定 MH_DYLINKER、地址滑动、ARM_THREAD_STATE64 和 KernelArgs 栈。主程序和加载器分别解析并检查地址范围。使用独立的 ARM64 汇编探针解析启动栈和主程序的 LC_MAIN，避免用宿主直接调用 main 代替这一步。

`./build.ps1 -Test -Arm64 -AppContainer` 通过 6 组端到端测试及原有映射和容器检查。加载器探针正确传递参数，主程序返回 42，错误文件类型和无效线程状态均被拒绝。尚无 Apple 固件实测结果，探针没有实现动态链接功能。

## 2026-12-15 21:15:56 UTC+08:00

复用 iDroid 的 IPA 预检脚本和路径长度定义，保留上游校验并返回已验证的元数据和架构切片。针对 Windows 检查名称冲突、路径穿越及保留名，在临时目录展开后切换安装记录。将只读包目录和可写数据分离，用包标识确定数据归属。宿主改用宽字符入口，传给客体的参数和路径采用 UTF-8。

新增 ARM64 计数器应用，实际读包内资源、通过 Darwin 调用保存中文文件名的计数数据。用不同包标识、通用二进制、两种 plist 格式和无效更新验证隔离、持久化及失败后保留原版本。Windows zipfile 会提前规范化反斜杠，实测相关路径由上游预检先拒绝，已按这一行为修正测试预期。

`./build.ps1 -Test -Arm64 -AppContainer` 通过 6 组运行时测试、2 组安装测试和原有映射及容器检查。计数器在桌面 x64 运行，包含通过加载器探针启动的检查，尚未使用 UIKit 或 Apple 系统库。

## 2026-12-15 21:22:20 UTC+08:00

复用 x86Sim 的 Mach-O 命令定义、ioswine 的 FAT32/FAT64 架构选择和经典绑定操作码。上游直接修改同地址映射的内存，iUWP 改为校验客体段与文件偏移，在映射前写入指针。按实际引用解析包内动态库及导出树，保留原始段序号，限制修复次数、库数量和总映射大小。

用 Zig 单独编译 ARM64 主程序和动态库，主程序以外部函数指针调用库内加法，独立验证本地指针重定位。测试 IPA 包含 FAT64 格式的动态库，启动参数变化时分别返回 56、58。另测缺库、缺符号、损坏的 FAT64 和非法 LEB。执行 `./build.ps1 -Test -Arm64 -AppContainer` 通过 7 组运行时、3 组 IPA 测试和原有映射与容器检查。ARM64 原生执行仍待实机测试。

## 2026-12-15 21:26:07 UTC+08:00

移植 ioswine 的普通 ARM64 链式修复逻辑，校验导入表、段、页、指针宽度和链步长。保留经典绑定路径，两者共用符号解析和加载预算。暂不处理 ARM64e 的认证指针。

新增 LLVM LLD 生成的链式样本。用独立缓存验证工具下载和校验，确认 LLD 20.1.1 可运行。全套构建与检查通过，包含 7 组运行时和 4 组 IPA 测试。另复测越页错误的具体原因，确认 8 字节写入落在 16 KiB 页末尾不足 8 字节时会被拒绝。实测样本使用 PTR_64，PTR_64_OFFSET 尚无独立样本。

## 2026-12-15 21:28:47 UTC+08:00

参考 ioswine 的依赖树初始化流程，解析 LC_RPATH 和两类初始化器节。包内依赖先于依赖方执行，访问标记避免重复初始化。执行前检查构造函数地址是否属于指令节，x64 上所有入口共享 5 秒时限。

`./build.ps1 -Test -Arm64 -AppContainer` 通过 7 组运行时与 5 组 IPA 测试及既有检查。新样本由 LLD 生成真实的初始化器偏移和 @rpath 引用，库构造函数累加 7，主程序构造函数再调用库函数，main 返回预期的 20。尚未在 ARM64 真机运行。

## 2026-12-15 21:37:12 UTC+08:00

参考 Megler 的 C++/WinRT 启动方式，为每个 IPA 生成独立的 x64 UWP 开发包。复用已有 IPA 预检、动态库加载器和 Unicorn 后端。将 iDroid 头文件的编译器内建复制改为标准 memcpy，供 MSVC 与 Zig 共用。客体在后台线程运行，宿主将最多 1 MiB 标准流输出显示在 XAML 窗口，支持重新运行。应用标题来自包元数据，数据目录使用 UWP LocalState。

完成 `./build.ps1 -Test -Arm64 -AppContainer`、`./uwp/build.ps1`、MakeAppx 验证和本机开发清单注册。首版启动计数为 1，点击刷新为 2，关闭并从包入口重启为 3。将窗口调整为紧凑尺寸后，原地更新到 0.1.0.1，首次打开为 4，点击刷新为 5，与磁盘计数文件一致。保留本机「iUWP · 计数器」供体验。打包产物未签名，未安装证书或修改系统配置。窗口只展示程序输出，尚未接入 Apple UIKit。

## 2026-12-15 21:43:41 UTC+08:00

移植 ioswine 的 dyld 共享缓存结构与 slide v5 普通指针解码。增加 --cache 和 shared_region_check_np，用 Unicorn 缺页回调和系统调用缓冲区检查按需装入客体页，避免把完整缓存一次性复制进进程。检查子文件名、UUID、地址范围、权限和重定位边界，仅修改私有副本。

运行 `.venv/Scripts/python tests/cache.py`，7 项通过。合成双文件样本验证了重复读取、只读保护、截断、错误 UUID、越界链与延迟访问认证指针时的错误。真实 Apple 缓存与 ARM64e PAC 尚未验证。

## 2026-12-15 21:48:54 UTC+08:00

参照 ioswine 的 dsc.c 解析映像索引、路径别名、跨文件 __LINKEDIT 与重导出，复用 iDroid 的 Mach-O 解析和已有构造函数调度。命令行和 IPA 启动器可显式传入缓存。按地址去重，同一动态库的多个别名共享初始化状态。

./build.ps1 -Test -Arm64 -AppContainer 全部通过，ARM64 只核对 PE。14 项缓存测试覆盖了真实编译的 ARM64 库在合成缓存内的绑定与调用，主程序和 IPA 两种入口均返回预期值 20。./uwp/build.ps1 -Version 0.1.0.2 打包成功，未替换已注册的 0.1.0.1。

## 2026-12-15 21:54:30 UTC+08:00

复用 ioswine 的 PAC 鉴别值组合和 ARM64e 链式修复逻辑。核对 Unicorn 2.1.4 的 ARM 指针认证实现，在 x64 上给客体和加载器配置相同的每进程密钥。缺页回调在另一颗模拟 CPU 上执行签名。缓存 slide v5 与三种 ARM64e 链式格式均用客体槽位地址计算鉴别值，保留认证语义。

./build.ps1 -Test -Arm64 -AppContainer 通过了 7 项运行时、6 项 IPA、15 项缓存及 3 项 AppContainer 测试。缓存样本验证 IA、DA、地址多样化与错误鉴别值。LLD 尚不能直接生成目标链表，因此测试脚本转换两处重定位，保留 Clang 生成的 PACIBSP、BLRAAZ、RETAB 指令，三种格式均返回 56。UWP 0.1.0.2 构建通过，未部署。未测试 Apple 原始 ARM64e 应用和 ARM64 真机。

## 2026-12-15 21:57:26 UTC+08:00

移植 iDroid 的 ARM64 通信页布局和 24 MHz 时基。按单客体线程、16 KiB 页和 256 MiB 进程预算填写能力字段，两页只允许客体读取。接入 Mach 绝对时间、连续时间、时基查询、BSD gettimeofday 和 thread_selfid。在 Unicorn 上通过平台调用更新 TPIDRRO_EL0，Windows ARM64 原生路径暂不提供线程指针。

./build.ps1 -Test -Arm64 -AppContainer 通过 8 项运行时、6 项 IPA、15 项缓存及 4 项 AppContainer 验证。新版 environment 客体核对时钟换算、无效输出缓冲、两张页面的写保护和两次线程指针读回。已交叉编译 ARM64 并通过 UWP 0.1.0.2 打包。尚未验证原生 ARM64 运行或多线程。

## 2026-12-15 22:00:09 UTC+08:00

接入 --sysroot，让桌面运行器和 IPA 入口都能使用自行解包的只读系统目录。按 LC_LOAD_DYLINKER 解析加载器，借用 iDroid 的 Cryptex、Preboot 与 System/Library 目录顺序发现原始缓存，允许显式覆盖文件位置。系统路径与应用路径共用 Windows 文件名和重解析点检查，保留独立的应用数据目录。

./build.ps1 -Test -Arm64 -AppContainer 通过 8 项运行时、6 项 IPA、19 项缓存及系统目录测试和 4 项 AppContainer 检查。中文路径、只读文件、缺失文件、越界加载器路径均已验证。UWP 0.1.0.2 打包成功，未替换本机已注册版本。测试使用自编译 MH_DYLINKER 探针和合成缓存，未运行真实 Apple 固件。

## 2026-12-16 11:32:42 UTC+08:00

对照 Apple 开源 dyld fd8d0c4d 的 lsl/Allocator.cpp，复用 iDroid 的堆标签和 Mach VM 快速调用约定。为当前任务加入匿名分配、映射、保护和释放。BSD 与 Mach 共用页表和上限，避开尚未读入的缓存范围。先验证整段权限再变更，释放时跳过空洞。

./build.ps1 -Test -Arm64 -AppContainer 通过 9 项运行时、6 项 IPA、19 项缓存与系统目录测试、5 项容器测试，以及 iDroid 和 Windows 内存检查。新 ARM64 客体在桌面和 AppContainer 都输出 MVM，Windows 原生页映射也通过对齐与最大权限检查。尚未验证 ARM64 真机、跨任务映射或真实 Apple dyld。

## 2026-12-16 11:35:59 UTC+08:00

按 Apple dyld 的 Loader.cpp 与 DyldDelegates.cpp 所用路径，为客体提供 stat64、lstat64、fstat64、pread 和私有文件映射。复用 iDroid 的 stat64 布局，从 Windows 句柄取标识、大小及时间。先完成文件读取再替换客体预留区，失败时保留旧页。仅 x64 翻译后端允许从只读挂载映射可执行代码。

测试 IPA 解析包内编译库的符号表，验证私有写、偏移保持、失败回滚和代码页权限，关闭文件后调用 _add 得到 42。直接入口与加载器探针入口均通过。./build.ps1 -Test -Arm64 -AppContainer 通过 9 项运行时、7 项 IPA、19 项缓存和系统目录、5 项容器检查。UWP 0.1.0.2 重新打包成功。尚未实现 MAP_SHARED 写回或真实 dyld 完整装载。

## 2026-12-16 11:40:04 UTC+08:00

参照 iDroid loader.cpp、mach.cpp 和 Apple XNU 的启动参数，填入 Windows 文件标识、主线程端口、栈保护与堆随机值。任务、宿主和线程端口分别计数发送权。统一用 Windows BCryptGenRandom 生成启动随机值、客体 getentropy 和 PAC 密钥。核对 XNU 后把 dyld 分配器测试标签修正为 VM_MEMORY_DYLD 的值 60。

./build.ps1 -Test -Arm64 -AppContainer 通过 10 项运行时、8 项 IPA、19 项缓存与系统目录、5 项容器测试。加载器探针核对端口引用、长度限制和两次运行返回的随机数据，安装的 IPA 还核对了 stat64 与 executable_file。Windows ARM64 仍只验证交叉编译和 PE。

## 2026-12-16 11:44:07 UTC+08:00

复用 iDroid 的 MIG 消息编号、回复结构和 taskdyld.txt 基准。支持通过内核端口查询宿主页大小、基本信息和 dyld 映像信息。加入单消息向量和独立接收缓冲，按段范围校验并重定位 __all_image_info。当前任务的受限名称端口可以反查进程号，不能读取 dyld 映像信息。

新增客体按 tests/abi/taskdyld.c 的用例发送原始 Mach 消息，验证结果与上游完整基准一致，另外核对重定位数据、异常请求和释放后的权限。./build.ps1 -Test -Arm64 -AppContainer 通过 11 项运行时、8 项 IPA、19 项缓存与系统目录及 5 项容器测试。./uwp/build.ps1 -Version 0.1.0.2 成功打包，未替换已安装版本。仍未验证 Apple 固件与 ARM64 真机。

## 2026-12-16 11:47:25 UTC+08:00

复用 iDroid sysctl_reply.h 和上游 sysctltest.cpp，加入 sysctl、sysctlbyname 和 name2oid。将通信页作为 CPU 数量、内存、启动时间及缓存行大小的来源。按 XNU 的 80 位 ARM 能力布局填入已支持特性。处理长度探测、短缓冲区、无效指针和 64 位数值向 32 位兼容读取，未配置的系统字段保持未知。

./build.ps1 -Test -Arm64 -AppContainer 通过 12 项运行时、8 项 IPA、20 项缓存与系统路径以及 6 项 AppContainer 检查。上游 sysctltest、machotest 和 Windows 内存测试均通过。相同客体在普通环境与开启 PAC 的模拟系统中核对了通信页。UWP 0.1.0.2 打包通过，未部署。

## 2026-12-17 15:25:03 UTC+08:00

复用 iDroid fwprep 的 AEA 读取器、Go 依赖和 blacktop 的 APFS 解析，新增本地 IPSW 与 Apple CDN 分段提取工具。按 BuildManifest 选卷，以 NTFS 硬链接发布完整文件，重复执行时比较 SHA-256，保留原文件。构建脚本固定依赖版本，测试范围校验、卷选择和上游 AEA 用例。

Windows 实测 iPhone14,7 的 iOS 27.3（24C69）镜像，提取 dyld 及 87 个原始共享缓存文件到忽略目录。重跑逐文件校验通过。只读取所需范围，尚未验证完整恢复镜像或 APFS 密封卷。

## 2026-12-17 15:48:24 UTC+08:00

首次在 Windows x64 上通过 iOS 27.3（24C69）原版 dyld 和共享缓存启动 ARM64 Mach-O。按 iDroid 的文件标识、缓存动态区和 Mach 协议接入原版 libSystem 与 libobjc。加载器使用 16 KiB 私有页并遵循缓存最大保护权限。按 XNU 主程序子类型配置 ARM64e 的 A 密钥和数据指针高字节，避免把普通 ARM64 的函数指针误作已签名回调。

补充标准描述符、空设备、目录相对访问、进程标识、主线程注册、优先级、受保护端口、时钟、信号量、匿名映射、Objective-C 可重启区间及任务自身的 voucher。宿主在启动前配置 HOME。客体没有 Apple 容器管理器、系统守护进程或多线程调度。新增 --trace 诊断和可选真实固件用例，AppContainer 测试对 Windows 释放映像文件的延迟进行有界重试。

完整运行 ./build.ps1 -Test -Arm64 -AppContainer -Sysroot .cache/sysroot 通过，包括 13 项运行时、8 项 IPA、22 项缓存与系统目录、2 项真实固件、7 项 AppContainer 用例及上游和原生内存检查。Objective-C 根类初始化和方法调用返回 42，真实 dyld 启动的 IPA 两次计数分别为 1、2。Windows ARM64 仅交叉编译和检查 PE。

## 2026-12-17 15:52:30 UTC+08:00

命令行和 UWP 共用同一个系统加载入口。UWP 识别当前包 LocalCache/SystemRoot 下的 dyld 和缓存，缺省仍兼容原有内置链接路径。新增开发部署脚本，先检查文件和重解析点，再将所选系统目录复制到应用缓存，避免打包和覆盖已有固件。

本机构建、注册并打开独立的 iUWP · Objective-C 0.1.0.1，窗口与刷新后均显示 IUWPProbe 42 /Data -。计数器应用原样保留。核对 AppX 仅含自编译测试程序、宿主、Unicorn 及包资源。全量构建与实机固件回归测试通过，Windows ARM64 仍仅验证 PE。

## 2026-12-17 16:02:27 UTC+08:00

用 Unicorn 虚拟 TLB 将稀疏共享缓存页映射到成批分配的物理页，保留每页权限检查和数据指针高字节处理。按 ARM64 主程序的密钥策略省去无效的签名调用。系统加载路径按基本块限制总指令数，允许较大的框架完成初始化。统一客体进程身份、文件属主和 Mach 审计令牌。

新增直接链接 Foundation 的 Objective-C 用例，真实 iOS 27.3 的 NSString 将 Straße 你好 转为 STRASSE 你好。本机两次试跑约 1.9 秒，优化前约 4.9 秒。完整构建通过，包括 3 项原版固件测试、缓存空洞、撤销写权限、高字节指针和 7 项 AppContainer 测试。Windows ARM64 仅交叉编译和检查 PE。

## 2026-12-17 18:23:47 UTC+08:00

参考 iDroid 的 workqueue 和 kevent 实现，在同一个 Unicorn CPU 中按时间片保存、恢复客体上下文。复用带保护页的工作栈，为每个工作线程保留 TLS、线程编号和 Mach 端口。线程共享进程内存和执行预算。启用用户态 DC ZVA，让原版 libsystem_platform 能清零较大的缓冲区。

支持用户事件、Mach 端口通知和工作循环线程请求，按 XNU 计算含尾部的接收长度，检查工作循环状态掩码并处理过期请求。用两条消息验证 EV_DISPATCH，另用两段忙等验证主动轮转。原版 libdispatch 的全局队列异步执行两轮回调，通过信号量检查结果和主线程恢复。

完整构建通过，包括 14 项运行时、8 项 IPA、22 项缓存与系统目录、4 项原版固件和 9 项 AppContainer 测试，ARM64 仅检查交叉编译的 PE。CoreGraphics 初始化已走到 libxpc 向量消息，尚未通过绘图测试。

## 2026-12-17 18:29:13 UTC+08:00

扩展 mach_msg2 的收发向量、一次性回复权和任务 voucher。参考 XNU 在端口队列中保留辅助数据，分别校验长度、缓冲区和回复端口，工作循环把辅助数据放在消息尾部之后。向量和端口用例覆盖无效地址、缓冲区过小保留队首、一次性回复、空辅助头及事件交付。

通过真实 CoreGraphics 创建离屏位图并输出 128 × 128 BGRA 像素。三次独立试跑均得到蓝底红圆，覆盖面积约 7234.44，理论面积约 7238.23。固件回归增加逐像素、边缘和面积断言，通过后生成 build/coregraphics.bmp。全套测试通过，包含 5 项固件及 9 项 AppContainer 测试。只验证了离屏绘图，仍有复杂端口描述符和外部服务请求未实现。

## 2026-12-17 18:33:23 UTC+08:00

参考 iDroid 和 XNU 的 ulock 语义，将阻塞和定时等待接入 Unicorn 调度。等待线程保存寄存器并让出 CPU，唤醒或超时时再写入系统调用返回值与进位位。单独处理 32 位比较、64 位比较、进程内 unfair lock、ULF_NO_ERRNO 和两种超时单位。仅当没有可运行线程时才等待宿主时钟，仍受总执行期限约束。

完整回归通过，包括 5 项固件及 10 项 AppContainer 测试。MSVC 重新构建 Objective-C 开发包 0.1.0.2 成功，未替换已注册版本。独立 UIKit 探针已调用 UIApplicationMain，当前在 BackBoardServices 请求主屏信息时中止。

## 2026-12-17 18:38:14 UTC+08:00

移植 ioswine 的 XPC 内联字典解析和回包格式，按目标服务区分虚拟 bootstrap、内核和应用的 Mach 消息身份。屏幕查询通过 XPC 查找本地显示端口，按 iOS 27.3 BackBoardServices 主屏信息接口提供宽、高、缩放比例。UWP 从当前视图获取启动时的实际数据，命令行通过 --display 显式配置。其他未注册的服务仍返回找不到。

真实 BackBoardServices 客户端读回 390×844@3 与 1024×768@1.25，无配置时查找失败。完整回归通过，包括 15 项运行时、8 项 IPA、22 项缓存与系统目录、6 项固件和 10 项 AppContainer 测试。UWP 0.1.0.3 编译打包成功，未替换当前安装。UIKit 已通过主屏信息查询，尚未进入应用代理回调。

## 2026-12-17 18:49:21 UTC+08:00

按 XNU 与 iDroid 的端口生命周期处理同进程 Mach 内联端口描述符。发送前集中校验权限、描述符数量和接收权循环，消息交付或丢弃时才释放在途引用。加入端口销毁、无发送者、死亡名称、队列可写与未使用发送一次权的通知，区分 EV_VANISHED 注册和实际事件。阻塞接收仅挂起发起线程，超时、消息入队和端口销毁可以唤醒它，组合收发的发送阶段只执行一次。

将可复现的 Objective-C UIKit 探针接入构建。iOS 27.3 的偏好服务能够继续运行，CoreGraphics 像素回归恢复。UIApplicationMain 下一处中断为 libdispatch 注册 EVFILT_TIMER，未进入应用代理。完整测试通过，含 15 项运行时、8 项 IPA、22 项缓存与目录、6 项固件和 13 项 AppContainer 测试。Windows ARM64 完成交叉编译与 PE 检查，未执行真机测试。

## 2026-12-17 18:53:49 UTC+08:00

从 iDroid 的 kevent 定时器移植时间单位与期限处理，对照 XNU 补上绝对时间的单次投递、禁用重设和过期间隔计数。把最近的定时器与 Mach 接收和 ulock 的超时放进同一个调度循环，无可运行线程时仍能到期启动工作线程。

实测 iOS 27.3 原版 libdispatch 调用 dispatch_after_f 设置 500 毫秒期限，主线程进入 ulock_wait2，定时器回调由工作线程执行并唤醒主线程，输出 after ok。完整回归通过，含 7 项真实固件测试及 14 项 AppContainer 测试。UIKit 越过定时器注册后需要独立的 libobjc-trampolines.dylib。

## 2026-12-17 19:00:02 UTC+08:00

从同版 Cryptex1,SystemOS 卷单独提取 libobjc-trampolines.dylib。参考 iDroid 的 codesign_parse.h 和 MIG 实现，使用 BCrypt 核对只读库中 CodeDirectory 的 SHA-256 分页摘要，按实际代码范围回答 dyld 的 fcntl 查询。只确认内容与嵌入摘要一致，不验证 CMS 信任链或签名者。支持同任务 mach_vm_remap 和 remap_new 的私有复制、权限交集、未对齐地址与失败保留目标。将路径读取改为按页分段，先规范化重复斜杠再选挂载点，保留越界拒绝。

自编译签名样例和固件库均通过逐页篡改测试。真实 libobjc 成功加载独立库，重映射 48 KiB 代码，创建并调用捕获变量的 Block 方法后释放，输出 trampoline 42。全套通过，含 16 项运行时、8 项 IPA、22 项缓存与系统目录、8 项固件和 15 项 AppContainer。延长单次本地诊断的运行时间后，UIKit 继续到 CoreEmoji 资源定位，正式宿主执行上限保持不变。

## 2026-12-17 19:00:48 UTC+08:00

UIKit 的多线程初始化暴露出同一地址的两个 unfair lock 等待者只唤醒一个的问题。对照 XNU sys_ulock.c，在唤醒时把剩余等待者的锁持有者更新为获得唤醒的线程，按 QoS 选择，优先级相同时保持登记顺序。新增双等待者用例在旧版本退出 43，修正后连续 10 次通过。UIKit 继续推进到 CoreFoundation 申请 Mach 端口集。

## 2026-12-17 19:03:09 UTC+08:00

扩展基于 iDroid fwprep 和 go-apfs 的固件工具。-files 只复制一个 APFS 目录直属的普通文件，共用原有的临时文件与 SHA-256 校验。Windows 输出通过目录句柄逐级定位，拒绝不安全名称、重解析点、别名和冲突文件。Go 与 AEA 测试通过。实测从 OS 卷取得 CoreEmoji.framework 顶层 9 个文件，共 406995 字节，二次执行全部校验通过。Apple 系统资源保留在本地忽略目录。

## 2026-12-17 19:06:24 UTC+08:00

补齐 CoreFoundation 运行循环实际调用的端口集和 Mach 定时器。参考 iDroid 与 XNU 让端口可加入不同模式的集合，消息仍由成员端口保管，接收和事件投递带回真实端口名。定时器到期经普通端口队列唤醒接收方。统一 Mach 时基转换，覆盖取消、重新设定及销毁。

getdirentries64 从 Windows 目录句柄按批读取并转换成 Darwin 目录项，保留目录定位、UTF-8 文件名和结束标志。IPA 测试验证小缓冲区重读、文件标识和挂载点父目录处理。16 项运行时、9 项 IPA、22 项缓存与目录、8 项固件、17 项 AppContainer 测试全部通过。MSVC 构建 UWP 0.1.0.4 成功，没有替换已安装应用。UIKit 继续到 BackBoardServices 查询主应用包标识。

## 2026-12-17 19:11:02 UTC+08:00

通过原版 Foundation 独立复现 NSBundle.mainBundle 为空。应用包清单已被读取，真正失败的是之后对 /App 的 access(R_OK) 调用。参考 iDroid 的 guest access，按只读挂载、文件模式和客体用户实现 access 与 faccessat。固件测试分别导入两个标识不同的 IPA，原版 NSBundle 各自读出正确标识及 /App 路径。

新增 uikit.ipa 和运行参数转发，x64 命令行可单次显式配置时限和指令数，默认限制保持不变。README 中的导入和诊断命令实测可复现 UIKit 启动，在获取队列端口容量时中断。完整回归通过，含 17 项运行时、9 项 IPA、22 项缓存与目录、9 项固件和 17 项 AppContainer。

## 2026-12-17 19:12:29 UTC+08:00

按 XNU 的 mach_port_get_attributes 和 mach_port_set_attributes 为 trap -40、MIG 3217 和 3218 提供同一个实时端口状态。查询实际队列长度、上限和持有的通知权；提高已满队列的上限时投递可写通知。独立测试通过，验证短缓冲区、端口集合、发送一次权、队列满和扩展标志。尚未实现跨进程优先级提升。

UIKit 创建 IOHID 队列端口时已正确设置容量，queuePort 断言消失。实测主线程进入运行循环的端口集等待，仍未触发应用代理启动回调。跟踪中出现 FrontBoard、IOHID 和多次 CARenderServer 服务查找。

## 2026-12-17 19:19:49 UTC+08:00

复用 ioswine 的显示列表协议并核对 iOS 27.3 QuartzCore 的消息 40232。没有挂接合成器时只提供空列表。将服务回复的外部缓冲区保留在队列中，成功接收时才映射到客体，覆盖短缓冲重试、不同映射互不影响及释放后读故障。只读挂载支持不可提权写入的 MAP_SHARED，使 CoreEmoji 位图能够加载。加入原版 CoreFoundation 主运行循环的一次性定时器验证。

完整构建通过 17 项运行时、9 项 IPA、22 项缓存、11 项本地固件和 18 项 AppContainer 检查。Windows ARM64 仅验证交叉编译与 PE。UIKit 探针查询一次渲染服务，随后主线程等待事件，尚无窗口。

## 2026-12-17 19:24:18 UTC+08:00

加入原版 UIKit 离屏图形和 UIView 视图树回归。第一个模式通过 UIColor、UIRectFill 和 UIBezierPath 绘制重叠图案，第二个模式创建父子视图并对圆角子图层执行布局与 renderInContext。原版 UIImagePNGRepresentation 负责 PNG 编码，Windows 端用 Pillow 解码检查内部和外部像素、曲线覆盖面积，并直接保存客体输出。两个测试在独立的应用数据目录中通过。单独运行视图程序未给 HOME 时出现未映射读取，继续追踪原因。

## 2026-12-17 19:30:07 UTC+08:00

按 iOS 27 实测的 wINt 双端口消息建立本地 FrontBoard 连接，复用 ioswine 的 bsxpc、fakeboard 和场景编码。按 CID 区分应用初始化和工作区，使用已安装 IPA 的包名与主屏尺寸生成场景。窗口可绘制区不保留手机状态栏。对缺失的子服务单独发失效通知，不破坏主连接。新增真实消息回放、格式边界、场景字段和真实 libSystem 端到端检查。原版客户端发出的工作区握手已收到 4152 字节回调，测试探针另验证 64 位 CID、单独失效与去重。实际 UIApplicationMain 接下来在查询 Mach 端口上下文时中止。

## 2026-12-17 19:30:39 UTC+08:00

单个动态可执行文件启动时，CoreFoundation 需要访问应用目录本身。新增只读虚拟 /App 目录，允许 stat、open、目录枚举和回绕，只暴露主程序，与宿主父目录隔离。临时目录的中文文件名、同目录私有文件访问、inode 和短缓冲回归通过。5 个 SystemRoot 测试通过。去掉视图测试的 HOME 依赖后 PNG 与有 HOME 时的 SHA-256 相同。

## 2026-12-17 19:32:15 UTC+08:00

按 XNU mach_port.c 实现 Mach 端口 guard 和 unguard 陷阱，以及 MIG 3228、3229 对 64 位上下文的读写。严格保护的端口对 get_context 返回零，禁止 set_context；解除保护要求完整的密钥匹配。转交接收权时清除旧保护状态。注册错误按内核返回码处理，尚未分派 EXC_GUARD 异常。新 portattrs 覆盖 29 条检查，在 x64 客体实跑退出 0。

## 2026-12-17 19:50:53 UTC+08:00

复用 ioswine snapshot.c 的 CPU 路径，由 ARM64 客体在主线程布局并绘制 UIView 层树。新增 org.iuwp.display 私有 Mach 显示服务，逐行检查并复制 BGRA 图像，拒绝越界或过大的请求。CLI 可保存最后一帧，UWP 通过限为一帧的队列将最新像素交给 UI 线程的 WriteableBitmap。首版启动时读取到启动屏宽高比，改为在 XAML Loaded 后读取实际可用区域。已将独立 views.ipa 打包并更新注册到 0.1.0.2，窗口现场核验七个圆角子视图铺满客户区且无两侧白边。命令行 360×540@1.25 输出 450×675；另测两帧、行尾填充、溢出和错误地址。

另修正 NSObject 测试声明缺失 isa 的问题，允许异步 XPC 带回复权，按 XNU 一次性发送权的队列规则分派场景设置确认。UIApplicationMain 原型可触发应用启动与激活回调。正式窗口测试改为关联真实 UIWindowScene，由测试应用子类选择本地渲染。尚缺输入焦点服务，当前实机验证仅覆盖自有视图示例。

## 2026-12-17 20:10:23 UTC+08:00

让 UIKit 应用完成前台激活并提交第一帧。参考 ioswine 的 bkshid.c，在 BackBoard 的独立连接里处理事件投递管理器和观察器，按连接隔离逻辑通道，解析布尔参数，按真实协议只回复反向通道编号。覆盖通道同号、取消、重连和管理器共存。该握手本身没有投递触摸。

在 Windows 10 x64 注册独立开发包「iUWP · UIKit」0.1.0.1，使用本地 iOS 27.3 系统目录。实测 UIApplicationMain、didFinishLaunching、makeKeyAndVisible、didBecomeActive 和实际窗口绘制。样例的 --snapshot 在提交窗口后主动退出，UWP 保留画面。截图保存在 build/uwp-window.jpg。命令行回归独立检查启动日志和 320 × 480 位图的七组像素。

并行运行多份固件诊断时，首次回归在激活后达到 180 秒时限。保持时限与指令数不变，减少并行负载后执行 ./build.ps1 -Test -Arm64 -AppContainer -Sysroot .cache/sysroot，17 项运行时、9 项 IPA、23 项缓存、17 项真实固件和 18 项 AppContainer 测试通过。另用临时客体确认提交帧后真实主循环可继续接收三次定时器回调。ARM64 仅检查 PE。

## 2026-12-17 20:11:24 UTC+08:00

为每次运行建立独立的单指队列。参考 ioswine 的 touch_input.c，把 XAML 内的真实客户区和等比缩放后的图像换算成归一化坐标。捕获、移出、丢失捕获和调整窗口大小均保留手势结束语义。队列预留终止位置，连续移动合并，事件带单调时间戳。复用显示服务和同一个 Mach 消息传输函数，客体可以非阻塞读取。命令行与 IPA 启动器增加 --tap X,Y 用于复测首帧后的一次点击。构建时先比对 DLL，避免已加载相同文件时无谓覆盖。

Zig 队列测试覆盖留白和临界坐标、取消、移动合并、饱和与回绕。MSVC 语法检查通过。完整回归 17 项固件测试包含空队列、无效坐标、按下和抬起、同一触点和时间顺序。此提交只建立事件传输，向 UIKit 投递以及独立开发包实测另行验证。

## 2026-12-17 20:14:43 UTC+08:00

优化 x64 的 UIKit 冷启动。Unicorn 默认的 ARM64 页为 1 KiB，启用共享缓存时改为与 Darwin 映射一致的 16 KiB。普通栈和堆页一次填入当前读写权限，减少每次读写交替时的重复翻译。页权限统一由 Process 保存，撤销权限或解除映射后清除虚拟 TLB。Unicorn 在作废翻译时也会查询数据页的代码地址，普通取指由物理映射执行权限检查。保留共享缓存的按页访问检查与 TBI 限制。复用已有基本块钩子，每 256 个块和调度边界检查单调时钟，避免每次客体切换均创建并等待一条超时线程。

两百万次栈读写在本机从约 1 秒降到 0.12 至 0.17 秒。真实 UIKit 的 320 × 480 首帧实测，调整 TLB 后约 35.2 秒，再改计时后约 12.5 秒，输出与原先相同，三份 BMP 的 SHA-256 完全一致。耗时受机器负载影响。新增普通页带标签别名的撤权和解除映射测试，以及万亿指令额度下 30 毫秒中断死循环。运行时 17 项、IPA 9 项、缓存 23 项和真实固件 17 项通过，固件组本次共 42.2 秒。

## 2026-12-17 20:27:15 UTC+08:00

把输入传输、原版 UIKit 投递和应用数据持久化连起来。对照 ioswine 的 touch.c，用窗口真实上下文、IOKit 手指事件和同一个 UITouch 做主线程 hitTest 与 UIApplication sendEvent。实测直接调用 _handleHIDEvent: 没有投递，_enqueueHIDEvent: 遇到异常，最终选择已验证的 UITouch 路径，不做重复投递或系统方法替换。复用 CoreFoundation 主循环定时器，在视图的触摸回调中处理按下、移动、抬起和取消。只在选择变化时重画，松开才写入相对应用目录的 bars 文件。保留 --snapshot 并增加 --until-tap，便于独立验证。

UWP 交互运行时只在呈现后、空轮询后且全部线程确实休眠时补充时间与指令额度。初版用短睡眠恢复全额，现改为按实际休眠时长比例补充且不得超过初始值，避免频繁短等待反复获得完整额度。测试覆盖无首帧、实际输入、等待不能重复计入、持续空闲和高负载短等待。独立诊断宿主初始限时 35 秒，第 47 秒投递点击，UIView 收到一次按下和一次抬起，生成的 BMP 与常规 CLI 复测完全一致。普通 CLI 仍按总时限停止。

Windows 10 x64 上将同一开发应用更新到 0.1.0.2。实测鼠标点第三根变橙，关闭确认进程退出，重新启动后恢复。拖动从第二根到第五根，第三和第五根选中，LocalState/Data/bars 值为 0x14。实测截图为 build/uwp-restored.jpg 与 build/uwp-touch.jpg。升级 0.1.0.3 时仅关闭该测试包的旧实例，核对注册位置、运行进程与数据文件哈希。使用安装包内同一客体、独立应用系统目录和数据副本重绘 520 × 340，第三和第五根均为 RGB(255,173,20)。未验证触屏硬件和系统级多点输入。

最终执行 ./build.ps1 -Test -Arm64 -AppContainer -Sysroot .cache/sysroot，17 项运行时、9 项 IPA、23 项缓存、17 项固件以及 18 项 AppContainer 检查全部通过。固件组检查首次画面、点击回调、仅目标柱条区域变化和重启后完整位图一致。Windows ARM64 仅交叉编译并检查 PE。Apple 系统目录没有进入 Git 和 AppX。

## 2026-12-17 20:50:48 UTC+08:00

把主线的宿主范围收敛为 Windows 桌面 x64 和 ARM64。分离前创建本地分支 codex/uwp-research，核对其提交 e6216e7a39bfe7db700abf017a75a03f5028925c 完整保留 UWP、AppX 部署脚本和 AppContainer 测试。在 master 移除这些入口、包内输出缓冲区与 UWP 的空闲补充限额策略。保留原已注册应用、构建目录及 LocalState 数据，桌面应用库单独使用。多个桌面应用可共享只读的系统目录。

新增 Win32 窗口和 GDI 画面呈现，主线程用消息和事件等待，后台线程运行客体。首帧前显示活动条，首帧后按相同的等比矩形绘图和反算触点坐标。捕获丢失、焦点变化与尺寸变化会取消触点。翻译后端在基本块和等待调度中响应关闭，窗口默认不设总运行时间或指令上限。显式限制与无窗口默认预算继续生效。原生直接执行实验后端只能在系统调用时响应关闭。IPA 启动器用 IsWow64Process2 选择桌面宿主，支持 --host 覆盖。快捷方式按应用标识查找当前安装版本，不写死版本路径。

两种桌面架构默认共用 Unicorn 翻译后端。ARM64 根据固定的 Unicorn 2.1.4 Git 对象和上游 CMake 源码清单静态构建 AArch64 TCG，补上 Zig 缺少的指令缓存刷新函数，实际调用 Windows FlushInstructionCache。按 Zig 版本、脚本和库哈希复用构建结果。保留独立 iuwp-native-arm64.exe 供同架构执行研究。dumpbin 核实两份 ARM64 程序均无需 x64 的 unicorn.dll。已验证交叉编译与 PE，尚未在 ARM64 真机执行。

Windows 10 x64 桌面实测，UIKit 样例点击第三根柱条，从第二根拖到第五根，数据文件为 0x14。关闭后使用 build/UIKit.lnk 启动默认宿主，第三与第五根仍被选中，截图保存在 build/desktop.jpg。快捷方式只生成在项目构建目录。静态视图在 1.25 倍像素比例下保留末帧，最大化后等比居中。持续计算的客体通过关闭窗口退出，返回 0。另引入 MIT 许可的 ioswine 原版 TapLamp 作为未链接显示桥接代码的测试输入，校验源码和依赖后生成 IPA。目前仅通过构建，尚未实现该应用的图形交互。

最终执行 ./build.ps1 -Test -Arm64 -Sysroot .cache/sysroot，19 项运行时、13 项 IPA、23 项缓存、17 项本地 iOS 27.3 固件测试全部通过。另通过上游与宿主单元测试、快捷方式回读和双 ARM64 PE 检查。没有向仓库加入固件、可执行文件、应用数据或个人路径快捷方式。

## 2026-12-17 21:12:11 UTC+08:00

让没有链接项目显示代码的 UIKit 应用使用独立的 ARM64 运行库。原版 ioswine TapLamp 在 makeKeyAndVisible 请求远程渲染上下文失败。诊断确认该协议还要处理上下文托管与后续合成同步。改用系统已有的本地绘制方式，显式 --uikit 启动时把带 ad hoc 签名的 iUWPUIKit.dylib 放入独立只读 /Runtime。参考 iDroid 的客体策略查询布局和 Apple dyld 的路径选项，只在本次可信开发应用启动时且请求不带限制标志时提供所需的路径选项。加载前检查 ARM64 动态库类型和 CodeDirectory SHA-256，保留加载器对文件签名和映射范围的检查。未修改用户的系统框架。

仅在原 Info.plist 缺少主类时生成临时的客体元数据视图，以 IUWPLocalApplication 选择本地绘制，其他字段与自定义主类保留。运行库监听应用激活通知和主循环，在真实窗口上复用 ioswine 的图层快照与单指事件投递。快捷方式支持 -UIKit。无窗口截图在首帧或指定点击抬起后提交的画面结束，默认限时 180 秒和 6 亿条指令，显式设置优先。窗口模式继续响应用户关闭。

首次画面能切换蓝黄，但按钮文字全是问号。跟踪发现 CoreText 用 0x44002 映射 SFUI.ttf 时得到 EINVAL。对照 XNU 的 kern_mman.c 与 mman.h 增加只读私有 MAP_RESILIENT_MEDIA，媒体故障按页处理，超出文件尾的数据清零，文件描述符与权限错误仍返回。按需从同一份 iOS 27.3（24C69）恢复镜像提取 SFUI.ttf、Helvetica.ttc、LastResort.otf 至本地系统目录，未加入 Git。

Windows 10 x64 从 build/TapLamp.lnk 实测点击两次，蓝色 OFF、黄色 ON、蓝色 OFF，真实英文标题可读。运行 ./build.ps1 -Test -Arm64 -Sysroot .cache/sysroot 完成 19 项运行时、16 项 IPA、23 项共享缓存和 19 项本地固件测试，另通过快捷方式、签名检查和 ARM64 PE 检查。TapLamp 测试核对上游程序输出、像素、字形和运行前后 IPA、安装文件逐字节一致性。两幅无窗口实测图保存在 build/taplamp-off.png 和 build/taplamp-on.png。ARM64 仍待真机运行。

## 2026-12-17 21:29:54 UTC+08:00

复用 ioswine 同一版本的 ControlProbe 开源测试应用。构建时逐字节校验两套样例共 11 个输入文件，TapLamp 的 IPA 哈希保持不变。ControlProbe 的窗口由场景委托持有，处于可见且关键的状态，却未出现在系统的两个窗口列表里。绘制与输入现在共同查询场景委托，验证归属并去重。允许先显示可见窗口，待关键窗口就绪后再投递排队的输入。抬起后推迟到下一轮主循环采集图像，让 UIKit 先发出开关回调。

图层检查确认两个分段标题的文字和位置正确，但系统标签颜色解析成全透明。使用同版本 CoreUI.framework 和 DesignLibrary-iOS.bundle 的清单及 iOSRepositories 颜色表后，原版程序显示出 Left 和 Right，未给控件替换颜色。去掉其他诊断用的 UIKit 框架资源后，分段控件截图与完整目录逐字节一致。文档记录了所需资源和启动方法，Apple 文件未加入仓库。

Windows x64 窗口实测开关开、选择右侧、点击按钮、开关关四次回调及状态改变。16 项安装测试通过。使用精简系统目录复测了两款原版应用、内置柱状图和视图，4 项通过，核对按钮标题、开关滑块、分段标题、选择状态及回调次数。带额外框架文件的完整目录运行旧柱状图时偶发 libpthread 和 libdispatch 断言。跟踪发现 psynch 互斥锁与 workloop 同步等待尚未实现，留到下一次提交处理。

## 2026-12-17 21:40:34 UTC+08:00

在带有额外框架资源的本地系统目录复现旧柱状图启动中止。跟踪确认 301 和 302 返回 ENOSYS 导致 libpthread 在 __psynch_mutexdrop failed 处中止，另一条 libdispatch 路径等待工作循环时收到无效参数。保留固件里的断言处理，在宿主实现等待和唤醒。

参考 iDroid 的 kernel/bsd.cpp、kernel/kevent.cpp 和 Darwin libpthread 的 kern_synch.c。私有 psynch 互斥锁按地址保存等待者，FIRSTFIT 按到达顺序完成，FAIRSHARE 按代数匹配，处理提前唤醒与票号回绕。工作循环按等待者端口处理同步等待、指定唤醒和删除回执，区分中间持有者提示。真实 libdispatch 测试又暴露出 Mach 信号量空计数等待直接返回不支持，按 XNU sync_sema.c 补上单次和广播唤醒、限时、销毁以及 FIFO 和 LIFO 顺序。阻塞只挂起对应客体线程。暂未模拟跨进程同步与内核级优先级继承。

Windows x64 本地 iOS 27.3 完整目录的柱状图连续五次启动并提交首帧。原版 pthread 和 dispatch 竞争探针独立通过三次，确认工作线程从 301 恢复得到 0x103，并用信号量唤醒主线程。psynch、semawait、wlsync 三项客体探针各连续通过十二次。重新从 build/ControlProbe.lnk 实测按钮、开关和带标题的分段控件，截图保留在 build/ControlProbe-initial.jpg、ControlProbe-on.jpg 和 ControlProbe-off.jpg。

执行 ./build.ps1 -Test -Arm64 -Sysroot .cache/sysroot 成功，19 项运行时、16 项 IPA、23 项缓存和 21 项固件测试共 79 项通过，另通过宿主单测、快捷方式和签名检查。两个 Windows ARM64 PE 文件通过架构检查，当前 x64 机器无法执行 ARM64 宿主。

## 2026-12-17 21:40:50 UTC+08:00

为复用 iDroid fwprep 的固件工具加入 -paths 模式。把 dyld、CoreEmoji 顶层文件、三份字体和 CoreUI 颜色资源列在 tools/firmware/uikit.paths，按卷一次打开并保留原始相对路径。目录仍只取顶层普通文件，先校验整个路径列表再查询 APFS，拒绝越界路径、保留名、重复目标和直接引用的符号链接。复用原有 Windows 目录句柄、校验摘要和安全发布逻辑，固件内容留在本地。

执行 ./tools/build-firmware.ps1，通过 fwprep 和 AEA 两组 Go 测试。用同一份 iPhone14,7 iOS 27.3（24C69）恢复镜像批量提取八条路径，共 21 个文件，SHA-256 与原来逐项提取的文件一一相同，第二次运行逐项验证通过。另在新目录复用同一版本的 88 个 Cryptex 文件，启动 ControlProbe 并点击右侧分段，收到一次 valueChanged=1，输出与之前的位图逐字节一致。

## 2026-12-17 22:02:10 UTC+08:00

增加 Windows x64 和 ARM64 的 WPF 桌面应用库。复用 iDroid 的 IPA 预检和现有 Python 安装、运行流程，界面支持导入、搜索、窗口尺寸、访问数据目录和创建快捷方式。界面文字使用中英文资源，应用名按 Windows 语言回退查找 InfoPlist.strings。参考 ioswine 的 ApplePng 和 AppIconsTest 处理 CgBI 图标，普通 PNG 交给 Pillow，暂未读取 Assets.car。

应用库按应用标识更新，确认时重新核对安装包标识，预检错误和已存在应用使用不同退出码。统一拒绝库根目录联接。应用窗口和快捷方式启动时仅解析目标记录，按同一版本的 Mach-O 符号定义决定是否加载 UIKit，避免其他窗口更新后沿用旧显示方式。构建入口增加可选 -Library，使用 .NET 10 SDK 发布两种桌面架构。

执行 ./build.ps1 -Test -Library -Arm64 -Sysroot .cache/sysroot 通过 92 项 Python 测试以及宿主单测、签名、快捷方式和 PE 检查。复查后补三项测试，重跑 tests/catalog.py 的 10 项和 tests/ipa.py 的 16 项全部通过，重新发布两套界面。x64 实机在含中文及空格的临时库中导入 ControlProbe 和 TapLamp，验证窗口点击、快捷方式、更新到测试版本 1.1 后的数据保留和旧快捷方式启动新版本。原始样例保持不变。另在本机 build/iUWP.lnk 打开已有四个样例，验证搜索、目录设置、自动尺寸和 TapLamp 从 OFF 切换至 ON，实测画面见 build/AppLibrary.jpg 和 build/Library-TapLamp.jpg。当前主机未执行 ARM64 版。

## 2026-12-17 22:42:04 UTC+08:00

复用 ioswine 的键盘投递逻辑和本地键盘设置，加入上游原版 EditProbe 及源码哈希校验。Win32 将已提交的 UTF-16、退格、回车和 Esc 与指针事件按序排队，保留旧版触摸接口。UIKit 在主线程查找当前第一响应者，按控件的编辑权限投递。点击时优先让已排队的抬起事件进入主循环，避免 CPU 绘制拖慢短按。补齐 BackBoard 键盘订阅以及与场景标识一致的显示查询。测试启动器支持 --type-text，命令行只宜传入非敏感测试数据。

首次聚焦会触发新的 dyld 框架映射。整段修改保护时先验证所有上限与空洞，只记录尚未载入的页面权限，实际访问才读入并重定位。将框架缓存和进程私有映射分别限制在 256 MiB，避免加载系统框架占满应用私有空间。新增稀疏缓存探针覆盖冷页、已映射页、最大权限收紧与失败回滚。固件清单加入 ICU、语言识别数据和苹方字体。既有目录的 dyld 是多重硬链接，固件工具拒绝直接核验，改在空目录按清单提取并逐个比较 25 个文件的 SHA-256，全部相同。

运行 ./build.ps1 -Test -Library -Arm64 -Sysroot .cache/sysroot 成功。19 项运行时、16 项安装、10 项目录、6 项工具测试、24 项缓存和 22 项固件测试共 97 项通过，另通过宿主、快捷方式、签名和架构检查。Windows x64 实测 EditProbe 首次聚焦、连续数字、退格和输入 iUWP，应用报告光标 4，截图见 build/EditProbe-live.jpg。无窗口测试输入 Mango，核对应用回调、焦点与选区，保存 build/EditProbe.png。已安装在本地样例库并生成 build/EditProbe.lnk。两套 ARM64 宿主和应用库已构建，本机不能运行 ARM64 Windows 程序。

中文已送达应用但当前版本仍缺字。用同一系统目录的独立 CoreText 探针比对，原始宿主读到的苹方描述数量为零。在临时对照构建中提供 Darwin 路径属性查询后恢复到 268 个，并能绘出中文，下一次提交将实现该查询及回归测试。

## 2026-12-17 22:49:33 UTC+08:00

复用固定版本 iDroid 的 kernel/bsd_fs.cpp 中 do_getattrlist 的记录布局，在 Windows 桌面宿主上用现有挂载、路径检查和 stat64 元数据实现 Darwin getattrlist 的通用属性子集。返回末级名称、设备号、对象类型和文件标识，按请求打包相对偏移与四字节对齐的变长数据。支持 FSOPT_REPORT_FULLSIZE 和短缓冲区，未实现的属性组明确返回错误。未修改应用、字体、固件或 Apple 框架。

新增文件和目录的客体 ABI 测试，核对对象标识、名称、类型、短缓冲区、非法地址与不存在的路径。新增固件测试由 UIKit 绘制“中”和“文”，比较两份字形的不透明度图。用同一份系统目录和客体在修复前后的宿主运行，旧版两份图完全相同，修复后两份图有墨迹且不同。独立诊断程序中，CoreText 对苹方的描述计数从 0 变为 268。

Windows 10 x64 实测从 build/EditProbe.lnk 启动，Windows 拼音输入“你好”后光标位置为 2，切换到多行文本、回车换行、输入 iUWP 后光标由 22 变为 27。按 Esc 后再输入不会写入上一个控件。窗口截图为 build/EditProbe-desktop.jpg。另用 --type-text 在单行内输入“你好 iUWP”，应用回调长度与光标均为 7，画面见 build/EditProbe-mixed.png。本机首次聚焦约需三十秒，Windows 输入法组合过程仍由系统管理。

执行 ./build.ps1 -Test -Library -Arm64 -Sysroot .cache/sysroot 通过。19 项运行时、16 项安装、10 项目录、6 项图标、24 项缓存和 23 项固件测试共 98 项通过，宿主测试、签名、快捷方式与 PE 检查通过。两个架构的 WPF 应用库均已发布到本地构建目录，Windows ARM64 仍未在真机运行。

## 2026-12-17 23:11:03 UTC+08:00

- 沿用 ioswine 的 EditProbe、键盘和剪贴板桥接思路，将 Windows 前台窗口的 Ctrl+A/C/X/V 送到 UIKit 当前选区。只读控件允许选择和复制，安全输入禁止导出，剪切必须在宿主确认写入后才能删除。一次粘贴只触发一次插入。
- 前台按键只授权一次对应方向的传输，切换焦点或剪贴板序号变化后失效。限制文本长度，按 UTF-16 边界处理代理对和换行。自动化的 --key 使用进程内临时剪贴板，避免读取或覆盖桌面内容。
- 执行 ./build.ps1 -Test -Library -Arm64 -Sysroot .cache/sysroot，100 项 Python 测试、输入传递与 Win32 内存适配器测试通过。x64 桌面窗口实测只读选区保留、可编辑选区删除。混排文本经剪切粘贴还原 72 个 UTF-16 单元，表情字形显示另行排查。
- 当前系统无法建立独立窗口站（183），跳过真实系统剪贴板读写。ARM64 已构建并检查 PE，未在 ARM64 设备执行。

## 2026-12-17 23:23:52 UTC+08:00

- 在 ioswine 的 EditProbe 内复现混排失败。苹方和 Apple Color Emoji 同时加载时，后者原先因应用私有内存额度不足而返回 ENOMEM。将同版 Apple Color Emoji 加入固件提取清单，仓库不包含 Apple 字体或固件。
- 在启用 Unicorn 虚拟 TLB 的翻译后端，为只读挂载上的 MAP_PRIVATE | MAP_RESILIENT_MEDIA 资源保留独立的 256 MiB 映射额度。ReOpenFile 保留文件对象和独立读游标。CPU 或内核实际取数时才读取和映射对应 16 KiB 页。未读取的页无需后端内存，短页和介质故障按页补零。解除映射、修改权限和固定替换时分别处理驻留页与预留页，不扩大写入或执行权限。
- 交叉编译 media 客体，用稀疏文件验证大映射、关闭及复用描述符、跨页读取、权限撤销、缺页和额度归还。256 MiB 映射只读最后一页时实际只加载一页。额外的 Mach 实验确认跨页 remap 副本独立，过大分配和非法文件偏移均保留原目标。
- 用 iOS 27.3 在 Windows 10 x64 上输入“你好 🙂 iUWP 🍎”，全选、剪切和粘贴后文本长度依次为 13、0、13 个 UTF-16 代码单元。检测输入框内黄色和红色像素，画面保存在 build/EditProbe-emoji.png。
- 执行 ./build.ps1 -Test -Library -Arm64 -Sysroot .cache/sysroot，运行时 19 项、安装 16 项、目录 10 项、图标 6 项、缓存 27 项、固件 26 项，共 104 项 Python 测试全部通过。两个架构应用库均构建成功。ARM64 未在本机执行，独立 Windows 剪贴板站不可用，跳过该项系统测试。

## 2026-12-17 23:23:59 UTC+08:00

- 按 Windows 桌面 x64 与 ARM64 的范围更新目标与验收表，区分已运行的样例和待验证的平台能力。沿用本地 codex/uwp-research 分支 e6216e7 保存原 UWP 实验。
- 扩展 tests/arm64.py，复用 IPA 启动器的系统架构判断。x64 和两种 ARM64 宿主运行同一组 Mach-O 客体，核对参数、内存、Mach 虚拟内存及端口通信的输出、错误输出与退出码。--pack 按文件清单生成本地 build/iUWP-desktop-check.zip，包含测试脚本、客体、宿主、必要的 DLL 及第三方许可和说明，不打包固件、应用数据或日志。
- 在独立临时目录解压，用 Python 的 -I -S -B 模式禁用项目环境和第三方依赖。压缩包校验、二进制散列比对和 x64 四项运行测试通过。分别将临时副本中的 ARM64 宿主和 hello 客体换成错误文件时，验证脚本均正确拒绝。两种 ARM64 宿主已通过 PE 检查，仍待 Windows ARM64 真机运行。

## 2026-12-17 23:44:18 UTC+08:00

增加独立的 Windows x64 Dynarmic 与写时复制实验，入口为 tools/wsm/build.ps1。直接编译 teamCreating/wsm 96c22ae 的 VmSpace、DynarmicCpu、时钟和 C++ 接口，复用 iUWP 原有 Mach-O 解析、Process、系统调用、等待队列和定时器。WSM 仓库没有携带 vendor/dynarmic。本地 x86sim 锁定的新版使用 Linux 专用映射，改选 x86sim/dynarmic fa4b9619，固定源码及校验值，适配 MSVC、Win64 原子比较交换和 16 KiB 页表。在项目缓存中使用校验过的 Rust 1.90 工具链。

执行 pwsh -NoProfile -File tools/wsm/build.ps1 通过。两项 Rust 测试验证 ARM64 写入两份文件映射的隔离、只读异常和 64 位 CAS。10 个项目既有客体与新增跨页数据客体在 Unicorn 和 Dynarmic 上的退出码、标准输出及错误输出全部一致，涉及中文参数、内存、Mach 消息、工作线程唤醒和定时器。跨页写入后原始 Mach-O 逐字节未变。

实验仅支持可信 ARM64 直接执行和系统调用处的协作调度，未验证 arm64e、dyld、UIKit 或 Windows ARM64。默认构建及桌面后端保持原样。上游许可和构建步骤见 tools/wsm/README.md。

## 2026-12-17 23:48:10 UTC+08:00

- 接入 Windows 桌面文档选择。参考 Megler 的 PickerHost，将 IFileOpenDialog 放在所属窗口的 STA 线程上，用户确认后才由工作线程复制。借鉴 ioswine 6abc931e37d9c687ef03eb7d73f2ecf081ef236a 的 document_picker_delivery 与 document_picker_placeholder，按每次 UIKit 呈现去重，调用 UIKit 的选取或取消流程。没有替换应用方法、改写应用二进制或内置固件地址。
- 主机只通过本地显示服务返回当前应用的 /Data/tmp/Inbox/r<随机标识>/<原文件名>。按 UTType 的首选扩展名过滤，选择后再次核对。逐级用目录句柄打开普通本地文件，对重解析点、网络路径、超长名称和超过 1 GiB 的文件拒绝导入。副本只读，同名文件分开存放，复制失败回滚新建对象。暂不支持原地打开、目录、导出和多选。
- 固定上游原版 DocumentPickerProbe 输入并校验哈希。为自动化新增 --pick-file 和 --cancel-picker，等待异步选择请求及关闭，避免过早捕获。--guest-env 只转发显式参数，保留宿主设置的 HOME 等变量。
- Windows 10 x64 桌面实测打开系统对话框，自动出现 *.txt 过滤器，选择“中文 文档.txt”后应用报告 pick=1、fileURL=1、bytes=17、exact=1，原件和副本的 SHA-256 相同。第二次原地打开请求收到一次取消，两次返回后按钮均响应且 modal=0。另测 .dat 文件返回一次取消，未产生副本。已在本地样例库安装并创建 build/DocumentPickerProbe.lnk。
- ./build.ps1 -Test -Library -Arm64 -Sysroot .cache/sysroot 通过。21 项运行时、17 项安装、10 项目录、6 项图标、27 项缓存和 28 项固件共 109 项 Python 测试通过。Inbox 与请求协议单测通过。两个架构的宿主和应用库已构建，ARM64 仅核对 PE，真实系统剪贴板独立站测试仍因本机权限跳过。

## 2026-12-17 23:51:24 UTC+08:00

- 复查文档选择器时发现首帧早于用户选择文件，截图路径若指向源文件会提前截断原件。现在在启动前验证源文件存在并比较文件身份。用同一路径、硬链接别名分别测试，宿主都拒绝运行，源文件字节不变。
- 桌面关窗会通知工作线程取消正在进行的分块复制，复制末尾和设置只读前再检查一次。测试在第二块和只读发布前中断，均清理新建目录与文件，源文件无修改。已发出的同步磁盘操作仍需等 Windows 返回。
- 对原地打开等不支持的请求，客体在 UIKit 取消前通知宿主，使等待文件选择的无窗口捕获也能结束。用临时变体让第一次请求直接要求原地打开，实际得到一次取消，无副本，截图正常结束。原版 DocumentPickerProbe 及其哈希保持不变。
- 复测 tools/wsm/compare.py，11 个独立 ARM64 客体在 Windows x64 的 Unicorn 与 WSM 实验后端上结果一致。补上 README 中的入口。默认后端不变。
- ./build.ps1 -Test -Library -Arm64 通过 82 项 Python 测试和宿主测试。将 tests/firmware.py 的 28 项用例分成独立进程并行复测，全部通过，共 110 项。重新生成离线验证包并在独立目录校验散列与四项 x64 实测。ARM64 构建和 PE 检查通过，尚未真机运行。隔离的 Win32 剪贴板站仍不可用，真实剪贴板测试跳过。

## 2026-12-17 23:59:06 UTC+08:00

按照 Apple dyld 的 DyldProcessConfig 与 iDroid 的 amfi_check_dyld_policy_self 布局，在挂载应用包时允许客体自己处理 @executable_path、@loader_path 和 @rpath，仅 UIKit 运行时保留原有路径变量位。继续按挂载边界解析，校验代码签名和可执行映射。增加独立 Mach-O 和 IPA 回归，实际 iOS 系统 dyld 在 x64 宿主上通过直接路径、搜索路径、两层依赖及缺失依赖共 4 项。原版 Aidoku v0.9-4 已加载 AsyncDisplayKit 并进入应用初始化，Core Data 和首帧尚未通过。

## 2026-12-18 00:00:17 UTC+08:00

复用 ioswine tools/qrun 的应用容器布局，安装和启动时按需补齐 Library 下的 Application Support、Caches、Preferences 和 SharedResources，保留已有文档及设置，列出应用时不写入。逐层检查库和目录，拒绝联接、链接和文件冲突。客体 HOME、CFFIXED_USER_HOME 与 TMPDIR 统一指向 /Data 的对应路径并保留变量名。Windows x64 上 21 个 IPA 用例、环境参数测试、应用目录测试和 4 个动态依赖用例通过。Aidoku 已创建两个 SQLite 文件，打开数据库尚缺文件系统信息查询。

## 2026-12-18 00:32:59 UTC+08:00

参考 iDroid 的目录操作和 XNU ABI，为 /Data 接入 mkdir、rename、unlink、rmdir 及相对目录描述符的变体，区分 O_SEARCH 与可读目录。逐层固定父目录句柄，先验证目标再截断，拒绝重解析点及多重硬链接。用 NT 相对句柄重命名完成原子替换，保留已打开的旧文件。补齐位置写入、截短、真实刷盘及基于 Windows 卷信息的 statfs64 和 fstatfs64，卷名只展示客体挂载点。同步 WSM 的链接依赖。实测 Windows x64 目录及卷测试、21 个 IPA 用例通过，真实 iOS Foundation 在三个独立进程中用中文路径创建、原子替换、重启读回，宿主逐次比对内容并检查无残留。未实现独立 POSIX 权限模型，卷的固定 inode 数量未知。

## 2026-12-18 00:35:50 UTC+08:00

按 XNU guarded_open_np 的参数和 flags 验证客体文件凭证，拒绝错误凭证写入、关闭与清除 close-on-exec。参考 iDroid 与 ioswine 的 fcntl 实现 POSIX 和 OFD 文件区间锁，用同一 Windows 会话内按文件 ID 共享的区间表保留普通 I/O 语义，支持超时、冲突查询、进程退出清理，每文件最多 512 条区间。为 SQLite 分配可回收内存，逐对象记录状态，在主动清空时抹除仍映射的页。Windows x64 跨进程锁测试和 Mach-O 目录、凭证、VM 回归通过。原版 ioswine SQLite 探针已通过 10 ms 锁等待、建表和切换 WAL，开始事务尚缺可写共享映射。

## 2026-12-18 00:40:11 UTC+08:00

复用 Unicorn uc_mem_map_ptr 将 Windows 文件视图直接映射到客体 /Data，按 Windows 分配粒度向下对齐，再取需要的完整 16 KiB 页。用页级共享所有权保持文件关闭、局部解除后的剩余视图，限制不可执行、只读不可提权及文件尾界限。引入 ioswine 原版 SQLite 和链接声明，核对源文件哈希。Windows x64 上多视图写入、pread、关闭后可见性、解除和落盘均通过，iOS 27.3 两个 SQLite 连接验证 WAL 争用、回滚和提交，Python 重开核对记录和 quick_check 成功。原版 Aidoku v0.9-4 创建两个 Core Data 文件，分别 18 和 15 张表，均通过 quick_check。WSM 重建后 2 个 Rust 测试与 11 个直接执行程序对照通过，仍仅 Unicorn 使用共享文件视图。

## 2026-12-18 00:43:43 UTC+08:00

原版 Aidoku 在 SwiftUICore 获取 SFSCoreGlyphsBundle 时停止。通过 dyld 缓存和文件跟踪确认缺少 CoreGlyphs.bundle。将 SFSymbols.framework、CoreGlyphs、优先图标和元数据目录加入资源清单，按同版 iOS 27.3 镜像提取，仅保留在本机。参考 ioswine UIKitCTS 用系统 UIImage 验证有效和缺失符号。Windows x64 上原版 Aidoku v0.9-4 首次捕获书库、搜索框与五个标签，第二次启动点击设置后在 JavaScriptCore 请求永久映射时中止，尚未完成交互。双架构构建和应用库发布成功，基础 88 项、固件 28 项及新增符号 1 项、动态依赖 4 项、存档与 WAL 各 1 项通过，系统剪贴板隔离测试跳过。离线包解压复测通过，ARM64 仍仅交叉构建与 PE 核验。

## 2026-12-18 00:49:24 UTC+08:00

依据 XNU 永久映射语义和 ioswine vm.c 对 JavaScriptCore 配置页的处理，按 dyld 映射表和进程当前权限检查整段范围，允许用匿名零页永久替换原本可读写的缓存数据，保留 Unicorn 地址转换及原文件。禁止替换代码、只读和已永久化的页，降低权限上限后不能复原，移除后保留无权限的地址。新增故障跟踪，限制在已映射栈帧，打印线程、寄存器与去除返回地址认证位后的回溯。合成缓存 28 项及 Mach VM 正常和写保护异常均通过。原版应用仍有间歇性启动异常，继续分离排查。

## 2026-12-18 00:55:18 UTC+08:00

实测 Aidoku 切换标签会触发 JavaScriptCore 申请 128 MiB，此时进程已持有大量框架数据。仅对由真实 dyld 和共享缓存启动的应用把私有页合计预算设为 1 GiB，保持单次 256 MiB 上限及普通样例原预算，使 commpage、hw.memsize 与 host_info 同步。新增系统用例验证两个 128 MiB 区域同时可读写、互相隔离且能独立释放，超限请求仍被拒绝。Windows x64 上实测 arenas 通过，实际应用的 mmap 也已成功。

## 2026-12-18 00:59:06 UTC+08:00

Aidoku 初始化 JavaScriptCore 后在 psynch_cvwait 上反复收到 ENOSYS。参考 iDroid 的等待前检查和 Apple libpthread 的票号队列，在进程内调度器中实现私有条件变量等待、定向通知、广播与超时。复用已有互斥量移交和恢复路径，让 libpthread 自己完成计数和重新持锁。新样例使用三个真实 libdispatch 工作者验证单唤醒、广播、20 毫秒超时与重新持锁。x64 下初版连续 10 次通过，细化票号顺序后再跑 Firmware.test_pthread_condition 与 test_firstfit_mutex 均通过。真实应用仍有独立的 Core Data 启动故障。

## 2026-12-18 01:03:29 UTC+08:00

用两个真实客体线程重现 ARM64 独占写入问题。主线程 LDAXR 读零，工作线程将同一地址从零改为 39 再恢复，旧版 Unicorn 恢复线程上下文后连续四次允许 STLXR 成功。在隔离的同型号 CPU 上对保存的状态执行 CLREX 并还原 PC，不读写 Unicorn 私有布局，不在应用内映射辅助代码。旧预订现已失效，重新预订可正常写入。x64 通过独占、条件变量、互斥、调度和定时器测试，双架构构建及应用库发布通过。此改动未消除 Core Data 的间歇性错误。

## 2026-12-18 01:06:33 UTC+08:00

复用 iDroid 对 madvise 的语义区分。普通访问模式和可回收提示允许保留原数据，MADV_ZERO 会先检查整个范围的映射与写权限，再按完整的 16 KiB 客体页清零。禁止清零宿主共享文件和加载器保留页。新增跨页两字节、相邻数据、只读与空洞不部分写入、溢出和重复写入测试。x64 的 advice 输出 madvise ok，双架构桌面构建、常规测试和应用库发布通过。

## 2026-12-18 01:15:04 UTC+08:00

在 iOS 27.3 的客体堆栈中定位到 Core Data 后台时长申请失败后，错误对象的地址被行缓存复用，计时清理时释放了后者。跟踪发现 Core Data 先询问 UIApplication 能否申请后台任务。仅在桌面主类 IUWPLocalApplication 上报告不提供后台时长，直接申请返回 UIKit 导出的 UIBackgroundTaskInvalid。无需修改 Apple 框架或应用文件。独立运行安装后的 UIKitProbe 已验证这两个路径与其他选择器的转发。两次全新安装得到 Aidoku 书库，跟踪未再出现 RBSAssertion 失败，首次完整的重启切换设置测试通过。

## 2026-12-18 01:16:15 UTC+08:00

参照 ioswine 的应用清单，固定使用 Aidoku 上游 v0.9-4 的原始 IPA，增加自选的隔离端到端测试。先校验归档哈希，再验证全新安装的书库、重启点击设置、选中标签的颜色和正文变化。对比两次启动的 Aidoku.sqlite 和 Local.sqlite 的 Z_UUID、WAL 和 quick_check，核对已安装的主程序、Info.plist 和 AsyncDisplayKit 与原包一致。完整流程两次通过，第二次加入选中标签与后台错误检查，用时约 185 秒。另在独立桌面库中测试 Win32 窗口，约 56 秒提交首帧，按进程与窗口类核对后发出关闭消息，退出码 0。生成本地 build/Aidoku.lnk，未改用户默认应用库。安装包、截图、固件和快捷方式均未纳入 Git。

本轮在 Windows x64 验证 90 个基础 Python 用例、33 个固件用例、4 个动态库用例、Foundation 存档和 SQLite WAL 各 1 个用例，以上均通过。另验证 WSM 的两个 Rust 用例和 11 个双后端对照，重新打包离线验证包并从临时目录核对校验值及 x64 输出。真实剪贴板测试因私有窗口站不可用而跳过。ARM64 只验证构建与 PE 架构，macOS 尚未实测。

## 2026-12-18 01:23:26 UTC+08:00

为真实应用的多步交互扩展 --tap，重复传入的坐标按顺序在各帧之间投递。应用要先处理完前一对按下和抬起事件并提交新画面，才会收到下一次点击，避免转场期间把点击发到旧页面。保留单次点击行为，提前退出并遗漏多步操作时报告失败。x64 常规 90 项测试与固件帧传输、原版 TapLamp 均通过。用原版 Aidoku 实际从书库点击设置，再打开隐身模式，确认开关呈绿色，重启保留需要另外验证。

## 2026-12-18 01:30:03 UTC+08:00

参考 iDroid 对宿主与客体文件上限的区分，实现 Darwin getrlimit 的 RLIMIT_NOFILE 和 POSIX 变体，统一返回文件表已经执行的 256 上限。实测 libc 在打开流前会先检查该值。新增 ARM64 用例验证边界、失败时的 EFAULT 和 EINVAL、逐个打开直到 EMFILE、关闭及复用槽位。x64 验证版本连续十次通过，并证实隔离测试中的 libc 已从仅 stat 虚拟用户文件前进到实际读取。

## 2026-12-18 01:45:20 UTC+08:00

在 Windows x64 上用 iOS 27.3 的原版 Foundation 定位偏好设置无法落盘的问题。带系统根和应用目录时为客体提供内存只读的 mobile 账户（含 /private/etc 别名），使 libc 将 501 的主目录解析为 /Data。沿用 iDroid 的声明和 sandbox_check 参数布局，查询仅覆盖本进程的 dup 及已有文件读写权限，按现有虚拟挂载和文件元数据判定。实现 dup 的共享位置、独立关闭标志、标准输出目标、GUARD_DUP 和最后一个副本关闭时释放 OFD 锁。O_EVTONLY 以元数据权限打开文件或目录，不能借此改写或读取内容。

独立 x64 宿主已通过真实 libSystem 账户查询及 duplicate、guarded、eventonly、filepolicy。新增 tests/defaults.py 用相同的 Mach-O 打包两个 ID，启动 11 次验证中文与 emoji、更新、删除和相互隔离。实测 Foundation 会合并已有域的更新，即使 synchronize 成功也可能延写；客体事件循环在有限时间内用 NSDictionary 检查实际文件，重启后再用标准 NSUserDefaults 读回，完整测试 37 秒通过。未改固件，不读取 Windows 账户。

## 2026-12-18 01:47:16 UTC+08:00

对照 Aidoku v0.9-4 的 LocalFileManager.startFileSystemListener 及实际注册参数，在 iDroid 衍生工作队列内支持目录 EVFILT_VNODE 的 NOTE_WRITE、NOTE_RENAME 和 NOTE_DELETE。复用已打开的元数据句柄，每 50 毫秒检查时间、名称和删除状态。EV_DISPATCH 禁用后重新启用时重新采样，关闭时先解绑，防止 fd 复用串事件。普通文件及其他掩码仍不支持，短时往返变化可能合并。

x64 下 ARM64 客体直接注册同样的 0x3a5/0x23 组合，验证同级路径静默、创建、停发、重新启用、目录重命名、注销及 EBADF，连续 10 轮通过。另由 Windows 外部创建文件并验证删除等通知，5 轮通过。

## 2026-12-18 01:58:33 UTC+08:00

Aidoku 收到宿主目录事件后调用 Foundation 的 URL 枚举。独立 NSFileManager 样例重现了先因路径属性不完整、后因缺少 getattrlistbulk 而返回 nil。沿用 iDroid kernel/bsd_fs.cpp 的属性掩码、相对字符串引用和批量记录对齐规则，共用现有的 Windows 文件元数据、挂载检查和 getdirentries64 目录游标。返回的完整路径仅使用客体命名空间；允许按实际返回掩码跳过未支持的字段，未提供请求的卷属性或强制占位布局时仍报错。

Windows x64 通过真实 Foundation 两层目录枚举，正确找到 Sample/Chapter 1.cbz 并区分文件和目录。ARM64 客体 bulk 连续 10 次通过，覆盖中文名称、过小缓冲重试、dup 共用游标、EOF 和回绕。测试 IPA direntries 验证同时使用叶名与完整路径的偏移、长度及返回掩码。

## 2026-12-18 02:11:29 UTC+08:00

Aidoku 能显示三本本地书和 Chapter 1，但首次点击阅读后停在 Reload。跟踪确认解压 PNG 的实际写入成功，紧随其后的 chmod(0644) 返回 ENOSYS，应用清除了临时文件。单独调用 iOS Foundation 的 NSFileManager 设置权限与修改时间，复现了 chmod 后调用 utimes 的顺序。

为已存在的应用数据文件实现 chmod/fchmod 权限一致性检查，只在现有虚拟模式与所求模式相同时返回成功，不修改 Windows ACL。utimes 通过既有目录句柄链和链接检查取得目标，仅申请写入属性权限，并校验 Darwin timeval 的微秒、纪元与上界。x64 实测组合调用成功，Windows 侧复查 mtime 为 1700000000。filepolicy 客体测试覆盖精度、无效参数、溢出、无效 fd、不同权限及只读目录。

## 2026-12-18 02:20:43 UTC+08:00

扩展 Aidoku v0.9-4 的可选真机包测试。校验原始 IPA 和程序内容，在一次性应用库内用三个进程依次打开书库、打开设置并开启隐身、重新启动后检查设置。用 UIKit 输入取消可能出现的刷新中断弹窗，不改应用存档。重启时顶端横幅使开关下移 30 像素，因此同时验证首行绿色开关、General.incognitoMode 实际布尔值、SQLite WAL 与存储标识。三个进程的测试通过，耗时 462 秒。

另用隔离书库实测添加 Local Files、扫描 Windows 中的三本自制样本，检查 Aidoku.sqlite 的书目和章节记录。进入 Book → Chapter 1，阅读器显示 1 of 2。两张 PNG 的缓存 SHA-256 均与原始 CBZ 对应条目一致。再次用正式 x64 宿主采集 23 帧，未能在正文中检出测试图，封面仍为占位，不能判定书页已正常渲染。尚未定位是解码、显示还是截图环节。未打包应用或固件。

重新构建 Windows x64 与 ARM64 应用库及宿主。常规 Python 测试 91 项、固件测试 35 项、框架及数据测试 7 项通过。系统剪贴板因私有窗口站不可用（183）跳过。21 文件离线包在含空格及中文的临时路径解包、校验和运行 x64 样例通过。ARM64 仅交叉编译、检查 PE，未在真机执行。WSM 重建通过 2 项 Rust 测试及 11 个与默认 Unicorn 后端对照的 Mach-O 用例。

## 2026-12-18 02:31:59 UTC+08:00

修复真实 iOS 图片的空白正文。追踪原版 Aidoku v0.9-4 的 CBZ 阅读器，UIImage 和图层已具备正确尺寸，旧宿主却拒绝了 ImageIO 带 0x46000002 的共享匿名 mmap，独立的 UIKit 探针重新编码时以 10 退出。参照 XNU kern_mman.c 和 vm_statistics.h，将文件共享权限与匿名页分开处理，识别 fd 的 32 位标签和 -1 哨兵，让带 VM_FLAGS_PURGABLE 的整段匿名区复用 Mach 的可清除状态。保留可执行内存限制，未模拟跨进程共享和内存压力。

复用原始 iOS ImageIO、UIKit、ioswine 图层抓帧。修复后磁盘与 NSData 解码、UIImageView、CALayer 等六条路径与原始图的 4096 个像素一致。新固件回归用不同客体进程写出、读取、重编码及显示 PNG。x64 验证宿主上，未改动的 Aidoku 从本地 CBZ 解包并显示第一张图，画面中 390×390 的正文区域出现完整红绿蓝图案，列表封面仍占位。增加独立 Mach-O 测试，覆盖清除整段、隔离、权限、错误参数，加入 WSM 对照和离线包。

PowerShell 7 重建 x64 和 ARM64 桌面宿主与应用库。常规 Python 92 项、实际 iOS 27.3 固件 36 项、框架和持久化 7 项通过。WSM 2 项 Rust 与 12 项 Mach-O 双后端对照通过。22 文件离线包在中文含空格路径解压、校验并用 x64 跑完五个样例。Windows ARM64 仅交叉编译和检查 PE。系统剪贴板因无法创建私有窗口站（183）跳过。

## 2026-12-18 02:35:14 UTC+08:00

为桌面抓帧增加 --wait-frames N。验证真实阅读器时，UIKit 切页、查询章节、解码图片发生在不同的主循环中。点击空白处会触发手势，单纯按时间等待也会随机器和负载变化。现在按原始顺序处理点击及等待，输入队列清空后，以客体真正提交的画面计数。允许首帧后、中间和结尾等待。校验正整数范围、窗口模式冲突、缺少输出路径与过早结束，保留 Python tap 字符串与列表的用法。

复用现有 ioswine 桥的空闲刷新机制，未增加线程或注入触摸。使用两次点击间的两帧逐次检查客体输入队列为空，并断言最后一帧、单独等待和提前退出。重建 x64 及 ARM64 发布物，常规 Python 95 项通过，私有剪贴板窗口站不可用（183）。正式 x64 宿主对 iOS 27.3 重跑画面传输、图片回读和原版 TapLamp 三项通过。22 文件离线包再次在中文含空格路径完成校验及 x64 执行，ARM64 仍待真机。

## 2026-12-18 02:43:23 UTC+08:00

新增 Aidoku v0.9-4 的真实本地阅读回归。复用已有的 IPA 校验和隔离安装流程，用系统 UIKit 生成红绿蓝圆形和红蓝圆角矩形 PNG，组为两页 CBZ。在应用界面中添加 Local Files，等弹窗退出，重启并打开 Sample → Chapter 1，点左侧翻到末页。测试通过启动参数临时启用从右向左点按并关闭双击及动画，不改个人库、IPA 或数据库。检查 SQLite WAL、存储标识、解包的每个字节、第二页居中 390×390 区域与参考图之间的误差、对应章节的已读标记和时间。

Windows x64 上新版宿主和原始 IPA 验证通过。独立运行设置回归 309 秒，阅读回归 363 秒。诊断抓帧另证实列表封面在异步加载后出现，两张正文与预期的各通道平均绝对误差均小于 1。一次诊断运行中在 Done 后追加的点击触发未捕获 NSException，改为等待实际画面的两轮验证均未复现，尚不能确定异常根因。详情 SwiftUI 封面仍是占位图。已读状态不能证明中途恢复，手势滑动、联网、长篇和 ARM64 执行未验证。

## 2026-12-18 02:51:15 UTC+08:00

补充桌面点按翻页启动方式。用工具生成本机 build/Aidoku-Sample.lnk，指向独立的 .cache/aidoku-local/pages1 测试库，附加与回归一致的临时阅读参数。样本位于 build/aidoku-sample/Sample，已核对 CBZ 与两张自制 UIKit 测试图及封面完全一致。原有快捷方式、个人库和设置未改动。这些本地验证产物不入库。

读取快捷方式参数经实际 IPA 启动器解析，验证选中正确的安装、窗口模式和阅读选项。前两次临时检查脚本分别没有正确指定桌面、日志重定向，均按 PID 关闭自己的窗口。修正 CreateProcessW 的 STARTUPINFOW 布局后，在独立 Win32 桌面启动相同命令并加 trace，确认进程对应的 Aidoku 窗口、48.2 秒后首帧提交，发送 WM_CLOSE 后退出码 0。README 命令另做透传检查。

对照 ioswine 6abc931 的 ca_layer_capture.c，临时构建通过 Objective-C 元数据读取 _SwiftUIProxyImage 内的弱引用，不写死偏移。独立客体把绿色 CGImage 交给系统代理，原始与实验路径抓取的 BMP 哈希相同。真实阅读器列表可以显示 64×64 的样本封面，详情页连续七次观测到的都是 200×300 占位图。未证实 SwiftUI 状态更新延迟的原因。额外替换图层内容没有改善，因此不并入运行时。

## 2026-12-18 03:01:52 UTC+08:00

把 ioswine touch.c 的移动历史压缩和同一手指连续移动批处理移到桌面宿主和 UIKit 桥。保留移动起始和结束各两次采样，给按下、结束、按键留各自的主循环。脚本新增 --swipe X1,Y1,X2,Y2，按 ioswine 的 AidokuLocal 实验重放 350 毫秒直线手势，经过与实际鼠标相同的队列。支持混合点按和等待帧。测试跨队列边界、抬起预留、时间单调、错误参数和提前退出。

PowerShell 7 重建双架构宿主与应用库，97 项常规 Python 测试通过，Win32 私有剪贴板站不可用（183）跳过。x64 五例离线包校验及执行通过，ARM64 只验 PE。iOS 27.3 固件 37 项通过。未改动的 ioswine ControlProbe 收到 UIButton 按下、四次移动和抬起，时间差为 0、35、70、280、315、350 毫秒，拖到按钮外没有触发点击。

真实 Aidoku 阅读器和独立 UIScrollView 都在拖动后抛异常。滚动代理实测偏移从 720 变成 506，Objective-C 诊断捕获 Failed to create work interval，两个程序都调用了未实现的 work_interval_ctl(499) CREATE2，接着补调度兼容。

## 2026-12-18 03:21:10 UTC+08:00

补齐拖动释放后的 UIKit 分页。在 iOS 27.3 固件确认 libsystem_kernel 的工作间隔创建块为 16 字节，实例操作 6、7、8 使用 96 字节参数。参照 XNU、ioswine 和 iDroid，只支持本次实测的 CA_CLIENT，限制创建线程和实例的生存期，保留遥测字段。未给 Windows 线程提升优先级。输入计时器注册到通用模式，避免进入跟踪模式后收不到抬手。参照 ioswine cadisplay.c 给主线程的 UIScrollView 平滑滚动链接单独挂接运行循环计时器，读取 CACurrentMediaTime，复用原始显示链接和 UIKit 回调。未写入滚动偏移或应用偏好，也没有修改 IPA。

补充 readv、writev 和相应 nocancel 操作。先快照 iovec，再复用标量 I/O 验证内存和文件权限。客体日志由此可见。首次固件回归 36/38，旧桥与新桥在相同宿主的逐项复测显示 ControlProbe 均打印同一条运行循环模式警告，EditProbe 均提示 en_US 词库缺失，输出画面完全一致。用例仅允许对应程序的明确提示，其他错误照常失败，保留事件和像素断言。两项以及混排编辑、新分页用例复跑都通过，共 38 项。新增三页测试程序复用 ioswine 的场景清单和声明，检查偏移 720 到 360 的回调以及整行像素，排除旧版停在 506 的误判。

Windows 10 x64 运行 ./build.ps1 -Test -Arm64 -Library，99 项常规 Python 测试通过，系统剪贴板受独立窗口站错误 183 限制跳过。离线包解压到中文目录复验通过，Windows ARM64 仅交叉构建并检查 PE。其余框架、偏好、持久化和 SQLite 共 7 项通过。重建 WSM，2 项 Rust 测试和加入 workinterval 后的 13 项双后端对照通过。

原版 Aidoku 三页本地样本连续右滑，两次分别显示第二、第三页。第二页图像通道最大平均差 0.66/255。底栏仍显示 1 of 3，点关闭后 ZHISTORY 为空，已把这个界限写入 README，继续追踪 UIPageViewController 完成事件。

## 2026-12-18 03:35:40 UTC+08:00

解决 UIPageViewController 只切换画面却没有触发 didFinishAnimating 的问题。新三页样例在旧桥下已经整屏变绿，但只收到 willTransition。开关 UIView 动画均可复现。对照 iOS 27.3 的滚动方法发现 _smoothScrollDisplayLink: 使用 UIKit 维护的显示时间，改 CADisplayLink 的时间戳无法稳定推进。去掉三处时间属性替换，保留原链接的模式、暂停、移除和失效机制，在可用时调用 UIKit 自身的 _smoothScrollWithUpdateTime:，按客体 QuartzCore 时钟每次最多推进两个刷新周期。避免一次 CPU 抓帧跳过 UIKit 的中间更新。没有自行设置目标页或调用应用的翻页代理。

复用 ioswine ControlProbe 场景配置和 TapLamp 声明，新增 UIPageViewController 原生三页程序，对两次右滑逐条核对 willTransition、didFinishAnimating、completed、前页和当前页，并比对最终画面整行蓝色。重建正式桥后 Windows x64 下全部 39 项 iOS 27.3 固件用例通过。另用隔离的 Win32 桌面和相同程序测试鼠标窗口路径。第一次验证时宿主缓冲了重定向的标准输出，关闭窗口后确认首个手势已完成。第二次用客体写入跟踪同步，向右两次再向左一次，退出后核对 6 个事件和白、绿、蓝、绿顺序，宿主退出 0。没有切换用户桌面。

原版 Aidoku v0.9-4 三页样本右滑后，诊断日志记录实际翻页代理 finished=1、completed=1。底栏显示第 2 页、剩 1 页，正文与第二张图最大通道平均差为 0.66/255。点阅读器左上角退出后，SQLite 的 ZHISTORY 为未完成、进度 2，含阅读时间。生成并核对本机 build/Aidoku-Swipe.lnk，指向独立样本库，使用正常窗口启动参数，无临时阅读偏好。未打包固件、IPA 或快捷方式。

## 2026-12-18 03:37:16 UTC+08:00

把本轮支持滑动所需的工作间隔和向量读写放入双架构离线验证包，方便 Windows ARM64 机器无需 IPA 和固件就能核对底层行为。两个架构的 Unicorn 翻译宿主都跑七个 Mach-O 程序。原生 ARM64 实验宿主保留六个不依赖工作线程的用例，向量 I/O 另在临时数据目录核对最终文件字节。

Windows 10 x64 实测 .venv/Scripts/python.exe -B tests/arm64.py --pack 通过。逐个校验 PE、解压出的构建文件和 ZIP 内容，再从含中文及空格的临时目录用 -I -S -B 重跑七项。包内 24 个条目，5,615,076 字节，不含应用、固件或个人数据。ARM64 真机执行结果仍待验证。

## 2026-12-18 03:43:32 UTC+08:00

把原版 Aidoku v0.9-4 的滑动续读固定为可重复的独立测试。复用现有的安装、客体 UIKit 画图、CBZ 生成、本地书源添加和存储检查。三页样本在默认阅读参数下向右滑一次，通过界面退出章节；以只读方式检查未完成、进度 2 和阅读时间；再启动全新进程，不传页码也不再滑动，核对缓存文件、数据库标识和第二页正文。每次启动前重新读取应用的刷新中断标志，只在需要时点 Cancel。保留两页样本点按读完章节的验证，README 说明鼠标方向、退出保存方式和测试入口。

Windows 10 x64、iOS 27.3（24C69）正式桌面宿主和正式 UIKit 桥上，以三个独立临时库并行运行 tests/aidoku.py 的全部 3 个用例，8 次启动均成功。滑动与续读 631.964 秒，书库和开关持久化 298.714 秒，点按完成章节 352.600 秒。滑动退出后的详情显示 Page 2。重启后的 390×844 帧与独立验证时滑到第 2 页的帧逐像素一致，正文相对双线性缩放参考图的最大通道平均误差为 0.6551/255 以内。测试未修改用户应用库或 IPA，也不把截图、固件和测试库加入仓库。现有边界包括详情页封面可能显示占位图、翻译启动较慢以及未验证直接关闭窗口时的进度保存。

## 2026-12-18 04:03:34 UTC+08:00

复用原 ARM64 的 Zig 和 Unicorn 2.1.4 源码构建流程，x64 也只编译 ARM64 客体需要的部分，保留动态翻译、PAC、线程调度、指令预算和权限检查。x64 用上游的 CPUID 和 XGETBV 探测指令扩展，编译器选用 -O3。构建不再依赖 Python 包中的 DLL、导入库或头文件。固定提交里的 12 个公共头文件、三份许可和静态库一起缓存，架构、工具版本、脚本、适配文件及产物哈希共同决定是否复用。以本机固定 Git 对象新建无工作树的源缓存实测 x64 构建和第二次命中，两个架构均复核缓存。离线 ZIP 核对两份许可证集合一致，不再依赖开发者的 Unicorn 检出状态。

排查发现上游 translate-all.c 在 _WIN64 下为 JIT 按需分配生成 x64 专用异常回调，旧 ARM64 PE 的确包含这段指令。仅在 ARM64 的临时索引补丁中换为 PC 相对寻址的汇编模板，按 Windows ARM64 ABI 保留 x0、x18、SP 和返回地址，x1 传入所属引擎，填好后收为只读可执行并刷新指令缓存。上游的异常处理、按需提交和释放机制保持不变。新增静态检查能拒绝旧 ARM64 宿主。从新 PE 提取四条真实指令，用本机已有 Unicorn 模拟三组地址共 30 次调用，由入口钩子和统一返回地址核对参数和控制流。此项不能证明系统的异常分派和完整 ARM64 应用已经通过真机验证。

Windows 10 x64 和 iOS 27.3 上，用原版 Aidoku v0.9-4 全新临时库，固定 390×844 和同一 UIKit 桥，按新版、旧版、旧版、新版顺序单独运行，宿主启动至首帧 BMP 写出依次为 41.854、48.156、47.147、39.580 秒，平均从 47.65 秒降到 40.72 秒（约 14.6%）。四帧 SHA-256 均为 f7f1fe8dfe171c44a696d3dc887190ff919347d6ae6fdc0e10a511a2a63019f7。正式 x64 产物的代码段与测速版本逐字节相同。ControlProbe 画面也与原版一致。小样本仅用于本机对照。

运行 ./build.ps1 -Test -Arm64 -Library 成功，常规 Python 测试 31+24+10+6+28 共 99 项通过，独立窗口站不可用使系统剪贴板检查跳过（183）。原有 64 位排他写入检查增加了 128 位 LDAXP 和 STLXP 跨线程丢失与重新获取保留的验证，已用固件单独通过。离线包 23 个文件、3,014,736 字节。解压到含中文和空格的目录，用隔离 Python 重跑七个程序，验证无 DLL、三份许可与上游原字节一致、所有构建文件散列一致。首次解压测试通过后系统仍在占用临时 exe，短暂等待再复测通过。未将固件、IPA、用户数据和构建输出加入版本库。

## 2026-12-18 04:06:25 UTC+08:00

将已有 IPA 认证测试的链式修复样本生成逻辑提取到 tests/arm64e.py，与离线验证脚本共用。为桌面翻译宿主增加 ARM64E、ARM64E_USERLAND 和 ARM64E_USERLAND24 三条认证调用，覆盖加载器独立签名 CPU 与运行客体 CPU 同时使用各自的 JIT 缓存。打包只增加生成脚本、本项目编译的模板和 libadd.dylib。在临时目录放置 Frameworks 和独立数据目录，逐次合成可执行文件并核对退出码 56 和空输出。实验性原生 ARM64 宿主仍只运行原先的六项。

Windows x64 下 tests/arm64.py --pack 和在含中文、空格的临时目录解压后用 -I -S -B 执行的十项均通过。新 ZIP 共 26 个条目、3,017,660 字节，逐项检查 CRC、构建产物 SHA-256 和上游许可原始字节，未携带 DLL、IPA 和固件。另复测 tests/ipa.py 全部 24 项通过。真机 ARM64 尚待执行。

新宿主与 WSM 的 13 个程序对照全部一致，包括写时复制。iOS 27.3 固件的 39 项测试、动态库 4 项、原子写入、偏好隔离及 SQLite WAL 均通过。原版 Aidoku 书库和开关持久化的三个进程已通过。

## 2026-12-18 04:09:46 UTC+08:00

补齐 WSM 对照说明，12 个通用程序之外，写时复制样本另核对了映射前后文件原文。核实桌面样本快捷方式仍由现有启动器按系统架构选择正式宿主，未改用户应用库。离线包 SHA-256 为 ca2643024e94f286dc7a287a97ab8d4d8b9f868b7eeeafa6ba22fc9f7f372452。

Windows 10 x64 新静态宿主上的原版 Aidoku v0.9-4 回归全部完成。使用 iOS 27.3，每个测试独立创建临时安装，共 8 次启动。书库和开关持久化 330.777 秒，点按完成章节 370.032 秒，默认滑动、退出和重启续读 577.907 秒。上述流程与其他测试并行，含自动手势与数据库检查，不作首帧测速。滑动退出后数据库记录未完成、进度 2，章节列表显示 Page 2。第三次启动未传页码或滑动指令，底栏显示 2 of 3。390×390 正文与点按所得的第二页逐像素相同。完整 390×844 RGB 数据 SHA-256 为 f5da2e5dd2b26419bed2593050be6cc3a66a2ed5730fc3e3120f8d9027306b37，与更新前的续读帧一致。详情页封面仍显示占位图。系统剪贴板检查单独诊断发现命名窗口站创建返回 5，系统分配名称的站返回 183。保持私有窗口站限制，未访问交互桌面的剪贴板。

## 2026-12-18 04:24:54 UTC+08:00

将 Win32 最小化、恢复与关闭接入 UIKit 场景生命周期。复用 ioswine 固定提交 6abc931e37d9c687ef03eb7d73f2ecf081ef236a 的 fakeboard.c 和现有 XPC 构造器。窗口线程只发布可见性变化。客体线程在显示轮询时经已有 FrontBoard 工作区回调端口发送单向消息，沿用创建时的 CID 和场景标识。后台删除 foreground 键，恢复时用 BSMutableKeyedSettings 写回。只有入队成功才计为送达，并等 UIKit 确认当前前后台状态再送下一次变化。切换焦点只取消原有输入。新增 C++ 测试按字段解码场景消息，验证多次最小化、连续切换、后台关窗和畸形请求。

桥观察 UIApplicationDidEnterBackgroundNotification，后台停止截图并从主循环继续查询恢复或终止请求。已显示内容的窗口关闭后，给 UIKit 退后台、场景回调、应用写入留出时间。收到关闭请求后在后台继续运行主循环约一秒，再由 UIApplication 的 terminateWithSuccess 触发正常终止。保留宿主约 12 秒超时和原有执行限额。未显示画面、未用 UIKit 桥或使用无窗口抓帧时保留快速取消。此适配不提供 RunningBoard 后台租约，也不保证任意应用都保存完成。

原样提取并按哈希校验 ioswine SceneLifecycleProbe，复用已有 TapLamp 的声明、Zig 和 LLD 打包。tests/lifecycle.py 在独立的不可见 Win32 桌面上实际创建窗口，只向本次子进程的窗口发送消息。实测启动中取消很快返回，正常启动 A、点击 B、最小化原子写 B、还原再点到 C、关窗写 C 且仅触发一次 appWillTerminate，重启读回 C，从最小化状态关闭也只保存一次。正式宿主与桥在 Windows 10 x64、iOS 27.3 下耗时 37.139 秒。将测试加入带 -Sysroot 的构建。另在本机独立测试目录安装这份 IPA，生成并核对 build/SceneLifecycleProbe.lnk，未接触用户应用库。

PowerShell 7 执行 ./build.ps1 -Test -Arm64 -Library 成功。常规 Python 用例 99 项通过，Win32 系统剪贴板仍因无法创建私有窗口站跳过（183）。重打双架构离线包共 26 个条目、3,022,918 字节，含中文和空格的解压路径下通过十项 x64 检查和文件哈希核验。ARM64 仅完成构建和静态检查。

## 2026-12-18 04:30:09 UTC+08:00

为原版 Aidoku v0.9-4 增加独立的 Windows 关窗续读回归。复用已有的三页 CBZ 生成、安装和打开章节步骤，以及 tests/lifecycle.py 的隔离 Win32 桌面。第一个进程通过 UI 添加本地书源。第二个进程打开真实窗口，通过鼠标消息浏览并向右拖动翻页，按 UIKit 已提交画面等待翻页稳定，保持阅读器打开并发 WM_CLOSE。检查后台和正常终止标志，再只读核对 SQLite 的进度 2、未完成标记、阅读时间和原有数据库标识。第三个进程重开章节，不提供页码和手势，验证缓存内容与第二页正文。测试不修改个人应用库和原始 IPA。README 增加命令和使用说明。

首轮独立验证记录了关窗前测试库无历史、关窗后出现第 2 页和阅读时间、客体 exit(0)。重建后的正式版本在 Windows 10 x64、iOS 27.3 下单独执行 tests/aidoku.py 的 Aidoku.test_close_window_cbz 新用例，共 474.053 秒，含三次启动。重启画面底栏为 2 of 3，390×390 正文与点按测试样本逐像素一致，完整 PNG 与此前使用阅读器内退出按钮后的续读图 SHA-256 同为 1476e37c7094dc738ec5997fed30c1ed1456a2639414438130a7080253f36e8d。两种退出路径均由应用自行保存。此结果不外推到其他版本、强制关闭或超时。

补充核对 eb352b9 提交中 SceneLifecycleProbe 的五个上游文件，Git blob 与 ioswine 固定版本相同。新宿主与桥完成 39 项固件回归，4 项动态库、原子写入、偏好隔离和 SQLite WAL 均通过。另用 WSM 实验后端对照 13 个直接执行的 ARM64 程序，输出和退出码一致。

## 2026-12-18 04:43:00 UTC+08:00

### 接通 Windows 上的 Darwin TCP 客户端

复用固定版本 iDroid 的 bsd_net.cpp、network.c 和 ioswine 的 bsd_sock.c、bsd_io.c、NetProbe，按 Darwin ARM64 的地址和消息布局适配 Winsock。来宾套接字与文件共用描述符，dup 共享状态。记录描述符的关闭次数，防止等待期间的旧操作误用新对象。宿主套接字一直非阻塞，阻塞的来宾让出 CPU，继续处理其他线程、超时和窗口关闭。支持 IPv4、IPv6、简单 connectx、poll、消息与向量收发以及半关闭。

网络默认关闭。宿主、IPA 启动器和快捷方式可选仅回环或任意数字 IP 的 TCP 客户端，原生实验后端不开放。补充回环 HTTP、拒绝连接、权限、超时、文件描述符、错误读取和调度回归，直接测试加入双架构离线包。

Windows x64 下使用本地 iOS 27.3 系统目录，tests/network.py 的 7 组测试通过。日志确认主线程等待 read 后，真实 libdispatch 工作线程在同一连接发送，主线程恢复。另用本地 ioswine NetProbe 验证数字地址 getaddrinfo 及 Apple Foundation 解析本地 HTTP 200 JSON。只测试了回环，CFStream 的普通 pthread 创建还未接通。WSM 重新链接后 2 个 Rust 测试及 13 个 Mach-O 对照通过。两个 ARM64 宿主已交叉编译，未实机执行。

## 2026-12-18 04:43:34 UTC+08:00

### 修正独立内存测试的链接依赖

完整构建发现 tests/native_memory.cpp 通过 windows_memory.hpp 引入共享 Process 的传输路径，也引用了 Winsock。给该测试可执行文件补上 ws2_32。按构建脚本单独编译并运行 native-memory.exe，映射、陷阱及资源清理测试通过。

## 2026-12-18 04:46:48 UTC+08:00

### 在 Unicorn 调度器中运行普通 Darwin pthread

实测 ioswine NetProbe 到 CFStream 打开时，原版 Foundation 通过 bsdthread_create 创建普通线程，单靠工作队列无法启动。参照固定版本 iDroid kernel/threads.cpp 的创建和退出参数，使用 libpthread 提供的栈、线程入口和 TSD 地址，为普通线程单独保留 32 个可复用上下文。每次创建分配新线程 ID 和 Mach 端口，退出时释放请求的栈范围、通知信号量并回收发送权。原生和 WSM 探针没有启用该调度能力。

Windows x64 加 iOS 27.3 实测两个普通线程同时运行并经 ulock 等待 join，再串行复用 40 次。验证 42 次创建退出和不同的线程端口、返回值、TLS、主线程恢复。普通线程、dispatch、条件变量、互斥锁、独占存储切换和定时器共六项，以及 TCP 七组回归通过。预连接 CFStream 已进入写请求阶段，CFSocket 还需本地唤醒套接字对和 select。

## 2026-12-18 04:54:41 UTC+08:00

### 让原版 CFStream 在预连接 TCP 上收发并验证 JSON

实测普通 pthread 创建成功后，CFSocket 仍因无法创建唤醒套接字对而反复调用 select。参照 iDroid kernel/bsd_fs.cpp 处理 Darwin 的 32 位 fd_set 位图、就绪位计数和超时，与 poll 共用协作等待。AF_UNIX 数据报对在进程内用有界队列交换消息，保留报文边界、截断、窥视、双向唤醒和描述符复用语义。FIONBIO 只影响来宾的共享打开状态。没有在宿主创建额外的监听端口。

复用 ioswine NetProbe 的预连接流和 Foundation JSON 检查。Windows x64 配 iOS 27.3 上，NSOutputStream 发送 HTTP 请求，NSInputStream 读到 EOF，NSJSONSerialization 校验唯一字段成功。另将样例作为 IPA 安装，在同一个应用库先后验证默认禁用、单次回环、恢复默认禁用。使用 CFStreamCreatePairWithSocketToHost 直接传数字 IP 的独立对照仍在请求建立前超时，日志有未支持的 necp_open、necp_client_action 和本地服务套接字调用。不能据此声称 URLSession、HTTPS 或联网书源可用。

./build.ps1 -Test -Arm64 -Library 成功，x64 和 ARM64 桌面应用库均生成。无固件构建中的 Python 用例通过 108 项，另 3 项需系统目录的网络用例在带固件的 9 组网络测试中均通过。40 项固件回归加单独新增的已安装流测试共 41 项通过。另测框架、原子写入、偏好设置、SQLite 共 7 项，最小化还原关窗，以及原版 Aidoku v0.9-4 在新库安装、切换标签和保存设置后重启，均通过。Win32 系统剪贴板因隔离窗口站不可用跳过，内存及快捷键测试通过。WSM 的 2 项 Rust 测试和 13 项 Mach-O 对照通过。重新打包离线验证 ZIP，校验 30 个文件、许可及解压后脚本和二进制，在 x64 复跑 10 项执行检查与 6 项无固件网络检查。Windows ARM64 仅交叉编译及 PE 检查，未真机运行。

## 2026-12-18 05:22:02 UTC+08:00

### 接通原版 URLSession、自行建连的 CFStream 和本机名称解析

复现上一轮 ioswine NetProbe 的超时和 URLSession 的 -1003 后，依次追到网络路径评估、描述符保护、连接完成通知和本地名称解析。沿用 iDroid a64df1ce 的 NECP、接口列表与 kevent 行为，参考 ioswine 6abc931e 的端点、事件和 DNS-SD 报文，适配 Windows IP Helper 和 Winsock。按打开对象保存客户端、流和未读结果，按描述符校验 guard。工作队列重启读写通知时重新检查就绪状态，连接通知保留未消费的 SO_ERROR，区分对端半关闭和本端关闭。

在 iOS 27.3 上实测 libsystem_dnssd 通过 /var/run/mDNSResponder 发送 GetAddrInfo，命令最后一个字节用 SCM_RIGHTS 附加状态套接字。按 ioswine 的共享连接报文实现来宾进程内的流套接字与应答，只接受虚拟状态通道，保留短读剩余数据和请求上下文。来宾只读 hosts 和本地 DNS-SD 只提供 localhost 的 A 与 AAAA。默认关闭网络，loopback 仅能访问回环，client 可查询数字 IP 的 Windows 路由和 MTU。用 192.0.2.1 查询路由得到 MTU 1500，没有向它发起连接。

Windows x64 配 iOS 27.3 的 16 组网络测试全部通过。原版 URLSession 自行请求 127.0.0.1、::1 和 localhost，校验 HTTP 状态与 JSON。另验证 HTTP 302 切换端口和主机名后读完分块响应，以及拒绝连接时的 SO_ERROR 61 与 NSURLErrorDomain 回调。本机观察到框架错误 -1005。原版 ioswine NetProbe 的 URLSession 与直接 CFStream 均收到 HTTP 200，独立 nw_connection 进入 ready。原版下载测试从 localhost 收齐 1048593 字节。未验证通用 DNS、HTTPS、公网或联网书源。

./build.ps1 -Test -Arm64 -Library 构建成功，生成两个桌面应用库。无固件 Python 测试通过 111 项，隔离窗口站不可用导致 Win32 系统剪贴板跳过，内存及快捷键测试通过。42 项固件回归均通过，包含将样例安装为 IPA 后走 localhost。另测框架、原子写入、偏好设置、SQLite 共 7 项，最小化还原关窗，以及 Aidoku v0.9-4 全新安装、切换标签和重启保留设置，均通过。重新构建 WSM，2 项 Rust 测试和 13 项 Mach-O 对照通过。双架构验证包共 32 个文件，核对许可、CRC 和解压后的二进制，在 x64 离线复跑 10 项执行检查和 9 组网络测试。Windows ARM64 已交叉编译并核对 PE，尚未真机运行。

## 2026-12-18 05:38:24 UTC+08:00

### 让原版 libSystem 和 URLSession 通过 Windows 异步解析名称，验证 TLS 握手

复用 ioswine 6abc931e 的 dnssd.c、necp.c 和 kevent.c。只有显式选择 client 的普通查询才会进入 GetAddrInfoExW，回环模式的 localhost 和 .localhost 子域名在进程内应答。按完整 8 字节请求标识将地址组交回原连接，处理逐项取消、关闭、超时、重复地址和状态套接字。限制同时在途的 Windows 查询为 32 项，遇到无法满足的接口或费用策略时不发出查询。Winsock 未提供原始 TTL，返回值暂用 60 秒。未解析端点先查 Windows 默认路由，实际连接仍按目标 IP 判断。用 251 字节的 .localhost 名称验证 iOS 27.3 的 255 字节端点截断和完整域名字段。

单有 DNS-SD 还不能运行 getaddrinfo。实测 libinfo 在 kqueue 调用失败后直接结束，因此新增经典 kevent 和 kevent64 的套接字读写与用户事件，和工作队列分开。等待时让出虚拟 CPU，处理超时、重复描述符和原编号复用。Windows x64 上用本机计算机名核对原版 getaddrinfo 和直接 DNS-SD 的 A 记录，回环模式对同一名称返回无记录。独立运行 ioswine NetProbe，向本机名称的未监听端口发起连接，观察到 IPv4 与 IPv6 的尝试及预期的 SO_ERROR 61。未请求外部 HTTP 站点，未验证公网 DNS 或联网书源。

新增 tests/tls.py，复用 ioswine 的 https_fixture.py。用临时测试根和叶证书验证宿主受信任、未知根和错误名称三种情况，不改动系统信任库。iOS 27.3 的原版 URLSession 对 localhost 和 127.0.0.1 都发出 ClientHello，SNI 分别为 localhost 和空，随后收到 -1202，未完成 TLS。另用 NetProbe 的 trust-default、trust-ca 和 trust-wrong-name 离线对照，三种均记录三次未命中的 com.apple.trustd 查找和 -26276。尚缺信任评估服务，不能据拒绝结果认定证书判断正确。

./build.ps1 -Test -Arm64 -Library 成功，生成 x64 和 ARM64 桌面应用库。无固件 Python 测试通过 113 项，隔离窗口站不可用导致 Win32 系统剪贴板测试跳过，内存和快捷键测试通过。带固件的 19 组网络、2 组 TLS、42 项固件回归、框架及持久化等 7 项、最小化还原关窗、Aidoku v0.9-4 全新安装切换标签及重启保留设置均通过。增加 TLS 分支后重新编译 URLSession 客体，并复测网络、安装后请求及证书拒绝。WSM 通过 2 项 Rust 和 13 项 Mach-O 双后端对照。重新打包 33 个文件并校验许可、CRC、二进制哈希，解压后在 x64 离线运行 10 项执行检查和 11 组网络测试通过。Windows ARM64 仅交叉编译及 PE 检查。

## 2026-12-18 05:56:15 UTC+08:00

### 限制 Windows 链接输出失败的重试范围

桌面构建先后在 rust-lld 写 build/frontboard 和 lld-link 写 build/pointer.exe 时收到 Permission denied。目标文件当时消失，两条命令独立重跑都成功。只在 Zig 或 tests/ld64.py 报出这两种明确的链接器输出写入错误时等待 500 毫秒后重试，最多两次。包管理和测试程序不参与重试。

用临时脚本向实际的 Invoke-BuildTool 注入四组退出状态和标准错误，验证首次失败后成功、连续两次失败后成功、持续失败第三次停止和未定义符号立即失败。

## 2026-12-18 05:58:31 UTC+08:00

### 用 ioswine 的信任请求和回包接通 iOS 27.3 私有 CA 的 HTTPS

原版 NetProbe 在 CA、默认根和错误名称三种情况下都报 -26276。跟踪 24C69 的 libxpc，发现 com.apple.trustd 使用 w00t 双端口握手。沿用已有的端口转移、引用释放和回复队列，按 ioswine 6abc931e 的 ipc.c 增加这个连接入口。移植 NetProbe 的 trust_request 解码器和 trust-reply DER 字典布局，兼容 27.3 新增的两项 KeySize 限制。合成报文覆盖截断、超限、重复键、策略变体和失败后清空。临时诊断仅使用本机生成的公开测试证书，未保留抓包逻辑或密钥。

用 Windows CryptoAPI 的内存证书库按请求独立构建链。只允许应用显式指定的独占根，禁用证书下载和自动根更新。逐张核对返回链的 DER 来源、有效期、CA 限制、签名算法和密钥长度，验证叶的服务端用途和精确 DNS 或 IP 备用名称。只在链和 SSL 策略都通过后返回可信。新的请求和应用重启不会继承锚点。不改 Windows 信任库，不运行 Apple trustd，不提供公开信任库、CT 和完整的吊销及黑灰名单策略。未知操作或不支持的策略不予信任。

Windows x64 的原版 ioswine NetProbe 现在对匹配根返回成功，缺失签发者报 -25318，错误名称报 -67602。iOS 27.3 的 Security.framework 在过期时间报 -67818。7 组 TLS 测试全部通过，涵盖同名异钥、仅客户端用途、无 SAN、自签叶、错误根、三层链和安装后重启。URLSession 对 localhost 和 127.0.0.1 的临时 CA 都完成 TLS 1.3、HTTP 200 和 JSON 核对，默认策略仍拒绝同一证书。没有请求公网服务。用真实 Aidoku v0.9-4 验证新安装、切换标签和重启保留设置，没有验证联网书源。

在独立构建目录运行 ./build.ps1 -Test -Arm64 -Library 成功。无固件 Python 测试通过 113 项，8 项需要固件的网络测试在带固件的 19 组网络测试中全部通过。另通过 42 项系统框架回归、7 项框架及持久化检查、最小化还原和关窗。独立窗口站不可用，Win32 剪贴板实测跳过，内存和快捷键测试通过。WSM 通过 2 项 Rust 和 13 项 Mach-O 双后端对照。主工作区生成 x64 和 ARM64 桌面应用库，校验离线包 33 个文件的 CRC、许可、二进制哈希，解压后 x64 通过 10 项执行检查和 11 项网络检查。Windows ARM64 仅交叉编译和 PE 检查，未在真机运行。

## 2026-12-18 06:13:11 UTC+08:00

修复 ARM64e 系统库把签名的 pthread 和工作队列入口交给内核后，模拟器直接跳到带签名地址导致客体退出的问题。复用已有指针认证实现，按 C 函数的 IA 密钥和零修饰值认证，再保存实际入口。普通 ARM64 仍走原路径。

复用 pthread、dispatch 原测试源码，用 Zig Clang 显式生成带 PAC 的回调，检查对象的架构后补回当前 rust-lld 遗漏的可执行文件子类型。旧宿主两例退出码均为 125。Windows x64 新宿主在 iOS 27.3 24C69 下两例都通过，覆盖 42 个 pthread 及工作队列。已接入带系统目录的构建测试。

## 2026-12-18 06:19:09 UTC+08:00

让桌面应用库能按一次启动显式授权已有的 TCP 客户端模式。复用 LibraryClient 和 tools/ipa.py 的参数，默认离线，切换应用、取消选择或启动时清空本次授权，正在运行的应用禁用勾选。快捷方式、配置文件及更新后的应用都不保存该值。中英文提示标明涵盖局域网和公网。

分别发布 x64 和 ARM64 应用库。在 Windows x64 用 tests/library-network.cs 启动隐藏的 WPF 窗口和本地命令替身，核对两种语言与两个窗口尺寸、双击、再次启动、运行期间切换选择、失败后清除及快捷方式默认参数。另查看中文界面布局。未在 Windows ARM64 真机执行。

## 2026-12-18 06:25:25 UTC+08:00

接通 iOS 27.3 24C69 原版 trustd 和系统信任根。复用 ioswine 6abc931e 的 NetProbe、trust-bridge、CPX 解析和 launchd 握手，以及 iDroid 的 Mach 接口与已有固件提取工具。按 tools/firmware/trust.paths 从同一份 iPhone14,7 固件补齐守护程序、服务配置与 Certificates.bundle。复提取逐文件比对通过，本地摘要和索引检查覆盖 389 个包内文件、329 个证书文件，其中 152 个列为系统根。固件、证书、下载缓存和应用包未提交。测试使用 .cache/trust-launch-24C69，原 .cache/sysroot 仍保留精简配置。

应用首次提交支持的 SSL 服务端评估时，在独立线程和 Unicorn 实例中按需启动系统目录里的 trustd。各应用独享服务、内存、端口和密钥。服务不继承应用的网络、环境和数据目录，且只读访问系统资源。将固件中随附的有效性数据库映射到服务期望的路径，保留打开文件的来宾名称以便 SQLite 查询。只转交通过校验的内联请求及应答，分离两端的 Mach 身份，支持服务注册、收取连接、MIG 3240 查询及一次性回复权。修复发送权在请求之间丢失导致收端提早收到无发送者通知的问题。验证时检查运行限额和窗口关闭，单次最多等待 30 秒。超时、服务损坏或失去通信端口均关闭通道。仅系统目录缺少 trustd 时沿用显式私有 CA 路径。禁止系统和应用数据目录互相包含。

Windows x64 实测未经源码修改的 ioswine NetProbe，先直接运行，再制成 IPA 安装到临时应用库并通过 tools/ipa.py run 启动。明确允许本次联网后由客体 URLSession 对 jsonplaceholder.typicode.com/todos/1 发出 GET，返回 HTTP 200，83 字节全部一致。直接运行跟踪确认复用同一服务连续三次评估，系统锚点和静态数据库打开成功，未回退宿主。离线 SecTrust 回放四例都符合预期，错误名称、缺中间证书、过期分别返回 -67602、-25318、-67818。另用 Python 3.13 的正常 HTTPS 校验重新采集一次公开证书，离线重放也通过。

两个系统目录各通过 7 项本地 TLS 测试和 2 项隔离检查。损坏服务拒绝原可通过的 CA 并返回 -4。双栈竞速只允许 localhost 在 IPv4 和 IPv6 各出现一次 ClientHello，正例要求仅协商一次 TLS 1.3。另通过 19 项网络、42 项固件、2 项 ARM64e 线程、框架加载、持久化、偏好、SQLite、场景生命周期和真实 Aidoku v0.9-4 书库与设置重启测试。WSM 两项 Rust 和 13 个 Mach-O 对照通过。

执行 ./build.ps1 -Test -Arm64 -Library 成功，重新打包并解压验证桌面离线测试包，核对 CRC、构建文件哈希和 Unicorn 许可证。当前 x64 机器未执行 Windows ARM64，独立窗口站不可用，真实系统剪贴板项跳过。信任评估暂时暂停应用协作调度，只处理受支持的内联服务端策略，尚未验证实时吊销、证书透明度、通用服务 IPC、联网书源或 macOS 应用。

## 2026-12-18 06:37:31 UTC+08:00

为真实应用的书源配置补齐按顺序输入、提交和等待的无窗口操作。tools/ipa.py 和宿主共用输入顺序，保留已有 Python 启动参数调用方式。文本可以多次输入，支持文本之后点按、滑动或等待。连续编辑快捷键仍一起入队，同一启动内跨帧共用私有剪贴板。

Windows x64 完成双架构构建、离线回归和解包复测。ioswine EditProbe 实测先后输入 Man 和 go，剪切后等待一帧再粘贴，最后点到输入框外，验证所有编辑回调及最终内容。另通过原有文本和中英文混合输入测试。在同一输入框内反复点按会使 UIKit 尝试连接系统粘贴板服务，服务尚未实现，自动化测试只使用局部剪贴板。

## 2026-12-18 06:42:22 UTC+08:00

- 修复同一任务内 mach_vm_remap(copy=false) 对可写数据页返回 46 的问题。按客体页复用共享后备存储，先保存源数据再覆盖目标，分别管理权限和释放。文件映射从中间页开始时保留真实偏移。
- 新增客体双向写入、保护及释放回归，原宿主退出 19，修复后退出 0。Windows x64 构建及回归通过，ARM64 交叉构建和两套桌面包检查通过，未在 ARM64 真机运行。
- 用本机回环书源验证原版 Aidoku，1 MiB 共享重映射已成功，能打开第 1 章并显示页码 1/3。此时正文图片请求仍未发出，继续排查。

## 2026-12-18 06:51:23 UTC+08:00

- 从原版 Aidoku 安装外部 .aix 书源后停止响应的问题，定位到读空 NECP 通知后 EV_ENABLE 遗留最小时间戳。Windows 的 sleep_until 计算时间差时可能溢出，原本应在几毫秒后唤醒的主线程陷入长时间等待。
- NECP 通知不需要宿主定时轮询。套接字、目录监听在启用时从当前时刻采样，调度器在采样后重新读取唤醒时间，跳过已经到期的休眠。
- 扩展 iDroid 风格 ARM64 客体测试，读空通知并重启监听后等待 50 毫秒 Mach 定时器。旧宿主两次超过外部超时，修复版本连续通过三次，正式 x64 构建的 Network.test_network_policy 通过。重开安装好的 WebAssembly 书源已收到书目和封面请求。

## 2026-12-18 06:57:45 UTC+08:00

- 原版 Aidoku 的图片请求会先向一个空白 WKWebView 查询 navigator.userAgent。参考 ioswine 的客体安装方式，只对空闲空白视图的这一条查询提供异步主队列回调，保留其他脚本和已打开页面的原有路径。
- 优先使用应用指定值和 WKWebView 当前值，再调用已经由系统载入的 WebKitLegacy 获取 WebCore 标准值。系统无法提供时按 WebKit 的进程终止错误回调，由应用决定后续行为。仅错误回调也能读取章节，但实测一次打开会重复请求 29 次，故优先复用系统生成器。未实现网页加载、通用脚本引擎或 WebContent 服务。
- 用 ioswine 的场景清单及 UIKit 声明构建独立 ARM64 测试，核对默认值非空、自定义值不变、异步顺序和主线程。Windows x64 上 iOS 27.3 (24C69) 两种查询均得到有效值。原版应用不修改，WebKit 未载入时无需链接该框架。

## 2026-12-18 07:01:50 UTC+08:00

- 复查 43 个既有固件用例时，交错编辑用例因 UIKit 偶发输出 PBErrorDomain Code=7 失败。客体缺少通用剪贴板守护进程，剪切后等待并切换焦点时，系统可能尝试另存内容。只在这个编辑流程允许该完整诊断，其他输出和非零退出仍报错，不修改应用日志和运行时行为。
- 保留编辑代理对完整输入、剪切和粘贴结果的断言。交错编辑、普通编辑、混合文本和场景控件四项复测通过。另测未知诊断和非零状态仍被拒绝。新增 WebKit 用例和两个滑动用例通过，带系统目录的 19 个网络用例全部通过。

## 2026-12-18 07:04:27 UTC+08:00

- 在 Windows x64 和 iOS 27.3（24C69）用原版 Aidoku v0.9-4 完成两条本机 HTTP 阅读测试。复用原有临时安装、IPA 摘要校验、SQLite 完整性检查和 UIKit 图片生成，逐页比对缓存原始字节，并将第一屏正文与等比例缩放的原图逐像素比对。默认网络权限未变，测试只启用回环。
- 依据 Aidoku ceee58b 的内置 Suwayomi 接口实现本机书源，应用在设置页输入临时端口后获取书目、封面、章节和三页图片。最终测试通过，耗时约 372 秒。移除未使用的跟踪接口后另测六种 GraphQL 请求、图片及错误输入。
- 复用官方 aidoku-rs ae6485e3 的 Rust 示例及开发包，锁定依赖并保留 MIT 许可证。应用在界面安装 .aix，核对 main.wasm 后重启，由模块请求书目、章节和两页图片。最终测试通过，耗时约 476 秒。另一次重启滑动到第二页，画面与第二张图片一致，服务器没有收到重复的图片请求。
- 双架构桌面程序和应用库已构建，x64 回归与 33 文件离线包解压核验通过。复测 WSM 的两项 Rust 测试和 13 项双后端对照，均通过。本轮未验证公网漫画站点、网页登录、账号同步、Windows ARM64 实机或 macOS 应用。仓库不包含 IPA、固件或生成的书源包。

## 2026-12-18 07:14:24 UTC+08:00

- 从 Aidoku 章节显示时的系统调用记录定位到 230 页位图降低最大权限。旧路径逐页调用 Unicorn，每次拆分后重复复制剩余区域。沿用既有驻留区间遍历，在降低最大权限时按原权限拆分连续区间，整段预检后统一收窄，跳过未驻留页。
- 增加 230 页两端未对齐、混合读写、仅写、无访问权限的客体回归，以及多次重新映射后跨页执行同一组 256 个函数的取指回归。新旧宿主对照和修订后的 Mach VM、共享映射用例通过。
- 本机 x64 独立宿主进程各执行 5 次，230 页用例中位墙钟耗时从 623 ms 降到 43 ms，混合小范围用例约 41 ms。这里包含启动和退出时间，不能直接当作应用翻页耗时。

## 2026-12-18 07:25:25 UTC+08:00

用原版 Aidoku v0.9-4 切换标签时，x64 宿主反复在认证运算与查找代码所属内存块上消耗 CPU。保留 Unicorn 2.1.4 的翻译、权限和认证流程，在临时 Git 索引给两种 Windows 架构应用同一份补丁。普通 RAM 取指沿用 TLB 内已有的偏移，PAC 的四位旋转和行混合改为整字并行计算。构建签名包含补丁，升级时不会复用旧静态库。

新增 tests/unicorn_pauth.py 直接从构建锁定版本提取修改前后的函数，用 262144 组单行输入、65536 次完整计算逐一比对，全部一致。扩展 remap 测试覆盖间隔 256 页的交替入口、非零偏移、跨页和同址替换。两版宿主都通过，iOS 27.3 上实际跑通 pthread 和 dispatch。PowerShell 7 执行 ./build.ps1 -Test -Arm64 -Library 成功，常规 Python 组 33、19、30、10、6、28 项均已通过，其中原先跳过的 8 项用本机系统目录补跑。系统剪贴板独立窗口站不可用，错误 183。重新打包的离线验证包共 33 个文件，解压后 x64 十项执行检查通过，ARM64 仅交叉编译和文件检查。重建 WSM 后 2 项 Rust 测试及 13 项双后端对照通过。

新增 tests/aidoku_benchmark.py 比对临时新库下启动与切换标签。390×844 无窗口，按轮次交换两个宿主的执行顺序，另有测试并行。55c4688 的首帧耗时为 45.852、44.193、40.656 秒。本次构建为 35.573、32.723、37.717 秒。包含前次页面保护改动后中位数缩短约 19.5%，六次像素完全相同。计时从启动宿主开始，不清空系统文件缓存。

## 2026-12-18 07:27:01 UTC+08:00

复用 ioswine 的触摸时间阈值和操作后补帧思路，减少客体主线程执行整屏截图时对输入的阻塞。仅宿主创建交互窗口且装载 UIKit 桥时注入 IUWP_INTERACTIVE，禁止 --guest-env 冒充。按下立即投递给 UIKit，短按等抬起再抓帧，持续按住超过 300 毫秒仍能显示按压状态。松开或有效键入后依次安排两次补帧，再恢复原来的空闲周期。借用滚动时钟合并减速中的变化，每次补帧最多额外延迟 500 毫秒，进入后台清除补帧。无窗口脚本沿用原节奏。

在独立不可见的 Windows 桌面运行原版 SceneLifecycleProbe 和 EditProbe，两项测试通过。短按期间没有插入截图，补帧两次后恢复空闲采样。还原窗口后按住鼠标能在松开前收到帧，重新打开保留 C 页。Win32 会把连续字符合并到一次编辑中，测试先等 Mango 上屏，再发送 UTF-16 表情和退格，UIKit 实际回调的长度为 5、7、5，最终文本匹配。另跑 WebKit 标识、滚动分页、页面控制器、TapLamp、交错编辑、按钮拖动共六项固件回归，均通过。

原版 Aidoku v0.9-4 的 test_close_window_cbz 完成三次独立启动，耗时 376 秒。真实窗口打开三页样本，右拖翻页后直接关窗，重新启动时数据库和正文像素确认恢复第 2 页。正式构建的 TapLamp 点亮和 Aidoku 三次切换标签后的 PNG 均与旧版完全一致。新增计时脚本的 --tabs 模式也已复测，最终 RGB 一致。

## 2026-12-18 07:40:27 UTC+08:00

引入 ioswine 的 PhotoPickerProbe 作为 Windows 选图对照，固定 6abc931e 修订。复用仓库现有 TapLamp 的头文件、链接桩以及 EditProbe 的 Foundation 桩。五个新输入保留原始字节和 MIT 来源说明，构建时逐一核对 SHA-256。检查客体 Mach-O 依赖，原版应用只调用系统 UIKit、PhotosUI 和 Foundation 等接口，不依赖宿主专用符号。

PowerShell 7 运行 tests/taplamp.py，六个原版探针均成功生成 IPA。Windows x64、iOS 27.3 上全新安装 PhotoPickerProbe，首帧 360×780，顶部蓝色 PhotosUI 按钮、底部黑色 UIImagePicker 按钮。样本 pixel.inc 提供 69 字节的 1×1 PNG，可用来核对单张选择的完整字节和关闭选择器后的异步读取。

## 2026-12-18 07:43:23 UTC+08:00

接通 Windows 单张选图。复用 ioswine 的 photos_wiring.h 和 photos_bridge.c，沿用现有 UIKit 窗口、真实选择器对象、应用委托、Windows 文件对话框和每次请求单独的 Inbox 副本。新增 IUWP_PICK_PHOTO 区分照片与普通文档，保持 56 字节消息布局。在创建目录前用源文件同一只读句柄核对扩展名以外的大小和 PNG 或 JPEG 文件头，最大 64 MiB。客体检查路径与长度，用 UIImage 读取。PHPickerResult 的进程内 NSItemProvider 保留原图数据，可在界面关闭后加载。旧接口给委托传递 UIImage 和副本 URL。图库以外的来源保留 UIKit 处理，未提供相机、视频、编辑、批量选择或图库服务。

实测 UIImagePickerController 的延迟呈现会让下一次脚本点击过早到达。新增按顺序等待第 N 次回复的 --wait-picker，保留只允许脚本提供一份文件的规则。跟踪记录仅标记请求完成，不包含文件名。另从 iOS 27.3 实际读取到默认 minimumSelectionLimit 为 NSIntegerMax，按 NSNotFound 处理，明确最低数量大于一的配置仍拒绝。

Windows 10 x64、iOS 27.3 上，四项选图和两项文档回归通过。原版 PhotoPickerProbe 重开后回调对象及次数正确，PhotosUI 关闭后取回 69 个原始字节，旧接口取回 1×1 的 JPEG 和 PNG。取消及文件头不符不会写入应用。独立桌面的 tests/window_picker.py 两项通过，正式宿主保留前台条件，后台点选返回取消。独立程序调用同一个 DocumentDialog 和 stageDocument，实际选择中文文件名、核对副本并再次取消。尚未在用户可见的前台窗口完成整条链路验证。

PowerShell 7 下 ./build.ps1 -Test -Arm64 -Library 成功。常规 Python 测试组 33、19、31、10、6、28 项通过，包含补跑带本地系统目录的 19 项网络测试。系统剪贴板因私有窗口站不可用跳过（183）。重新生成 33 项离线包并核对 CRC。Aidoku v0.9-4 首帧 RGB 与前次一致，窗口生命周期和输入两项通过，WSM 重建的两项 Rust 检查与 13 项双后端对照通过。ARM64 仅交叉构建和文件检查。

## 2026-12-18 07:55:01 UTC+08:00

- 直接沿用 ioswine 的 DialogProbe、ModalProbe（6abc931e），校验 main.m、Info.plist 哈希，沿用 TapLamp 共享声明与导入桩。保留应用原有的动作、颜色和转场计时，避免专门为运行库重写探针。
- Windows x64 上已构建八个 IPA。用本机 iOS 27.3 用户态实测，原版弹窗缺少底色，模态页会跳到终点。将两者作为后续渲染修复的基线。

## 2026-12-18 07:55:20 UTC+08:00

- Win32 的 WM_PAINT 与 WM_PRINTCLIENT 共享客户区绘制路径，输出完整窗口时保护调用方的 DC 状态。独立桌面测试按 PID 和窗口类定位测试窗口，使用 PrintWindow 读取本进程启动的客户区，避免依赖前台屏幕。
- Windows x64 实测三项窗口回归通过。把 TapLamp 客户区从 320×480 改到 480×480，确认左右各 80 像素黑边，点黑边无效，点中间只触发一次切换。系统缩放为 100%，高 DPI 尚待实机验证。

## 2026-12-18 08:05:57 UTC+08:00

沿用 ioswine 的 ca_layer_capture.c 对模型图层进行有界检查。只有大面积动画且图层都沿用 CALayer 复制方法时才向 QuartzCore 请求 presentationLayer。把首次绘制让给下一次主循环，避免一次 CPU 绘制耗尽短转场。仅在桌面输入后的短采样期内插入动画帧。尺寸适合时暂时按一半宽高绘制，保持视口比例和鼠标捕获，停稳或超时后恢复原分辨率。命令行抓帧沿用原路径。

复用 snapshot.c 的纯色背景思路，在 UIAlertController 已有的空白圆角背景上临时补色，绘制后恢复，通过 UIKit 的按钮执行选择。该路径依赖 iOS 27.3 的背景视图类，尚未还原模糊效果。用原版 DialogProbe 逐项检查两种弹窗的标题、背景、Apply 和 Cancel，核对屏幕颜色与四次应用回调。用 ModalProbe 和上游 sheet_motion.py 的三列取样规则测量边缘，要求每个方向有一帧落在总行程的 10% 至 90% 之间。并发负载下早期版本全屏关闭曾从第 12 行跳到 708 行。调整首帧后两轮通过，第二轮面板开合捕获第 253、255 行，全屏开合捕获第 426、137 行。未测试通用远程合成或稳定帧率。

Windows x64 实测五项窗口、四项固件和带 sysroot 的 19 项网络检查通过。原版 Aidoku 首帧 RGB 摘要仍为 2aa48373ea2ce1b3。WSM 实验后端和 Unicorn 的 12 个普通程序加 1 个 COW 样本对照一致，默认执行器不变。PowerShell 7 复跑 ./build.ps1 -Test -Arm64 -Library 并生成离线验证包，重新链接的桥与实测版本 SHA-256 相同。私有窗口站不可用，跳过系统剪贴板实机项。Windows ARM64 完成交叉编译与 PE 检查，尚无真机结果。

## 2026-12-18 08:06:55 UTC+08:00

把原版 Aidoku v0.9-4 的添加书源面板纳入可选窗口回归。复用关窗续读测试的窗口启动逻辑、标签颜色识别和 SQLite 只读检查。在独立桌面安装到临时库，用鼠标打开 Browse，点加号，核对 Import Source 和四个内建 GET 按钮，关闭面板后逐像素对照原 Browse，继续点击 Settings。测试不安装书源，不使用个人应用库。

在 Windows x64、iOS 27.3 上执行 Aidoku.test_window_source_sheet，用时 103.799 秒，关窗后两份 SQLite 数据库均通过 quick_check 和 WAL 检查。两次独立启动得到相同的添加书源截图，文件为 build/aidoku-check-add-source.png。本次实际应用只捕获到开合前后的稳定画面，转场中间帧仅在 ModalProbe 中确认。另把离线验证包解压到临时目录，核对 33 个条目的 CRC 并以 python -I -S tests/arm64.py 在 x64 完成独立运行。

## 2026-12-18 08:33:32 UTC+08:00

把 Unicorn 的进程级指针认证助手抽到 src/unicorn_auth.hpp，让加载器和实验翻译器使用相同的密钥、ABI 开关与地址位数。补齐 PACGA。早期实验中频繁变更 uc_emu_start 的停止地址会让短代码块反复失效，UIKit 启动期间出现异常。改为九个固定指令槽，各自以独立 CPU 的 SVC 退出并检查异常种类。将两个宿主通用的 Darwin 系统调用追踪移入 Process，并让已经预留的媒体页在第一次可读缺页时加载。

在 tests/arm64.py 加入同一段自编译 PACIBSP 和 RETAB 的正反例，完整地址必须返回 56，翻转签名的一位必须被拒绝。两种 x64 翻译宿主都通过三种链式修复与上述正反例。PowerShell 7 运行 ./build.ps1 -Test -Arm64 -Library 成功，默认宿主另用本机 iOS 27.3 系统目录补跑 19 项网络测试全部通过。重新生成 build/iUWP-desktop-check.zip。Windows ARM64 只做了交叉构建和 PE 检查，未在真机执行。

## 2026-12-18 08:41:27 UTC+08:00

把 WSM 实验宿主从独立 Mach-O 直接执行扩展到真实 dyld、按需共享缓存、UIKit 与 Win32 窗口。复用 WSM 的 VmSpace、DynarmicCpu、时钟与现有 iUWP 命令行、Process、窗口、IPA 安装器。保留固定版本源码和哈希，适配只作用在缓存。用本机归档在独立目录先后执行首次和重复准备，六份关键文件与实测构建一致。引入 Windows 借用视图处理共享文件和 Mach 别名，Mach-O 完整文件页继续写时复制。补上线程上下文、独占状态、指令预算和间接分支轮转。LSE 首次访问冷页时保留原 PC 和输入寄存器，避免错误消费一次原子操作。单 CPU 内串行实现 CASP，跨进程原子性没有保证。

缺失的指针认证通过共用签名器执行，保留来宾实际指令字节。原版 Aidoku 能显示首帧后，首次切换标签遇到缺失的半精度 FCMGT。为寄存器型浮点与 SIMD 指令接入单独的 Unicorn 单步执行，按需传递向量和条件标志，增加离线 FP16 正反比较。将翻译缓存从 64 MiB 调整为预留 512 MiB，按需提交。切换前后的构建还包含其他改动，未单独归因性能收益。

Windows 10 x64 和 iOS 27.3 实测。6 项 Rust、33 项运行时、19 项网络、2 项 arm64e 线程及 Win32 窗口缩放与黑边命中测试通过。双后端核对 16 个直接执行场景、三种中断、认证调用与返回、FP16、7 个系统程序和 TapLamp 点击回调与 360×780 RGB。系统网络测试最初缺少唤醒追踪，补齐后复测通过。默认离线包解压后 33 项 CRC 正常，在 x64 以 Python 隔离模式运行通过。

原版 Aidoku v0.9-4 在临时应用库执行三次标签切换，额外采集每次写出的 BMP，去除重复帧后用 tests/aidoku.py 现有颜色规则核对选中项 0、3、1、0，四个 390×844 状态两端 RGB 全部逐字节相同。本次有其他测试同时运行，Unicorn 首帧 33.481 秒、总计 85.450 秒，WSM 首帧 76.553 秒、总计 222.829 秒。默认仍用 Unicorn，WSM 仅在 Windows x64 通过 --host 单次选用。Windows ARM64 未实机验证，未将固件、IPA、缓存或截图提交到仓库。

## 2026-12-18 08:54:59 UTC+08:00

让运行在独立来宾 CPU 上的 iOS trustd 异步回复。原来 Mach 发送会同步等待证书评估结束，同一应用的其他线程无法运行。沿用 ioswine 的 op 8 请求解析与 XPC 封包、iDroid 的 Mach 消息布局和项目已有的等待队列。改为应用提交后即可继续执行，只有等回复的线程挂起。每个应用保留一个按需启动的 trustd，服务仍按先后次序处理。最多容纳 16 份未取回的请求，沿用 30 秒期限，包含排队时间。应用侧预留单次发送权和回包容量，服务侧看不到应用的端口名。端口销毁丢弃对应回复，服务中止或过期时返回错误，禁止把迟到的结果误传给后续请求。Unicorn 和 WSM 共用空闲等待逻辑，服务完成后由条件变量唤醒宿主。

复用 ioswine 的合成证书消息样本，新增离线 Mach 测试，核对端口状态、两份请求、第一份回包到达前销毁目标、第二份只唤醒原线程一次，以及服务关闭后的失败回复。通道层另测了饱和、跨 PID、乱序、超时、取消和重新入队，连续 50 次通过。实际 iOS 27.3 的 Security.framework 用两个线程向同一个 trustd 评估相同证书的正确和错误主机名，验证两个不同端口均先提交、再分别收到正确回复。默认宿主与 WSM 均通过 5 个离线公有链用例，加严端口配对断言后两端再次通过并发用例。默认宿主另通过 9 项 TLS 和 19 项带系统目录的网络回归。证书链使用本地缓存，未改动 Windows 证书库。

在 Windows 10 x64 上运行 PowerShell 7。一次构建和 WSM 同时读写同一组 Mach-O 样本，出现访问被拒绝和文件截断错误。错开后两个后端各自 33 项运行时回归全部通过，./build.ps1 -Test -Arm64 -Library 成功。重新打包双架构离线检查，解压复核 33 个条目的 CRC 和三个宿主二进制，在 x64 以隔离 Python 执行。Windows ARM64 完成交叉编译与 PE 检查，待真机验证。私有窗口站不可用，跳过系统剪贴板读写。异步跨客体投递目前限于应用自己的 trustd 服务，其他来宾进程的通用端口转移仍待实现。

## 2026-12-18 09:07:03 UTC+08:00

在 Windows 10 x64 上用 PowerShell 7 构建 ioswine 6abc931e 原版 NamedListenerProbe。旧宿主复现 NSCocoaErrorDomain 4099，监听器没有接到请求。参考上游 launchd.c、ipc.c 和 launchd_listener_test.c，复用原有 CPX@ 解析器、iDroid Mach 描述符及端口队列。Foundation 现在可在同一个来宾进程内按名称登记和查找服务。应用可自选名称，最多 64 个，每个最长 127 字节，保留 Apple 和宿主显示服务名。trustd 仍只接受自己的登记。首次领取接收权后才发布，后续转交时保留排队消息。连接记录端口身份，同名重新登记不会复用旧连接。修正普通排队消息持有目标发送权时 NO_SENDERS 提前送达的问题。

新增端口回归，覆盖回包过小、丢弃、重复登记、在途转交、过期查找、MIG 3240 校验和同名重登。将通知顺序测试加入双架构离线包。两个上游应用共用离线构建脚本，NamedListenerProbe 通过前缀头消除上游 NSDate 声明冲突，保留原始文件。合并构建脚本前后两个 Mach-O 的 SHA-256 分别一致。NetProbe 离线安装通过，未执行公网请求。

./build.ps1 -Test -Arm64 -Library、tools/wsm/build.ps1 通过。Windows x64 上 Unicorn 和 WSM/Dynarmic 均用 iOS 27.3 原版 Foundation 收到一次委托和一次服务调用，客户端、服务端和回包的随机数一致。两端各通过 5 项离线 trustd 测试，默认宿主通过带系统目录的 19 项网络测试。双后端复测通知、Foundation、线程和 TapLamp，按钮回调与 360×780 RGB 一致。重新打包并解压检查 CRC，在 x64 跑通离线验证及 11 项免固件网络测试。ARM64 仅交叉编译并检查 PE。私有窗口站不可用，系统剪贴板往返跳过。通用跨进程 XPC 发现与服务启动尚未实现。

## 2026-12-18 09:19:47 UTC+08:00

给桌面 UIKit 应用增加单次启用的进程内 UIPasteboard。复用 ioswine 6abc931e 的 guest/pasteboard/provider.m、SDK 之外的声明和链接桩，并按上游 PasteboardProbe 的进程内监听器及 pasted.m 的类型检查实现本地服务。应用只在自己进程中登记 com.apple.pasteboard.pasted。Foundation 通过命名 XPC 找到服务，再通过匿名端口按需取数据。保存端和数据提供方都要求同一来宾 PID。保留一份通用板和最多 16 个命名板，仅支持单项纯文本或清空，拒绝外部文件、URL 表示、富文本、图片及超过 256 KiB 的回包。当前仅实测短文本。没有接入外部剪贴板服务或同步内容到 Windows。

将 iUWPPasteboard.dylib 单独签名。宿主逐个验证本次挂载的运行库，使用来宾 dyld 加载。默认不挂载新服务，应用库中勾选「仅本次启动使用应用内剪贴板」或用 --local-pasteboard 开启。可和允许联网同时使用，切换应用、启动或失败后自动清除勾选，桌面快捷方式保持原样。命令行也可不带窗口单独加载剪贴板库来验证原版客户端。宿主直接执行自带服务的测试时仅开放这一个名称。Windows 键盘快捷键和原有访问限制不变。

PowerShell 7 在 Windows 10 x64 运行 ./build.ps1 -Test -Arm64 -Library 和 WSM 构建均成功。iOS 27.3 上 Unicorn 和 WSM/Dynarmic 同时验证了三条路径。上游自带服务在未启用时返回 1102，开启后通用板和命名板均经过 provider 回调、匹配文本、推进修改计数并完成命名板删除。独立原版客户端通过 iUWP 的新服务完成查询、创建、写入、读回及删除。第三个用例用应用库把同一份 IPA 连续启动两次，每次均从空板开始，中文、换行、表情和替换文本一致。

EditProbe 同时加载显示和剪贴板运行库，交替输入、剪切、粘贴、切换焦点后没有出现服务不可用警告。两个后端及默认关闭模式的最终 PNG SHA-256 一致。默认宿主另通过密码框和只读控件快捷键、损坏签名及缺少服务文件检查。dotnet run --file tests/library-network.cs --artifacts-path .cache/library-ui 通过，检查了两种语言、最小和默认尺寸、自动清除和启动参数，另用离屏渲染复核界面。重新生成 34 项验证包，解压校验 CRC、核对三个宿主和启动脚本并通过 x64 离线测试。Windows ARM64 仅交叉编译及 PE 检查。私有窗口站不可用，系统剪贴板读写仍未实测。

## 2026-12-18 09:28:40 UTC+08:00

启用应用内剪贴板后可明确按 Ctrl+Shift+C 将当前来宾通用板导出到 Windows，按 Ctrl+Shift+V 将 Windows 文字导入通用板。普通快捷键保留文本控件的权限限制。复用 ioswine 的键盘、UIPasteboard 声明、原来的 Win32 UTF-16 转换和单次 Mach 消息，未增加后台同步。新操作无需文本控件焦点，只处理通用板。限定前台会话、剪贴板版本、传输方向和已发布的服务端口实例，下一次显示请求消耗或取消授权。补了中英文提示。无窗口脚本使用 export-pasteboard 和 import-pasteboard，复用进程内临时剪贴板。

Windows 10 x64、PowerShell 7 下 ./build.ps1 -Test -Arm64 -Library、tools/wsm/build.ps1、应用库两种语言及启动参数检查通过。复用 ioswine EditProbe 的声明和 ControlProbe 场景建立按钮测试。Unicorn 和 WSM/Dynarmic 用 iOS 27.3 的真实 UIPasteboard 验证导出后覆盖、显式导入、完整 UTF-16 恢复、计数递增与绿色画面。省略导入时保持覆盖值，计数不变，画面变黑。未开启服务时两个脚本按键均被拒绝。默认宿主另通过选区复制和板间传输交替操作、密码框、只读控件及原始编辑回归。单元测试覆盖授权失效、方向、重放和服务替换。独立非交互窗口站无法新建，错误 183，系统剪贴板实测跳过，未打开用户剪贴板。ARM64 仅交叉构建和 PE 检查。

长文本另测到 4096 个汉字读回通过，8192 个汉字触发未实现的 Mach 内存条目请求 4817，下一步补充大数据传输。

## 2026-12-18 09:42:32 UTC+08:00

修复应用内剪贴板的长文本读回。iOS 27.3 上 8192 个汉字原先触发 4817 并返回 MIG_BAD_ID。对照 iDroid kernel/mig.cpp、ioswine 6abc931e 的 libsystem_kernel/src/vm.c 和 XNU mach_vm.defs，按实际 libdispatch、libxpc 请求处理 MAP_MEM_VM_COPY 的 4817、同布局的 3825 与 mach_vm_map 4811。复用已有页表、内存限额和 Mach 消息队列，只复制来宾有权读取的请求范围，16 KiB 页尾补零。每个进程最多保留 256 个条目、64 MiB 数据。可见发送权和队列引用分别计数。接收者每次映射获得独立的私有副本，已有映射在发送权耗尽后仍有效。尚不支持父条目、共享可写条目和跨进程转交。

新增无需固件的 mementry 客体，验证源地址释放、COPY_SEND 和 MOVE_SEND、重复移动失败回滚、短缓冲接收的保留与丢弃、只读限制和偏移边界。两轮各排满 256 个条目再销毁队列，另做 260 轮未读创建回复释放。纳入运行时测试、WSM 对照和双架构离线包。Windows 10 x64、PowerShell 7 下 ./build.ps1 -Test -Arm64 -Library、WSM 构建及六个 Rust 测试通过。补充队列压力用例后单独以 -Werror 重编客体，复跑 34 项运行时测试、双后端对照，重新打包并从解压目录检查 CRC、宿主架构和 x64 离线执行。另跑系统目录下 19 项网络检查及命名 XPC 测试通过，TapLamp 按钮回调与完整 RGB 画面一致。

Unicorn 与 WSM/Dynarmic 在 iOS 27.3 上均通过命名板及通用板的应用库重启测试。每次写入 192 KiB 中文和整 256 KiB ASCII 成功，多一个字节时修改计数增加而读不出数据，随后短文本替换成功。增大这一用例的指令预算，保持正式宿主默认值。按钮测试用含 8192 个汉字、换行、组合字符和表情的字符串复测显式传递和省略导入的对照组。默认宿主另通过 EditProbe 两项编辑及手动传递检查。Windows 快捷键仍限 16384 个 UTF-16 码元。无窗口检查只使用进程内临时剪贴板，独立窗口站不可用，真实系统剪贴板未测。Windows ARM64 仅交叉编译和 PE 检查。

## 2026-12-18 09:51:44 UTC+08:00

支持 UIKit 文档批量导入。沿用 ioswine DocumentPickerProbe、选择器呈现跟踪及 UIKit 委托路径，仅对明确启用 allowsMultipleSelection 的复制请求展示 Windows 多选框。新增独立消息接收最多 16 条来宾路径，保留单选和照片协议。重复 --pick-file 按参数顺序组成一次选择，截图与每个输入都检查同一文件和硬链接。拒绝多选或原地打开时返回一次取消，后续请求不能再用这组路径。

每组沿用 1 GiB 总上限。复制之前检查全部扩展名，按已有 NT 目录句柄逐层打开并固定所有源文件。每个目标使用独立随机目录，原名和顺序不变。所有目标确认成功后才提交，失败或中途取消时用原句柄删除部分副本，已设为只读的副本也回滚。单元测试覆盖 16 份同名文件、容量、扩展名、锁定、重解析点、取消和输出缓冲区大小。Windows 10 x64、PowerShell 7 下 ./build.ps1 -Test -Arm64 -Library 与 tools/wsm/build.ps1 均通过。Unicorn 和 WSM/Dynarmic 使用 iOS 27.3 实测两份同名中文文档按 Z、A 逆序读回各自的二进制内容，单选和原地打开均取消且无残留。默认后端另通过原版文档单选、取消和四项现代及旧版照片回归。独立 Win32 桌面真实文件对话框验证单选、多选、17 份超限和取消，正式窗口在后台拒绝请求。前台窗口与 UIKit 的完整交互仍需在可见桌面复测。ARM64 仅交叉编译及 PE 校验。

## 2026-12-18 09:57:08 UTC+08:00

接通 iOS 27.3 原版 libdispatch 普通文件监听。旧版 O_EVTONLY 打开成功，注册 EVFILT_VNODE 返回 ENOTSUP，应用等待写入通知超时。复用 iDroid 工作队列和原有目录采样，在 XNU f6217f89 的 bsd/sys/event.h、bsd/vfs/kpi_vfs.c、bsd/kern/ubc_subr.c 和 tests/kqueue_file_tests.c 基础上区分覆盖、增长、属性、链接数、改名和删除。应用自身的写入和截断按卷及文件 ID 立即匹配，避免 Windows 等到写入句柄关闭才更新时间戳。保留原句柄跟踪、只允许查询元数据、禁用时积累和重新启用后交付的行为。外部变化每 50 毫秒采样，可能合并多次变更。未保证映射写入通知。

Windows 10 x64 上 Unicorn 和 WSM/Dynarmic 均用真实 libdispatch 验证注册、同大小写入、追加、改名、删除及取消回调。独立 Mach-O 另验证持续打开的写入句柄、截断、原路径重建和注销。Windows 进程外部操作用例分别触发覆盖、追加、两次只读属性变更、两次硬链接数变更、改名和删除。默认宿主 35 项运行时回归通过，WSM 构建及离线对照通过。交叉编译的 ARM64 宿主通过 PE 检查，未上机。并行跑完整构建及 WSM 对照时 Zig 构建 mementry 阶段返回 AccessDenied，已有两个桌面架构的宿主已构建，下一批改动后串行复跑完整流程。

## 2026-12-18 10:12:53 UTC+08:00

扩展从 ioswine 6abc931e 引入的经典队列，让 kevent 和 kevent64 也能接收 EVFILT_VNODE。与 iDroid 工作队列共用进程内的文件变化记录，每份订阅独立保存事件位。按描述符代次清理失效订阅。默认断网时也允许本地 kqueue、poll 和 select，保留套接字和 NECP 原有开关。实验性原生宿主缺少挂起调度，允许即时查询，需要等待时明确返回 ENOTSUP。在 x64 上按原生宿主的编译选项测试了两条路径。

Aidoku 的 SQLite 和共享索引使用 0x71 和 0x79，两者都带 NOTE_REVOKE。查对 XNU f6217f89 的 bsd/vfs/vfs_vnops.c、vfs_syscalls.c 与 tests/kqueue_file_tests.c，接受组合掩码。常规删除、改名和关闭不代表撤销。当前挂载没有强制卸载机制。实际 iOS 27.3 应用首次开窗、关窗重开分别记录 16 次和 9 次相关注册，原先返回 45，本次全为成功。

新增 kqvnode 覆盖同时订阅、事件掩码、禁用重启、单次通知、无损探测、写回失败、超时和描述符复用。vnode 和 kqvnode 在 x64 各连跑四次，加入 WSM 对照和双架构离线包。./build.ps1 -Test -Arm64 -Library 再次通过，之前的文件占用未复现。35 项运行时、34 项 IPA 检查、WSM 六项 Rust 测试及双后端对照、两后端真实 libdispatch 回调和 Windows 侧文件修改均通过。默认宿主另跑 19 项带固件的网络测试、原子写入、偏好和 SQLite WAL 通过。离线包解压校验 CRC 后在 x64 复测，SHA-256 为 BF449D49596098ECDBD739C598099EE21D604AFDEF89C84D41D10DA34FD02106。Windows ARM64 仅交叉编译和 PE 检查。独立窗口站不可用，系统剪贴板测试跳过。

早期无窗口 Aidoku 检查出现开关已绿而偏好尚未落盘的情况，已单独测量时序，下一次提交记录抓帧修正和窗口回归。

## 2026-12-18 10:13:51 UTC+08:00

补上原版 Aidoku v0.9-4 的真实窗口设置持久化测试。原无窗口用例曾出现界面已绿但 plist 仍缺少 General.incognitoMode。记录帧时间及偏好变化，切换帧在 74.053 秒出现，75.210 秒才读到真值，75.931 秒下一帧仍为真。仅在该次自动抓帧多等一个空闲帧，保持所有原有断言和宿主退出策略，不写偏好文件。

复用 tests/lifecycle.py 的隔离桌面、窗口消息和客户区截图，给每次启动单独暂存 UIKit 运行库。首开实测开关为关闭，鼠标点开一次，等待 WM_CLOSE 引发后台和终止。第二次启动只进入设置，确认开关仍绿，检查真实 plist、两个 SQLite WAL 的 quick_check 和存储标识。Windows 10 x64、iOS 27.3 上窗口两次启动共 192.863 秒，命令行三次启动共 214.544 秒，两个用例均通过。新截图中标签栏仍透出下方列表文字，后续单独检查 CPU 背景绘制。另经 WSM/Dynarmic 跑完带固件的 19 项网络回归，全部通过。

## 2026-12-18 10:22:19 UTC+08:00

修复 CPU 抓取系统标签栏时 Downloads 图标和文字透出的问题。临时诊断 UIKit 图层确认，书库和设置都使用默认 UITabBarAppearance，公开 effect 为空，但标准配置请求 UIBlurEffect，底板内全尺寸效果层的 alpha 分别为 0 和 1。复用 ioswine 的窗口绘制路径与弹窗的临时补色逻辑，仅处理根标签控制器下可见的默认背景层，避开按钮、应用指定的图片、底色和滚动边缘外观。纯色按亮暗外观选择，关闭隐式动画并立即恢复，不模拟完整的实时模糊。

重建 UIKit 运行库并用 -Wall -Wextra -Werror 检查。Windows x64 实测 Aidoku 关窗重启成功，和先前截图逐像素比较，首屏完全一致，重启后只改变底部 49 行。标签图标区域透出的蓝色像素由 356 降至 0，深色像素由 193 降至 0，五个粉色图标分别保留 497、295、408、251 和 143 个像素。新增断言对旧截图确实失败。Unicorn 通过全部五项真实窗口生命周期测试，WSM 通过 TapLamp 客户区和 DialogProbe 操作测试。并行高负载下无窗口用例再次出现等待一帧仍未写完偏好的现象，已确认界面开关开启。下一步改用窗口已有的后台终止协议。

## 2026-12-18 10:30:40 UTC+08:00

为宿主和 IPA 启动器增加可选的 --close-after-frame，限定在加载本地 UIKit 的无窗口抓帧。保留脚本要求的最后一帧，再复用原有 ioswine FrontBoard 场景消息和窗口的后台终止路径，关闭超时报错。普通 --frame 仍立即停止。增加宿主参数拒绝、启动器透传和自动选择运行库检查。用未改动的 ioswine SceneLifecycleProbe 测三次启动，确认普通抓帧不保存、点击后先在后台保存 B 再终止、重启后 B 页与抓帧逐像素相同。Unicorn 和 WSM/Dynarmic 均通过。

Aidoku 的偏好合并写入在并行运行时可能比截图晚数秒。首次只调用后台终止仍有一次失败，改为在 UIKit 后台主循环先留一秒，再按约 400 毫秒间隔比较应用的 NSUserDefaults 持久域和同一应用的 plist。只在不一致时延长等待，额外最多约七秒，保留宿主约十二秒的关闭期限。使用 Foundation 读取，不写文件，不覆盖应用值。这个检查也用于正常关窗，不能保证未持久化的数据一定写入。重新构建了 UIKit 运行库。

最终在 Windows 10 x64 与 iOS 27.3 上并行复测。Aidoku 三次启动检查 221.266 秒通过，第二次启动附加 --trace 并从宿主独立记录截图及 plist 时间，96.407 秒得到切换画面，101.123 秒偏好变为真，101.835 秒退出。实际日志顺序为进入后台、等待偏好、终止。独立 Win32 桌面的关窗及重启检查 191.702 秒通过。两条路径重启后的设置页逐像素相同。原版 IPA 和数据库仅在临时应用库中使用。

./build.ps1 -Test -Arm64 -Library 通过，运行时与 IPA 各 36 项，另有应用目录 10 项、图标 6 项和缓存 28 项。WSM 构建、六项 Rust 测试和双后端执行对照通过。重新打包并在解压目录通过 CRC、x64 离线执行和 11 项本机网络检查，另 8 项需要固件。离线包 SHA-256 为 BA3DFA06CD8B87549B73190D9F5DBF15BF3433C476DF07DDD3F275FFEF031BDF。独立窗口站不可用，系统剪贴板测试仍然跳过。Windows ARM64 已检查 PE，待真机执行。

## 2026-12-18 10:46:16 UTC+08:00

支持 Mach 消息混合端口、普通及 volatile OOL 内存描述符。参考 iDroid 和 XNU，先校验再快照，避免后续失败提前释放重叠源页或移动权限。内联数据和快照共享 4 MiB 队列预算，尚不支持端口数组。Windows x64 通过端口回归、接收分配失败注入、ioswine 原始 100000 字节 libSystem 用例和 iDroid 128 KiB 用例。

## 2026-12-18 10:51:08 UTC+08:00

同步桌面应用子系统 P0 至 P5。已有 Aidoku 对照中 WSM 首帧仍慢于 Unicorn，继续保留 WSM 的 Dynarmic 和文件 COW 供实验。核对 ioswine 6abc931e 的 MIT 图层协议、GPL-2.0-or-later Vulkan 助手及 Android 显示依赖，记录 UniXNU metal2vulkan 的许可选择。尚未接入 GPU。

在 Unicorn 每颗 ARM CPU 的线程上下文外保留 4096 项计算结果，约 192 KiB。复用加载器、应用和服务各自实例内的重复计算，只有原始地址、修饰值、两段密钥均相等才命中。签名比较、非法扩展和失败路径仍由原逻辑执行。扩展现有测试，正确指针、改动一个签名位、原指针依次认证。单独编译时 Zig 默认链接 libSystem 令合成缓存报缺库，按 tests/ld64.py 的链接方式重建后通过。三种 IPA 认证调用格式与 iOS 27.3 dispatch、pthread 回归通过。

Windows 10 x64、Aidoku v0.9-4、390×844 无窗口临时安装，先旧后新各一次，首帧 30.537 → 26.993 秒，约缩短 11.6%，RGB 一致（2aa48373ea2ce1b3）。新版另跑一次 --tabs 首帧 23.912 秒、总计 59.492 秒，最终 RGB 摘要 f077e9325bb78e00。未清空系统文件缓存，不据此推算热启动、滚动帧率或点击延迟。ARM64 宿主未实测。

## 2026-12-18 10:57:50 UTC+08:00

复用 ioswine snapshot.m 的可见窗口排序和 ca_layer_capture.c 的子树位图思路，按 UIWindow 而非每个 CALayer 生成预乘 BGRA8 纹理。单窗口沿用原请求，多窗口使用本地 Mach 消息，整组限制 64 层和 64 MiB，超预算回到来宾单画布。复用现有帧队列。显示线程只从 System32 加载 Direct2D，要求硬件目标，绑定失败、建纹理失败或设备丢失时由 CPU 做 source-over 并交给 GDI。无窗口截图同样用 CPU。尚未接入通用 IWM2、窗口内部图层或跨帧纹理缓存。

初版 HWND 渲染目标能完成绘制，但隔离桌面 PrintWindow 读到启动占位图。改成绑定实际 HDC，Windows 10 x64 上原版 TapLamp 的缩放、黑边、点击及变色测试通过。扩展原有 present 样例和窗口测试，三层含透明像素的画面通过 Direct2D 窗口与 CPU BMP 比对各自预期，日志确认 layers=3 backend=d2d。零层、层数越界、总量超限和地址溢出均被拒绝，原有帧传输回归通过。未模拟显卡掉线。Aidoku v0.9-4 无窗口首帧 26.991 秒，RGB 2aa48373ea2ce1b3，仅核对画面，未据此判断 GPU 性能。Zig 对 ARM64 的单独语法检查返回 FileNotFound，改为实际交叉编译 src/desktop.cpp 得到目标文件，尚无 ARM64 真机结果。

## 2026-12-18 11:01:28 UTC+08:00

对照 ioswine ca_layer_capture.c 的损伤跟踪和透明像素复用。现有桌面桥只提交窗口位图，因此直接对比宿主前后帧，避免依赖私有 SwiftUI 类和来宾地址。Direct2D 按绘制顺序缓存每层纹理，逐行找变化范围，合并尚未绘制的区域，用 CopyFromMemory 更新。同尺寸重绘无需重新上传，换尺寸、减少层数、CPU 压平或设备失效会释放相关资源。--trace 记录传给 Direct2D 的像素字节数，未减少来宾到宿主的帧拷贝。

Windows 10 x64 实测现有三层窗口由首帧 24 字节变为点击后上传 4 字节，清除最后一个像素后下层颜色正确。TapLamp 缩放测试最初有一次边界断言失败，看到客户区已为 480×480 而首张截图仍从 x=0 开始，改为等待同一张图同时满足颜色与黑边位置。复测通过，首次、缩放、点击分别上传 614400、0、614400 字节。

iOS 27.3 原版 Aidoku v0.9-4 隔离桌面安装后点设置，复用 tests/aidoku.py 的窗口和标签校验通过。390×844 两层四次绘制的 upload 为 2633280、1316640、0、0，较逐帧全量少 62.5%。开启 trace，鼠标点击到读取 UIKit pointer up 标记约 3.40 秒，到下一次 frame submitted 约 27.72 秒。该次有并行窗口测试且日志轮询有延迟，未测精确上屏时间。后续需要拆分来宾布局、绘制和事件处理耗时。未模拟设备丢失或验证 ARM64 真机。

## 2026-12-18 11:03:29 UTC+08:00

增加可选 IUWP_FRAME_TIMING=1，使用 UIKit 桥已有的单调时钟，记录取事件、抬手处理结束、进入合成、布局、采样、各窗口绘制和提交的相对微秒时间。默认关闭，无需完整系统调用跟踪。沿用 ioswine 窗口收集和绘制函数，独立 snapshot 客体无需额外链接时钟模块。

重建 UIKit 桥，Windows 10 x64、iOS 27.3、Aidoku v0.9-4 在隔离桌面上从书库点设置，原标签断言通过。以桥加载为零，22.189 秒开始首帧合成，22.406 秒完成提交。处理完抬手为 25.474 秒，到 48.620 秒才再次进入合成，中间 23.146 秒。该帧合成总计约 680 毫秒，两个窗口绘制合计约 604 毫秒，提交阶段约 2.7 毫秒。后两次合成为 233 和 283 毫秒。关键延迟在 UIKit 再次进入合成之前。期间有 WebKit 目录和 mobilegestalt 沙盒扩展不可用日志，尚不能证明它们导致等待。此测量不含 Windows 上屏延迟。

## 2026-12-18 11:09:08 UTC+08:00

检查 Unicorn 翻译路径时复现了独立 PAC 对照程序编译失败，原提取范围已包含缓存函数，但测试没有对应的 CPU 类型。改为从固定版本应用补丁后的 cpu.h 提取真实槽位声明，最小化构造其外围测试环境。保留原始与修改版的运算对照，新增同一参数连续调用和分别修改两半密钥的对照，防止把之前的计算结果误用于新密钥。Windows x64 运行 tests/unicorn_pauth.py 通过 262144 组行输入和 65536 组完整输入及缓存检查。

## 2026-12-18 11:10:45 UTC+08:00

针对 Aidoku 打开设置后约 23 秒的间隔，用临时 x64 宿主在现有块预算检查点约每 2 毫秒采样客体 PC、栈和线程，按本地 dyld 缓存映像表归类。取执行第 28 至 51 秒的 11122 个样本，期间客体计数约 11.29 亿条指令，process.invoke 累计约 757 毫秒，waitForEvent 累计为零。主要 PC 分布在 libswiftCore、CoreFoundation、libobjc 和 libobjcMsgSend。不能把这段耗时归因于沙盒扩展错误。采样器与本地地址记录留在忽略目录，未编入正式宿主。

调整固定版 Unicorn 的每 CPU 翻译块跳转缓存，4096 增至 32768 项，64 位宿主每颗模拟 CPU 增加 224 KiB。按 A64 指令索引混合页内偏移，保留 QEMU 页组失效和完整块匹配逻辑。使用同一构建脚本在隔离输出目录重建 x64 引擎。扩展 tests/aidoku_benchmark.py 的 --window-settings，沿用隔离桌面和原标签校验，用桥时钟分开计时。Win10 x64、iOS 27.3、Aidoku v0.9-4、390×844，先旧后新各一次。隔离桌面开始到观测首次提交 25.049 → 23.153 秒，抬手结束到开始合成 22.827 → 21.822 秒，合成 0.641 → 0.606 秒，抬手结束到提交 23.468 → 22.428 秒。设置页 RGB 均为 e8644945aac7fcf9。单轮数据含负载波动，不代表完整点击到上屏延迟。

新宿主通过可执行重映射、执行预算、故障、最大权限收紧、缓存权限与延迟保护、认证页、真实 arm64e dispatch 和 pthread 9 项检查。独立 PAC 对照通过。尚未在 Windows ARM64 真机运行。

## 2026-12-18 11:17:52 UTC+08:00

用临时构建复用既有宿主线程采样器，按 llvm-symbolizer 和本地 PDB 还原 Aidoku 设置切换全程的 3336 个样本。约 10.0% 位于 check_exit_request，9.9% 位于块回调，7.2% 位于 tlb_reset_dirty_by_vaddr。采样包含调用边界，不能将比例直接等同于可节省的时间。

复用 Unicorn 2.1.4 的 tcg_gen_ld_i32 和条件分支，在 A64 块回调之后、来宾临时量产生之前检查 icount_decr 的符号。保留每块指令预算、线程时间片和取消检查，退出时调用原 helper 处理状态恢复。新代码块的起始虚拟地址已按页对齐，主 TLB 用原 tlb_entry 定位代码覆盖的各页，保留地址匹配、各 MMU 模式和 victim TLB 完整遍历。两次构建与提交的补丁在临时索引应用后的源码树均为 7cccac724e6f4017079ef2704c7b630c7af546a8。

Win10 x64、iOS 27.3、Aidoku v0.9-4、390×844，--window-settings 实测首次提交 19.491 秒，抬手至开始合成 18.328 秒，合成约 540 毫秒，抬手至提交 18.868 秒。对照上轮 b13131e 单次记录 23.153 和 22.428 秒，RGB 均为 e8644945aac7fcf9。原 traps 循环固定 2 亿指令，旧、新、新、旧依次 0.5427、0.4480、0.4520、0.5566 秒，均按预算退出。未据此推算点击到上屏或滚动帧率。

临时 Unicorn 测试分别按 4 KiB、16 KiB 页交替写入并执行跨页指令 256 次，结果正确。针对执行预算、可执行重映射、工作队列、异常、权限、认证页、arm64e 多线程、独占存储和条件变量的 12 项检查及独立 PAC 对照通过。x64 实机运行，ARM64 交叉编译链接完成，核对 PE 架构 8664 与 AA64，尚未在 ARM64 真机执行。

## 2026-12-18 11:23:52 UTC+08:00

上轮采样约 9.9% 落在 Engine::countBlock。复用固定版 Unicorn 的 TCG 和翻译结束时回填块长度的机制，仅为 iUWP 显式启用的单一预算钩子生成累加与溢出检查。两个 15 位计数分别限制指令数和块数，单块上限 512 条，跨界块先交原回调判断再执行。线程时间片和进程上限的等号处理不同，仍每 256 个块检查时钟与关闭请求。遇到系统调用或退出模拟时结清，计数器只存于宿主引擎。独立签名器和通用 Unicorn 用户保持原行为。

Windows 10 x64、iOS 27.3、Aidoku v0.9-4、390×844，试验构建 --window-settings 单次首次提交 19.185 秒，抬手至合成开始 17.505 秒，合成 0.500 秒，抬手至提交 18.005 秒。对照上轮 19.491 和 18.868 秒，设置页 RGB e8644945aac7fcf9 一致。固定两亿条指令的 traps 循环按旧、新、新、旧依次为 0.5139、0.2644、0.2614、0.4512 秒，不能用循环加速比推算应用体验。

用 260 轮固定长度 A64 循环加 getpid 对照原版和试验版，33802 至 33804 均停止，33805 和 33806 均返回 42。将相差一条的边界加入现有预算检查。正式构建另加通用回调没有内联计数时的保护，x64 通过执行上限、工作队列、可执行重映射、异常、窗口生命期、arm64e dispatch 与 pthread、独占写、条件变量及定时调度共 10 项针对性验证。Windows ARM64 已交叉编译链接并检查 PE 架构，尚未真机运行。

## 2026-12-18 11:30:19 UTC+08:00

Aidoku 切换页面主要耗时仍在客体执行。Unicorn 的 ARM64 指针认证在反向轮次重复推导已有的修饰值，改为在单次运算内倒序读取五个正向结果。构建时仅在暂存目录合并编译地址检查和认证函数，便于编译器内联，保留原有密钥、轮次与异常处理。

原版对照通过 262,144 组单行输入与 65,536 组修饰值序列及完整计算。认证页、带 PAC 的 sysctl、三种认证调用、iOS 27.3 arm64e dispatch 和 pthread 均通过。Windows x64 与 ARM64 构建通过并核对 PE 架构，ARM64 仅交叉构建。

x64 交替顺序各四次含进程启动，100 万对变化修饰值 PACIB/AUTIB 中位数 0.383 → 0.339 秒，500 万对循环修饰值 0.451 → 0.437 秒，后者差异较小。Aidoku 0.9-4 390×844 单次首帧 19.185 → 19.856 秒，释放事件至开始合成 17.505 → 16.421 秒，合成至提交 0.500 → 0.485 秒，合计 18.005 → 16.906 秒，RGB 摘要 e8644945aac7fcf9 一致。单次对照无法推断整体加速，仍需降低客体开销。

## 2026-12-18 11:31:50 UTC+08:00

在已有窗口计时里增加可选 --scroll，复用隔离桌面的拖动和帧标记，一次启动测首帧、设置标签及滚动。只在拖动后多采一次窗口，校验标签和列表内容变化。跨版本比较沿用拖动前的 RGB，避免惯性滚动停靠位置影响结果。

Windows x64 的 04e2952 在 Aidoku 0.9-4 实测通过。首帧 19.055 秒，设置页松手至提交 16.877 秒。模拟上滑至 UIKit 处理完抬手前没有提交帧，抬手后 0.207 秒首次提交，从发起拖动到观测到第三次提交 3.004 秒，列表区域 27,931 个像素明显变化。当前移动批处理会先派发排队的抬手事件，后续需在保持手势识别的同时提早提供拖动反馈。

## 2026-12-18 11:36:28 UTC+08:00

原来的连续移动分支每批派发后都直接返回，只有输入空档才有机会绘制。现在保留 ioswine 的起始点对与速度采样，在至少两个移动点后检查队列。已有后续输入则留到下一轮派发，否则交互窗口立即复用转场的半尺寸表面预览，保留全尺寸重绘请求。不改变应用的滚动坐标和减速逻辑。窗口基准新增可调手势时长和 Win32 发出抬手前的提交数，区分物理输入与 UIKit 处理进度。

重建客体库，Windows x64 Aidoku 0.9-4 设置页 1600 毫秒上滑实测抬手消息前提交两帧，预览各耗时约 413、333 毫秒，UIKit 抬手后 278 毫秒提交。额外在抬手前检查一次窗口，列表区域 30,239 像素明显变化，Library 图标上沿从 y=297 移到 148，最终标签和列表检查通过。350 毫秒快滑依然没有中间帧，首个输入到 UIKit 完成抬手约 872 毫秒，需继续降低事件处理、布局和栅格化开销。未在 ARM64 主机实测。

## 2026-12-18 11:43:12 UTC+08:00

在 44a7c1a 上复用临时 x64 宿主采样器跑 Aidoku 设置页及快滑，2869 个样本中 214 个落在 helper_check_exit_request。之前只处理翻译块入口，Unicorn 在访存后仍会调用同一函数。访存中间有存活的 TCG 临时变量，不能直接插入 TCG 基本块分支。在原有寄存器分配和参数准备完成后，x64 和 ARM64 代码生成器按 Unicorn 的 cpu_loop_exit_requested 判断 icount_decr 的符号。仅在 iUWP 预算启用且无退出请求时跳过该 void 调用，保留原始故障路径、返回地址和现场恢复。

Windows x64 通过 Runtime 的 faults、execution_limits、shared_file_views、vector_io，Cache 的 permissions、lazy_protection、dynamic_region_and_copy、auth_page 以及 Media 的 budget。临时 ARM64 循环写入读回 1600 万个值并校验总和，交替顺序各四次含进程启动，中位数从 0.8694 秒降至 0.8198 秒。两种架构构建成功，核对缓存签名和 PE 类型，Windows ARM64 未真机验证。

Aidoku 0.9-4 单次首帧 18.730 秒，设置页释放至提交 14.935 秒，RGB e8644945aac7fcf9。350 毫秒快滑仍无中间帧，UIKit 完成抬手后 0.327 秒首次提交，发起拖动到观测到第三次提交 2.943 秒，列表区域 27,699 像素明显变化。应用数据只作趋势记录，不推断稳定提速。

## 2026-12-18 11:48:05 UTC+08:00

Aidoku 350 毫秒快滑的临时时序显示，四个移动点派发后，已排队的抬手还等了一轮约 201 毫秒的布局。只合并抬手会将部分开销移到合成之前。交互窗口现在最多处理两批同一触点的移动记录，让 UIKit 处理首批时新到达的点也有机会及时派发。至少两个移动点后紧邻的同触点抬手可连续派发，并直接进入已有合成路径。保留按下单独派发、事件原始时间戳、键盘和取消顺序、减速补帧与非交互脚本行为。沿用现有 UIKit 桥计时点，在基准中补充首个输入至释放与首次提交时间。

Windows x64、iOS 27.3、Aidoku 0.9-4 350 毫秒快滑，改前和改后各一次。从桥取首个输入到完成抬手 0.773 → 0.571 秒，至首个提交 1.059 → 0.905 秒，抬手后至提交 0.286 → 0.334 秒。从发起拖动到观测到第三个抬手后提交 2.628 → 2.203 秒。旧版额外标记了各移动点，新版额外观察首个提交的画面，均不作为严格性能保证。首张滚动画面 Library 图标上沿从 y=297 到 96，最终列表 27,176 像素变化，设置页 RGB e8644945aac7fcf9。Windows 发出抬手前仍无提交。原版 ioswine ControlProbe 窗口从按钮拖出再点击，顺序 0、1、1、1、1、3、0、3，仅最后一次点击触发按钮回调。未在 ARM64 主机运行。

## 2026-12-18 11:57:20 UTC+08:00

350 毫秒快滑期间 UIKit 尚在派发手势。借用 ioswine 快照收集和窗口纹理，在交互窗口的普通画面中查找全屏纵向列表。按 adjustedContentInset、bounds 和 contentSize 计算可见带和剩余行程，与该帧一起传给显示端。新的 72 字节请求独立校验，旧宿主可回退到原提交。Direct2D 按源矩形重用纹理，CPU/打印在临时副本上处理。预览不修改应用坐标，限制在可见高度 1/12 和剩余行程内，空出的带用边缘色暂填。取消、失焦、调整尺寸、下一帧或松手超时复原。上层窗口遮挡时禁用。尚不能识别所有自定义手势或固定分区标题，可能与 UIKit 最终位置有偏差。

Windows x64 iOS 27.3 Aidoku 0.9-4 实测，松手前 PrintWindow 确认 Library 图标 y=297 → 264，差异矩形 [0,148,390,795)，此刻 UIKit 提交 0 帧。正式构建桥首个输入至首个 UIKit 提交 1.116 秒，首帧 20.856 秒、设置 18.681 秒，RGB e8644945aac7fcf9。此次有 ARM64 构建并行，预览不是客体加速。Lifecycle.test_list_preview 与 test_layer_stack 通过，覆盖位移限制、固定栏、取消、上层遮挡、无效范围和多层更新。x64 和 ARM64 均构建并核实 PE 类型，未在 ARM64 设备或实体高刷显示器验证。

## 2026-12-18 12:02:45 UTC+08:00

上次列表预览只平移可见区域，露出部分只能填底色。临时对照确认 CALayer 的 bounds.origin 已含滚动偏移。复用 ioswine 快照和 CoreGraphics 位图上下文，空闲且非动画时按该偏移只绘制列表上下被栏遮住、拖动可能露出的行。首帧及输入后的首次重绘跳过额外绘制。新增 80 字节显示请求，主图与边缘图共用 64 MiB 预算，校验指针、范围，旧宿主可回退。透明内容按预乘色合成，CPU 与 Direct2D 复用相同取行逻辑，Direct2D 首次预览按需上传。未生成的行沿用底色，不修改 UIKit 数据源或滚动位置。

Windows x64、iOS 27.3、Aidoku 0.9-4 设置页 350 毫秒快滑，在抬手前取得的 390×844 图像中，图标由 y=297 移到 264，变化范围 [0,148,390,795)。新露出的 33 行有 18 种 RGB，x=50 从蓝色图标到白色单元格再到灰色背景，确认已取到标签栏下的列表像素。此时 UIKit 仍未提交滚动帧，桥首个输入到首次提交 0.932 秒。该测量早于最终提取共用取行逻辑和透明混合修正。最终 x64 上 Lifecycle.test_list_preview、test_layer_stack 通过，覆盖正反向色带顺序、半透明、空指针、地址溢出、无可用行、取消和遮挡。两种 PE 架构构建并核对通过，未在 ARM64 设备实测。

## 2026-12-18 12:08:16 UTC+08:00

此前的访存退出检查在寄存器分配后跳过实际函数调用，但每次读写仍要按调用约定准备参数并腾出寄存器。沿用固定版本 Unicorn 的 TCG 活跃变量分析和状态同步，将启用 iUWP 预算且无延迟槽时的检查表示为带副作用的独立操作。正常路径不破坏临时寄存器。只有退出标志为负才传入客体环境并转到不返回的退出路径。复用原有的翻译缓存解锁、退出状态清理和 PC 恢复，原始回调与新路径分别在自己的入口取返回地址。

Windows x64 同一宿主源码对照，各四次交替运行。1600 万次写入并读回，含启动中位数 0.8228 → 0.8108 秒；3200 万轮每轮八个独立累加值，逐项核验结果，0.6129 → 0.55355 秒。现有 Runtime 的 faults、execution_limits、shared_file_views、vector_io，Cache 的 permissions、lazy_protection、dynamic_region_and_copy、auth_page，Media 的 budget，以及 iOS 27.3 的独占写入切换、42 次 pthread 创建与结束均通过。两种架构构建通过，核对缓存签名和 PE 类型，未在 Windows ARM64 主机运行。

Aidoku 0.9-4 窗口 390×844 单次首帧 17.452 秒，设置页释放至提交 15.179 秒，RGB e8644945aac7fcf9。快滑首个输入至首次 UIKit 提交 0.958 秒，最终列表区域 27,931 像素变化。相对上一轮应用数据，首帧缩短、切页与滚动略慢，尚不能断言应用整体提速。

## 2026-12-18 12:21:30 UTC+08:00

此前 16 KiB 页内的间接分支只使用 128 个跳转缓存槽，SwiftUI 和系统库在热点代码页内频繁冲突。临时构建在 Unicorn 的 lookup_tb_ptr 路径统计间接跳转查找。Aidoku 启动、设置页和快滑两轮各取前 134,217,728 次，完整翻译缓存均未清空。保持 32,768 项容量，改按 A64 指令地址折叠索引，页内 4,096 个指令位置各有不同槽位。一级未命中由 11,406,443 降到 6,107,837（8.50% → 4.55%），二级查询后仍未找到的次数为 352,267 和 351,703。计数器只在临时构建中，正式程序不记录。

代价是按页失效清理的槽位增加。按当前页大小计算对齐范围，保留 Unicorn 对前一页可能跨界代码的清理及完整翻译块匹配。在多组基址上枚举 1、4、16、64、128 KiB 页内各指令位置验证覆盖。复用 remap.o，单独链接不依赖 libSystem 的可执行文件，在 16 KiB 共享缓存虚拟 TLB 下覆盖同一组跨页重映射。该用例和普通重映射、内存故障、执行限制、共享文件视图、向量 I/O、缓存权限、延迟保护、动态区复制、认证页、媒体预算均通过。Windows x64 与 ARM64 均构建并核对 PE 和缓存签名，ARM64 未真机运行。

未加计数的 x64 Aidoku 0.9-4 单次首帧 17.160 秒，释放至合成 13.856 秒、合成至提交 0.453 秒，设置页共 14.308 秒，RGB e8644945aac7fcf9。快滑首个输入至 UIKit 提交 1.250 秒，比前次 0.958 秒慢。应用计时有波动，未将缓存未命中减少比例等同于端到端加速。

## 2026-12-18 12:28:51 UTC+08:00

应用库和快捷方式再次打开运行中的应用时，按数据目录的卷号与文件 ID 找回同一宿主的 Win32 窗口，跳过重复加载 dyld 和 UIKit。启动互斥覆盖并发打开和关闭保存阶段，原窗口保留已有权限和页面。库内增加“切回应用”，原生和 Python 命令行通过 --reuse-window 显式选择复用。

复用现有隔离桌面和 Aidoku 基准，新增 --window-settings --reactivate。首次检查发现窗口退出最小化时画面尚未就绪，改为分别测量窗口尺寸和设置页选中状态。Windows x64 单次实测，重复启动宿主 90 ms 恢复窗口、189 ms 检出设置页，直接激活分别为 88 ms 和 174 ms。确认原进程和窗口未变，其他目录激活失败。计时不含 WPF、Python 和 Shell 开销。冷启动首帧 17.326 秒，设置点击释放至提交 14.715 秒，退出后仍需重新加载。

x64 与 ARM64 宿主及应用库构建通过，ARM64 仅交叉构建。快捷方式、WPF 单次网络和剪贴板选项、3 项 Python 启动参数检查通过。Windows 的前台焦点限制仍适用。

## 2026-12-18 12:33:09 UTC+08:00

分析固定版 Unicorn 2.1.4 的 cpu_get_tb_cpu_state，A64 在 hflags 基础上仅按需补充 BTYPE 和软件单步位。普通 A64 间接跳转和块查找直接取 PC 与 hflags，沿用完整缓存匹配和失效逻辑。遇到动态分支类型、单步、非 A64 或调试构建时仍走原函数。

Windows x64 在临时 blockbudget 镜像入口写入 ADR X0, +4 与 BR X0，按旧、新、新、旧交错跑 3 亿条指令，均按预算退出。旧宿主 2.622 和 2.560 秒，新宿主 2.194 和 2.115 秒。Aidoku 0.9-4 窗口单次首帧 17.506 秒、设置页释放至提交 14.303 秒、RGB e8644945aac7fcf9。350 毫秒快滑期间 UIKit 提交 0 帧，输入至首次提交 0.905 秒，列表区域变化 27,272 像素。跳转循环缩短约 17%，没有证据说明冷启动加快。

Runtime 执行限制、可执行区重映射、故障，Cache 可执行区重映射、权限、认证页，SystemRoot PAC 与 Media 预算共 8 项通过。重新构建 x64 和 ARM64，核对缓存签名和 PE 架构，ARM64 尚未实机执行。

## 2026-12-18 12:44:45 UTC+08:00

P0 需要分离客体执行与合成。临时采集客体栈，观察到启动时 Objective-C 运行时与消息派发占较大比重，切换设置时大量调用涉及 SwiftUICore、AttributeGraph 及 Swift 元数据。对同一批 7600 万次 PAC 输入模拟 4096、16384、65536 项表，未命中分别为 8645726、6766122、5465700。扩大到 16384 项后每颗 CPU 多用 576 KiB，连续对照首帧从 17.250 秒到 17.920 秒，设置页抬手到提交从 14.800 秒到 14.703 秒。缺乏实际收益，已撤回扩容，重建原版 4096 项配置。

在现有 Aidoku 基准加 --window-settings --profile-guest，宿主环境变量 IUWP_PROFILE_GUEST=1 启用 Unicorn 采样。沿用预算时钟和 ioswine 衍生的缓存索引。按最近的镜像起始位置估算库名，默认关闭，单独实例化未采样回调，不访问客体栈。采样会增加开销，不能当成准确 CPU 时间或等待时间。补充首次输入到抬手、首次输入到提交的时长，复用前面保留的实际事件日志回放，分别为 0.891 秒和 16.133 秒。

Windows x64、iOS 27.3、Aidoku 0.9-4，启动 7784 个样本，libobjc 和 libobjcMsgSend 合计约 31.9%。点击派发 439 个样本，抬手后至合成 7323 个样本中 libswiftCore 占 25.4%，CoreFoundation 占 13.0%。合成 221 个样本。设置页 RGB e8644945aac7fcf9。8 项执行预算、故障、重映射和缓存回归通过。两种架构构建通过，ARM64 仅交叉构建。

## 2026-12-18 12:50:35 UTC+08:00

前次客体采样显示启动、切页在多个系统库间频繁执行。沿用 Unicorn 2.1.4 的直接分支翻译块链接和反向解绑。iUWP 的 dyld 缓存按需分配物理槽，已经分配的槽在引擎生命周期内不会换址。仅当分支两端都在这一保留区时允许跨页直连，保留单步、确定性 I/O、间接分支和普通可重映射区域的原规则。共享缓存降低执行权限前按旧权限逐个虚拟页清理对应的翻译块，避免把相邻虚拟页当成连续物理页。

扩展现有 cache 样例，跨主缓存与子缓存调用 8 次确认结果 42，撤销目标执行权限并输出标记，随后重走相同分支必须得到 UC_ERR_FETCH_PROT。临时合成 8 轮各 4194304 次循环，旧新新旧耗时 0.738、0.226、0.229、0.775 秒，均在撤销后拒绝执行。Cache 14 项、媒体预算、PAC sysctl、Runtime 执行限制、重映射及故障共 19 项通过。Windows x64 和 ARM64 均构建并核对 PE 与缓存签名，ARM64 未实机运行。

Windows x64 iOS 27.3 Aidoku 0.9-4，390×844 隔离桌面，同一基准各跑一次。首帧 18.661 → 16.310 秒，桥收到按下到设置提交 16.533 → 14.805 秒，抬手处理完到提交 15.634 → 14.011 秒。RGB 摘要 e8644945aac7fcf9 一致。快滑输入到首次 UIKit 提交 0.892 → 0.776 秒，变化均为 27931 像素，抬手前仍无 UIKit 提交。单轮数据有波动，尚未达到交互目标。

## 2026-12-18 13:01:49 UTC+08:00

Win32 窗口接收 WM_MOUSEWHEEL，按 Windows 滚动行数折算，一行取屏高的 1/40。沿用现有 160 字节输入协议，合并相邻同坐标增量，阻止正在触摸时插入滚轮，限制每批最多一页。复用 ioswine 衍生的窗口采集和列表纹理预览，实际输入由 UIKit 对光标做命中检查，移动最近的纵向 UIScrollView，避免合成触摸导致误点。暂不支持分页、模态、拖动中、减速中及横向滚动。

首次下滚后反向滚动超时。临时记录发现 Aidoku 大标题收起时顶部留白由 148 变为 96 点，内容末端对应 -115，当前短列表已无滚动范围。把预览和真实滚动条件分开，按列表记住展开时的顶部位置。恢复时 UIKit 还会补偿 52 点导致位置变成 -200，故布局后检查越界量并回到 -148。去掉临时诊断后，Windows x64、iOS 27.3、Aidoku 0.9-4 隔离桌面 --window-settings --wheel 通过。桥取到输入至首次提交下滚 0.532 秒、回滚 0.464 秒，列表检查区达到差异阈值的像素分别为 26863 和 0。尚未达到 60 FPS。用 Windows 消息测试，未验证实体高精度触控板。

补充输入消息未用存储初始化及结构体标签后，指针队列、剪贴板与文档输入、Lifecycle.test_list_preview、客体语法检查通过。x64 和 ARM64 宿主均构建成功，ARM64 仅交叉构建。

## 2026-12-18 13:04:55 UTC+08:00

滚轮预览复用现有 Direct2D 和 GDI 列表纹理。按 Windows 客户区动画设置选择直接移动或先移动一步再用约 128 毫秒减速，后续滚轮增量累加到目标位置，按单调时钟追赶延迟的定时消息。沿用列表剩余行程与可见高度 1/12 的限制，真实提交、失焦、取消或超时后停止。短列表因大标题收起而没有正常滚动范围时，沿用 UIKit 为本次滚轮操作记住的展开位置，向宿主提供返回行程和上边缘像素。

Windows x64、iOS 27.3、Aidoku 0.9-4，隔离桌面 --window-settings --wheel-preview，在 UIKit 提交前对图标列做位移匹配并核对底栏。下滚 34 毫秒观测到 -7 像素，回滚 47 毫秒观测到 +27 像素，底栏不变。桥取输入到提交分别 0.590 和 0.474 秒，变化达到阈值的像素分别为 26863 和 0。观测时间含 25 毫秒等待及 PrintWindow 读回，不代表首次上屏时间或帧率。之后补充无预览时跳过定时器清理及无特征图像优先选择零位移。合成位移检查、列表预览和图层栈回归通过，x64 与 ARM64 构建通过，ARM64 和关闭动画的桌面未实机验证。

## 2026-12-18 13:11:29 UTC+08:00

尝试让滚轮复用 ioswine 的半尺寸转场表面。Windows x64 上 iOS 27.3 Aidoku 0.9-4 下滚、回滚首次提交为 0.555 和 0.481 秒，完整画质要等到 0.813 和 0.691 秒。相对上轮完整画面 0.590 和 0.474 秒，收益不足，撤回半尺寸方案。滚轮同步改变模型位置，现直接绘制全分辨率模型，约 100 毫秒后安排一次布局、动画和边缘刷新，保留其他输入尚未完成的补帧。快照增加仅在计时开启时输出的 reduced 标记，基准核对首次提交的分辨率，按 settled 统计补帧数量及结束时间，并兼容 --trace 在计时标记前附加的系统调用参数。

390×844 --window-settings --wheel-preview 通过，双向均由常规 3 次提交降为 2 次。首次提交 0.662 和 0.552 秒，含补帧 1.113 和 0.999 秒。滚轮预览分别在 37 和 36 毫秒观测到，底栏未动，列表区域变化 26863 像素，回到顶部后为 0。首帧提交速度未见改善。客体桥重建、两份 Objective-C 源码严格语法检查和脚本参数检查通过。未在 Windows ARM64 实测。

首次试验在滚轮输入前切换设置时遇到 ARM64 异常 7，PC 0x18053b910 对应 libsystem_pthread 的 _start_wqthread 断点。查阅本地 libpthread，工作线程返回路径意外返回会触发该断点。首轮 --trace 由于基准读不到带前缀的标记而停止了该隔离测试进程。修正解析后带跟踪、普通复测及最终构建均未再触发，尚未确定根因。

## 2026-12-18 13:16:09 UTC+08:00

对照 XNU f6217f8 的 kern_event.c、workqueue_syscalls.h 与 libpthread 的 workq_handle_stack_events，工作线程交回变更时仍有 16 个回执槽。复用现有 changes 处理，将单项错误与 EV_RECEIPT 成功回执优先交给原线程，保留事件桶和 workloop 绑定，跳过对 EV_ERROR 的 Mach 消息接收。非法输入地址仍返回 EFAULT。

扩展现有 workqueue 客体，旧宿主对缺失端口直接返回 ENOENT，样例退出 49。修复后 Windows x64 的 Unicorn 和 WSM/Dynarmic 均通过该组回归，跟踪确认同一线程接收两类回执。文件监听、工作间隔、arm64e 线程测试通过。Windows ARM64 仅交叉构建。

Aidoku 0.9-4 在 x64 的设置与双向滚轮冒烟通过一次，首帧 17.102 秒，点击到提交 14.222 秒，其中松开到开始合成 13.040 秒。两个方向均在 40 毫秒观测到预览，客体提交 499 和 501 毫秒。此前 _start_wqthread 断点没有当时的系统调用跟踪，无法确认与此错误同源。

## 2026-12-18 13:20:38 UTC+08:00

启动时大量执行 Objective-C 消息派发，之前的 PAC 缓存扩容没有稳定收益。沿用 Unicorn 2.1.4 的指针认证流程与 4096 项缓存，仅在未命中时用 SSSE3 同时处理 16 个四位单元。每个 x64 引擎首次使用时通过 CPUID 选择，旧 CPU 和 ARM64 保留标量实现。构建签名包含新增头文件，认证失败与地址检查逻辑未改。

临时对照原版 100 万组随机向量一致。扩展 tests/unicorn_pauth.py 覆盖自动选择和强制标量回退，262144 个单行输入、65536 组完整计算和换键测试通过。复用其临时构建以 -O3 对同一批 200 万个不同输入计时，标量、SSSE3、SSSE3、标量各 433、65、64、436 毫秒，校验值相同。认证页、异常页、PAC sysctl、两项 arm64e 线程回归通过。Windows x64 和 ARM64 均构建成功，ARM64 未实机验证。

x64 Aidoku 0.9-4 设置和双向滚轮冒烟，和 c895b53 各一次。首帧 17.102 → 15.849 秒，点击到提交 14.222 → 14.376 秒，设置画面 RGB e8644945aac7fcf9 一致。两次滚轮预览在 39、43 毫秒观测到。单项计算加速明确，应用首帧差异仍需结合多次数据判断，未观察到切页提速。

## 2026-12-18 13:28:33 UTC+08:00

复用旧 Aidoku 栈记录和本机 dyld 的 LC_SYMTAB。在旧采样第 28 至 51 秒，11122 个样本中 9766 个在主线程。部分调用集中于 Locale、replacingOccurrences、Swift 元数据及 objc_msgSend，许多私有符号已被抹去。47403d5 的临时计数构建跑一次设置页，读取、写入和取指回填分别为 580705、14594、234486。未改 TLB 容量，优先减少每个翻译块的开销。

沿用 Unicorn 2.1.4 的 CPUNegativeOffsetState，把进程预算放在 icount_decr 旁边，TCG 通过已有 cpu_env 寄存器和常量偏移直接读写，省去为每个块加载独立绝对地址。CPU 创建后返回给宿主同一计数器，客体上下文切换不保存该字段。保持 PC 同步、计费边界、时间片、取消和退出检查。

Windows x64 临时把 blockbudget 的 128 个 NOP 替换为直接跳转环，每次 3 亿指令，旧新新旧两组分别 0.774、1.382、0.653、0.767 和 0.863、0.669、0.656、0.755 秒，均按预算退出。含首次异常慢值，中位数 0.771 → 0.663 秒。执行限制、工作队列、故障、两项执行区重映射、认证页、媒体预算、PAC sysctl 和两项 arm64e 线程回归通过。Aidoku 设置页单轮首帧 15.539 秒，点击至提交 13.595 秒，RGB e8644945aac7fcf9。临时计数旧版为 15.880 和 13.259 秒，暂不能断言整体提速。双架构构建和 PE 检查通过，ARM64 未实机验证。

## 2026-12-18 13:33:44 UTC+08:00

加载器修复指针和 WSM/Dynarmic 补执行认证指令时，以前每个指针均需写寄存器、启动 Unicorn、SVC 退出再读回。现在沿用隔离的 EL0 签名 CPU 与同一组进程密钥，直接调用 Unicorn 2.1.4 原有九个 PAC、AUT 和 PACGA helper。提取原有陷阱目标判断，在没有模拟循环的入口拒绝需要抛异常的状态。客体运行中的异常路径仍走原有抛出逻辑，默认 Unicorn 客体指令执行未切换到新入口。

临时同密钥对照两种 ABI，每种 4096 组，签名、验证、翻转位、随机指针及通用签名共 139264 次与旧指令执行结果一致，非法槽和 EL1 均拒绝。50 万次不同输入 PACIB，四轮旧路径耗时 135 至 142 毫秒，新路径 39 至 51 毫秒。扩展 tests/arm64.py 检查 AUTDA 和 AUTDB 保留标签及损坏签名各自的错误位。x64 默认宿主和复用缓存 Rust DLL 重新链接的 WSM 均通过三种链式修复、RETAB 正反例、数据认证、FP16 和两项真实 arm64e 线程检查。默认宿主另通过认证页、异常页和 PAC sysctl。两种桌面架构构建及 PE 检查通过，Windows ARM64 尚未上机。

Windows x64 默认宿主 Aidoku 设置页单次首帧 15.467 秒，点击至提交 13.744 秒，RGB e8644945aac7fcf9 与上轮一致。签名器单项加速没有带来可确认的默认宿主切页提速。未重复长时间的 WSM 全应用测试。

## 2026-12-18 13:38:51 UTC+08:00

旧版滚轮跟踪中双向各有 9 次宿主预览绘制，保留既有定时器。扩展 Aidoku 的 --window-settings --wheel-overlap，在下滚补帧开始合成后立即反向滚动，等旧补帧到达、UIKit 取走反向输入但尚未提交新位置时测量图标列。旧宿主 f3c198e 此时位移为 0，预览被上一轮补帧清掉。

客体线程取走滚轮输入时计数，提交时随待显示帧一起在原有锁内发布。窗口线程只在计数、尺寸、列表边界和剩余行程都没变化时延续滚轮预览，继续接收补帧像素和边缘。处理了滚轮的新帧仍清除预览，拖动、取消及超时逻辑不变。

Windows x64、iOS 27.3、Aidoku 0.9-4 隔离桌面复测，首次下滚在 33 毫秒观测到 -10 像素，跨补帧反向位移 +52 像素。回滚后检测区域变化像素为 0，反向输入取走至首次提交 427 毫秒。以上是窗口读回，不代表显示器帧率。列表拖动取消、图层叠加回归通过。两种桌面架构均构建并核对 PE，ARM64 未实机运行。

## 2026-12-18 13:42:55 UTC+08:00

复用 ioswine 的窗口快照和桌面输入队列。补帧可见图层绘制完成后，在额外绘制列表边缘之前，向显示服务查询是否有等待中的输入。只返回布尔值，不出队、不提前交付键盘或剪贴板数据。已有输入时立即提交全分辨率窗口与列表范围，临时省去离屏边缘。空队列和旧宿主不支持查询时仍绘制边缘。沿用下一轮 UIKit 事件派发、Direct2D 和 CPU 回退。

Windows x64、iOS 27.3、Aidoku 0.9-4，使用相同的新桥和 --window-settings --wheel-overlap 对照 df26db5 旧宿主与新宿主各一次。旧宿主走 edges，可见图层绘完至取走反向输入 121 毫秒。新宿主走 skip-edges，同一区间 29 毫秒。反向预览均保持 +52 像素，回顶后区域变化为 0，设置图 RGB e8644945aac7fcf9 相同。反向输入取走到首帧提交分别为 435 和 395 毫秒。单轮数据仅表明可省掉排队时的离屏绘制，不能推出稳定帧率或首帧改善。

已重建 UIKit 桥，输入协议单元测试覆盖无回调、错误消息长度、重复查询不消费滚轮、剪贴板授权按原规则过期。列表拖动与图层栈回归通过，Windows x64 和 ARM64 均构建成功，ARM64 未上机。

## 2026-12-18 13:47:00 UTC+08:00

参考 ioswine 的 ca_layer_capture.c 复用已栅格化纹理。Windows 的 Direct2D 路径保留现有窗口分层和按行比较，改为每层按高度最多分 8 段累计变化范围。合并两个范围只额外传输至多 4 KiB 时共用一次调用。密集的全幅更新仍可一次上传。区域保留到上传成功，失败沿用原来的目标释放和 CPU 回退。没有改动 UIKit 客体画面或主线程绘制逻辑。

扩展现有 present 的 viewport 模式，在透明上层绘制两块相距较远的 10×10 色块，其中一块跨分区。Windows x64、iOS 27.3 的隔离窗口用例在旧宿主实测上传 119600 字节，新版 Direct2D 日志确认 800 字节。两处颜色及中间未改区域、滚动预览取消、遮挡、三层透明更新和 CPU 合成回归通过。双架构宿主构建通过，PE 分别为 8664 和 AA64，Windows ARM64 未实测。

另复用本机保存的 390×844 Aidoku 画面做离线单层估算，library 到 settings-0 的包围矩形由 1192856 字节降至 4 块合计 277164 字节，settings-0 到 settings-1 的全幅变化仍为一次 1316640 字节。扁平截图估算不能代表实际多图层传输、UIKit 耗时或显示帧率。

## 2026-12-18 13:51:31 UTC+08:00

对照固定版 Unicorn 的 gen_clrex 和 translate.c，A64 的 CLREX 将 CPUARMState.exclusive_addr 置为全 1。改为在 Unicorn 内提供同一操作，宿主切换到另一个已保存的线程后、恢复客体运行前执行。移除过去只为 CLREX 创建的一整颗模拟 CPU、代码映射和两次额外上下文拷贝。继续使用引擎自身的字段定义，不依赖外部硬编码偏移。

Windows x64 复用临时 workqueue 变体重复 5 万次工作线程请求，旧新新旧两轮分别为 0.500、1.290、0.270、0.452 秒和 0.476、0.276、0.259、0.454 秒。保留新版首次慢值，旧版中位数 465 毫秒，新版 273 毫秒。该样例进程的峰值工作集约 27.5–27.8 → 8.3 MiB，峰值提交约 44.1–44.3 → 23.8 MiB。这些数字只适用于调度压力样例。

真实 iOS 系统库的 LDAXR/STLXR、LDAXP/STLXP 跨线程改写再恢复及重新预订、dispatch、定时器、pthread 创建和回收、互斥与条件变量，arm64e 线程两项、工作队列和执行限制共 10 项通过。x64 和 ARM64 宿主构建成功，ARM64 未上机。

## 2026-12-18 13:55:12 UTC+08:00

固定版 Unicorn Windows 的 TCG 缓存按 4 MiB 分批提交，结尾原先用 base_end - base 回算，实际仍是一整个批次。按剩余预留长度截断 VirtualAlloc 请求。独立签名器已经直接调用 PAC helper，WSM 的 FP/SIMD 辅助 CPU 只执行单条指令，两个辅助实例在配置 CPU 之前通过 uc_ctl_set_tcg_buffer_size 使用 Unicorn 的 1 MiB 下限。主引擎保持默认容量。

临时 x64 对照程序分别使缓存失效并执行 10000 次单步加法，结果均为 10000。1 GiB 和 1 MiB 是读回的虚拟地址预留量，两次实测进程 PrivateUsage 增量分别为 6476 和 2924 KiB。默认宿主和复用现有 WSM DLL 的 x64 实验宿主均通过三种 arm64e 修复、RETAB 及数据指针认证正反例、FP16、arm64e 线程回归。默认宿主另过认证页、异常页与 PAC sysctl。双架构宿主构建及 PE 核对通过，ARM64 仅交叉编译。

Windows x64、iOS 27.3、Aidoku 0.9-4，--window-settings --reactivate 首帧 15.509 秒，点击设置至提交 12.960 秒，RGB e8644945aac7fcf9。最小化后复用窗口和显式激活至读回设置画面分别 185 和 99 毫秒。这是仍在运行的进程，未测进程退出后的恢复。单轮不能证明启动加速。

## 2026-12-18 13:59:53 UTC+08:00

应用详情可直接添加到当前用户开始菜单的 iUWP 目录。复用 --open 和原有快捷方式发布逻辑，保留尺寸，不固化临时授权。过滤非法名称与设备名，拒绝覆盖同名文件。英文运行状态在最小窗口宽度下曾超出 7 像素，收窄详情边距后中英文布局与临时目录 .lnk 回读、同名保护和权限测试均通过。build-library.ps1 -Arm64 已发布 x64 与 ARM64，未修改真实开始菜单或在 ARM64 实机验证。

## 2026-12-18 14:02:37 UTC+08:00

应用库和 --open 遇到桌面窗口时优先按 ipa.py 既有标识散列查找数据目录，跳过重解析点，由宿主复核文件身份与窗口所属程序。未命中仍经原启动器完整校验。扩展 Aidoku --window-settings 的可选 --shortcut 测量，用同一个设置页验证原进程、尺寸及标签。x64 单次前后对照从创建 WPF 进程到设置页读回由 906 ms 降至 690 ms，直接激活 169 / 171 ms，不含 Shell 查找链接，不等于退出后重启。最新冷启动 15.757 s，点击到提交 13.455 s，仍需优化。中英文离线测试、双架构发布和 x64 Aidoku 验证通过，ARM64 未实机运行。

## 2026-12-18 14:09:42 UTC+08:00

针对 P0 间接分支查找，试验 Unicorn 每槽保留一个被挤出的目标。临时 remap 样例每轮交替调用一百万次，旧版 357 / 319 ms，首版 202 / 202 ms。但 x64 Aidoku 0.9-4 设置页对照，原版、交换槽位版、仅未命中时查找版首帧分别 15.612、16.208、16.614 秒，点击至提交 13.094、13.147、13.473 秒，RGB 相同。未见真实收益，已撤回两种缓存改动并重建 x64。保留可执行重映射样例中两个地址故意冲突的交替调用，验证覆盖后代码值。原宿主重建后通过 8 项重映射、权限、故障及执行限制测试。

--profile-guest 现按阶段保留具体 PC，列出最热 4 KiB 区域与各自最常采到的翻译块。离线回放旧 Aidoku 启动前 25 秒和第 28 至 51 秒，共 11571 与 11122 个样本。libobjcMsgSend.dylib 的 0x188000000 区间分别占 5.7% 和 4.5%，两段峰值 PC 均为 0x188000800。旧记录按时间近似分段，不能据此推算实际函数耗时。

## 2026-12-18 14:15:32 UTC+08:00

复查 Aidoku 旧采样地址，objc 消息派发和 Swift 引用计数里有连续短块。复用 Unicorn 的 TCG 和单一预算回调，把翻译块入口的预算溢出与退出标志合并为一次分支。只有触发时才进入 helper，在原有 PC 同步之后按需执行预算回调，再检查退出并沿用原有现场恢复。普通引擎仍用原版入口，访存检查不变。

Windows x64 临时固定 131072 个连续短块循环 64 次，旧新新旧均返回 42，四次进程峰值提交为 103.03、95.03、95.03、103.04 MiB，耗时为 1.278、0.981、1.044、1.200 秒。额外启用采样获得 387 个不同的块 PC，均在预期代码区。执行上限、超时、工作队列、故障、权限、重映射、媒体预算、认证页、PAC sysctl 与 arm64e 线程共 13 项通过。Windows x64 和 ARM64 均重建并核验 PE，ARM64 未上机。

iOS 27.3 Aidoku 0.9-4 隔离窗口，旧新版首帧 21.505 / 18.712 秒，点击到提交 28.948 / 13.373 秒，设置页 RGB 均为 e8644945aac7fcf9。轮询进程峰值提交约 1332.54 / 1303.64 MiB。旧版耗时明显偏离此前约 16 秒与 13 秒的基线，单轮不能证明真实点击加速。保留改动主要依据为短块重复测量与实际进程内存下降。

## 2026-12-18 14:19:54 UTC+08:00

复用 Win32 窗口激活使用的卷号和 FILE_ID_INFO，为每个已安装应用在创建窗口前设置进程 AppUserModelID。应用库和 PowerShell 脚本共用同一段 C# 代码，在发布临时 .lnk 前通过 IPropertyStore 写入对应属性。手动启动仍按原选项决定是否允许复用窗口，旧链接不改写，安装前创建的脚本链接保留原行为。

Windows x64 上中英文应用库测试通过 Shell.Application 读回开始菜单与自选位置链接的 ID，同一数据目录相同，不同目录独立。复用 ioswine SceneLifecycleProbe 和隔离桌面，在冷启动和重装到新版本目录后对比宿主读回值与真实脚本链接属性，身份一致，关闭、后台和 C 页恢复均通过。脚本参数与防覆盖回归通过，x64 和 ARM64 宿主及 WPF 应用库均已构建。未修改用户开始菜单，未目视核验 Explorer 分组或在 ARM64 实机运行。

## 2026-12-18 14:30:49 UTC+08:00

延续每个应用独立的任务栏身份。复用应用库的 PNG 与 ioswine Apple CgBI 解码逻辑，在导入时由 Pillow 重新编码 16 至 256 像素的十种 ICO 尺寸。shell.ico 位于客体包与数据目录之外，文件路径不随版本变化。安装清单记录摘要，更新和移除前核验原缓存，保留用户替换的同名文件和硬链接。WPF、开始菜单与 PowerShell 快捷方式共用图标路径。Win32 窗口按 DPI 加载大小图标，切换和关窗时销毁自有句柄。

Windows x64 临时导入 Aidoku 0.9-4，通过清单摘要、ICO 尺寸、实际 .lnk 的 IconLocation 和隔离桌面 WM_GETICON 回读验证，大小图标句柄均非零且不同。6 项图标解码、2 项目录元数据与图标更新、3 项安装更新与目录联接回归，以及脚本快捷方式和中英文 WPF 测试通过。x64 和 ARM64 宿主与应用库均已构建。未目视检查 Explorer 和 Alt+Tab，ARM64 未上机。旧安装需重新导入并重建链接，只有 Assets.car 的应用尚无图标提取支持。

## 2026-12-18 14:36:08 UTC+08:00

P3 文件隔离。在临时安装的 /App/title.txt 放入指向安装目录以外测试文本的硬链接，旧版 storage 客体正常读到 private1。只读挂载现在复用 /Data 的 mutations::Path 和 mutations::open，逐级固定目录句柄并拒绝重解析点与多重硬链接。保留只读描述符的共享限制，并检查挂载根目录最终句柄。trustd 系统路径映射字符串延长到文件打开结束。

独立 .cache/p3 构建 Windows x64 与 ARM64 宿主，ARM64 未实机运行。x64 的新增用例在拒绝链接后恢复普通文件，输出 public 1。另通过 Foundation、Foundation 目录枚举、数据操作、共享文件视图、文件映射、包目录枚举及文件身份，共 8 项。该检查用于客体文件描述符打开路径，不覆盖宿主启动时直接加载的文件，也不构成完整的不可信包沙箱。

## 2026-12-18 14:36:59 UTC+08:00

P1 连接式 UDP 客户端。参考 ioswine libsystem_kernel/src/bsd_sock.c 的 default_socket_proto，复用已有 iDroid Darwin Socket 翻译、Winsock 非阻塞句柄、调度器和 NECP 地址策略。只允许向已通过 connect 或 connectx 检查的对端收发。区分零字节数据报和 TCP EOF，按整包接收再处理短缓冲区、MSG_PEEK 与 MSG_TRUNC，超长发送直接报错。保留默认离线和回环地址限制。

在 .cache/p1 独立编译双架构宿主及现有 ARM64 internet、netcheck 和 socketpair 样例。Windows x64 定向运行 tests/network.py 五项测试通过，涵盖 IPv4/IPv6 UDP、禁网与回环限制、TCP 非阻塞收发、半关闭与进程内唤醒。未向外部地址收发数据，未在 ARM64 实机验证。暂未支持未连接逐包寻址、接收来源地址和监听。真实应用仍只有 Aidoku 本地样本，未将样例计入五款真实应用验收。

## 2026-12-18 14:37:09 UTC+08:00

补齐 README 中连接式 UDP 的功能范围、回环验证和仍未实现的功能，修正旧版仅 TCP 的表述。与 38f2636 的实测范围核对，未改运行时。

## 2026-12-18 14:40:11 UTC+08:00

P4 复用 ioswine 在客体内安装 WebKit 桥的方式和系统已加载的 JavaScriptCore。仅对显式设置 IUWP_WEBKIT_LOCAL_JS=1 的可信应用，在 URL 为空且未加载的 WKWebView 中使用每个视图独立的 JSContext。主队列异步执行，保留用户代理查询，支持标量结果、无回调脚本、异常及后续恢复。没有 DOM、网页加载、WebContent 隔离或独立脚本超时，耗时脚本会阻塞客体主线程。

实测 iOS 27.3 的 JavaScriptCore 读取 CNTVCT_EL0 时，Unicorn 的 EL0 模式抛出异常 1。仅对该异常下的两个指定 MRS 编码返回 iDroid commpage 同源的 24 MHz 计数及频率。不会改变无陷阱的直接模式计数器。独立 x64 宿主、客体桥构建在 .cache/p4，Firmware.test_webkit_agent 通过了时钟与 Darwin trap 一致性、异步标识查询、脚本求值 42、异常后恢复、双视图隔离。Runtime 的故障、预算和 commpage 回归均通过，临时非法 MRS 仍返回 125。ARM64 未实机运行。

## 2026-12-18 14:42:13 UTC+08:00

P0 持续拖动。复用 ioswine 窗口分层与原有指针队列，随提交画面发布客体取走的触点和按下序号。按住期间按新画面的已处理位置重新计算未绘制位移，半尺寸拖动画面也报告列表范围。动画、遮挡和取消手势仍结束预览。Aidoku 设置列表初始上行程只有 33 像素，折叠大标题后曾丢失反向行程，现与滚轮共用展开时的顶部记录，越界后只预览返回方向。

原 eb6b972 在半尺寸帧后反向拖动超时，新版通过反向、向上、取消以及原有列表遮挡测试。Windows x64 和 ARM64 宿主、UIKit 桥已整合构建，ARM64 未上机。正式 x64 宿主在 iOS 27.3 Aidoku 0.9-4 的 --window-settings --drag-preview 中，在下一帧到来前 48 毫秒读回反向位移 +58 像素。包含 35 毫秒主动等待和读图，不能推断显示器帧率。首帧 16.855 秒，设置点击到提交 14.152 秒，仍未达到目标。

P1、P3、P4 并行提交已整合，重建 internet 和 netcheck。主线通过连接式 UDP、网络权限、应用包外硬链接拒绝、WebKit 客体执行与计时器检查。P3 保护首次整合拦截了测试系统中的 libobjc-trampolines.dylib。保留保护，将 .cache/sysroot 的 49 个非 dyld 缓存多重硬链接共 374458315 字节逐个复制并比较 SHA-256 后换成独立副本，未改其他目录的链接内容。更新 README 记录只读挂载要求、可信应用脚本开关和拖动测量范围。

## 2026-12-18 14:44:51 UTC+08:00

P4 扩展未导航 WKWebView 的可选客体 JavaScriptCore 桥。在应用脚本运行前保留私有转换函数，先复制普通对象和连续数组的可枚举自有数据，再转成 Foundation 返回值。限制深度 16、节点和枚举键各 1024、键与字符串共 65536 个 UTF-16 单元。重复引用按展开后的节点计数。循环、稀疏数组、访问器和超限结果通过 WKErrorDomain 5 拒绝，不会将原始 JSValue 交给应用。未改变默认关闭、视图独立、主队列异步与无 DOM 的边界，不限制脚本本身的运行时间和内存，代理对象仍可能运行自定义逻辑。

在 .cache/p4 构建独立 UIKit 桥，Windows x64 宿主和 iOS 27.3 的 Firmware.test_webkit_agent 通过。覆盖嵌套字典与数组、共享子对象、循环、深度、长度、稀疏和共享展开超限、拒绝 getter 且未触发其副作用、重写全局内建函数后的正常回传。原有时钟、标识、异常恢复及双视图隔离通过。未在 ARM64 实机验证。

## 2026-12-18 14:45:27 UTC+08:00

P1 第二个真实应用的离线核验。仅从 https://github.com/ish-app/ish/releases/tag/builds/494 获取官方资产 109072757 到 .cache/p1，未安装、运行或提交 IPA。此旧发布没有独立 digest，tests/ish.py 固定本次观测的 SHA-256 74b22a209340c5dc6e94975d8c07e4814ae2299dfe0b62cfa22640090d80f36c。另用本机 OpenSSL 和 Apple 官网根证书核对主程序 CMS，按发布时间、通用用途并忽略 OpenSSL 不认识的关键扩展时通过。签名证书 Theodore Dubois (CK5SXRTBR7) 已于 2023-12-28 到期，这不代表当前 Apple 信任或可安全运行。

执行 .venv/Scripts/python.exe -B tests/ish.py .cache/sysroot .cache/p1/iSH-494.ipa。复用 iDroid 预检确认 app.ish.iSH 1.3.2 arm64 minOS 11.0 cryptid=0。核对主程序 CodeDirectory 的 254 个代码页、特殊槽和 85 份资源的 SHA-256，17 个直接依赖都匹配本机 iOS 27.3 dyld 镜像索引。模拟替换代码页、term.js 和错误 IPA 均被拒绝。未核验所有传递依赖、插件独立签名或运行时功能。真实终端仍需 WKWebView 本地 HTML、JavaScript 消息处理、group.app.ish.iSH 存储与 shell I/O，未计为主操作验收通过。

## 2026-12-18 14:45:50 UTC+08:00

P3 应用镜像加载隔离。旧宿主在安装包主程序有第二条硬链接时仍执行至返回 56。现在带 --home 启动的主程序、直接加载的嵌入库和 /Runtime 注入库均复用 inbox::directory 与 mutations::open 逐级检查目录和目标文件。保持原始路径中可见的联接点，从验证过的同一文件句柄读取，再交给 ioswine 选择 Mach-O 切片。保留系统 dyld、共享缓存与 trustd 的加载路径，未修改固件。

.cache/p3 中的 Windows x64、ARM64 宿主均构建通过。x64 新用例覆盖普通程序、主程序和嵌入库的多重硬链接、Frameworks 目录联接、运行库硬链接及还原后再次启动。另通过挂载只读硬链接、嵌入依赖、初始化器、链式指针、两种运行库签名拒绝、Foundation 目录枚举、文件映射和安装更新，共 10 项。ARM64 尚未实机运行。本次限定为直接读取应用代码时的文件边界，未解决运行期间其他进程替换整个目录的全部情况。

## 2026-12-18 14:48:29 UTC+08:00

P0 修复初次滚轮绘制尚未提交时反向输入丢失预览的问题。复用窗口输入队列的合并规则，按批次记录滚轮序号和总增量，同一批次从原始位置限幅。即便预览暂时抵消到零，仍保留记录至确认或超时。收到含前一次滚动的新画面时，只将下一批尚未显示的增量应用到新列表范围。遮挡、尺寸变化、输入顺序不明时交回 UIKit。

x64、iOS 27.3、Aidoku 0.9-4 新增 --wheel-inflight。856081a 在第一帧到达后反向位移为 0，新版为 +52 像素。整合 --wheel-overlap 对照，后续补帧期间反向也保持 +52，返回顶部通过。首帧 17.106 秒，设置点击到提交 13.465 秒。补充防止残留 WM_TIMER 从旧位置插值的处理后，重新构建双架构宿主，通过指针批次、持续拖动和列表遮挡回归，未再跑整套 IPA。ARM64 未上机。

已重建 UIKit 桥并整合并行提交，实际挂载镜像链接和 JavaScriptCore 对象回传测试通过。iSH 494 完成静态核验，未运行或计入主操作通过数量。

## 2026-12-18 14:51:40 UTC+08:00

P3 私有 trustd 邮箱修复。服务端已在时限内提交回复，应用调度器尚未收取时，后续请求过期或服务退出会让前面的回复也变成失败。现沿用既有票据和 Mach 单次发送权，只允许关闭后的客户端按先后顺序取回已完成部分。未完成、迟到、新请求继续拒绝，票据不匹配时废弃整个队列的剩余结果。未引入宿主信任回退。

旧版 trust_wire 在排队过期用例返回 120，trust_ports 在关闭后收取回复时第 238 行失败。Windows x64 独立重建两个测试及宿主后通过，包含错序票据、端口销毁、完成前关闭、完成后关闭和异步接收唤醒。另通过本地 TLS.test_broken_daemon_does_not_fall_back，损坏服务仍拒绝请求。本项没有运行公网连接和 ARM64 实机。

## 2026-12-18 14:52:02 UTC+08:00

P4 离线检查 iSH 494 的 term.js，只读取消息调用方式，未执行 IPA。复用可信应用显式开关和客体内的 JavaScriptCore 桥。镜像 WKUserContentController 的普通注册、按名移除及全部移除操作，保留原生 WebKit 调用。未导航视图在每次脚本运行前同步名称，window.webkit.messageHandlers[name].postMessage 在发送时执行有界数据复制。每批最多 16 条，执行结束后按顺序回调客体主队列上的原生处理器，即使脚本没有 completion 也会交付。没有导出原生处理器到 JS。

Windows x64、iOS 27.3，独立 .cache/p4 UIKit 桥与宿主，Firmware.test_webkit_agent 通过。验证发送后修改参数不影响结果、消息顺序、循环值拒绝、跨视图隔离、旧处理器引用失效和超出上限时前 16 条仍交付。回调参数是提供 name、body、webView 的客体桥对象，未实现 WKScriptMessage 精确类身份、frameInfo、指定 content world、reply、DOM 或网页加载。未在 ARM64 实机验证。

## 2026-12-18 14:52:39 UTC+08:00

P1 为 NSFileManager 的 containerURLForSecurityApplicationGroupIdentifier: 增加可选兼容桥，参考 ioswine libsystem_kernel/src/containermanager.h 的私有 AppGroups 布局。仅加载 UIKit 桥且显式传入 --guest-env IUWP_PRIVATE_APP_GROUP=group.app.ish.iSH 等有效单个组名时安装。组名以 group. 开头，限 127 个 ASCII 字符，仅允许字母、数字、点、下划线和短横线，拒绝连续点和尾点。只返回显式配置的精确名称，路径始终从配置构造，使用当前安装自己的 /Data/Library/SharedResources/AppGroups，不读取 IPA 声明授权、不增加宿主挂载、不共享其他应用的数据。未实现 containermanagerd、跨应用 App Group、扩展进程或 NSUserDefaults suite。

Windows x64、iOS 27.3，复用 ioswine ControlProbe 清单和现有桥构建脚本，用 .cache/p1 独立宿主和桥运行 tests/groups.py。可信 ARM64 客体在未注册桥的对照组退出 12，注册后五次启动验证首次写入、重开读取、默认不开启、错误配置拒绝、另一安装同组名独立写入，另测未授权名称和路径穿越查询。未运行 iSH，未在 ARM64 实机测试。

## 2026-12-18 14:54:35 UTC+08:00

在客体复用 org.iuwp.display 的 Mach 发送权。宿主在创建任务时固定该端口，轮询和每次提交无需再经 bootstrap 查询。原子发布成功的查询结果，释放并发重复取得的权利，查找失败可重试。继续按请求创建和销毁回复端口，隔离超时后迟到的回复。曾尝试降低 UIKit 窗口检查频率，实测未见收益，已撤掉。README 补充私有应用组、WebKit 消息和 trustd 回复边界。

Windows x64 重建含 P1/P4 的客体桥。Lifecycle.test_print_client 通过，验证 ioswine TapLamp 缩放、点击、退出期间只有一次显示服务查询。关宿主追踪、开客体帧计时，同一版本桥只更换 submit.o，首帧后 8 秒两次均记录到累计 14 帧，进程 CPU 用时旧版 1.594 秒、新版 0.469 秒，单次对照仅供参考。Aidoku v0.9-4 真窗口测试通过，首帧 16.778 秒，点击设置至提交 13.809 秒，松开至开始合成 12.695 秒。滚轮两向预览 33/40 毫秒，实际提交 443/400 毫秒。未达到启动、点击或持续滚动目标，未测 ARM64 实机。

## 2026-12-18 15:03:01 UTC+08:00

精简 Unicorn 2.1.4 的 A64 翻译块入口。用 TCG 零扩展读取 icount_decr.u16.high，将退出符号位送入已有指令溢出掩码的第 15 位，省去一次单独的 32 位掩码。仅合并到分支判断，预算寄存值和回调判断不变。Windows x64 和 ARM64 均构建并核对 PE，ARM64 未上机。x64 通过 12 项执行边界、工作队列、故障、权限撤销、重映射、媒体预算、认证页和 PAC sysctl 回归。131072 个短块循环 64 次，旧新新旧均返回 42，耗时 0.910、0.833、0.831、0.856 秒，峰值提交约 95 MiB。结果仅供参考。

P0 在临时构建复核此前撤回的两路跳转缓存，前 67108864 次查询有 2660240 次第一槽未命中，第二槽仅取回 656618 次。Aidoku 设置页点击到提交 13.738 秒，未保留额外缓存。另用最终补丁及临时 QPC 计时版 translate-all.c，分别累计 gen_intermediate_code 和 tcg_gen_code 至 encode_search 完成的耗时，每 4096 个成功块记录一次。iOS 27.3 Aidoku v0.9-4 首帧 17.779 秒，最近记录为 393216 块，生成中间码和机器码含搜索表共约 3.021 秒。松开到合成 12.565 秒期间新增约 135168 块，两段分别约 0.249 和 0.825 秒，约占此阶段 8.5%。合成到提交 0.348 秒，设置页 RGB e8644945aac7fcf9。计时有分批误差和额外开销，其他时间仍包括实际执行、调度与系统调用。未证明应用端提速。计数和计时仅在本地实验副本，正式宿主没有新增跟踪。

## 2026-12-18 15:09:06 UTC+08:00

P0 复用 inbox::directory 的逐级句柄校验，Files 按应用包、系统目录和运行库三个只读挂载路径惰性保留已验证的宿主目录链。失败时释放部分句柄并允许重试。每个客体路径仍逐级打开，末端仍检查重解析点、硬链接及权限，不缓存文件、元数据或失败结果。/Data 和独立程序所在目录沿用原路径。重新挂载或销毁 Files 时释放。代价是使用期间 Windows 可能拒绝移动或删除这些根目录及上级目录，README 已注明，版本更新仍走新目录。

Windows 10 x64，iOS 27.3 Aidoku v0.9-4。临时宿主对 interrupt、process.invoke、schedule、waitForEvent 分段计时，每 50 个客体采样点输出累计值，据帧标记取前一批，阶段边界约有 0.1 秒误差。开启相同计时的前后单轮对照中，首帧前 stat64/open/openat 合计从 4.175 降到 1.227 秒，松开至合成从 1.972 降到 0.578 秒。两阶段调度约 58 和 72 毫秒，均未进入空闲等待。首帧 17.914 → 14.855 秒，点击设置至提交 13.689 → 12.092 秒，设置页 RGB e8644945aac7fcf9 一致。正式宿主没有额外计时，首帧 15.848 秒，点击至提交 12.136 秒，滚轮两向预览 34/42 毫秒，实际提交 436/400 毫秒。仍未达到目标。

x64 和 ARM64 宿主构建及 PE 核验通过，ARM64 未上机。扩展并通过 inbox 测试，核对根目录缺失后重试、运行中拒绝移动挂载根、子目录替换和硬链接拒绝、替换后重新读到新内容及退出释放。IPA 的包内硬链接、挂载镜像链接、数据目录链接、正常更新及失败更新五项通过。

## 2026-12-18 15:15:48 UTC+08:00

P0 复用固定版 Unicorn i386 后端已有的 x64 SIB 编码器。A64 数据访存的地址输入由 L 约束排除两个临时寄存器，TLB 命中时让 L1 取地址增量，读写指令直接使用 L1 加原地址寄存器。移除比较与条件跳转间的寄存器复制，未命中时用标签保存的原地址寄存器准备第二个调用参数。原有跨页、权限、访存钩子和退出检查保留。新增编译期位宽检查。改动只进入 x64 生成器，Windows ARM64 后端本轮未改、未重建。

扩展已有 machvm，对页内与跨页两处非对齐 64 位读写独立核对字节并修改后读回。查看 Zig 生成的 A64 汇编确认两处使用 str/ldr。正式 x64 重新构建通过 16 项运行时与缓存定向回归，WSM compare.check 同样返回 MVM 和退出码 0。临时 67108864 次地址依赖读取，旧新新旧两组，试验构建中位数 314.8 → 292.8 毫秒，正式构建复查中位数 311.4 → 295.2 毫秒。普通两百万次栈读写差异小。临时替换同一补丁生成的 tcg.c 对象，iOS 27.3 Aidoku v0.9-4 首帧 13.893 秒，设置点击至提交 12.350 秒，两向滚轮预览 34/41 毫秒，实际提交 435/421 毫秒，设置页 RGB e8644945aac7fcf9 一致。上轮正式宿主为 15.848 和 12.136 秒，单次数据不能证明应用提速，切页仍慢。

## 2026-12-18 15:20:59 UTC+08:00

P0/P2 Win32 窗口直接接收主触点与笔尖的 WM_POINTER 消息，复用现有 ioswine 单指事件、列表预览和队列。按 Microsoft Learn 的 WM_POINTERUPDATE 与 GetPointerInfoHistory 说明，接收窗口完整处理此指针流，避免同一次操作重复生成鼠标手势。屏幕坐标转入客体视口，忽略黑边按下，捕获中越界时夹到边缘。每次最多读取最新 64 个点，按从旧到新在一次加锁中提交，保留首尾各两点及时间差，读取失败时回退到消息坐标。鼠标和原生触点分开编号，第二根手指与无关捕获变化不会打断已有手势。捕获丢失或系统取消按 CANCEL 处理，不触发 UP。

Windows 10 x64 与 ARM64 翻译宿主构建成功，核对 PE 和 GetPointerInfoHistory 导入。Windows 拒绝用 PostMessage 模拟 WM_POINTER（错误 1002），未向系统注入触摸。改用 tests/pointer.cpp 的合成历史和消息参数验证主触点、负坐标、越界、90 条历史截断、样本次序和时间差、其他指针干扰、捕获丢失、取消和 ID 复用。隔离桌面 Lifecycle.test_list_preview、test_live_drag、test_print_client 通过，覆盖鼠标预览、拖动和真实 UIKit 控件点击。尚未用物理触屏、笔或 ARM64 实机验收，不支持多点或笔压。

## 2026-12-18 15:28:46 UTC+08:00

P2 桌面键盘编辑。复用 ioswine 键盘桥在主线程查找当前焦点及 EditProbe，扩展原 160 字节消息与 --key 脚本，保留滚轮和剪贴板授权校验。UITextField、UITextView 支持左右方向、Home/End 和 Shift 伸缩选区，按控件记录向前选区的数值范围。Home/End 按文档首尾处理。Windows 收到输入法组合开始消息后暂停派发这些键及 Delete，组合结束或焦点离开时清除状态。客体处于 markedTextRange 时也跳过。Delete 不自动重复，拒绝改动只读控件。实测 characterRangeByExtendingPosition 在文末和连续表情处返回意外范围，最终按 NSString 的组合字符边界建立 UIKit 选区，删除前核对焦点和实际选区，文末直接返回。

Windows x64 和 ARM64 翻译宿主构建并检查 PE，重建客体桥。x64 iOS 27.3 的 EditProbe 输入中Ma🙂🙂ngo，验证删除中文、整枚表情和选区后精确恢复 Mango，检查文末 Delete 无动作、反向缩选和首尾移动。只读控件可选不可删，密码控件原有剪贴板保护通过。隔离 Win32 窗口的 Lifecycle.test_window_typing 实测左移、Delete、补字后恢复原文。输入队列、快捷键、内存剪贴板及两个启动脚本用例通过。私有窗口站不可用（183），跳过 Windows 剪贴板往返，未接触用户剪贴板。ARM64、真实中文输入法候选窗和双向混排未实机验证。

## 2026-12-18 15:35:11 UTC+08:00

### P0 在布局结束时合并连续滚轮的绘制

Aidoku 首次下滚的布局约 223 ms，随后单层绘制约 133 ms。复用 ioswine 快照的布局边界和显示端口，在分配位图之前只读查询队首。仅允许同坐标、未抵消的连续滚轮推迟绘制一次。保留 UIKit 已应用的偏移和刷新请求，下一次增量即使无效也补画。绘制已经开始时沿用宿主预览。

Windows x64 与 ARM64 交叉构建和 UIKit 桥构建通过。input.cpp 检查消息长度、只读重复查询、位置变化和增量抵消。x64 Aidoku 0.9-4 单次 --window-settings --wheel-inflight 验证两种反向时机和画面恢复。布局中反向跳过旧画面，从布局完成到取到反向输入 18 ms，绘制中反向则保留一帧并预览，区间 193 ms。两者输入时机不同。独立下滚提交 444 ms，首帧 14.505 s，设置点击到提交 12.133 s，松手到开始合成占 11.104 s。尚未达到日常交互目标，ARM64 未上机。

## 2026-12-18 15:40:54 UTC+08:00

### P0 缩短 x64 上 A64 用户态访存指令，记录两阶段峰值提交量

复查已有设置页采样，调度和空闲等待无法解释松手后的长间隔，主要耗时在 Swift 和系统框架的客体执行。复用固定版 Unicorn 多模式 TLB，x64 将快速描述符按相反顺序摆放，让 EL0 使用的第 0 项靠近环境指针。TCG 读取 mask 与 table 时两处位移各由 4 字节缩短至 1 字节。初始化、缩放、清理、受害缓存交换和代码生成统一换算下标。完整描述符、IOTLB、权限逻辑和 ARM64 排列不变。

Windows x64 用同一 UIKit 桥和 iOS 27.3 Aidoku 0.9-4 运行 --window-settings --compare 各一次。临时计数版读 PROCESS_MEMORY_COUNTERS.PeakPagefileUsage，首帧阶段进程累计峰值提交量 773.21 → 769.69 MiB，设置页阶段 1300.39 → 1292.15 MiB。首帧 13.869 → 13.707 秒，点击至提交 12.192 → 12.011 秒，松手至合成 11.143 → 11.001 秒，设置页 RGB e8644945aac7fcf9 一致。单轮时间差不能证明稳定提速。正式基准加入同一计数器，两个阶段均从进程启动累计，非工作集。单独用 16 MiB 分配验证正式读取函数，未再长跑。

x64 通过执行限制、匿名共享映射、内存建议、Mach VM、权限撤销、内存快照、重映射、可执行重映射、工作队列、故障和两项缓存按需映射共 12 项。x64 和 ARM64 重建并检查 PE 机型，ARM64 仅交叉编译。

## 2026-12-18 15:45:00 UTC+08:00

### P2 应用库同步快捷方式启动的窗口

原先只有本应用库发起的子进程进入运行列表。从开始菜单另开后，「打开」和一次性授权仍可选，实际激活旧窗口时却不会应用它们。现在复用快捷方式和宿主的卷号与目录文件 ID，在选中应用、应用库重新激活和前台每秒刷新时检查对应窗口属性。只读提示不决定窗口所有权，点击仍由原生宿主核对目录和可执行文件。发现正在运行即清除并禁用一次性权限，切回期间按应用防重复，旧窗口已退出时提示失败且不会自动冷启动。

Windows x64 运行 dotnet run --file tests/library-network.cs --artifacts-path .cache/library-ui -- --host-window。中英文布局和已有权限测试通过，中文额外用临时目录的真实隐藏宿主与 traps 客体，验证另一进程启动、未切换选择时自动更新、不同应用互不干扰、切回成功、超时退出后旧按钮不触发新启动。首次检查暴露了激活命令未退出按钮就恢复的问题，修复后通过。应用库已发布并核验 x64 与 ARM64 的 PE，未在 ARM64 实机运行，未改用户开始菜单或实际抢占前台。

## 2026-12-18 15:50:58 UTC+08:00

### P0 在 Direct2D 中复用 UIKit 列表平移前的纹理

沿用 ioswine 窗口快照、列表行程和分区损伤计算。上一帧底层已完整上传且常规变化估计至少 64 KiB 时，按距顶部位移、其次底部行程估计移动行数，逐行对照实际 BGRA。预计更新面积至少减半才用一张额外的同尺寸位图在 GPU 内复制固定区和重叠行，之后上传所有差异。复制失败保留原纹理与原更新区域，未绘帧不参与复用。尺寸变更、压平多层及目标失效时回收额外位图。CPU 合成路径不变。

Windows x64 隔离桌面上使用扩展的 present 窗口，初版前后对照上下滚动 20 行加 10×10 色块，上传各由 460800 降为 26000 字节，错误偏移仍上传 460800 字节。初版按底部行程推算，真实 Aidoku 设置页标题折叠时只推得 33 像素，临时样本逐行对照确认实际 52 像素，遂改用顶部距离优先并让样例两端行程变化不等。最终 x64 双向滚动、三层透明更新、预览与遮挡、半尺寸拖动均通过，另过 CPU 图层检查。双架构宿主已编译并核对 PE，ARM64 未上机，未强制模拟设备丢失。

iOS 27.3 Aidoku v0.9-4 390×844，临时宿主输出绘制统计，最终合成器与正式版相同。初版未复用时上下两次主更新各 1067232 字节，修正后下滚 159120、回滚 152464 字节，回到顶部差异为零，设置页 RGB e8644945aac7fcf9。上传量不包含 GPU 内部复制、客体绘制和 Mach 传输。两向客体输入至提交仍需 452 和 395 毫秒，首帧 15.255 秒，设置点击 12.219 秒，尚未达到性能目标。

## 2026-12-18 15:55:59 UTC+08:00

### P0 在滚轮偏移回调结束后提前接收同位置输入

复用队首查询和 ioswine 触摸历史的限量处理方式。第一次偏移成功、焦点窗口未变且队首仍为同一坐标的有效滚轮时，布局前最多再取一批，按 UIKit 当前视图重新命中。与旧布局后推迟绘制互斥，第二次移动被忽略也保留绘制。跟踪发现 Aidoku 短列表快速折返时，大标题在第一次偏移回调后仍处于展开状态。原顶端为 -148，回滚要求 -148，布局却把位置和新顶端同时改为 -115，导致 27545 个像素超出差异阈值。现在只在提前折返至记忆顶端、布局后正好贴住新顶端且没有拖动或减速时重试目标一次，再用原有逻辑修正过滚。

Windows x64、iOS 27.3、Aidoku 0.9-4。旧版临时计时从第一次客体输入到反向输入被取走约 287 ms，到合成提交约 636 ms。正式桥 --window-settings --wheel-inflight 增加偏移期间反向，三种时机的等待轮询改为 5 ms，其余测试仍为 50 ms。偏移期间反向对应时间 61 和 594 ms，两个偏移在一次快照布局标记前完成，内部仍有标题布局。布局和绘制期间反向从布局完成到读取反向输入各 19 和 185 ms。三种恢复画面均通过，设置页 RGB e8644945aac7fcf9，独立下滚与回滚提交 444 和 408 ms。单轮数据不等于物理输入到上屏延迟。重建 UIKit 桥并通过两份 Objective-C 源文件严格语法检查，未验证物理触控板或 Windows ARM64。

## 2026-12-18 16:00:34 UTC+08:00

### P1 退出前等待私有应用组偏好落盘

离线检查 iSH 494 主程序的选择器与组名，未运行该 IPA。可信 ARM64 客体实测 iOS 27.3 自带的 NSUserDefaults initWithSuiteName: 已能在当前安装的 /Data/Library/Preferences 下读写命名域，无需另写存储。旧桥仅等应用主域，复用 ioswine ControlProbe 的 UIKit 窗口，在退后台通知中修改已有组域后正常终止，旧版读回仍为 before。现在将通过私有组校验的唯一名称一并纳入原有退出检查，共用超时，不改 Foundation 写入、目录挂载和权限。

Windows x64 重建桥后，两项 groups 测试通过。临时跟踪确认后台等待期间 Foundation 将临时 plist 原子改名，随后检查通过才终止。读回 after-close，另一个键仍为 42。独立进程重启读回、同组不同安装 A/B 隔离、标准域隔离及非法名称回归通过。未指定组的 SceneLifecycleProbe 正常关窗和重开恢复通过，UIKit 与应用组源文件严格语法检查通过。未测 Windows ARM64、强制结束及跨进程组共享，未把 iSH 记为通过。

## 2026-12-18 16:05:26 UTC+08:00

### P1/P2 在桌面应用库选择私有应用组并沿用到快捷方式

沿用 tools/ipa.py 单个 ARM64 切片的加载命令扫描，按 tests/ish.py 已核实的签名容器读取 XML 权利声明。仅将最多 32 个符合现有 UIKit 桥语法的名称作为候选，不据此信任 IPA 或授予权限。WPF 详情在有候选组的 UIKit 应用旁提供中英文设置框，默认关闭。单个选择原子保存到安装目录下的 private-group.txt，位于版本与客体数据目录之外。应用库、开始菜单和快捷方式通过同一启动器在冷启动时复核当前版本，未声明时不传入，显式单次环境配置优先。应用更新保留设置，清除选择不删除数据。不改变网络、剪贴板或其他安装的权限。

Windows x64 中英文 WPF 测试验证选项可见性、默认值、选择回读、保存和清除命令及原临时权限逻辑。6 项目录与启动测试覆盖重复/非法名称、签名截断、未声明拒绝、更新前后参数、显式覆盖、清除和链接保护。启动参数测试拦截实际宿主调用。离线 iSH 494 检查提取 group.app.ish.iSH 与原核验结果一致，未执行 IPA。两架构应用库已发布并检查 PE，未测 ARM64 实机或真实开始菜单点击。不支持仅 DER 的组声明，也不提供跨应用共享。

## 2026-12-18 16:17:36 UTC+08:00

推进 P4 可信应用包内网页。复用 ioswine 的 ControlProbe 场景和系统 WebKitLegacy。根据 XNU 的 kqueue_workloop_params 接入显式工作循环创建、销毁和 kevent_id 存在性检查，限制每进程最多 4096 个显式引用。libdispatch 实际请求优先级 47 和策略 2，协作调度器只校验提示，未实现实时调度、CPU 配额、绑定线程或工作区间。补齐 getrlimit 的 RLIMIT_STACK，按主栈实际映射报告软硬上限，解决 JavaScriptCore 主栈检查失败。

从 iOS 27.3 同版 Cryptex 提取 WebCore.framework/Info.plist 后解决后台线程空指针，固件文件只留在本地。README 记录可复现命令。Windows x64 通过工作队列、资源上限、dispatch、dispatch_after、WKWebView 脚本桥和新增 WebCore DOM 测试。Foundation 读取包内 index.html 后用 UIWebView 的 loadHTMLString:baseURL: 加载相对路径 term.js，主线程完成回调读取到 ready 42。直接 loadRequest: 打开文件仍失败，未验证页面可见性、WKWebView 文件导航或 iSH。Windows ARM64 仅交叉编译通过。

## 2026-12-18 16:27:58 UTC+08:00

P4 将系统 WebKitLegacy 路径接入 WKWebView。参考 ioswine 的客体桥方式，复用其 UIKit 命中测试、ControlProbe 场景和现有脚本消息转换。IUWP_WEBKIT_BUNDLE_DOM=1 默认关闭，仅允许可信应用显式授权读取主应用包根目录时加载包内 UTF-8 HTML。嵌入 UIWebView 并跟随宿主视图缩放，加载完成后取得 WebCore 页面上下文，用于 DOM 回读和消息转发。导航令牌只供匹配回调。

样例的原生触摸没有触发网页 click。只将命中桥接页面且无移动的抬起换成按视口定位的 DOM 单击，取消相应 UIKit 触点避免二次激活。脚本改色后 CALayer 仍显示旧缓存，因此在页面子树内标记重绘。未修改第三方源码。

重建客体桥，在 Windows x64 和 iOS 27.3 本地镜像运行 Firmware.test_webcore_dom、test_webkit_agent、test_unmodified_taplamp、test_button_drag，四项通过。网页用独立 term.js 写入文字，检查拒绝单文件授权、URL 和加载状态、主线程回调、DOM 内容、点击仅回传一次消息及截图中心变色。未运行 iSH，未测 Windows ARM64 实机。系统内部上下文与版本有关，缺少 WebContent 隔离和逐资源权限控制，不能用于不可信内容。尚未覆盖页面初始化和定时消息、跨页导航、完整触摸序列或真实终端。

## 2026-12-18 16:33:50 UTC+08:00

推进 P4 网页初始化和异步消息。iOS 27.3 的 UIWebViewWebViewDelegate 会在主文档脚本前执行 didClearWindowObject。保留原回调，只对显式启用包内 DOM 的目标页面提前安装已有的 JavaScriptCore 消息桥。队列从空变为有消息时唤醒主队列，复用原有的结构化复制和 16 条积压限制。信号弱引用视图，页面更换时断开旧信号，回调途中重新导航也会停止投递旧队列。定时消息交付后刷新网页子树。

重建客体桥，Windows x64 和 iOS 27.3 固件运行 Firmware.test_webcore_dom 与 Firmware.test_webkit_agent 通过。复用应用包样例验证初始内联脚本连发消息、处理器换页后丢弃旧消息、新页外部脚本启动、主线程回调顺序、DOM 回读、单击和 50 毫秒定时消息。定时器改色后检查最终像素。未运行 iSH，未验证 Windows ARM64 实机。依赖内部系统回调，其他系统版本可能只能等加载完成再接入。仅适用于可信本地内容，未覆盖子框架、网页自行导航或完整 WebContent 隔离。

## 2026-12-18 16:39:07 UTC+08:00

P0 用已有 Aidoku 启动与窗口日志定位重复目录查找。沿用 MountRoots 和原有 NT 句柄检查，仅对系统挂载按需固定 System、System/Library、其下 Frameworks 与 PrivateFrameworks、System/Cryptexes 五个目录。每次仍检查其余路径和最终文件，失败不缓存，重新挂载释放句柄。Windows 在使用期间可能拒绝移动这些目录，已在 README 提醒。

临时回放 build/aidoku-sample-window.log 的 6565 条 /System/ 路径，统一按只读元数据打开，旧新新旧四轮返回码逐条相同。mutations::open 中 NtCreateFile 调用 24268 降到 8054，耗时依次 1.533、0.329、0.342、1.531 秒，计数仅在本地实验副本。Windows 10 x64 和 ARM64 交叉构建、PE 核对通过，ARM64 未上机。inbox 覆盖缺失后重试、框架替换、硬链接拒绝和重挂载释放，IPA 数据目录链接、包内硬链接和挂载镜像链接三项通过。

同一 UIKit 桥、iOS 27.3 和 Aidoku v0.9-4，tests/aidoku_benchmark.py --compare 先旧后新各一次，干净安装首帧 15.231 → 13.538 秒，RGB 均为 2aa48373ea2ce1b3。未清空 Windows 文件缓存，单轮差异不能证明稳定提速，距 5 秒目标仍有差距。

## 2026-12-18 16:41:08 UTC+08:00

在本地 .git/hooks/post-commit 配置提交后自动推送，用当前完整分支引用更新 origin 同名分支。跳过分离 HEAD，不强推，推送失败时保留本地提交并输出重试命令。用临时裸仓库核对 master 和新建分支的提交哈希。钩子仅在当前仓库生效，不随克隆分发。

## 2026-12-18 16:50:27 UTC+08:00

P0 复查 Unicorn 翻译缓存。试验用稀疏二级页表定位 dyld 物理槽，并引用进程内当前权限。临时 4096 页轮访 1048576 次，旧新新旧约 948、801、817、968 毫秒。但 Windows x64 同一 Aidoku v0.9-4 设置页两轮交换顺序对照，旧版首帧 13.367 / 17.144 秒、点击到提交 12.519 / 13.330 秒，新版首帧 12.581 / 29.950 秒、点击到提交 16.097 / 20.338 秒，设置页 RGB 均为 9f0142992a3b1939。计时波动大，切页两次均较慢，撤回页表实验。

保留另一处改动。protectPages 仍验证整个范围，当前权限或最大权限按调用模式逐页比较，全部一致才跳过后续操作。避免重复调用宿主保护、拆分内存区域和清空 Unicorn 虚拟 TLB 与跳转缓存。扩展稀疏缓存客体检查反向调页、跨页写入、权限不一致以及单独降低最大权限。x64 和 ARM64 宿主构建并核对 PE，ARM64 未上机。缓存、媒体、最大权限和重映射共 8 项定向回归通过。

临时客体对同一已驻留只读页重复申请相同权限 5000 次，旧新新旧全进程耗时 97.3、49.9、47.6、86.5 毫秒。最终 x64 无窗口 Aidoku 首帧冒烟 20.261 秒，RGB 2aa48373ea2ce1b3 一致。微测不代表实际应用，未证明端到端提速。

## 2026-12-18 16:52:03 UTC+08:00

新增 [CPU 翻译与后端并行研究指南](docs/cpu-translation-research.md)。把 Rosetta 2 的公开设计、Unicorn 与 WSM/Dynarmic 实测、已撤回的缓存实验和候选方案分开记录。按耗时归因、返回预测、Dynarmic、预翻译、原生函数、其他 x64 后端和 ARM64 真机拆分任务，附最小对照命令和交接模板。已核对仓库相对链接及 Aidoku 基准参数。仅修改文档，未重跑应用或改变后端。

## 2026-12-18 16:55:09 UTC+08:00

P0 桌面滚轮预览沿用现有列表纹理、边界约束与 UIKit 最终位置。启用 Windows 动画时，按需创建高分辨率单次计时器并加入窗口事件等待。立即移动第一步，后续按输入起点计算 60 Hz 时间点，延迟时跳过过期位置，结束、反转或画面重定位时取消计时。不可用时保留 WM_TIMER 回退，不修改全局计时器精度。开启 IUWP_FRAME_TIMING=1 后记录预览绘制结束时刻与位移，现有 Aidoku 基准按连续不同位移统计绘制间隔。

Windows x64 与 ARM64 宿主构建并核对 PE，ARM64 未上机。x64 隔离桌面，iOS 27.3、Aidoku v0.9-4、390×844，--window-settings --wheel-preview 验证双向位移、底部标签栏不动和回滚复原。下滚与回滚分别绘制 8 / 9 个不同位置，首幅 3.3 / 4.5 ms，间隔中位数 17.0 / 16.7 ms，最大间隔 19.1 / 17.4 ms。这是从窗口开始预览到绘制结束的计时，不含输入排队与显示器上屏。UIKit 取到输入至提交仍为 590 / 397 ms，首帧 16.536 s，设置点击到提交 13.001 s。本轮没有测旧版绘制间隔，也未验证持续 60 FPS。

## 2026-12-18 16:59:31 UTC+08:00

桌面 UIKit 空闲补帧在布局和动画采样后、分配位图前复用同位置滚轮队列检查。若用户又滚动，保留当前偏移和待补帧次数，跳过一次过时绘制，下一轮强制绘制以免连续输入饿死提交。已开始绘制的补帧仍按原有路径提交。

重新编译 ioswine snapshot 和桥接库，在 Windows x64 用 Aidoku 0.9-4 跑 --window-settings --wheel-overlap --wheel-inflight。首次测试把第二个窗口误当第二帧，改为按 compose 区分帧后通过。补帧采样标记到反向输入取出 16 ms，未绘制过时窗口，已开始绘制时从 painted 到取出 20 ms，列表折返复原。单次首帧 15.634 s、设置点击至提交 14.162 s、反向滚轮至提交 541 ms，仍未达目标。未测 Windows ARM64。

## 2026-12-18 17:03:19 UTC+08:00

沿用只读固件的 MountRoots，为 /System/Cryptexes/OS/System/Library 的三个下级目录单独保留验证后的句柄。Aidoku 旧日志里框架反复沿这棵树查询日志配置。只在完整前缀匹配时逐级打开，仍检查重解析点，保留主系统目录与 Cryptex 的区分，每次重新解析 Preferences 和末端文件，挂载切换会释放句柄。README 已说明移动限制。

Windows 10 x64 临时将 build/aidoku-reading.err 中这 461 条路径依次交给 Files::open 只读回放。旧、新、新、旧耗时 177.9、27.0、25.8、181.2 ms，各轮均为 461 次 ENOENT。Inbox 回归通过，覆盖主目录同名文件、缺失后新建、下层目录移走、挂载切换释放。重建 x64 宿主并运行 Aidoku 0.9-4 设置页，首帧 16.906 s，点击至提交 14.021 s，其中松开至合成 12.795 s，RGB 9f0142992a3b1939。单轮未证明端到端提速，主要耗时仍在合成前。未测 Windows ARM64。

## 2026-12-18 17:10:00 UTC+08:00

针对 Aidoku 既有采样中约 95% 命中的间接跳转，沿用 Unicorn 2.1.4 翻译块缓存。普通 A64 状态直接使用传入的 env，命中时只读一次缓存，未命中或涉及单步、动态分支类型时尾调用完整查找，未命中会重查一次。两条路径共用状态判定和匹配函数，包括代码地址、上下文、跟踪状态、集群、编译标志及 CF_INVALID。x64 实际反汇编命中路径从保存四个寄存器、预留 72 字节栈和写回临时字段，缩减到只保存 rbp。

临时复用 blockbudget 的 NOP 区，替换开头为 adr x2, . 和 br x2，1.8 亿指令按预算退出。旧新新旧两组分别为 0.7509、1.4475、0.5715、0.6690 和 0.6382、0.5733、0.5617、0.6447 秒。含首次慢值中位数 0.657 → 0.572 秒。x64 的执行限制、工作队列、故障、权限、重映射、缓存认证页、PAC sysctl、arm64e 线程共 11 项通过。Aidoku 0.9-4 单轮对照首帧 15.759 → 15.504 秒，设置点击到提交 13.982 → 14.233 秒，RGB 均为 9f0142992a3b1939，未证实应用整体提速。双架构构建及 PE 核验通过，修正补丁行号后重建的 x64 tcg-runtime 代码段与实测一致，Windows ARM64 未实机验证。

## 2026-12-18 17:17:50 UTC+08:00

复查已有 Aidoku 栈记录，启动与设置阶段都有大量样本落在 libobjcMsgSend 的 CMP X0,#0 和 B.LE。复用 Unicorn 2.1.4 A64 译码和 TCG 条件分支，ADDS/SUBS 立即数为零时按操作数宽度生成 NZ，V 清零，减法设置无借位 C。仅对 iUWP 预算模式同一翻译块内紧邻 CMP 立即数的十种关系跳转，直接比较未改变的源寄存器和已解码立即数，仍生成原指令的标志位、计数和两条出口。有逐指令钩子、跨块或中间插入指令时仍根据标志位判断。

扩展 traps 客体，覆盖 32/64 位零值、符号位、截断、十种关系与寄存器形式对照、跳转后读标志和中间改寄存器。旧新宿主均通过。x64 共 12 项定向回归通过，含执行预算、故障、工作队列、权限、重映射、PAC 和 arm64e 线程。x64、ARM64 构建及 PE 检查通过，ARM64 未实机验证。

临时复用 blockbudget，CMP X1,#0 与 B.GT 回跳累计 3 亿指令。仅做零值简化时中位数 0.388 → 0.390 秒。追加直接比较后旧新新旧两组 0.4044、0.3851、0.3469、0.3953 和 0.3939、0.3376、0.3416、0.3776 秒，中位数 0.395 → 0.344 秒。Aidoku 0.9-4 同机单轮对照首帧 15.556 → 15.241 秒，点击至设置页提交 14.073 → 14.036 秒，RGB 均为 9f0142992a3b1939。应用层差异小，尚不足以确认稳定收益。

## 2026-12-18 19:09:20 UTC+08:00

在 tools/wsm/phase3 固定 WSM 875f781 的归档哈希和 IPC 依赖。直接复用其会话守护进程、Mach 消息与队列、共享映射和 VmSpace。仅在缓存内的宿主源码副本增加实验 SVC，将跨任务消息与本地端口分开。两种 CPU 共用同一 DLL，未改主线或旧实验后端。核对了 GPL-3.0-only 与 Cargo 依赖，详见该目录 README。

Windows x64 上游 phase3_ipc 5 项、phase3_abi 4 项和 macho_loader_and_mig 8 项全部通过，包含 16 MiB OOL、强退死亡通知、资源及句柄回收。上游原生链接使用已有 Dynarmic 静态库。本地 build.ps1 成功，两个 Windows 进程各运行一个 ARM64 客体，Unicorn 和 Dynarmic 双向请求、一次性回复权耗尽、本地任务端口和会话资源计数恢复均通过。本地仅接入固定内联消息，未桥接 OOL 和常规 Mach 路由，未验证 Windows ARM64。

新版 VmSpace 定向测试确认原 probe_map 传入 R/R 时不能升为 RW，给出实际 R/RW 后可写且仍拒绝执行。未来迁移需单独传递 Page.maximum。当前两套临时宿主使用原 CPU 版本，anonshared 均通过。

## 2026-12-18 21:10:57 UTC+08:00

P0 反向拖动和滚轮预览。沿用 ioswine 画面的列表边界和 Direct2D 纹理复用位移。新帧没有 UIKit 边缘图且正在拖动或已处理滚轮时，只在尺寸相同、至少半个列表重叠、重叠像素逐字节相同且行内容有变化时，从上一张已提交画面取回刚滚出视口的行。只复制可证实的方向与长度，其他区域沿用底色。Direct2D 与 CPU 共用行范围，客体协议不变。

Windows x64 复用 present 的列表用例，反向露出 30 行，其中 20 行应来自前帧。原宿主在第 75 行读到绿色底色，新版读到正确白色。避开缩放插值边界后，隔离桌面列表纹理、半尺寸拖动和多层预览共三项通过。pointer 补测下边缘、局部回填、单像素不符及纯色拒绝。两种架构宿主已构建并核对 PE，ARM64 未实机验证。

Aidoku 0.9-4 --window-settings --wheel-inflight 通过，偏移、布局、绘制与补帧四个阶段反向滚动均可恢复，正常折返像素差 0。两方向预览间隔中位数 16.8 / 16.7 ms，UIKit 实际提交 664 / 627 ms。这轮首帧 25.940 s、点击至提交 50.440 s 明显慢于前次，48.842 s 在抬手后、合成前，原因未确定。该测试验证连续性，未统计 Aidoku 回填命中率。

## 2026-12-18 21:14:38 UTC+08:00

WSM Phase 3 独立验证将内联收发改走标准 mach_msg 和 mach_msg2 陷入，复用 Ports 解析后的参数和本地名字分配器，只有注册、查找与共享端口分配仍用实验接口。回复成功后移除一次性别名，后续 MOVE_SEND_ONCE 按原宿主规则返回 INVALID_RIGHT。拒绝把本地回复权带到共享会话。

Windows x64 验证两个方向的真实 ARM64 进程请求和回复、本地回环、零超时、混用权利拒绝、会话资源恢复。两套临时宿主的 machwait 均通过，未复跑上游测试。当前限固定长度内联消息和同步等待，未改正式宿主。

## 2026-12-18 21:21:13 UTC+08:00

P3 复用 WSM 875f781 的每连接任务命名空间，增加 sender.patch，固定补丁 LF 以适配 Windows 检出。会话服务在入队时从已分配的任务取发送者编号，并随接收结果交付，不采信消息正文或应用自报身份。内核产生的死名通知为 0，每次 mach_msg 清空上一条身份，仅在成功拷出并确认收取后提供 Client::last_sender()。它是会话内的任务编号，不是 Windows PID 或可信签名。客户端和守护进程需要一同重建。

隔离目录 git apply 检查、Windows x64 Rust release 编译和 maximum_protection 回归通过。此提交只提供补丁，接入构建及正式 Ports 另行提交。核对 darlinghq/darlingserver ae6f63dd58d04d0397b8722eeb79101108b05f00 的 src/process.cpp 和 src/server.cpp，文件标注 GPL-3.0-or-later。其 notifyDead 先标记退出再释放锁异步清理，监视及唤醒依赖 Linux pidfd、epoll、eventfd，Windows 继续使用 WSM 的连接断开与任务拆除，未引入第二套内核。

## 2026-12-18 21:25:47 UTC+08:00

正式 Windows x64 宿主增加按会话和精确服务名选择的 WSM IPC。使用已有 bootstrap、ioswine XPC 字典、MIG 连接归属、端口集、kqueue、接收等待和超时。共享名由宿主分配，WSM 负责跨任务入队、握手端口转移、回复权与发送方身份。只禁止转移不可移动接收权，仍允许向这类接收端口发放发送权。未参与的端口保持本地路径。去掉了私有 SVC 和源码副本注入。-RuntimeOnly 构建会话服务和 DLL，可脱离 Dynarmic 原生库。

Windows x64 实测无固件 ARM64 注册、查询、不同长度消息、普通及打包陷入、一次性回复权与资源回收，Unicorn 和 Dynarmic 两个方向均通过。trust_ports 既有三组回归通过。与主线程联测真实 Foundation NamedListenerProbe，WSM 任务 100 与 101 握手、请求、回复的 audit sender 和随机值对应，断连完成。仅限可信包，当前共享队列尚不接收 OOL、任意辅助向量或全部端口通知。

## 2026-12-18 21:26:28 UTC+08:00

P3 复用 ioswine 6abc931 的 NamedListenerProbe，仅改写临时 main.m，把同一个 Mach-O 分成监听端与客户端。两个独立 Windows 进程使用不同数据目录，运行 iOS 27.3 原版 Foundation NSXPCListener 和 NSXPCConnection。测试通过私有启动管道接收 WSM 会话信息，核对双方 PID、WSM 任务、标准 Mach 路由、MIG 3240 归属、随机数及断连。默认关闭共享，--logs 可保存双方独立记录。README 包含复测方法。

Windows 10 x64，初版共享查找成功但握手报 1000000a。对照原单进程记录定位不可移动的回调接收权，保留禁止移交接收权的约束，允许派生发送权。ee39666 路径已通过。build/xpc-split-full 的监听 PID 27920、任务 100，客户端 PID 17896、任务 101。握手 77303074 为 52 字节，请求 10000000 为 232 字节，回复 20000000 为 104 字节，双方 nonce 6476730092402 一致。强退用例 build/xpc-live-latest 在 Foundation 验证回复后结束 PID 12488，监听 PID 18004 收到无发送者通知、一次断连并正常退出。未共享和同会话不同服务名均返回 4099，原始单进程回归通过。跨进程路径未在 ARM64 上启用，ARM64 宿主交叉构建及 PE 核验通过。仍限可信程序，尚未完成多应用共享服务及安全沙箱。

补记前次列表预览同机对照。旧宿主首帧 35.116 秒、点击至提交 15.638 秒，新宿主 17.033 和 18.960 秒，RGB 一致。两端计时波动，未能确定此前长延迟原因。

## 2026-12-18 21:31:19 UTC+08:00

WSM 会话的跨任务 OOL 复用 SharedMapping 和 VmSpace::import_shared。先验证客体地址、读取权限及可释放性并拍下快照，全部描述符通过且入队成功才释放请求 deallocate 的页。接收端将整页 section 直接交给 Process 的共享视图路径，随队列或最后一个客体页释放；非整页使用独立零填充区段。每条消息限制 16 MiB 和 64 个非空区段。源端仍是快照语义，不支持实时共享或保留页内偏移。

Windows x64 实测 Unicorn 和 Dynarmic 双向运行 ARM64 客体，逐页核对 16 MiB 共 1024 页，覆盖第二个无效描述符回滚、非执行权限、源端隔离、17 字节尾页清零、部分解除映射和会话资源恢复。两个 Unicorn 进程的跟踪也确认接收长度 16777216 和 17。宿主需要配套更新 DLL。

## 2026-12-18 21:33:08 UTC+08:00

P3 处理跨任务接收权移交后的服务端强退。原先只查询注册了死名通知的别名，导致 libxpc 注册的 69 号端口销毁通知一直不触发。现在也检查有备用接收者的 WSM 端口，复用已有通知与接收权交付逻辑，归还前释放旧会话名。只覆盖本地备用端口恢复，未实现 WSM 内核保留在途队列。

复用 ioswine NamedListenerProbe 增加 --restart-server。Windows x64 重新构建桌面宿主，使用 64a0560 的 WSM 桥和守护进程。客户端 PID 13256 / 任务 101 经历服务端 27912 / 100 强退和 6692 / 102 重新登记，收到一次 Foundation 中断回调。两轮握手、请求、应答分别为 52、232、104 字节，发送任务和两个不同随机数均核对通过。测试以私有空文件同步登记就绪，显式重建 NSXPCConnection。原代理会提前尝试旧服务端口并报 4099，尚不支持透明重连。--kill-client、--private 和 --other-service 定向回归通过。仍限定可信程序，未验证 ARM64 宿主。

## 2026-12-18 21:34:15 UTC+08:00

P3 缩小桌面应用的会话权限范围。应用库、快捷方式和命令行通过 IPA 启动器运行普通应用时，子进程不应继承开发终端的 WSM_SESSION 和 IUWP_IPC_SERVICE。仅从传给宿主的环境副本删除这两项，保留父进程和其他环境变量，专用 XPC 测试仍由独立启动器显式授权。此改动不提供完整的进程沙箱。

Windows x64 运行 unittest discover -s tests -p ipa.py -k Launcher，25 项通过，覆盖控制台和无控制台窗口两条启动路径。另核对 origin/codex/ios27-userspace 的 ae588c2，独立 PID 1 的改动未涉及 IPA 启动器。

## 2026-12-18 21:36:19 UTC+08:00

补齐未订阅端口的死亡状态查询。旧路径只在轮询 backup 或通知订阅时检查远端，强退后孤立队列中的接收权已被 WSM 清理，发送方查询却仍显示 TYPE_SEND。新测试复现退出码 43。现按端口操作向 WSM 查询并转换本地别名，保留无订阅时的低轮询开销。一次性回复权也计入名额。按 WSM runtime/mach.rs 的 sync 语义处理已经死亡的端口，失败保留一次性目标，立即登记时送出通知并增加死名引用。

Windows x64 复用上游 phase3_ipc 的强退场景，Unicorn 与 Dynarmic 双向执行标准 ARM64 陷入。待未读队列含 OOL 映射和接收权才强退服务端，核对端口集仅收到一次 72、取消登记并复用返回的一次性权利、未订阅的孤立权利转为死名、释放两份死名引用。两轮会话资源计数恢复且 sessiond 句柄未增加。原 16 MiB OOL 和本地 notifications、portset、portattrs、machwait 通过。主线程联测 Foundation --restart-server，原服务 PID 2264、客户端 19528、新服务 9212，任务 100、101、102。原客户端一次中断并完成两轮握手、请求和回复。

## 2026-12-18 21:42:28 UTC+08:00

P3 服务重启时保留原 Foundation 代理。观察到原 libxpc 在服务端强退后复用已查询的服务端口重新握手。为 WSM 875f781 加入原子 CheckIn，守护进程可按单个精确服务名暂存接收权，复用原内核队列、转移和销毁路径。普通端口保持原行为，最后一个任务离开时排空未交付权利。检查远端用户态分支 9c3b4fa 发现 Envelope 末尾字段冲突，将本线会话字段集中在原有本地权利字段之前。

Windows x64 重建宿主、桥和 sessiond。ioswine NamedListenerProbe --keep-service 最终联测中 PID 18928 只查询一次服务，PID 10464 强退后收到一次中断，使用原 NSXPCConnection 与代理，在新监听进程 15336 启动前成功排入第二轮握手和请求。任务 100、101、102 双轮随机数、发送者与 52/232/104 字节消息均匹配。--restart-server、--kill-client、--other-service 通过。Rust 验证重复登记拒绝、无关服务销毁、未接管队列与在途接收权回收、最大权限检查通过。

仅验证同一可信私有会话内的主动重启，尚未提供新监听者身份验证、自动启动、丢失请求重放或 ARM64 宿主验证。

## 2026-12-18 21:48:21 UTC+08:00

P3 为 Windows x64 会话守护进程新增 --service，复用 WSM 875f781 的队列、认证、任务空间和条件变量。可信启动器提供唯一服务名和固定宿主参数，客户端与监听端使用不同入口，内核拒绝客户端登记、旧 Publish 和越界查找。查询只建立端口，消息入队才启动同目录的 iuwp.exe。按需重启沿用已保留的服务队列，限制同一请求和短时异常的重试次数。修正 Windows 自动换行对补丁空上下文的影响，所有 Phase 3 补丁固定 LF。

在 Windows x64 重建 DLL 和守护进程，4 项 Rust 检查通过，覆盖角色、无效认证、队列回收及最大权限。复用 ioswine NamedListenerProbe --on-demand，守护进程 PID 15896，客户端 17008 / 任务 100，首个监听端 26080 / 101 被强退后，守护进程自动拉起 15868 / 102。原代理只查询一次，收到一次中断，两轮握手、请求、回复和随机数均通过。原 --kill-client 回归通过。仅验证显式配置的单一可信应用服务，未验证程序签名、多服务目录、桌面应用库自动授权、守护进程被强杀后的子进程清理或 ARM64 宿主。

## 2026-12-18 21:52:50 UTC+08:00

P3 在启动受管监听端前将守护进程自身加入 Windows 作业对象，仅由守护进程持有不可继承的作业句柄。子进程自创建时即受作业管理，守护进程被强退时由系统一并清理。独立客户端不加入该作业。复用 WSM 的传输错误分支标记已断开的命名空间，避免将普通 Mach 发送错误误判为整个会话断开。宿主停止轮询、回收远端别名及一次性权利，保留本地接收权和已交付的数据。

Windows x64 重建 WSM 桥、守护进程及默认桌面宿主。4 项 Rust 定向检查通过。复用 ioswine NamedListenerProbe 的 --kill-daemon，客户端 8960 收到已核对的首轮回复后强退守护进程 6392，同一进程句柄确认监听端 12656 已退出。客户端收到一次中断，旧代理返回 4099，同一客户端随后经私有命名服务完成另一次独立随机数往返，退出码 0。--on-demand 的监听端自动重启和 --private 的隔离回归均通过。作业对象只管理进程生命周期，尚未提供完整沙箱、守护进程自动恢复或 ARM64 宿主验证。

## 2026-12-18 22:04:21 UTC+08:00

P3 将 ioswine 6abc931e 的剪贴板服务和提供者协议接入独立 Windows 进程。x64 应用库增加仅本次的独立进程选项，与原应用内选项互斥。IPA 启动器 --isolated-pasteboard 创建专用 WSM 会话，首次查询后的消息触发 iUWPPasted，使用临时目录且禁用服务网络。系统剪贴板名称仅做客户端查询映射，不开放系统名称登记。独立服务绑定第一个客户端任务，匿名数据提供者必须匹配该任务，原应用内模式仍严格校验本进程。

实际读取暴露了 40 字节辅助向量和大文本 VM_COPY 内存项两个缺口。通过 vectors.patch 复用 WSM Packet 和 OOL 传输，在 phase3_v3_message 分离辅助向量，校验长度并计入队列。用内部快照恢复本地内存项和保护位，沿用原有权利移交、映射和回收逻辑。宿主、DLL 和守护进程需要一起更新。

Windows x64 已构建并发布本地应用库。独立 ioswine 命名板客户端完成写入、读取、修改计数和删除。tests/pasted.py --isolated 经真实 IPA 启动器连续两次验证初始空板、中文换行表情、192 KiB、256 KiB 上限、超限拒绝和后续替换；--client 两项回归通过。25 项 IPA 启动测试、中英文 WPF 启动参数与布局测试、4 项 Rust 检查、双后端 16 MiB OOL 及强退回收、--on-demand 重启均通过。WPF 测试使用启动替身，真实服务联测走 IPA 启动器。独立模式仍限可信包和单应用单会话，未开放跨应用共享、Windows 剪贴板互传快捷键或 ARM64 宿主。

## 2026-12-18 22:11:54 UTC+08:00

为独立进程剪贴板接通 Ctrl+Shift+C/V 和脚本的单次文字导出、导入。复用现有窗口焦点、剪贴板序列号和一次性授权检查。WSM 会在监听进程重启时保留端口，因此在托管内核记录实例编号，仅在授权和实际传输时查询。允许首次按键触发服务启动，传输时要求相同实例仍持有接收权。更新应用库双语提示、命令行和构建说明。

Windows x64 重新构建宿主、WSM DLL、守护进程和应用库。4 项 Rust 测试、输入授权测试、25 项启动器测试通过。iOS 27.3 上 tests/board.py .cache/sysroot --isolated -v 验证 Unicode 往返和未导入对照。EditProbe 两种模式首次导入 Mango，覆盖为 Plum 后导出并粘贴，均恢复 Mango。脚本使用临时剪贴板。Win32 转换和内存适配器测试通过，独立窗口站不可用（183），未验证真实系统剪贴板和物理键盘。未验证 ARM64，仍限可信应用，不跨应用自动共享。

## 2026-12-18 22:13:22 UTC+08:00

与 origin/codex/ios27-userspace 的 9c3b4fa 做三方预检时，发现启动参数帮助和挂载初始化出现冲突。将独立剪贴板参数说明分行，并在应用运行库配置后设置服务选项，让完整用户态分支可以独立前移公共挂载配置。未合并或修改另一分支。src/main.cpp 单文件三方预检通过，Windows x64 宿主重建和 tests/pasted.py .cache/sysroot --isolated -v 通过。未验证完整用户态启动。

## 2026-12-18 22:18:21 UTC+08:00

为独立剪贴板的 --trace 增加客户端和会话 PID，配合 WSM 的 service-start 记录检查进程归属。复用 ioswine 头文件、现有通用板客体和真实 IPA 启动流程，新增 tests/pasted.py --parallel。先核对进程句柄和父子关系，再强退本轮第一个客户端。等其整组进程全部退出，才在第二个应用的数据目录写入放行文件。避免虚拟环境转发进程导致父 PID 判断不准，测试直接使用基础 Python。最初客体标准输出会被宿主缓冲，改用客体访问放行文件的系统调用跟踪作为同步依据。

Windows x64、iOS 27.3 实测 --parallel 通过。第一组客户端、会话、服务 PID 分别为 27180、20148、30308，第二组为 24388、22480、32352。强退后第二组仍保有 192 KiB 文本和原修改计数，256 KiB 往返、超限和替换通过，服务未重启，最终六个进程句柄均有退出信号。另有 25 项启动器测试通过。两个应用标识使用相同的受控程序，尚未验收两个不同的真实应用或 ARM64，不构成不可信应用沙箱。

## 2026-12-18 21:23:06 UTC+08:00

Added an explicit --boot --sysroot entry for the firmware's /sbin/launchd and shared the mounted image loader with trustd. A system process keeps its real guest path and has no synthetic /App directory. PID 1 starts with guest root credentials, no parent and no inherited app bootstrap service. BSD and Mach expose the same identity. The Windows account and read-only firmware mount are unchanged.

Fast-forwarded to origin/master 1f79148 and rebuilt the x64 host. All 33 cache tests passed, including the same ARM64 executable as init and as an ordinary app. All 37 runtime tests passed on rerun after one vnode timing failure. The baseline build stopped at tests/desktop-shortcut.ps1 with empty shortcut arguments, reproduced separately in PowerShell 7 STA. Extracted launchd, dyld, SystemVersion.plist and launchd.plist from iOS 27.3 24C69. The offline probe verifies the initial ABI only. Real firmware startup still needs the cache set. Windows ARM64 was not tested.

## 2026-12-18 21:38:19 UTC+08:00

Implemented task bootstrap and local host special-port registration using the XNU MIG layouts. Host service slots are local to this guest and require guest root. Pending replies keep a separate send right until delivery or queue destruction. The kernel sender identity is preserved. The ARM64 probe checks independent slots, visible references and no-senders notification after the last slot is cleared. All nine SystemRoot tests passed on x64. The full 87-file Cryptex cache set was extracted locally. With iOS 27.3 24C69 the original dyld reaches libSystem initialization as PID 1 and stops on the unsupported root device status fsctl. This does not yet exercise the special ports from Apple launchd.

## 2026-12-18 22:21:38 UTC+08:00

Merged upstream 55d342d and retained the independent PID 1 bootstrap state alongside WSM. Added the per-boot executable hash, root device status, console duplication, working directory, session controls, guest hostname and atomic registered-port handling. Kernel-held rights survive caller deallocation. Invalid port tuples leave prior registrations intact.

On Windows x64 with the original iOS 27.3 24C69 dyld, shared cache and launchd, PID 1 creates the system domain, registers the host service and starts the exclaves-boot and fsck tasks. Main-thread termination still fails. The x64 runtime, IPA and cache suites passed 37, 40 and 33 tests respectively. All nine SystemRoot tests passed again with the expanded ARM64 fixture.

## 2026-12-18 22:25:36 UTC+08:00

把原版 trustd 从应用内翻译线程移到按需启动的同宿主独立 Windows 进程。沿用 ioswine 的内联 op 8 解码、回复校验和原有 Channel 的 16 个请求上限、顺序、超时及本地 Mach 回复权。匿名管道只传带长度的消息体，并在应用端复核回复。启动时限定继承句柄和环境，以 Windows 作业对象回收子进程，超时也会停止服务。服务损坏或中断后拒绝未完成请求，不退回宿主验证。复用完整用户态分支 9c3b4fa 的 runSystemProcess，按系统根和客体路径打开受检文件，避免将扩展路径前缀传入挂载目录遍历器。

Windows x64 重建默认宿主，tests/public_trust.py .cache/trust-launch-24C69 --chain .cache/public-netprobe/public-chain.plist 五项离线回放通过（应用和服务 PID 分离，示例 30892 / 29472）。tests/tls.py 的损坏服务拒绝测试及 trust_ports.exe 通过。精简 .cache/sysroot 不含守护程序，已让测试提前说明。独立服务按应用分配，尚未接入通用 WSM 会话，未验证 Dynarmic、ARM64 或不可信应用沙箱。远端用户态分支已推进到 80cd34b，合并时 configureTrust 保留独立 Worker 和共用 runSystemProcess，ports.hpp 的 localDescriptor 与主线 holdsDestinationSend、memoryReply 需一并保留。本轮未合并分支。

## 2026-12-18 22:31:20 UTC+08:00

Integrated origin/master f64512e. Preserved guest descriptors and upstream WSM memory reply ownership. Allowed the main pthread to retire through the translated scheduler, mapped relative BSD semaphore waits onto Mach permits and deadlines, and added empty exception-port queries. Signal masks are thread-local. A suspended signal waiter parks without spinning. Asynchronous delivery remains unavailable.

On Windows x64 all 38 runtime, 33 cache and 40 IPA tests passed. The new ARM64 probe verifies thread-port death, semaphore handoff and ETIMEDOUT. iOS 27.3 24C69 launchd now reaches posix_spawn for /sbin/fsck and reports ENOSYS. The worker logs its own failure after the initial thread exits.

## 2026-12-18 22:25:36 UTC+08:00

把原版 trustd 从应用内翻译线程移到按需启动的同宿主独立 Windows 进程。沿用 ioswine 的内联 op 8 解码、回复校验和原有 Channel 的 16 个请求上限、顺序、超时及本地 Mach 回复权。匿名管道只传带长度的消息体，并在应用端复核回复。启动时限定继承句柄和环境，以 Windows 作业对象回收子进程，超时也会停止服务。服务损坏或中断后拒绝未完成请求，不退回宿主验证。复用完整用户态分支 9c3b4fa 的 runSystemProcess，按系统根和客体路径打开受检文件，避免将扩展路径前缀传入挂载目录遍历器。

Windows x64 重建默认宿主，tests/public_trust.py .cache/trust-launch-24C69 --chain .cache/public-netprobe/public-chain.plist 五项离线回放通过（应用和服务 PID 分离，示例 30892 / 29472）。tests/tls.py 的损坏服务拒绝测试及 trust_ports.exe 通过。精简 .cache/sysroot 不含守护程序，已让测试提前说明。独立服务按应用分配，尚未接入通用 WSM 会话，未验证 Dynarmic、ARM64 或不可信应用沙箱。远端用户态分支已推进到 80cd34b，合并时 configureTrust 保留独立 Worker 和共用 runSystemProcess，ports.hpp 的 localDescriptor 与主线 holdsDestinationSend、memoryReply 需一并保留。本轮未合并分支。

## 2026-12-18 23:15:25 UTC+08:00

Merged c6a899b with its independent trust worker. PID 1 can prepare up to eight direct child images under the read-only sysroot. Each runs in its own translated address space with guest arguments, environment, device open actions, suspension and resume. wait4 and workqueue process watches share the actual child status. General descriptor inheritance and cross-task bootstrap remain incomplete.

Windows x64 passed 33 cache and 40 IPA tests, and 38 runtime tests on rerun after a vnode timing failure. The expanded ARM64 probe verifies child identity, status, a disabled exit watcher re-enabled after reaping, and invalid inputs. The iOS 27.3 24C69 firmware probe confirms creation of suspended PID 2 for /sbin/fsck. The host exits 125 at the platform binary check. This checkpoint does not establish a successful boot.

## 2026-12-18 23:23:30 UTC+08:00

Added bounded extraction of the compressed StaticTrustCache component selected by device class. The SHA-384 digest must match the BuildManifest before writing the IM4P. This checks consistency with the supplied firmware and does not authenticate the manifest. Both Go suites passed, including invalid digest, duplicate entry, device mismatch and oversized member tests. Extracted and verified the d27ap component for iOS 27.3 24C69.

## 2026-12-18 23:42:57 UTC+08:00

Validated executable pages before matching SHA-256 CodeDirectory hashes against the supplied version 2 static trust cache. The cache is read once per boot. CS_OPS_STATUS and CS_OPS_IDENTITY use the same image loaded into each task. Missing cache membership grants no platform flag. Added getfsstat64 for the single read-only system mount using the existing statfs64 provider.

On Windows x64 all 38 runtime, 40 IPA and 34 cache tests passed, including unsigned images, malformed trust cache, mount sizing and invalid pointer cases. The opt-in probe with iOS 27.3 24C69 observed launchd starting PID 2 fsck and PID 3 mount. fsck explicitly skipped the OS container check and exited zero. mount read the mount table, searched for mount_ntfs and exited 71 on unsupported fork. launchd panicked and the host exited 125. Nested process creation, writable guest data and a complete service tree are still missing. The local trust cache does not establish an independent Apple signature chain.

## 2026-12-18 22:32:03 UTC+08:00

Windows x64 桌面宿主在安装配套 iuwp_phase3.dll 时，复用 teamCreating/wsm 875f781 的 Client、Kernel、会话帧、端口权、消息队列和 VmSpace，通过继承的匿名管道建立每应用独立的双任务会话。工作进程内的服务桥按名称登记 com.apple.trustd，应用桥查询后为各请求生成一次性回复权，核对接收端口、消息类型和发送任务。沿用 ioswine 6abc931e 的内联 op 8 及回复检查和应用本地的原始客体回复权。无需新增 TCP 监听，不连接剪贴板会话。未安装桥时保留独立管道模式，选择 WSM 后出错不切换。

实测 Windows x64、Unicorn、iOS 27.3 24C69。有效链样例 PID 20288 / 29080，任务 101 向任务 100 发出 3644 字节请求并收到 2552 字节回复。tests/public_trust.py 五项离线回放核对双向任务号、各自接收端口及评估结果，损坏服务返回拒绝，未装 DLL 时并发回放通过。构建桥的四项 Rust 回归和 tests/named_session.py --on-demand 通过，Foundation 客户端跨监听任务 101 到 102 恢复请求。现阶段为两端桥接，未直接转移原始客体端口，未跨应用共享 trustd，未验证 ARM64、Dynarmic 或不可信代码隔离。

## 2026-12-18 23:07:25 UTC+08:00

将 iNT Roadmap 2.0 的双模式架构、OS 与工程范围、并行工作线、首批任务、0.5 发布目标及后续版本写入 docs。状态表按 704fb25 与 3e1d7c4 区分已有证据和仍缺的验收，记录首款真实应用及已知性能。README 采用 iNT 名称并链接新文档，历史部署路径留作兼容。

新增 test.ps1，复用已有启动、内核、框架、应用、服务、性能、启动和平台检查。每次运行生成独立日志和 JSON 报告，以独立退出码区分失败和缺少资产。Windows 10 x64 实跑 Quick（25 项）和 Kernel（运行时、缓存）通过。当前主线缺 System Mode 启动测试时，SystemBoot 忠实记录 unavailable，退出码为 2。还未验收新环境全量构建及发布矩阵。

## 2026-12-18 23:09:55 UTC+08:00

合并 codex/ios27-userspace 的 3e1d7c4 到 0.5 公共基线。保留 System Mode 的原版 launchd 加载、PID 1、启动域、线程退休和局部 Mach 行为，同时在 configureTrust 冲突处使用主线的独立 Worker 和 WSM 双任务会话。两种模式及系统守护进程使用同一 runSystemProcess 加载函数。保留、按时间合并双方 walkthrough 条目。

Windows x64 隔离工作树构建宿主和新客体探针，运行三项 System Mode 启动 ABI 检查、工作队列及信号量定向回归、独立 trustd 并发证书和 Mach 路由检查，均通过。SystemBoot 统一入口记录 passed。当前工作区缺少原版 launchd 本体，本次只检查开发探针。原版 launchd 历史验证仍止于 posix_spawn，完整启动及真实守护程序继续单独验收。

## 2026-12-18 23:10:23 UTC+08:00

Track A 实现系统启动模式下的基础 posix_spawn 和 wait4。参考本地 XNU f6217f8 的 ARM64 参数描述符和 iDroid a64df1c 的客体进程及退出状态语义。仅允许经宿主检查的系统目录内 ARM64 Mach-O。复用原有挂载加载器和 Windows Job Object 的创建时加入语义。应用继承客体父 PID、进程组和会话，Windows 子进程仅继承只读启动映射及诊断输出所需句柄。wait4 可让出调度器，退出后按 Darwin 布局返回状态并释放进程句柄。

Windows x64 Unicorn 重建通过，tests/cache.py SystemRoot 10 项全部通过。受控 ARM64 子进程验证参数和环境、父 PID、只读系统根和退出码 37。父进程验证拒绝越界路径和非 Mach-O、无效或重复退出请求、尚未支持的 spawn 描述符。实际原版 launchd 的启动记录来自基线 3e1d7c4，本轮只执行受控程序。后续需要实现文件和端口动作、通用继承及信号，并验证原版系统守护进程。Dynarmic 和 ARM64 未运行。

## 2026-12-18 23:12:25 UTC+08:00

将 codex/int-utm 的 c09cb6a ARM64 物理计数器兼容应用到集成主线。CNTPCT_EL0、CNTVCT_EL0 都复用客体 24 MHz 时基，UIKit WebKit 测试核对计数、频率和 XZR。Windows x64 宿主重建和 Firmware.test_webkit_agent 通过。官方 UTM Remote 5.0.9 (132) 下载摘要 1b0911ebb7675312518c6e592a9d8d478688f893b5d500125ed2d5d434f69c0b 对照发布记录，禁网启动已越过原来的 CNTPCT 异常，进入 UIKit 场景和 TipKit SQLite。原版 UIKitCore 在 CARenderServer 请求 40202 遇到远程上下文错误，未出首帧。

补录 Aidoku 0.9-4 的 Windows x64 三轮隔离窗口基线，首帧中位数 14.596 秒，设置点击至客体提交 12.854 秒，松开至合成 11.809 秒。直接唤回 0.101–0.130 秒不含 Shell 查找。三轮拖动后画面变化，拖动期间均无客体提交，未测实际显示 FPS。按这组真实数据更新 0.5 验收表，两个应用核心流程和真机平台仍待验收。

## 2026-12-18 23:15:17 UTC+08:00

将 da04636 的 PID 1 客体创建和 wait4 回收集成到主线公共基线。Windows 宿主内部入口同时处理原版 trustd 工作进程与受控 System Mode 子进程。保留应用侧 WSM 信任服务，将参数和环境通过受限的只读启动映射交给使用同一系统加载器的子进程。SystemBoot 入口补充 spawn 客体文件检测。

Windows 10 x64 重建后，SystemRoot 十项、SystemBoot 入口及 trustd 并发证书回放通过。独立客体 Windows 进程验证 argv/env、父 PID、只读系统、退出状态和等待。真实 iOS 27.3 launchd 的启动属性、文件动作与 bootstrap 权利需要继续验证。未运行文件系统维护任务。

## 2026-12-18 23:16:10 UTC+08:00

将当前 Windows 桌面产品显示为 iNT，WPF 管理器名称为 iNT Manager，新建开始菜单入口使用 iNT 文件夹。原来的程序集文件名、数据存储路径、窗口类和 AppUserModelID 承载已安装环境与固定任务栏身份，继续沿用以保持旧快捷方式与容器兼容。UWP 研究分支保留历史名称。

Windows x64 WPF 发布构建成功。tests/library-network.cs 通过，核对新开始菜单目录、同应用快捷方式身份、不同应用分组、既有文件保护和网络/剪贴板交互。实际 Windows Shell 固定项升级和 ARM64 真机未复测。提交前看到完整用户态分支更新至 368c6cf，新的启动任务与退出通知实现将与主线合并后的进程模型对照。

## 2026-12-18 23:18:45 UTC+08:00

集成 codex/int-utm 的 4ba0e61。复用 ioswine 6abc931e 在 UIApplication 基类选择本地渲染上下文的行为，使 SwiftUI 保持原有应用入口仍可通过原版 UIKit 创建本地 CAContext。现有 Mach 服务和远程绘制协议无需改动。

原始 UTM Remote 5.0.9 (132) 三次新装首帧 13.303、17.631、15.436 秒，RGB SHA-256 761470da9d0a06b628d89517e6417d0ccaf468fe42479d5678e61c44f918bb54。Windows x64 合入重建 UIKit 桥后，Firmware.test_webkit_agent 通过，独立分支另通过 TapLamp。已验证服务器选择页，DNS-SD 浏览和远程连接还未完成。状态表补录完整用户态远端 368c6cf 的挂起客体 PID 2 检查点和后续平台二进制失败。

## 2026-12-18 23:21:54 UTC+08:00

集成 codex/int-layer 的 9e4ed1f。复用 ioswine 6abc931e MIT op20 绘制记录和已有 Mach 显示端口，在宿主核对场景、纹理和已确认代次后只读取变化的窗口纹理。保留 CPU 合成帧和现有 Direct2D 缓存。--guest-env IUWP_RETAINED_WINDOWS=1 选择实验路径。全窗口纹理仍由客体 CoreGraphics 绘制，通用 CALayer 属性、完整 DirectComposition 和 ARM64 实测待完成。

Windows x64 集成重建宿主和签名客体桥，三项隔离桌面测试验证未识别代次及命令拒绝、半透明像素、TapLamp 尺寸变化和旧全帧路径。工作树的 Aidoku 设置及滚动实验首帧两层上传 2,633,280 字节，第二帧一层 1,316,640 字节，第三和第四帧未上传，滚动后可见区域发生变化。试验开启完整跟踪，未作同条件性能、同条件像素或实际刷新率对照。此前独立编译的 ARM64 翻译和原生宿主已通过 PE 架构检查和 x64 回归，ARM64 运行以及此次图形改动的 ARM64 构建均未验证。

## 2026-12-18 23:24:29 UTC+08:00

为已核对 SHA-256 的 Aidoku 0.9-4 和 UTM Remote 5.0.9 (132) 提供可复跑的同桌面验证，复用现有 Win32 隔离桌面、窗口句柄、画面和输入检测。运行前在临时应用库中安装，禁用来宾网络。仅强退本次创建并已核对窗口归属的 UTM Remote 宿主，使用 Aidoku 的原有设置标签像素检查验证后续操作，并等待干净关闭。Applications 套件记录真实样本或缺失条件。

Windows x64 两轮手工和正式脚本均通过。正式用例 Aidoku PID 7712、UTM Remote PID 31048，退出码 23 从被强退的子进程句柄读取，Aidoku 在此前后均存活且正常退出。重新运行现有 TapLamp retained-window 冒烟通过。此用例覆盖两款真实应用并行窗口和基本故障隔离，尚未覆盖 UTM 远程操作、共享服务授权和 ARM64。

## 2026-12-18 23:25:21 UTC+08:00

集成 codex/int-spawn-notify 的 c8236e1。复用完整用户态分支 368c6cf 的客体 PID、exit watcher 和 XNU f6217f8 spawn ABI，并将子进程托管在当前主线的 Windows Job。受控启动支持挂起、SIGCONT、进程组/会话、信号掩码和合成控制台描述符，已有 Unix 退出状态由 wait4 和 EVFILT_PROC NOTE_EXIT 共用。需要继承父 bootstrap 权利的挂起任务在跨任务送权验收前会拒绝恢复。未验证通用描述符打开或实际守护程序。

Windows x64 集成重建宿主和 ARM64 客体探针，十项 SystemRoot、主工作区 SystemBoot 及 trustd 并发回放通过。完整用户态远端已推进到 3a330dd，提供从 IPSW 验证并提取对应设备静态信任缓存的工具。原版 launchd 本次未在本地复跑，当前沿用远端 368c6cf 的挂起 fsck 证据。

## 2026-12-18 23:26:56 UTC+08:00

从完整用户态分支的 3a330dd 复用 StaticTrustCache 提取，按 IPSW BuildManifest 的设备类别选择组件，检查长度、ZIP 重复项和 SHA-384，再通过原有安全输出路径写原版 IM4P。这项检查只比较组件和清单。提取不修改固件、不写宿主信任库、当前也未把缓存接入运行时信任接口。构建脚本在任一原生命令失败时停止。

Windows 10 x64 上 tools/build-firmware.ps1 的 Go 固件和 aea 两个测试套件通过，构建产物显示新命令选项。原版 24C69 实物提取有远端记录，本工作区只运行单元与构建验证。当前主线 Services 套件的自动 XPC 重连、双客户端剪贴板及离线 trustd 三项也通过。

## 2026-12-18 23:30:26 UTC+08:00

集成 codex/int-multi-service 的 5c68448。复用 WSM 875f781 的任务、Mach 权利、队列和 Job 回收。可信协调器提供多服务目录，客户端凭据仅允许查询配置的名称，各监听凭据仅能登记自己的服务。受管端口不可通过普通消息描述符转交。按每服务的队列按需启动、重启和更新代次，单项失败不影响同目录其他服务。应用库启动继续剥离继承的开发凭据。

Windows x64 集成重建宿主、桥和守护进程，五项 Rust 回归、Quick 25 项，Services 四项通过。目录复测两个原版 Foundation 工作进程和实际请求回复，允许的两个客户端共享一个服务，未授权查找不触发启动。旧单服务强退重连、并行剪贴板与离线 trustd 均通过。目录需可信协调器显式配置，持久授权 UI、真实应用使用共享服务、跨用户和 ARM64 尚待验收。

## 2026-12-18 23:36:32 UTC+08:00

集成 codex/int-utm 的 bc34d7b。复用 Apple mDNSResponder 的请求与 Windows DNS 编解码，在 loopback 模式、且 Windows 协调器明确提供本地端口时向固定回环对端查询 PTR。验证服务类型、匹配响应 ID，为实际记录提供添加、撤回与取消。默认网络模式及 client 模式不启用这个提供器。Windows x64 集成通过旧 local DNS 和新增 ARM64 客体 DNSServiceBrowse 定向回归，覆盖确实发布的记录、撤回、取消、上下文复用和未配置环境。

维护者原版 UTM Remote 5.0.9 (132) 使用空的权威回环结果时可以打开原始手动连接编辑器并输入 127.0.0.1。真实 PTR 发布后还会请求 TXT 查询，当前未证明发现结果、连接或配置持久化。无路由自动扩大、ARM64 尚未验证。

## 2026-12-18 23:36:59 UTC+08:00

在目录设置增加双语的「检查运行环境」。运行检测调用当前架构的宿主，从所选目录用同一套 Mach-O 和共享缓存解析器读取 dyld、主缓存及子缓存，并检查 UIKit 桥文件。只检查目录组件，不启动应用、不写入系统目录和配置，也不限制保存目录。诊断超时时回收对应检查进程。内置样例仍可沿用原有启动路径。

Windows x64 宿主和 WPF 应用库重建通过，应用库网络/剪贴板与快捷方式回归通过。SystemRoot.test_runtime_inspection 检查可读合成目录、损坏缓存和缺失 dyld。最初解析检查按零基址调用，无法处理真实可重定位 dyld，已以正常客体范围内基址调用解析。Apple 官方 24C69 IPSW 提取的真实 dyld 和 87 文件缓存集亦通过检查。新按钮尚未进行真实交互桌面截图、ARM64 运行或放在无开发工具的机器上验收。

## 2026-12-18 23:37:48 UTC+08:00

集成 codex/int-random-device 的 8273601。/dev/random 和 /dev/urandom 为合成只读设备，复用原有 Windows CSPRNG 与 getentropy，保留文件描述符和字符设备身份语义，拒绝写入和重新播种，不映射 Windows 设备路径。应用无需新增网络或主机访问权限。

隔离 Windows x64 工作树通过四项 Runtime 和四项 Network 用例。维护者发布的 Yattee 2.0.0 beta.278 原始 IPA 通过发布摘要、ARM64 未加密检查及本地签名有效期检查。禁网复测可打开 /dev/urandom，GnuTLS RNG 失败消失，之后 CloudKit 仍因缺少凭证状态和服务在首帧前异常退出。未实现媒体流程或云授权。将使用主线联合构建再次验证相关 ABI。

## 2026-12-18 23:42:54 UTC+08:00

集成 codex/int-bootstrap 的 8e41244 与 aba0ed3。System Mode 仍用独立 Windows 子进程。父客体已经持有的 bootstrap 发送权由 WSM 复制给经继承管道认证的唯一子任务，子客体用标准 TASK_BOOTSTRAP_PORT 获得自己的名字，发送标准 Mach 请求并接收一次性回复。保持多服务目录的显式命名授权，与只读系统挂载共存。复用进程句柄生命周期与原始端口权，未授予新的来宾平台身份。

Windows x64 重建后，六项 Rust、十二项 SystemRoot、SystemBoot 两项、现有随机设备和数据操作以及 Services 四项通过。首次 Services 的目录样例已完成两次 XPC 回包，测试只捕捉到一条启动日志。协调器改为将每条启动记录组装后一次写入，随后目录独立复跑和完整 Services 复跑均通过。原版 24C69 launchd 已用 Apple IPSW 的原始文件在只读目录实际重跑。UUID ED03D231-C47D-3F71-BEC8-D9A7D8A6E2BC，完成系统域创建，首个 /sbin/fsck 请求的属性为 256 字节、动作 3128 字节，当前返回 ENOTSUP。真实 fsck 文件未放入系统根，未执行维护工具。真实启动仍待补验证的 ABI、平台校验和系统服务。

## 2026-12-18 23:45:45 UTC+08:00

集成 codex/int-utm 的 0285d8f。复用 mDNSResponder 的查询与回调布局，接收授权回环提供器的原始 TXT，只允许查询同一连接中未撤回的已发现实例。保持默认禁网和无提供器行为，取消时清理订阅。用机器可读兼容表记录 Aidoku、UTM Remote、Yattee 和 iSH 的版本、摘要、覆盖范围及限制，Windows 并行真实应用的回归从记录读取固定发布身份。

Windows x64 重建通过，Network.test_local_dns_service 与 Network.test_local_dns_browse_and_cancel 通过，验证二进制 TXT、未知实例拒绝、撤回、取消和原路径兼容。原版 UTM Remote 已显示真实回环监听发现行，并在点击后打开预填表单。原版 Security 查询 com.apple.securityd 返回 -25291，未发生 SRV 解析、TCP/TLS、远程桌面和持久化。Aidoku、UTM Remote 的新记录摘要与本地验证包吻合，双应用现有回归核心操作不变。远端完整用户态 87d310d 记录启动原版 fsck 和 mount，主线当前的独立 Windows 客体进程路径仍拒绝未验收的真实 spawn 策略。

## 2026-12-18 23:53:55 UTC+08:00

集成 codex/int-cpu-cost 的 db5bb35。复用 Unicorn 2.1.4 的 tb_gen_code 和 QEMU 计时，通过现有 UIKit 阶段标记拆分翻译生成、仿真执行和分派、中断、调度及等待。默认不开启。构建时只替换变化的头文件，避免在 Windows 覆盖正在被映射的等同文件。第一次重新构建遇到这一复制错误，修改后 x64 构建通过。

分支的 Aidoku 单轮：首帧前 17.679 秒含翻译 4.698 秒，点击到提交 15.610 秒中约 12% 为翻译。松开至合成 14.316 秒中执行与分派占 11.993 秒。结果用于归因，不作为提速、真实上屏或插桩开销证据。Windows x64 主线重建后开启诊断运行执行限制、故障和可执行重映射三项通过。ARM64 翻译宿主交叉构建及 Platform 的 PE 与 x64 运行通过，ARM64 未实机运行。

相同条件下分别启用全帧和增量模式，Aidoku 设置页 390×844 的 329,160 个 RGB 像素完全相同，SHA-256 均为 e8644945aac7fcf95cc4452e1a47eb2031efce019d0b2517c4f9ad25ee71c0b8。原始帧位于本地 build/aidoku-layer-reference-32656。实际滚动帧率和 30% 点击降幅仍待验证。

## 2026-12-18 23:56:52 UTC+08:00

集成 codex/int-boot-signing 的 346d1c9，并复用完整用户态 87d310d 的签名状态查询和只读虚拟挂载实现。Windows 父进程用只读句柄固定已解析的 Mach-O，子进程继承同一文件和缓存映射。核对签名页和可信本地 IM4P 的真实 SHA-256 CodeDirectory 条目后才提供相应签名状态。BootTrust 按数据边界校验 DER 和条目，无独立 Apple 证书链证明，也未实现完整 spawn 启动约束。

Windows x64 主线重建通过，13 项 SystemRoot 验证只读系统，受控父子进程、异常缓存与退出。对 Apple 原版 iPhone14,7 24C69 文件，独立诊断验证 611,616 个已签名字节和 3,854 条缓存中的实际 launchd CDHash。首次实测源文件有另一工作树的硬链接，宿主正确拒绝，改用独立只读普通文件副本复测。真实 launchd 三次 CS_OPS_STATUS 均返回 0x24000003 并建立系统域，256 字节 fsck 启动策略仍返回 ENOTSUP，未放入或执行实际维护程序。远端 87d310d 的进程内翻译路径另有 fsck、mount 证据。

## 2026-12-18 23:58:57 UTC+08:00

集成 codex/int-utm 的 16aec78，复用 ioswine 6abc931e 的 SecItem DER、错误回复格式和 KeychainProbe。当前应用进程用有界内存保存精确账号与服务键的通用密码，支持增查改删、重复项目拒绝和空身份查询。限制在有应用数据目录的动态应用，排除 System Mode 及 trustd。明确拒绝访问组，退出时所有记录消失，未接入 Windows 凭据库或长期身份储存。

Windows x64 主线重建，原版 SecItem probe 和独立 trustd 并发 WSM 证书回放均通过。原版 UTM Remote 从身份查询 -25291 推进到真实空结果 -25300 后开始生成密钥，组合随机设备后确认打开 /dev/urandom。多次复跑仍遇到指令预算耗尽或来宾未映射读取，未验收 PKCS#12 导入、身份选择、持久化、TCP/TLS 或 ARM64。

## 2026-12-19 00:11:43 UTC+08:00

集成 codex/int-spawn-policy 的 9b9d06a。按原版 24C69 libsystem_kernel 初始化、_posix_spawn 和属性 setter 核对 256 字节布局，在既有 248 字节路径旁接受同等的已实现属性。按各字段实际尺寸检查附加策略及扩展指针。非默认启动类型、应用类型、崩溃行为或任务安全政策在 Windows 进程创建前明确拒绝，未将静态信任缓存命中用作跳过启动限制。

Windows x64 主线重建与 SystemBoot 两组通过。原版 24C69 在普通文件的只读验证目录重跑，三次签名状态和系统域建立成功。真实首个 fsck 请求报告 spawn-attr=256、spawn-files=3128、spawn-flags=408c、spawn-type=400、spawn-crash=3、spawn-launch=1、spawn-security=0，因 launch-type 返回 ENOTSUP。未执行维护程序。现场日志保留在 build/launchd-policy-24C69-main.log。

## 2026-12-19 00:13:32 UTC+08:00

集成 codex/int-portable 的 4ccfc3b。在可复现打包入口固定自包含 .NET、CPython 及 Pillow，核对上游依赖摘要并生成逐文件哈希清单和许可资料。应用库从包内加载 Python，也可继续使用开发目录的虚拟环境。保持原数据路径和快捷方式身份。只产出本地应用模式 ZIP，不打包固件、IPA、用户文件、Zig 和 WSM 独立进程剪贴板。

隔离工作树在缺少开发工具的 PATH 和无效全局 DOTNET_ROOT/PYTHONHOME 下，实际完成管理器导入外部 TapLamp、打开独立 UIKit 窗口和正常关闭，确认使用包内运行时。原版预览 572 项文件摘要全部通过。当前主线合入后既有 WPF 网络、剪贴板和快捷方式回归通过。Windows 11、ARM64 和独立无开发工具机器仍需验收，ZIP 不上传远端。

## 2026-12-19 00:14:08 UTC+08:00

验证 SpeedyNote 1.6.3 的维护者发布 IPA，SHA-256 6902b1bbb55ffe455bdb8fe588b67e65103e5beaaf5e93a39d67ebf67528498d，原生 ARM64、未加密、无嵌入预配文件。Windows x64 使用临时应用库、禁网和原版 24C69 框架。初试因精简系统缺 SystemVersion.plist，Qt 将版本识别为 -1。补入同版 Apple 原始版本文件与 UTF-8 LC_CTYPE 后，成功通过版本与 locale 检查，之后仍在 0x2d13ea890 的 ARM64 BRK 处退出 125，没有首帧。更新机器可读记录，保留 build/speedynote-locale.log。未修改 IPA、伪造系统版本或验收编辑/持久化。

## 2026-12-19 00:25:17 UTC+08:00

- 在有应用数据目录的 UIKit 窗口注册 Windows OLE 文件拖放。Unicode 文件列表走既有的安全暂存机制，复制成功后才给出 COPY 效果，并在标题短暂显示结果。文件进入可编辑的 Documents/Inbox，UIKit 文件选择器继续使用只读的 tmp/Inbox。窗口销毁时注销 OLE 目标。单次复制继续采用原来的 16 个文件、1 GiB 上限。
- Windows 10 x64 通过宿主构建、原 Inbox 安全回归、隔离桌面 Shell 拖放对象和文件选择器测试、正式宿主 PhotoPickerProbe 后台测试与 Quick 套件。拖放用 Windows Shell 生成 CF_HDROP，验证 Unicode、保留源文件、可编辑副本、拒绝目录和仅允许复制。当前验证未操作物理 Explorer 手势或 Windows ARM64；应用拖出、UIKit 放置回调和授权分享仍待实现。大型批次在 OLE 回调内同步复制。

## 2026-12-19 00:31:21 UTC+08:00

- 增加 iNT Manager 和 ipa.py 的卸载入口。确认后按 Windows 目录句柄原子移走整个安装，保存到同一应用库的独立 .removed 归档。正常启动、安装和私有组设置持有共享目录句柄，正在运行的 Windows 宿主持有自己的句柄。卸载请求独占删除权，运行或更新中的安装会拒绝卸载。归档保留数据、旧版本与重新导入前的目录恢复方式。
- Windows 10 x64 验证实际 UIKit 窗口在运行时禁止归档，关闭后可以卸载并取回原文件。工具链通过卸载恢复、其他应用继续启动、拒绝目录联接、更新和失败更新回归，Quick 套件通过。iNT Manager 的 win-x64 和 win-arm64 发布均通过 PE 架构检查。GUI 点击确认与 Windows ARM64 真机仍待验证。归档仍占用原有空间，快捷方式由用户管理。

## 2026-12-19 00:27:40 UTC+08:00

按 XNU 12377.121.6 的签名槽及 spawn 权限检查，复用现有 iDroid SuperBlob 和 SHA-256 页校验，从同一份已校验 CodeDirectory 核对 DER 权限以及签名约束槽。只有可信本地静态缓存中的 SHA-256 项和有效 DER 布尔项才能识别崩溃策略权限。带有未实现约束、非零缓存约束类别或无效约束数据的系统子映像在派发 WSM bootstrap 权利及创建 Windows 进程前明确拒绝。声明签名但签名校验失败的子执行文件返回 ENOEXEC。按 87d310d 对照原版固件，保留在独立 Windows 子进程中使用同一只读固定映像的主线路径。[XNU 签名槽](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb/osfmk/kern/cs_blobs.h) · [XNU spawn 权限](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb/bsd/kern/kern_exec.c)

Windows x64 重建通过，13 项 SystemRoot 全部通过，现有 spawn 夹具增加损坏签名分支。受控缓存类别 0 的签名子进程实际取得 Windows PID，父进程读取客体退出码 37。缓存类别 2 和损坏签名均在创建子进程前拒绝。损坏 DER 权限、损坏父进程约束以及重复约束槽分别通过离线拒绝检查。原版 iPhone14,7 24C69 launchd 的槽 7 和槽 9 核对通过，确认拥有签名保护的 com.apple.private.spawn-panic-crash-behavior，三次签名状态为 0x24000003 并进入系统域。

同版固件在缺少 fsck 和 mount 的隔离根下复测。原版首个 spawn 请求为 spawn-crash=3、spawn-launch=1，仍返回 ENOTSUP。启动约束求值和崩溃策略执行尚待实现，Windows ARM64 真机尚待验证。

## 2026-12-19 00:26:05 +08:00 · SpeedyNote 的客体 hw.machine

复用现有 iDroid 派生的 sysctl 表和 XNU 的只读 CTL_HW/HW_MACHINE 选择器（6,1）。查询返回虚拟 ARM64 的架构名 arm64，未引入具体 Apple 设备型号。沿用现有命名查找、大小查询、数值选择器与只读权限路径。XNU 参考：https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/kern_mib.c

Windows 10 x64、Unicorn、禁网和干净的临时应用库验证通过扩展的 tests/guest/sysctl.c。原版 SpeedyNote 1.6.3 IPA（SHA-256 6902b1bbb55ffe455bdb8fe588b67e65103e5beaaf5e93a39d67ebf67528498d）继续使用同一份原版 iOS 27.3 24C69 固件，未改动应用或 PAC。基线日志中两次 hw.machine 名称转 OID 查询均返回 ENOENT，随后的异常展开触发 libunwind 的 BRK 0xc471。修复后两次查询均成功，应用越过该崩溃点并运行 Qt 线程初始化。新阻塞为 pipe(2) 返回 ENOSYS，Qt 报告无法创建线程管道并中止。无首帧，编辑和持久化未验证。日志保存在主工作区的 .cache/roadmap-app004/base-next.log 和 machine-next.log。

## 2026-12-19 00:24:43 UTC+08:00

沿用 Unicorn 2.1.4 和 UIKit 阶段耗时，在 Aidoku 基准增加可选的查找计数。按通用、BR、BLR 和 RET 记录叶子助手快路径、回退命中和退回循环，另计外层循环查找、未命中与建链尝试。生成器只在诊断模式使用带额外参数的助手，沿用原查找键、预算和页权限。已连接的直接跳转绕过这些计数。

Windows 10 x64 的执行边界、可执行重映射和异常测试通过。原版 Aidoku 设置页 RGB 哈希前缀 e8644945aac7fcf9。释放到合成阶段共 46,095,700 次生成代码查找，RET 快速命中率 96.0%，BR/BLR 共 19,360,318 次回退命中，227,247 次外层查找。记录在 build/aidoku-dispatch-6f91554.log。同期有其他构建，未据墙钟比较性能。下一项验证将沿用 QEMU 动态 BTYPE 构造完整翻译块键。

## 2026-12-19 00:41:54 UTC+08:00

- iNT Manager 的目录设置新增本地 IPSW 准备入口。复用现有 iuwp-firmware 和共享资源清单，在目标位置同级创建临时目录。顺序提取原版系统资源、Objective-C trampoline、dyld 缓存及子缓存。宿主检查通过后才移动到新系统目录，用户保存后采用。取消或失败会清理暂存，已有目标不会被覆盖。
- 首次新目录的 PhotoPickerProbe 能出首帧，但原版 UIKit 报 Artwork 缺失。根据客体异常把原版 UIKit/Core Info.plist、Artwork Info.plist 和 Assets.car 补进清单，一并准备已经用于真实应用的 SystemVersion 和 UTF-8 locale。
- Windows 10 x64 通过双架构 Manager 发布构建、已有目标保护、损坏 IPSW、取消和暂存清理验证。用现有 Apple 原版 27.3/24C69 下载缓存范围还原本地稀疏 IPSW 驱动 Manager 的实际准备流程，宿主验证通过；新建运行环境上的 PhotoPickerProbe 后台选择与取消回归通过。本地记录在 build/firmware-preparation-7frnr50j/extracted-final 和测试日志。未操作实际图形选择对话框，尚无完整 IPSW 和 Windows ARM64 实机结果。便携包内置提取器另行验收。

## 2026-12-19 00:35:33 UTC+08:00

对照完整用户态分支 87d310d。其进程内路径读取 spawn 属性的 flags、信号缺省值和屏蔽值，未应用后续启动及崩溃策略。主线从原版 iPhone14,7 24C69 已验证的父签名槽解析 LWCR v1。该约束类别为 0，仅要求 is-kernel-proc=true。宿主启动初始系统进程时核对该约束、签名页及本地静态信任条目，再记录内核父身份。拒绝缺失信任条目、无效签名、损坏或超出已实现范围的显式约束。子进程的隐式类别和其他约束继续使用拒绝路径。启动类型诊断区分已核验的 init 与普通客体 PID 1，暂不放行 launch-type=1。[XNU 启动类型](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb/osfmk/kern/cs_blobs.h) · [XNU 启动约束入口](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb/security/mac_process.c#L867)

Windows x64 通过 13 项 SystemRoot 和现有签名校验。无信任缓存、损坏父约束和损坏签名这三种离线副本在客体执行前分别被拒绝。原版 launchd 在维护程序缺席的只读实验根内打印 system-init=verified kernel-parent，三次签名状态为 0x24000003，并进入系统域。首个请求仍为 launch-type=1、psa_apptype=0x400 交互式守护进程、crash=3，返回 ENOTSUP，未创建 Windows 子进程。本轮未执行 fsck 或 mount。Windows ARM64 真机及目标约束类别、进程调度和崩溃动作仍待验证。[XNU 进程类型](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb/bsd/sys/spawn_internal.h#L322)

## 2026-12-19 00:33:23 +08:00 · SpeedyNote 的 Darwin 匿名管道

按 iDroid a64df1c 的 kernel/bsd_fs.cpp 和 XNU sys_pipe.c 实现 pipe 与 pipe2 的双寄存器返回。复用原有客体流队列和描述符等待，在现有 FD 表中保留单向读写端点、独立访问模式、关闭时的 EOF/EPIPE、非阻塞状态、select/poll 和 512 字节原子写入语义。匿名管道可用于禁网进程，未打开宿主套接字，也未增加跨进程共享。XNU 参考：https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/sys_pipe.c

Windows x64 构建通过。定向验证覆盖禁网管道、双 FD 回传、读写权限、select/poll、复制关闭、EOF/EPIPE、短空间原子写入和描述符耗尽回滚，已有 AF_UNIX socketpair 回归通过。Windows ARM64 实验性原生宿主交叉编译通过，未在 ARM64 实机运行。管道跨进程继承、kqueue 和 SIGPIPE 投递尚未覆盖。

官方 SpeedyNote 1.6.3 IPA、iOS 27.3 24C69、Windows x64 Unicorn 与临时应用库。两次 pipe 调用成功后 Qt 进入帧提交和退出流程，单帧与等待八次额外更新后均以 0 退出。两次 1024×768 捕获均为全黑，未验证可见界面、编辑或持久化。日志见主工作区 .cache/roadmap-app004/pipe-next.log 和 pipe-wait.log，后者请求八次额外更新并记录 Metal IOMainPort 和 IOSurface 事件注册失败。Qt 6.9.3 的 iOS 插件使用 QRhiBackingStore，启用 Metal 时将 RasterSurface 提升为 MetalSurface。源码参考：https://github.com/qt/qtbase/blob/v6.9.3/src/plugins/platforms/ios/qioswindow.mm

## 2026-12-19 00:29:47 UTC+08:00

复用 Unicorn 2.1.4 原有的 BTI 能力判断和动态 BTYPE 合成，让叶子助手和通用查找共用完整 AArch64 标志。单步、调试、缓存键失效及代码权限继续沿用原实现。

Windows x64 链接通过。本地直接比较从上游及候选源码提取的标志计算，分别在普通和调试守卫下覆盖 128 种 AArch64、单步、BTI 能力及缓存/动态 BTYPE 组合。现有指令与时间边界、可执行重映射、异常测试、三种 ARM64e 格式和认证返回检查通过。原版 Aidoku 的设置页画面前缀保持 e8644945aac7fcf9。抬手至合成阶段 BR/BLR 回退命中从 19,360,318 降到 369,037，外层查找约 22.7 万次。原始记录在 build/aidoku-btype-dispatch.log。同期负载不同，尚未用关闭诊断的交替测量确认墙钟收益。ARM64 真机待测。

## 2026-12-19 00:34:39 UTC+08:00

补录 818527b 的两轮无插桩交替实测。按照基线、候选、候选、基线的顺序运行同一 Aidoku 设置操作，使用同一固件和 UIKit 桥，每次独立安装。四轮最终画面完整摘要一致。首帧为 16.543、28.786、19.266、16.065 秒，抬手到提交为 26.191、20.164、14.280、12.324 秒。若干并行链接与交叉编译和各轮重叠程度不一，端到端提速待同条件复验。原始记录为 build/aidoku-btype-abba.log。

## 2026-12-19 00:44:10 +08:00 · UTM Remote 的原版 PKCS#12 导入

扩展 ioswine 派生的 trustd 请求解析器，精确匹配原版 SecPolicyCreateBasicX509 的单项策略与全部布尔检查（含 NoNetworkAccess）。仅在原版隔离 trustd 可用时转发 Basic X.509，保留现有消息大小、类型、任务归属和回复校验路径。未安装测试证书或改动 TLS 判定。Apple 源码：https://github.com/apple-oss-distributions/Security/blob/main/OSX/sec/Security/SecImportExport.c

Windows x64 下 trust_wire 回归通过，含禁用 NoNetworkAccess 的反向测试。复用 ioswine KeychainProbe 生成临时 RSA-4096 及与 UTM 同格式的 PKCS#12，原版 SecPKCS12Import 返回一项，导出的证书 DER 与本地夹具完全一致，自签名证书仍未通过信任评估。原有临时 Keychain 隔离测试、TLS 证书接受/拒绝和 trustd 失败路径也通过。测试使用同版 24C69 原始固件、禁网和独立应用目录。

官方 UTM Remote 5.0.9-2 IPA（SHA-256 1b0911ebb7675312518c6e592a9d8d478688f893b5d500125ed2d5d434f69c0b）在 Windows x64、Unicorn、显式回环 DNS-SD 夹具上验证。原版应用完成 RSA-4096 生成并经原版 trustd 评估导入链，随后首次抵达 SecItemAdd，返回 -4 并显示在连接编辑器内。采集脚本随后耗尽执行预算。未验证身份持久化、TLS 握手或远程连接。复用同版独立固件目录，普通文件为复制件，保持原有硬链接保护。主工作区证据为 .cache/roadmap-app002/utm-native-import.log 和 utm-native-import.png。

## 2026-12-19 00:54:09 UTC+08:00

- 根据现有 Windows 宿主、应用容器、会话授权、剪贴板和 System Mode 签名检查记录权限边界，供 Roadmap 2.0 的隔离验收使用。检查架构与测试入口链接。当前仍仅限可信 IPA 和固件，持续跟踪真实应用授权撤销和两种架构的 Windows 资源隔离。

## 2026-12-19 00:54:20 UTC+08:00

- 增加可选 IUWP_DIRECT_COMPOSITION 路径。每个提交的 UIWindow 纹理映射到 DirectComposition 表面，D3D11 按既有纹理差异更新数据。显式引用下方图层，依次建立预乘 Alpha 的合成树。按视口缩放，窗口绘制回退时保留 CPU 读回和原有 Direct2D 拖动预览。
- Windows 10 x64 三层、透明叠放、4 字节局部更新和既有两条图层路径均通过。初轮用空参照层会反向叠放，修正后 DWM 实际窗口读回通过。Windows x64、ARM64 翻译和 ARM64 原生宿主均编译，ARM64 实机未运行。真实 Aidoku 滚动、设备丢失注入及帧率验收另行记录。刷新状态表中的已合并 boot、SpeedyNote、UTM Remote 和 BTYPE 证据。

## 2026-12-19 00:51:58 UTC+08:00

新增独立的 Windows x64 固件提取器便携包。构建开关 -PrepareDistribution 生成 iuwp-firmware.exe、对应源码归档和独立 SHA-256 清单。-IncludeFirmware 只接收摘要匹配的构建产物，安装位置与现有 Manager 一致。Go 1.26.12 的实际链接记录共 19 项，逐项核对固定版本、许可证和所需 notices。保留 GPL-3.0 的 iDroid 适配器、MIT 的 AEA、Apple LZFSE BSD、Corellium libzbitmap MIT、HashiCorp LRU MPL、Go、Zig 和 MinGW 来源及重建说明。常规包仍默认不带提取器。固件、IPA 和开发工具未进入 ZIP。[Go 许可](https://go.dev/LICENSE) · [iDroid 源码](https://github.com/tiann/iDroid/tree/a64df1cec9600a74c423cf9f0f61a056b09be953/tools/fwprep/aea) · [LZFSE 许可](https://github.com/lzfse/lzfse/blob/e634ca58b4821d9f3d560cdc6df5dec02ffc93fd/LICENSE) · [libzbitmap 许可](https://github.com/eafer/libzbitmap/blob/2fcb0809f5879697c6f97df8058e9f7b1df96e0d/LICENSE)

Windows 10 x64 复用本地 Go、Zig、模块及便携依赖缓存。提取器与 AEA 两组 Go 测试通过，完整便携包生成并通过 574 个文件的 SHA-256 核对。源码归档禁用 Go 模块代理之后，可解析含 19 个外部模块的依赖图。破坏二进制摘要后，打包在 WPF 构建前拒绝产物。解压版提取器在仅含 Windows System32 的 PATH、无可用 Go 或 Zig 下，读取已有 24C69 原版稀疏 IPSW，提取的原版 SystemVersion.plist 与原版准备结果逐字节相同。提取器 SHA-256 为 c1391937a778ee9006ec25570f90f4433f3d42970e5014986127d5f69cc481af，对应源码归档 SHA-256 为 b3ecef67e9c87a1bf75576fd7cd5120e4bbd5b85c1248b1f0438a7e966c6ff6b。包只在隔离工作树 build/iNT-portable-win-x64-firmware.zip 生成。本轮未重跑图形向导或完整缓存提取，Windows 11、Windows ARM64 及独立无开发工具系统尚待实测。

## 2026-12-19 00:52:20 UTC+08:00

根据原版 Aidoku 首帧前的 I/O 诊断，整页读取累计 1.730 秒，slide-start 项仅 37.893 毫秒。共享缓存文件改用同步 Win32 ReadFile 的显式 64 位偏移，省去独立定位。保留文件范围、短读错误、按需分页、页权限和认证链。沿用现有稀疏缓存用例，将数据放到 4 GiB 以上验证偏移高位。

Windows x64 候选链接和全部 14 项 Cache 回归通过。用相同固件、Unicorn 静态库与 UIKit 桥对照，首轮两版各读 10,606 页，主机整页读取总耗时为 1,159.162 和 344.303 毫秒。首个提交后立即截图的摘要不同，原测量在反向顺序前退出。此阶段仅记录实际 I/O 和首次提交观测，稳定画面、反向比较和 ARM64 实机仍待验证。

## 2026-12-19 00:54:50 UTC+08:00

补录 Aidoku 的反向对照。先运行偏移读取宿主，再运行原宿主。两版首次提交前均读取 10,605 页，整页读取累计 365.177 和 1,194.727 毫秒。进程首次观察到客体提交分别为 14.296 和 14.527 秒。沿用现有设置页的稳定画面对照，两版完整 RGB 摘要相同。测量与另一应用运行有重叠，确认约 70% 的整页读取耗时下降，端到端冷启动收益仍待独立验收。原始记录为 build/aidoku-first-frame-cache-ba.log。

## 2026-12-19 00:55:27 +08:00 · 原版 SecIdentity 证书和 RSA 私钥往返

沿用 ioswine XPC/DER 解析器和每客体进程的易失 Keychain。按原版 SecItemAdd 的两条请求存储软件 RSA 证书和 PKCS#1 私钥。查询用证书 pkhh 和私钥 klbl 配对，并核对两侧 DER 中的 RSA 公钥参数，经原版 Security 还原 SecIdentity。只接受受支持的本地条目属性，未处理的访问分组和证书策略均返回错误。私钥代码未写盘，退出清零存储缓冲区，未调整证书信任或 TLS。参考 https://github.com/apple-oss-distributions/Security/blob/main/OSX/sec/Security/SecItem.m

Windows x64 Unicorn 下复用原版 KeychainProbe 验证。仅加入证书时身份查询返回未找到。加入完整身份后可以用查得的私钥签名，并以证书公钥验签，导出的证书 DER 与临时夹具相同。另验证重复登记、拒绝未实现的策略、同一数据目录重启后身份为空，以及原有口令条目隔离。该范围未实现持久化、证书策略过滤或删除。

官方 UTM Remote 5.0.9-2、原版 iOS 27.3 24C69 和显式回环 DNS-SD 夹具，实测证书与私钥两次登记均成功。连接编辑器越过先前的 -4，进入连接等待并发出 mDNSResponder DNSServiceResolve 操作 7。目前操作 7 仍未实现，未到达 TLS 握手，也未验收远程连接。主工作区记录为 .cache/roadmap-app002/utm-native-identity.log 和 utm-native-identity.png。

## 2026-12-19 01:01:29 UTC+08:00

- 将实际 Aidoku 图层验证接入既有基准的 --direct-composition。使用原版 Aidoku v0.9-4、iOS 27.3 24C69、Windows 10 x64 和 Intel HD Graphics P530，在 Win32 窗口打开并滚动设置，RGB 摘要 e8644945aac7fcf9 与基线一致。当前整合宿主记录 3 次 DirectComposition 绘制及 5,567,640 字节上传，1.610 秒拖动期间观察到两次客体提交。两轮跟踪用于功能和图层数据验证，未用于关闭跟踪的性能结论。
- 整合宿主通过 27 项 Cache/SystemRoot、匿名管道和向量 I/O、两项原版 Security/Keychain 用例及 x64 平台回归。普通构建链接的几个客体探针带有 libSystem 依赖，用已有 tests/ld64.py 链接缓存测试所需的独立探针后通过。x64 和两种 ARM64 宿主编译及 PE 架构核对通过，ARM64 真机未运行。实施状态更新页偏移读缓存、应用内易失证书私钥、真实 Aidoku 图层路径和便携提取器证据。

## 2026-12-19 01:03:20 UTC+08:00

按 XNU 实现 POSIX_SPAWN_PANIC_ON_NON_ZERO_EXIT。仅接受拥有本地静态信任缓存和签名 DER 证明的崩溃策略权限的调用方，其他崩溃位、截止时间和未实现的启动策略继续拒绝。Windows 子进程用宿主内部退出标签表明正常客体退出。父进程复用进程句柄和现有 Job，关键子进程正常返回非零时终止这次客体启动及其余子进程。等待、系统调用和执行检查点均可观察到退出。宿主或翻译失败归入异常结束，Windows 本机仍正常运行。[XNU 标志](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb/bsd/sys/spawn.h#L81) · [权限检查](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb/bsd/kern/kern_exec.c#L4322) · [退出语义](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb/bsd/kern/kern_exit.c#L1680)

Windows x64 重建、13 项 SystemRoot 回归和签名专用夹具通过。受控签名父进程的子进程返回 0 时继续运行，ARM64 BRK 导致的宿主异常结束不会触发非零退出策略。其他崩溃位、截止时间和显式 false 权限均在建进程前拒绝。返回 37 时分别验证休眠等待中的父进程和正在执行循环的父进程都会退出。在休眠场景中，Windows Job 同时回收了仍挂起的兄弟进程，两个 Windows PID 均已退出。日志在隔离工作树 build/critical-exit-*.log。

原版 24C69 launchd 在 fsck 和 mount 缺席的只读根中再次通过签名父约束并进入系统域。首个请求仍因 launch-type=1 返回 ENOTSUP，未创建宿主子进程。crash=3 还需建模崩溃信号与退出原因。XNU 的 DAEMON_INTERACTIVE 包含 Mach 静态优先级捐赠，目前仍拒绝该类型。未执行维护程序或验收真实系统服务，Windows ARM64 真机尚待验证。[XNU 守护进程策略](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb/osfmk/kern/task_policy.c#L1947)

## 2026-12-19 01:03:42 +08:00 · 回环 Bonjour SRV/TXT 解析

沿用 ioswine 派生的共享 DNS-SD 连接、Windows DNS 编解码和显式回环提供者。DNSServiceResolve 独立连接先向同一已授权提供者确认 PTR，再并行请求 SRV 和 TXT。仅接受 localhost 及其保留子域的 SRV 目标，回送实际端口和原始 TXT，缺少 SRV 返回 NoSuchRecord。支持请求完成前取消，目前每次请求在首次完整结果后释放查询。未扩大 DNS 或连接授权。Apple mDNSResponder d4658af3 参考：https://github.com/apple-oss-distributions/mDNSResponder/blob/d4658af3/mDNSShared/dnssd_clientstub.c

Windows x64 Unicorn 下本地 DNS、browse、TXT 与新增 Resolve 回归通过。覆盖了正确端口和二进制 TXT、取消、缺少 PTR、缺少 SRV、非回环目标、未设置提供者及 client 模式隔离。

官方 UTM Remote 5.0.9-2 在禁用外部网络的独立回环夹具收到原版 op 67 Resolve 回复，对应本地 TLS 监听端口 61531。PTR、SRV、TXT 的 UDP 请求和客户端读回均见跟踪。此后应用提示连接超时，本地监听端未收到 TCP 或 TLS 流量，采集脚本最终达到执行预算。主工作区证据为 .cache/roadmap-app002/utm-native-resolve.log 和 utm-native-resolve.png。远程连接未验收。

## 2026-12-19 01:12:58 UTC+08:00

- Platform 套件支持显式传入便携 ZIP，复用既有 TapLamp 样例和隔离桌面。检查文件路径、完整清单和 SHA-256，校验可选提取器的对应源码，再在只含 Windows System32 的 PATH 下调用包内 Python 导入样例、检查首帧、打开并关闭解包后的 Manager。
- Windows 10 x64 上 574 个条目的便携预览通过，项目源码检查点 d93a54c。另验证包内提取器输出的原版 24C69 SystemVersion.plist 与新准备环境逐字节相同。产物和记录位于 build/iNT-portable-win-x64-firmware.zip、build/iNT-portable-win-x64-firmware.qa.json 与 build/test-results/5f839bcd-82be-460b-8788-c79414ad0b28。ARM64 真机仍待验证。
- 重新构建含主线非零退出和 SRV/TXT 解析的 x64 宿主。13 项 SystemRoot、签名关键子进程的七个模式及 3 项原有和新增回环 DNS 回归通过。WSM 多服务目录以两个独立原版 Foundation 服务验证共享查询和未授权拒绝，使用受控应用探针记录。

## 2026-12-19 01:10:53 UTC+08:00

把系统子进程非零退出策略纳入 tests/cache.py 的 SystemRoot 定向回归。沿用 spawn.c、现有 LLD 工具和临时系统根，针对同一个测试 Mach-O 加入一个 DER 权限槽和一条本地生成的临时静态缓存记录。这些签名材料只供测试使用。现有签名损坏回归复用同一段 Mach-O 加载命令读取逻辑。

Windows x64 上重建 spawn 夹具。具备签名权限的父进程正常回收退出码为 0 的子进程，客体返回 37 时中断正在等待的本次启动。带有签名保护的 false 权限会在创建 Windows 子进程前返回 ENOTSUP。已有非授权 PID 1、损坏签名和普通子进程退出回归仍通过。运行 python -B tests/cache.py SystemRoot.test_boot_spawns_critical_child 可单独重放。主工作区已整合的 Windows 宿主通过全部 14 项 SystemRoot。本次只改测试和记录，未运行 Apple 固件、维护程序或 ARM64 真机。

## 2026-12-19 01:11:22 +08:00 · Bonjour 回环目标的 GetAddrInfo

原版 UTM Resolve 回包后，请求 GetAddrInfo 的 flags 为 0xc010d000、接口为 1、协议为 0。诊断记录显示原路径因附带的 0x00100000 标志而拒绝请求。按 Apple 的 kDNSServiceFlagsIncludeAWDL 仅在明确启用回环提供者、接口为客体 lo0 且目标为 localhost 保留域的情况下识别该附加标志。沿用原有 IPv4 和 IPv6 回环答复，不引入 AWDL 接口或其他 DNS 路径。Apple mDNSResponder d4658af3 参考：https://github.com/apple-oss-distributions/mDNSResponder/blob/d4658af3/mDNSShared/dns_sd.h

Windows x64 Unicorn 通过现有本地 DNS、browse/TXT 与 Resolve 定向回归。测试核对两族回环地址，并拒绝关闭提供者、client 模式和非回环名称上的同一标志。原版 UTM Remote 5.0.9-2 读取 localhost 地址结果并创建 AF_INET/TCP 套接字，随后两次 connectx 返回 EOPNOTSUPP。该次回放未观测到 TCP 或 TLS 握手，未验收远程服务。主工作区证据见 .cache/roadmap-app002/utm-native-addrinfo.log 和 utm-native-loopaddr.log。

## 2026-12-19 01:07:52 UTC+08:00

复用 Unicorn 2.1.4 的块入口预算和退出检查，把客体 PC 同步放到可能调用 iNT block helper 的路径。Aidoku 已有采样在启动和设置交互都命中短消息分派块。两个正常运行的分支在进入 helper 前同步 PC，各指令保留原有的 PC 恢复元数据，预算和退出判断的顺序保持一致。

Windows x64 两版链接成功。通过既有运行边界、故障、可执行重映射、线程退役、工作队列和共享缓存撤销执行回归七项，以及 ARM64e 调用与认证返回检查。最初的线程退役测试用了本地旧 semawait 夹具，两版均复现空输出。用当前夹具复测通过。原版和候选在只读写入、取消映射访问和错误 SVC 的跟踪中分别报告同一故障 PC 0x1000006b0、0x100000748、0x10000095c。

同版 Aidoku、iOS 固件和 UIKit 桥的无插桩 A/B 通过设置页完整 RGB 比对。首帧为 15.651 和 13.940 秒，抬手到提交为 15.374 和 13.103 秒。另一应用运行与该轮重叠，端到端效果待重复测量。原始记录在 build/entry-pc-runtime.log 和 build/aidoku-entry-pc-ab.log。ARM64 真机待验证。

## 2026-12-19 01:21:52 UTC+08:00

- 便携预览新增 -Architecture arm64。复用 x64 打包步骤，选择对应的 Unicorn Windows 宿主、.NET/WPF、CPython 和 Pillow，按官方固定版本与哈希获取所需文件。ARM64 Manager 位于 build/Library-arm64。打包前核对原生 PE，指定 -IncludeFirmware 时额外验证相同架构的提取器与对应源码归档。
- 在 Windows 10 x64 上交叉生成 ARM64 基础包和带提取器的包。带提取器的归档通过 572 个文件摘要与 14 项 ARM64 原生 PE 检查，包含官方 ARM64 Python 和 Pillow、自包含 .NET/WPF、应用宿主及原生 iuwp-firmware。使用静态模式保存证据，ARM64 真机执行仍需验收。

## 2026-12-19 01:19:06 UTC+08:00

为 tools/build-firmware.ps1 增加 -Architecture arm64。沿用 Go 1.26.12、Zig 0.14.1、AEA 及原有模块和许可核对。Windows x64 可用 aarch64-windows-gnu 交叉构建。可执行文件、对应源码和分发清单放入 build/arm64。清单沿用 schema 1，平台为 win-arm64。默认 x64 继续使用原有 build 路径和 win-x64 清单。发布构建产物前核对 PE 架构和 Go 构建标记。[Go 1.26 链接器](https://go.dev/doc/go1.26#linker) · [Zig 0.14 平台支持](https://ziglang.org/download/0.14.0/release-notes.html)

Windows 10 x64 上复用缓存完成两架构构建。ARM64 提取器和两组测试程序均识别为 PE 0xAA64。提取器记录 windows/arm64、CGO_ENABLED=1，与 x64 的 19 个实际链接模块及 Windows Kernel32/UCRT 导入一致。可执行文件 SHA-256 为 fa050cbd5e80129ac9e5b953c823a248b83fdca753f8705938a1db73ec417e27，对应源码归档 SHA-256 为 660c51e5820097d030d77aee8243acd6259fb52cd94e9c07c7e86db28db782b7。默认 x64 的两组 Go 测试、PE 0x8664、分发归档校验和提取器帮助命令均通过。ARM64 测试程序已链接，原生执行及固件提取尚待 Windows ARM64 真机验证。本轮未修改便携包入口。

## 2026-12-19 01:20:41 +08:00 · 原版 UTM 经 lo0 建立回环 TCP 与 TLS

官方 UTM Remote 5.0.9-2 的两次 connectx 调用均指定客体 lo0（接口 1），无源地址及附加数据，目的分别为 IPv4 与 IPv6 回环。仅在回环网络模式下，为这种普通 TCP 连接复用现有 Winsock 连接、目标校验和非阻塞等待。其他源接口、源地址、附加发送参数及外部网络许可继续由现有路径处理。XNU ABI 参考 https://github.com/apple-oss-distributions/xnu/blob/main/bsd/sys/socket.h

Windows x64 Unicorn 的现有非阻塞 TCP 和新增定向回归通过。验证了 IPv4 与 IPv6 lo0、拒绝其他接口和非回环目的地址，以及使用复制描述符完成数据传输。官方原始 IPA 继续通过此前的身份登记、Bonjour Resolve 和地址解析，真实监听端 127.0.0.1:62605 收到 TCP 和 ClientHello，并协商 TLS 1.3。

同一次测试中，原版 UTM 显示主机尚未受信任，并要求核对指纹后手动确认。证书评估请求经现有桥接记录为 decode=4，表示存在未知字段；该改动未调整证书策略。夹具是普通 TLS 服务，未确认主机信任，未验收 UTM RPC、互认证或虚拟机控制。脚本在停留于确认界面时达到执行预算。证据位于主工作区 .cache/roadmap-app002/utm-native-connectx.log、utm-native-tls.log、utm-native-tls-listener.log 和 utm-native-tls.png。

## 2026-12-19 01:25:05 UTC+08:00

- 更新 UTM Remote 的验收边界。原版客户端在明确授权的回环环境中完成证书/私钥登记、Bonjour 解析、lo0 地址查询及 connectx。真实本地监听器记录 TLS 1.3，应用显示服务端证书指纹确认，远程 RPC 和虚拟机操作仍待验收。
- 整合 Windows 10 x64 宿主通过 14 项 SystemRoot（含签名非零退出自动回归）、缓存分支权限、执行预算、异常及重映射，以及 6 项回环 DNS 和网络权限回归。便携包测试继续把架构静态检查与真机执行分开。

## 2026-12-19 01:28:26 +08:00 · 核正 trustd 操作号与 UTM 证书诊断

复核上条记录中的 decode=4。原版 iOS 27.3 24C69 在建立 TLS 后发送操作 113，线上字典只含 operation、eventName 和 eventAttributes，与 Apple Security-61901.120.67 的 Networking Analytics 操作号和结构一致。此前日志固定标成 op8。使用现有 ioswine XPC 解码器读取唯一的无符号操作号，诊断只记录操作号和解析状态。真正的证书评估仍执行原有解析、路由和回复验证，遥测仍返回不支持。[操作号](https://github.com/apple-oss-distributions/Security/blob/Security-61901.120.67/OSX/sec/ipc/securityd_client.h#L294) [Apple Security 客户端](https://github.com/apple-oss-distributions/Security/blob/Security-61901.120.67/OSX/sec/Security/SecTrust.c#L2909) [原版 trustd 接收逻辑](https://github.com/apple-oss-distributions/Security/blob/Security-61901.120.67/trust/trustd/trustd.c#L420)

Windows x64 宿主重建通过。官方 UTM Remote 5.0.9-2 回放的日志分别记录了 PKCS#12 导入期间的 op8、单张证书和 TLS 期间不受支持的 op113。真实回环监听端再次协商 TLS 1.3。原版 UTM 显示主机未受信任，要求从可信渠道核对对端叶证书的 SHA-256 指纹。保留确认界面，跟踪脚本达到执行预算后退出。RPC、互认证、配置持久化及虚拟机控制仍待验收。主工作区证据见 .cache/roadmap-app002/utm-native-trust-op.log、utm-native-trust-op-listener.log 和 utm-native-trust-op.png。[UTM 连接逻辑](https://github.com/utmapp/UTM/blob/v5.0.9-2/Remote/UTMRemoteClient.swift#L111) [UTM 指纹计算](https://github.com/utmapp/UTM/blob/v5.0.9-2/Remote/UTMRemoteKeyManager.swift#L130)

trust_wire 核对实际的 op8、op113、错误类型和重复操作字段。使用同版 24C69 固件和主工作区现有 trust 探针，通过 TLS.test_security_framework 的显式 CA、错误主机名、过期及默认信任用例，以及 TLS.test_broken_daemon_does_not_fall_back。

## 2026-12-19 01:31:39 UTC+08:00

复测主线 7816d72 的已打包 Windows x64 宿主。核对便携 ZIP 清单中的宿主及 UIKit 桥摘要后，沿用原版 Aidoku 0.9-4、iOS 27.3 24C69 和 390×844 隔离窗口，错开其他运行任务。仅运行现有设置页基准三轮。沿用桥接标记计量客体阶段，并用现有 PrintWindow 捕捉 Windows 客户区内容，分别计时。

三轮设置页 RGB 摘要完全相同。首次观察到客体提交和首次 Windows 内容读回的中位数分别为 13.671 和 13.839 秒。客体抬手到提交中位数 12.300 秒，Windows 投递抬手到读回设置页中位数 13.749 秒。以 Windows 读回口径计算，启动和设置点击距 0.5 目标分别差 5.839 和 13.449 秒。DWM 实际上屏尚待独立测量。逐轮数据在 docs/PERFORMANCE.md，原始记录在本地 build/aidoku-packaged-7816d72-window.log。

## 2026-12-19 01:37:35 UTC+08:00

Application Mode 复用 System Mode 的 Windows 子进程启动、Job、客体 PID、wait4 和退出回收。安装器将同一包内的薄 ARM64 MH_EXECUTE 助手摘要绑定到安装版本，通过宿主启动参数发放给该版本。最多登记 16 个直接助手。子进程从核对摘要及签名策略的只读句柄加载，沿用该安装的 /App、/Data、Bundle ID、普通应用 UID/GID 及网络模式。外部宿主路径、跨容器路径、未登记文件、嵌套 Bundle、系统守护程序路径及覆盖动态加载器或服务授权的变量均被拒绝。现有只读及防链接机制照常执行。Apple 的原版 XPC 服务由 launchd 管理，本次实现对应直接调用 posix_spawn 的包内助手。[Apple 包内助手](https://developer.apple.com/documentation/xcode/embedding-a-helper-tool-in-a-sandboxed-app) · [Apple XPC 生命周期](https://developer.apple.com/documentation/xpc)

Windows x64 重建及全部 14 项 SystemRoot 通过，包括原有 WSM bootstrap 和签名退出策略。应用库的 25 项启动器回归和同安装助手测试通过。真实安装探针检查同一数据目录的往返、准确的客体 PPID、网络关闭、客体退出码 37 及 reap 后 ECHILD。拒绝了另一已安装应用的实际 Windows 路径、嵌套 .appex、系统守护程序、遍历、启动后添加的助手和篡改摘要的助手。使用原版 iOS 27.3 24C69 dyld 和共享缓存复测签名的受控应用。应用 Windows PID 34568，助手 Windows PID 34588，客体子 PID 2，wait4 正常收集退出。日志在 build/app-spawn-original-24C69.log，未执行系统守护程序。

现有路径只覆盖受信安装的直接子进程、默认 /Data 工作目录及原有合成文件描述符继承。未验收递归启动、嵌套 App 扩展、子进程的 WSM/XPC、剪贴板、共享 Keychain、第三方 IPA 中的实际助手和 Windows ARM64 真机。

## 2026-12-19 01:42:43 UTC+08:00 · Aidoku 连续运行验收入口

复用已核对原版 IPA 摘要的 Aidoku 窗口基准。可选持续运行同一个隔离 Win32 客体，按指定间隔切换 Library 和 Settings，等待客体提交并核对实际读回的选中标签。每次记录累计时间、Windows PID、提交内存、峰值、句柄数与 RGB SHA-256，完成后正常关闭应用。默认基准行为继续使用原有短流程。

Windows 10 x64、原版 iOS 27.3 24C69 和现有便携宿主通过短程验证。相同 PID 先后显示 Settings、Library、Settings，句柄数三次均为 529，返回 Settings 的完整图像摘要一致，窗口正常退出。独立的两小时运行需统计实际持续时间及资源趋势。同步更新三轮冷启动及交互验收表，采用便携宿主的实测读回数据。

## 2026-12-19 01:40:12 UTC+08:00 · 原版 SwiftUI Calculator 离线运算及历史持久化

选取 c12n 自行发布的 MIT 计算工具 SwiftUI Calculator 1.1.1 (3)，源码标签提交 eb6097733c9d5191437508ce61f7f1af408e4cab。官方资产 679602423 为 387573 字节，下载 SHA-256 与 GitHub 发布元数据中的 7c309a4575f10f05f0a97e6e4459182d68256620759dcacd5e93c98d1fadc662 相同。复用 iDroid 静态检查确认 com.c12n.calculator、ARM64、cryptid=0、最低 iOS 17.0，包内无 provisioning profile。安装后主程序与发布包内主程序的字节一致。[官方发布](https://github.com/c12n/swiftui-calculator/releases/tag/v1.1.1) · [MIT 许可证](https://github.com/c12n/swiftui-calculator/blob/v1.1.1/LICENSE)

在独立工作树 d20edc8 上使用现有 IPA 安装和帧回放，Windows 10 x64 / Unicorn、原版 iOS 27.3 24C69、390×844、禁网。固定现有宿主快照 SHA-256 e971556f1fa73e39e4fbea17e96f4371065303be654219391eb614a5de68cdb0。原版界面首帧通过。在同一测试容器按下 `2 3 + 1 9 =`，屏幕显示 42，关闭时退出码为 0。应用自己的 UserDefaults 在该容器保存一条记录，表达式为 23 + 19、显示结果为 42、精确数值为 42。重新启动一个客体进程，点开左上角 History 后显示同一条记录，第二次退出码也是 0。[原版历史存储](https://github.com/c12n/swiftui-calculator/blob/v1.1.1/Calculator/History.swift)

统一沿用 `tools/ipa.py run --uikit --network off --display 390x844 --frame ... --close-after-frame`。回放先等 4 帧，再按归一化坐标 `0.377,0.825`、`0.618,0.825`、`0.862,0.825`、`0.138,0.825`、`0.618,0.603`、`0.862,0.936`，输入间隔 2 帧，最后等待 8 帧。重启后等 4 帧，点击 `0.092,0.036` 再等 8 帧。第一次带跟踪的较长回放在输入等号前达到预算，缩短帧等待并使用无跟踪回放后完成操作和重启验证。

兼容级别评为 B。操作键的 Liquid Glass 色底不完整，原版 UIKit 另有场景归档写入 EACCES。转换器、触感反馈、独立 Win32 窗口和 Windows ARM64 暂未验收。主工作区证据和本地回放脚本在 .cache/roadmap-calculator，文件为 calculator-first.png、calculator-computed.png、calculator-reopened.png、calculator-replay.log 和 replay-calculator.py。

## 2026-12-19 01:41:15 UTC+08:00

对 7816d72 已打包 x64 宿主复用既有 Aidoku 客体 PC 采样，使用与三轮复测相同的 IPA、24C69、UIKit 桥和隔离窗口。画面摘要一致。依据原版共享缓存的指令窗口，释放至合成的 6,364 个样本中有 1,416 个含至少一种指针认证相关指令，启动首帧前为 1,264/6,398。Swift 核心库在释放至合成中占 26.9%，263 个去除 PAC 样本中 162 个来自该库。结果用于缩小宿主归因范围，保留原有认证及错误语义。客体 PC 全部保存在本地 build/aidoku-packaged-guest-pc.log，统计见 docs/PERFORMANCE.md。

## 2026-12-19 01:50:01 UTC+08:00 · 保留真正的客体终止原因

BlindRSS 在打开文章时触发原版共享缓存中的 ARM64 BRK。原地址落在 ImagePlayground 的可执行段，距 Mach-O 头 0x4e960。用现有共享缓存索引和 Mach-O 命令解析在异常路径定位实际可执行段，并附上该映像名和相对偏移。无映像匹配或元数据出错时保留原始地址、指令及异常。Manager 继续排空输出，在应用运行出错时保留标准错误最后 2048 字符，使较长的启动日志之后仍能看到退出原因。

Windows x64 构建通过。现有缓存探针在已编译客体库中触发真实 BRK，核对退出码 125、库名及偏移。另通过原有初始化、无效 LINKEDIT 和执行权限撤销三项回归。中英文 Manager 启动测试验证 48 KiB 启动日志后的最终诊断仍完整，日志保留量不超过 2048 字符。

## 2026-12-19 01:48:00 UTC+08:00 · Calculator 的 Win32 鼠标输入与重启回归

在 Applications 增加可选的 calculator-window 用例。复用 parallel_apps 的发布摘要验证和安装流程、lifecycle 的隔离桌面、PrintWindow、鼠标消息与关闭等待。使用 Windows 10 x64、禁网、原版 iOS 27.3 24C69 和 390×844 窗口。以 WM_LBUTTONDOWN/UP 输入 2 + 3 =，客户区显示 5。WM_CLOSE 退出码为 0，核对容器中的原版 UserDefaults 只有一条记录，包含表达式、显示值和精确值。用同一容器打开新的宿主进程，点击 History 后显示 2 + 3 = 5，再由 WM_CLOSE 正常退出。

使用 `./test.ps1 -Suite Applications -Sysroot <系统目录> -CalculatorIpa <官方 IPA>` 单独运行新增用例，实测 46.776 秒通过，两个宿主 PID 分别为 34972、35504。缺 IPA 的独立运行在 JSON 中记为 unavailable。最初的诊断还尝试点击历史条目回填并逐像素对比，超时后未将这一额外行为纳入已验证范围。本次未运行全量套件，未验收 Windows ARM64。主工作区 .cache/roadmap-calculator 中的 calculator-window-result.png、calculator-window-history.png 和 calculator-window-suite.log 保留了证据。

## 2026-12-19 01:49:31 UTC+08:00 · ClassiPod 原版离线音乐播放器选型及首帧阻塞

选取维护者自发的 ClassiPod 2.1.0 (27)，BSD-4-Clause，标签提交 71f70fc6968111c5145b8da50f0616c985893b96。11,273,363 字节的原始 IPA 与 GitHub 资产元数据及独立发布的 SHA-256 文件一致，摘要为 cc5688ad22dfa6114dd158a355870973ee720a63baa4d4df7ceadff3d455f35f。iDroid 检查确认 com.adeeteya.classipod、ARM64、cryptid=0、iOS 15.0 起，无内嵌 provisioning profile。安装后的 Runner 和 Flutter 主映像与发布包内的原始字节一致。该应用可索引本地音乐目录并在无网络时播放。[官方发布及摘要文件](https://github.com/adeeteya/Classipod/releases/tag/2.1.0) · [许可证](https://github.com/adeeteya/Classipod/blob/2.1.0/LICENSE) · [原版 iOS 发行及本地文件验收](https://github.com/adeeteya/Classipod/blob/2.1.0/docs/apple-releases.md)

独立工作树 ff144b0 使用 Windows 10 x64、Unicorn、同一现有宿主快照和 24C69，禁网运行一次。原版 dyld 映射 Flutter 3.47.5，Metal 在两次 mach_host 205（host_get_io_main）请求之后报告 IOMainPort failed fffffed1，后续栈帧落在已映射的 Flutter 代码范围，最终于 0x18959fa54 触发 BRK。宿主退出码 125，未提交首帧，兼容级别为 D。选目录、索引、播放和重启持久化待验收。后续与现有 Metal 工作共用 IOKit 服务端口和真实图形设备验证。主工作区证据为 .cache/roadmap-classipod/classipod-first.log。[XNU 的 host_get_io_main 接口](https://github.com/apple-oss-distributions/xnu/blob/main/osfmk/mach/mach_host.defs#L135) · [Flutter iOS 渲染后端](https://docs.flutter.dev/perf/impeller#ios)

## 2026-12-19 01:50:29 +08:00 · 核对原版 System Mode 启动约束

对照完整用户态分支 87d310d。该分支跑到原版 fsck、mount 及 fork，spawn 路径只读取基础 flags、signal defaults 和 signal mask。主线复用现有 BootTrust、签名专用槽、已验证的 kernel-parent PID 1 及 Windows 子进程模型，在读取启动类型 1 时再核对固件策略和目标签名类别。现有非零退出处理、应用子进程政策和拒绝未知扩展的行为继续由同一实现负责。[XNU launch type](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb/osfmk/kern/cs_blobs.h) · [XNU spawn](https://github.com/apple-oss-distributions/xnu/blob/ac9718fb/bsd/sys/spawn.h)

策略来自官方 iPhone14,7 d27ap 24C69 Erase Install IPSW。KernelCache 原始 IM4P 及 StaticTrustCache 均通过 BuildManifest SHA-384 对照。沿用 iNT 提取器读取原版目标。AMFI 的类别分派中，类别 3 要求静态信任验证、允许 launch type 0/1，类别 12 允许 0/1/2，两者均要求系统卷或已授权验证卷。iNT 将受信任的只读虚拟固件根映射为系统卷，仅在匹配该固件的官方信任缓存摘要、真实 PID 1 的签名类别 2 和已验证 kernel-parent 时开放类型 1。目标须从同一虚拟根的固定只读句柄读取，通过代码签名校验及零 flags 的类别 3 或 12 静态信任校验。带额外嵌入约束的目标继续拒绝。代码中没有 fsck 或 mount 的路径特例。

Windows 10 x64 宿主编译及现有 14 项 SystemRoot 回归通过。在可丢弃的只读虚拟根禁网运行原版 launchd，未配置任何客体磁盘设备。首个 /sbin/fsck 请求通过 PID 1 身份、256 字节属性、三个合成描述符动作和目标类别 3，随后返回 ENOTSUP。单独用原版 mount 镜像检查同一目标认证入口，确认类别 12 同样通过。替换无可信签名的测试目标、改动静态缓存 UUID 各有一次拒绝对照，分别记录 system-service-image 和 launch-type-firmware。四次均未启动 Windows 子进程，本地日志为 build/launchd-system-policy-24C69.log、build/launchd-system-policy-category12.log、build/launchd-system-policy-untrusted.log 及 build/launchd-system-policy-different-policy-cache.log。

原版 fsck 请求的 0x3 崩溃策略和 DAEMON_INTERACTIVE 进程类型 0x400 尚未实现，拒绝发生在崩溃策略检查。待落实真实客体崩溃状态和 Mach importance 后，才能验证实际执行 fsck、mount、后续 fork 及服务通信。该固件验证限定于系统模式 x64。

## 2026-12-19 01:59:20 UTC+08:00 · 核对真实应用及完整用户态的最新验收

将 Calculator 原版 1.1.1 的 Win32 鼠标运算和重启历史记为 B，ClassiPod 2.1.0 的 Flutter Metal 启动故障记为 D。官方 BlindRSS 0.1.36 以 24C69、独立 Win32 窗口和临时应用库验证。用户操作的回环订阅收到 HTTP 200，原版 SwiftData 保存订阅和文章。默认点击文章触发原版 ImagePlayground BRK，禁网重启后仍显示文章清单。应用关闭前的正文读取无验收，兼容表记 C。另核验了官方 0.1.16 的发布摘要，该版本保存了同一受控 RSS 内容，随后达到 16,384 页的共享缓存上限。仅记录本地样本、日志和摘要。

fetch 复核完整用户态远端 9062f8b。该分支复用主线共享任务、WSM 和独立可写客体 /var，证据显示原版 fsck 和首个 mount 完成，第二个 mount 调用 execve apfs_boot_util 后退出 69。主线 2f731bb 的固定信任缓存和 PID 1 校验已通过原版 fsck 启动类型，当前拒绝未完成的崩溃策略。两条分支的实际进度分别记录。iUWP 研究分支仍为 e6216e7。

## 2026-12-19 01:58:38 UTC+08:00

复用既有 Windows 宿主线程上下文采样与匹配 PDB，按 UIKit 标记分段。Aidoku 抬手至合成在 3,454 个宿主 PC 样本中有 604 个 PAC 辅助、151 个虚拟地址参数及 49 个 QARMA 样本。沿用 Unicorn 2.1.4 的地址范围、TSZ 与 TBI/TBID 计算，将其共享给页表遍历和 PAC 指令。PAC 路径省去页粒度、EPD 与 HPD 处理。保留原版密钥、缓存、认证和故障语义。

3,145,728 种原版与候选地址参数组合一致。Windows x64 五项既有缓存回归与 ARM64e 三种 ABI、认证返回、AUTDA/AUTDB 标签和坏签名探针通过。同一宿主前端的四次 Aidoku 设置页 RGB 摘要一致。两种顺序中抬手至提交分别观察到 14.691→12.650 和 14.047→13.163 秒，首帧差值方向相反。同期长测 PID 35232 在 4 秒内消耗 1.11 CPU 秒，稳定端到端收益与 ARM64 真机仍待验收。本地原始记录为 build/aidoku-native-pc.json、build/aidoku-pac-va-ab.log 和 build/aidoku-pac-va-ba.log。

## 2026-12-19 01:58:52 UTC+08:00 · 定位系统剪贴板隔离测试的跳过原因

在私有窗口站测试中，失败时立即记录对应的 Win32 API 和错误号，身份或可见性校验失败时单独报告原因。具名和系统分配名称的创建仍使用 CWF_CREATE_ONLY。只有进程窗口站和线程桌面均确认属于本次创建的非交互对象后，测试才执行真实剪贴板往返。

Windows 10 x64 上独立构建并运行 tests/clipboard.cpp。文本转换和内存适配器通过。真实往返在创建阶段跳过，准确原因为 `CreateWindowStationW(system-assigned name) failed (183)`。具名创建先返回访问拒绝，随后 Windows 用登录会话派生的名称发现窗口站已经存在。测试在打开任何剪贴板前即退出，真实 Win32 往返仍待验收。[Microsoft CreateWindowStationW](https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-createwindowstationw) · [Win32 错误码](https://learn.microsoft.com/windows/win32/debug/system-error-codes--0-499-)

## 2026-12-19 02:05:56 UTC+08:00 · 为原版 dyld 保留独立的常驻缓存额度

BlindRSS 启动后的订阅、SwiftUI 列表和阅读器逐步加载原版固件。0.1.16 同一进程在 16,384 个 16 KiB 缓存页处退出。系统 dyld 启用共享缓存时，按进程将这部分独立上限设为 512 MiB，并沿用现有页保护、冷页计数、永久替换与进程退出回收。客体私有预算、单次映射和直接执行的范围使用原有限制。此改动增加最坏情况下的缓存预留额度，缓存仍按页实际装入。

Windows 10 x64、原版 24C69、官方原版 BlindRSS 0.1.16，在全新容器用 Win32 输入订阅回环源，监听器返回 HTTP 200，客体显示文章正文，达到 16,567 缓存页仍正常关闭。SwiftData 保留已读和打开时间。首次自动回放的 SQLite 诊断连接在重启前未关闭，干扰了 WAL 打开；退出诊断后从同一目录独立禁网重启，原版界面恢复已读状态、显示相同正文并正常关闭。0.1.36 的默认 ImagePlayground 阅读故障另列。通过 7 项定向缓存、映射权限、固件检测和客体故障回归。Windows ARM64 实际运行待验证。证据见 build/blindrss-actions/full-budget-16 与 restore-clean-16。

## 2026-12-19 02:09:26 UTC+08:00 · OpenNotes 原版窗口创建、编辑和重启笔记本

选取 edouaz 自发的 MIT 原生 SwiftUI/UIKit 工具 OpenNotes 0.1.0 build 36，标签提交 5ffc108e2643b6aa3a9f8940299369f45a21e273。官方发布资产 752685430 共 5,067,313 字节，下载 SHA-256 与 GitHub 的 e56b2c8e55f5ccf1a226340a45414e444536e4a79a40ff9bc9fc84c82d1b8bc1 一致。原包 fr.catnotes.app、ARM64、最低 iOS 16.0、cryptid=0，带分享扩展，无内嵌 provisioning profile。已核对安装后 OpenNotes 主程序与资产内文件逐字节相同。[官方预览发布](https://github.com/edouaz/OpenNotes/releases/tag/v0.1.0-prototype.36) · [MIT 许可证](https://github.com/edouaz/OpenNotes/blob/v0.1.0-prototype.36/LICENSE)

测试脚本基线 2f731bb，Windows 10 x64、Unicorn、原版 iOS 27.3 24C69，宿主 SHA-256 e971556f1fa73e39e4fbea17e96f4371065303be654219391eb614a5de68cdb0。在禁网、临时应用容器和 390×844 独立窗口中，通过现有 lifecycle 的 WM_LBUTTONDOWN/UP 点击 New notebook 和 Title，使用 WM_CHAR 输入 iNT Offline Notebook 36，再点击 Create。原版应用写入 CatNotes/library.json，记录该标题和一页 A4 网格纸，另观察到原版磁盘保存的 renameat 成功。

首次进程 PID 13072 保存后进入编辑器，从原版日志确认一页已打开。尝试鼠标拖动时，原版默认关闭手指书写，操作只触发并取消了翻页。之后关窗达到执行预算，退出码 125。第二进程 PID 28372 从同一应用容器读回一册一页，自动打开网格纸，点击左上角库按钮后显示完整笔记本标题与 `1 page`，WM_CLOSE 后退出码 0。兼容级别评为 B，分享扩展、云同步和 Windows ARM64 尚待验收。[原版应用本地存储](https://github.com/edouaz/OpenNotes/blob/v0.1.0-prototype.36/OpenNotes/App/LibraryStore.swift)

后续在 PID 25576 打开同一笔记本，原版工具栏 Add page 创建第二页并显示 `2/2`。原版库 JSON 含两个不同的网格页 ID。通过真实鼠标两次点击原版菜单 `Write with your finger`，偏好数据中仍没有 fingerDrawing，拖动仍表现为翻页。未直接编辑偏好文件。WM_CLOSE 正常退出后，从同一容器启动第四个进程 PID 30812，原版库加载诊断记录一册两页，库列表显示原标题和 `2 pages`，退出码 0。书写仍待验收。[原版编辑器的 Add page 和书写开关](https://github.com/edouaz/OpenNotes/blob/v0.1.0-prototype.36/OpenNotes/Editor/EditorScreen.swift)

主工作区证据为 .cache/roadmap-opennotes/create-notebook/paper.png、reopen-notebook/notebook.png、finger-draw/menuagain.png、reopen-edited-notebook/library.png 及相应日志。运行只使用测试标题和测试容器。

## 2026-12-19 02:09:35 UTC+08:00 · 分解 Aidoku 无输入时的执行与合成开销

复用现有 Aidoku 隔离窗口基准与 Windows 原生线程采样，使用同一打包的 Windows x64 宿主和 UIKit 桥，只观测本轮独立启动的应用进程 PID 33688。设置页完成交互补帧后，三个约 4 秒的无输入区间进程 CPU 分别为 1.344、1.469、1.234 秒，Win32 窗口线程合计 0.031 秒，几乎所有时间由 Unicorn 执行线程消耗。六次真实客体提交的合成合计 1.618 秒，另外至少约 2.4 CPU 秒发生在合成区间外。结合 `NtDelayExecution` 位点、客体阶段标记和线程计数，将客体工作与 Windows 窗口绘制、事件等待分别记录。两端设置页 RGB 摘要一致，应用正常退出。本地证据为独立工作树 build/aidoku-idle-native-run.log、build/aidoku-idle-native-pc.json 和 build/aidoku-idle-native-symbols.txt。

原版应用的定时更新、系统框架和桥接轮询在合成区间外的占比待进一步拆分。保留自主更新检测、输入和现有调度语义。正式长测仅查阅已有日志，PID 35232 未被采样。没有执行全量测试。

## 2026-12-19 06:41:10 UTC+08:00 · 落实 iNT 0.5 的两小时验证证据

复核 Windows 10 x64 Aidoku 的原版宿主日志。PID 35232 保持不变，13 个样本中完成 12 次标签切换，最后样本为 7,203.075 秒，正常关闭退出 0。两种页面的各自 RGB 摘要一致。最后 11 个样本之间的提交量跨度 69,632 字节，句柄数 513–515。验收只覆盖此版本和场景，性能门槛和 ARM64 真机仍待验证。

合并已推送的 OpenNotes 证据。原版 0.1.0 (36) 在 Win32 窗口禁网创建笔记、追加第二页，独立宿主重启后显示同一笔记标题和两页，正常退出。0.5 当前已有四款真实应用的主要操作证据。重新核对完整用户态远端 41c0775，原版启动已创建 user/501，随后在 xpcproxy 的 Jetsam/coalition 属性处停止。主线合入前正在复核该分支的签名与资源权限。

## 2026-12-19 06:44:05 UTC+08:00 · 验证便携 Manager 的真实导入入口

便携包的运行验证将原版样例 IPA 的路径直接交给解包版 Manager 的打开入口。测试等待该进程在独立 Win32 桌面显示并发布临时库中的安装记录，正常关闭 Manager，再由包内 Python 和宿主运行同一安装。继续检查首帧像素、包内 SHA-256、原生 PE 架构和 System32-only PATH。

Windows 10 x64 上，本地 7816d72 固件便携包通过新流程，实际创建安装记录并正确绘制 TapLamp 首帧。这项检查覆盖 Manager 打开 IPA 的导入路径，系统文件关联、手动对话框和 Windows ARM64 真机待单独验证。

## 2026-12-19 06:46:56 UTC+08:00 · 重建并验证双架构固件便携包

用含 PAC 布局改进、独立常驻缓存额度及诊断的 0d198d8 源码重建 x64/ARM64 原生宿主，使用干净源码 ddfd1dc 打包。运行时源码与打包源码之间仅有测试和文档变化。保留先前包，新增 build/iNT-portable-win-x64-firmware-ddfd1dc.zip 和对应 ARM64 ZIP。沿用已核对源码与二进制绑定的跨架构固件提取器。

两个包通过全内容摘要、原生 PE 和固件源码配对核对。Windows 10 x64 上在带空格和 Unicode 的解包路径使用 System32-only PATH，Manager 实际导入 TapLamp、正常关闭，包内运行时启动同一安装并读回正确蓝色首帧。ARM64 执行及 Windows 11 待真机验证。ZIP 摘要见 docs/PORTABLE.md，本地 QA 与包同名并以 .qa.json 结尾。

## 2026-12-19 01:56:29 UTC+08:00

Merged master fffe029 and replaced the branch-local child runner and signature reader with the shared Windows Job, WSM and verified code paths. Added a restricted launch profile for entitled platform init and the observed interactive boot task categories. Critical child failures stop the guest. Other launch policies remain unsupported. The directory-backed APFS root keeps its read-only flags. Optional --system-data maps an isolated writable directory to /private/var and /var across system processes. This models guest mount semantics without a block device.

Windows x64 passed 38 runtime, 41 IPA and 39 cache tests including WSM bootstrap transfer and data volume isolation. Six WSM runtime tests passed. On 24C69 fsck skipped the OS container check. The first mount completed with exit zero. The second mount called execve for apfs_boot_util and exited 69. The host stopped at 125. Three intermediate programs were absent from this partial sysroot. No SpringBoard or graphical session was reached.

## 2026-12-19 03:13:18 UTC+08:00

Added child execve under the shared Windows worker. The replacement is validated before retiring the current engine. PID, session, signal mask, synthetic descriptors and execution budgets survive replacement. CLOEXEC closes only on success. Bootstrap-bearing tasks and unsupported descriptor types still reject replacement. Reported EXCLAVES_STATUS_NOT_SUPPORTED and the default OS environment following iDroid.

Windows x64 passed 40 cache, 38 runtime and 41 IPA tests. The new ARM64 probe covers failed and successful execve, PID preservation, argv, environment and descriptor behavior. With iOS 27.3 24C69 and a separate writable guest data directory, the original mount executed apfs_boot_util, which opened /private/var and exited zero. Launchd reached init-with-data-volume and then aborted on missing hw.jetsam_properties_product_type. Host exit 125. No complete service tree or graphical session yet.

## 2026-12-19 03:27:09 UTC+08:00

Resolve the unique target profile through guest directory enumeration. Missing and ambiguous profiles leave the product type unset. Guest root can store and query hw.mempath locally. Exec preserves CLOFORK, append mode, group, session, login and signal mask. The firmware test uses an explicit instruction budget because cc_fips_test exceeds the normal application limit.

Windows x64 passed 38 runtime, 41 IPA and 41 cache tests. On iOS 27.3 24C69 launchd opened the D27 profile and started the original cc_fips_test. Corecrypto reported all tests passed and the guest exited zero. The next required program dirs_cleaner failed launch policy validation with ENOTSUP. Host exit 125. The partial sysroot omits optional services. No user session or SpringBoard yet.

## 2026-12-19 03:37:38 UTC+08:00

Integrated master 88d62b6 with the guest exit and crash handling from 75f4e58. Kept system data and child exec separate from application helper privileges. System service launch now uses the shared verified init, firmware profile and target category checks. Interactive early helpers without a bootstrap channel remain supported. Mach importance donation across workers remains unimplemented.

Rebuilt Unicorn and ARM64 probes. Windows x64 passed 39 runtime, 42 IPA and 43 cache tests including entitled crash behavior, app helpers, bootstrap, exec and writable system data. Verified the real 24C69 init, fsck category 3, mount category 12, the APFS helper, Jetsam profile and complete corecrypto self-test. Launchd stops at the unsupported category 1 image for dirs_cleaner. Host exit 125.

## 2026-12-19 03:46:06 UTC+08:00

Give system workers their own child tables and keep them alive across exec. A session-local Interlocked counter assigns guest PIDs across generations. Only the root owns the Windows Job handle. Descendants inherit Job membership and the aggregate active worker limit. Installed app helpers do not receive the PID mapping. Orphan adoption and full bootstrap forwarding remain open.

Windows x64 passed 39 runtime, 42 IPA and 44 cache tests. The new ARM64 test spawns PID 2 then 3, checks parent identity and reaping, writes through the shared guest data mount and then gets PID 4 for a new direct child of init. Real 24C69 verified through the corecrypto self-test. The host still stopped at 125 following the dirs_cleaner policy rejection.

## 2026-12-19 04:06:21 UTC+08:00

The manifest-matched 24C69 kernel policy requires category 1 targets to have a platform validation, authorized system volume, launch type 1 and init parent. Enforce those predicates in the verified firmware service path. Reuse the remap implementation for page-aligned MAP_MEM_VM_SHARE. Local aliases keep their backing after source unmap and port release. Copy mappings get independent snapshots. Live aliases cannot travel through the snapshot-only session channel yet.

Windows x64 passed 39 runtime, 42 IPA and 44 cache tests including alias lifetime and independent writes. On 24C69 the original dirs_cleaner exited zero. Launchd opened its service configuration and received a shared memory entry via MIG 4817. The next required helper launchd_cache_loader requests additional spawn attributes at offset 0xc8. Host exited 125 after launchd reported ENOTSUP. Full boot remains unverified.

## 2026-12-19 04:29:58 UTC+08:00

Added a validated single registered port action for system workers. The Windows handle list carries a section with restricted mapping rights. Child lookup returns a local send right and the registered slot retains its own reference. Nonmatching action pointers and unsupported ports fail before launch. Already aliased source pages and additional port actions cannot be exported yet.

Windows x64 passed 39 runtime, 42 IPA and 45 cache tests. The ARM64 probe verifies a child write is visible in the parent and checks rejected actions. On iOS 27.3 24C69 launchd started the original launchd_cache_loader with a 0x2a8000 shared entry. It read the matching detached configuration signature, then reported Unable to find AMFI and raised SIGABRT. The host correctly stopped with 125. Service startup and SpringBoard remain pending.

## 2026-12-19 05:31:37 UTC+08:00

Implemented the observed IOKit AMFI static trust query for platform workers. F_ADDSIGS checks a detached raw CodeDirectory or supported ad hoc SuperBlob against the mounted cache and all file pages. System aliases resolve to the firmware account database. This does not provide general CMS validation. Added milestones for the loader, early boot completion, user domain and SpringBoard scheduling.

Windows x64 passed 39 runtime, 42 IPA and 45 cache tests. Detached validation accepted the original data and rejected damaged pages, truncated signatures and missing trust. On the partial iOS 27.3 24C69 sysroot, launchd_cache_loader verified 2775895 bytes and exited zero. PID 1 reported Early boot complete, created user/501 and reported SpringBoard spawning. Executable access still returns EACCES for the extracted binary. PID 1 aborts before the SpringBoard spawn syscall. Host exit 125, no graphical session.

## 2026-12-19 06:18:54 UTC+08:00

Recover execute bits on thin ARM64 executables in the extracted read-only system tree. Full signature and policy checks still run at spawn. Expose the unconfigured virtual lockdown state following iDroid. Track resource and jetsam coalition creation, logical write limit settings, thread group names, termination and reaping for PID 1. The ledger stores configuration. Charging and active membership require worker attachment.

Windows x64 passed 39 runtime, 42 IPA and 45 cache tests. The ARM64 boot fixture covers executable access and coalition lifecycle errors. On 24C69 launchd reads the mobile account and imports SpringBoard with a successful X_OK check and direct launch policy. UserEventAgent-System then requests xpcproxy with jetsam priority and coalition attributes. These are still unsupported. PID 1 aborts and the host exits 125. The firmware test now checks the executable and service policy rather than the prior missing-binary fallback.

## 2026-12-19 06:45:55 UTC+08:00 · 约束原版系统工作进程的 exec 策略

系统工作进程的 exec 替换已检查选定映像、签名和隐式约束。将类别 2 的解释与现有 launch type 1 检查统一绑定到 24C69 固定固件配置。用其他静态信任缓存确认的映像身份不足以解释该缓存的启动约束编号。未声明隐式约束的普通替换继续沿用现有路径。

Windows x64 通过普通 exec 和使用非匹配缓存的类别 2 拒绝回归。同源构建的旧版 41c0775 接受同一测试替换，候选返回 ENOTSUP。另通过原有隔离数据卷、嵌套 PID、注册共享段、WSM bootstrap 和关键进程退出回归。审阅时确认 detached 签名路径继续要求只读文件描述符，跨任务内存只继承显式句柄和受限映射权。原版 24C69 长启动链仍使用完整用户态分支实测证据，父进程查询 exec 后客体的签名身份仍需同步。

## 2026-12-19 06:52:15 UTC+08:00 · 合入原版系统用户态启动主链

合入完整用户态 41c0775 和安全复核 16e1610。保留两条分支的开发记录。主线现包含独立客体数据卷、可跨 exec 保留的进程与限额、嵌套子进程、启动配置的实时 Mach 内存项、原版配置的只读签名检查及用户域所需的启动 ABI。固定固件配置的类别 2 资格继续核对实际映像、静态信任缓存和启动约束。既有应用模式及便携包代码保留。

整合后的 Windows 10 x64 宿主和三个改动的 ARM64 客体探针构建通过。20 项 SystemRoot、2 项 Mach/内存项回归，以及另行指定合并宿主的实际应用安装启动通过。WSM bootstrap 继承、受限共享段、嵌套 PID、独立数据卷和有权限的关键退出均参与本次测试。日志位于 build/merged-system-16e1610/combined-regression.log。user/501 和原版启动配置载入使用完整用户态远端的原版日志证据，本机可用的精简固件根不足以复跑该完整序列。当前下一处原版启动阻塞为 xpcproxy 的 Jetsam/coalition。

## 2026-12-19 06:51:06 UTC+08:00 · 区分系统工作进程与安装应用助手的卷身份

应用助手有独立客体 PID，但仍属于应用模式。按明确的运行模式和挂载点决定卷类型，statfs64 和 getattrlist 共用同一判断。System Mode 的固件根和虚拟数据卷使用 APFS 类型，应用助手看到原有的 Windows 支持卷类型。文件句柄、权限和读写语义继续沿用现有挂载。

Windows x64 重建通过。旧宿主在带固件目录的安装助手中错误报告 APFS，并使新回归失败。候选通过该场景及原有无固件目录的应用助手测试，两种属性接口得到一致的卷标识。系统启动身份、虚拟数据卷及嵌套工作进程也通过，含 /var 短路径与只读固件根的 APFS 属性。

## 2026-12-19 06:47:06 UTC+08:00 · FileManager 原版离线文件编辑和重启

选择 MIT 原生 SwiftUI 工具 FileManager 1.3.3 (27)。正式 build-27 标签指向 3c0a55f134ee16ed3d4e95fed31600f65cb79fac。官方资产 684484055 为 2,879,453 字节，与发布记录 SHA-256 f2a87e96163ea0b581b15efe54d143d83547c18332cba24a5f8cec81274760d1 一致。主程序为 ARM64、最低 iOS 18、cryptid=0，未嵌入 provisioning，核对已安装主程序和 IPA 原文件逐字节一致。[官方发布](https://github.com/xsxs18-dev/FileManager/releases/tag/build-27)

Windows 10 x64 上，以 88d62b6 对应的缓存预算宿主（SHA-256 fe5329601fd6c93eacd512e1091d652344ad148ad9f5cef9211857e1efe82c46）、Unicorn、原版 iOS 27.3 24C69 和 390×844 隔离窗口运行，禁用网络，使用临时应用容器。PID 20660 通过 Win32 鼠标和 WM_CHAR 创建 iNT Workroom 27/New File.txt，文件内容精确等于 iNT offline file 27，正常关闭。新 PID 17480 在同一应用目录中显示原文件夹、文件列表和编辑器原文，通过真实窗口将文本改为 iNT offline file 27 reopened 并保存，核对关窗后的 28 字节 UTF-8 文件和 SHA-256 97f458502fcce00410a11d0518bc323c6afcb5986b0d818a8d3ff6e48e6639fa，第二进程同样退出 0。截图及原版文件操作轨迹见 .cache/roadmap-filemanager/create 和 reopen。B 级覆盖常用本地文件管理和编辑流程。文件导入、PDF、文件保护、分享和 ARM64 真机仍待验收。[原版文件浏览器](https://github.com/xsxs18-dev/FileManager/blob/build-27/FileManager/Views/FileBrowserView.swift)

## 2026-12-19 06:50:32 UTC+08:00 · 对照普通等待与高精度 Windows 定时器

根据已有 Aidoku 空闲采样，制作两份同源 x64 宿主。候选只改变无就绪线程的普通定时等待。六项现有 Mach、线程、执行预算和时钟回归通过，四轮真实窗口按 A B B A 次序运行并核对了完整设置页 RGB。

设置页抬手至提交在两种顺序下都变慢，首帧变化方向不一致。约 12 秒无输入的进程 CPU 中位数减少 0.29 秒，同时一次采样少一个客体提交。候选未保留。记录逐轮时间、帧数及原始日志摘要供后续避免重复实验。

## 2026-12-19 06:58:47 UTC+08:00 · 用主线宿主运行原版 launchd 子进程

将合入的真实系统启动 ABI 纳入 test.ps1 的 SystemBoot 入口，沿用已有测试，显式列出签名客体、原子替换、独立数据卷、注册段、嵌套 PID 与 Jetsam 所需的夹具。标准入口实跑 13 项 boot-abi 和 1 项 WSM bootstrap 均通过，报告为 build/test-results/ebfdc13a-ea4d-42ce-93c6-dd52dddd6d09/results.json。

重建含应用助手卷身份修复的 Windows x64 和 Windows ARM64 宿主。ARM64 翻译版与实验原生版 PE 头均为 0xaa64，实际执行待真机。用项目现有 24C69 固件的独立副本加同版原版 fsck/mount，创建新的隔离系统数据卷并禁网。主线原版 launchd 创建系统域，实际启动 fsck 客体 PID 2（Windows 29888）和首个 mount 客体 PID 3（Windows 23600），均退出 0。第二个 mount 客体 PID 4（Windows 22568）尝试替换为本地精简系统缺少的 apfs_boot_util，收到 ENOENT 后退出 66。宿主按已验证的关键进程策略回收并返回 125。日志为 build/merged-launchd-tasks-1916850/stderr.log。user/501 的后续原版证据仍来自完整用户态分支。

## 2026-12-19 06:55:00 UTC+08:00 · OpenNotes 页面正文的保存与恢复

在已核对的原版 OpenNotes 0.1.0 (36) 和相同测试容器上继续。Windows 10 x64、原版 iOS 27.3 24C69、Unicorn 缓存预算宿主（88d62b6 对应的构建），390×844 隔离窗口且禁网。PID 29172 用鼠标打开原版 Notebook actions 的 Text box，WM_CHAR 输入 iNT note body 36，然后用原版 Save。来宾纸面显示正文，原版库 JSON 在原页的 text 元素中写出同样的字符串。正常关闭后，从同一容器启动新 PID 14848。在 80×19 正文区域核对 RGB SHA-256 a55839872467289d82c2795a692b64d87b7f7ecf1dce3ee8e2b12d961fc6d884 与保存前一致，第二个窗口同样退出 0。截图见 .cache/roadmap-opennotes/add-content/textdrawn.png 和 verify-content/restored-content.png。[原版文本编辑器](https://github.com/edouaz/OpenNotes/blob/v0.1.0-prototype.36/OpenNotes/Editor/TextElementSheet.swift)

另一次界面操作实测 Write with your finger 点击后菜单收起，原版 fingerDrawing 偏好仍未写入，随后的鼠标拖动未产生任何记录于原版 .drawing 文件的笔迹。因此页面正文写入、渲染及重启已具备直接证据，手写、分享扩展和 Windows ARM64 继续分别验收。

## 2026-12-19 07:01:33 UTC+08:00 · 核对五款真实应用流程及合入后的多进程

五款第三方原版 IPA 的主要流程现有 Windows 10 x64 实测证据。新增 FileManager 1.3.3 目录与文本内容编辑，在第二个 Win32 进程读回并继续修改。OpenNotes 0.1.0 补上原版文本框正文，应用正常退出后再次显示相同正文，正文区域 RGB 摘要一致。保留手写、附件和各应用扩展的独立验证范围。版本、摘要和证据见机器可读兼容性表。

在整合系统启动后的主线宿主重跑两项定向验证。Aidoku PID 19252 与 UTM Remote PID 22320 在同一隔离桌面显示，强退 UTM 后 Aidoku 原窗口完成设置操作并正常关闭。WSM 目录使用独立的两个 Foundation 服务进程，两个客户端访问同一个已授权服务，第二个服务的受限查找返回 113。受控 Foundation 服务的验证与真实 IPA 并行窗口的验证分别记录。原始日志为 build/merged-real-apps-1916850.log 和 build/merged-wsm-catalog-1916850.log。

## 2026-12-19 07:03:38 UTC+08:00 · 在 DirectComposition 内移动列表预览

原来任何预览位移都让 Windows 隐藏 DirectComposition 视觉树。现在复用已上传的第一层窗口纹理，分别裁剪固定上下区域和可移动列表。边缘表面沿用 UIKit 已提交且经宿主处理的像素，完整时可只更新裁剪和平移。部分恢复行、未提供边缘以及设备故障沿用现有位图路径。窗口缩放取消当前预览，使用新视口继续后续手势。合成设备重建时由原有重试路径重建视觉和边缘表面。

Windows x64 构建、四个现有及扩展的定向合成验证通过。320×480 合成图案向下使用 53,760 B 的真实边缘数据，反向与缩放后重新拖动均复用纹理，读取的固定栏、阴影混合与边缘颜色符合原参考。ARM64 桌面翻译单元交叉编译通过。没有物理 ARM64 运行或设备故障注入证据。

Windows 10 x64 Intel HD Graphics P530、原版 Aidoku 0.9-4 与 24C69 的双向滚轮分别提交 8、9 次 DirectComposition 预览事务，首末跨度分别为 116.623、133.183 毫秒，后续 15 次平移的上载量均为 0 B。客体各方向分别只提交 2 帧，到稳定为 0.900、0.936 秒。直接执行更新后的正式基准，1.607 秒拖动期间读取到 3 次客体提交，以及 1 次 DirectComposition 预览事务和 51,480 B 边缘上载。设置页 RGB 保持已知摘要，滚动位移及反向回到原位置通过。事务速率不等同于客体或物理显示刷新。完整数据及日志摘要见 docs/PERFORMANCE.md。

## 2026-12-19 07:04:50 UTC+08:00 · 核对主线 DirectComposition 滚动预览验收

合入 df573ae 后核对 src、tests、tools 与确实构建和运行的分支内容一致。原版 Aidoku 在 Windows 10 x64 的双向滚轮预览使用 8 次和 9 次成功的 DirectComposition 事务，首末事务间分别为 116.623 和 133.183 毫秒。边缘纹理首次上传后，另外 15 次事务只改变裁剪和位移。相同场景的原版 UIKit 每个方向各提交两次，1.606 秒直线拖动开始后、投递抬手前观察到三次客体提交。记录宿主和客体两种口径，客体帧率目标与物理上屏待继续验证。

## 2026-12-19 07:08:45 UTC+08:00 · 发布本地合并检查点的便携预览

从同一干净的 10bf655 源码重建并打包 x64、ARM64，含合入的原版系统启动和 DirectComposition 滚动预览。固件提取器及其绑定源码继续采用已核验的分发输入。两个 ZIP 均通过全文件摘要与原生 PE 头核对。Windows 10 x64 包从 Unicode 路径运行，由 Manager 真正导入 TapLamp 并由同一包启动已安装应用，首帧核对通过。ARM64 真机待验收。文件摘要和版本见 docs/PORTABLE.md，保留较早的 ddfd1dc 快照。

## 2026-12-19 07:09:49 UTC+08:00 · 补齐原版 Foundation 资源并验收 Downloader

原版 Downloader 1.1.0 (2) 来自维护者公开发布资产 719481443。IPA SHA-256 为 98f1adb3527f07152ab504ddf6ba5fd3218f6a88718365bca4d93b1e39867e17，检查 ARM64、最低 iOS 17、cryptid=0，以及安装后主可执行文件与发布包逐字节一致。[Downloader 1.1.0](https://github.com/c12n/downloader/releases/tag/v1.1.0)

精简系统目录收到回环 HTTP HEAD 200 后，还未发出四段 GET 就在原版 Downloader.formatBytes → Foundation ByteCountFormatter 路径间触发 libunwind 的 ARM64 BRK 0xc471。把 iPhone14,7 iOS 27.3 (24C69) 同版原版 Foundation.framework 顶层 14 个文件提取到独立系统目录，合计 2,277,210 字节，并加入 GUI 和命令行共用资源清单。来宾追踪确认打开 FileSizeFormatting.loctable。已有本地环境可按 README 的固件提取命令，用 -paths 向原目录补提取同版 System/Library/Frameworks/Foundation.framework。运行时和应用二进制未改。固件、IPA 和试验数据均留在忽略目录。

Windows 10 x64、Unicorn（88d62b6 对应宿主）、390×844 独立 Win32 窗口，本机回环服务提供合成 1,310,720 字节。PID 14896 从原版对话框添加合法 URL，收到 HEAD 200 和覆盖完整区间的四个 HTTP 206 响应，应用合并文件、显示 Done 和 100% 并退出 0。这次交互还曾提交重复拼接的 URL 取得 404，因此有效下载由原版应用重命名为 iNT-loopback-asset (2).bin。实存文件与端点的 SHA-256 同为 5736594e851ab29545164c10b99a763bc0ff6ac0c718854195da0c3ee6485504。禁网的新 PID 29556 从同一容器显示完成项，359×101 完成项 RGB 摘要与下载后一致（55d5c8010d891685a9fe27957184e92637b522a511d7c654e3488dba407e5376），文件摘要不变且退出 0。日志和截图见 .cache/roadmap-downloader。应用浏览器的 WebKit、公开 HTTPS、后续版本的后台下载与 Windows ARM64 尚未验证。

## 2026-12-19 07:12:46 UTC+08:00 · 汇总第六款真实应用及服务代理检查点

核对原版 Downloader 的回环范围请求、输出文件摘要及禁网重启记录，纳入主线兼容状态。补齐的 Foundation 同版资源由运行环境准备流程提取。本地 10bf655 便携包对应此前的运行环境清单，当前源码中已包含新的 Foundation 路径。

检查远端完整用户态 1d05297。原版 launchd 已实际创建有独立宿主工作进程的 xpcproxy，并发起直接启动 SpringBoard 的请求。xpcproxy 仍缺 bootstrap port，SpringBoard 的附加启动标志仍未支持。保留主线已复测和远端原版检查点的验证边界。

## 2026-12-19 07:11:30 UTC+08:00 · 让父客体读到子进程成功 exec 后的签名身份

系统子进程沿用 Startup 句柄清单和 Windows Job。父宿主持有匿名 section 的只读视图，子宿主只继承自身的写视图权限。原客体引擎结束并提交已验证替换后，新身份发布到另一份缓冲，再原子切换代次。读取时复核代次，子进程在发布前终止时仍有上一次已提交内容。查询页用于 CS_OPS_STATUS 和 CS_OPS_IDENTITY。启动授权继续由实际映像验证，应用助手沿用原入口。超出 32 KiB 的已替换远程标识报告实际长度并返回 ERANGE。进程被回收时，查询视图与子进程记录一并释放。

Windows x64 通过 8 项定向回归。现有 spawn 探针中的三次独立子运行检查失败替换后原身份、签名替换后的新身份、无签名替换后的零状态和无标识，并与客体自身读取交叉核对，释放进程后同一 PID 返回 ESRCH。旧宿主到达已替换映像的就绪标记后，父端保留旧标识并触发对照探针失败 92。普通 exec、未识别固件的类别 2 拒绝、嵌套 PID、共享段、WSM bootstrap、关键退出及应用助手回归通过。ARM64 交叉编译和 0xAA64 PE 核验通过，真机运行仍待验收。

## 2026-12-19 07:09:15 UTC+08:00

Fast-forwarded through master 1916850. Validate the signed LWCR self category in addition to the firmware trust category, keeping init constraints separate. Pass resource and Jetsam coalition IDs, roles and effective priority metadata through worker startup and exec. Implement PID coalition lookup, current-thread naming, temporary ownership and send reference tracking for service watchports. Scheduling donation and memory pressure accounting remain incomplete.

Windows x64 passed 39 runtime, 42 IPA and 48 cache tests plus the expanded port attribute probe. Real iPhone14,7 24C69 now launches signed xpcproxy processes in independent workers and requests a direct SpringBoard spawn. The startup checker observed both. The proxies trap in libxpc with a missing bootstrap port, the direct launch still rejects spawn flags, and the runtime ends with 125. No Home frame yet.

## 2026-12-19 07:16:52 UTC+08:00 · 合入原版服务代理和客体进程身份同步

合入 1d05297 时保留该分支的 system service 自身签名约束、coalition 成员关系、优先级元数据和 Mach 监视端口，也保留 b269546 的每子进程只读身份视图。父进程的 Darwin csops 在成功 exec 时切换到新映像的真实身份，失败时保留原身份。此视图提供查询，宿主启动授权继续核验实际映像。

Windows 10 x64 的 15 项 boot-abi、1 项 WSM bootstrap、Mach 端口、应用助手卷身份与签名拒绝回归通过。Windows ARM64 翻译宿主交叉构建通过并核对 0xaa64 PE。报告位于 build/test-results/c1124244-f984-48e3-bcea-6ad5268d3712。用已有原版 24C69 基础固件根和新数据目录再跑启动。原版 fsck 对应 Windows PID 8824，首个 mount 对应 PID 33968，二者都退出 0。精简根仍缺 apfs_boot_util，第二个 mount 在 ENOENT 后以 66 退出，宿主按关键任务策略返回 125。日志位于 build/merged-proxies-1d05297/startup.stderr.log。原版 xpcproxy 和 SpringBoard 请求继续由完整用户态分支的实际记录给出，尚未形成图形会话。

同版本 10bf655 的 x64 便携宿主也复跑了 Downloader 的禁网重启。与先前相同的完成项 RGB 和文件摘要均一致，窗口正常退出 0。其运行环境使用补齐原版 Foundation 资源的独立系统目录。

## 2026-12-19 07:22:26 UTC+08:00 · 批量传递 WSM 向量上下文

用独立的 Windows x64 实验宿主对原版 Aidoku 0.9-4 测量固定 WSM 96c22ae 和 Dynarmic fa4b961。两者配置使用稀疏页表，Fastmem 指针为空。首帧前 19.84% 和设置页抬手至合成 26.93% 的宿主 PC 样本落在逐向量复制。复用现有批量向量 API，每次进出 JIT 各将 32 次 FFI 调用变为 1 次。编译生成的 WSM CPU 适配模块，继续使用原有寄存器布局、访存权限和陷入处理。

旧版与批量版分别通过 7 项 Rust 定向测试，包括跨 SVC 核对各向量寄存器的 64 位高低通道。两版均通过 ARM64e 调用、完整和受损签名返回、带标签数据指针、FP16 和执行权限重映射。两版使用同一个窗口 EXE，同源重编包装层并复用同一静态库。无采样的实际 Aidoku 对照中，首提交从 56.174 秒降到 42.015 秒，设置页抬手至合成从 63.351 秒降到 43.484 秒，至提交从 64.553 秒降到 44.580 秒。两次正常退出，完整设置页 RGB 一致。单轮先旧后新，仍需多轮验证稳定性。默认后端为 Unicorn，实验结果未覆盖 Windows ARM64。性能文档列出日志和构建摘要。

## 2026-12-19 07:26:55 UTC+08:00 完整固件复跑原版系统启动

在同版 Apple 官方 iPhone14,7 iOS 27.3（24C69）恢复镜像中补齐 apfs_boot_util、后续系统工作程序、账号和启动配置，使用独立固件副本。公开 CDN 的 HTTP/2 范围请求返回 403，关闭该次提取进程的 HTTP/2 客户端后成功。沿用原有范围缓存和完整性校验，两次提取分别新接收 0.94 MiB 和 6.14 MiB。固件、数据卷及日志均留在本地。

Windows 10 x64 主线 f4ab28b 宿主、独立空数据卷、客体禁网。原版 launchd 的 Windows PID 是 25696。fsck 与首个 mount 分别在 Windows PID 30748、35804 运行并退出 0。第二个 mount 的客体 PID 4（Windows 30692）成功执行 apfs_boot_util，保持相同客体 PID。原版 cc_fips_test（Windows 2216）通过内建自检。dirs_cleaner（Windows 5020）和 launchd_cache_loader（Windows 31800）退出 0。加载器通过实际跨任务 Mach 注册内存项读取并核验 2,775,895 字节启动配置。launchd 报告 Early boot complete，创建 user/501。

至少六个原版 xpcproxy 工作进程启动成功，包括客体 PID 8/9（Windows 12760/35800）。代理在 libxpc.dylib+0x2cf14 处中止。直接 SpringBoard 请求的 flags 是 0x460c，宿主在标志校验阶段返回 ENOTSUP。真实启动检查器对保存的日志逐项通过到直接 SpringBoard 请求，宿主随后因执行预算耗尽返回 125。已检查本轮上述 Windows 进程均退出。SpringBoard 工作进程、图形会话和原版常驻服务的端到端请求回复仍待验证。

原始日志是 build/official-24c69-f4ab28b/startup.stderr.log，SHA-256 为 f42d83d78b723a696cbe063848d417bb4aefbd1cab17205f9caa7aee0a82beb1。此提交仅同步 README 和实施状态的实测范围。

## 2026-12-19 07:31:27 UTC+08:00 记录实际 Mach 特殊端口的选择器

原先的 MIG 通用日志将复杂消息的端口描述符当作普通参数，也遗漏了 36 字节的 task_get_special_port 请求。跟踪模式现在区分 host/task 特殊端口读取和写入，记录客体 PID、选择器、端口名和返回码。用原有 WSM bootstrap 请求回复及注册内存项测试验证，Windows x64 两项均通过。

使用同版官方 24C69 固件和新的独立 guest /var 再跑原版启动。PID 1 成功执行 task_set_special_port（3410）选择器 4、name=0，并继续设置宿主特殊端口。该次跟踪未看到 PID 1 为任务 bootstrap 槽设置非零端口，也没有看到 xpcproxy 工作用进程查询该任务槽。原版代理仍在 libxpc.dylib+0x2cf14 中止。启动检查仍通过到直接 SpringBoard 请求，宿主随后返回 125。实际代理会合机制尚待确认。没有变更权利规则或由宿主代授 bootstrap 权。

日志是 build/boot-special-trace/startup.stderr.log，SHA-256 为 52e065e5fcd19edb96e04afde2396d66e1b3923b24e263ef8afec9e40e357e6b。

## 2026-12-19 07:30:43 UTC+08:00

Keep the registered bootstrap slot distinct from the task special port. Use WSM to copy only a send right from a guarded receive port and keep its attached task alive across image replacement. Support the Nano allocator apple string. Accept combined process subscriptions and deliver observed exits with the requested status. Standalone fork and exec notifications remain pending.

Windows x64 passed 39 runtime, 42 IPA and 49 cache tests including guarded registered-slot round trips. Original 24C69 mount phase two retains the WSM task across exec. Launchd now reaps terminated proxies and starts more workers. The real startup check passed through the direct SpringBoard request. The guest still reaches its budget with exit 125. The proxy now receives a reply but rejects its WSM task number as the Darwin audit PID. SpringBoard needs its credential and resource attributes.

## 2026-12-19 07:37:29 UTC+08:00 合入原版 launchd 注册槽与 WSM 跨 exec 会话

将完整用户态分支 990b970 合入主线，保留现有签名身份快照和特殊端口跟踪。使用现有私有 WSM 管道在注册槽传递真实发送权。接收权和 guard 保留在父任务，合法 exec 保留已绑定的 WSM 连接。原版 spawn 可通过 applev 启用 Nano 分配器。进程事件仅报告已发生的退出，原版 launchd 能回收代理工作进程。

Windows 10 x64 重建宿主和两个 ARM64 夹具。25 项 SystemRoot 通过，包含 WSM 特殊槽、带 guard 的注册槽、跨 exec、退出监听、签名身份和只读系统根。单独运行的应用助手测试通过。主线合并树使用原版 24C69 固件、独立 guest /var 和客体禁网。第二次挂载用 Windows PID 35224、WSM task 103 跨 exec 执行 apfs_boot_util。原版 xpcproxy（客体 PID 8/9 对应 Windows 12184/34524）继承真实发送权。日志中原版 launchd 收到消息 0x40000388，发送 112 字节的 0x20000000 回复，代理扩大缓冲后成功读取，审计发送者仍为 WSM task 100。代理随后在 libxpc.dylib+0x3c2d0 处中止。直接 SpringBoard 请求已通过 0x460c flags 校验，停在附加凭据和资源属性。当前没有 SpringBoard 进程、可见桌面或原版常驻服务成功登记。

启动检查逐项通过至直接 SpringBoard 请求，宿主在预算耗尽时返回 125。日志是 build/merged-registered-990b970/startup.stderr.log，SHA-256 为 2ea67d445237971c705e4d5cd3f76cedf379e6043d687375e964660939bfb1fa。ARM64 真机尚待验证。

## 2026-12-19 07:42:10 UTC+08:00 将 WSM 注册槽回归纳入 SystemBoot

复用现有带 guard 的 Mach 注册端口跨进程用例，在标准 SystemBoot 入口与任务 bootstrap 槽用例一同运行。Windows 10 x64 使用 e8190bc 合并宿主，15 项 boot-abi 和 2 项 boot-bootstrap 均通过。结果位于 build/test-results/a3fd6c25-165a-426a-9d2d-48eb7cf93e69/results.json。

## 2026-12-19 07:43:15 UTC+08:00 实际 Windows Shell 快捷方式启动与窗口唤回

用 Windows 10 x64、e8190bc 宿主、24C69 和临时库安装经过摘要核对的原版 Calculator 1.1.1（3）。通过现有脚本生成 Unicode 快捷方式，Shell 读取已安装应用的 AppUserModelID。实际在独立桌面启动，三次 Shell 唤回均恢复同一 HWND、Windows PID 29508 和数字区域。窗口可见中位数 1.933 秒，数字区域读回 2.032 秒。直接调用现有宿主激活入口的对应中位数是 0.107 和 0.213 秒。宿主正常退出。单独尝试在父进程切换工作线程桌面时，Shell 启动落到默认桌面，已按本次临时库和映像路径核对并正常关闭该测试进程。成功对照继续使用显式指定独立桌面的 Windows 子进程。

采用区域像素对照，避免首次 UIKit 过渡帧参与相等判定。日志为 build/shell-link-e8190bc/verification-repeated.log，SHA-256 为 705e51e28cd5c4ebce8a1a5d88f045e1ec9a9d5804510ad4a5a12f5404e9b988。实际开始菜单、Manager 生成的快捷方式和 1 秒 Shell 阶段目标仍待验收。

## 2026-12-19 07:42:25 UTC+08:00

- 系统启动专用 WSM 内核在创建任务时绑定宿主分配的 Darwin PID 及现有客体 UID/GID。消息入队即保存该身份，在私有管道和宿主接收队列中一直保留到客体的 Mach 审计尾部。WSM 任务号仍用于路由、端口权和普通应用会话，TCP 消息格式保持原样。私有引导使用新版 DLL 入口，客体消息体和普通连接都不能登记启动身份。
- Windows x64 宿主及 WSM bridge 构建成功。7 项 WSM 定向测试通过，含发送者退出后接收排队消息、普通任务不带启动身份。现有 bootipc 的 task bootstrap 和 guarded registered slot 两项通过。原宿主同一 registered-slot 探针以状态 19 退出，传输编号 101；新宿主验证 101→Darwin PID 2、102→PID 3、两次回复均为 100→PID 1，消息体的 PID 不能改变审计值。
- 本轮未复跑原版固件和 ARM64。审计登录会话与 exec 后的 PID 版本仍沿用兼容层的简化值，角色权限继续由现有端口权和进程策略决定。

## 2026-12-19 07:47:53 UTC+08:00 合入私有启动通道的 Darwin 审计身份

合入 9ef64a2。私有 WSM 使用宿主分配的客体 PID 和当前客体 UID/GID 绑定任务，并在消息入队时快照。在相同 24C69 固件、独立 guest /var 和禁网下，Windows 10 x64 候选的原版 xpcproxy 请求分别报告审计 PID 8 和 9，原版 launchd 回复报告 PID 1。接收方同时保留可诊断的 WSM task 100。代理在本轮 20 亿指令预算内没有出现对照构建的旧 libxpc 断点，完成常驻服务登记仍未见证据。启动到达相同 SpringBoard 请求，仍拒绝未实现的凭据与资源属性。宿主返回 125。日志为 build/boot-audit-9ef64a2/startup.stderr.log，SHA-256 为 2d8ad10569bddc156fd587e198ce4307f023470528aebc9e9021a7e9502d86bb。

在主线合并树重新构建匹配的 WSM DLL 与两个翻译宿主。七项 Rust 定向测试、15 项 SystemBoot ABI 和两项 WSM 启动测试通过。由普通 TCP 会话承载的两个原版 Foundation 命名服务通过客户共享和限权校验，受限查询返回 113。测试报告为 build/test-results/cfd1b2a8-c654-4012-be31-223246f1bbcc/results.json，服务日志为 build/boot-audit-9ef64a2/merged/catalog.log。ARM64 PE 为 0xaa64，未运行真机。当前审计会话和 exec 后的 PID 版本仍是临时语义，普通应用授权不依赖这条私有启动通道。

## 2026-12-19 07:51:12 UTC+08:00 用主线宿主复测原版守护程序启动边界

从同版 iPhone14,7 24C69 的 LaunchDaemons 配置确认路径，使用原有官方范围提取器补齐 UserEventAgent、backboardd、cfprefsd 和 notifyd。新接收 3.48 MiB，资产仍只放在独立固件根。以主线 14ea777、隔离 guest /var 和客体禁网运行，预算为 40 亿指令和 90 秒。重复观察到原版 launchd 的审计 PID 1 回复和原版 SpringBoard 请求，启动检查逐项通过到现有检查点。backboardd 调度到代理启动后收到 ENOTSUP，SpringBoard 在附加凭据和资源属性校验处停止。本轮未出现前述 libxpc 断点，也未观察到这四个守护程序实际进入或登记服务。宿主预算耗尽后退出 125。

日志为 build/official-24c69-14ea777-services/startup.stderr.log，SHA-256 为 423ea462537948804f230a67fb97abd6f8e4c402ed0d16b12ae2268e2f741b95。补齐固件资产可消除这些文件的本地缺失，现阶段需要继续实现请求的 ABI。

## 2026-12-19 07:53:53 UTC+08:00 更新 Windows x64 和 ARM64 自包含预览包

从干净的 a0920ef 源码发布两架构的 Manager，使用与 14ea777 合并代码同步构建的宿主，以及已核验且保持绑定的固件提取器和源码归档。打包收录新的 Foundation 运行环境准备清单。Windows 10 x64 从 Unicode 解包路径和仅含 System32 的 PATH 启动，Manager 导入 TapLamp，包内 Python 和宿主打开同一安装，读回预期蓝色首帧。TapLamp 仍记录旧快照也有的四条宿主未支持诊断。ARM64 的 572 项包内容和 14 项 PE 头、x64 的 574 项包内容和 15 项 PE 头均通过。验证范围仍以本机 Windows 10 x64 和 ARM64 静态检查为准。新 ZIP 和摘要见 docs/PORTABLE.md，原始结果在 build 下同名 .qa.log 和 .qa.json。

## 2026-12-19 07:55:45 UTC+08:00 补齐上游依赖与代码复用索引

在 docs/UPSTREAM.md 集中记录已使用的上游固定版本、本地适配、许可入口和独立研究范围。对照构建脚本、锁文件和随源码附带的许可，检查所有仓库内链接。架构文档链接至同一索引。仅变更工程文档。

## 2026-12-19 07:58:38 UTC+08:00 · 缩短 Unicorn 翻译块键匹配

Aidoku 的既有采样将约 12% 的抬手后样本定位在翻译块查找。现有 x64 对象已内联完整的键比较。将非空翻译块的 PC、CS base、状态、跟踪配置和编译标志差异按位合并，x64 热路径在空块保护后判断完整键只需一次条件跳转。失效标志纳入比较，未匹配的块继续走完整查找。

Windows x64 双构建各通过分支、执行限额、可执行重映射和内存访问故障四项已有测试。直接提取实际 C 函数检查命中、空块和逐位差异，共 226 万项。Windows ARM64 的两个受影响翻译单元交叉编译通过。以同一宿主前端完成原版 Aidoku 的四次无采样交替运行，两种顺序下设置响应均缩短，抬手至提交中位数为 12.990→11.537 秒，完整设置页 RGB 一致，四轮均正常退出。首帧差值随顺序变化，交互目标和 ARM64 真机仍待验收。构建、测试及计时摘要见 docs/PERFORMANCE.md。

## 2026-12-19 08:03:02 UTC+08:00 合入默认 Unicorn 翻译块热路径优化

集成 2c01709，保留完整翻译块键和失效条件，将非空缓存查找的多个条件判断合并。主线合并树使用标准 tools/build-unicorn.ps1 从固定源码重建 Windows x64 库，重新链接宿主，39 项现有客体运行时回归通过。四轮 Aidoku 真实对照的设置页中位数和像素证据已纳入实施状态。ARM64 的受影响编译单元在候选树交叉编译通过，真机待验收。当前便携包仍是单独验收的 a0920ef 快照。

## 2026-12-19 08:00:19 UTC+08:00 · 通过 Windows Shell 验证 iNT Manager 快捷方式

Windows 10 22H2 x64、原版 iOS 27.3（24C69），使用 a0920ef 自包含 x64 便携包及其 14ea777 宿主。验证原版 Calculator 1.1.1（3）的 IPA 摘要后导入独立的 Unicode 应用库。在真实 Manager 窗口 PID 16052 选择 Calculator，调用创建快捷方式按钮，使用原生保存对话框写入临时 Programs 下的 Unicode `.lnk`。独立验收调用器在实际打包的 Manager 进程中调用原有 `LibraryClient.AddToStartMenu`，在同一临时 Programs/iNT 创建第二枚链接。Windows Shell 读回两枚链接的目标均为打包 Manager，指向同一应用库、系统目录和图标，AppUserModelID 均为 `iUWP.App.786545263293408939.aab91700000005000000000000000000`。

由设置独立 Win32 桌面的子进程在 STA 中同步调用 `ShellExecuteExW`。打开第一枚链接后原版 Calculator 以 PID 10784、HWND `0x450fce` 正常显示，鼠标点按后读回数字 2。最小化后由 Shell 打开第二枚链接三次，复核同一个 PID 和 HWND，三次读回相同的数字区域。最后恢复的全幅 390×844 RGB SHA-256 与输入后相同（`4c1d14427214a0913353257139cce36cd937466d224be64ddc32fd52a1c23783`），原窗口退出 0。链接与应用数据均位于临时测试目录。真实开始菜单界面和任务栏分组留待验收。[ShellExecuteExW](https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-shellexecuteexw)

三次恢复可见的采样值为 2.885、3.016、2.381 秒。计时包含启动独立 Shell 调用进程，止于原 HWND 恢复可见。对应的相同数字区域读回为 2.941、3.062、2.422 秒。本轮与其他工程工作并行，未保留独占性能窗口。以这组数字验证功能，性能门槛仍沿用正式对照。截图、Shell 调用日志及 verification.json 位于 build/manager-shell-14ea777/45341470c4e249d4ad140bafc12275c2。试验入口 `verify-manager.py`、原生对话框控制 `create-gui.ps1`、Shell 调用 `shell-execute.py` 和 `Hook/StartupHook.cs` 保存在 `int-manager-shell` 独立工作树的 `.cache/manager-shell-proof`。

## 2026-12-19 08:01:34 UTC+08:00

- 对照固定 XNU xnu-12377.1.9 的 bsd/sys/spawn_internal.h 和 kern_exec.c，解码 System Mode 的 340 字节 POSIX 凭据块。原版 24C69 的 SpringBoard 记录在 build/boot-audit-9ef64a2/startup.stderr.log 第 33521 行，对应扩展槽 4。扩展槽 6 的 128 字节 conclave 和非默认资源、进程类型仍由原策略拒绝。
- 仅允许现有签名校验确认的 root init 为平台受信的客体子进程指定非 root UID/GID。支持固定的非 root 附组，以及创建新会话时设置客体登录名。子进程读取新身份，不能通过 spawn 凭据或凭据修改陷入恢复 root。父进程从已验证的客体身份绑定 WSM 审计 PID/UID/GID。Windows 进程权限沿用现有 Job 和宿主身份。
- Windows x64 的 SystemBoot 中 15 项引导 ABI、2 项 bootstrap 和 1 项凭据测试通过，既有应用 helper 回归通过。凭据探针覆盖 248/256 字节 attrs、子进程 UID 501/GID 20 与附组、登录名、父身份、Mach 审计令牌、无效描述符和授权拒绝。ARM64 交叉编译及 PE 架构检查通过，真机和原版固件本轮未运行。外部附组查询和不同实效 GID 不在本次支持范围。

## 2026-12-19 08:05:56 UTC+08:00

- 原版 iOS 27.3 24C69 的 SpringBoard 启动记录在 build/official-24c69-credentials-562473c/startup.stderr.log 第 35583 行，凭据块的 gmuid 为 4294967195。按固定 XNU 的 KAUTH_UID_NONE 定义识别这一值，在不请求外部组解析时采用客体携带的附组列表。
- Windows x64 定向通过凭据与注册槽 IPC 两项。试验探针确认旧宿主会接受 4294967295 并启动子进程，修正后该值与实际成员 UID 均返回 ENOTSUP，4294967195 通过后可完成客体身份和审计验证。原版固件复测待安排。

## 2026-12-19 08:08:47 UTC+08:00 合入真实系统启动所需的受限客体凭据

合入 562473c 和 358de38。经签名验证的 root init 才能为符合平台签名策略的子进程设置非 root 客体 UID/GID、附组与会话登录名。子进程的身份系统调用和私有 Mach 审计使用实际客体凭据，Windows 宿主账户与现有固件信任规则保持原有边界。附组使用 XNU 的 KAUTH_UID_NONE，普通 WSM 会话与 Application Mode 助手继续沿用已有路径。

在 Windows 10 x64 真实 24C69 启动中，562473c 记录 SpringBoard 请求 flags f0000、UID/GID 501/501、4 个附组和 gmuid 4294967195。此前误把 UINT32_MAX 当解析哨兵。358de38 候选把实际请求推进到 additional-attributes 校验，资源与 conclave 属性仍需兼容，SpringBoard 工作进程未启动。既有启动检查通过至直接 SpringBoard 请求，宿主预算耗尽退出 125。复测日志为 build/official-24c69-credentials-358de38/startup.stderr.log，SHA-256 为 c4589c7ee0a21794d37671e453d3039f3d098cbbdf17a5e06010bd8003ea50c3。

主线合并树使用已经通过构建和真实 Aidoku 对照的 Unicorn，重新编译宿主及 bootipc。标准 SystemBoot 通过 15 项 ABI、2 项引导 IPC 和 1 项凭据测试，后者覆盖两个结构布局与拒绝场景。独立应用助手回归通过。报告 build/test-results/ab8b80f0-8609-4b8d-b49a-4d02414cb0c6/results.json。Windows ARM64 交叉构建的凭据候选通过 PE 核对，真机待验收。

## 2026-12-19 08:15:55 UTC+08:00 · 验收已安装原版应用的强退后恢复

Windows 10 22H2 x64 使用 dc63faa 宿主和原版 iOS 27.3（24C69）。在私有 Win32 桌面运行复用的 ioswine EditProbe，UIKit 目标输入框取得焦点并按顺序录入普通键盘事件。用户配置含简体中文输入法，但本轮私有桌面窗口的 IME 上下文处于关闭状态，目标框显示拉丁拼音 `nihao`，未出现中文候选或提交。没有更改用户输入法、交互桌面或剪贴板。真实中文组合仍需单独验证，本轮截图在 `build/ime-dc63faa/4aad0384c5334023803f9fc76cd8247e/`。

替代验收使用临时 Unicode 应用库，验证原版 Calculator 1.1.1（3）的 IPA 摘要后以正式 `tools/ipa.py run --auto-uikit --reuse-window --window` 启动。隔离桌面禁网，使用鼠标完成 `2 + 3 = 5`。Trace 记录原版 Foundation 的 `renameat` 成功替换偏好文件，核对历史落盘后，仅强退经私有桌面窗口和可执行文件路径核对的本次宿主 PID 33208，宿主与正式启动器均返回 47。期间未发送窗口关闭消息。

从同一安装和数据目录重新启动 PID 31112。原版 History 显示 `2 + 3` 与结果 `5`，偏好文件 SHA-256 在结束前后同为 `118bd049942c747cf118562e3705888e0f12a316f14c358c140d5cb52578b5f9`，安装记录也逐字节一致。第二个宿主和启动器均正常退出 0。该轮覆盖已写入历史在异常退出后的恢复。截图、日志和 `verification.json` 位于 `build/installed-recovery-dc63faa/ceca773b2ae74a46a0f30c8d5173ea77/`，本地入口为独立工作树 `.cache/track-e-proof/installed-recovery.py`。沿用现有应用、输入和 Win32 生命周期验证逻辑，无需修改运行时代码。[Calculator 1.1.1](https://github.com/c12n/swiftui-calculator/releases/tag/v1.1.1)

## 2026-12-19 08:25:06 UTC+08:00 Manager 快捷方式在初始化 WPF 前唤回

把 Manager 生成的快捷方式参数交给轻量入口。对匹配的数据目录身份及现有窗口调用原始宿主激活机制。保留普通命令解析、冷启动、导入及异常提示。

Windows 10 x64 使用原版 Calculator 1.1.1（3）、同一个 a0920ef 宿主与同一安装。分别由两版 Manager 写临时 Programs 链接，验证 Shell 读到相同安装身份。第二轮交替对照中，Manager 进程创建至同一窗口恢复可见的中位数由 400.761 ms 降至 182.108 ms，Shell 调用至可见由 1.851 s 降至 1.581 s。作为对照，Shell 直接打开原生激活入口至可见也需 1.555 s。输入数字 2 后画面一致，宿主 PID 10792 按正常路径退出。冷启动附近存在约四秒的其他分支编译，冷启动时间仅作功能检查。

改动后的自包含 x64 Manager 冷启动原版 Calculator 正常，另从 Unicode 临时数据目录导入 TapLamp 并正常关闭。ARM64 自包含 Manager 发布并核对 PE 0xaa64，尚未实机运行。Shell 端到端 1 秒门槛仍待验收。对照报告 build/manager-reactivation-study/0fa253eb2de846c88712aa93a531412a/optimization.json，SHA-256 为 20d3b407e0c389e8ba33465b50cdcfcdda9003c7eb383d2f0a3d36c6508a2493。

## 2026-12-19 08:22:47 UTC+08:00

- 对照 XNU xnu-12377.1.9 的 spawn_internal.h、resource_private.h 和 task_policy.c，为经验证的 System Mode init 与平台受信映像实现 APP_DEFAULT 的前台客体角色。iOS 默认角色和显式 UI_FOCAL 都能通过 PRIO_DARWIN_ROLE 查询。主线程的 libpthread 注册使用 USER_INTERACTIVE 优先级，角色随成功 exec 保留，由子进程回收清除。现有签名及 launch type 检查继续适用。
- 原版 24C69 SpringBoard 记录见 build/official-24c69-credentials-358de38/startup.stderr.log 第 34563 行，角色 0x58=1，线程字段 0x5c=512，Jetsam priority=160、活跃与非活跃阈值均为 450 MB。固定 XNU 中该线程字段是开发或调试版本的诊断阈值，与真正的线程硬上限不同。本次仍拒绝非默认资源、未知角色、DAEMON_ADAPTIVE 与 conclave。
- Windows x64 构建、15 项 SystemBoot ABI 和应用 helper 通过。最终探针定向通过 4 项，覆盖两种 attrs 布局、默认及显式角色、子进程回收、真实 exec、初始线程 QoS、未授权调用及保留资源拒绝路径。修正了合成 dyld 探针的常量 argv 构造后复测通过。本轮未运行原版固件或 ARM64。

## 2026-12-19 08:27:48 UTC+08:00 合入原版系统启动的前台角色与主线程 QoS

合入 16d1128 的受信系统子进程策略。已验证的 root init 可以为符合平台签名策略的 APP_DEFAULT 子进程设置默认或明确的 UI_FOCAL 角色，主线程注册时使用 USER_INTERACTIVE QoS。角色查询与 exec 后保留由客体进程状态提供。Windows 进程优先级沿用现有策略。

Windows 10 x64 上，原版 24C69 固件在独立 guest /var 和客体禁网时通过启动探针至 SpringBoard 直接启动请求。原版请求的 0x58 前台角色已通过预检。线程诊断阈值、Jetsam 内存和 conclave 等附加属性仍待兼容，未产生 SpringBoard 进程。该次宿主预算耗尽后退出 125。日志 build/official-24c69-app-qos-16d1128/startup.stderr.log，SHA-256 为 065dcd89f379304ea2a52da4de8fe1be596712fc7f2c3e75d1dcaee2ed803624。

合并树用现有优化版 Unicorn 重建 Windows x64 宿主。SystemBoot 通过 15 项 ABI、2 项引导 IPC、1 项客体凭据和 1 项前台策略回归，独立应用助手测试通过。报告 build/test-results/7acd8f55-92e5-4883-a17e-8b62ae10d1bf/results.json。ARM64 翻译宿主链接通过并核对 PE 0xaa64，尚未真机运行。

## 2026-12-19 08:24:22 UTC+08:00 · 分别统计 Aidoku 滚轮提交与宿主预览

在同一 Windows x64 宿主和 iOS 27.3 24C69 上，交替运行原版 UIKit 桥与共用滚轮修正和绘制布局的候选。原版 Aidoku 反向滚轮从客体取出输入至首帧分别为 461、435 毫秒，候选为 453、450 毫秒。提前的偏移标记主要把耗时移入绘制前布局，首帧没有可重复的收益。四轮各方向完整 RGB 一致，均退出 0。撤回候选，保留本地原始日志和差异摘要。

扩展已有滚轮基准，分别记录客体提交跨度、稳定画面摘要和成功的 DirectComposition 预览事务。用原版 Aidoku 的标准入口冒烟通过。向下和向上均有 2 次客体提交，分别有 8、9 次成功的宿主预览事务，两方向稳定画面与四轮对照一致。向下另有 6 个预览坐标日志，验证该日志数无法直接替代实际事务数。冒烟时长受并行任务影响，客体持续帧率目标仍待验收。原始记录和摘要见 docs/PERFORMANCE.md。

## 2026-12-19 08:28:38 UTC+08:00 合入 Aidoku 客体提交与宿主合成事务的独立计数

合入 c91b419 的标准基准输出。保留 Manager 唤回对照和原版 Aidoku 反向滚轮证据。反向共用布局候选未显示可重复收益，生产桥沿用原布局。标准入口在 Windows 10 x64 实跑 Aidoku，双向各 2 次客体提交对应 8 和 9 次成功的 DirectComposition 预览事务。合并后检查 Python 编译与入口帮助输出。客体滚动 30 FPS 待验收。

## 2026-12-19 08:32:30 UTC+08:00 验证新版 x64 和 ARM64 Windows 便携包

用干净的 c4b0b45 快照打包两种架构。Windows x64 宿主使用已验收的 Unicorn 翻译块匹配，ARM64 从固定源重新构建 Unicorn 并链接相同翻译宿主。两种 Manager 均使用提前唤回现有窗口的新入口。固件提取器与源码继续用已经核验的配对文件。

x64 在 Windows 10 上从 Unicode 解压目录和限制到 System32 的 PATH 实跑。Manager 导入 TapLamp，包内 Python 与宿主打开同一安装并读回预期蓝色首帧。x64 的 574 项文件、15 个原生组件通过校验。ARM64 的 572 项文件、14 个原生组件通过 0xaa64 校验，真机待验收。两枚 ZIP 与报告在 build 下，摘要见 docs/PORTABLE.md。

## 2026-12-19 08:42:17 UTC+08:00 验证 Manager 图形卸载、归档恢复与重新导入

在 Windows 10 x64 的隔离 Win32 桌面和临时 Unicode 应用库中，用 a0920ef 便携版 Manager 和原版 Calculator 1.1.1 (3) 验证卸载流程。原版界面写入 `2 + 3 = 5`。应用运行时卸载按钮禁用。关闭后在 Manager 确认卸载，安装移入同一应用库的归档。按文档把该归档改回原目录名，刷新 Manager 后重新启动，原版 History 仍显示这条计算。

再次通过 Manager 确认卸载，在实际文件选择器里导入同一 IPA。新的安装目录及数据目录文件 ID 均与归档不同，归档保留。新实例显示 `No History Yet`。核对原始界面截图和 verification.json。证据位于 build/manager-uninstall-03657ea/44c47efab34f42308214c550c516d6c8，报告 SHA-256 为 `ac587b48521c9a18aaa108961c7b4cc390f609a05e3b31d77f3f00e492503e45`。原位更新保留数据及从完整 IPSW 的首次图形化准备仍待实测。

## 2026-12-19 08:54:12 UTC+08:00 支持独立 Manager 配置目录并复测运行环境错误

为并行安装及首次环境准备提供可选的 `INT_MANAGER_PROFILE` 绝对路径。配置读取、默认 `Apps` 库和目录设置的原子保存使用该目录。未设置时沿用 Windows 用户目录及原有快捷方式参数。

Windows 10 x64 用自包含候选包在隔离 Win32 桌面和 Unicode 配置目录运行。通过真实目录设置核对并保存已准备的 24C69 环境，正常关闭后由不同 Manager 进程读回并再次检查。通过实际文件选择器导入原版 Calculator，包内宿主响应窗口点击并正常退出。另一次使用空系统目录的启动在 Manager 显示 `iuwp: missing system interpreter: /usr/lib/dyld`。隔离配置和 Windows 默认 Manager 配置均保持原内容。ARM64 便携包的 572 项文件和 14 个原生 PE 通过校验，真机待验证。x64 实测报告在 build/manager-full-ipsw-c4b0b45/profile-/791454e6b1bf4827a18f67abd7c71989/verification.json，SHA-256 为 `71bc31390722f7394f6dd1c24a862e083f5f3c592daf97c6152555277d012f77`。完整 IPSW 流程另行验收。

## 2026-12-19 09:02:50 UTC+08:00 读取受信系统映像的原始 DER 权限声明

实现 System Mode 普通 csops 的 CS_OPS_DER_ENTITLEMENTS_BLOB（0x10）。只有现有静态信任缓存认可且 DER 签名槽摘要匹配时才返回原始 blob。沿用自身和已跟踪直接子进程的查询范围，以及 exec 提交时发布、父进程只读的签名快照。短缓冲区按 XNU 返回 ERANGE，空间够放头部时同时写出网络序长度。没有原始 DER 的有效映像按无字节返回处理。每份快照限制 64 KiB，AMFI 格式转换和带审计令牌的查询留待实现。行为依据为固定版本 XNU f6217f891ac0bb64f3d375211650a4c1ff8ca1ea 的 kern_proc.c 与 ubc_subr.c。

Windows 10 x64 重建宿主和 ARM64 spawn 夹具，SystemBoot 的 16 项 ABI、2 项 bootstrap、1 项凭据和 1 项应用策略均通过。现有 exec 夹具验证可信、槽摘要不匹配、未受信、缓冲区长度、无效指针、其他 PID 拒绝，以及失败替换保留原数据和成功替换同步给父进程。

在同一只读 iOS 27.3 24C69 系统根、独立客体 /var、禁网和 15 亿指令预算下运行。原版 launchd（PID 1）用 0x408 字节缓冲区收到 ERANGE，扩至 0x65d 后两次成功读回 1,629 字节，查询直接子 PID 7 两次获得 152 字节。原始证据为独立工作树 build/official-csops-der-24C69/startup.stderr.log 的 11100、11192 和 12937 行附近，SHA-256 为 d6a5b048f7e0d24d98a1d55e317299851badeba9ba84a052c5b85c137c60f005。16908 行的审计令牌变体仍返回 ENOSYS，30942 行的 SpringBoard 请求仍因未支持的额外属性被拒绝。宿主耗尽预算后退出 125。

## 2026-12-19 09:05:31 UTC+08:00 合入 System Mode DER 签名查询

将 ae2b359 合入主线，同步记录普通与带审计令牌的查询覆盖。核对原版启动日志中的长度协商和读回字节数。合并树使用现有 ARM64 Unicorn 重新链接翻译宿主，PE 机器类型校验为 0xaa64，ARM64 真机仍待验收。

## 2026-12-19 09:03:51 UTC+08:00 · 验证不同原版应用版本经 Manager 原位更新

在 Windows 10 x64 使用 `c4b0b45` x64 便携包、原版 iOS 27.3（24C69）、隔离 Win32 桌面和两个自建 Unicode 测试库。主验收 FileManager 1.3.2 (26) → 1.3.3 (27)，两份官方 IPA 是 GitHub 资产 684455260 与 684484055。核对发布大小、IPA SHA-256、相同应用标识 `com.xsxs18.FileManager`、不同的版本与 build，以及包内原版 Info.plist 和主可执行文件与实际安装副本的字节一致性。[1.3.2 (26)](https://github.com/xsxs18-dev/FileManager/releases/tag/build-26) · [1.3.3 (27)](https://github.com/xsxs18-dev/FileManager/releases/tag/build-27)

在旧版原版界面中创建 `New File.txt` 并保存合成正文，在 Settings 选择 Red & Black，来宾写出 `FileManager.selectedTheme=redDark`。Manager 创建 Unicode `.lnk`。正式路径通过 Manager 原生打开文件对话框选择新版 IPA，在「应用数据会保留」提示确认更新。`current.json` 切换到新的版本目录，安装和 data 文件 ID 保持一致，原版本包仍在该安装下。版本核对使用重新打开的 Manager，读到 1.3.3 (27)。原 Manager 窗口的即时版本详情读取超时，待独立复核。

同步 `ShellExecuteExW` 打开更新前创建的原 `.lnk`，来宾 PID 8408 正常显示红黑主题及原文档。快捷方式字节与 `AppUserModelID` 保持一致，该身份匹配当前 data 的 Win32 FileIdInfo。更新前后的偏好 SHA-256 同为 `5c8a01ba52828774f50e317ee809100c277d3ed16ebf69770b653a197e033a45`，文档同为 `be13edcc7d71394f42acf6ebf37ba0de2113b7e8015835b985b29a1a9afbd21f`，编辑器的原文区域 RGB 亦与旧版本的对照一致。新版来宾与 Manager 正常关闭。报告和截图在 `build/manager-filemanager-update-d92a64f/e60b7b1f1394453f8dfbc44917a55f1c/`，`verification.json` SHA-256 为 `9068d8077b70c030cfcca9970fa2cbf5288cb8ce6ed7721a2baf23d77cf448e4`。辅助脚本在独立工作树 `.cache/manager-update-proof/`。这轮只变更验收记录。[原版主题持久化](https://github.com/xsxs18-dev/FileManager/blob/build-26/FileManager/Services/ThemeManager.swift)

## 2026-12-19 09:06:12 UTC+08:00 合入 FileManager 图形化原位更新验收

合入 db9abb4。核对原生文件选择器记录、更新前后文本和偏好摘要、安装与数据目录的文件身份及原快捷方式留存。两版原始 IPA 和验收数据留在本地。状态表保留更新后原窗口即时刷新待复核。

## 2026-12-19 09:08:44 UTC+08:00 验收完整 IPSW 的首次图形化环境准备

从 Apple CDN 取得 11,638,570,565 字节的 iPhone 14 iOS 27.3（24C69）完整恢复镜像，整文件 SHA-256 与 CDN 元数据相同，为 `a847a17a4acb3d44819581c376b27cbcdd4f6af8f6bb6d3eac3166145c08c048`。使用干净的 45ccf4c x64 便携包、Windows 10 22H2 的隔离桌面和新的 Unicode 配置目录。Manager 在真实的文件与目录对话框选择完整 IPSW 和目标父目录，提取资源及 dyld 缓存，验证成功后发布到新目录，再从目录设置保存。核对固件的 SystemVersion 及临时目录清理。

Manager PID 15516 正常关闭，新 PID 33736 从保存的配置读回同一目录，实际执行「检查运行环境」通过。从 Manager 选择并启动原版 Calculator，Windows 客体宿主 PID 23412 响应点击显示 `2`，随后正常退出。空目录的启动错误提示和默认配置摘要也复核通过。报告及截图在 build/manager-full-ipsw-c4b0b45/complete-/3fabb924048b473cb55155cf1a9bb63f，verification.json 的 SHA-256 为 `6e886ffb5f169123ce19d01e6e2b4de37118024811df04b8ba0a619b057f6f02`。首次完成提取时，辅助程序因控件状态更新时序漏读成功提示。正式实测改为直接等待状态文字并复用已验证的原生对话框提交。产品代码无额外变化。

45ccf4c 的两架构便携包分别核对 574／572 项内容和 15／14 个原生 PE。Windows 11 与 ARM64 真机仍待验收。包路径和摘要见 docs/PORTABLE.md。

## 2026-12-19 09:16:30 UTC+08:00 验证独立窗口站的真实 Win32 剪贴板往返

复用既有剪贴板探针。Windows 10 x64 的标准权限不能创建具名窗口站，原登录会话下系统分配的名称也已存在。用文档公开的 `CreateProcessWithLogonW` 在同一 Windows 用户权限下建立临时登录标识，让系统分配新的非交互窗口站。测试使用当前令牌的默认 DACL，以便在新窗口站内创建测试桌面，继续使用仅创建标志和非继承窗口站句柄。实际读写前核对窗口站和桌面身份及非交互标志。未访问原窗口站的剪贴板。尝试的 S4U 计划任务登记被拒，未留下任务。[新登录会话](https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-createprocesswithlogonw) · [窗口站创建](https://learn.microsoft.com/windows/win32/api/winuser/nf-winuser-createwindowstationw)

以现有 Zig 和相同编译选项构建探针。显式 `--isolated-logon` 的真实 `CF_UNICODETEXT` 测试通过，包含中文、非 BMP 码点、CRLF、数据边界和过期版本拒绝。普通入口仍允许跳过无法创建的窗口站，`--require-win32` 在同一失败环境以非零退出。日志在 build/clipboard-validation-d84a8eadd11f40d6ac4ea55112b759a4/required-win32.log，SHA-256 为 `283aa01c90fa67c393c1d9927d04966b0e3901fbdc8f087d0be64797a8410094`。同站窗口可以取得线程输入焦点，Windows 前台窗口仍不可用，交互式 UIKit 快捷键留待独立桌面环境实测。

## 2026-12-19 09:22:28 UTC+08:00 维护 System Mode 审计代数与受限签名查询

复用系统进程的私有计数页和父进程只读的签名快照。创建客体进程和成功 exec 使用同一启动会话的独立审计代数计数，失败替换保留现值。任务查询和 Mach 审计尾部都按客体凭据提供 PID 与代数。本地 Mach 和 WSM 都在消息入队时保存审计身份。成功 exec 由宿主的私有 pipe 仅更新该 worker 已绑定的 WSM 任务，应用 TCP 分派拒绝更新。依据固定 XNU f6217f891ac0bb64f3d375211650a4c1ff8ca1ea 的 kern_fork.c、kern_exec.c、kern_prot.c 和 kern_proc.c。

受信 System Mode 调用者可使用 csops_audittoken 查询自身或仍存活的已跟踪受信直接子进程。按 XNU 校验令牌的 PID 与代数，查询读取同一份签名快照，令牌其余字段不用于授权。目前支持已实现的状态、标识和原始 DER，只接受现有签名策略。其他进程关系、未知操作和可修改状态的查询仍受拒绝，审计登录会话仍待实现。System Mode 的 Windows 宿主和 WSM DLL 需配套重建。

Windows x64 的 WSM bridge 通过 7 项定向测试，覆盖旧消息在代数刷新及退出后保留原身份。最终宿主通过 SystemBoot 的 16 项 ABI、2 项 bootstrap、1 项凭据和 1 项应用策略测试，报告为 build/test-results/ee411995-f93a-4d61-8e31-0405c12f6e74/results.json。ARM64 客体夹具经标准 task_info、Mach trailer 和 csops_audittoken 核对身份、状态与签名标识，拒绝旧代数、错误 PID、无效地址、无效操作和越权查询。受控降权进程的 UID/GID 与其 token 一致，拒绝 setuid/setgid 后令牌保持原值。失败 exec 保持旧代数，成功替换同一 PID 后，旧 trailer 查询返回 ESRCH，新 trailer 查询通过。退出回收后查询返回 ESRCH。

原版 iOS 27.3 24C69 以同一只读固件、独立 /var、客体禁网和 15 亿指令运行。原版 mount 在 3136 行成功 exec apfs_boot_util。普通 csops 仍返回 PID 1 的 1,629 字节和 PID 7 的 152 字节原始 DER（11205、13071 行）。原版带审计令牌的查询在 17072 行请求 PID 1 并返回 ESRCH。该行只记录目标 PID，具体是查询关系还是身份代数不符仍待定位。实际 WSM 路由记录了 PID 1/代数 1、PID 10/代数 11、PID 11/代数 12（51089、51100、51295 行）。直接 SpringBoard 在 33875 行仍因附加属性被拒绝，宿主耗尽预算后退出 125。原版运行早于将本地消息快照移到入队处的调整。原始日志在独立树 build/official-csops-audit-24C69/startup.stderr.log，SHA-256 为 8ee6224378d09728fd2982d74ef97a57ecbad59372dda0c3a1f60926a5e939d0。Windows ARM64 真机待验证。

## 2026-12-19 09:29:01 UTC+08:00 合入 System Mode 审计代数与受限签名查询

合入 8616992。保留本地发送和私有 WSM 消息的入队审计身份，签名快照随成功 exec 发布新代数。系统启动跟踪与定向跨进程检查分别记录。原版 24C69 的 PID 1 令牌查询仍返回 ESRCH，查询未扩展到未授权任务。对应 WSM 私有协议更新需随宿主重建。

## 2026-12-19 09:25:34 UTC+08:00 · 减少 x64 Unicorn 生成中间指令的调用

将固定版 Unicorn 的 AArch64 译码器和 TCG 中间指令生成函数放到同一 Windows x64 编译单元。使用原构建参数和普通 COFF 对象。排除断言路径拼写后，两份 C 源的预处理内容与原版一致。反汇编中一组常用生成函数的静态调用点从 750 降至 12，宿主增大约 18 KiB。

两版 x64 宿主各通过分支、精确预算、可执行重映射及访存故障测试。原版 Aidoku 四轮交替测量，全部正常退出且完整设置页 RGB 一致。首帧前翻译中位时间从 4.184 秒降至 4.000 秒，首帧提交中位数从 13.960 秒降至 13.456 秒。反序组的收益更小，点击时长未显示可重复改善。另一次关闭计数的候选冒烟通过。独立工作树重编并重新链接受影响的两份 C 源，主线发行包及 0.5 门槛待整合验收。命令和构建摘要见 docs/PERFORMANCE.md。

## 2026-12-19 09:28:24 UTC+08:00 · 验证标准 x64 Unicorn 构建入口

在独立的固定源码及输出目录完整运行 `tools/build-unicorn.ps1 -Architecture x64`。归档使用合并编译的 translate-a64 对象，重新执行构建命中签名缓存。使用标准静态库重新链接 Windows x64 宿主，复用既有分支、指令和时间限额、可执行重映射及访问故障测试，四项通过。测试日志 SHA-256 为 `d140d2c34c4701c8c6c254b148cd0d7c4276ea2933748fdeab8254e38cba14b9`，标准归档和宿主摘要见 docs/PERFORMANCE.md。

## 2026-12-19 09:32:16 UTC+08:00 合入 x64 Unicorn 译码构建优化

合入 7bacb74 和 503d5f1。核对四轮原版 Aidoku 数据，首帧前翻译和首帧提交在两个交替配对中均改善，点击延迟仍需继续压低。标准 x64 构建从空归档生成结果并第二次命中缓存，链接后的宿主通过既有四项定向回归。更新实施状态，保留 8 秒首帧目标。

## 2026-12-19 09:44:26 UTC+08:00 核对 Windows 11 系统目录文件身份并复测合并宿主

从 Microsoft 官方 ISO 安装独立断网的 Windows 11 Enterprise LTSC 2024 评估版 Hyper-V 虚拟机。确认版本 24H2、26100.1742、x64。Secure Boot 和虚拟 TPM 启用。用 45ccf4c 自包含包在 System32-only PATH 下实际打开 Manager、导入 EditProbe 并正常关闭。运行时放在虚拟机的 NTFS 磁盘时，EditProbe 提交原版 UIKit 画面。运行目录最初挂在只读虚拟光盘。旧宿主的 `--check-system` 成功，但应用启动因光盘卷无法返回 Windows 文件标识而拒绝。

让原运行环境检查复用启动时的 `Files::identity` 检查，不改变运行时的文件身份和路径策略。同一虚拟机、同一份原版 24C69 目录验证 光盘卷与 NTFS 对照。旧版检查光盘退出 0，新版检查光盘退出 125 并报告无法取得 loader identity，检查 NTFS 退出 0。Windows 10 上现有有效、坏缓存和缺少 dyld 的定向回归通过。Windows 11 证据 build/win11-ltsc-qa/runtime-identity-verification.json，SHA-256 为 `dad92c3af9c91d60903745da5482fe2efe9d6176d22253b58cb0680c93884960`。[Windows 11 官方评估镜像](https://www.microsoft.com/en-us/evalcenter/download-windows-11-enterprise)

在并入审计代数和 x64 译码优化的同一源码树重建 x64 宿主和 WSM 桥，7 项 WSM 回归通过。禁网使用原版 24C69 只读系统根和新客体数据目录，原版启动再次通过 SpringBoard 提交启动请求的检查点。原版 PID 1 审计查询仍返回 ESRCH，SpringBoard 仍拒绝附加属性，本次预算耗尽退出 125。日志在 build/int-audit-merged/system-boot-95c58693bd00411cb5319db7f0075260/startup.stderr.log，SHA-256 为 `a39c1c582f62fceb68a7040944015a59be56f06efe7217d984c01393f8eaaba8`。合并宿主的 ARM64 翻译版已链接并核对 PE 0xaa64，真机待测。

## 2026-12-19 09:45:30 UTC+08:00 验收 Windows 11 交互桌面的系统剪贴板

在断网 Hyper-V 的 Windows 11 24H2 x64 验收机中，用 45ccf4c 自包含包和原版 iOS 27.3 24C69 运行时打开原版 UIKit 下的 EditProbe。Manager 在 System32-only PATH 下打开图形窗口，导入探针并正常关闭。Guest 测试使用自己的 WinSta0、NTFS 运行目录和 Windows 前台窗口。点击目标字段后，通过真实 Ctrl+V 粘贴测试文字，再设置不同的 Win32 剪贴板占位内容，按 Ctrl+A、Ctrl+C 后从实体 `CF_UNICODETEXT` 读回完全相同的 ASCII 文本和中文、表情。原版 UIKit 日志确认输入框焦点、编辑与选区。

另选中安全字段中的 8 个 UTF-16 单元并按 Ctrl+C，Windows 剪贴板仍保持先前测试值，序号未变化。客体和 Manager 均正常退出。VM 首次登录显示的开始菜单曾拦住测试点击，关闭后使用同一产品焦点检查完成实跑。验收文件位于 build/win11-ltsc-qa/run-2efb1ef4f6964ca780e92df6adfe5001，clipboard-proof.json SHA-256 为 `348db7a964ac6c710d48856eb0692278ef68cc8aad103825895ccc3184062667`，原版 edit.stdout.log 为 `1ffe28e4628414c786556f499710da801d88577d413a1ee34fe51185a05d3898`。测试访问的是虚拟机剪贴板。排队后失焦、独立进程剪贴板模式和 ARM64 真机仍待验收。

## 2026-12-19 10:03:31 UTC+08:00 按安装版本保存私有剪贴板模式并实测撤销

Manager 的剪贴板「默认值…」可为当前安装版本选择关闭、应用内或独立进程。留在宿主安装目录中的小记录按已核对的安装代号命名，使用原子替换，读取时检查类型及大小。Manager 提交期望安装代号，启动器按选定包版本读取，阻止旧界面的选择转授新版本。桌面快捷方式走同一入口。单次选择优先，关闭影响下次启动。应用更新发布新包，保留已有数据。

Windows 10 x64 隔离桌面实测两份维护者发布的原始 IPA。通过 Manager 的图形设置给 Calculator 授予独立模式。原有 Shell 快捷方式启动 Calculator PID 36032 和专用 WSM 会话 PID 27012，同时启动原版 FileManager PID 36168，无该会话。关闭 Calculator 后会话退出，FileManager 文档摘要维持一致。从 Manager 撤销后，同一枚快捷方式原字节启动 Calculator PID 36012，无专用 WSM 会话。报告位于 build/clipboard-default-qa/6c3236b622a1475e8f5170c96782a5e9，SHA-256 为 `8fdcf1d80a1e0478ebfdcafc13667ffc951e0f54f27463f184f3480256d8b5b0`。这组实测核对启动、会话回收和授权范围。并行实跑中对第二应用编辑器的精确画面对照仍待独立复测。

x64 和 ARM64 Manager 发布构建通过。现有 WPF 网络／剪贴板测试、25 项启动器和 13 项目录测试通过。目录测试覆盖按版本授权、另一应用无默认授权、单次关闭、显式撤销、更新后的旧操作拒绝和文件保留。复用 tests/pasted.py 并行真实 UIKit 夹具，两组私有会话各自完成 XPC 文本往返，强退一组后另一组继续通过。日志见 build/clipboard-default-qa/private-service-regression.log。普通 x64 便携包的独立进程组件分发另行验收。

## 2026-12-19 09:55:14 UTC+08:00 · 验收 Windows 150% DPI 下的客户区与客体缩放矩阵

Windows 10 22H2 x64、iOS 27.3（24C69）。从 `a85e64d` 独立链接 x64 宿主，沿用已核对的 x64 Unicorn 归档和 UIKit 桥。实际窗口经 `GetWindowDpiAwarenessContext` 和 `AreDpiAwarenessContextsEqual` 核实为 Per-Monitor V2，`GetDpiForWindow` 各阶段读回 144 DPI，系统现有一个显示器。保持系统显示和默认输入配置原样。Win10 有简体拼音组件，既有隔离桌面验证的 IME 上下文关闭。断网 Win11 QA 使用 en-US 配置，本轮未启动。真实拼音候选及组合仍待交互环境复测。[Windows DPI 读回](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getdpiforwindow)

复用 ioswine TapLamp 和 `tests/lifecycle.py` 的私有 Win32 桌面、截图及退出检查。用真实 `SetWindowPos` 改变客户区，用打印截图核对居中等比视口与背景像素。每项分别向左或上黑边内一像素和有效视口发送鼠标点击。原版回调精确为 ON、OFF 各一次，客体和宿主都退出 0。2× 用例还最小化并恢复同一窗口。[TapLamp 上游](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/TapLamp)

| 客体逻辑尺寸及倍率 | 实际提交像素 | 实际 Win32 客户区 |
| --- | --- | --- |
| 320×480 @ 1× | 320×480 | 601×441、333×721 |
| 360×540 @ 1.25× | 450×675 | 551×437、395×671 |
| 520×340 @ 1.5× | 780×510 | 697×401、499×517 |
| 390×844 @ 2× | 780×1688 | 615×595、321×742 |

原版 Calculator 1.1.1 (3) 在同样的 Windows 144 DPI 下以 `390×844@1.5` 实际提交 585×1266。客户区 570×700 时点出 `2`，改到 356×820 后归一化数字掩码与缩放前交并比为 98.615%，继续点击显示 `23`，正常退出 0。截图、日志和 `verification.json` 在 `build/window-dpi-a85e64d/8b84ac3c4795448c98a0e61972b79834/`。报告 SHA-256 为 `c0f7d061491911db2ca3fa1ddf42f530eaf5bf7ba97b9e3dd7396e3b0d454221`，宿主 SHA-256 为 `53c8949dfa9b74dacbfdf474cf92b6655430fbc64528893aede1609b516d689f`。独立工作树的本地入口为 `.cache/window-dpi-proof/verify-window-matrix.py`。仍需复测更多物理 DPI、跨屏变化、Windows 11 和 ARM64 尺寸矩阵。[Calculator 1.1.1](https://github.com/c12n/swiftui-calculator/releases/tag/v1.1.1)

## 2026-12-19 10:04:20 UTC+08:00 合入窗口尺寸及 Windows 150% DPI 验收

合入 df6fba0。确认报告记录真实 Win32 144 DPI、四种客体倍率、八种客户区及正常退出。原版 Calculator 在重新缩放后保留输入并可继续操作。跨屏 DPI 切换、其他物理 DPI 和 ARM64 窗口矩阵仍待验证。

## 2026-12-19 09:50:05 UTC+08:00 归因原版 launchd 的审计签名查询拒绝

在现有 csops_audittoken 追踪中记录客体调用者 PID、父 PID、调用者代数、目标 PID 和拒绝原因。已有查询范围内读取令牌后记录 PID 与代数。追踪不记录令牌中的账号字段或签名内容。

Windows x64 构建和现有两项签名及跨进程凭据回归通过。同一只读 iOS 27.3 24C69 固件在独立 /var、禁网及 7.5 亿指令下复跑。日志 16725 行显示原版 launchd（PID 1、代数 1、父 PID 0）查询自身，提供的令牌 PID 1、代数 0。目标代数为 1，故返回 ESRCH。这次查询发生在原版 xpcproxy 的服务接力之前。令牌代数校验保持严格。日志为 build/official-csops-scope-24C69/startup.stderr.log，SHA-256 为 d939b6da4be16b28f710dc60d58318947755fe9e72445f94e4216ae765f5331a，宿主耗尽预算返回 125。

对照上一轮较长的 24C69 日志，原版 UserEventAgent-System 的 xpcproxy 已从 launchd 收到请求回复，随后以 POSIX_SPAWN_SETEXEC | POSIX_SPAWN_CLOEXEC_DEFAULT 和 launch type 1 请求替换为 UserEventAgent。该请求因 launch-type-caller 返回 ENOTSUP，launchd 随后观察到代理以 78 退出。该处是独立于 PID 1 审计查询的已测启动障碍。

## 2026-12-19 09:56:36 UTC+08:00 实现普通 SETEXEC 并识别原版代理的 bootstrap 交接

按固定 XNU f6217f891ac0bb64f3d375211650a4c1ff8ca1ea 的 spawn.h 与 kern_exec.c，在现有 System Mode 工作进程中支持普通 POSIX_SPAWN_SETEXEC 和 POSIX_SPAWN_CLOEXEC_DEFAULT。复用 exec 的映像验证、同 PID 替换、凭据与审计代数，并在临时描述符表应用文件动作。失败不改变旧进程状态，成功只继承 XNU 规则允许的描述符。SETEXEC 不向旧映像写 pid 输出。系统服务启动类型、端口操作、凭据和额外资源属性仍按原边界拒绝。

Windows x64 重建并通过 SystemBoot 的 20 项检查。复用 ARM64 exec 夹具为旧 execve 和 SETEXEC 两条路径验证替换、父子 PID、会话、登录名、信号掩码及退出收集。SETEXEC 子例同时验证失败保留描述符、CLOEXEC_DEFAULT 收回未列出的描述符、CLOFORK 描述符显式继承、代数刷新和启动类型 1 保护性拒绝。报告在 build/test-results/ae164715-d966-4ee0-9394-4466895c4840/results.json。

用同一只读原版 24C69 根和新的独立 /var，在禁网及 15 亿指令预算下复现原版交接。第 48647 行确认 UserEventAgent-System 的 xpcproxy 使用一个 PSPA_SPECIAL、选择器 4（TASK_BOOTSTRAP_PORT）、名称 0x1503，掩码、处理方式和 flavor 均为 0。第 69326 行原版 launchd 回收代理 PID 8，状态 78。固定静态信任缓存与原版 24C69 策略摘要匹配，源代理类别 3（含自身约束槽），目标 UserEventAgent 类别 1。尚未模拟启动类型 1 的同 PID 交接及跨映像 bootstrap 送出权限。日志 build/official-setexec-shape-24C69/startup.stderr.log，SHA-256 为 f41e0dc56d7fac9260d2fd58c0852569be0ef8c670f67f69e75e517e24607ef3，宿主返回 125。

## 2026-12-19 10:03:30 UTC+08:00 核对原版服务接力后的资源约束

在隔离候选中验证启动关系预检。只有经固定 24C69 固件策略核验、由真实 init 启动并持有私有注册 bootstrap 的受信代理才进入后续检查。候选的接力设计只认同一 WSM 任务内从 init 收到的现存 send right，只映射到 TASK_BOOTSTRAP_PORT。实际请求在验证端口之前被额外属性拒绝。这次实测没有完成端口接力或执行目标进程。标准 SETEXEC 的代码与测试保留，受保护候选仅存独立目录的补丁。

Windows 10 x64 候选通过 20 项 SystemBoot 回归。在同一只读 24C69 固件、独立 /var、禁网和 15 亿指令下，原版 UserEventAgent 的请求在 52017、56027 行经过调用者预检，随后因 additional-attributes 返回 ENOTSUP。属性字段包含 Jetsam flags 0x8008、优先级 180 和 active/inactive 各 15 MiB。对照固定 XNU，置位的 0x08 是 inactive fatal，未置有效优先级标志。布局还显示线程阈值 32、端口空间硬限 25000、CPU monitor 百分数字段 254 和偏移 0xb8 的值 10。后两个字段在该 iOS 布局的完整语义仍待核实。XNU 的成功映像激活路径会应用 Jetsam、线程及端口空间属性，SETEXEC 也经过该路径。需要实现对应的资源语义再推进受保护替换。[XNU spawn 属性](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/sys/spawn_internal.h#L195) · [XNU 映像激活与资源限制](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/kern/kern_exec.c#L4370)

宿主执行预算耗尽后返回 125。独立工作树 build/official-system-setexec-24C69/startup.stderr.log 的 SHA-256 为 1e7dc07871c1185bcf5511c59f25d849072cb007ac13cd159f9823b4cac2d3b4。旁边的 protected-handoff-candidate.patch 可在 3362e00 上应用，SHA-256 为 be4061610630d280e09558a00b06336af70a6bf161b7ca4259987dfd7b7cfe42。候选的定向报告为 build/test-results/988446ef-b9b1-4471-a093-0339dbbd8834/results.json。

## 2026-12-19 10:08:55 UTC+08:00 合入 System Mode 普通 SETEXEC 与原版启动归因

合入 6bf9051、3362e00 和 c176a10。主线在 Windows 10 x64 独立重链宿主并重建 ARM64 Mach-O 客体夹具。普通 exec 与 SETEXEC、跨进程凭据、映像替换后的状态和 DER 权限声明共四项定向回归通过。日志 build/int-setexec-merge/setexec-regression.log SHA-256 为 b3984d0fb19c48ca9aaadd84d76237024b5644192baccdc425413a0acee3b56c。宿主 SHA-256 为 f90ac97c9e18f961bb82b2cbfd2257d8c8b9968cd9cb3ff12e9bd34e1b7ffbad。保留现有审计代数检查和受保护启动规则。原版服务仍需实现 bootstrap 权限交接及附加资源约束。

## 2026-12-19 10:08:25 UTC+08:00 · 缩短 Aidoku 设置页的 x64 Unicorn 写入路径

从原版 Aidoku 设置标签的客体调用栈定位到 SwiftUI、AttributeGraph 与 Swift 运行时初始化。11,543 个抬手至合成样本中，客体主线程占 84.9%。在默认 x64 Unicorn 工作线程模式下，只省去直接命中 TLB 的普通小端 64 位写入的逐次停止检查。回调及其他慢访问仍在原内存助手之后检查退出。公共引擎保留异步计时器停止行为。

Windows 10 x64 使用原版 iOS 27.3 24C69 和 Aidoku 0.9-4 四轮反向交替对照，逐轮核对完整设置画面并正常退出。抬手至设置页提交中位 10.394 秒降到 9.770 秒，首帧中位 11.737 秒降到 11.245 秒。两版各通过七项现有定向回归。独立 C 回归验证写钩子内中止时的 PC 及相邻写入，公共非私有引擎的异步超时也通过。ARM64 标准库交叉编译和宿主链接通过，PE 机器类型 0xaa64，真机尚未验证。复测方式和原始摘要见 docs/PERFORMANCE.md。

## 2026-12-19 10:12:11 UTC+08:00 合入 x64 Unicorn 的 64 位直达写入优化

合入 38b3fe0。Windows 10 x64 重链合并后的主线。合并验证通过写回调同步中止、公共引擎异步计时中止和 System Mode 的同 PID SETEXEC。build/int-store-exit-merge/store-exit.log SHA-256 为 49c5e23549e1932c63cebb7fd93dfed4d8c619553a30f6a7c09c5c2f0885e847，setexec.log 为 011a3066e26f6be7ddebfab38af83974c03f2b1a75425a0a4ba3d603e309cd4e。统一差异补丁中的空行保留标准上下文标记。原版 Aidoku 两版各两轮，点击至设置页提交改善 6.0%，首帧提交改善 4.2%，两项均待达到 0.5 门槛。

## 2026-12-19 10:14:30 UTC+08:00 · 打包 Windows x64 独立进程剪贴板

新增可选的 `-IncludeIsolatedPasteboard`。使用现有 WSM Phase 3 守护进程、Rust 桥和 ARM64 客体 iUWPPasted。打包清单绑定三件套、对应源码和 notices 的 SHA-256，并检查 Windows x64 PE 与 ARM64 Mach-O 可执行头。普通包仍包含现有应用内实现，ARM64 明确拒绝独立组件选项。包外提供固件和探针 IPA。

WSM 875f781 及本地桥为 GPL-3.0-only。保留固定 WSM tarball、十个适配补丁、实际构建的 Rust 源码、锁定的 17 个 Cargo crate 及原始许可、Windows 目标实际解析的 15 个 crate 清单和固定 Rust 标准库源码。客体保留 GPL-3.0-or-later 的 iNT 适配及 ioswine 6abc931 的 MIT 许可。先在源码封装目录内用本地依赖构建，再从 ZIP 解包到另一目录，以空 Cargo 缓存和 `--offline --locked` 重建全部三件套。重建成功，Mach-O 摘要因重建环境产生差异，本轮未验证逐位可重复。两份 Windows 二进制使用静态 CRT，`dumpbin` 只列 Windows 系统依赖。对应源码 ZIP 的 SHA-256 为 `b5748c684b86a5bec9561689a4db1c952e0799db0a9dce331cfa47ab57fa4de2`，离线重建日志 SHA-256 为 `a954bda04747701d0c03707e3e4630e9dd1b7c14bd520b7695b896998f7f4dab`。

用 eabc3e8 的合并宿主及 Manager 生成本地候选 `build/iNT-portable-win-x64-pasteboard-eabc3e8.zip`，SHA-256 为 `2d6a44c48bcc1f98f1402865670f7d892ddaaa7889d094d220756ae65d39f2c8`。Windows 10 22H2 x64 实查 577 个包内文件与 16 个原生 PE 头，另验客体 Mach-O。只带 System32 PATH，使用临时应用库和原版 24C69 系统目录，解包版 Manager 导入 TapLamp 并正常关闭，原版 UIKit 首帧通过。包内 Python、IPA 启动器和宿主独立启动 WSM 私有剪贴板，原有来宾探针验证初始空板、Unicode、192 KiB 与 256 KiB 的跨进程数据及替换。未访问 Windows 剪贴板。验证日志 `build/portable-pasteboard-eabc3e8-qa.log` SHA-256 为 `36680a0a8e31f599158c2509feebf4dfe8c7ce7a1524f5b4d8a2124a4c88f403`。校验器拒绝源码摘要被修改的产物，普通 x64 与 ARM64 包通过既有静态检查。此轮未通过 Manager 的授权按钮切换模式。

## 2026-12-19 10:18:01 UTC+08:00 合入 Windows x64 可选的独立剪贴板便携包

合入 d174b41。核对与主线 eabc3e8 宿主和当前 Manager 同源的打包验收结果。归档核对 577 个文件及 16 个 PE，另核对 ARM64 客体 Mach-O。系统 PATH 环境下从解包目录运行 Manager 导入、原版 UIKit 首帧和实际启动器的 WSM 剪贴板。192/256 KiB OOL、Unicode、空板和替换通过。随包对应源码在全新 Cargo 缓存离线重建三件套，未要求二进制逐位一致。候选归档 SHA-256 为 2d6a44c48bcc1f98f1402865670f7d892ddaaa7889d094d220756ae65d39f2c8。普通包仍支持原来的平台矩阵，独立剪贴板发行包目前仅为 x64 选项。

## 2026-12-19 10:16:05 UTC+08:00 实现无诊断接收方时的 Mach 端口空间硬限额

固定 XNU f6217f891ac0bb64f3d375211650a4c1ff8ca1ea 的端口空间硬限额会在表项申请时安排资源通知，表项申请仍正常完成。硬限额通知携带 fatal port，最后一个发送权释放时杀死任务。无资源诊断接收方的 System Mode 在受信 init 与平台受信子映像之间接受 hard-only 属性。用客体命名空间的现有计数核对新的表项，含保留索引、端口集与死名。私有 WSM 的内部传输别名和未交付权利不会重复计数。Mach 操作完成后，在进入下一段客体代码前按 SIGKILL 终止越限 worker。真机有接收方时会先等待采集诊断，本路径不模拟报告传递。[XNU 表项申请](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/osfmk/ipc/ipc_entry.c#L176) · [XNU fatal port](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/osfmk/kern/task.c#L8092)

Windows x64 重建，21 项 SystemBoot 检查通过。ARM64 客体夹具验证未受信调用者和未受信目标拒绝。硬阈值 6 的 worker 先回收重用端口，错误 copyout 未产生新权。越限的申请仍记录 KERN_SUCCESS，随后 8 个表项时父进程收集到信号 9。未设阈值的另一个 worker 继续运行，触及原有运行时容量上限时重复失败保持输出原值，释放接收权后可重试并正常退出。报告为 build/test-results/488ac18e-7e5e-4067-9d00-755de29492c2/results.json。

软限额、受保护 SETEXEC、Jetsam 以及其他未实现属性继续拒绝。此轮没有启动原版 UserEventAgent。原版 PID 1 的代数 0 令牌写入点仍未定位，校验规则沿用现有实现。

## 2026-12-19 10:20:19 UTC+08:00 合入 System Mode 端口空间硬限额

合入 11dbea4。用主线 x64 Unicorn 重链宿主并重建 ARM64 客体夹具。受信启动的端口硬限额及既有前台进程策略定向回归均通过。build/int-port-limit-merge/regression.log SHA-256 为 031b29e199bf308e5c3404b9d9dbec1d3217509a316e21dec2e222bb6abdfb83。当前实现覆盖无诊断接收方时的 SIGKILL。既有命名空间容量仍限制可达到的表项数。原版常驻服务、受保护替换、软限额和诊断交付仍待验证。

## 2026-12-19 10:26:30 UTC+08:00 修复原位更新后 Manager 保留旧版本详情

原版 FileManager 更新成功后，WPF 替换列表的 ItemsSource 会遗留旧 SelectedItem。完成状态和磁盘安装槽已经更新，版本详情仍显示旧值。应用行现按 Bundle ID 保持同一个 WPF 项目。刷新排序和过滤时复用可见行，版本数据变化就更新行内容及详情，从而保留应用选择和有效版本。

Windows 10 x64 上经实际 Manager 文件选择器与确认对话框把原版 FileManager 从 1.3.2 (26) 更新到 1.3.3 (27)。原 Manager 进程和窗口句柄不变，UI Automation 读取同一选中应用以及新版本。文档 SHA-256 不变。报告 build/manager-version-refresh/6dbf159f50f74c0996c8ec2ce1c00b63/verification.json 的 SHA-256 为 94dece2fbd99542034c190979ec4eaefff325e5bf052a00d0308709374f00c10。现有 Manager 网络与剪贴板回归通过，ARM64 Manager 完成交叉发布，真机待测。

另用干净 cd5913e 的 x64 独立剪贴板便携包验证产品入口。实际 Manager 先创建 Calculator 快捷方式，随后保存独立进程模式并关闭。Windows Shell 从同一快捷方式打开原版 Calculator，包内宿主及自己的 WSM 守护进程启动并正常关闭。隔离应用库和已有快捷方式保留，Windows 剪贴板未参与。验收报告 SHA-256 为 cfbd187200571df1bdf62f2c192812da61fb2a70b95ccfbb154c18fc93fd795d。

## 2026-12-19 10:26:27 UTC+08:00 跟踪 System Mode 进程的 Jetsam 活动状态

对照固定 XNU f6217f891ac0bb64f3d375211650a4c1ff8ca1ea。线程阈值的诊断条件仅在 DEVELOPMENT 或 DEBUG 的线程创建路径启用。Jetsam 的 inactive fatal 需要活动判定和 phys_footprint 账本，尚无足够的客体计数。本次支持 proc_info 的 DIRTYCONTROL 基础路径，使未受保护的客体工作进程可以为自己启用 TRACK，设置和查询真正的 TRACKED/IS_DIRTY 状态。尚未跟踪时 SET 返回 EINVAL，重复设置同值返回 EALREADY。父进程只读查询自己的直系子记录，普通 exec 与读取签名快照都不会重置进程状态。未回收退出记录保留末次快照，回收后查询返回 ESRCH。未实现的 idle-exit、延迟、跨进程写入和内存限额保持原有拒绝。[XNU 线程阈值](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/osfmk/kern/thread.c#L1332) · [XNU dirtycontrol 入口](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/kern/proc_info.c#L3129) · [XNU dirty-state 状态机](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/kern/kern_memorystatus.c#L3166)

Windows x64 重建并通过三项定向回归，复用 WSM 凭据和 exec、签名校验、Mach 空间硬限额的 ARM64 夹具。子进程报告 untracked → tracked → dirty，父进程通过已有直系子进程关系读出同一个状态。拒绝父写入、子查询父以及不支持的 idle-exit。跨 exec 保留 dirty，置净后两边读到 TRACKED。异常终止并回收后查询返回 ESRCH，另一个进程从未跟踪状态启动。

同一只读 iOS 27.3 24C69 固件、独立 /var、禁网与 3.5 亿指令预算下复跑。原版 PID 1 对 fsck（客体 2、Windows 36452）、第一个 mount（客体 3、Windows 28716）及第二个 mount（客体 4、Windows 20092）的 DIRTYCONTROL_GET 成功返回 0，表示未启用跟踪。原版日志 build/official-jetsam-dirty-24C69/startup.stderr.log 的 1424、1910、2604 行分别对应这三个查询。后续还记录了 PID 5–7 的成功查询。SHA-256 为 bc640150fc8dbcb7dabbf4a92ea0d34e2a9b472b99f12fff58e60fc3bc781be9，宿主因指令预算退出 125。受保护的原版服务接力及内存终止行为仍待实现。

## 2026-12-19 10:28:11 UTC+08:00 合入 System Mode 活动状态查询

合入 77aff9b。复核原版 24C69 的实际启动日志与三项定向用例。launchd 对真实 fsck、mount 和后续受管进程的 DIRTYCONTROL_GET 已从不支持转为返回实际状态。日志 SHA-256 为 bc640150fc8dbcb7dabbf4a92ea0d34e2a9b472b99f12fff58e60fc3bc781be9。仍待验证 Jetsam 内存记账及原版服务接力。

## 2026-12-19 10:23:40 UTC+08:00 · 复用 DirectComposition 的客体滚动纹理

在固定版 ioswine 的逐像素复用规则和现有 Direct2D 滚动对照基础上，修改 DirectComposition 消费真实客体纹理的流程。显示纹理与上一帧一致时，在同一表面移动可复用的区域，再分带上传实际差异和移出源区域。落后于客体帧、失效或 GPU 操作失败时使用完整像素更新。保持原有预览、CPU 参照和显卡回退。

Windows 10 x64 主机以原版 iOS 27.3 24C69、Aidoku 0.9-4 进行双版功能对照。两个方向各复用 647 行，每次首个客体滚轮提交的上传量由 1,166,880 降至 159,120 字节，随后相同帧无上传。每方向仍有两次客体提交。实际 150% DPI 下固定夹具与原版应用完成合成像素核对。修正缩放夹具在初始已为 480×720 时没有改变物理尺寸的问题。主线集成基线的 x64、ARM64 宿主链接通过，x64 五项定向测试通过。ARM64 真机和客体 30 FPS 尚未验收。原始日志和复测参数见 docs/PERFORMANCE.md。

## 2026-12-19 10:27:43 UTC+08:00 · 跳过无变化的 DirectComposition 重绘提交

删除 DirectComposition 按纹理完成循环时无条件设置的变更标记。由实际纹理上传、成功表面滚动及视觉状态变化触发提交。在已显示的 +18 行预览上使窗口无效，确认重绘且上传 0 字节。旧宿主在该位置多提交一次，修正后提交计数不变。窗口预览、真实滚动补区和三层纹理更新三项定向通过。

## 2026-12-19 10:30:09 UTC+08:00 合入 DirectComposition 滚动纹理增量更新

合入 225de77 和 24e96e8。复核原版 Aidoku 的纹理上传统计和实际 Windows Graphics Capture 画面对照。合并后的主线宿主在 Windows 10 x64 重链，三项 DirectComposition 定向用例及两项 System Mode 进程状态回归通过。build/int-dcomp-system-merge/lifecycle.log SHA-256 为 d84c475416669448db1e1fb402a301c9d04230c1ff8e7c3a891043dd4de7a929，system.log 为 70caa2dde9b636014c1b51ffd2a0bfb197df82564fe079eed39962654d945111。客体持续 30 FPS 和 Windows ARM64 真机仍待验收。

## 2026-12-19 10:37:41 UTC+08:00 按本机范围执行当前验收

按用户确认，将当前交互和发行物验收放在本机 Windows 10 x64。先前的 Windows 11 虚拟机报告作为已有证据留档。已停止本轮虚拟机流程，核对专用 QA 虚拟机为 Off。更新路线图和测试入口说明，继续记录实测平台、物理 DPI 与运行环境。

## 2026-12-19 10:46:10 UTC+08:00 · 复核 Unicorn 热 TLB 紧凑布局实验

为减少原版 Aidoku 设置页的普通访存开销，试验将固定版 Unicorn 热 TLB 槽由 64 B 压缩至 32 B，将物理页号移入同步更新的慢路径记录。两版各通过七项定向回归。4 KiB、16 KiB 地址冲突及牺牲槽、物理回调、刷新重映射和写保护也一致。并行背景下四轮的交互中位数受末轮原版影响。背景客体退出后，反向配对只相差 205 毫秒，候选首帧较慢。六轮均正常退出且完整设置页 RGB 一致。撤回候选，保留源码差异、实测和复测方式于 docs/PERFORMANCE.md。下一轮定位普通载入的实际 x64 生成指令。

## 2026-12-19 10:49:08 UTC+08:00 合入 Unicorn 热 TLB 槽实验记录

合入 6c61b8a8。核对本机四轮有背景客体的对照和后台客体退出后的反序复核。六轮画面一致并正常退出。反序复核只见约 1.8% 的点击提交改善，同时首帧较慢。本轮保留测量和候选差异的摘要，生产 Unicorn 继续采用原布局。

## 2026-12-19 10:51:03 UTC+08:00 · 验收本机前台文档选择

在 Windows 10 22H2 x64 本机交互桌面使用主线宿主 cd5913e、原版 iOS 27.3 24C69 和固定 ioswine 6abc931 的 DocumentPickerProbe。UIKit 窗口获得前台后点击 Files，打开生产宿主的 Windows 原生文件选择器。选择临时库之外的 `选择 文档.txt` 后，原版 UIKit 探针报告一次 `pick=1 open=1 current=1 urls=1` 和 `copy fileURL=1 bytes=17 exact=1`。实际只读副本位于该安装私有的 `/Data/tmp/Inbox/`，原文件保持可写，两份文件的 17 字节及 SHA-256 一致。按完整程序路径、进程身份和本次临时库核对并关闭原窗口，宿主 PID 11904 退出 0。宿主关闭前缓存客体标准输出，验收同时核对了文件打开轨迹、原始回调输出和退出状态。独立工作树报告 `build/drop-qa/stock-4d7e44ea0d244b94a820e3686b771641/verification.json` 的 SHA-256 为 `23c74ed5e7c57bc16d3f600e91ecb16655526a3a65a76117f946d74259cf2fec`。

本机隔离桌面的既有 Shell 数据对象拖放回归也通过，保留 Unicode 文件名、可写的 `Documents/Inbox` 副本及目录拒绝检查。独立外部 OLE 源在本机前台未完成 Drop，资源管理器实际手势仍待验证。UIKit 建立了场景 URL 上下文后才提供公开的 UISceneDelegate 接收方法。另行尝试的旧式 UIApplicationDelegate 文档入口在当前参考系统未得到探针激活及回调证据，差异仅留作本地研究。此提交更新验收记录。按当前本机范围执行，专用 QA 虚拟机已恢复 Off，未使用该虚拟机运行测试。[UIKit 场景 URL 上下文](https://developer.apple.com/documentation/uikit/uiopenurlcontext) · [应用委托打开 URL](https://developer.apple.com/documentation/uikit/uiapplicationdelegate/application(_:open:options:))

## 2026-12-19 10:54:15 UTC+08:00 合入本机文档选择验收并核验双架构便携包

合入 2fe3f67。本机 Windows 10 x64 的实际前台窗口使用系统原生选择器选择含中文的文档。探针通过原版 UIKit 委托收到一次文件 URL，读回私有 Inbox 只读副本的全部 17 字节。原件仍可写，宿主退出 0。资源管理器交互拖入与拖入后自动打开仍待验收。

从干净的 8592a8d 打包，检查两个归档的 packagingRevision 和 packagingWorkingChanges。build/iNT-portable-win-x64-firmware-pasteboard-8592a8d.zip SHA-256 为 06fa5897a906b9abf3722f01455bb2d0b6d64d0a11cdc133160d152bc69cad32。579 个文件和 17 个原生组件通过包检查。本机解包后在 System32-only PATH 下验证 Manager 实际导入、原版 UIKit 首帧和跨进程独立剪贴板。build/iNT-portable-win-arm64-firmware-8592a8d.zip SHA-256 为 40bf1da207de6dc9a5558b44754ffe92b68f0928d08c93db34318daa65fdf6ea。572 个文件和 14 个原生组件通过静态检查。相同源的 ARM64 翻译宿主与实验原生宿主已完成交叉链接并核对 PE 0xaa64。ARM64 来宾执行仍待验收。

复跑只读原版 24C69 启动，以独立数据卷、禁网和 7.5 亿指令预算追踪 PID 1 审计请求。调用栈由 launchd 自身进入 libsystem_kernel。对实际令牌地址记录最后的写入者，第 17658 至 17661 行定位到原版 launchd 的一次 32 字节上下文复制。随后的查询读到 PID 1、代数 0，当前客体进程代数为 1，按现有检查返回 ESRCH。build/int-audit-origin/write/f30b30192622478f809f6fc9ddb639fb/startup.stderr.log SHA-256 为 ed0b13322148f477123fb3c6d2ab2cb8c35503b414c20ff5e509a1b9ce251824。上下文中的原始代数仍待追踪。诊断宿主和局部地址观察脚本保存在本地，生产查询与验证规则保留。进程在指令预算处退出 125。[固定 XNU 参考](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/bsd/kern/kern_proc.c)

## 2026-12-19 10:49:28 UTC+08:00 · 定位 Aidoku 的 x64 生成码访存热点

复用已有 Aidoku 设置页基准，只采样本轮新建应用进程。解码抬手至合成阶段的 1,144 个生成指令样本，其中 295 个命中翻译块预算字，另有 149 个命中 TLB 查询相关访问。核对原版设置页画面及应用退出均通过。优先尝试精简预算字的生成码，保留现有指令、块、退出与调度检查。原始数据和口径见 docs/PERFORMANCE.md。

## 2026-12-19 10:54:53 UTC+08:00 合入 Aidoku 设置页的宿主 JIT 指令归因

合入 c405872。复核 1,144 个可解码 JIT 指令样本，295 个命中翻译块预算字读写，149 个命中 TLB 相关指令。样本用于决定下一次优化对照，本次诊断没有直接计量独占开销。原版窗口画面和正常退出检查通过。

## 2026-12-19 10:56:15 UTC+08:00 · 帧脚本沿用已安装应用的剪贴板授权

Windows x64 运行环境里的原版 UIKit 应用，原来只能在桌面窗口启动时使用 Manager 按安装版本保存的剪贴板选项。帧脚本显式请求导入或导出通用板时，现沿用同一安装版本的授权和同一个私有会话入口。标准宿主和系统目录是复用授权的前提。普通截图无需启动会话。单次关闭、其他应用、更新后的版本和显式宿主覆盖按原规则检查。复用 WSM managed.rs 的专用会话及按需服务进程、ioswine 数据提供程序和原版 Pasteboard.framework/Foundation。帧脚本只访问临时捕获剪贴板。

PowerShell 7 下，`tests/catalog.py Catalog.test_pasteboard_default_is_bound_to_one_app_version -v` 通过，覆盖已授权的双向脚本、会话进入和回收、普通截图、无授权的另一应用、单次关闭、自定义宿主及原位更新。现有启动器的剪贴板键、局部剪贴板、外部会话环境剥离和编辑键顺序四项通过。

Windows 10 x64、Unicorn、iOS 27.3 24C69 固件提取目录，禁网并使用已核对 SHA-256 的原版 FileManager 1.3.3 (27) 与 OpenNotes 0.1.0 prototype.36。两个应用通过各自版本授权启动，未显式强制剪贴板模式。每个脚本在原版编辑器选中文本，通过临时板和来宾通用板转存，替换成对照文本，再从通用板读回原文并追加后缀后保存。以 `--no-pasteboard` 复跑显式导入请求，启动器返回 125，未创建帧、会话或工作进程。

FileManager 的 Windows 应用、会话和工作进程 PID 依次为 30688、34952、20220。OpenNotes 对应 35000、21064、23024。两组应用和工作进程分别通过客体 `getpid` 得到各自 Windows PID。每个私有 WSM 会话独立分配任务 100 为客户端、101 为服务端，两组均实际查找、登记、接收请求和发回应答。两组工作进程并行时结束 FileManager，应用退出 23，三进程全部回收。OpenNotes 继续通过原版 Foundation 收到独立工作进程的应答，912 字节和 196 字节的两条回复出现在 FileManager 最后一笔客体时钟约 37.6 秒之后。原版应用保存 `independent OpenNotes body restored`，原有测试笔记保持 `iNT note body 36`。OpenNotes 正常退出 0 并回收会话。FileManager 保存的文件独立读回 `copied text from isolated FileManager restored`。

本地实测证据在独立工作树 `build/real-clipboard/4b0c64690fd9458d8174ee01aea6895b/`，`verification.json` SHA-256 为 `e445dabc7337146249bb7188cbaf0a4c1ba552b4d9ed2b776f3e2b121a64c678`。本轮验收覆盖私有剪贴板、权限范围和异常退出隔离。通用共享服务及 Windows ARM64 仍待验收。

## 2026-12-19 10:57:56 UTC+08:00 合入原版双应用剪贴板服务的授权及故障隔离验收

合入 00ac81b。本机主线的 25 项启动器回归与 13 项应用目录回归通过。默认宿主下显式请求导入或导出剪贴板的 UIKit 帧脚本，使用本次运行选中的安装版本授权。复核原版 FileManager 与 OpenNotes 的独立 WSM 请求、不同持久内容、FileManager 强退的三进程回收以及 OpenNotes 随后的 XPC 回复和正常保存。关闭授权时在创建进程前拒绝该操作。通用共享服务的持久授权与故障隔离待验。

## 2026-12-19 10:57:44 UTC+08:00 · 复核 x64 翻译块预算内存加法

根据真实 Aidoku 的宿主 JIT 采样，尝试将 x64 块预算更新改为同地址的内存加法，保持两个额度和退出判断。标准库及宿主链接成功，五项现有定向回归与两条停止检查通过。其他测试轨道确认清场后，原版应用四轮交替对照的完整 RGB 一致，均正常退出。两个顺序的设置页提交均较慢，抬手至提交中位从 11.473 秒增加到 13.733 秒。撤回候选，保留复测方式及原始结果于 docs/PERFORMANCE.md。

## 2026-12-19 10:58:52 UTC+08:00 合入 Unicorn 执行预算负结果

合入 8c2456e。排他四轮原版 Aidoku 的画面一致且均正常退出。候选仍需在内存中读取预算字，点击至设置页提交的中位数从 11.473 秒升至 13.733 秒。候选已撤回，主线保留诊断、性能数据和五项定向回归记录。

## 2026-12-19 11:09:26 UTC+08:00 保持 System Mode 普通映像替换的活跃 bootstrap 权限

原版 XNU 在任务建立时传继已持有的 bootstrap 和登记发送权。iNT 沿用宿主 WSM 的既有任务，只恢复旧映像在成功替换时实际保留、仍有效的继承发送权。若送出权在任务自己持有的 bootstrap 槽及登记槽之间移动，新映像读取实际最后存放的单一槽。被清除的槽或内存登记保持为空。未经支持的新本地权利和重复挂接在旧映像仍运行时被拒，失败回滚保留旧映像。成功替换后继续更新已有 WSM 审计代数。受保护启动类型、附加策略和签名校验沿用现有规则。[固定版 XNU 任务 IPC](https://github.com/apple-oss-distributions/xnu/blob/f6217f891ac0bb64f3d375211650a4c1ff8ca1ea/osfmk/kern/ipc_tt.c)

Windows 10 x64 重建并通过六项相关回归。ARM64 客体实际以普通 execve 及普通 SETEXEC 在同一 Windows 工作进程中与父进程继续用标准 Mach 收发，并验证代数递增、无效的路径与本地端口回滚、只在一个槽保留、清空后再次替换及注册共享内存的原字节。最终定向报告 build/int-exec-boot-rights/controlled-rights.log SHA-256 为 825b48628d35b25af9338c888ea7dd2807ddefde3c330f2f9caf03c505229746。

在同一只读原版 24C69 固件、独立 /var 和禁网下重跑。通过 tests/userspace.py 的 41 个证据检查点，达到原版 SpringBoard 启动请求。UserEventAgent、watchdogd 等受保护的同 PID 接力仍按策略拒绝。SpringBoard 仍处于附加属性验证。1.5B 指令预算结束时宿主退出 125。build/int-exec-boot-rights/24C69-e4f7eb67ae4b480b802432e03f10e777/startup.stderr.log SHA-256 为 40bd21665c5b8bef6c99c68bbe6d13dc795abe2a982c5caf133c651e63215a62。

## 2026-12-19 11:01:44 UTC+08:00 · 验收本机微软拼音预编辑与 UIKit 提交

Windows 10 22H2 x64 本机使用 iOS 27.3 24C69、现有微软拼音及临时 UIKit 窗口。诊断宿主基于 a08993e 的生产输入桥，仅记录当前窗口的 IME 消息。复用固定 ioswine EditProbe 的界面及真实 UIKit 文本控件，临时探针只增加目标字段的 UTF-8 字节对照。每枚扫描码发送前核对前台、焦点、窗口与本次进程。沿用窗口已激活的简体拼音，未调用切换路径。语言列表和键盘布局配置测试前后一致。

真实键盘输入 `nihao` 后，Windows 报告开始组合、候选更新和 `ni'hao` 预编辑。按空格后，收到 `WM_IME_CHAR` 的 U+4F60 与 U+597D。原版 UIKit 的目标字段产生一次编辑回调，来宾对照 `e4bda0e5a5bd` 完全匹配，计 2 个 UTF-16 单元及 6 个 UTF-8 字节。PID 33632 正常退出 0。独立工作树 `build/ime-qa/run-abed4028b5394c0bb488ae958b0c89d0/verification.json` 的 SHA-256 为 `1d46a8c5135e0fbb120f46f30b2ab3173cecbb347b12fc6756503615f45bfe75`，同目录 `guest.log` 为 `a59b6dfc1c840095f5e96b937f8ec5e3eb787dfcd44a4ded35edd6f32465fbb6`。本轮确认 Windows 候选更新事件与提交字节，候选窗绘制位置和 UIKit 应用内标记文本仍待验证。未修改生产输入桥，诊断助手和测试材料留在本机。Win11 QA 虚拟机保持 Off。[Windows IME 组合消息](https://learn.microsoft.com/windows/win32/intl/processing-the-wm-ime-composition-message)

## 2026-12-19 11:10:32 UTC+08:00 合入当前本机的微软拼音验收

合入 203a751。复核本机真实窗口、微软拼音的预编辑、候选更新及原版 UIKit 一次中文编辑回调。测试文本的六个 UTF-8 字节匹配，宿主正常退出，语言与键盘布局配置前后一致。状态表持续跟踪候选窗位置、应用内标记文本和触摸输入。

## 2026-12-19 11:16:30 UTC+08:00 将原版启动检查接入统一 SystemBoot 入口

SystemBoot 可选用 BootSysroot 执行原版 launchd 的早期启动检查。复用现有固件标识和事件顺序检查，在每次报告目录创建独立 /var，禁用来宾网络并保留原始输出。boot.json 分别记录实际执行文件摘要、检查点、宿主退出、预算和超时。无固件参数的 SystemBoot 保留原有定向夹具。

在本机 Windows 10 x64 的隔离工作树运行正常入口，五项受控用例和原版 24C69 启动检查均通过。原版启动报告标记早期检查点成功，宿主按指令预算退出 125。总报告 build/int-original-boot-runner-d2aa1f5abe954459850a355f7187ec55/build/test-results/deb841dc-90de-4bbf-bcce-406ff6012e5b/results.json 的 SHA-256 为 cbcd02f3b5a575ae0ad7cb565da2665374a753024022fb7b9b4046ebb4e22f68，original-boot/boot.json 为 ab5dca2d5b9e5274cf404d612fbb22829e2c123efde179bb4c2e6ba04693b268。另确认缺少固件的调用返回 2，报告不记录运行或检查点成功。上一轮替换权限改动后，Windows ARM64 的翻译宿主和实验原生宿主已在本机交叉链接并核对 PE 0xaa64。

## 2026-12-19 11:15:15 UTC+08:00 · 成组启动复用 WSM 目录并单独撤销剪贴板服务

安装库的 `run-pasteboard-group` 使用同一 `managed.rs --catalog` 监督器处理 2–16 个原版应用的已保存授权。当前安装版本须各自选择「独立进程」。启动器为每个版本生成独立名称、WSM 客户端授权和 worker 数据目录，宿主将 Pasteboard.framework 的查找与既有 pasted worker 的登记映射到该版本的同一个私有名称。NSXPC 单持有者检查和原服务协议仍负责来宾数据隔离。协调器不从外部环境接受 WSM 会话凭据。

目录支持可信启动器通过私有标准输入撤销一个名字。WSM 回收该名字和在途权利，停止对应 worker，其他服务继续运行。客户端退出、当前版本变更或保存的授权撤销时，启动器撤销相应服务。原位更新后重新授权也不会恢复旧版本的入口。目录模式与普通私有会话均按需启动，目录内的应用和 worker 禁网。组内单个应用启动失败时只撤销该应用的服务。Ctrl+C 由组启动器接收，通过 Win32 窗口关闭流程给应用保存时间，再关闭目录和存活的服务进程。

Windows 10 x64 重链默认宿主及 WSM，七项 Rust 定向通过。复用原版 Foundation 的 `tests/named_session.py --catalog`，初始未授权查询和撤销后的旧授权查询均返回 113，另一服务使用同一 worker 返回真实请求。传统单服务 `tests/pasted.py --isolated` 已复测 Unicode 和 192/256 KiB。安装库版本、目录响应校验、单应用启动失败、主动取消及现有启动器定向回归通过。另在独立 Win32 桌面核对真实窗口收到 WM_CLOSE 后正常退出，取消也回收了无窗口的测试宿主。

Windows 10 x64、Unicorn、原版 24C69 固件提取目录。FileManager 1.3.3 (27) 和 OpenNotes 0.1.0 prototype.36 的请求通过同一个 Windows 目录进程 24684。FileManager 的应用和 worker PID 为 33176/17540，WSM 任务为 100/101。OpenNotes 对应 PID 34632/8836，WSM 任务为 102/103。原版客户端分别查找、登记并通过真实 Foundation XPC 读写自己的通用剪贴板。使用保存授权的同一入口撤销 FileManager 后，其 worker 在两个应用仍运行时退出，重新启动该组返回 125，未创建新目录。随后强退 FileManager 返回 23。OpenNotes 在原 worker 上继续收到 912 字节和 196 字节回复，保存准确的 `independent OpenNotes body restored`，原有笔记也保持准确。FileManager 先前写回的文本独立核对为 `copied text from isolated FileManager restored`。完成后目录和两个应用的相关五个进程句柄全部退出。

实测报告位于独立工作树 `build/real-catalog/fa0bc55c48e04f7891b6d8193c37e6e0/verification.json`，SHA-256 为 `349e1985c7dd85bd0153f900287ca318d89833c82d3b3910ffefad361ae4a7e1`。本轮覆盖一个目录监督器承载多项已授权私有服务。共享同一个原版服务进程、跨 Windows 用户隔离和 ARM64 仍待验收。

## 2026-12-19 11:23:19 UTC+08:00 合入按版本授权的 WSM 受管应用目录

合入 8b5211b。Windows 10 x64 主线重链宿主，配套 WSM 桥通过两个 Foundation 服务的定向实跑。撤销服务后，原已授权查找被拒绝，另一项服务的原 worker 继续回复。build/int-shared-catalog-merge/catalog-qa.log SHA-256 为 9696aabe94005c3b8125431af0777a1f8d09de601c2dda8cdfff4dee1b127c4d。四项剪贴板授权与组退出定向回归通过。

复核本机双原版实测。FileManager 和 OpenNotes 使用同一个目录监督器，各自持有不同的 WSM 客户端任务和服务进程。撤销 FileManager 的授权后，它的 worker 回收，旧授权再次启动被拒。OpenNotes 的原 worker 继续返回实际 XPC 回复，正文保存与重读通过。双原版报告 SHA-256 为 349e1985c7dd85bd0153f900287ca318d89833c82d3b3910ffefad361ae4a7e1。共享同一份原版服务状态、跨 Windows 用户访问控制和 ARM64 仍待验证。

## 2026-12-19 11:08:32 UTC+08:00 · 核对原版 Aidoku 翻译与装页的重复工作

以原版 Aidoku 的现有 Windows 窗口基准，补充同一完整翻译块键重复生成、全缓存刷新和共享缓存物理页初始装入的诊断。启动 12,360 个样本中只有 31 个完整键重复，点击后至合成的 4,232 个样本无完整键重复。物理段映射和首次写入启动约 102 毫秒、交互约 26 毫秒。应用画面及正常退出通过。保留运行及摘要于 docs/PERFORMANCE.md，转向首次翻译与高频跨块分派。

## 2026-12-19 11:19:41 UTC+08:00 · 验证普通 A64 返回的跨块尾跳

验证 x64 宿主可让普通 `RET` 直接查询既有跳转缓存并尾跳，动态状态和未命中仍由原助手处理，带认证返回仍采用原分派。标准 Unicorn 构建和六项定向检查通过。原版 Aidoku 排他四轮设置页 RGB 完全一致且正常退出，抬手至提交中位数从 10.975 秒增至 11.013 秒，首帧差值随顺序反转。撤回候选，保留原始记录和实验差异的校验值于 docs/PERFORMANCE.md。

## 2026-12-19 11:25:40 UTC+08:00 合入 Aidoku 翻译重复与普通返回实验

复核并合入 ef98cd7 的实验记录。点击阶段抽样 4232 个完整翻译块键无重复，普通 RET 候选组合四轮的点击中位数为基线 10.975 秒、候选 11.013 秒。首帧结果随运行顺序反转。合入诊断和测量记录，运行时仍使用原有分派。

## 2026-12-19 11:22:46 UTC+08:00 · 将微软拼音候选窗定位到 UIKit 插入点

复用 ioswine 键盘桥的第一响应者定位和 EditProbe 的公开 UITextInput 几何入口。处于编辑状态且具有有效插入点时，从 `selectedTextRange` 与 `caretRectForPosition:` 读取 UIKit 的实际坐标，经视图、窗口和屏幕坐标转换后，与同一次绘制提交配对。Win32 用真实的绘图视口换算客户区像素，包含缩放和留白。宿主仅在拥有前台焦点时对本窗口的 IME 上下文设置位置，分别记录成功写入的覆盖项，失焦或无有效几何时恢复此前设置。Windows 继续通过既有 `WM_IME_CHAR` 路径提交文本。[UIKit 插入点几何](https://developer.apple.com/documentation/uikit/uitextinput/caretrect%28for%3A%29) · [Windows 组合窗位置](https://learn.microsoft.com/windows/win32/api/imm/ns-imm-compositionform)

在 Windows 10 22H2 x64 本机 150% DPI 与原版 24C69 环境，先后观察 EditProbe 两种尺寸下的系统微软拼音。原视口 540×1170，插入点在客户区 (46,448)–(50,488)，预编辑从约 (45,488) 开始，候选条紧接其下。缩窗后视口在客户区从 (103,0) 开始、宽高 478×1036，插入点移至 (144,397)–(147,432)，实际预编辑移至 (144,432)，候选条同样随之移动。两幅截图都显示 `ni'hao` 和第一候选“你好”。实际微软拼音采用系统组合窗的位置，本次未设置候选表覆盖。空格仅触发一次 UIKit 编辑，中文的六个 UTF-8 字节精确匹配。另分别验证 Windows 失焦及 同一 Win32 前台窗口内 UIKit 退出编辑后的恢复，宿主均退出 0。原版 EditProbe 的 `Lifecycle.test_window_typing` 通过。ARM64 翻译宿主交叉链接且 PE 0xaa64 校验通过，真机运行待验证。语言及键盘布局配置前后一致，UIKit 应用内标记文本留作后续工作。

独立工作树的本机证据位于 `build/ime-qa/caret-ebd6fa429f36483a94a576e227937d7f/`，`verification.json` SHA-256 为 `a532775f545064e2bc0b8e98a198df590fad6ce1b4508454eb0e4f40a651a267`，两个候选截图分别为 `33135037e49aa441408fecb5dd8eeb3536546a00f063be3c61d065d9cf08e971` 与 `5af907cd582366932814391d5f622fc6b44d483a8f81a34f702b9ed1ce0069ee`。同一前台窗口内无插入点的回退报告 `build/ime-qa/fallback-0df9c769b5984810a34cbdf112d3a9c3/verification.json` SHA-256 为 `38015f0aef819496559ee9d37d264a69240f43f7c7135d44beea760dc663c948`。

## 2026-12-19 11:28:43 UTC+08:00 合入 UIKit 插入点与 Windows 拼音候选窗

合入 4f75626 的本机真实微软拼音验收。主线整合时让当前帧在每次备用提交前重新附送同一插入点，避免前一个已拒绝的图层请求消耗几何。Windows 10 x64 重新链接宿主和 UIKit 客体桥，使用新产物通过 EditProbe 键盘及保留图层定向回归，日志 build/int-ime-catalog-merge/lifecycle.log SHA-256 为 a461095887324c210695ebcbeda6eabdc65bf6f12db532ea4af13bd0b2c439bf。未注入图层拒绝，也未重复占用前台输入。Windows 11 虚拟机历史证据保留，当前验收使用本机物理 Windows 10 x64。

## 2026-12-19 11:35:24 UTC+08:00 配置 System Mode 会话进程预算

原版 24C69 的 xpcproxy 批量启动频繁撞上原有的八个子进程限额。引入主机端 --boot-process-limit 和测试入口 -BootProcessLimit。默认仍为含 PID 1 的 9，显式范围为 2–64。Windows Job 执行预算减一后的并发上限，既有父子进程身份映射传递同一上限，客体通过 kern.maxproc 读回。父进程等待表饱和时额外打印实际数量。

Windows 10 x64 构建通过。默认及显式 2、3 上限的嵌套夹具通过，在 2 时实际 Job 返回 EAGAIN，在 3 时原客体孙进程的 PID 3、PPID 2 落盘。普通启动、身份和保留 WSM bootstrap 的 exec 回归均通过，CLI 另验证四种错误输入。首次 WSM 回归用了旧版夹具，只找到两次 adopt。换用上一轮已核对的现行夹具后完整的四次 adopt 检查通过。build/int-boot-process-budget/boot-abi.log SHA-256 为 9aa293219e4247538029df54f13b960f3bb02c93f4ea6924ae13e76c29e28801。

原版 24C69 以 16 个进程预算、禁网、单独 /var 和 15 亿指令重跑，41 个早期检查点通过，未触发外层超时。日志显示 15 个子进程记录占满，仍遇到附加启动属性和进程类型限制，宿主以 125 结束。实际报告在 build/int-boot-process-budget/24C69-16-49ba11dea6dc4a1c8d93753391ef7c60/boot.json，原始启动日志 SHA-256 为 80db9443152a2bb033722e3ed2e581bbbcc3e42fdcbfcab4e2fd7784d0aa5a41。原版常驻服务和 SpringBoard 仍待运行验收。ARM64 这一改动未在真机运行。

## 2026-12-19 11:38:00 UTC+08:00 · 本机独立窗口站验收 UIKit 剪贴板与失焦取消

基于 `e71a6ae` 宿主，复用 `tests/clipboard.cpp --isolated-logon` 的新登录会话、窗口站和现有 EditProbe 夹具，在 Windows 10 22H2 x64 本机以原版 iOS 27.3（24C69）UIKit 跑通 ASCII、中文及表情的 Ctrl+V/Ctrl+C 和真实 Win32 `CF_UNICODETEXT` 往返。诊断宿主仅在不可见私有站用测试线程的活动窗口替代系统前台判定，并允许暂停客体输入出队。Ctrl+X 入队后切换到另一个实际 Win32 窗口，再回到原窗口才放行，日志确认原窗口已活动、焦点代次已失效。剪贴板所有者、内容和版本不变，新的 Ctrl+C 读回客体原文本。真正选中 UIKit 安全文本字段后 Ctrl+C 同样保留预置剪贴板和版本。原版应用正常退出，既有独立窗口站 C++ 转换和往返定向回归也通过。

物理交互站原剪贴板已有八种格式，Windows 剪贴板历史也已启用。本轮仅统计格式数，没有读取内容或写入，不需要恢复，也未调整系统设置。Windows 10 物理前台键盘及系统前台判定待验。本轮仅记录验收。独立工作树 `build/clipboard-qa/run-cccf3fcc9ec5412ba70563c1f6f31b6b/verification.json` SHA-256 为 `cea4f048e24d587184b39197ee4b5e0ca570eb1712d679fca3457b4725a6d62a`，同目录来宾日志 `guest.out` 为 `1ffe28e4628414c786556f499710da801d88577d413a1ee34fe51185a05d3898`，宿主跟踪 `guest.trace` 为 `e4936f60be1a69ed39381eee81e4c35fccae0ababa0cfb9bbad8ec99d666032d`。

## 2026-12-19 11:39:31 UTC+08:00 合入本机私有窗口站剪贴板证据

核对 13bde04 的原版 EditProbe 报告和 SHA-256 cea4f048e24d587184b39197ee4b5e0ca570eb1712d679fca3457b4725a6d62a。真实剪贴板完成两种文本往返。测试线程的真实焦点在两个 Win32 窗口间切换，已排队的 Ctrl+X 被取消，安全字段的 Ctrl+C 保留剪贴板序号。原版客体退出 0。诊断宿主使用私有窗口站的线程活动窗判断，物理前台资格仍待实测。仅合入证据和实施状态。

## 2026-12-19 11:44:09 UTC+08:00 支持原版 dyld 更新客体映像信息

原版 24C69 的 dyld 曾对 PID 1 和各个子进程发出 PROC_INFO_CALL_SET_DYLD_IMAGES 并收到 ENOTSUP。现复用已解析的加载器映像信息，允许本客体 PID 在已有映像表的基础上更新一次，随后由 TASK_DYLD_INFO 返回最新范围。拒绝跨 PID、空地址、地址求和溢出及重复更新。登记只保存来宾地址与长度。复用 XNU 的状态规则和已有 iDroid/MIG 夹具，新的进程映像按现有初始化路径重置该状态。[XNU proc_info](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/proc_info.c) · [XNU task_set_dyld_info](https://github.com/apple-oss-distributions/xnu/blob/main/osfmk/kern/task.c)

Windows 10 x64 的三个定向 dyld 夹具通过，保留 TASK_DYLD_INFO 旧布局和任务名字端口原有权限。日志 build/int-dyld-registration/dyld-abi.log SHA-256 为 bcebc09df9a8784e3eaa3f1f94c7e28fd71a6b94dd14098e5a54774f7d9d9538。原版 24C69 的 PID 1、fsck 和 mount 读到登记成功。禁网与独立 /var 下，16 进程、15 亿指令预算完成全部 42 个检查点，运行码 125，外层未超时。build/int-dyld-registration/24C69-ad815a3aa3334aa6b6c60e91b77dcf5b/boot.json 的 SHA-256 为 fea486a581a3603921a12a862ac185276f4669c4e98bb04079b712eef2c15e55，原始启动日志摘要为 95aeb6c4ffa67fd0bdc26a336f32ca2ecb5ea1577b7a2d7df5af2e83a849e6da。原版常驻服务与图形会话仍待运行。ARM64 翻译宿主交叉链接并核对 PE 0xaa64，未上真机。

## 2026-12-19 11:42:04 UTC+08:00 · 对照 x64 栈成对读取的共享 TLB 查询

根据原版 Aidoku 设置页的客体指令样本，试验为对齐的普通标量栈 LDP 共用一次 TLB 查询，保留两次独立读取和逐次检查的慢路径。标准 Unicorn x64 构建通过。直接探针验证对齐、跨 16 KiB 页、次读拒绝后保持两个目标寄存器和 SP，以及原有读取钩子的次序。候选另通过六项现有运行时回归。四轮原版设置页像素一致且正常退出，抬手至提交中位数从 10.945 秒降至 10.593 秒，首帧中位数由 12.736 秒增至 12.956 秒，两种顺序的设置页峰值提交量分别减少 11.2 MiB 和 8.7 MiB。实验源码归档在独立构建目录，运行时不引入开关。记录逐轮结果、校验值及下一步宿主和客体时间关联方案于 docs/PERFORMANCE.md。

## 2026-12-19 11:44:39 UTC+08:00 合入 Aidoku 栈成对读取性能记录

核对 15f0c86 的四轮原版对照和完整 RGB。候选的设置页点击至提交中位数从 10.945 秒降至 10.593 秒，峰值提交少 8.7–11.2 MiB。首帧中位数增加 220 毫秒，两组对照方向相反。主线合入原始测量和可重建候选的记录，日常用户性能门槛仍待验收。

## 2026-12-19 11:41:53 UTC+08:00 · 固定原版 trustd 消息的调用者审计身份

原版 trustd 依据连接的 audit token 建立 SecurityClient 和访问组。把原版 worker 的 w00t 握手和评估请求加入来宾 Mach 队列时，现立即记录受信桥交付的调用者 PID。副本沿队列留到接收时，后续任何通道身份更新都不会改变已入队消息的审计尾部。独立 worker 的传输凭据、证书验证、允许操作和回复路径沿用现状。[Apple trustd 连接处理](https://github.com/apple-oss-distributions/Security/blob/Security-61901.120.67/trust/trustd/trustd.c#L588)

Windows 10 x64、PowerShell 7。修补现有 trust_ports 测试客体以满足当前页映射接口，定向验证握手和请求入队后切换通道来源时，原始 UID、GID、PID 和代数保留。原版 24C69 的 PublicTrust 并发用例和缺中间证书离线用例通过，核对握手和评估的审计 PID 与实际 Windows 客户端一致，并沿用原版有效链、错误名称和缺中间证书结果。共享同一个原版 daemon、独立来源撤销及真实 IPA 双客户端仍待验证。

## 2026-12-19 11:46:48 UTC+08:00 合入原版 trustd 的审计身份快照

合入 c1b564b，主线重新链接本机 Windows 10 x64 宿主。握手与请求进入 Mach 队列时保存已绑定的客户端 PID，避免后续通道身份变化影响已排队的审计尾部。现有 Mach 夹具、原版 24C69 离线并发评估和缺中间证书检查均通过。build/int-trust-audit-merge/trust-ports.log SHA-256 为 061e448c2d176668ae326d63c6249b47a04d72f43cbe5598518a23e8203afa8f，public-trust.log 为 84344fca52fa55be30b7ed0e2743a5b27a9dfa545365538268f9b4549a1b258d。受信共享原版 worker 与按客户端撤销仍待集成。

## 2026-12-19 11:47:00 UTC+08:00 · 验收本机资源管理器拖入应用私有 Inbox

在 Windows 10 22H2 x64 本机以主线 `8bab106` 链接生产宿主，复用原版 iOS 27.3（24C69）和固定的上游 DocumentPickerProbe。先通过 `WindowPicker.test_drop`，覆盖私有桌面的原生 Shell 数据对象、仅复制及整组拒绝目录。实际桌面验收使用专用临时安装和资源管理器窗口，在空闲输入会话内由 Windows UI Automation 核对临时文件和两端窗口，通过系统鼠标输入队列将 `拖入 文档.txt` 从 Explorer PID 31392 拖入 UIKit 窗口 PID 33460。生产窗口确认文件已复制。

`/Data/Documents/Inbox/r06b0311a5ed6b5ef/拖入 文档.txt` 保留文件名和 53 个原始字节。临时源文件继续只读，副本可编辑并与源文件独立。文件选择器的 `tmp/Inbox` 未建立，旁边的独立临时数据目录也未产生副本。关闭并以 PID 3304 重新启动同一安装后，Inbox 副本仍在且字节一致，两次宿主退出均为 0。没有操作用户文件或剪贴板。本轮范围是系统文件入站复制，UIKit 放置及自动打开回调、应用拖出和 Windows ARM64 仍待验收。

独立工作树报告 `build/qa-explorer/run-feb406fe8f364d7fa48cc31ac77dc651/verification.json` 的 SHA-256 为 `8c516d237d5dcd2a68784aced83c45e4b5ba2f8a26aa1f8bc33b51f99c4c88ab`。同目录的鼠标及窗口证据 `gesture.out` SHA-256 为 `9572ded50b56ae6c878c58ce180bae2838ccd70fca7714663c55968e5fe5f17c`。

## 2026-12-19 11:48:02 UTC+08:00 合入真实 Explorer 的应用拖放验收

核对 b1c93cb 的 Windows 10 本机数据。真实 Explorer 将 Unicode 名称、53 字节的文件拖向原版 UIKit 测试窗口，生产宿主确认复制到 Documents/Inbox。副本字节一致且可写，原件只读状态及另一应用容器保留。两个进程均退出 0，第二个进程打开同一份应用数据时副本仍在。报告 SHA-256 为 8c516d237d5dcd2a68784aced83c45e4b5ba2f8a26aa1f8bc33b51f99c4c88ab。证据覆盖入站复制，UIKit 放置回调、自动打开和拖出分别待验收。

## 2026-12-19 12:01:03 UTC+08:00 将客体子进程的显式退出原因交给父进程

新增 System Mode 的 PROC_PIDEXITREASONBASICINFO 与 PROC_PIDEXITREASONINFO。现有 abort_with_payload 路径将原因、用户标志和有界 KCDATA 记录存到父端只读的子进程映射。父进程只查询自己的子进程，待子进程实际退出后才取记录，原有回收动作同时释放记录。没有登记原因时返回 ENOENT，回收后返回 ESRCH。[XNU 退出查询](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/proc_info.c) · [XNU 退出原因封装](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/kern_sig.c) · [KCDATA ABI](https://github.com/apple-oss-distributions/xnu/blob/main/osfmk/kern/kcdata.h)

Windows 10 x64 主线构建通过。现有启动夹具验证基本与完整布局、受限父子访问、短缓冲区、原始描述和含零字节的二进制载荷、关键退出/等待及回收后的拒绝。普通启动与 WSM bootstrap 跨 exec 回归通过。build/int-exit-reason/boot-abi.log 的 SHA-256 为 dd94aa21821bb44ee4d507735a374211a807551870aba61b26dcc3f6417bbe5e。原版 24C69 使用禁网独立数据卷通过 42 个早期启动检查点，114 次可辨认的退出原因查询返回 ENOENT，符合相关子进程没有提交显式原因。本次没有原版子进程携带可读的 abort 记录。运行仍结束于指令预算，报告 build/int-exit-reason/24C69-88480d45011f4015879ec8f1e4a9a096/boot.json SHA-256 为 756f66ad69bd03a27960f96f17d1db41270ac44bee8e0c0e3e9a309414a1614b，原始日志为 f3415c0b630623fa70bd4dfc742be62328e2f04ba44b7396df5a564cf373a28c。原版常驻服务和 ARM64 真机仍待运行。

## 2026-12-19 11:56:19 UTC+08:00 · 将 Aidoku 的宿主采样关联到同轮客体代码

将已有 Windows 线程采样和 Unicorn 的逐指令恢复偏移组合，用诊断版记录同一轮已发布的宿主块范围及可验证的辅助调用点。先用 Hello 检查导出文件，修正首次增量链接混用旧 desktop 对象造成的窗口创建失败，再从同一提交重编。追加采样只完成一次真实原版 Aidoku 设置页，像素一致并正常退出。抬手至合成共 2,791 个宿主样本，981 个落在生成代码，337 个落在块查找，其中 271 个定位到客体调用点。生成代码有 230 个客体整数寄存器槽访问，其中 184 个写回。优先对照 TCG 在访存及辅助调用前的寄存器同步，保留可观察状态与故障恢复边界。插桩时长单列，诊断修改归档到独立构建目录，本次只提交记录。

## 2026-12-19 12:01:41 UTC+08:00 合入原版 Aidoku 的同轮宿主与客体采样

核对 86e256f。2791 个抬手至合成的宿主 PC 样本有 981 个直接匹配本轮客体翻译块，337 个块查找样本中的 271 个可关联已验证调用点。生成代码的 230 个客体整数寄存器访问中有 184 个写回，其中 136 个落在块中。已有数据优先支持核对 TCG 状态同步和预算检查的实际生成代码。诊断版只用于归因，时间不能直接作为日常启动和交互成绩。

## 2026-12-19 12:02:45 UTC+08:00 记录共享原版 trustd 与真实 IPA 的证据

复核实验分支 83de38d 的同一原版 24C69 trustd。两个独立 PublicTrust 客体分别走 WSM 任务 101、102，工作端是任务 100。强退任务 101 对应的应用后，任务 102 仍完成另一轮原版评价。两个客户端离开后原版工作端退出 0。共享报告 SHA-256 为 20ffb451baeced0d4d8e3ba0dc4368b432cf5b54605e6d09e40dfc28f334466b。

复核 c4308ee 的原版 Downloader 1.1.0 (2) 本机记录。现有私有 trustd 的实际评估三次拒绝测试证书，收到三个 ClientHello，TLS 完成数为零，原版应用正常退出并保存证书错误。报告 SHA-256 为 0ed9c98da25f9c45ad863770a0c0642fee747a53272d2946a886378b37247c7e。原版 UTM Remote 在此前的私有模式实测中已触发 Basic X.509。主线登记这两类证据，真实 IPA 共用生产实例与按客户端授权撤销待实现。

## 2026-12-19 12:05:00 UTC+08:00 · 支持文件复制回退所需的 Darwin 扩展 stat

原版 Aidoku 的备份导入进入 Foundation 文件复制，克隆回退后的 `lstat64_extended` 返回 ENOSYS。将 ARM64 的 `stat64_extended`、`lstat64_extended`、`fstat64_extended` 接到现有文件元数据和路径策略。请求扩展安全信息时，按 XNU 的无 Darwin filesec 分支写回 64 位零长度。保留现有路径、描述符、只读挂载和重解析点规则，NT ACL 仍由宿主执行。[XNU 的扩展 stat 实现](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/vfs/vfs_syscalls.c)

在 Windows 10 22H2 x64 重链 Unicorn 宿主并编译原有 `filepolicy` Mach-O。旧宿主在第一个新扩展调用断言退出 36，新宿主退出 0。覆盖三个入口、元数据一致、大小回写、无缓冲区时不访问大小指针、EFAULT、ENOENT、路径越界拒绝和无效描述符。验证日志 `build/stat-qa/filepolicy.log` 的 SHA-256 为 `ad30d49053934176cacf45b3544fa67b947babf4ae4fcbb1e950b75da5f20ddc`。未运行 ARM64 Windows。

## 2026-12-19 12:06:16 UTC+08:00 合入 Foundation 文件复制需要的扩展 stat64

复核并合入 d2806cb。三个 Darwin 扩展入口沿用现有客体元数据与路径校验，遇到没有 Darwin filesec 的客体挂载时写回零长度。Windows 10 x64 的更新版 filepolicy 夹具在原宿主复现 ENOSYS，在候选宿主通过元数据、缓冲区和越界拒绝。原版 Aidoku 的完整备份导入由下一轮应用实测确认。

## 2026-12-19 12:12:00 UTC+08:00 让原版 launchd 读取当前进程 BSD 摘要

实现当前进程的 PROC_PIDT_SHORTBSDINFO、PROC_PIDTBSDINFO 和 PROC_PIDT_BSDINFOWITHUNIQID。按照 Darwin ARM64 的布局返回实际客体 PID、父 PID、凭据、进程组、映像名和与宿主进程同寿命的启动时间。启动私有描述符携带父进程实际唯一标识和执行代数。客体用同一宿主进程替换映像时保留唯一标识，继续更新用于审计身份的映像代数。现有其他 PID 查询仍受原权限约束。[XNU BSD 布局](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/sys/proc_info.h) · [XNU 私有布局](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/sys/proc_info_private.h) · [XNU 查询语义](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/proc_info.c) · [宿主启动时间](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getprocesstimes)

Windows 10 22H2 x64 完成构建。普通 execve、子进程嵌套启动及 WSM bootstrap 跨 exec 三项定向测试通过，扩展 stat64 文件策略夹具通过。证据 build/int-proc-bsd-info/abi.log SHA-256 为 a3fb75b4665dd99de786985a274d3b228f0c7ba8f6dae36a6be0cb991d511592。原版 iOS 27.3 24C69 在禁网、独立数据卷启动中通过 42 个检查点，PID 1 有 27 次短摘要查询返回 64 字节，1 次含唯一标识摘要查询返回 192 字节。运行在指令预算退出 125，未到 SpringBoard 图形会话。build/int-proc-bsd-info/24C69-98527adca77341618cdbf94044a332f7/boot.json SHA-256 为 e40e7f317f42611dc88a928f467df37b5d1ac2b1b7471f38c4ccf610f35b0924，原始日志为 055f2b57ac61d0f5425f8beeb8272342abb940b60b2b272ad3105443f867ae32。ARM64 真机待验证。

## 2026-12-19 12:15:20 UTC+08:00 · 准确报告客体卷的扩展属性能力

扩展 stat 生效后，原版 Foundation 打开了 Aidoku 的 Inbox 文件及备份目标，但复制在 `flistxattr` 返回 ENOSYS 时中止。Apple copyfile 将 ENOTSUP 当作源或目标文件系统没有扩展属性能力，从而继续复制文件内容。客体 `flistxattr` 现在验证进程自己的描述符和 XNU 规定的无效选项，对现有文件返回 ENOTSUP，保持 EBADF 与非 vnode 的 EINVAL。宿主文件属性和 NT 流仍在客体 VFS 之外。[XNU 的 flistxattr](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/vfs/vfs_syscalls.c) · [Apple copyfile 的读取回退](https://github.com/apple-oss-distributions/copyfile/blob/main/copyfile.c)

Windows 10 x64 的原有 `filepolicy` 扩展测试覆盖两个缓冲区形态、无缓冲区写入、无权选项、kqueue 和已关闭描述符。仅有扩展 stat 的宿主退出 54，含此能力报告的应用集成宿主退出 0。`build/doc-open/xattr-filepolicy.log` 的 SHA-256 为 `be215ad91229343a35457e8a649dca5417ace4d5390599552cc5f8c459510557`。

## 2026-12-19 12:14:25 UTC+08:00 · 对照 Unicorn 条件停止前的寄存器写回

复用同轮宿主指令样本，184 个客体整数寄存器写回样本中 156 个紧邻停止字检查。按 TCG 活性信息试验正常路径保留寄存器、只在真正退出时补写。两次加载的正常路径从五次写回减到三次，生成块大小一致。读钩子、停止后仍可见的加载值、次读保护拒绝和六项现有回归通过。真实原版 Aidoku 排他四轮画面逐像素一致且正常关闭，点击至提交中位数从 10.752 秒增至 12.847 秒，两个顺序均变慢。撤回候选，保留原始记录、补丁和定向差分校验值于 docs/PERFORMANCE.md。

## 2026-12-19 12:21:26 UTC+08:00 让原版 PID 1 向启动会话发布系统版本

按 XNU 的限制添加 kern.osproductversion 和 kern.osreleasetype。使用现有客体 PID 映射中的独立固定大小槽，名称可通过 sysctlnametomib 解析。同一启动会话中的客体进程读到同一值，唯一的写入方为 PID 1。缓冲区访问失败不提交值，发布非空值后禁止覆盖。值由启动的原版 launchd 提供。[XNU 字符串发布规则](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/kern_sysctl.c) · [发行类型长度](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/sys/sysctl.h)

Windows 10 22H2 x64 宿主构建成功。现有三项子进程回归通过，覆盖首次获取、无效指针和长输入、按名发布、数字 OID 读取、跨层级读取及拒绝重复写入和非 PID 1 写入。包含 flistxattr 的 filepolicy 回归也通过。build/int-boot-versions/abi.log SHA-256 为 48a9afa454fea1dc50c0a5aa6e39525e6acab1c166f795521af5b20b4e64420c。原版 24C69 在禁网隔离数据卷成功执行两项发布，42 个早期检查点通过。kern.osversion 仍返回 ENOENT，指令预算退出 125，SpringBoard 尚未运行。build/int-boot-versions/24C69-6992b3a0e748428fad6444e7f78f1642/boot.json SHA-256 为 59fa3ddb1564a8daca0edaafbd891531a89b733c1e391ffa4a60692b120f2c8b，原始日志为 1c339c8c45317d4cbfa8f917dbbe0b2022ac95e458930ba5318f2a00d0f9a1f0。ARM64 实机待验证。

## 2026-12-19 12:18:48 UTC+08:00 · 将 Explorer 投递的声明文档交给原版 UIKit

沿用 Win32 OLE 复制和客体文件选择器的路径校验。复制提交后，输入队列一次性交付本安装的 `/Data/Documents/Inbox` 路径。Windows 核对目标仍可见、启用，且手势的前台窗口没有换到另一窗口。客体核对目标是当前活动窗口，并依据 `CFBundleDocumentTypes`、UTType 和应用自己的导入、导出类型声明筛选。活动场景接收 UIKit 的入站 `UIOpenURLAction`，由 UIKit 生成上下文并调用原有场景委托。无场景委托及场景清单的应用才可进入 UIApplication 原有文档打开派发。未声明、投递失效或应用拒绝的文件仍可从自己的 Inbox 取得。[UIKit 的 URL 打开生命周期](https://developer.apple.com/documentation/Xcode/defining-a-custom-url-scheme-for-your-app)

Windows 10 22H2 x64 与原版 iOS 27.3（24C69）上，复用 SceneLifecycleProbe 构建的声明文档夹具通过真实资源管理器拖放，活动场景收到一个 `file:` URL，报告来源为空、复制语义及私有容器 24 字节精确读取。官方 Aidoku 0.9 (3) 通过同一入口导入 `桌面验收.aib`，截图显示原版 “Backup Imported”，`Documents/Backups`、Inbox 和只读源各 3701 字节相同。通过正式安装入口原位更新到 0.9 (4)，核对同一安装和数据路径、包内可执行文件与安装后逐字节一致、新 PID 与两次正常退出，应用备份和 Inbox 均保留。相同字节改为未声明的 DAT 后，仅看到私有 Inbox 副本，原版应用未导入。沿用 `WindowPicker.test_drop`、`WindowPicker.test_background` 和 `tests/input.cpp`。输入回归包括一次性交付、下一次显示请求撤销和既有文件、照片与剪贴板请求。[Aidoku 0.9 (3)](https://github.com/Aidoku/Aidoku/releases/tag/v0.9) · [Aidoku 0.9 (4)](https://github.com/Aidoku/Aidoku/releases/tag/v0.9-4)

正向报告 `build/doc-open/real-aidoku-f85f3ea3/verification.json` SHA-256 为 `82719f4c63252ddfae689b1f86103c8a1fb9fd3f249a1a840748241462bbc0ec`，同目录的 `imported.png` 为 `177ef53a33d6bad4306fe358cf4a7e9ccb963149bb22d3bde4118959e3743f42`。未声明类型报告 `build/doc-open/real-aidoku-control-22ba4d8a/verification.json` 为 `0c85698188a6a25f0ae3ba8b681f99a0a0274ccc3d26aaff3f3fdbd46c441e48`。场景夹具报告 `build/doc-open/real-scene-48b7a295/verification.json` 为 `d9d322098302c66690d6bf237bf746056ec4eed39923f27509191a63e807d05e`。另一个无场景清单的夹具将实际窗口绑定到 UIKit 已连接的场景，同样经资源管理器拖放，由原有 UIApplication 分派调用 `application:openURL:options:` 并精确读取 24 字节，较旧的 `handleOpenURL:` 未被调用，两次进程退出 0。传统委托报告 `build/doc-open/real-legacy-cb56027a/verification.json` 为 `244c8b73e737251819eb01a47a9a89fe0b919b5e01076df75c853d7df7dc894a`，选择器回归日志 `build/doc-open/window-picker.log` 为 `05fd68d79bd63477ed51dc2f480c64cd97395ff24c3406a3aa16827b7bc30196`。

精简固件尚缺 `lsd.mapdb`，系统 UTI 无法解析时停留在 Inbox。本次范围是文档 URL 打开，通用 UIKit 放置、应用拖出、备份恢复操作和 Windows ARM64 真机待验收。

## 2026-12-19 12:24:18 UTC+08:00 核对真实应用的信任请求边界与拖放整合

复核 Windows 10 x64 上的共享原版 trustd 试验。原版 24C69 工作进程保持离线，撤销一个仍存活的探针客户端后，已撤销的任务被拒，另一任务继续收到原版评估结果。Downloader 和 Aidoku 的四次实际 SSL 请求允许 Keychain 与网络取证，沿用各自的原版工作进程。临时 CA 未安装，四次均收到原版拒绝。生产共享与安装版本授权仍待接入。[共享撤销试验](https://github.com/A-BenLi06/iNT/commit/040c34729a4a2ccd5c50a10ebd94f475b7b52cf0) · [两款真实应用的私有通道证据](https://github.com/A-BenLi06/iNT/commit/2345206e0b6cff871c785c4b92eb636dff2d50b3)

在合入 Explorer 文档投递的 bb7e33d 上复核 x64 宿主、客体 UIKit 桥和输入单测。复用已有客体对象时发现它们早于 IME 桥接口，从当前源码重编 ioswine 的三个对象后链接通过。合并宿主的子孙进程及版本读取冒烟通过，build/int-drop-integrated/merge-smoke.log SHA-256 为 9567d0c854a2664e209551efbef7a3b79e5f97eca8a44ed7ad1d16c8b81b9c24。宿主 SHA-256 为 e6d32f9646eedf45b5c59415ee1c5b484482101b7c01d1608d056c7b2fdf8b27，UIKit 桥为 44d99072db261b9c3ff7c0f095a0aaa2d518f039a63afb79cca32936ae5b1541。纵向的真实拖放及原位更新沿用同一桌面改动在本机的原始报告。

## 2026-12-19 12:32:06 UTC+08:00 将客体进程的 Jetsam 优先级和活动状态交给 launchd

接通原版 launchd 使用的 memorystatus_control 命令 1 单 PID 查询。复用现有 System Mode 凭据、真实子进程表、装载的 Jetsam 优先级、启动挂起和共享脏状态。查询只对有特权的客体开放，目标限于自身及可由该客体等待的直接子进程。对启动会话中没有物理内存限额的任务返回 Darwin 无穷值。进程终止后保留可查询状态至回收。全会话枚举、优先级写入和内存限额继续等待对应资源模型。[XNU 布局](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/sys/kern_memorystatus.h) · [XNU 单 PID 查询与活动状态语义](https://github.com/apple-oss-distributions/xnu/blob/main/bsd/kern/kern_memorystatus.c)

Windows 10 22H2 x64 宿主构建成功。更新后的四项定向进程测试通过，验证 24 字节布局、PID 1 和子进程优先级、SIGCONT 前的挂起标志、短缓冲区和非法指针、移动凭据查询拒绝、活动状态跨 exec 变化以及回收后的 ESRCH。文件策略冒烟通过。build/int-memory-status/abi.log SHA-256 为 52d01096acf89bd3011b82fa539ec8a6a4593ccb1910a32f32514318daec4e83。

在原版 iOS 27.3 24C69 和禁网独立数据卷上，原版 launchd 至少 102 次成功读取单进程记录。xpcproxy 的记录有实际继承的优先级 210。固定 15 亿指令、16 进程预算下仍通过 42 个早期检查点，之后指令预算退出 125。SpringBoard 仍拒绝其附加启动属性，启动时的 50 MiB 高水位请求也尚无实现。build/int-memory-status/24C69-b72567705c1c45e09f8c62129f30b607/boot.json SHA-256 为 50d00aa01df8bb3dede98c24e846c57f62b3443f58c77bd944c4c089b5222da6，原始日志为 c927efa1ec9feaf79769b726af495e5e297fe0187bfe7885f2c2f29a887e92cc。

## 2026-12-19 12:30:59 UTC+08:00

为 WSM 受管目录增加通过启动器控制管道撤销单客户端的能力。目录的每个客户端端点单独跟踪已认证的传输和 Mach 任务。撤销关闭端点的后续认证，释放活跃客户端端口和未送达消息，再关闭传输以唤醒客户端。目录仍可独立撤销服务名称，其他授权客户端继续使用同一已登记工作进程。服务已收到的数据遵循各服务自己的生命周期。无效控制命令及控制管道关闭会清理目录。

Windows 10 x64 通过 8 项 WSM Rust 定向测试。新用例验证同一个真实 Mach 接收端口上的两个已授权任务、组外查找拒绝、撤销后的重连拒绝、撤销任务的消息回收及同一工作端继续接收存活任务的消息。原版 iOS 27.3 24C69 Foundation 命名连接回归也通过，两个独立客户端 PID 30060 和 36508 完成对同一工作进程 PID 35024 的实际应答，未授权查找返回 113，既有单服务撤销和另一个 worker 的持续通信正常。`build/catalog-client-revoke-foundation/catalog.log` SHA-256 `b89fa0612b5683364aa16ff26341d273b78b2d0310629438cf104da6d88e9ff5`。本次为共享文本剪贴板提供目录权限基础，实际 IPA 的共享验收另行执行。

## 2026-12-19 12:37:25 UTC+08:00 比较 System Mode 进程预算和真实启动阻塞

扩展原有原版启动探针，将已观察的有序检查点、启动策略拒绝、未支持扩展和子进程表饱和比例写入 boot.json。主机超时仍退出失败，同时保存已捕获的原始输出和能确认的前缀检查点。按完整诊断标记计数，避免在多个工作进程同时打印时把一条错误归到另一条进程线。

使用同一 Windows 10 22H2 x64 宿主、24C69 固件、15 亿指令预算、禁网和新数据目录比较 16 与 24 的进程上限。子进程表饱和记录从 235 次降至 196 次，两次均观察到 42 个早期检查点。24 进程下仍有 250 次进程类型拒绝、49 次调用者策略拒绝与 15 次额外属性拒绝，原版 SpringBoard 和 backboardd 未创建，宿主指令耗尽退出 125。现有进程预算继续可配置。继续推进时应优先解决服务策略和客体资源约束。

复用 16 进程原始日志验证有序回放，并模拟捕获不完整的主机超时，确认保存两个已命中的检查点和原始输出。本机报告 build/int-memory-status/24C69-limit24-d53e6e64c80e4b91b1d080230adad330/boot.json SHA-256 为 08c533bd379eea1e7e2f9c1036a69905a6fdc8618d171ceaeb0199e07f86d65b，原始日志为 0ac53103076b53e2baf37940d8860a19002cb0d8d1cd9168eb23e2d8c79c39ba。回放和模拟超时日志 SHA-256 分别为 0e58fff39cf2d93332369852db3f0cf08561767e5bda21a9c1d8e8d2e18bf297 与 63b2b608f9a2a38802dc7e2b0553b4e863729c6d0abaaf993b08b4aea2c0c52c。

## 2026-12-19 12:36:07 UTC+08:00 · 对照 Unicorn 宿主代码范围索引

以已有原版 Aidoku 的 595,973 个宿主范围对照按序追加的连续索引和原 GLib 树。真实范围回放的 2,979,865 次边界查询一致，删除、乱序重插、枚举及清空通过。标准 x64 库和六项定向回归通过。排他四轮原版 Aidoku 的画面一致且正常退出，设置页峰值提交量两种顺序分别降低 12.1 MiB 和 12.6 MiB，抬手至提交中位数从 10.867 秒增加至 11.351 秒。撤回候选，记录两种顺序的首帧、交互与内存结果及独立证据校验值于 docs/PERFORMANCE.md。

## 2026-12-19 12:39:16 UTC+08:00 · 验收本机开始菜单应用登记和独立任务栏按钮

工作树以 `879860d` 为基线，在 Windows 10 22H2 x64 上复用 `bb7e33d` 合并宿主与现有 Manager。将同一份经过发布摘要核对的 Calculator 1.1.1（3）安装到两个临时库。Manager 进程内通过现有 `LibraryClient.AddToStartMenu` 在临时 Programs 生成两枚快捷方式，原样复制到真实 Programs 下本轮独占的随机子目录。核对两份数据目录各自的 Win32 FileIdInfo、快捷方式 AppUserModelID、真实开始菜单目录登记和运行 HWND 上的安装属性，四处身份分别一致且两份安装互不相同。

Windows Shell 在真实桌面通过 `shell:AppsFolder` 对登记项执行 Open，分别启动 PID 28196 和 24872。Explorer 的 `MSTaskListWClass` 辅助功能提供者在只打开 A 时读回一个本轮可见按钮，同时打开 A、B 后分别在 (853,2114) 和 (910,2114) 读回独立的可见按钮，每组各一个窗口。两次正常退出，移除且仅移除本轮链接及空目录，保留既有条目、固定项和设置。截图取在宿主加载阶段，仅作为窗口存在证据。本轮实际启动入口为系统应用目录的登记项，直接点击开始菜单及同安装多窗口合组仍待验收。[Windows AppUserModelID](https://learn.microsoft.com/windows/win32/shell/appids)

独立工作树报告 `build/qa-start/run-1f427967/verification.json` SHA-256 为 `b8fa46b96d01e0d5fbdef867df498258d6c727a342d04e601191d4b73e280e82`，两项同时运行的原始任务栏输出 `after-AB-taskbar.txt` 为 `6dd7c58eb82bc84f914436d97f01d8b489514ed3ba1f7123db9ae37648a549ea`。

## 2026-12-19 12:45:22 UTC+08:00 · 验收本机任务栏合组和注册项唤回

在 Windows 10 22H2 x64 使用同一合并宿主和 Manager，新建两份独立安装并通过实际 `shell:AppsFolder` 打开。PID 26844 和 23312 都显示了原版 Calculator 数字区及键盘。将 A 最小化后按注册的 AppUserModelID 重新打开，复核仍为 PID 26844、HWND 14486246，窗口正常恢复。另通过现有不复用入口为 A 开第二个原版窗口 PID 36576，宿主回读的进程级 AUMID 与 A 的快捷方式一致。Explorer 任务栏的 MSAA 可见按钮显示 A 有 2 个运行窗口，B 有 1 个运行窗口。计数时排除同坐标的不可见子节点。三个进程都退出 0，临时 Programs 子目录及其两条登记均已清除。

对两份正常启动 HWND 都实际调用 `SHGetPropertyStoreForWindow` 并读取 `PKEY_AppUserModel_ID`。打开和读取均返回 S_OK，VARIANT 为 `VT_EMPTY`，符合宿主设置进程级身份的实现。真实开始菜单进入 `StartMenuExperienceHost` 的 AppsList，但测试未定位到唯一的临时目录。上述启动和唤回使用已登记的 AppsFolder 条目。[Windows 的进程级和窗口级 AUMID](https://learn.microsoft.com/windows/win32/shell/appids)

报告 `build/qa-start/run-763752b9/verified-observations.json` SHA-256 为 `5bceabb74935f5a2f26c2f2aa1c5bc839a984ea9ad03ef695389e8e6bc6d0bcb`，实际任务栏读回 `after-A2B-taskbar.txt` SHA-256 为 `8aceb6a4efa5530d2759b3c25bc4d9f41a40c2cf2b9f2b195bd758de567c64ed`。截图 `A.png` 的 SHA-256 为 `8cbab165c8a3f5b82afaf5c63c1d2a67d3ae7fe8b5594d9ec5d03189036ae867`。验收脚本最后的退出数断言仍预期两个宿主，原始记录保留了三个零退出码，核对后另存报告。

## 2026-12-19 12:50:27 UTC+08:00

新增 `run-pasteboard-group --share-text-version APP=VERSION`，为明确指定的两个当前安装版本启用一个临时的共享普通文本剪贴板。两份安装须分别保存独立进程授权，版本取自 `list` 的 `launchVersion`。组启动时再次核对版本及授权，存续期间经 WSM 控制管道单独撤销失效客户端。内核完成撤销后记录确认。使用现有 ioswine 派生的 iNT 剪贴板 worker、原版 Foundation NSXPC 和 Pasteboard.framework。只有受限的普通纯文本板共用，具名板按连接隔离。每个文本 provider 与原写入任务身份核对。工作进程禁网。默认每应用独立剪贴板继续保留，不共享信任或 Keychain 状态。共享授权入口目前是 CLI，Manager 尚无对应按钮。

Windows 10 x64、Unicorn、iOS 27.3 24C69。17 项应用目录和 8 项 WSM 定向测试通过，x64 宿主和客体 worker 构建通过。原版 FileManager 1.3.3 (27) Windows PID 19468 / WSM task 100 与 OpenNotes 0.1.0 (36) PID 33612 / task 102 通过同一目录 PID 24348，按需启动唯一 iNT 剪贴板 worker PID 36048 / task 101。FileManager 的真实编辑器写入已知文本，OpenNotes 经原版 XPC 收到 912 B 元数据和 204 B 文本回复，并插入自己的编辑器。撤掉 FileManager 已保存的授权时两个应用与 worker 均活跃，目录在日志第 376445 行确认撤销，随后有意强退该测试客户端，退出码 23。OpenNotes 从第 473230 行开始继续发出新请求，经同一 worker 再获 912 B 和 224 B 原版 Foundation 回复。撤销后的旧授权重新启动被拒，返回 125。

FileManager 私有文档读回 `iNT text shared from FileManager writer remains private`。OpenNotes 保存 `iNT text shared from FileManager received in OpenNotes`，原有笔记 `iNT note body 36` 保留。OpenNotes 帧捕获的 UIKit 关闭握手报错，保存已通过文件核对，两个应用、目录和唯一 worker 均已退出。共享链路和回收已验证，正常的交互窗口关闭仍待单独验证。报告 `build/shared-real-pasteboard/bce1e2cd4f1f48529c6c9ea5898e810d/verification.json` SHA-256 `4c5571291b7d1809bc9d5ac428ab4ebe72d0530aaa9d3272ecc55c65517ffc2c`，同目录 `catalog.log` SHA-256 `d244c01a04e94a44ba1a5b3b5352e6336cac46ef3372d30eb5c78ca42d395b2a`。仍需 Manager 共享授权、Apple 原版守护进程与 ARM64 真机验证。


## 2026-12-19 12:53:58 UTC+08:00 · 验收 Aidoku 导入备份的实际恢复

沿用 Windows 10 22H2 x64（原版 iOS 27.3 24C69）、`bb7e33d` 宿主及公开原版 Aidoku 0.9 (4)。将先前资源管理器验收导入的 `桌面验收.aib` 原样放到一份全新临时安装的私有备份目录。文件仍为 3701 字节，SHA-256 为 `a084bcf9ab00bb8bc2cb668cf066b34e1dfb11354da024adbfd2bc7807e2c1a7`。为使恢复前后的设置可区分，临时安装预置了关闭跟随系统及深色外观，全程禁网并复用 `tests/lifecycle.py` 的独立 Windows 桌面。

在 PID 6644 打开原版 Backups，选择测试文件对应的日期行，确认 Backup Info 显示 101 项设置，使用原版 Restore 和确认弹窗。客体打开同名备份，随后将 `General.useSystemAppearance` 从 false 写为 true，`General.appearance` 从 1 写为 0。正常退出后重新打开同一容器，PID 12964 读回两值。另一次复核 PID 26384 显示实际浅色 Library 界面，容器中的值保持一致。三个正式验收进程均正常退出。一次补拍使用错误的等待返回值而中止，修正后复核通过。样本中的书库和阅读历史为空，恢复范围仅验收到外观设置。

本机证据在 `build/qa-start/restore-ca3f3858/`。报告 `verification.json` SHA-256 为 `b02134040bc7efdcb1389239815751e752ee473072115df2910b81680e74bf2c`，恢复确认 `step-04.png` SHA-256 为 `fd144f7875deb8c6e2f3afa5670eb14166c955bfb47b82ef1659f2d02a63b53e`，恢复后界面 `reopened-library.png` SHA-256 为 `4e6fbb00755e81d08848d6dd76217f54a6b242f164fb611aaa1abf84248e9be5`。

## 2026-12-19 13:14:15 UTC+08:00 · 在 Manager 中向两款应用授予本次共享文本

在应用的剪贴板设置旁加入一次性共享授权。两款已安装的 UIKit 应用须分别为当前版本启用独立进程剪贴板且窗口已关闭。对话框列出两款应用的标识和版本，伙伴须手动选定。确认后复用 `run-pasteboard-group` 的两个精确版本参数和禁网设置。默认授权保持各应用私有。运行期间可通过现有设置撤销单个应用的授权。授权仅共享普通文本，服务沿用原有的会话回收和独立任务撤销规则。

组合启动与普通启动使用同一个每安装版本窗口锁。组合启动遇到其他启动方持锁时拒绝加入既有窗口，成功启动后保留相同的任务栏身份和快捷方式唤回能力。直接启动及无窗口测试路径沿用原有约定。

Windows 10 22H2 x64 本机完成宿主及 Manager 构建，WPF 中英文授权、精确版本转发、窗口锁冲突和普通唤回自动化通过，两项目录授权回归通过。本机通过 UI Automation 在独立 Windows 桌面选择原版 FileManager 1.3.3 (27) 和 OpenNotes 0.1.0 (36)。两个独立 Win32 窗口收到准确安装版本及禁网参数，捕获到各自应用页面。将 FileManager 的剪贴板设为关闭后，OpenNotes 的独立授权保留，两个窗口在撤销时仍运行，随后通过 WM_CLOSE 正常退出，目录启动器和 Manager 也退出 0。报告为 `build/int-manager-clipboard/verification.json`，SHA-256 `cf091ecb5b4e0fd1d29341d7a29acc24386cba94b32360ea58706625dde159fd`。共享文本数据和 WSM worker 回收沿用此前原版应用的 CLI 验收，本轮 GUI 场景覆盖授权、启动、撤销设置及正常关闭。ARM64 未验收。

## 2026-12-19 13:20:33 UTC+08:00 · 在桌面启动失败后提供诊断和重试

Manager 应用库和快捷方式的直接打开入口共用启动故障对话框。保留启动器最近的有界错误输出，用可选取的只读文本显示，键盘可以复制。关闭是默认操作，重试须明确触发。重试沿用窗口大小及安装的持久化设置，不延续首次启动的一次性网络或剪贴板授权。普通启动、唤回和共享组继续通过各自的既有入口。

Windows 10 22H2 x64 本机发布自包含便携候选包，解到含空格与中文的路径。将产品进程 PATH 限为 System32，使用 iOS 27.3 24C69 与原版 Classipod 2.1.0 (27)。以 UI Automation 读取真实对话框，包含 Metal 的 IOMainPort failed 和 ARM64 异常位置 `libsystem_c.dylib+0x79a54`。Manager 应用库首次宿主 PID 16984 有一次性应用内剪贴板权限，重试宿主 PID 34336 已回到默认设置。关闭第二个错误对话框后，应用库仍可打开该安装，Manager 退出 0。使用快捷方式的 `--open` 入口直接启动，PID 14300 和重试 PID 3696 都显示真实异常，关闭后入口退出 1。两条流程都没有残留宿主。现有 Manager 网络和剪贴板定向检查通过。

本机报告为 `build/int-launch-diagnostics/verification.json`，SHA-256 `03636e958934c9fe7b5b7eeb6ce67f2fcc27a1838622320ccb8c0e47222b4879`。便携候选包 SHA-256 `adb7bbabef1aa0a6897177be0cea586529b5df2b793ea34d5b98a43ccdedd2ba`，清单记录打包时改动仍在工作树中。已验证错误展示和重试，Classipod 的 Metal 故障及运行中崩溃后的数据恢复仍待处理。

## 2026-12-19 13:00:18 UTC+08:00

对照首次双应用共享运行的 OpenNotes 帧捕获关闭报错。实测日志确认应用正文和 `fr.catnotes.app.plist` 均在后台场景投递前成功原子重命名。场景投递后 UIKit 收到后台通知，但直到捕获关闭超时，没有发出显示桥消息 8（`IUWP_POLL_BACKGROUND`），也未进入偏好写回检查。剪贴板 IPC 仅有已结束连接的端口回收，目录在关闭超时之后才撤销 OpenNotes 的授权并回收 worker。按客体 24 MHz 单调时钟折算，从最后一帧提交记录到首次后台场景投递约 8.18 秒，到实际后台通知约 9.35 秒，已经消耗了从最后一帧开始计入的 12 秒关闭预算中的大部分。此前私有双应用成功记录到后台通知约 0.35 秒，并完成偏好检查、终止调用和客体退出 0。

在 Windows 10 x64 同一候选宿主和原版 24C69 上，用相同 OpenNotes 0.1.0 安装数据、输入和关闭参数逐一复测单一活跃 OpenNotes 客户端。私有剪贴板 worker PID 15196 和共享剪贴板 worker PID 18124 均按需启动并返回实际请求。两轮各有 20 次背景轮询，无偏好等待，明确记录 `iUWPUIKit terminate`，客体与宿主均退出 0，服务随后回收。两轮均保存 `OpenNotes clipboard close control` 并保留原有笔记。未改变关闭超时、应用行为或授权。此对照未重现共享路径的关闭失败，另按原双应用撤销条件复验。

对照报告 `build/clipboard-close-control/a9be214cb1984a4187d619b3da45961d/private/verification.json` SHA-256 `71465d807adabaf23c78cdce202899edcf1cfabb24c53914fbe656f281655871`、`shared/verification.json` SHA-256 `2e75bc3fc4dbeb08db5006e4c2edc1240702b398374eb7c174731a526752d304`。原双应用日志为 `build/shared-real-pasteboard/bce1e2cd4f1f48529c6c9ea5898e810d/catalog.log`，后台通知和超时分别为 521510、522902 行。

## 2026-12-19 13:15:12 UTC+08:00

修正帧捕获关闭的时限分配。关闭请求、FrontBoard 成功投递后台场景、UIKit 进入后台后主动发送消息 8，以及最终进程退出之间按实际进展计时。场景投递、后台确认和退出各有独立的上限，停在任一阶段仍报告失败。已排队的场景消息不足以证明 UIKit 进入后台。前台 `WM_CLOSE` 的行为和超时策略保持原状，剪贴板协议和授权路径未改动。

修复前在原双应用和单客户端撤销顺序下复现 OpenNotes 宿主退出 125，FileManager 被测试有意结束并退出 23。OpenNotes 实际读写和保存通过，最后一帧到投递后台场景约 10.17 秒，原捕获预算耗尽时仍未收到 UIKit 的后台通知。日志 `build/shared-real-pasteboard/cd6dbbbdb30d4b2799ee5556b63cd505/catalog.log` 512138、512530 行，报告 SHA-256 `de3b45f46efdac0d6976f474d05cb451d88b1fb7c7faeb18d802fd84e31f9afd`。

Windows 10 x64 候选构建和现有 `tests/input.cpp` 定向验证通过。夹具确认跨阶段可用各自预算、失效期限不因迟到的信号而恢复，并且投递场景或畸形的轮询不能冒充 UIKit 确认。修改后同一原版 iOS 27.3 24C69、同一 FileManager 与 OpenNotes 工作流通过。撤销 FileManager（宿主 PID 19860、退出 23）后，OpenNotes（PID 33736）继续经原工作进程 PID 26916 / WSM task 101 收到 224 B 文本回复。正文及原有笔记保留。OpenNotes 执行 19 次后台轮询，实际记录 UIKit 终止和客体 `exit(0)`，宿主也退出 0，目录与工作进程均随后回收。最终成功轮从最后一帧到终止约 3.06 秒，未重新出现长场景投递延迟，长间隔由确定性夹具覆盖。记录 `build/shared-real-pasteboard/807e0e071c554b9cb4609cf16c1a7771/verification.json` SHA-256 `1209263cb74c0105a748ba7f8d57f6efd57e1ec0125ee33ca03ae8c9e0ac06d8`，同目录 `catalog.log` SHA-256 `70ca597b037796fe0473c5722d5e3dc774776e4392d32fa8d9e92cb70a7c999e`，场景投递、后台通知、UIKit 终止和客体退出分别在 567554、567989、570131 和 570154 行。

## 2026-12-19 13:22:23 UTC+08:00 · 合入捕获关闭时限修复

合入 `6ebf52e` 及其关闭对照。保留 Manager 的共享会话窗口锁和正常 Win32 关闭路径。结合两份本机证据，Manager 共享窗口组能正常关闭，原版双应用帧捕获复验也能完成进入后台和退出。捕获复验的最终成功轮没有重现原最长场景延迟，定向测试覆盖跨阶段延迟和真实超时。

Windows 10 22H2 x64 上重新链接主线宿主并运行 `tests/input.cpp`，捕获关闭与输入定向检查通过。合并宿主 SHA-256 为 `93d68dfa6bdb8f9f0e59cc320c0df8b8f5c43725ca4ded53d69b1e9173d2560b`，构建日志保存在 `build/int-capture-phase-merge/host-build.log`。

## 2026-12-19 15:40:14 UTC+08:00 · Hybrid 接通 notifyd 的受管 bootstrap 查询

复用现有 WSM 管理目录和标准 XPC bootstrap 查询。授权配置显式列出 `org.iuwp.notifyd` 时，将原版客户端的 `com.apple.system.notification_center` 查询交给对应 WSM 服务。是否发出发送权仍由 WSM 的客户端授权判定。公开名称继续禁止客体登记。对照 WSM Phase 4 `cb2cbbded26cdb9eba9f19594ba439d95cacecbd`，其原版 macOS 往返在 launchd 管理的有限作业集内执行，验证时保持通知注册直到状态读回及发布。本步在现有 Hybrid 的按需管理目录复用端口权利、查找授权与进程监督，未更换 IPC 内核。[WSM Phase 4 固件验收](https://github.com/teamCreating/wsm/blob/cb2cbbded26cdb9eba9f19594ba439d95cacecbd/tests/phase4_firmware.rs)

Windows 10 22H2 x64 构建和信任端口定向回归通过。用原版 iOS 27.3 24C69 Foundation/libxpc 和原 ioswine NamedListener 夹具运行现有双服务目录验证。未授权的旧式查询由 WSM 拒绝，返回 113，未启动工作进程。授权的原版 Foundation 客体通过公开名称连接到私有别名，开始、请求、回复均经过独立进程。移除另一服务后，旧授权查询被拒，后续公开查询继续复用别名下的 PID 6136 / WSM task 104。此处工作进程运行 NamedListener 夹具，实际原版 notifyd 的启动及通知往返单独验收。

首次用根构建目录里较早的未配套 WSM 组件时，旧服务撤销后连接失败。改用先前双应用已验收的同组服务端和 DLL 复测通过。候选宿主 SHA-256 `822a3aa633e60bf37242061b2da66729c935025e5c0ffe728a3fd31719b7f190`。本机标准目录输出 `build/int-notify-route/catalog-linked-check.log` SHA-256 `ce89975c1a31b53e3f90aeff8822a68a103ed6a15debcdf6e7ffeffe032de201`，同轮工作进程日志 `build/int-notify-route/catalog-linked/catalog.log` SHA-256 `cb198dead51b6230139b8b355ed53b8743190b3e17c756c0e4015e4966d85804`。

## 2026-12-19 15:43:55 UTC+08:00 · 在最后一个客户端撤销后回收受管服务

Hybrid 的 WSM 目录记录每个客户端入口授权的服务。撤销时先断开该客户端在内核中的授权和待交付消息。没有剩余授权的服务交给已有的退役与子进程监督路径处理，关闭队列与发送权，结束 worker。撤销的应用可以继续运行。同一服务有其他授权时则继续沿用现有工作进程。重复撤销仍有效，其他服务按各自授权继续运行。

Windows 10 22H2 x64 离线重建会话服务与 DLL。八项现有定向 Rust 回归通过，包含共享服务撤销后的单方存续、最后一个授权退役及无关服务仍可查询。原版 Foundation + ioswine 夹具验证目录 PID 10324。撤销另一项服务后，公开通知路由继续使用 PID 38216 / WSM task 104。撤销其最后一个客户端凭据后，两个仍在运行的夹具客户端没有收到关闭指令，监督进程记录该 worker 已退出，目录随后退出 0。原版 iOS notifyd 的业务回复仍取决于原版 launchd 事件发布器的准备状态。

本机记录 `build/int-notify-lifecycle/wsm-build.log` SHA-256 `c9f6830a909590daaf969381edc5c27ddb187003bd7d6a85a5bf8360dba05134`，`catalog-check.log` SHA-256 `7d90228aff6c9ca1fb39a13dfa64348410d12c79fdc65719e1c75fca8b511fdf`，`catalog/catalog.log` SHA-256 `d97885100497f050bcbb620a26de2d3632e7ac38f63753b8021a3abd25419ade`。

## 2026-12-19 15:41:39 UTC+08:00

为已明确配置在 WSM 会话中的私有服务别名补齐原版 `bootstrap_check_in`。iOS 27.3 24C69 的 notifyd 以 `0x400000ce` 发送 `type=7`、`handle=0`、`flags=0` 的原版 XPC 字典。复用现有 Mach MOVE_RECEIVE 回复构造和 WSM 假名登记。WSM listener 授权仍决定谁可取得接收权，没有显式路由时保留原拒绝路径。旧式请求的未实现标志、现代请求中错用的类型及保留名称继续拒绝。没有对外开放 Apple 名称的登记。

Windows 10 x64、PowerShell 7。未经修改的原版 `/usr/sbin/notifyd`（24C69，SHA-256 `207b93ed3522f5ca281896af529d2df1f51f0835c18e18ebb68e0ea931d3b95f`）以自身的 `-service org.iuwp.notifyd -shm_pages 0` 选项启动，固件只读，使用临时专用数据目录和禁网宿主。修改前原版返回 bootstrap check-in 错误 5，退出 1。修改后 Windows PID 35888 / WSM 任务 102 通过原版请求获得接收权 `0x1203`，原版 `mach_port_move_member` 成功。WSM 桥收到客户 WSM 任务 101 已排队的 36 B 例行 MIG 请求 `0x3ea`，其后未收到原版服务回复。目录拒绝未授权查找、未授权登记及客户冒用监听角色，退出后回收工作进程。已有 `tests/trust_ports.cpp` 定向回归通过，覆盖准确的类型、标志及未配置时不授予接收权。

WSM Phase 4 固定 `cb2cbbded26cdb9eba9f19594ba439d95cacecbd` 的真实往返使用 macOS 26C62 原版 launchd 与 notifyutil；可复用其受控作业、bootstrap 槽继承及持续持有通知注册的验收思路。隔离 iOS worker 已登记端口，但启动还需要原版 launchd 事件发布器的初始屏障，Apple Libnotify 固定 `715d461778f6b93c821d99390a0078bd6f6d8c04` `notifyd/notifyd.c` 的初始化回调证明这一依赖。实测 worker 出现原版 XPC 管理请求 `0x40000193` 与 `0x40000196`，未收到有效的初始化序列。没有伪造屏障或通知结果。正在推进原版 launchd 监督下的 Hybrid 服务入口，iOS 原版状态与通知往返仍待验证。目录日志 `build/notifyd-catalog/727b272b2e8b490a8058489baade5dc8/daemon.log` SHA-256 `ef4dbf4b815175fd38b8b680aa4191022038c46583de0aa6945d6fd22c21db54`，报告 SHA-256 `637ce7c3e4c52320807de4528d2d2bf6b016130c9bd7810d2fe49fa7fc517cde`。

## 2026-12-19 15:48:39 UTC+08:00 · 合入原版 notifyd 的旧式登记

在独立工作树合入 `4e0a9bf`，加入原版 notifyd 使用的旧式服务登记。与公开查询共用 WSM 目录。公开 Apple 名称仍供查询，工作进程只从私有别名取得接收权。原本地端口路径和 WSM 监听角色回归通过。

Windows 10 22H2 x64 用合并宿主和新 WSM 服务复跑原版 24C69 notifyd。原版工作进程 PID 22840、WSM task 102 通过 `0x400000ce` 获得接收端口 0x1203，客体端口集动作返回 0。授权任务 101 的 36 B 请求进入同一客体队列。组外查询被拒。原版服务随后发出事件发布器初始化请求，在 22 秒内没有业务回复。关闭目录后工作进程回收。脚本初次读取日志时漏匹配端口字段，已在同一轮原始日志上按完整字段重验。

本机证据为 `build/int-original-notifyd-merge/50c3c01f074249779bb1655e9b522357/verified.json`，SHA-256 `ffedf8d1f7f7ff66c8c9edf5f7082d3cbd4d789c23a643d3fa3afc58a4fed16f`。原始日志 SHA-256 `b5915d56e2bcd22d93e6d845515087f7a983a91a8a399b283be0cf6372915b69`，合并宿主 SHA-256 `4efc6e83a8d3ace0b9004d391e2f29c9e3092548639e745dadd864eaab86b52e`。

## 2026-12-19 15:56:09 UTC+08:00 · 固化原版 libnotify 的跨进程验收探针

`tests/notify.py` 使用既有 ARM64 链接器和系统符号表构建两种角色。监听进程通过原版 `notify_register_mach_port` 保持订阅，确认接收端口与通知 token，并回读状态。发布进程通过原版 libnotify 注册、设置、校验并发布值 4198461，随后取消订阅。两角色沿用 WSM Phase 4 固定 `cb2cbbded26cdb9eba9f19594ba439d95cacecbd` 的状态与订阅生命周期思路。Apple Libnotify 固定 `715d461778f6b93c821d99390a0078bd6f6d8c04` 的 `libnotify.c` 确认 Mach 通知消息 ID 等于注册 token。

Windows 10 22H2 x64 上构建探针，使用只读 iOS 27.3 24C69、临时可写目录和禁网环境运行未授权负对照。原版 libnotify 经 `0x400000cf` 申请 `com.apple.system.notification_center`，返回 `NOTIFY_STATUS_SERVER_NOT_FOUND=9`，探针退出 30。ARM64 客体 SHA-256 `f7dba75f44a185d03f5ff2be43b55904bb9ce9db8a404bff74865e437798d6b0`。完整往返需原版 notifyd 收到发布器初始屏障并处理请求，目前尚未验证。

## 2026-12-19 15:58:59 UTC+08:00 · 用原版 libnotify 建立 Hybrid 通知验收

合入 `6574416` 的双角色客户端探针。复用现有 WSM 多服务目录的启动、凭据解析和进程回收，运行固件的原版 `notifyd`。用例保持网络关闭及独立可写数据目录。未授权进程使用原版 libnotify 实际查询公开名称时收到 113，原版库返回 `NOTIFY_STATUS_SERVER_NOT_FOUND`。授权进程使用不同的 WSM 任务，核对它取得的发送权对应原版 worker 已登记的接收权，并记录首条真正进入该队列的请求。

Services 支持按 `-Case` 选定用例。独立运行 `notifyd-registration` 通常只需几秒。需要验收业务时运行 `notifyd-roundtrip`。它等待 listener 持有原版令牌，再启动另一进程写入并读回 4198461、发布通知，最后核对 listener 的实际消息、令牌和同一服务状态。两个进程都须退出 0，两个 WSM 任务须通过同一原版工作进程完成。失败报告仍写入已观测的阶段、原版程序摘要和三个宿主组件摘要。

Windows 10 22H2 x64、原版 iOS 27.3 24C69。合并后重新链接探针并用本次产物复验。登记用例在 3.434 秒通过，原版服务 PID 23520 / task 102 接收原版 libnotify 客户端 task 101 的 24 B MIG 消息 1023。组外被拒，worker 结束后回收。业务用例在 28.746 秒返回失败，原因是 libnotify 未取得原版令牌。该轮原版工作进程已登记，也发出了事件发布器请求 0x40000193，随后回收。现有双 Foundation 服务目录回归通过。

本机报告目录 `build/test-results/4d53548a-c53a-4d84-b675-b2ae4ae306e4`。登记报告 SHA-256 `b73f30b42da221a2491997d0f197c31615f965093f0a844808320e678ce25016`，往返报告 SHA-256 `ad34923939a0da5c7cb4e9efd627e42d8fda6d14bb2ee80aefcc6cd1712fda95`。重新链接的探针 SHA-256 见两报告的 `probeSha256`。

## 2026-12-19 16:01:27 UTC+08:00 · Hybrid 区域编译和 Windows 异步合成实验

把性能问题拆成两项独立验证。执行路径测试能否减少热点里的短块分派，图形路径测试能否在栅格化之前分开几何与内容变更。新增 [架构与复测记录](docs/HYBRID_EXPERIMENTS.md)，收录拟接入产品的流程、回退边界、每轮数字和局限。独立原型位于 `tools/experiments/`，未改变默认引擎与渲染方式。

- X1 / X2 从本机 24C69 的 libobjcMsgSend 提取三块六条指令。生成独立块和合并区域，使用同一 x64 DLL 在新进程加载。390 组 Unicorn 状态及续跑对照、3 组越界和 2 组缓存失配检查通过。合成表深度 8 和 64 时，合并相对独立块快 2.30 和 2.31 倍。首次准备并执行约 1628 ms，复用与 Unicorn 新进程中位数为 39.13 和 41.66 ms。尚未验证真实应用收益。
- X3 在隔离候选宿主按 ABI 接管受限 memmove。跨页、双向重叠及读写保护和缺页故障对照通过。原版 Aidoku 四轮设置页 RGB 一致，但抬手至提交耗时中位数增加 47.47%。约九成调用在进入回调后才被判定为太短。保留为负对照，后续在生成代码里判断是否值得原生调用。
- X4 把真实 UIKit 固定层和列表子树的纹理及绘制记录经管道送给独立 D3D11 / Direct2D 进程。25 帧中 23 帧只传几何，另两帧分别初始化及更新内容。与整窗参考的全部 BGRA 字节一致。两轮中位栅格化耗时由 341.83 降至 104.83 ms，含启动和读回总耗时由 2435.50 降至 2168.98 ms。仅夹具提供内容失效信息。
- X5 加入默认关闭的 `IUWP_ASYNC_LIST=1`。宿主通过 MOVE 已有空间确认当前按压和场景，客体核实正在拖动的列表图层后跳过已由合成器覆盖的中间快照。六轮原版 Aidoku 在设置、滚动到位和复原后逐像素一致，均正常退出。首次调试曾在减速期间反转被忽略，随后捕获到终态相差 1 像素。正式测试等待两个连续的稳定客体提交。候选三轮首次可见变化为 22.82、19.43 和 27.76 ms，约一秒的 WGC 变化帧为 52、35、60，对照均为 60。另用 X4 纹理在客体退出后只提交一次 DirectComposition 动画，复测三轮为 56.41、59.43、59.94 Hz。首次验证延迟 58.29 ms。未通过稳定 60 Hz 的准入标准。
- X6 新增自有 ARM64 主线程指针夹具的陷阱适配实验。x64 经 Unicorn 验证强制读零时退出 10，正常时退出 0。Windows ARM64 PE 交叉构建和静态检查通过，真机与原版 IPA 尚待验收。

Windows 10 22H2 x64、iOS 27.3 24C69、Aidoku 0.9 (4)。隔离构建 `build/arch-pan/iuwp.exe` 和 `iUWPUIKit.dylib`。指针、输入与 6 项窗口生命周期定向回归通过。期间有其他工作进程，最后一组 Aidoku 与本轮其他实验串行。WGC 仅采样核对过 PID 的测试窗口中央区域。完整复测入口和测量口径见架构文档。

本机 `build/arch-layers/verification.json` SHA-256 为 `8e41c0817cb10e2464d50eea7924e5d926cd2b4285d5eaa254c9bf2f530999be`，同目录 `animation.json` 为 `721a7806c992f0f1c80ad35a15e80ab0842e319d05d972844dff345f3cbf0d56`。Aidoku 记录在 `build/arch-pan/{wgc,wgc-reverse,wgc-serial}/`，串行候选 `composed.json` 为 `da18a6c0895f8ff8484aab0875fe8f1cbb95fc5bf24d2f5fe67e4debf38c9503`。CPU、函数桥和 ARM64 记录分别为 `build/arch-region/verification.json`、`build/arch-bridge/results.json`、`build/arch-arm64/verification.json`。

## 2026-12-19 16:07:32 UTC+08:00 · 继承 Hybrid 通知服务的单一发送权

宿主监督器可通过 `SessionIpc::copyNotificationService` 将已取得的通知服务发送权复制到同一 WSM 内核的新任务。应用的 `Mounts::notificationService` 只接受一次性管道授权，采用宿主分配的客体 PID 和审计代数，验证 PID、代数及 mobile 凭据的范围。通过经典和现代 bootstrap lookup 只解析 `com.apple.system.notification_center`。应用继续使用本地 bootstrap 命名空间和普通任务端口。管道及原始端口名称留在宿主，客体只获得局部发送权。服务销毁后旧端口失效，工作进程退出后由现有 WSM 任务回收自身状态。

首次接管实测成功返回端口，原版 24C69 libxpc 随后在 `0x18059ef9c` 停止，原始诊断是 `request originated from a different execcnt`。验明正常服务查找回包的 `rec_execcnt` 原来固定为 1，而原版 libxpc 会对照自身 `TASK_AUDIT_TOKEN`。查找回复现使用同一份宿主审计代数，默认无专用代数时沿用 1。无修改 Apple 库。原始失败踪迹和指令对照在 `build/hybrid-foundation/earlier-execcnt.err`、`execcnt-disassembly.txt`。

Windows 10 x64 正式宿主已重新构建，SHA-256 `6fb6247f5bd738c587eaec9c2449983428a77902cc14cb4175321ca4640c9c32`。既有 `trust_ports` 及其 `--hybrid-notify` 定向检查通过，覆盖授权缺席、错误调用方、PID/代数越界、非 mobile 身份、一次性接管、其他名称、公开登记拒绝、发送权释放后合法重查、进程退出与服务名失效。定向测试验证两个不同审计代数与实际收到的申请字段匹配。原版 libnotify 的基础未授权对照通过。

同版只读固件和禁网配置下，临时测试启动器通过 Windows 显式继承的句柄注入单发送权。两次原版 CoreFoundation 验证使用独立 Windows 进程 PID 27752、37644，客体 PID/代数分别为 109/2、110/3，对应 WSM task 101、102。原版 libxpc 各自成功查找，同一个 WSM 测试接收队列收到 28 字节 `0x43464831` 请求。测试端通过一次性回复权返回 `0x43464832`，真实 `CFMachPort` 和 `CFRunLoop` 均回调并校验 nonce，宿主均退出 0。第二次在第一进程退出后执行。双进程记录 `build/hybrid-foundation/verification-pair.json`，SHA-256 `f5c15476a14af5f62c209b7c5f11340085710ea922d4b48e9443ca467bfb286c`。回显端仅用于验证传输。

正式 Hybrid 启动器仍需从原版 launchd 的实际服务发布取得发送权，按安装版本授权，连接其生命周期及独立撤销。当前接管独占应用的 WSM 会话，不能与其他 WSM 服务组合。原版 notifyd 的初始屏障、真实状态与投递往返，以及 ARM64 宿主仍待验收。

## 2026-12-19 16:07:33 UTC+08:00 · 合并 Hybrid 架构实验与通知服务验收

合并本地架构实验 `ee79724` 和远端通知服务验收 `74fffb8`。两侧均在本文件末尾追加内容，按时间顺序保留各自记录。逐项核对合并索引，除本日志外的文件均与各自来源提交一致。用合并后的 libSystem 符号表重新链接 X4 图层客体成功，复跑已有指针及输入测试通过。

## 2026-12-19 16:10:45 UTC+08:00 · Hybrid 通知请求在授权撤销后结束等待

FileManager 1.3.3 (27) 和 OpenNotes 0.1.0 (36) 在 Windows 10 22H2 x64 新安装并行启动。两款原版应用从 iOS 27.3 24C69 的 libxpc 查找公开通知名称，各自用 WSM task 100 / 101 向同一原版工作进程发送 24 B 的 MIG 1023。工作进程已为 task 100 预取请求。两款应用都在原版服务向事件发布器发送 0x40000193 后等待首个答复。关闭 WSM 授权的同版本宿主对照中，两款应用均提交首帧，退出码为 0。

首次运行撤销 FileManager 授权后，其本地回复端口依然有接收权，WSM 任务退出时却没有结束同步 Mach 接收，宿主以 125 退出。现在在成功发出 WSM 请求并于同一端口同步等待 one-shot 回复时记录该等待依赖。若传输随后丢失，优先接收已缓存的真实回复。队列为空时走已有 Mach `MACH_NOTIFY_SEND_ONCE` 通知路径，向仍有效的本地接收权报告回复权消失。[XNU 通知实现](https://github.com/apple-oss-distributions/xnu/blob/main/osfmk/ipc/ipc_notify.c)

复测 FileManager 收到通知后继续启动，首帧 SHA-256 `7dd8bb494cdb734d145823bdffb2a883fe6181dde70518af7a9151b7f0550e21` 与对照相同，退出 0。撤销期间 OpenNotes 继续保持自己的会话，等待原版回复至本次采集结束。目录退出时回收原版工作进程。正式 `notifyd-revoke` 探针验证 libnotify 将 Mach 通知转为 `NOTIFY_STATUS_SERVER_NOT_FOUND`（9），退出 30。原版 `notifyd` 的通知令牌和状态往返取决于事件发布器的初始屏障。

本机对照及双应用复测 `build/notify-real-apps/{6326646ba8cb488b9701f64073359bc3,25e000e68b72415ab7b0002903879acd}/verification.json`，SHA-256 分别为 `a9365d4b72413bc1b014441510603c7bf0c65964df83e92c8d859ddf60d2c3df`、`da8788a4829fd2c0e14de51db395156c48339690efc0ffadce69c37d75be7f45`。复测仅使用本地 Windows 10 x64。

在更新后的远端主线基础上重编译 x64 宿主成功。统一 Services 入口的 `notifyd-registration` 和 `notifyd-revoke` 均通过，见 `build/test-results/18655e98-f764-4c48-ac4c-7daaa51d1ca2/results.json`。

## 2026-12-19 16:14:26 UTC+08:00 · 合入 Hybrid 通知服务发送权和审计代数

合入 `39bd74c`，保留 `44460d4` 的同步回复失联处理。单服务授权复用 WSM 的发送权复制和管道继承。原版 libxpc 的 lookup 回复与客体审计令牌使用同一执行代数。两份开发记录均按本地时间顺序保留，合入后的 `trust_ports` 和 `trust_ports --hybrid-notify` 在本机 Windows 10 x64 通过。

两份独立 Windows 进程的原版 CoreFoundation 回调由单发送权分支验证。正式 Manager 接入仍需原版服务的发布权，以及同一受信协调器提供的安装版本绑定和独立撤销。

合并产物的 Windows x64 构建、`named-catalog`、`notifyd-registration` 和 `notifyd-revoke` 通过。统一报告为 `build/test-results/4cbc8c2c-c709-4c19-996a-ec5ddd00acfc/results.json`。

## 2026-12-19 16:23:20 UTC+08:00 · 独立撤销 Hybrid 继承的通知发送权

发送权与协调器持有的租约分别交付。复用固定版 WSM 的 `bootstrap_child` 复制权利，以及现有服务目录使用的 `Kernel::revoke_task` 清理目标任务的权利与未投递请求。私有管道在下一次调用时结束，客体复用已有的 `MACH_NOTIFY_SEND_ONCE` 结束同步等待。仅有发送权的空闲任务每 50 ms 检查一次管道。协调器可在应用接入前释放租约。原版服务接入沿用当前的发送权与审计身份交付接口。

本机 Windows 10 22H2 x64 配套构建宿主、WSM 会话守护进程和桥接 DLL。8 项 WSM 定向测试以及 `trust_ports` 和 `trust_ports --hybrid-notify` 通过。后者在两个同时持权的客体任务中撤销第一份授权，核对未投递请求清理、同步回复权通知和本地接收权存续，然后让第二个任务通过同一接收端口完成一次性回复。也验证空闲与接入前撤销，以及服务退役。

原版 24C69 的 `notifyd-registration` 和 `notifyd-revoke` 使用本次配套二进制通过。该两项覆盖现有目录授权路径；继承授权的撤销由 Mach 夹具覆盖。报告在 `build/test-results/305729d0-7e1c-44c3-a644-ae21dfc3e0d4/results.json`。原版事件发布器就绪、通知状态与投递，以及 Manager 按安装版本持有租约仍待接通。

## 2026-12-19 16:31:55 UTC+08:00 · 支持同名 Mach `COPY_SEND` 引用

用原版 iOS 27.3 24C69 在 Hybrid 的独立通知会话中捕获 `0x40000193`。请求只包含 `stream=com.apple.notifyd.matching`。原版固件的通知服务描述以同一名称声明发布流。隔离原型用本会话的空订阅快照完成初始屏障。原版工作进程连接 Mach 通知通道，收到客户端请求 `1023` 并实际回复 `1123`，随后开始处理注册请求 `1027`。注册路径对已存在的本地发送权执行同名 `mach_port_insert_right`，处置为 `COPY_SEND`，现有内核返回 4，原版工作进程随后停止。原型及日志在本机 `build/notify-publisher/f96de09ae8e54b819aecc80bae518fe8`。

同名 `COPY_SEND` 现在增加现有发送用户引用，同时保留原来的 make-send 计数。没有发送权的名称仍返回无效权利。适用路径包括普通端口、WSM 发送别名及已有的内核发送引用。Windows 10 22H2 x64 上编译并运行 `trust_ports` 和 `trust_ports --hybrid-notify` 通过。定向用例验证两份引用分别释放，最后保留原接收权。[XNU 的 Mach 端口接口](https://github.com/apple-oss-distributions/xnu/blob/main/osfmk/ipc/mach_port.c#L1543-L1584)

## 2026-12-19 16:33:19 UTC+08:00 · X4 列表图层服务器与 X5 异步滚动接入原版 IPA

引入 `--guest-env IUWP_LAYER_SERVER=1`。宿主窗口线程保留真实 UIScrollView 子树及父级裁剪，直接向 DirectComposition 提交输入位移。滚轮每次提交一条 150 ms 曲线。细小拖动在两个刷新周期内插值，换向保留采样拐点。UIKit 负责业务事件和最终模型状态，只有当前按压和已挂载的代次匹配时才允许延后预览。默认路径不变。

增加消息 19 和单次子树渲染，复用原有保留窗口协议和总量上限。首次实测发现设置页顶部 392 个像素有差异，分隔线占 390 个，另两个像素各差一个色阶。将分隔线留在固定栏并校正取整后，要求整个移动区域与窗口字节一致。遮挡、代次错误、内容不符、缓存或硬件不足时回到兼容路径。新增输入协议、透明合成、边缘回退和真实 HWND 回归测试。input 和 pointer 通过，9 项窗口测试通过，无跳过。

原版 Aidoku 0.9 (4)，Windows 10 x64，Intel HD Graphics P530，24C69，390×844。使用 WGC 对比真实窗口的 RGB 变化。5 秒、240 Hz 输入，旧路径 266 次变化，第一版 292 次，保留换向点后 299 次。交付版本的 10 秒、60 Hz 输入复测为 595 次变化，全段 59.40 Hz，运动段 59.54 Hz，P95 间隔 16.72 ms，最长 33.39 ms。另一次并行编译时为 582 次，最长 116.75 ms。缓存内运动的上传和客体布局、绘制均为零。六组起始、滚动和恢复画面摘要相同。滚轮首变约 17 至 24 ms，UIKit 首次确认约 541 至 557 ms，抬手后首个模型提交约 661 ms。未达全场景稳定 60 FPS。

详见 [实验记录](docs/HYBRID_EXPERIMENTS.md)。原始记录和构建产物留在本机，汇总 `build/arch-ipa/verification.json` 的 SHA-256 为 `ec6850ea4d0abe443e6434b5b331f36f7bdb17abac9b20506f7e9e206d3cfc9d`。已核对默认 build 目录的 x64 宿主、桥和夹具与受测版本一致，原产物备份在 `build/arch-ipa/previous`。计时二进制基于 `22e5b9e` 加本次改动，提交前快进到并行开发的 `7eae098`，其 Mach COPY_SEND 改动未计入本轮计时。

## 2026-12-20 01:26:29 UTC+08:00 · 合并 WSApple 的 iNT 系统分支和 WSM 历史

将 https://github.com/teamCreating/WSApple.git 接为 wsapple，保留 origin 指向 iNT，集成分支跟踪 wsapple/main。以本地 3ac86eb 和 WSApple ab4bb7d 为两个父提交。远端 iNT/ 等同于 f1da472，先用 Git 三方合并还原到同一目录，逐项协调启动、端口和测试冲突。原样纳入 wsm/ 的 429c994 源码和许可。上游两份导入记录可用 git show ab4bb7d:walkthrough.md 和 git show ab4bb7d:iNT/walkthrough.md 查看。

保留桌面 IPA、独立服务授权、审计版本和跨 exec 签名校验。接入受信服务代理的映像替换、独立 bootstrap 与注册端口、启动树内 POSIX 共享内存、只读可清除内存条目、子进程身份快照、显示尺寸和进程资源限制。两条分支对凭据及进程活跃标记的模型不同，沿用主线受控派生和 dirty 语义，未启用旧分支的任意运行时 UID/GID 改写。拒绝未知 exec 约束的测试使用单独数据卷，确保命中预期检查。

本机 Windows x64 上，WSM 兼容桥 Rust 测试 9 项、iNT runtime 39 项、IPA 42 项、cache 55 项通过。原版固件显示回归验证 393×852@3 和 360×780。新增 integration/darwin.py，用相同无固件 ARM64 Mach-O 验证两个宿主的 task_self、write、退出码 37 和拒绝异构映像。WSM 宿主使用开发中的原生依赖适配构建，完整工作区验证单独记录。
