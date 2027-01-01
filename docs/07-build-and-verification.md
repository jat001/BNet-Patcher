# 构建系统、部署规格与验证状态

## 1. 编译环境与工具链要求

### 1.1 必需工具链组件

本项目仅使用 CMake/Ninja 驱动下的 MSVC 原生编译与**微软官方 MSBuild C++ XAML targets** 流水线，不提供任何手写 XAML 编译编排或非官方回退路径。构建主机需具备以下 6 类文件级依赖：

1. **MSVC C++ x64 / x86 编译工具集**（`VC.Tools.x86.x64`，支持 Visual Studio 2022 `v143` 或 Visual Studio 18 `v145`）；
2. **CMake 3.24+ 与 Ninja**（随 VS `VC.CMake.Project` 提供或系统安装）；
3. **完整 Windows 10 / 11 SDK**（含 `Include`、`Lib` 与 `UnionMetadata`）；
4. **MSBuild 主程序**（`MSBuild\Current\Bin\MSBuild.exe`）；
5. **NuGet 还原 targets**（`Common7\IDE\CommonExtensions\Microsoft\NuGet\NuGet.targets`）；
6. **微软官方 MSBuild C++ XAML targets 与 Windows Store 平台属性**：
   - `MSBuild\Microsoft\WindowsXaml\v*\Microsoft.Windows.UI.Xaml.CPP.Targets`（由 `Microsoft.VisualStudio.Windows.Build` VSIX 提供）；
   - `MSBuild\Microsoft\VC\v*\Application Type\Windows Store\10.0\Default.props` 及 `Platforms\x64\Platform.props`（由 `VC.MSBuild.*.UWP` 提供）。

注：本项目采用 `AppContainerApplication=false`、`Link.AppContainer=false` 与静态 CRT（`/MT`、`/MTd`），MSBuild `ComputeCrtSDKReference` 目标不会生成任何 `@(SDKReference)`，因此编译不依赖也不检查 `Microsoft.VCLibs.Desktop` Extension SDK。

### 1.2 自动化依赖检测与最小闭包安装

依赖检测、VS 实例枚举与组件依赖闭包计算统一维护在 `scripts/build-deps-common.ps1` 中，由 `scripts/install-build-deps.ps1` 与 `scripts/build.ps1` 共享调用：

- **一键检测与按需补装（推荐）**：

  ```powershell
  # 仅预览缺失项与最小安装计划（只读，不下载、不提权）
  pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1 -DryRun

  # 检测缺失项并在确认后调用微软官方安装器补装（加 -Yes / -Y 免确认）
  pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1
  ```

  - 脚本按目标实例 `productArch`、主机兼容架构集与已安装语言包过滤 VS `catalog.json` 变体，精确计算非 Optional / 非 Recommended 最小依赖闭包。
  - 当仅缺少官方 XAML targets 时，自动选用 **`Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging`**（`catalog.json` 中 `type = "Component"`，可通过官方 `setup.exe modify --add` 直接安装；在已装基础 MSVC + CMake + Windows SDK 的 x64 实例上净增 59 个包 ID / 53 个下载包，增量下载约 **348.67 MiB**，不拉入 C# Roslyn、.NET Framework 4.8 SDK 或 ClickOnce）。若系统尚无任何 VS 实例，则下载经签名校验的 `vs_BuildTools.exe` 安装完整最小工具链并集（约 1.80 GiB）。
  - 确认执行实际安装且当前终端未提权时，脚本仅对官方安装器子进程通过 `runas` 请求一次 UAC 提权（原终端保留交互与验证输出；依赖已就绪、`-DryRun` 或用户取消时不弹 UAC；拒绝 UAC 返回 `1223` 并立即中止）。
- **手动命令行或图形界面备选**：
  - 官方命令行（需先关闭已打开的 VS Installer 窗口）：

    ```powershell
    & "C:\Program Files (x86)\Microsoft Visual Studio\Installer\setup.exe" modify `
      --installPath "C:\Program Files\Microsoft Visual Studio\18\Enterprise" `
      --add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging --passive
    ```

  - VS Installer 图形界面（「单个组件」页默认隐藏 `isUiGroup=True` 的 `ComponentGroup.MSIX.Packaging`）：可勾选 **`.NET WinUI 应用开发工具`**（`Microsoft.VisualStudio.Component.WindowsAppSdkSupport.CSharp`），装完后官方 C++ XAML targets 路径完全相同，但会连带拉入 C#/.NET 子组件（增量下载约 1.78 GiB，安装器预览总空间约 8.05 GB）。
