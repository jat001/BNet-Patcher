# WinUI 3 界面、托盘桥接与多语言设计

## 1. 运行时架构与显式 Bootstrapper

### 1.1 框架依赖模型

图形前端采用**未打包（`WindowsPackageType=None`）、框架依赖型（非自包含）** C++/WinRT WinUI 3 架构：

- 依赖目标系统安装的共享 **`Microsoft.WindowsAppRuntime.1.8` x64 Runtime**（最低框架版本 `8000.616.304.0`），不将完整 WinUI 运行时复制到应用目录。
- 编译宏 `DISABLE_XAML_GENERATED_MAIN` 与 `_VSDESIGNER_DONT_LOAD_AS_DLL` 禁用 XAML 自动生成的入口点，由 `src/main.cpp` 的 `wWinMain` 统一掌控进程生命周期。
- 在 `ui/BNet-Patcher.WinUI.vcxproj` 中显式关闭 NuGet 包默认的静态构造自动初始化器，避免在命令行诊断或单实例检查前触发不可控弹窗或 `exit(hr)`：

```xml
<WindowsAppSdkBootstrapInitialize>false</WindowsAppSdkBootstrapInitialize>
<WindowsAppSdkDeploymentManagerInitialize>false</WindowsAppSdkDeploymentManagerInitialize>
<WindowsAppSdkUndockedRegFreeWinRTInitialize>false</WindowsAppSdkUndockedRegFreeWinRTInitialize>
<WindowsAppSdkAutoInitialize>false</WindowsAppSdkAutoInitialize>
```

### 1.2 显式引导与失败关闭

`src/bootstrap.cpp` 在只读 CLI 分支、单实例互斥体检查、便携目录可写性验证以及 `settings.json` 语言初始化全部完成后，显式调用：

```cpp
MddBootstrapInitialize2(
    WINDOWSAPPSDK_RELEASE_MAJORMINOR, // 0x00010008 (1.8)
    WINDOWSAPPSDK_RELEASE_VERSION_TAG_W,
    minVersion,                       // 8000.616.304.0
    MddBootstrapInitializeOptions_None
);
```

- `Microsoft.WindowsAppRuntime.dll` 在本地 `Microsoft.WindowsAppRuntime.Bootstrap.dll` 中属于延迟加载导入，缺少共享 Runtime 不会在 Windows PE 加载器阶段崩溃，而是在 `MddBootstrapInitialize2` 返回失败 `HRESULT`。
- `MddBootstrapInitializeOptions_None` 确保不弹出系统自带下载框、不触发调试断点或 `FailFast`。
- 初始化失败时，程序按当前解析好的界面语言（`zh-CN` / `en-US`）弹出原生 `MessageBoxW`，明确列出失败 `HRESULT`、所需的 `Microsoft.WindowsAppRuntime.1.8` 最低版本以及 `--scan` / `--verify-agent` 不依赖该 Runtime 的说明，随后释放单实例互斥体并以退出码 `1` 退出，绝不自动下载、安装或请求 UAC，也不构造 `Controller`。

## 2. 状态窗口布局与控件规范

### 2.1 窗口属性与原生标题栏设计

- **尺寸与 DPI**：默认窗口尺寸 `1040 × 790 DIP`，通过 `WM_GETMINMAXINFO` 子类化限制最小拖动尺寸 `720 × 560 DIP`；嵌入清单声明 `PerMonitorV2` DPI 感知与 `asInvoker` 执行级别；背景采用 `MicaBackdrop`（不支持 Mica 的环境自动回退标准实色背景），随系统明暗主题（`ActualThemeChanged`）动态切换语义画刷。
- **原生标题栏约束**：保留系统原生标题栏（内嵌品牌盾牌图标 `ui/app.ico` 通过 `WM_SETICON` 设置），**不启用 `ExtendsContentIntoTitleBar`，也不改写 `AppWindow.TitleBar` 颜色**。开启自绘标题栏会使 WinAppSDK 将 `Minimize`、`Maximize`、`Close` 注入窗口 XAML UIA 子树，污染固定业务按钮集合并引发标准标题栏透明色黑底渲染问题。

### 2.2 纵向分层结构（`ui/MainWindow.xaml`）

