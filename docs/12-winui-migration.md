# WinUI 3 界面迁移与部署实测

日期：2026-12-23。

状态：**界面迁移已完成并通过本轮无需用户操作、无需语言包下载的测试。** 原生内存引擎、钩子策略和版本适配逻辑未改动；只替换了状态窗口、托盘桥接和启动入口。真实战网 UI 语言流程、真实自然触发的有效输出、多 CN 产品端到端和未来游戏 Build 验收仍是发布门槛，详见第 8 节。

## 1. 最终形态与分层

```text
未打包 x64 BNet-Patcher.exe（静态 MSVC 运行库 /MT）
  ├─ wWinMain（src/main.cpp）
  │    ├─ --scan / --verify-agent：最先执行，不进入单实例、Bootstrapper 或 WinUI
  │    ├─ 单实例互斥体 Local\BNet-Patcher.SingleInstance + 既有实例唤醒
  │    ├─ 便携目录可写性检查与 settings.json 加载
  │    └─ 显式 MddBootstrapInitialize2（options = None，失败给出中文错误并退出 1）
  │
  ├─ WinUI 3 界面（ui/，C++/WinRT + XAML）
  │    ├─ App.xaml：XamlControlsResources 合并字典
  │    ├─ MainWindow.xaml / MainWindow.idl：BNetPatcher.MainWindow
  │    ├─ DispatcherTimer（500 ms，UI 线程）刷新快照与托盘图标
  │    └─ SetWindowSubclass：WM_CLOSE 隐藏、WM_GETMINMAXINFO 最小尺寸
  │
  └─ 原生 Win32 托盘桥（src/tray.cpp，无 WinRT 依赖）
       ├─ 隐藏顶层工具窗口 BNet-Patcher.MessageWindow（承载托盘回调与菜单命令）
       ├─ Shell_NotifyIconW 四色状态圆点与单行短提示
       └─ 右键原生弹出菜单与 TaskbarCreated 恢复托盘图标

x86 agent-hook-x86.dll（同目录原生插件，未改动）
  └─ 静态 Detours 双层保护，逻辑与提交 b39d89b 完全一致
```

`controller.cpp`、`agent.cpp`、`agent.hpp`、`native_injector.*`、`native_protocol.hpp`、`product.*`、`adapter.*`、`payload/` 和 `settings.cpp` 在本轮均未修改（可用 `git diff b39d89b -- <path>` 核对）。

### 1.1 界面内容与交互边界

