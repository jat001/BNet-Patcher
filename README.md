# BNet-Patcher

BNet-Patcher 是一款面向《魔兽世界》（World of Warcraft）中国客户端的轻量级 Windows 托盘程序，用于在 Battle.net Agent 内部恢复产品的完整支持语言列表，并提供基于本地加密凭据槽位的战网账号快速切换。语言包的安装、移除，以及文本与语音语言的选择均完全通过战网原生界面完成。

> **开发状态说明**：当前版本已完成纯 C++ 原生内存引擎（x64 控制器 + x86 Detours 插件）、WinUI 3 响应式双语界面（共享 Windows App SDK 1.8 Runtime）与战网账号切换模块的工程实现与隔离验证；真实战网完整语言管理流程及新版本游戏补丁端到端验收尚未全部完成，暂未发布正式版安装包。

## 运行环境与便携目录

- **操作系统**：Windows 10 1809（Build `17763`）或更高版本（x64）。
- **共享运行时**：需系统已安装 **`Microsoft.WindowsAppRuntime.1.8` x64 Runtime**（最低框架版本 `8000.616.304.0`）。程序不捆绑自包含 WinUI 框架；缺少共享 Runtime 时会弹出明确提示并退出，不会自动下载、安装或请求管理员权限（UAC）。
- **静态运行库与便携布局**：MSVC C++ 运行库静态链接（`/MT`），无需另装 VC++ Redistributable。发布目录为约 **1.96 MiB** 的 7 文件便携目录（含 `BNet-Patcher.exe`、`agent-hook-x86.dll`、`Microsoft.WindowsAppRuntime.Bootstrap.dll`、`App.xbf`、`MainWindow.xbf`、`BNet-Patcher.pri` 与 `signatures/`）；移动或分发时请完整复制整个目录，置于普通用户可写文件夹中运行。

## 功能与使用方式

1. **启动与驻留**：在可写目录运行 `BNet-Patcher.exe`（默认手动启动，可在界面或托盘菜单开启“登录 Windows 后启动”，不安装系统服务）。程序启动后驻留系统托盘：左键单击打开或聚焦状态窗口，右键单击打开菜单，关闭窗口仅隐藏至托盘。
2. **原生语言管理**：正常启动战网客户端，在对应 WoW 中国客户端的战网“游戏设置”中查看、勾选安装、取消移除或分别选择文本与语音语言。
3. **战网账号切换**：在战网正常登录账号并勾选“保持登录”后，可通过状态窗口“战网账号”卡片或托盘菜单点击“保存当前账号”归档本地加密登录槽位，随后在已保存的国服或国际服账号间快速切换，也可随时删除本工具保存的本地凭据快照。
4. **界面多语言**：工具界面支持简体中文（`zh-CN`）与英文（`en-US`），默认跟随 Windows 系统界面语言，可通过窗口右上角下拉框、托盘 `Language` 子菜单或 `settings.json` 中的 `"ui_language"` 即时切换（仅切换本工具自身文案，不改变游戏语言）。
5. **暂停与退出**：可随时从窗口或托盘菜单暂停保护或退出程序。退出时自动卸载进程内钩子，不删除已安装的语言包；停止保护后，后续战网更新可能恢复官方语言限制。

## 支持范围与语言策略

- **多客户端独立策略**：支持同一 Agent 下同时识别与保护多个 WoW 中国客户端；全球版客户端自动跳过（`SKIP_GLOBAL`），测试服（`PTR` / `Beta`）仅做只读状态展示（`SKIP_READ_ONLY`），未知产品或未适配的新版 Agent 严格失败关闭（显示“不受支持”且不阻碍 Agent 正常更新）。
- **泰坦重铸（Titan）**：固定提供以下 10 种内置语言（全部同时支持文本与语音，排除 `itIT`，不联网随其他产品自动增删）：

  ```text
  enUS, esMX, ptBR, deDE, esES, frFR, ruRU, koKR, zhTW, zhCN
  ```