主窗口根网格自上而下划分为 7 个逻辑区域：

1. **顶部 Hero 状态区**：
   - `HeroMedallion`（54×54 圆角盾牌徽章）：按绿/黄/红/灰四档状态切换自绘矢量 `Path` 图标（对勾/时钟/感叹号/暂停），不依赖系统图标字体，在 Windows 10 与 Windows 11 上显示一致；
   - `OverallSummaryText`（24pt 总体状态主标题）与 `OverallSubtitleText`（运行上下文副标题）；
   - 右侧（`Grid.Column="2"`）放置 `UiLanguageComboBox`（界面语言选择器，纯字符串三项：`跟随系统` / `Auto (System)`、`简体中文`、`English`）。
2. **折叠式错误横幅（`ErrorBanner`）**：无活动错误时完全 `Collapsed` 不占空间；存在控制器错误（排除暂停提示）或登录启动项写入错误时展开，内含截断至 160 字符的 `ShortErrorText`（悬停 `ToolTip` 保留完整错误文本）。
3. **Agent 运行信息条**：单卡片三栏分隔布局，依次展示代理状态（状态圆点 `AgentStatusDot` + `AgentStatusText`）、Agent 版本号 `AgentVersionText`（未检测到时显示 `—`）、最近刷新时间 `LastRefreshText`（将 UTC ISO 时间转换为本地 `YYYY-MM-DD HH:mm:ss` 显示，悬停提示保留 UTC 原文）。
4. **核心操作按钮行**：放置 `RescanButton`（重新扫描）、`PauseButton`（暂停/恢复保护，`AccentButtonStyle`，暂停前经模态确认）、`LogsButton`（打开日志目录）、`StartupButton`（登录 Windows 后启动开关）。
5. **战网账号切换卡片**：采用无重叠的 **3 行 × 2 列平铺 `Grid`**（`RowSpacing="8" ColumnSpacing="12"`）：
   - 左栏（`Column=0, Row=0, RowSpan=2`，宽 `190 DIP`）：放置卡片标题与只读 `AccountPrimaryText`（展示 `Battle.net.config` 当前默认登录邮箱及经令牌槽位校验的推断 BattleTag，自动换行）；
   - 右上（`Column=1, Row=0`）：通栏宽 `AccountComboBox`（仅列出已保存凭据快照的账号；`Items` 仅存纯字符串 `hstring` 标签，严禁存入 `ComboBoxItem` UIElement 容器后原地改 `Content`；未保存快照时为空并显示占位提示）；
   - 右中（`Column=1, Row=1`）：水平 `StackPanel` 依次排列 `AccountSwitchButton`（切换账号）、`AccountDeleteButton`（删除所选）与 `AccountCaptureButton`（保存当前账号）；
   - 底栏（`Column=0, ColumnSpan=2, Row=2`，**独占第 2 行**，严禁与 `RowSpan=2` 面板共格）：`AccountFeedbackText`，按 `success` / `warning` / `error` 语义着色展示已保存账号数量或最近一次操作反馈。
6. **产品保护状态表（`*` 弹性行）**：
   - 标题行左侧为“产品保护状态”，右侧为统计文本 `ProductSummaryText`；
   - 卡片顶部固定表头 `ColumnHeaderGrid`（6 个 `Header_*` AutomationId：`Header_Product`、`Header_Kind`、`Header_Region`、`Header_Version`、`Header_Status`、`Header_Error`），列宽按星号比例 **`26 : 12 : 7 : 12.5 : 17 : 25.5`**（`ColumnSpacing=10`）随窗口宽度等比伸缩，并与下方滚动区 `ProductRows` 视口内边距精确对齐；
   - 数据行（`ProductRow_<uid>`，最小高 44 DIP）：区域列 `CN` 渲染为蓝色圆角标签芯片，状态列渲染为圆点加简短状态胶囊（完整状态描述同步写入 UIA `Name` 与 `ToolTip`），错误列无错误时显示 `—`。无产品时展示 `EmptyProductsText`。
7. **条件式底部提示（`FooterNoteText`）**：仅在暂停保护状态下展开提示“保护已暂停，战网更新可能恢复官方语言限制”，正常保护状态下折叠隐藏。