- **构建前只读预检**：`scripts/build.ps1` 在编译前执行同一套依赖校验；若存在缺失项，仅打印缺失明细与安装命令指引并以 `throw` 终止，**绝不自行调用安装器或修改用户的 VS 环境**。

### 1.3 脚本宿主与编码规范

- 所有 `scripts/*.ps1` 默认面向 **`pwsh`（PowerShell 7+）**，同时完整兼容 **Windows PowerShell 5.1**（禁用 PS 7 专属语法与 `utf8NoBOM` 枚举，无 BOM UTF-8 输出统一通过 `[System.IO.File]::WriteAllText(..., [System.Text.UTF8Encoding]::new($false))` 写入）。
- 构建与测试脚本输出、`CMakeLists.txt` 及 `cmake/*.cmake` 消息固定使用纯 ASCII 英文，不随系统语言或应用 `ui_language` 变化。
- 全仓文本文件遵循 `.editorconfig`（LF 换行、4 空格缩进、末尾单换行）；仅 `scripts/*.ps1` 采用 `utf-8-bom` 以保证 PS 5.1 正确解析，其余文件一律为无 BOM `utf-8`。

## 2. 构建流水线与外部依赖锁定

### 2.1 代码与 NuGet 依赖清单

构建过程仅在首次配置与还原阶段拉取以下显式锁定哈希的开源库与微软官方 NuGet 包：

| 依赖名称 | 版本 | 获取机制 | 用途与校验方式 |
|---|---|---|---|
| `nlohmann/json` | `3.12.0` | CMake `FetchContent` | JSON 解析与序列化（SHA-256: `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa`） |
| `Microsoft Detours` | `4.0.1` | CMake `FetchContent` | x86 插件进程内函数拦截，源码静态编译链接（SHA-256: `75df7f1f084acaf83c3b96a90328e93823c2506a97363d50556f1ee700c81f68`） |
| `Microsoft.Windows.CppWinRT` | `2.0.250303.1` | MSBuild NuGet（`packages.lock.json`） | C++/WinRT 头文件投影与 `Midl`/`mdmerge` 编译支持 |
| `Microsoft.WindowsAppSDK.Runtime` | `1.8.250907003` | MSBuild NuGet（`packages.lock.json`） | Windows App SDK 1.8 版本常量与运行时引用元数据 |
| `Microsoft.WindowsAppSDK.WinUI` | `1.8.250906003` | MSBuild NuGet（`packages.lock.json`） | WinUI 3 头文件、`.winmd` 与官方 XAML 标记编译器 |
| `Microsoft.WindowsAppSDK.Foundation` | `1.8.250906002` | MSBuild NuGet（`packages.lock.json`） | MRT 资源头文件、Bootstrapper 导入库及本地 `Bootstrap.dll` |

注：`Microsoft.Web.WebView2 1.0.3179.45` 仅作为 `Microsoft.UI.Xaml.winmd` 元数据投影所需的编译期传递引用存在于 NuGet 锁文件中；应用代码不使用 WebView2，最终 EXE 不导入 `WebView2Loader.dll`，暂存脚本也将其严格排除在发布目录之外。

### 2.2 CMake + MSBuild 协同构建流程

执行标准构建命令：

```powershell
pwsh -ExecutionPolicy Bypass -File .\scripts\build.ps1 -Configuration Release
```