- 展示内容：总体状态 `InfoBar`（成功/警告/错误/信息四档 Fluent 严重级别）、Agent 状态与版本、最近成功配置刷新时间、简短错误（截断到 120–160 字符，悬停提示保留完整文本）、产品六列（产品、类型、区域、版本、状态、简短错误）和底部规则说明。
- 窗口按钮固定为 4 个：重新扫描、暂停/恢复保护（暂停前弹确认）、打开日志目录、登录启动开关。由 UI Automation 验证按钮 AutomationId 集合恰好为 `LogsButton, PauseButton, RescanButton, StartupButton`，无语言安装、语言选择或更新按钮。
- 暂停时底部明确提示“后续战网更新可能重新应用官方语言限制”；正常时说明语言安装、移除及文本/语音选择由战网管理，全球版和 PTR/Beta 不被修改。
- 图标只用绿、黄、红、灰表达总体状态；提示文字为单行 `BNet-Patcher - <简短状态>`；不展示多行产品信息或气泡面板。
- 正常启动后窗口先隐藏到托盘（与原开发版一致）：单击托盘图标显示并聚焦，关闭窗口（标题栏关闭或外部 `WM_CLOSE`）只隐藏不退出，第二实例启动唤醒并聚焦已有窗口，右键菜单“退出”或命令 `ID_TRAY_EXIT (1007)` 停止控制器、detach 钩子、移除托盘图标并退出进程（退出码 0）。
- 开机启动仍默认手动，只有用户在菜单或按钮中开启才写 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`，不会请求 UAC。

## 2. 共享 Runtime 与显式 Bootstrapper

- 目标部署：未打包（`WindowsPackageType=None`）、框架依赖的 C++/WinRT WinUI 3 应用，**非自包含**（`WindowsAppSDKSelfContained` 未开启）。
- 使用的 NuGet 包（全部在 `ui/BNet-Patcher.WinUI.vcxproj` 中以 `[x.y.z]` 精确版本指定，并由 `ui/packages.lock.json` 锁定 `resolved` 与 `contentHash`）：

| NuGet 包 | 版本 | 作用 |
|---|---|---|
| `Microsoft.Windows.CppWinRT` | `2.0.250303.1` | C++/WinRT 头文件投影生成 |
| `Microsoft.WindowsAppSDK.Runtime` | `1.8.250907003` | 1.8 框架引用元数据、`WindowsAppSDK-VersionInfo.h` |
| `Microsoft.WindowsAppSDK.WinUI` | `1.8.250906003` | WinUI 头文件、`.winmd`、XAML 编译任务 |
| `Microsoft.WindowsAppSDK.Foundation` | `1.8.250906002` | MRT/MRM 头文件、Bootstrapper 头文件与导入库 |

传递锁定依赖：`Microsoft.WindowsAppSDK.Base 1.8.250831001`、`Microsoft.WindowsAppSDK.InteractiveExperiences 1.8.250906004`、`Microsoft.Windows.SDK.BuildTools 10.0.26100.4654`、`Microsoft.Windows.SDK.BuildTools.MSIX 1.7.20250829.1`、`Microsoft.Web.WebView2 1.0.3179.45`。

WebView2 只是 WinUI NuGet 的传递构建依赖：界面未使用 WebView2，构建中过滤了 `ReferenceCopyLocalPaths`，并在 `OutDir` 删除可能残留的副本，因此应用目录**不包含** `WebView2Loader.dll` 或 `Microsoft.Web.WebView2.Core.dll`。

### 2.1 显式初始化、不用自动初始化器

包默认在未打包 EXE 中注入 `MddBootstrapAutoInitializer.cpp`（带 `OnNoMatch_ShowUI` 选项且失败时 `exit(hr)`）和 `WindowsAppRuntimeAutoInitializer.cpp`。本项目全部关闭：

```text
WindowsAppSdkBootstrapInitialize = false
WindowsAppSdkDeploymentManagerInitialize = false
WindowsAppSdkUndockedRegFreeWinRTInitialize = false
WindowsAppSdkAutoInitialize = false
```

`src/bootstrap.cpp` 与 `src/main.cpp` 改为显式调用：

```cpp
MddBootstrapInitialize2(WINDOWSAPPSDK_RELEASE_MAJORMINOR, // 0x00010008 (1.8)
    WINDOWSAPPSDK_RELEASE_VERSION_TAG_W,                 // L""
    minVersion,                                          // 8000.616.304.0
    MddBootstrapInitializeOptions_None);                 // 0：无 ShowUI、无 DebugBreak、无 FailFast