### 2.3 UIA 业务按钮不变量

窗口可视树暴露的 UIA `Button` 控件 `AutomationId` 排序集合固定为以下 7 项（界面语言下拉框与收录弹窗内的可编辑选择器均为 `ComboBox` 类型，不包含任何游戏语言安装、选择或更新按钮）：

```text
AccountCaptureButton, AccountDeleteButton, AccountSwitchButton,
LogsButton, PauseButton, RescanButton, StartupButton
```

## 3. 战网官方产品名称与类型映射

状态窗口的“产品”与“类型”列通过 `src/status_text.hpp` 中的 `productDisplayNameUi` / `productKindNameUi` 按当前活动界面语言取值，逐字对齐战网官方客户端目录缓存（中文取自 `strings.zhCN`，英文取自英文基准字典 `strings.default`），不使用自造简称或非官方译名：

| 内部枚举 (`ProductKind`) | `zh-CN` 产品列（官方 `zhCN` 源键） | `en-US` 产品列（官方 `default` 源键） | `zh-CN` 类型列 | `en-US` 类型列 |
|---|---|---|---|---|
| `Retail` (`wow`) | `魔兽世界` (`WOW_NAME`) | `World of Warcraft` | `正式` | `LIVE` |
| `Classic` (`wow_classic`) | `魔兽世界（经典怀旧服）` (`WOW_CLASSIC_NAME`) | `World of Warcraft Classic` | `经典怀旧服` | `Classic` |
| `Era` (`wow_classic_era`) | `旧世经典服务器` (`WOW_HUB_PLAY_SELECTOR_DISPLAY_NAME_CLASSIC_ERA`) | `Classic Era` | `经典怀旧服` | `Classic` |
| `Anniversary` (`wow_classic_anniversary`) | `“燃烧的远征”周年纪念` (`WOW_CLASSIC_BC_ANNIVERSARY_NAME`) | `Burning Crusade Anniversary` | `经典怀旧服` | `Classic` |
| `Titan` (`wow_classic_titan`) | `泰坦重铸` (`WOW_CLASSIC_TITAN_DISPLAY_NAME`) | `Titan Reforged Classic` | `经典怀旧服` | `Classic` |
| `Forever` (`wowf`) | `《魔兽世界》：“无限”` (`WOW_FOREVER_NAME`) | `WoW: Forever` | `“无限”` | `Forever` |
| `PTR` | `公开测试服` (`WOW_PTR_VERSION_TYPE_NAME`) | `PTR` | `公开测试服` | `PTR` |
| `Beta` | `Beta测试` (`default#TYPES_BETA_NAME`) | `Beta` | `Beta测试` | `Beta` |
| `Unknown` | 原始 `product` 或 `未知 WoW 产品` | 原始 `product` 或 `Unknown WoW product` | `未知` | `UNKNOWN` |

注：`src/product.cpp` 中的 `productDisplayName` / `productKindName` 固定保持官方 `zhCN` 值供 `--scan` 与 `state/state.json` 输出，确保机器可读 JSON 结构与字段值绝不随界面语言漂移。

## 4. 界面多语言（i18n）架构

### 4.1 单语言单文件目录与编译期校验

所有面向用户的 GUI 字符串（WinUI 主窗口、收录 `ContentDialog`、原生 `MessageBoxW`、托盘提示与菜单、账号操作反馈、Bootstrapper 报错）统一通过 `src/i18n.hpp` 获取，严禁在业务或界面源码中硬编码界面文案（固定产品名 `BNet-Patcher` 及语言自称 `简体中文` / `English` 除外）：

- `src/i18n.hpp`：定义 `UiLanguage`（`ZhCN` / `EnUS`）、全量 `StrId` 枚举（以 `None = 0` 起始、`Count` 结尾）及查询/格式化接口 `trView`、`tr`、`trFormat`、`trUtf8`、`trFormatUtf8`。
- `src/i18n_strings.hpp`：内部共享头，定义 `Entry { StrId id; std::wstring_view text; }`、`kCount` 以及 `consteval bool validateEntries(...)` 编译期校验器。
- `src/i18n_zh_cn.cpp` / `src/i18n_en_us.cpp`：每种语言独立一个翻译单元，分别维护与 `StrId` 严格同序的表 `kZhCN` 与 `kEnUS`，并在各自文件末尾通过 `static_assert(validateEntries(...))` 在编译期强制校验枚举顺序完全对齐且每项非空；单元测试额外校验英文表不含中文字符。
- `src/i18n.cpp`：仅实现语言偏好规范化、系统语言解析、`std::atomic<int>` 活动语言存储（支持 UI 线程与 `Controller` 工作线程无锁并发安全读取）及单遍 `{0}` / `{1}` 参数替换。