1. **主构建树（x64 CMake Ninja）**：编译静态核心库 `bnp_core.lib`（`src/` 核心逻辑与 i18n）及 CTest 原生测试可执行文件。
2. **Win32 载荷子构建（`ExternalProject_Add`）**：以 `-A Win32` 编译 `payload/`，产出 `agent-hook-x86.dll` 以及跨位数注入与策略测试载荷（`native-injection-probe.dll`、`native-test-target.exe`、`native-policy-tests.exe`）。
3. **WinUI 3 前端编译（`cmake/RunMsBuild.cmake`）**：调用 MSBuild 编译 `ui/BNet-Patcher.WinUI.vcxproj`（`ApplicationType=Windows Store`、`AppContainerApplication=false`、`WindowsPackageType=None`、`DesktopCompatible=true`），驱动官方 `MarkupCompilePass1/Pass2` 与 `MakePri` 生成 `BNet-Patcher.exe`、`App.xbf`、`MainWindow.xbf` 和根相对索引 `BNet-Patcher.pri`，静态链接 `bnp_core.lib`。
4. **允许列表纯净暂存（`cmake/StageWinUiApp.cmake`）**：每次构建清空并严格按 7 文件白名单重建 `build/app/`，过滤掉 `.pdb`、中间 `.winmd` 与 NuGet 传递副本。

### 2.3 固定构建目录约定

| 路径 | 用途 | 约束规则 |
|---|---|---|
| `build/` | 唯一 CMake Ninja 主构建目录 | 严禁混用 Visual Studio 生成器缓存，不向此根目录复制应用 EXE/DLL |
| `build/app/` | **唯一干净便携运行/分发暂存目录** | 仅含白名单 7 文件；每次暂存整体重建，勿在此目录长期存放个人配置或账号快照 |
| `build/bin/`、`build/lib/` | 原生 CTest 测试程序与 `bnp_core.lib` | 由 CMake `CMAKE_RUNTIME_OUTPUT_DIRECTORY` / `ARCHIVE_OUTPUT_DIRECTORY` 统一管理 |
| `build/payload-build/` | x86 Win32 插件与测试靶子构建目录 | `<Config>/` 下存放 `agent-hook-x86.dll`、`detours.lib` 及 x86 测试程序 |
| `build/winui-obj/`、`build/winui-bin/`、`build/winui-logs/` | MSBuild 中间对象、原始链接输出与编译日志 | `winui-bin/` 含调试符号与编译期中间文件，不可直接作为发布目录分发 |
| `build/test-output/` | 自动化测试隔离工作目录 | 所有 CLI 与冒烟脚本必须将 `build/app/` 复制到此处子目录运行，保持 `build/app/` 纯净 |

## 3. 便携部署规格与二进制特征

### 3.1 `build/app/` 发布文件清单（Release 实测）

| 相对路径 | 大小（字节） | 说明 |
|---|---:|---|
| `BNet-Patcher.exe` | `1,479,680` | x64 主程序（含内嵌 `app.ico`、`app.manifest`、静态 CRT `/MT`、控制器与双语 i18n） |
| `Microsoft.WindowsAppRuntime.Bootstrap.dll` | `399,928` | Windows App SDK 1.8 本地引导 DLL（`Microsoft.WindowsAppRuntime.dll` 为延迟加载） |
| `agent-hook-x86.dll` | `148,480` | x86 Agent 进程内插件（含静态 Microsoft Detours 4.0.1 与静态 CRT `/MT`） |
| `BNet-Patcher.pri` | `13,088` | MRT 编译资源索引 |
| `MainWindow.xbf` | `11,515` | 主窗口二进制 XAML |
| `App.xbf` | `692` | 应用级二进制 XAML |
| `signatures/agent-9922.json` | `2,783` | Agent `2.42.2.9922` 签名与布局适配包 |
| **合计（7 个文件）** | **`2,056,166`** | **约 `1.961 MiB`（`2,007.97 KiB`），未使用 UPX 或任何二进制压缩** |

### 3.2 导入表与目标系统要求

- **PE 导入表（`dumpbin /dependents` 验证）**：`BNet-Patcher.exe` 仅导入系统 DLL（`KERNEL32.dll`、`USER32.dll`、`GDI32.dll`、`SHELL32.dll`、`ADVAPI32.dll`、`COMCTL32.dll`、`ole32.dll`、`OLEAUT32.dll`、`bcrypt.dll`、`CRYPT32.dll`、WinRT 核心 API Set）与同目录 `Microsoft.WindowsAppRuntime.Bootstrap.dll`；`winsqlite3.dll` 为按需 `LoadLibraryExW(LOAD_LIBRARY_SEARCH_SYSTEM32)` 动态加载。不依赖 VC++ Redistributable（无 `MSVCP140.dll` / `VCRUNTIME140.dll`）。
- **嵌入清单属性**：`requestedExecutionLevel = asInvoker`（`uiAccess="false"`）、`dpiAwareness = PerMonitorV2`、`TargetPlatformMinVersion = 10.0.17763.0`。
- **运行环境要求**：
  1. Windows 10 版本 1809（Build `17763`）或更高版本（x64）；
  2. 已安装共享 **`Microsoft.WindowsAppRuntime.1.8` x64 Runtime**（最低框架版本 `8000.616.304.0`）；
  3. 完整携带 `build/app/` 全部 7 个文件置于普通用户可写目录运行。