- **其他中国区 WoW 产品**（正式服、经典怀旧服、旧世经典、周年纪念、无限服等）：恢复各产品自身官方配置中的完整语言集合及原始文本/语音能力掩码，并保留 `Alternate` 等中国区构建配置。

## 安全与隐私边界

- **零游戏进程干预**：不注入任何 WoW 游戏进程，不替换或修改游戏 EXE、`WTF/Config.wtf`、`.build.info` 或磁盘官方 Product Config 缓存。
- **零更新与网络劫持**：不关闭或暂停自动更新，不锁定游戏数据文件，不使用 TLS/HTTP 中间人或本地反向代理。
- **凭据最小接触**：绝不读取、拦截、解密或记录明文密码、`WEB_TOKEN`、授权头或 Cookie 内容。战网账号切换仅按用户确认的邮箱哈希原样存取注册表 `UnifiedAuth` 中的不透明 DPAPI 密文槽位（外层再经当前用户 DPAPI 信封加密存储于 `state/accounts/`，明文索引与日志均不含邮箱明文或令牌字节），并在切换关闭战网后仅删除公共登录缓存目录下的白名单 `Cookies*` 文件。

## 从源码构建

构建需要 MSVC C++ x64/x86 工具链、CMake 3.24+ / Ninja、MSBuild、NuGet 还原 targets、完整 Windows 10/11 SDK 以及**微软官方 MSBuild C++ XAML targets**。所有 `scripts/*.ps1` 默认面向 **`pwsh`（PowerShell 7+）**，同时完整兼容 **Windows PowerShell 5.1**。

### 1. 检测与安装构建依赖

```powershell
# 预览缺失依赖与最小官方组件安装计划（只读，不下载、不弹 UAC）
pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1 -DryRun

# 按需安装缺失组件（确认后自动提权运行微软官方安装器；加 -Yes 免交互确认）
pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1
```

当仅缺少官方 C++ XAML targets 时，脚本自动通过微软官方安装器补装最小依赖闭包组件 `Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging`（增量下载约 349 MiB，不拉入 C#/.NET 开发组件）。也可手动执行 `setup.exe modify --installPath "<VS路径>" --add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging --passive`，或在 VS Installer「单个组件」页勾选 `.NET WinUI 应用开发工具`（会附带较大 C# 依赖）。

### 2. 编译与测试

`scripts/build.ps1` 会在编译前执行只读依赖检查（缺少依赖时仅提示安装指引并终止，绝不自动修改 VS 安装），随后编译全部目标并运行 CTest 测试套件：

```powershell
pwsh -ExecutionPolicy Bypass -File .\scripts\build.ps1 -Configuration Release
```

关键构建产物路径：

- `build/app/`：唯一干净便携运行与发布目录（7 文件白名单，每次构建重建；日常长期使用请复制到其他目录运行）；
- `build/bin/`、`build/lib/`：原生单元测试可执行文件与核心静态库 `bnp_core.lib`；
- `build/test-output/`：CLI 与托盘/Agent 冒烟脚本的隔离运行输出目录。

## 验证状态与技术文档

- **已验证范围**：5 项 CTest 单元测试（产品分类、策略掩码、离线签名与篡改拒绝、跨位数连续 20 次注入、合成有效输出、账号跨服切换与快照删除、Bootstrapper 引导及双语 i18n）、只读 CLI 诊断、双宿主双语 WinUI 托盘/DPI/UIA/模态稳定性测试与真实窗口截图核对，以及受控临时 Agent `2.42.2.9922` 的早期配置对象层多产品保护、晚附加卸载和控制器崩溃看门狗恢复测试均已通过。
- **待完成发布门槛**：真实战网会话下自然触发的有效输出层读取、战网原生界面完整语言安装/切换/主动移除闭环、多中国客户端并发端到端运行、真实多账号免密往返实机确认，以及至少一次真实游戏新版本补丁更新验收。

完整架构规范、二进制适配细节、构建说明与设计决策依据请参阅 **[docs/README.md](docs/README.md)**。
