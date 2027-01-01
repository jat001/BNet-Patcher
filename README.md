# BNet-Patcher

BNet-Patcher 是一款面向《魔兽世界》中国客户端的 Windows 托盘工具，目标是恢复战网中的完整语言列表。语言包的安装、移除，以及文本和语音语言的选择，仍全部通过战网原生界面完成。

> **当前仍在开发中。** 开发版已具备全 C++ 原生内存保护、WinUI 3 状态窗口（共享 Windows App SDK 1.8 Runtime）、只读扫描和原生托盘，不再包含 Frida 或 JavaScript。尚未发布通过验收的正式 Windows 托盘程序。

## 运行依赖与目录（正式版）

- 需要系统已安装共享 **`Microsoft.WindowsAppRuntime.1.8` x64 Runtime**（最低框架版本 `8000.616.304.0`）。程序不自带完整 WinUI 框架，缺少 Runtime 时会显示明确错误并退出，不会自动下载、安装或请求 UAC。
- 程序采用小型便携目录：除 EXE 外还包含 `agent-hook-x86.dll`、本地引导文件 `Microsoft.WindowsAppRuntime.Bootstrap.dll`、WinUI 资源（`App.xbf`、`MainWindow.xbf`、`BNet-Patcher.pri`）和 `signatures/`。当前完整静态发布目录实测约 **1.96 MiB**；复制或移动时请携带整个目录内容，不要只复制单个 EXE。
- MSVC C++ 运行库静态链接，无需另行安装 VC Redist；系统内置 UCRT 即可。

## 使用方式（正式版）

1. 将完整应用目录放在可写的文件夹中并运行 `BNet-Patcher.exe`，无需安装 Windows 服务。
2. 正常启动并登录战网，在游戏的语言设置中安装、移除或选择语言。
3. 单击托盘图标查看 Agent 和各游戏的保护状态；右键图标打开菜单。状态窗口可调整大小并适配 DPI，关闭窗口只会隐藏到托盘。
4. 界面支持简体中文与英文，默认跟随 Windows 界面语言。可通过状态窗口右上角界面语言下拉框、托盘“界面语言 / Language”菜单，或 `settings.json` 中的 `"ui_language"`（`"auto"` / `"zh-CN"` / `"en-US"`）即时切换并自动保存；该设置只影响本工具界面文字，不影响游戏语言。
5. 如不再需要保护，可从菜单暂停或退出。停止保护后，后续战网更新可能重新应用官方语言限制。

## 从源码构建开发版

需要 MSVC C++ x64 工具集（本机为 Visual Studio 18 `v145`）、CMake/Ninja、MSBuild、NuGet restore targets、完整 Windows 10/11 SDK 和**微软官方 MSBuild C++ XAML targets**（不提供自写编排或回退），首次构建需要访问 NuGet 还原构建依赖。

**一键检测并安装缺失依赖（推荐）**：直接运行 `scripts/install-build-deps.ps1`（默认平台为 **`pwsh`（PowerShell 7）**，同时所有 `scripts/*.ps1` 均兼容 **Windows PowerShell 5.1**）：

```powershell
# 只预览缺失依赖与最小安装计划（不下载、不安装）
pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1 -DryRun

# 检测缺失项并询问是否安装（加 -Yes 或 -Y 可免询问直接安装）
pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1
```

该脚本按文件满足情况判断，只安装缺失部分：缺官方 XAML targets 时自动补 `ComponentGroup.MSIX.Packaging`（catalog 类型是 `Component` 而非 `Workload`；闭包计算与微软安装器一致地按实例架构和已装语言过滤变体，在本机基础环境下实测增量为 59 个包 ID（53 个下载包、6 个零体积组记录）、下载 348.67 MiB，已与安装器自身日志逐项核对一致，不拉入 C# Roslyn / .NET 4.8 SDK / ClickOnce）；没有 VS 实例时按微软官方默认路径安装 Build Tools，有实例时只补现有实例。确认安装后若当前终端不是管理员，脚本会自动弹出 UAC 请求管理员权限运行微软官方安装器（只提权安装器进程，安装进度与验证结果仍显示在原终端；依赖已满足、`-DryRun` 或取消安装时不会弹 UAC）。

**手动安装备选**：也可手动用微软官方 `setup.exe` 的 `--add` 接口安装（**先关闭已打开的 VS Installer 窗口**），或执行 `powershell.exe -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1`：

```powershell
& "C:\Program Files (x86)\Microsoft Visual Studio\Installer\setup.exe" modify `
  --installPath "C:\Program Files\Microsoft Visual Studio\18\Enterprise" `
  --add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging --passive
```

如果你只想用图形界面手动勾选：在 Visual Studio Installer →“修改”→ **“单个组件”**页搜索 WinUI，勾选 **`.NET WinUI 应用开发工具`**（`Microsoft.VisualStudio.Component.WindowsAppSdkSupport.CSharp`）。但注意它的依赖会带出多个 C#/.NET 子组件，安装器预览的“要求的总空间”可达约 8 GB，因此不作为首选推荐。

**构建前自动检查依赖**：`build.ps1` 在编译前会调用与 `install-build-deps.ps1` 共享的检测逻辑（`scripts/build-deps-common.ps1`）复查全部编译依赖。缺少依赖时会列出缺失明细并提醒你先运行 `install-build-deps.ps1`，然后直接终止构建——**不会自动安装组件或修改你的 VS 安装**。