```

顺序为：只读 CLI → 单实例 → 目录可写/设置 → PerMonitorV2 DPI → `MddBootstrapInitialize2` → 成功后才进入 `runWinUiHost`（STA `winrt::init_apartment` → `Application::Start`）→ 退出后 `winrt::uninit_apartment` → `MddBootstrapShutdown()`。

如果 Runtime 缺失或版本低于 `8000.616.304.0`：

- `MddBootstrapInitialize2` 返回失败 HRESULT（`Microsoft.WindowsAppRuntime.dll` 在 `Bootstrap.dll` 中是**延迟加载**导入，失败发生在显式调用处，而不是 Windows 加载器阶段）；
- `MessageBoxW` 显示明确中文错误（`无法加载共享 Windows App SDK 1.8 Runtime（HRESULT 0x...）`，说明最低框架版本、手动安装要求、不会自动下载/安装、不会请求 UAC，以及 `--scan`/`--verify-agent` 不依赖该共享 Runtime）；
- 返回退出码 `1`，释放互斥体；**不会构造或启动 Controller，不会附加或修改任何 Agent，也不会打开 WinUI 窗口**。

本机已安装的 `Microsoft.WindowsAppRuntime.1.8` 包版本包括 `8000.806.2252.0`、`8000.836.2153.0`、`8000.921.1539.0`、`8000.946.1701.0`、`8000.994.2142.0`（x64），全部满足最低版本 `8000.616.304.0`。Bootstrapper 会选择兼容的最新 1.8 包。

## 3. 构建系统：CMake/Ninja + 官方 MSBuild XAML 任务

本机 Visual Studio 18 安装了 MSVC `v145`、SDK `10.0.28000.0`、MIDLRT、`cppwinrt` 和 NuGet 还原支持，但**没有安装 VS 的 UWP/C++ XAML 工作负载 targets**（`Microsoft.Windows.UI.Xaml.Cpp.Targets` 不存在）。

WinUI NuGet 包本身包含完整的 `CompileXaml` 任务和 `MarkupCompilePass1/2` 目标定义；`interop.targets` 注释也明确说明 `PrepareResourcesDependsOn` 只服务托管构建，原生 C++ 依靠 VS 的 UWP C++ XAML targets 挂接。因此项目提供了小型、纯 MSBuild 的编排文件 `ui/NativeXaml.targets`（约 100 行，声明式 MSBuild XML，不是运行时代码）：

1. `ResolveReferences` 与 `ComputeReferenceCLInput` 填充 `ReferencePath` 和 `WinMDReferenceToCompile`（否则 XAML 编译器报 `WMC1007` 或 `FoundationContract` 无法解析）；
2. 原生 `_Midl` 先运行：CppWinRT 的 `BeforeMidlCompileTargets` / `ComputeMidlInputsTargets` 写入并加入 `XamlMetaDataProvider.idl`，`AfterMidlTargets` 运行 `mdmerge` 并把合并后的项目 `.winmd` 复制到 `OutDir`；
3. `BnpXamlPass1` 执行官方 `MarkupCompilePass1`，产出 `*.xaml.g.h` 与 `XamlTypeInfo.Impl.g.cpp`；
4. `BnpXamlPass2` 执行官方 `MarkupCompilePass2`（`XamlLanguage=CppWinRT`、`EnableWin32Codegen=true`、`ManagedAssembly=false` 在 `Microsoft.Cpp.props` **之前**设置，使 `XamlFeatureControlFlags` 静态求值包含 Win32 codegen），产出 `*.xaml.g.hpp` 和 `XamlTypeInfo.g.cpp`；
5. `GetPriIndexName` 设 `PriIndexName` 为空，使生成 URI 为根相对的 `ms-appx:///App.xaml` 和 `ms-appx:///MainWindow.xaml`（而不是 `ms-appx:///BNetPatcher/...`）；
6. 为每个页面生成 3 行包装 `.cpp`（`pch.h` → 对应 `.xaml.h` → `.xaml.g.hpp`），并为 `XamlTypeInfo.g.cpp`、`XamlTypeInfo.Impl.g.cpp` 各生成包含全部 `.xaml.h` 的独立包装 `.cpp`（满足生成代码 `static_assert` 的“先包含实现头”要求）。包装项使用普通 `ClCompile` 元数据（**不**设置 `CompilerIteration=XamlGenerated`，因为 VC 的 `ComputeCLOutputs` 和正常 `CL` 分支会忽略该迭代标记）并设独立 `ObjectFileName` 目录（避免覆盖用户 `App.xaml.obj`）；
7. 编译宏 `DISABLE_XAML_GENERATED_MAIN` 和 `_VSDESIGNER_DONT_LOAD_AS_DLL` 关闭 XAML 编译器自带的 `wWinMain` 与 VS 设计器 DLL 导出，由项目自己的 `wWinMain` 管理生命周期；
8. `CopyGeneratedXaml` 把松散 `.xbf` 复制到 `OutDir`；XAML 编译器同时生成 `<TargetName>.pri`（即 `BNet-Patcher.pri`），无需外部 `makepri` 步骤；
9. 链接时链接 CMake 产出的 `bnp_core.lib`（`/MT`），MSBuild 项目关闭 `WholeProgramOptimization` 并使用相同静态运行库，PCH 仅用于 `ui/` 下的 UI `.cpp`，`src/` 下的引擎文件保持原样且 `PrecompiledHeader=NotUsing`。

### 3.1 CMake 统一入口