### 4.2 语言解析、持久化与即时热切换

- **持久化字段**：`settings.json` 中的 `"ui_language"`（`schema_version = 1` 可选字段，合法值为 `"auto"`、`"zh-CN"`、`"en-US"`，大小写不敏感，未知值自动规范化为 `"auto"`）。
- **自动解析顺序**：偏好为 `"auto"` 时，先检查测试覆盖环境变量 `BNP_UI_LANGUAGE`（仅识别显式 `zh-CN` / `en-US`），未设置时调用 `GetUserDefaultUILanguage()`（主语言为 `LANG_CHINESE` 时解析为 `ZhCN`，其余解析为 `EnUS`）。
- **热切换链路**：窗口 `UiLanguageComboBox`（受 `updatingUiLanguageCombo_` 重入守卫保护）与托盘 `Language` 子菜单统一调用 `UiSession::setUiLanguagePreference`：
  1. 先调用 `saveSettings` 持久化到 `settings.json`（若落盘失败则弹窗报错且不改变当前内存语言）；
  2. 更新原子活动语言 `setActiveUiLanguage`；
  3. 调用 `MainWindow::applyStaticTexts()` 刷新全部静态控件文本、`ToolTip` 与 `AutomationProperties.Name`；
  4. `renderSnapshot` 的渲染签名与 `renderAccountCard` 的列表签名均纳入 `activeUiLanguage()`，立即触发产品行动态单元格、账号下拉项 `（当前）`/` (Current)` 后缀与托盘悬浮提示刷新，无需重启进程。
  5. 账号操作反馈同时保存 `StrId`（`messageId` / `statusTextId`）与原始参数 `arg0` / `arg1`（跨服环境仅存原始区域码如 `CN` / `KR`），由 `formatAccountMessage` 按当前活动语言实时重译旧提示。

### 4.3 严格非本地化边界

以下表面固定使用英文或稳定标识符，**绝不接入 `src/i18n`**：

- `logs/` 下的结构化日志事件名、字段名与错误码；
- `state/state.json` 与 `state/accounts/accounts.json` 中的状态码、`result_code` 及 `--scan` JSON 字段；
- `--scan` 与 `--verify-agent` 的命令行 `stdout` / `stderr` 文本；
- `scripts/*.ps1` 构建/安装/测试脚本输出以及 `CMakeLists.txt` / `cmake/*.cmake` 构建消息；
- 未知诊断码回退：`localizedErrorDisplay` 仅将已知 `snake_case` 错误码映射为本地化简短说明，未收录的新错误码原样透传，绝不吞没诊断信息。

## 5. 原生 Win32 托盘桥与消息泵集成

- **隐藏顶层工具窗口（禁止使用 `HWND_MESSAGE`）**：WinUI 3 的 `DispatcherQueue` 消息循环不会将异步 `PostMessage` 投递的托盘通知回调（`WM_TRAY_CALLBACK`）和菜单命令（`WM_COMMAND`）派发给 `HWND_MESSAGE` 消息专用窗口。因此，`src/tray.cpp` 必须创建**父窗口为 `nullptr`、带 `WS_EX_TOOLWINDOW` 扩展样式且不带 `WS_VISIBLE` 的隐藏普通顶层窗口**（类名 `BNet-Patcher.MessageWindow`），确保托盘左键唤醒、右键菜单命令与 `FindWindow` 单实例唤醒全部可靠送达。
- **菜单命令布局**：固定命令 ID `1001..1007`（打开窗口、打开设置、打开日志、重新扫描、暂停/恢复、开机启动、退出），`1008` 为托盘保存当前账号，`1009..1011` 为界面语言三项单选，`2000..2127` 为动态已保存账号切换项；子菜单 `HMENU` 挂载至主菜单后由末尾单次 `DestroyMenu` 级联释放。监听系统 `TaskbarCreated` 广播以在 Explorer 重启后自动重注册托盘图标。