依赖齐全后执行构建（在 `pwsh` 或 Windows PowerShell 5.1 会话中均可；所有 `scripts/*.ps1` 构建相关脚本输出与 CMake 消息固定使用英文，不做 i18n）：

```powershell
# 在默认平台 pwsh 会话中执行（或在 Windows PowerShell 5.1 会话中执行同一命令）
& .\scripts\build.ps1 -Configuration Release

# 或从任意终端直接指定默认平台 pwsh 运行（Windows PowerShell 5.1 下将 pwsh 换成 powershell.exe）
pwsh -ExecutionPolicy Bypass -File .\scripts\build.ps1 -Configuration Release
```

构建目录与产物路径固定如下：

- `build/app/`：唯一干净便携运行/发布目录（按允许列表整理的 7 个文件），复制分发或手动运行时使用整个目录；脚本每次暂存会重建它，长期保存个人设置或账号快照请复制到其他目录运行。
- `build/`：唯一 CMake Ninja 主构建目录（不混用 Visual Studio 生成器缓存，不再使用旧的 `build/native/` 子目录，也不再向构建根目录复制 EXE/DLL）。
- `build/bin/`、`build/lib/`：原生测试可执行文件与 `bnp_core.lib` 静态库。
- `build/test-output/`：CLI、托盘冒烟、Agent 冒烟和单元测试的隔离运行与输出目录（测试脚本从 `build/app/` 复制到此处运行，不污染干净发布目录）。

构建方式与依赖说明见 `docs/12-winui-migration.md`。

程序默认手动启动，可在设置中改为登录 Windows 后启动。设置、日志、状态和备份均保存在程序所在目录。

## 支持范围与语言规则

- 目标是同时支持多个 WoW 中国客户端，并根据每个产品分别应用语言策略。
- 各版本名称与类型取自战网官方目录：`zh-CN` 界面和 JSON 使用官方 `zhCN` 中文名称（`魔兽世界`、`魔兽世界（经典怀旧服）`、`旧世经典服务器`、`“燃烧的远征”周年纪念`、`泰坦重铸`、`《魔兽世界》：“无限”`、`公开测试服`、`Beta测试`），`en-US` 界面使用官方 `strings.default` 英文名称（`World of Warcraft`、`World of Warcraft Classic`、`Classic Era`、`Burning Crusade Anniversary`、`WoW: Forever`、`Titan Reforged Classic`、`PTR`、`Beta` 等）。
- 全球版客户端直接跳过；PTR/Beta 仅显示只读状态，绝不修改。
- 其他中国 WoW 产品恢复各自官方的完整语言集合，不统一套用 Titan 列表。
- 未适配的 Agent 版本会显示“不受支持”，不会尝试猜测性修改，也不会阻止 Agent 正常更新。

Titan 固定提供以下 10 种语言，不包含 `itIT`，也不会联网自动变更：

```text
enUS, esMX, ptBR, deDE, esES, frFR, ruRU, koKR, zhTW, zhCN
```

## 安全与隐私

- 不替换或修改游戏可执行文件，不注入游戏进程，不修改 WTF 或 `.build.info`。
- 不改变 CN 区域、登录地区或 Battle.net 认证。
- 不关闭或暂停自动更新，不锁游戏文件，不主动安装语言包。
- 不保存战网凭据、Cookie、会话令牌或其他认证信息。
- 若程序目录不可写或权限不足，会明确提示，不会静默改用其他目录或自动请求管理员权限。

## 当前验证进度

开发版已改用全 C++ 原生 Agent 插件和 C++/WinRT WinUI 3 共享 Runtime 界面，干净发布目录实测约 **1.96 MiB**。单元测试、跨位数注入（含连续 20 次）、原生策略、Runtime 初始化成功/失败路径、只读命令行检查和 WinUI 托盘/UIA/DPI/缩放/单实例冒烟测试已通过（PowerShell 7 与 Windows PowerShell 5.1 下均通过；托盘冒烟覆盖 `zh-CN` 与 `en-US` 两种界面语言，并已对两种语言的真实渲染窗口与收录弹窗截图核对）。真实 Agent 早期解析中，Retail 与 Titan 的对象层保护均已生效：Titan 为固定 10 语言，Retail 保留自身 11 语言。晚附加加载卸载和控制器崩溃后的看门狗恢复也已在 WinUI 构建下重新通过。

只读发现器已在本机正确识别 6 个 WoW 安装：Retail 与 Titan 为中国客户端，Classic、Era、Anniversary 与 Forever 为全球版并保持跳过。受检查的游戏构建信息和官方 Product Config 均未变化；Agent 自身可能更新 `product.db`，前后六产品的版本、区域、已安装语言和配置语义比较一致。

研究原型此前已在 Agent `2.42.2.9922` 与 Titan `3.80.2.71312` 环境中验证 `enUS / zhCN / zhTW` 的安装、游戏启动与退出，以及后续版本刷新后的保留。原生有效输出目前只完成合成测试，真实 Agent 自然调用和真实战网流程尚未验收，不能将当前结果视为正式版验收通过。

真实战网中的完整语言管理、多个中国客户端同时运行，以及至少一次真实游戏新版本更新，仍是发布前必须完成的验收项目。

技术设计、研究记录和详细验收计划保存在 [docs/](docs/) 中，普通使用无需阅读。