- 仍执行 `& .\scripts\build.ps1 -Configuration Release`（或 `Debug`）。
- `build.ps1` 从同一 Visual Studio 安装定位 `MSBuild.exe` 与 `Platforms\x64\PlatformToolsets`（本机解析为 `v145`），传给 CMake。
- CMake 配置阶段执行一次 MSBuild `Restore`（获取 Foundation 头文件与 `Bootstrap.lib` 以编译 `bnp_bootstrap_tests`）。
- Ninja 自定义命令通过 `cmake/RunMsBuild.cmake` 运行 MSBuild `Restore` 和 `Build`：完整 stdout/stderr 保存到 `build/native/winui-logs/`，成功时只打印摘要行，失败时完整输出日志并让构建失败。
- `cmake/StageWinUiApp.cmake` 使用**允许列表**重建干净的 `build/native/app/` 目录（不把 PDB、中间 `.winmd` 或 WebView2 文件带进去），同时把运行所需的同名文件同步到 `build/native/` 根目录供直接运行。
- Ninja 依赖声明包含 `bnp_core`、负载和源文件，二次构建时 Ninja 完全跳过 MSBuild（已实测第二次构建只检查外部负载项目并执行 `copy_if_different`，MSBuild 未运行）。

### 3.2 PRI / XBF 与 x86 插件外置的决定

`06-decisions.md` 与 `05-roadmap.md` 允许“内嵌/同目录 x86 插件”以及由后续原型决定“PRI/XBF 是否外置”。原型实测后确认采用**同目录外置**：

- `agent-hook-x86.dll` 直接放在 EXE 同目录（无需资源提取和运行时哈希释放逻辑）；
- `App.xbf`、`MainWindow.xbf` 和 `BNet-Patcher.pri` 直接放在 EXE 同目录，外置 `.xbf` 与 `.pri` 配合在实测中正确加载全部控件；
- 不在运行时向 `state/` 释放任何文件。

## 4. 实测体积与依赖

### 4.1 `build/native/app/` 干净发布目录（Release，2026-12-23 实测）

| 文件 | 字节数 |
|---|---:|
| `BNet-Patcher.exe` | 1,076,736 |
| `agent-hook-x86.dll` | 148,480 |
| `Microsoft.WindowsAppRuntime.Bootstrap.dll` | 399,928 |
| `App.xbf` | 692 |
| `MainWindow.xbf` | 3,454 |
| `BNet-Patcher.pri` | 5,024 |
| `signatures/agent-9922.json` | 2,783 |
| **合计（7 个文件，2 个目录）** | **1,637,097（约 1.561 MiB / 1,598.73 KiB）** |

其中：

- 核心 EXE + x86 插件 = `1,225,216` 字节（约 1.17 MiB）；此前 Win32 开发版两者合计约 0.87 MiB，WinUI/C++/WinRT 界面本身只增加约 304 KiB。
- PRI + XBF 合计仅 `9,170` 字节（约 9 KiB）。
- `Bootstrap.dll` 是 399,928 字节的本地引导 DLL（不是完整 WinUI 框架）；框架本体由共享 `Microsoft.WindowsAppRuntime.1.8` 提供，**不计入也不复制进**应用目录。
- 相比提交 `2ece858` 的 Frida + Win32 版本（104,155,648 字节，约 99.33 MiB），当前应用目录缩小到约 **1.57%**。
- 运行后程序会在同目录生成 `settings.json`（默认约 170 字节）以及 `logs/`、`state/`、`backups/`（用户运行数据，不属于静态发布文件）。

研究预算 `2–8 MiB` 为估算区间，实测 `1.56 MiB` 低于该区间，满足“小型应用目录”目标，且未使用 UPX 或任何压缩。

### 4.2 二进制依赖（`dumpbin` 实测）