## 4. 自动化测试与复现规程

所有测试脚本均支持在 `pwsh`（默认）与 `powershell.exe`（5.1）双宿主下执行，且均在 `build/test-output/` 隔离副本中运行：

### 4.1 单元测试与离线二进制校验（CTest）

```powershell
# 构建并自动运行全部 5 项 CTest 测试目标
pwsh -ExecutionPolicy Bypass -File .\scripts\build.ps1 -Configuration Release

# 可选：额外传入本机真实 Agent 9922 样本执行磁盘 PE 正向与篡改负向校验（纯只读，不启动 Agent）
& .\build\bin\bnp_tests.exe .\signatures 'C:\ProgramData\Battle.net\Agent\Agent.9922\Agent.exe'
```

5 项 CTest 目标覆盖范围：

- `bnp_unit_tests`：产品 DB / `.build.info` / Product Config 解析、区域判定、共享 Build Key 与账号标签抗误判、Titan 与非 Titan 策略、掩码合并、设置迁移备份、日志脱敏轮转、双语 i18n 表完整性、PE 签名与调用链校验。
- `bnp_account_tests`：MurmurHash2 哈希向量、DPAPI 快照封装与防篡改、活跃账号窗口推断、临时库真实系统 `winsqlite3.dll` 只读校验、国服 ↔ 国际服 `Services` 三键互切往返、`target_region_unknown` 零副作用失败关闭、快照删除与切走自动刷新边界、中英文消息即时重译。
- `bnp_native_injection`：x64 控制器向隔离 x86 靶进程解析导出表并连续 20 次注入/通信/卸载探针。
- `bnp_native_policy`：x86 合成 `ProductConfiguration`、`AgentString`/向量、继承哨兵态 `+0x2DC`、Titan 10 语言写入、非 Titan 掩码恢复与非法布局拒绝。
- `bnp_bootstrap`：`MddBootstrapInitialize2` 参数契约（`0x00010008`、`options = None`）、模拟与真实高版本失败 `HRESULT` 双语错误生成及本机 1.8 Runtime 真实初始化/关闭。

### 4.2 只读命令行与界面/进程冒烟测试

```powershell
# 1. 只读 CLI 扫描与 Agent 离线校验（不触发单实例或 WinUI Runtime 初始化）
pwsh -ExecutionPolicy Bypass -File .\scripts\test-cli.ps1 `
  -AgentPath 'C:\ProgramData\Battle.net\Agent\Agent.9922\Agent.exe'

# 2. WinUI 托盘、窗口缩放、PerMonitorV2 DPI、UIA 控件契约与双语界面冒烟（暂停态，不附加 Agent）
pwsh -ExecutionPolicy Bypass -File .\scripts\smoke-tray.ps1 -UiLanguage zh-CN
pwsh -ExecutionPolicy Bypass -File .\scripts\smoke-tray.ps1 -UiLanguage en-US