## 6. WinUI 弹窗与 Win32 模态循环安全约束

WinUI 3 XAML 树与 Win32 同步模态消息泵共存于同一 STA 线程，界面代码必须严格遵守以下生命周期不变量：

1. **统一模态深度保护（`UiSession::showModalBox`）**：所有 Win32 `MessageBoxW` 调用必须经过 `showModalBox`（RAII 维护 `modalLoopDepth_`）。当 `modalLoopDepth_ > 0` 时：
   - 500 ms `DispatcherTimer` 跳过快照轮询与 `renderSnapshot` XAML 重绘；
   - 禁止叠加弹出新的 `MessageBoxW` 或 `ContentDialog`；
   - 托盘菜单触发的 `requestExit()` 仅置 `pendingExit_ = true` 立即返回，待模态对话框关闭、栈帧退出模态消息泵后的下一次 `tick()` 再执行有序关闭。
2. **禁止在 `ContentDialog.PrimaryButtonClick` 内嵌套模态框**：收录弹窗点击主按钮执行保存失败时，仅将错误文案存入 `pendingCaptureError_` 并正常关闭 `ContentDialog`；待定时器确认异步操作不再处于 `Started` 状态且 `modalLoopDepth_ == 0` 后，再通过 `showModalBox` 弹出提示。
3. **可编辑 `ComboBox` 预填时机**：WinUI 3 可编辑 `ComboBox` 在首次进入可视树加载模板时会用 `SelectedItem` 覆盖清空内部 `TextBox.Text`。因此收录弹窗的邮箱与 BattleTag 初始预填必须在 `ContentDialog.Opened` 事件（模板加载完毕后）中执行，并同时同步匹配项的 `SelectedItem` 与 `.Text`。
4. **零引用环与弱引用捕获**：弹窗事件 lambda 严禁按值强引用捕获所属控件自身（如 `SelectionChanged` 捕获自身 `ComboBox` 会导致 `WinUIEdit` / TSF 文本存储永久泄漏），也严禁裸捕获可能已析构的 `MainWindow*`。统一采用 `winrt::make_weak` 控件弱引用、`std::shared_ptr<bool> uiAlive_` 存活令牌与 `std::weak_ptr<CaptureDialogState>` 管理句柄。
5. **非破坏性原地刷新**：
   - `ProductRows` 仅在产品 UID 序列变化或系统深浅主题切换时重建行容器；日常状态与刷新时间更新只原地修改既有行内控件的 `Text`、`Foreground`、`Background` 与 `ToolTip`，避免拆毁正处于指针悬停/`ToolTip` 激活状态的元素引发 `0x80070490`（`Element not found` → `0xc000027b` 崩溃）。
   - `AccountComboBox` 在 `IsDropDownOpen() == true` 期间完全跳过 `Items` 与 `SelectedIndex` 修改，待下拉收起后再同步。
6. **干净隐藏与有序退出**：
   - 窗口关闭按钮拦截 `WM_CLOSE`：先调用 `closeCaptureDialogSafely()`（执行 `ContentDialog.Hide()`，**严禁在析构中调用 `IAsyncOperation::Cancel()`**）并收起下拉框，再同步执行 `AppWindow.Hide()` 与 `ShowWindow(SW_HIDE)`。
   - 进程退出：停止 `Controller` 并销毁托盘 → 置 `exitingUi_ = true` 停止定时器 → `closeCaptureDialogSafely()` → `Window.Close()` → `Application::Current().Exit()`。**严禁额外调用 `PostQuitMessage(0)`** 打断 XAML 焦点与文本服务框架的正常析构。
   - 所有 UI 事件处理器外层均包裹异常兜底捕获，发生异常时仅记录脱敏诊断事件 `ui_exception_caught`（含固定英文 `handler` 名与十六进制 `hresult`），防止异常跨越 WinRT 委托 ABI 边界触发 `RoFailFast`。