- `BNet-Patcher.exe` 导入：`bcrypt.dll`、`COMCTL32.dll`、`SHELL32.dll`、`ole32.dll`、`OLEAUT32.dll`、`USER32.dll`、`GDI32.dll`、`ADVAPI32.dll`、`KERNEL32.dll` 和两个 WinRT API Set（`api-ms-win-core-winrt-l1-1-0.dll`、`api-ms-win-core-winrt-error-l1-1-1.dll`），以及本地 `Microsoft.WindowsAppRuntime.Bootstrap.dll`。
- **不导入** `MSVCP140.dll`、`VCRUNTIME140.dll`、`VCRUNTIME140_1.dll`（MSVC 运行库为静态 `/MT`）；**不导入** `Microsoft.UI.Xaml.dll`、`Microsoft.WindowsAppRuntime.dll` 或任何 Frida/JS DLL。
- `Microsoft.WindowsAppRuntime.Bootstrap.dll` 静态只依赖系统 API Set/UCRT，`Microsoft.WindowsAppRuntime.dll` 位于**延迟加载**段（实测 `dumpbin /imports` 的 delay load 段）。
- 清单由 MSVC 链接器嵌入（`level='asInvoker' uiAccess='false'`），DPI 感知为 PerMonitorV2（实测 `GetAwarenessFromDpiAwarenessContext` 返回 `2` = `DPI_AWARENESS_PER_MONITOR_AWARE`）。

### 4.3 用户运行要求

目标机器需要：

1. Windows 10 1809（`10.0.17763.0`）或更高版本（代码 `TargetPlatformMinVersion` 设为 `10.0.17763.0`）；
2. 已安装共享 **`Microsoft.WindowsAppRuntime.1.8` x64 Runtime**（最低框架版本 `8000.616.304.0`）；
3. 完整复制 `app/` 目录内容（EXE、`agent-hook-x86.dll`、引导 DLL、两个 `.xbf`、`.pri` 和 `signatures/`），不能只复制 EXE。

缺少第 2 项时明确报错退出，不自动下载、安装或请求 UAC。

## 5. 原生托盘桥与 WinUI 消息泵集成要点

实现中验证了两个重要事实：

1. **`HWND_MESSAGE` 消息专用窗口与 WinUI 消息泵不兼容 `PostMessage` 派发。** 最初沿用 `CreateWindowExW(..., HWND_MESSAGE, ...)` 时，`SendMessage`（跨线程同步直达窗口过程）可以工作，但 `PostMessage` 投递的托盘回调（`WM_TRAY_CALLBACK`）和菜单命令（`WM_COMMAND`）未被 WinUI 的消息循环分发到窗口过程——这会直接导致真实 Explorer 托盘单击和右键菜单失效。
   改为**隐藏的普通顶层工具窗口**（父窗口 `nullptr`、扩展样式 `WS_EX_TOOLWINDOW`、不带 `WS_VISIBLE`、类名仍为 `BNet-Patcher.MessageWindow`、标题仍为 `BNet-Patcher`）后，`PostMessage` 的托盘单击、菜单打开、菜单退出全部被 WinUI 消息泵正确分发，`FindWindow` 和 `EnumWindows` 也都能找到它。
2. **窗口隐藏/显示使用 HWND 子类化（`SetWindowSubclass`）与 `AppWindow` 配合。** 子类过程在 `!allowClose_` 时拦截 `WM_CLOSE` 调用 `ShowWindow(SW_HIDE)` 并返回 0；真正退出时 `UiSession::requestExit()` 先停止 Controller（等待钩子 detach）并关闭托盘，再置 `allowClose_ = true`、调用 `Window.Close()`、`Application::Current().Exit()` 和 `PostQuitMessage(0)`。正常启动隐藏使用 `AppWindow.Hide()` 和 `ShowWindow(SW_HIDE)`，显示使用 `AppWindow.Show()` + `SW_SHOW`/`SW_RESTORE` + `SetForegroundWindow`。

## 6. 本轮验证证据

所有测试均在本机非交互附加、不启动游戏、不启动 Battle.net、不下载语言包的条件下完成。

### 6.1 构建与 CTest

- `scripts/build.ps1 -Configuration Release`：成功；CTest **4/4 通过**：
  - `bnp_unit_tests`
  - `bnp_native_injection`（另单独连续运行 20 次跨位数注入全部通过）
  - `bnp_native_policy`（含合成 `effectiveHook` 测试）
  - `bnp_bootstrap`（新增）
- 独立目录 `build/debug-check` 的 `Debug` 构建（`MultiThreadedDebug`）：成功，CTest 4/4 通过；该 Debug 暂存目录运行 `smoke-tray.ps1` 同样通过（测试后已清理临时 Debug 构建目录）。
- 二次 `cmake --build`：Ninja 未重新触发 MSBuild 构建，确认增量构建有效。