# 3. 受控临时 Agent 9922 内存引擎回归（当系统已有 Battle.net / Agent / WoW 运行时脚本自动拒绝执行）
pwsh -ExecutionPolicy Bypass -File .\scripts\smoke-agent.ps1                  # 晚附加、等待态与正常卸载
pwsh -ExecutionPolicy Bypass -File .\scripts\smoke-agent.ps1 -EarlyAttach     # 早期对象层多产品保护
pwsh -ExecutionPolicy Bypass -File .\scripts\smoke-agent.ps1 -CrashController # 控制器强杀看门狗清理与二次接管
```

注：凡涉及界面布局、控件结构或文本渲染逻辑的修改，除运行 `smoke-tray.ps1` UIA 断言外，还必须在隔离目录对 `zh-CN` 与 `en-US` 真实渲染窗口（默认尺寸、最小尺寸与弹窗，移开光标消除 `ToolTip` 遮挡）进行屏幕截图并人工核对视觉效果，防止出现 UIA 无法检出的网格叠字或选择框 `ContentPresenter` 空白。

## 5. 验证状态矩阵与发布门槛

严格区分已在自动化/受控隔离环境验证的能力与尚待真实用户会话完成的发布验收门槛：

### 5.1 已完成验证范围

| 验证领域 | 当前证据级别 |
|---|---|
| 构建、静态链接依赖、7 文件便携包与 Bootstrapper 成功/失败路径 | CTest 5/5、双宿主构建与 `dumpbin` 导入表实测通过 |
| 产品只读发现、CN/全球版分类、Titan 与非 Titan 策略及离线签名适配 | 单元测试、单字节篡改负向测试与本机多产品只读扫描通过 |
| 真实 Agent `2.42.2.9922` 早期配置对象层（`json_root` / `json_overlay`）多产品保护 | 受控临时 Agent 实测通过（Titan 扩展为固定 10 语言 `mask=3`，Retail 恢复自身 11 语言；磁盘官方缓存与 `.build.info` SHA-256 零变化） |
| 真实 Agent 晚附加加载/正常卸载与控制器崩溃看门狗恢复 | 受控临时 Agent 实测通过（控制器被强杀后看门狗恢复原始函数序言，第二控制器再次校验序言并成功接管，Agent 全程存活） |
| 有效输出层（`effectiveHook`）向量恢复与掩码保留 | x86 合成 `ProductConfiguration` 单元测试通过 |
| WinUI 3 响应式布局、双语即时切换、模态循环防崩溃与账号切换核心状态机 | `bnp_account_tests`、双宿主双语 `smoke-tray.ps1`、模态退出专项 UIA 测试及真实窗口多状态截图核对通过 |

### 5.2 待完成的正式发布验收门槛

在以下项目全部于真实环境中验收通过前，仓库保持开发版状态，不得移除发布限制说明，也不得将受控隔离测试表述为端到端验收通过：

1. **真实 Agent 自然触发的有效输出层验收**：在正常战网客户端连接下自然触发 `effective_display`（`0x713C9`），确认晚附加首次状态读取自动由“等待产品状态读取”转为“已保护”且掩码无误。
2. **战网原生 UI 完整语言管理闭环**：对目标中国客户端在真实战网界面验证可用语言列表展示、勾选安装新语言、分别切换文本与语音语言并进入游戏角色界面、等待多个版本刷新周期保持不变、**用户主动取消勾选语言并确认正常卸载且不被保护逻辑强制补回**、再次勾选重装。
3. **多中国客户端并发端到端保护**：在同一真实战网会话下同时对多个中国 WoW 产品完成端到端保护与更新核对。
4. **真实新版本游戏补丁更新验收**：等待至少一个受保护中国客户端发布真实新版本 Build，验证版本检查、补丁下载应用、新 Build Key 更新与已选多语言标签完整保留。
5. **真实战网多账号（含国服 ↔ 国际服）免密往返实机确认**：在用户正常登录流程中完成多账号收录与跨服往返免密登录确认，并验证新 Agent 会话语言保护自动恢复。
6. **物理无共享 Runtime 环境弹窗确认与未来 Agent 样本迁移**：在未安装 `WindowsAppRuntime.1.8` 的干净系统或虚拟机中核对一次报错弹窗外观与退出码；待未来新版本 Agent 发布时验证签名包独立适配流程。

### 5.3 正式版发布准入核对单

- [ ] 全球版与 PTR/Beta 客户端全程零修改；
- [ ] 不创建测试游戏 UID，不关闭或暂停自动更新，不修改 `.build.info` 或官方缓存哈希；
- [ ] 不读取、解密或记录密码、明文令牌或 Cookie 内容（账号切换严格限于不透明 `UnifiedAuth` 密文槽位与白名单公共 Cookie 文件删除）；
- [ ] 多产品独立策略、用户主动移除语言不被撤销、至少一次真实新版本游戏更新全部实测通过；
- [ ] 未知 Agent 版本严格失败关闭并给出清晰状态提示。