### 6.2 Runtime / Bootstrapper 测试（`bnp_bootstrap_tests`）

- 注入 `HRESULT_FROM_WIN32(APPMODEL_ERROR_NO_PACKAGE)`（`0x80073D54`）与 `E_FAIL`（`0x80004005`）：
  - 返回 `initialized == false` 并保留原 HRESULT；
  - 错误文本包含 `Windows App SDK 1.8`、`Microsoft.WindowsAppRuntime.1.8`、`不会自动下载`、`不会请求管理员权限`、`UAC`、最低框架版本和格式化 HRESULT；
  - 断言传给初始化函数的参数为版本 `0x00010008`、空 tag、最低版本 `WINDOWSAPPSDK_RUNTIME_VERSION_UINT64`（`8000.616.304.0`）和严格 `MddBootstrapInitializeOptions_None`（没有 `ShowUI`、`DebugBreak`、`FailFast`）。
- 注入 `S_OK`：返回 `initialized == true`，错误为空。
- **真实 `MddBootstrapInitialize2`**（本机已装 1.8 Runtime）：返回成功并正常 `MddBootstrapShutdown`。
- **真实 `MddBootstrapInitialize2` 失败路径**：不卸载用户机器上的 Runtime，改为传入不可能满足的最低版本（`Major = 60000`）且 `options = None`，真实 Bootstrapper 返回失败 HRESULT **`0x80670016`**，`initialized == false` 且生成包含 `0x80670016` 的明确中文错误。

边界说明：未为了测试卸载系统共享 Runtime，也未在自动化中点击真实错误弹窗（测试中 `showErrorDialog = false` 验证逻辑与文本，代码中的弹窗分支使用同一字符串与标准 `MB_OK | MB_ICONERROR` 原生对话框）。物理无 Runtime 机器上的弹窗外观尚未做人工截图验收。

### 6.3 WinUI 托盘、窗口、DPI 与 UIA 冒烟（`smoke-tray.ps1`）

- 冒烟脚本从 `build/native/app/` 整目录复制（验证干净发布目录本身自足），在暂停配置下运行。
- 在 PowerShell 7 和系统自带 **Windows PowerShell 5.1**（`powershell.exe -File`）下均通过，并显式使用 `-Encoding UTF8` 读取无 BOM UTF-8 JSON（避免 PS 5.1 按 GBK 解码中文吞掉引号）。
- 实测通过项：
  - 干净目录 7 个必需文件全部存在；暂停状态为 `gray`，Agent 状态 `paused`，无受保护产品，日志无 `agent_attached`/`product_protected`/`agent_attach_error`；
  - `Shell_NotifyIconGetRect` 返回 `HR = 0` 且屏幕矩形非空（托盘图标真实存在于 Shell 通知区域）；
  - 窗口样式含 `WS_THICKFRAME` 和 `WS_MAXIMIZEBOX`；DPI 感知为 `2`（PerMonitor Aware），本机窗口 DPI 实测为 `168`（175% 缩放）；
  - 异步 `PostMessage` 模拟托盘左键单击能打开窗口；`WM_CLOSE` 只隐藏不退出；第二实例退出码为 `0` 且重新聚焦窗口；`PostMessage` 的菜单 `ID_OPEN (1001)` 和 `ID_TRAY_EXIT (1007)` 均能执行；
  - 实际 `SetWindowPos` 缩放到 `960x680` 和 `1360x900` 均精确生效；UIA 在两个尺寸下均读到 6 个列标题和 6 个产品行（含 `ProductRow_wow`、`ProductRow_wow_classic_titan` 等 AutomationId），6 个表头宽度均大于 0 且不超出窗口右边界；`Header_Status` 和 `Header_Error` 的相对 X 坐标随窗口变宽而显著右移（按比例列宽）；
  - 请求缩到 `300x200` 时被最小尺寸限制拦截；
  - UIA 确认 4 个按钮恰好为预期控制器按钮、无包含“语言”字样的按钮，底部暂停提示可见；
  - 菜单退出在 10 秒内完成、退出码为 `0`，消息窗口销毁、无残留进程；
  - `Run` 注册表值测试前后完全不变，控制器未尝试任何 Agent 附加。

### 6.4 内存引擎回归（WinUI 构建下真实 Agent 9922）

更新后的 `smoke-agent.ps1` 从 `app/` 复制应用，三种模式全部通过：

- 晚附加：`ready`、正常 detach、Agent 存活，两个 CN 产品为 `waiting`；
- 早期附加：两个目标产品（`wow_classic_titan`、`wow`）对象层保护生效（`ProtectedCount = 2`，层为 `overlay`），正常 detach，Agent 存活；
- 控制器崩溃恢复：强杀首个控制器后看门狗清理，第二个控制器重新接管同一 Agent（运行时序言校验通过），正常退出后 Agent 存活。

### 6.5 CLI、签名与文件完整性

- Agent 9922 真实磁盘签名验证及单字节/签名包篡改拒绝：`bnp_tests.exe` 全部通过。
- `test-cli.ps1 -RequireLocalBaseline` 通过：六产品（Retail/Titan 为 CN PATCH，其余四个为全球版 `SKIP_GLOBAL`），Titan 固定 10 语言全 `mask=3` 且不含 `itIT`，Retail 保留自身 11 语言，非法参数拒绝。
- CLI 不依赖共享 Runtime 初始化：在只有 `BNet-Patcher.exe` 和 `Microsoft.WindowsAppRuntime.Bootstrap.dll`（无 `.xbf`、`.pri`、负载 DLL）的目录中，`--scan` 与 `--verify-agent` 均返回 `0`。单独复制裸 EXE（连本地引导 DLL 都没有）会在进程加载阶段失败（`0xC0000135`），所以分发时必须保留同目录引导 DLL。
- 14 份 `.build.info`、Agent EXE、`Agent.dat` 和官方 Product Config 的 SHA-256 前后变化数为 **0**。
- `product.db` 可能被 Agent 自身写入元数据，未回写官方数据库；前后逐项比较六产品的 Product、版本、Build Key、区域、类型、installed/supported/display/effectiveDisplay、CN 额外标签和 Product Config 哈希，语义差异为空（`[]`）。
- 测试结束后 `BNet-Patcher`、`Agent`、`Battle.net` 和无害注入测试进程残留数均为 `0`，`Run` 启动项为空（默认手动启动）。

## 7. 构建与复现命令

```powershell
& .\scripts\build.ps1 -Configuration Release

# 只读诊断（不进入 WinUI / Bootstrapper）
& .\scripts\test-cli.ps1 `
  -AgentPath 'C:\ProgramData\Battle.net\Agent\Agent.9922\Agent.exe' `
  -RequireLocalBaseline

# WinUI 托盘 / 窗口 / DPI / UIA 冒烟
& .\scripts\smoke-tray.ps1 -RequireLocalBaseline

# 受控临时 Agent 9922 回归（已有 Battle.net/Agent/WoW 运行时脚本会拒绝执行）
& .\scripts\smoke-agent.ps1
& .\scripts\smoke-agent.ps1 -EarlyAttach
& .\scripts\smoke-agent.ps1 -CrashController
```

构建目录约定：

- `build/native/`：CMake Ninja 主构建目录（不要覆盖根 `build/` 下另一套 Visual Studio 缓存）。
- `build/native/app/`：干净的发布布局目录，用于复制分发和体积统计。
- `build/native/winui-obj/`、`build/native/winui-bin/`、`build/native/winui-logs/`：MSBuild 中间目录、原始链接输出和 MSBuild 日志（`winui-bin/` 含 `.pdb`，不要整目录分发）。

## 8. 仍未完成的发布门槛

- 真实 Agent 自然触发的有效输出（`effectiveHook`）读取与掩码验收（目前有效输出仍只有合成测试）。
- 真实 CN 战网 UI 三字段、语言安装/选择/移除/重装及 NGDP 更新；多个 CN 产品端到端保护。
- 至少一个真实新高版本游戏补丁的完整更新保留验收。
- 未来 Agent 版本样本与签名迁移；原生插件在不同系统补丁与杀软环境下的兼容性评估。
- 在物理未安装共享 Runtime 的干净机器（或虚拟机）上人工确认一次缺少 Runtime 时的错误弹窗文案与退出码（逻辑与真实失败 HRESULT 已在本轮验证）。
