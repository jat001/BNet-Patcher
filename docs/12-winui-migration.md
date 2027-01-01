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
  │    └─ 显式 MddBootstrapInitialize2（options = None，失败按当前界面语言给出错误并退出 1）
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

- 2026-12-29 视觉现代化改版（只改界面呈现与窗口图标，不改产品策略、控制器、内存引擎或生命周期）：Fluent Mica 画布上采用分层结构替代原先标题右侧文字 + 常驻 `InfoBar` + Agent 卡片三处重复状态文字的布局。同日后续经用户确认加入“战网账号切换”后，当前分层为“开放 Hero 状态区 + 单张运行信息条 + 图标按钮行 + 战网账号卡片 + 一张产品表 + 底部规则说明”（账号切换设计、边界与测试见 `13-account-switching.md`）。明暗主题跟随系统，动态语义色经 `RootGrid.ActualTheme` / `ActualThemeChanged` 自适应。
- 窗口与图标：保留系统原生标题栏（标题 `BNet-Patcher`）与 `MicaBackdrop`，内嵌品牌盾牌图标 `ui/app.ico`（经 `ui/app.rc` 原生 `<ResourceCompile>` 编译进 EXE，标题栏/任务栏通过 `WM_SETICON` 设置，发布目录仍不新增文件）。
- **为什么不启用 `ExtendsContentIntoTitleBar` 或修改 `AppWindow.TitleBar` 颜色**（本轮实测结论）：一旦开启内容延伸到标题栏，或设置 `AppWindow.TitleBar` 的背景/按钮颜色，WinAppSDK 就会改用自绘标题栏按钮，使 `Minimize`、`Maximize`、`Close` 三个按钮出现在窗口 UIA `Descendants` 子树中，直接破坏下文“业务按钮集合恰好为固定集合”的硬约束；且标准标题栏设置透明背景色会被按不透明黑渲染。因此标题栏按钮与背景完全交由系统原生绘制（用户系统开启的个性化强调色标题栏尊重系统设置），UIA 只暴露当前固定业务按钮。
- 顶部 Hero 状态区：54×54 圆角盾牌徽章 `HeroMedallion`（按绿/黄/红/灰四档切换自绘矢量盾牌对勾/时钟/感叹号/暂停图标与浅/深主题语义色，矢量 `Path` 图标不依赖 Segoe Fluent Icons 字体，Windows 10 同样清晰）+ 24pt 状态标题 `OverallSummaryText`（保护正常/等待或警告/未保护或错误/保护已暂停，英文 Protection active / Waiting or warning / Unprotected or error / Protection paused）+ 副标题 `OverallSubtitleText`（按 Agent 未运行、正在接管、不受支持等给出简明说明）；第 2 列（`Grid.Column="2"`）放右对齐的界面语言下拉框 `UiLanguageComboBox`（普通 `ComboBox` 而非 `Button`，三个纯字符串数据项依次为 `跟随系统`/`Auto (System)`、`简体中文`、`English`，`AutomationProperties.Name` 为“界面语言”/`Interface language`）。
- 错误提示：无错误时完全 `Collapsed` 不占布局空间（原常驻 `InfoBar` 已移除）；有 `snap.error`（排除 `protection_paused_warning`）或开机启动错误时显示 `ErrorBanner`，内含 `ShortErrorText`（截断到 160 字符，悬停提示保留完整错误文本与开机启动详情），颜色按严重级别取红/黄语义色。
- Agent 运行信息条：一张卡片内三栏加分隔细线——代理状态（状态圆点 `AgentStatusDot` + `AgentStatusText`，文本仍以 `Agent：` 开头）、版本号 `AgentVersionText`（无版本显示 `—`）、最近刷新 `LastRefreshText`（将控制器写入的 UTC ISO 时间 `YYYY-MM-DDTHH:MM:SSZ` 转换为本地时间 `YYYY-MM-DD HH:mm:ss` 显示，悬停提示保留 UTC 原文；无记录显示“暂无”）。
- 窗口按钮固定为 7 个（2026-12-29 加入账号切换后为 6 个；2026-12-30 新增删除已保存账号后变为 7 个；视觉现代化初版曾为 4 个）：原有 4 个为重新扫描（`RescanButton`）、暂停/恢复保护（`PauseButton`，`AccentButtonStyle` 主按钮，图标与文字在暂停/恢复间切换，暂停前弹确认）、打开日志目录（`LogsButton`）、登录启动开关（`StartupButton`），位置不变；战网账号卡片内为切换账号（`AccountSwitchButton`）、删除所选（`AccountDeleteButton`，2026-12-30 新增）和保存当前账号（`AccountCaptureButton`）三个按钮。七个按钮均带自绘矢量图标与显式 `AutomationProperties.Name`，UIA 按钮 AutomationId 集合恰好为 `AccountCaptureButton, AccountDeleteButton, AccountSwitchButton, LogsButton, PauseButton, RescanButton, StartupButton`（排序后），按钮名称不含“语言”或英文 `language`（界面语言下拉框为 ComboBox 控件，不计入 Button 集合），无游戏语言安装、语言选择或更新按钮。
- 战网账号卡片（`Grid.Row=3`，产品标题行与产品表卡片相应顺延至 Row 4 / Row 5 / 底部说明 Row 6；2026-12-30 修正布局与下拉项数据类型后）：内部为**平铺的 3 行 × 2 列 `Grid`**（`RowSpacing="8" ColumnSpacing="12"`，行定义 3 个 `Auto`，列定义 `Auto` + `*` MinWidth 180）——左栏 `StackPanel`（`Width="190"`，垂直居中）位于 `Row=0` 并 `RowSpan="2"`（只占第 0–1 行），放“战网账号”标题与 `AccountPrimaryText`（只读“战网当前：<完整邮箱>（推断 BattleTag）”及说明性悬停提示，自动换行）；第 1 列第 0 行（`Grid.Column="1" Grid.Row="0"`）放通栏宽 `AccountComboBox`（**只列出已保存凭据快照的账号**，`Items` 直接存放纯字符串 `hstring` 标签而非 `ComboBoxItem` 控件：文本为完整未脱敏邮箱 + 可选 `[BattleTag 区域]` 和备注、当前默认邮箱后缀 `（当前）`；未保存过时为空列表并显示 `尚未保存可切换账号` Placeholder；`selectedAccountId()` 用选中字符串匹配 `accountListLabel` 反查 `accountId` 以在轮询刷新时保持选中项，避免 UIElement 容器原地改 `Content` 导致选择框视觉空白）；第 1 列第 1 行（`Grid.Row="1"`）放水平 `StackPanel`（`Spacing="10"`，`HorizontalAlignment="Left"`）依次放 `AccountSwitchButton`（仅有已保存账号选中且非 busy 时启用）、`AccountDeleteButton`（有选中已保存账号且非 busy 时启用，点击经 `showModalBox` 二次确认后只删除本地快照与索引）与 `AccountCaptureButton`（弹出 `ContentDialog`）；**第 2 行（`Grid.Row="2"`）**整行跨两列（`Grid.Column="0" Grid.ColumnSpan="2"`）放 `AccountFeedbackText`（按 success/warning/error 着色，不影响 `OverallStatus`；初始/空闲文案由 `queryAccountState` 按已保存数量给出“已保存 N 个可切换账号…”或“尚未保存可切换账号…”，Controller 轮询仅在 `lastResultKind`/`lastResultTime` 非空即存在操作反馈结果时保留原结果提示）。左栏跨第 0–1 行而反馈文字独占第 2 行，彻底消除早期版本反馈文字与左栏/按钮同占第 1 行造成的叠字问题；上下分区布局保证最小窗口宽度 `720 DIP` 下按钮不横向溢出也不与下拉框重叠（双宿主实测最小尺寸下最右按钮距窗口右缘仍有余量，15 组控件两两矩形零重叠且已通过真实截图人工看图核对）。收录弹窗含可编辑 `ComboBox` `AccountCaptureDialogCombo`（战网已记住的完整邮箱候选 + 支持手动输入完整邮箱）、可编辑 `ComboBox` `AccountCaptureTagCombo`（本机 `login_cache` BattleTag 候选 + 支持手输）及区域提示 `AccountCaptureTagHint`、备注 `TextBox`；弹窗内控件均非 `Button` 控件类型，不进入 UIA `Button` 集合断言。窗口默认尺寸为 `1040x790 DIP`，最小尺寸为 `720x560 DIP`；产品表仍占 `*` 弹性行，`ColumnHeaderGrid` 在卡片固定表头区不随滚动压缩，`ProductRow_*` 命名空间不与账号控件重叠。
- 产品表：上方“产品保护状态”标题 + 右侧统计 `ProductSummaryText`（如 `共 6 个` / `已保护 2 / 6`）；圆角卡片内 6 列（产品、类型、区域、版本、状态、错误），6 个 `Header_*` AutomationId 保持不变。列宽为星号比例 `26 / 12 / 7 / 12.5 / 17 / 25.5`、`ColumnSpacing=10`，表头宽度与 `ProductRows` 视口精确同步（扣除两侧 16/14 内边距），随窗口等比缩放、最小宽度 720 DIP 下本机 6 个产品名称/类型/版本/胶囊均完整显示。
- 行样式与单元格：行最小高 44 DIP、行间细分隔线（末行无分隔线）、指针悬停淡色高亮（`weak_ref` 避免事件循环引用）；产品名 SemiBold 主色，类型/版本为次级色；区域列 `CN` 显示蓝色圆角标签芯片（其余 `Global`/`Unknown` 仍为 `regionName` 原文文本）；状态列为“状态圆点 + 简短状态文字”胶囊（如 `已保护`/`等待读取`/`全球版跳过`/`已暂停`/`错误`，完整 `productStatusLabel` 原文写入 UIA `Name` 与悬停提示，不截断无障碍信息）；错误列非空时红色显示、为空显示 `—`，悬停提示保留完整错误。列表为空时显示引导提示 `EmptyProductsText`（不使用 `ProductRow_*` AutomationId）。
- 底部 `FooterNoteText` 仅在暂停时显示“保护已暂停，战网更新可能恢复官方语言限制。”，正常状态折叠隐藏（不常驻展示语言管理归属与全球版/PTR 跳过范围说明）。
- 图标只用绿、黄、红、灰表达总体状态；提示文字为单行 `BNet-Patcher - <简短状态>`；不展示多行产品信息或气泡面板。

#### 产品显示名与类型列（zh-CN / en-US 官方字符串）

界面“产品”和“类型”列通过 `src/status_text.hpp` 的 `productDisplayNameUi` / `productKindNameUi` 按当前界面语言取值：中文列逐字取自战网官方产品目录缓存的 `strings.zhCN`（原 `src/product.cpp` 的 `productDisplayName` / `productKindName` 保持中文不变，继续供 `--scan` 与 `state/state.json` 的 `display_name`/`kind` 字段使用，保证 JSON 不随界面语言变化）；英文列逐字取自同一官方目录的 `strings.default`（Battle.net 目录中 `default` 即英文基准字符串，缓存中键前缀含 `world_of_warcraft#` / `world_of_warcraft_display_hubpanel#` / `default#` 碎片名），同样不使用自造括号名或裸 `Retail`：

| 内部类别 | zh-CN 产品列（官方 `zhCN` 来源键） | en-US 产品列（官方 `default` 来源键） | zh-CN 类型列（来源键） | en-US 类型列（`default` 来源键） |
|---|---|---|---|---|
| `Retail` (`wow`) | `魔兽世界`（`WOW_NAME`） | `World of Warcraft` | `正式`（`default#CATEGORIES_LIVE_NAME`） | `LIVE`（`default#CATEGORIES_LIVE_NAME`） |
| `Classic` (`wow_classic`) | `魔兽世界（经典怀旧服）`（`WOW_CLASSIC_NAME`） | `World of Warcraft Classic` | `经典怀旧服`（`TYPES_WOW_CLASSIC`） | `Classic`（`world_of_warcraft#TYPES_WOW_CLASSIC`） |
| `Era` (`wow_classic_era`) | `旧世经典服务器`（`WOW_HUB_PLAY_SELECTOR_DISPLAY_NAME_CLASSIC_ERA`） | `Classic Era` | `经典怀旧服`（`TYPES_WOW_CLASSIC`） | `Classic` |
| `Anniversary` (`wow_classic_anniversary`) | `“燃烧的远征”周年纪念`（`WOW_CLASSIC_BC_ANNIVERSARY_NAME`） | `Burning Crusade Anniversary` | `经典怀旧服`（`TYPES_WOW_CLASSIC`） | `Classic` |
| `Titan` (`wow_classic_titan`) | `泰坦重铸`（`WOW_CLASSIC_TITAN_DISPLAY_NAME`） | `Titan Reforged Classic` | `经典怀旧服`（`TYPES_WOW_CLASSIC`） | `Classic` |
| `Forever` (`wowf`) | `《魔兽世界》：“无限”`（`WOW_FOREVER_NAME`） | `WoW: Forever` | `“无限”`（`WOW_HUB_TAB_TITLE_FOREVER`） | `Forever`（`world_of_warcraft#WOW_HUB_TAB_TITLE_FOREVER`） |
| `PTR` (`wow_ptr` 等) | `公开测试服`（`WOW_PTR_VERSION_TYPE_NAME`） | `PTR` | `公开测试服`（`WOW_PTR_VERSION_TYPE_NAME`） | `PTR`（`world_of_warcraft#WOW_PTR_VERSION_TYPE_NAME`） |
| `Beta` (`wow_beta` 等) | `Beta测试`（`default#TYPES_BETA_NAME`） | `Beta` | `Beta测试`（`default#TYPES_BETA_NAME`） | `Beta`（`default#TYPES_BETA_NAME`） |
| `Unknown` | 原始 product 字符串或 `未知 WoW 产品` | 原始 product 字符串或 `Unknown WoW product` | `未知`（`default#CATEGORIES_UNKNOWN_NAME`） | `UNKNOWN`（`default#CATEGORIES_UNKNOWN_NAME`） |

说明：`wow_classic` 在战网当前版本选择器中显示的是随阶段变化的资料片名（`WOW_MOP_NAME_FULL` = `“熊猫人之谜”`），为避免资料片阶段推进后硬编码名称过期，产品列采用官方稳定的 Classic 产品名 `WOW_CLASSIC_NAME`；周年服当前处于“燃烧的远征”阶段，采用其官方当前字符串（官方推进周年服阶段后如需同步更新需随程序更新修改，并同时核对 `zhCN` 与 `default`）。战网官方目录中 `wowf` 的中文名是 `《魔兽世界》：“无限”`、英文基准值是 `WoW: Forever`，都不是自造的“永久服”/`Permanent`；en-US 中 `CATEGORIES_LIVE_NAME` 与 `CATEGORIES_UNKNOWN_NAME` 的目录原值即全大写 `LIVE` 与 `UNKNOWN`，保持与 `zhCN` 相同的按源键逐字取值规则（2026-12-31 已用脚本从本机 `%LOCALAPPDATA%\Battle.net\Cache` 目录缓存 JSON 中逐项提取核对全部 en-US 值）。

#### 界面 i18n 设计（2026-12-31 新增，zh-CN / en-US）

- **字符串目录（每种语言一个文件）**：`src/i18n.hpp` 定义 `StrId` 枚举与 `trView`/`tr`/`trFormat`/`trUtf8`/`trFormatUtf8`；`src/i18n.cpp` 只保留语言解析、原子活动语言与查找/格式化（`trFormat` 单遍 `{0}`/`{1}` 占位替换），不含具体文案。各语言文案拆到独立文件：简体中文 `src/i18n_zh_cn.cpp`（`kZhCN`）、英文 `src/i18n_en_us.cpp`（`kEnUS`），每个文件一项 `{StrId::Name, L"..."}`、顺序与 `StrId` 完全一致，各自用 `static_assert(validateEntries(...))` 在编译期验证本语言表 `StrId` 顺序和非空（`None` 除外）；共享 `Entry` 结构、`kCount` 与 `validateEntries` 在内部头 `src/i18n_strings.hpp` 声明。跨服切换结果中的“国服环境 / 国际服 X 环境”标签也改用 `StrId::AccountEnvLabelCn`/`AccountEnvLabelIntl` 走同一目录，业务代码中不再硬编码中文界面文案。活动语言保存在 `std::atomic<int>`，UI 线程与 Controller 工作线程并发读取安全。
- **语言解析与持久化**：`Settings.uiLanguage` 对应 `settings.json` 的 `"ui_language"`（`"auto"` 默认 / `"zh-CN"` / `"en-US"`，大小写不敏感规范化，未知值回退 `"auto"`；属于 `schema_version = 1` 的可选增量字段，不升 schema、不破坏旧版读取）。`"auto"` 先查可选环境变量 `BNP_UI_LANGUAGE`（仅识别显式 `zh-CN`/`en-US`，供测试覆盖），再调 `GetUserDefaultUILanguage()`（`PRIMARYLANGID == LANG_CHINESE` 取 `zh-CN`，其余取 `en-US`）。`main.cpp` 在 `loadSettings` 成功后、Bootstrapper 前调用 `setActiveUiLanguage`，因此缺 Runtime 弹窗和后续 GUI 启动错误都使用用户所选语言。
- **即时切换入口**：状态窗口 `UiLanguageComboBox`（`SelectionChanged` 回调由 `updatingUiLanguageCombo_` 守卫，`Items` 存纯字符串）与托盘 `Language` 子菜单（`ID_TRAY_LANG_AUTO/ZHCN/ENUS = 1009/1010/1011`，勾选状态由 `uiLanguagePreference` 回调提供）统一调用 `UiSession::setUiLanguagePreference`：先写 `settings.json`（写失败弹 `MsgSettingsSaveFailedGeneric` 且不改变当前语言），再 `setActiveUiLanguage`，然后 `MainWindow` 调 `applyStaticTexts()`（集中设置所有静态 XAML `Text`/`ToolTip`/`AutomationProperties.Name`）并清空 `lastRenderSignature_`/`lastAccountListSignature_` 触发重绘。`renderSnapshot()` 的 `signature` 与 `renderAccountCard` 的 `listSig` 都包含 `activeUiLanguage()`，确保静态文本、表头、按钮、账号下拉框 `（当前）`/` (Current)` 后缀、卡片提示与产品行内原地更新的单元格同步刷新；`TrayApp::pollStatus()` 同时比较 `lastTip_`，状态图标未变时也能在 500 ms 内更新托盘悬浮提示语言。
- **状态/结果与错误码本地化**：账号消息统一经 `accounts.cpp` 的 `formatAccountMessage`/`makeAccountOpResult` 生成（见 `13-account-switching.md`）。产品 `diagnostic`、策略 `reason`、`adapter`/`process`/`agent`/payload 常见 snake_case 错误码在 UI 展示时经 `localizedErrorDisplay` 映射为简短本地化文案（如 `unsupported_agent_hash` -> `Agent 版本不受支持` / `Unsupported Agent version`），未收录的新错误码原样透传原文，绝不吞掉未知诊断信息；`state.json`、日志和 `--scan` 输出中的错误码、状态码保持原始英文代码不变。`--scan` 与 `--verify-agent` 的 stdout/stderr 文本为纯英文（与构建脚本一致，不做 i18n），GUI `MessageBoxW` 启动错误为本地化文案。
- **非 i18n 边界**：`scripts/*.ps1` 输出/异常提示、`CMakeLists.txt` 与 `cmake/*.cmake` 消息全部硬编码英文（见 `AGENTS.md`）；本工具内部字符串用 UTF-8 或宽字符 `L"..."` 字面量（构建已统一 `/utf-8`），日志中只写 `ui_exception_caught` 等英文事件与错误码。
- **本轮实测验证（2026-12-31）**：`scripts/build.ps1`（默认 pwsh 7）构建并运行 CTest 5/5 通过（`bnp_unit_tests` 新增双语产品名/错误码/占位格式化与 `ui_language` 规范化断言；`bnp_account_tests` 新增中英文收录/切换/空闲提示与跨语言重译断言，原有中文断言显式固定 `ZhCN` 使其不依赖测试机语言；`bnp_bootstrap_tests` 新增 en-US Runtime 缺失文案断言）；`test-cli.ps1` 在 pwsh 7 与 powershell 5.1 下通过。`smoke-tray.ps1` 新增 `-UiLanguage`（默认 `zh-CN`）并在脚本与 UIA 子进程开始时调用 `SetThreadDpiAwarenessContext(-4)`（修正 175% 缩放 3840×2160 屏幕上 `powershell.exe` 默认 DPI-unaware 导致虚拟坐标缩放与最小尺寸夹取断言失败的问题，尺寸断言统一按 DIP 比较），在 `pwsh` 与 `powershell.exe`（5.1）下分别以 `-UiLanguage zh-CN` 和 `en-US` 加 `-RequireLocalBaseline` 全部通过（每种均验证 `UiLanguageComboBox` 选中项非空且为 `简体中文`/`English`、表头与暂停底部文案匹配语言、固定 7 按钮集合与无游戏语言按钮）。在隔离目录用真实窗口做 `CopyFromScreen` 截图并人工查看：`zh-CN` 默认/最小尺寸/收录弹窗、`en-US` 默认/最小尺寸/收录弹窗、托盘英文菜单，以及通过 UIA 在窗口内从 `zh-CN` 实时切换到 `English`（`settings.json` 同步落盘为 `en-US`、选择框视觉与 UIA 选中项均显示 `English`）与通过托盘菜单命令双向切换并持久化；全程 `ui_exception_caught` 计数为 `0`，干净退出码 0，未点击保存凭据或切换账号，`build/app/` 保持纯净暂存文件。加入 i18n（文案拆分为 `i18n_zh_cn.cpp` / `i18n_en_us.cpp` 独立语言文件后）干净发布目录实测总大小 **2,056,166 字节（约 1.961 MiB）**，仍低于 2 MiB（二进制）及 2–8 MiB 研究预算，文件清单仍为原 7 项不变。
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

WebView2 只是 WinUI NuGet 的传递构建依赖：界面未使用 WebView2。`Microsoft.UI.Xaml.winmd` 的接口元数据包含 `IWebView2` 类型签名，因此 C++/WinRT 元数据投影需要 WebView2 的 `.winmd` 作为编译期引用（WebView2 targets 在 WinUI 场景下默认提供）；这不会给 EXE 带来运行时 WebView2 依赖。`StageWinUiApp.cmake` 严格按允许列表复制运行时文件，`app/` 中**不包含** `WebView2Loader.dll` 或 `Microsoft.Web.WebView2.Core.dll`/`winmd`，`dumpbin /dependents` 实测 EXE 也不导入 `WebView2Loader.dll`。`winui-bin/` 作为 MSBuild 原始输出目录可能带有 NuGet 复制到本地的 WebView2 中间副本与 `.pdb`/`.winmd`，这些都不会进入 `app/`。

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

## 3. 构建系统：CMake/Ninja + 微软官方 MSBuild C++ XAML targets

本项目**只使用微软官方 MSBuild C++ XAML targets** 和 VC/MSBuild 原生构建流水线，**不再提供也不允许回退到自写 XAML 编排**。原先的 `ui/NativeXaml.targets`（及其中 `BnpXamlPass1/2`、`BnpXamlResources`、手写包装 `.cpp` 生成逻辑）已经彻底删除：`.vcxproj` 不再 `<Import>` 它，`CMakeLists.txt` 也不再依赖它，仓库中没有任何替代性的 XAML 编排 `.targets` 文件。

### 3.1 VS 必需组件（最小闭包安装方式与 GUI 备选对比）

微软官方 C++ XAML targets（`Microsoft.Windows.UI.Xaml.CPP.Targets`、`8.21\Microsoft.Windows.UI.Xaml.CPP.Targets`、`Common.Targets` 等）由 VS 包 **`Microsoft.VisualStudio.Windows.Build`**（VSIX）提供；`Application Type\Windows Store` 的平台 props/targets 由同一依赖闭包内的 `Microsoft.VisualStudio.VC.MSBuild.v180.Base.UWP` / `X64.UWP` / `X86.UWP` 提供。依赖检查（与 `CMakeLists.txt` 配置前置检查一致）只要求这三类本项目实际导入/使用的文件存在：`MSBuild\Microsoft\WindowsXaml\v*\Microsoft.Windows.UI.Xaml.CPP.Targets`、`MSBuild\Microsoft\VC\v*\Application Type\Windows Store\10.0\Default.props` 与 `Platforms\x64\Platform.props`。

**不检查 `Microsoft.VCLibs.Desktop` Extension SDK（本项目编译用不到）**：闭包里的 `Microsoft.VisualCpp.CRT.Appx.Desktop.140.Msi` 会把 `VCLibs.Desktop` 装到 `%ProgramFiles(x86)%\Microsoft SDKs\Windows Kits\10\ExtensionSDKs\...`（无空格 `ExtensionSDKs`），但本项目根本不需要它。虽然 `DesktopCompatible=true` 会让 `Microsoft.Cpp.Common.props` 设置 `CrtSDKReferenceInclude`，官方 `Microsoft.CppBuild.targets` 中的 `ComputeCrtSDKReference` Target 触发条件却是 `'@(ClCompile)' != '' and '$(WindowsAppContainer)' == 'true' and '$(UseCrtSDKReference)' != 'false'`，且只有 `/MD`（`MultiThreadedDll`）或 `/MDd`（`MultiThreadedDebugDLL`）才会设置 `UseCrtSDKReferenceConfig` 生成 `<SDKReference>`。本项目 `AppContainerApplication=false` 且 `Link.AppContainer=false`（实测 MSBuild 求值 `WindowsAppContainer = 'false'`），并使用静态 CRT `/MT`（Release）/ `/MTd`（Debug），实测执行 `ComputeCrtSDKReference` 后 `@(SDKReference)` 数量为 **0**（若真触发 `/MT` + `WindowsAppContainer=true` 反而会被 `MSB8024` 报错拦下，真实构建 0 错误通过也印证该 Target 被跳过）。因此脚本只检查编译真正依赖的文件，不检查包 ID，也不检查这个用不到的 Extension SDK（同时移除不再需要的 `-MicrosoftSdksRoot` 参数）。

**推荐入口（一键检测 + 只装缺失项）**：直接运行 `scripts/install-build-deps.ps1`（默认平台 `pwsh`：`pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1`；Windows PowerShell 5.1 同样兼容）。它会按文件是否具备判断 MSVC x64 工具链、CMake/Ninja、完整 Windows SDK、MSBuild、NuGet targets 与官方 XAML targets 是否已满足，只把缺失项传给微软官方安装器；缺 XAML targets 时自动按下面的 `ComponentGroup.MSIX.Packaging` 最小闭包补装。加 `-DryRun` 只预览计划和预估下载量，加 `-Yes`（或 `-Y`）绕过询问直接安装。它的全部检测与实例发现函数放在 `scripts/build-deps-common.ps1`，与 `build.ps1` 构建前检查共享同一份实现。确认执行安装时，若当前进程未提升，脚本通过共享的 `Invoke-SetupProcess -Elevate`（`ProcessStartInfo.Verb = 'runas'`）自动请求一次 UAC 提权运行微软官方安装器（`setup.exe` 或校验签名后的 `vs_BuildTools.exe`），原终端保留交互确认与安装后验证输出；依赖已满足、`-DryRun`、用户取消或 `build.ps1` 均不请求 UAC。若用户在 UAC 弹窗取消或拒绝提权，`Invoke-SetupProcess` 返回 `1223`（`ERROR_CANCELLED`），脚本打印英文中止提示后直接以退出码 `1` 结束，不进入安装后轮询也不误列历史 `dd_*.log`。

按当前机器已安装包集合（`_Instances\<id>\state.packages.json` 与 `Packages\` 目录一致）和通道目录 `catalog.json` 的非 Optional 依赖闭包计算。核对 VS Installer 自身源码（反编译本机 `setup.exe` 4.14.1015）发现两条不同入口：

- GUI「单个组件」页 `IndividualComponentsPageViewModel.GenerateComponentVMs` 调用 `IsVisible(includeGroups: false)`，**过滤掉 `isUiGroup=True` 的项**；在 GUI 里可见且能拉到 `Windows.Build` 的最小组件只有 `.NET WinUI 应用开发工具`（闭包含大量 C# 组件，实测用户截图中安装器右下角显示「要求的总空间 8.05 GB」）。
- 官方命令行 `--add` / `.vsconfig` 导入走的是 `CommandLineUtilities.SelectPackagesAsync` → `TrySelectPackageAsync`：**该方法只查 `allSelectables`（所有 `Workload` + 所有 `Component`（含 `isUiGroup=True`）+ `Extension`），不检查 `IsUIGroup`**；选中后通过 `SelectAsync` 更新 `ISelectionHandler`，最终 `GetSelectedPackages(product)` 收集 `IsSelected` 项传给引擎 `ProductModifierOptions`（同样不检查 `IsUIGroup`）。因此可以直接用 `--add` 指定更干净的组件 ID，无需在 GUI「工作负荷」或「单个组件」里勾整组。

#### 首选（最小闭包、不带 C# 子组件）：官方 `setup.exe modify --add` 添加 `ComponentGroup.MSIX.Packaging`

```powershell
# 1. 先关闭所有已打开的 Visual Studio Installer 窗口（避免单实例互斥锁 DevdivInstallerUI 冲突）
# 2. 在管理员 PowerShell 中执行（安装器本身会按微软正常流程处理权限/安装）：
& "C:\Program Files (x86)\Microsoft Visual Studio\Installer\setup.exe" modify `
  --installPath "C:\Program Files\Microsoft Visual Studio\18\Enterprise" `
  --add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging --passive
```

- **ID 与类型**：`Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging`，`catalog.json` 中 **`type='Component'`（不是 `Workload`）**，直接依赖只有 `PackageGroup.MSIX.Shared`（非 Optional），`IncludeRecommended` 默认 `false`。
- **实测只读预演验证**：运行 `setup.exe export --installPath <本机实例路径> --config <temp.vsconfig> --quiet --add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging`（纯只读，只写临时 `.vsconfig`，不安装）退出码 `0`，日志只有 `Adding packages from --add` 而无 `Cannot find` 警告；生成的 `.vsconfig` 的 `components` 数组仅比基线多出这一项。对照测试中传 `PackageGroup.UWP.Common.Build`（`type=Group`）或 `Windows.Build`（`type=Vsix`）均报 `Cannot find package ... in product graph` 且不进入 `.vsconfig`（它们不在 `allSelectables`）。
- **闭包内容（按 x64 实例适用变体过滤闭包与安装前真实已装集合计算，并与微软安装器日志核对一致）**：
  - 新增 **59 个包 ID** 记录到实例清单：其中 **53 个为实际下载安装的 payload 包**（对应 80 个含语言/架构限定的包实例）、**6 个为零 payload 的 `Group`/`Component` 元包记录**；精确增量下载 **365,605,945 字节（348.67 MiB）**。该结果已与微软安装器自身日志 `dd_installer_elevated_20261225011153.log` 逐项比对：**59 个新增 ID 与 `state.packages.json` 的安装前后差集完全相等，payload 总字节一字节不差**。（早期文档写的“61 包 / 347.29 MiB”是旧脚本只按包 ID 建表、把 `MinShell.Targeted` 错选为 `arm64` 变体而未按本机适用性过滤的结果：混入了 `vcvars.ARM64_X64.Shortcuts` 与捷克语 `MinShell.Resources.arm64`，并漏掉了早已安装、无需下载的 `MinShell.Resources.x64` 路径统计口径。）
  - **闭包中所有 `type='Component'` 的包只有 `ComponentGroup.MSIX.Packaging` 自身这 1 个**，`type='Workload'` 的包为 **0 个**。也就是说安装后用户在「单个组件」的「安装详细信息」里不会看到 `.NET Framework 4.8 SDK`、C# Roslyn、ClickOnce、SQL CLR、图形编辑器、.NET 分析工具等子组件；已勾选的用户原有项（MSVC、CMake、SDK 28000、.NET 运行时等）不受影响。
  - 闭包中实际提供本项目所需文件的官方包：`Windows.Build` VSIX（提供 `WindowsXaml` C++ targets）与 `VC.MSBuild.v180.Base/X64/X86.UWP`（提供 `Application Type\Windows Store` 平台 props）。闭包还附带 `CRT.Appx` 系列 MSI（其中含 `VCLibs` Extension SDK），但本项目 `/MT`、`AppContainer=false` 编译并不使用它们。
  - 如实说明闭包中额外附带的非构建核心项：最大项是 `PackageGroup.MSIX.Shared` 固定依赖带来的 `Microsoft.Net.CoreSDK.50`（.NET 5.0 SDK MSI，下载约 122.35 MiB），以及 `UWP.Common.Build` / MSIX 工具链附带的调试器 `CoreClr`/`OneCore` VSIX 与 `Windows.Tools` VSIX/MSI（合计约百余 MiB 下载）和一个 `Windows.SDK.BuildTools 26100` NuGet（约 21.5 MiB）。这些均由 VS Installer 官方解析、安装和登记，之后可以用 `setup.exe modify --installPath <同一路径> --remove Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging --passive` 原路移除（关闭 VS Installer 窗口后执行）。

#### 备选（只用图形界面、不想敲命令）：「单个组件」勾选 `.NET WinUI 应用开发工具`

- 名称 `.NET WinUI 应用开发工具`（`zh-cn` 精确标题，类别 `开发活动`），ID `Microsoft.VisualStudio.Component.WindowsAppSdkSupport.CSharp`，`isUiGroup` 未设置，在「单个组件」页可直接勾选。
- 会连带 `.NET Framework 4.8 SDK`、`.NET Framework 4.7.2 目标包`、`C# 和 Visual Basic Roslyn 编译器`、`C# 和 Visual Basic`、`ClickOnce 发布`、`SQL Server 的 CLR 数据类型`、`Developer Analytics Tools`、`.NET 分析工具`、`文本模板转换`、NuGet 包管理器等子组件（自动依赖，不要手动取消，否则父组件回滚）；增量下载约 1,781.8 MiB，安装器预览「要求的总空间」达 **8.05 GB**（用户截图实测）。`C++ WinUI 应用开发工具`（`Component.WindowsAppSdkSupport.Cpp`）增量更大（下载约 2.82 GiB，还含 ARM64 编译器和 SDK 26100），同样不推荐。
- 因为两者装完后官方 targets 文件路径完全相同（`MSBuild\Microsoft\WindowsXaml\v18.0\...`），所以 `ui/BNet-Patcher.WinUI.vcxproj` 的写法与 CMake / `build.ps1` 的文件存在性前置检查**对两种安装方式完全通用**。

#### “最小依赖”的精确口径与干净系统边界（勿混用）

- **348.67 MiB 只是“本机增量”不是“独立完整闭包”**：上述 59 个新增包 ID（53 个下载包）/ 348.67 MiB 是机器上**已经装有** MSVC x64 编译工具、CMake/Ninja、MSBuild.exe、CoreEditor/MinShell（含对应 x64 语言资源）以及完整 Windows 11 SDK（本机为 `10.0.28000`）后新增的包数与下载量，经微软安装器实际日志逐项验证一致。
- **干净系统只装 VS Installer + `MSIX.Packaging` 不能构建本项目**：把已装包集合置为空集按早期未区分变体的非 Optional 闭包口径计算，得到 207 个包、payload 下载约 794.7 MiB（约 0.83 GB），且该闭包内（以下为空集静态口径历史数据）：
  - 没有任何 MSVC 编译器包（`VC.Tools` 数量为 0，没有 `cl.exe`/`link.exe`/MSVC 头文件；只有 MSBuild 的 C++ 任务扩展 `VC.MSBuild.v180.Base`）；
  - 没有任何 CMake / Ninja 包；
  - 没有任何完整 Windows SDK 本体安装包（`Win11SDK`/`Win10SDK` 数量为 0，缺少 `Include`/`Lib`/`UnionMetadata`；只有含 `makepri.exe` 等工具的 `Windows.SDK.BuildTools` NuGet）；
  - 不含完整 `MSBuild.exe` 主程序包（`Microsoft.Component.MSBuild` 不在闭包中）。
- **干净系统下要构建本项目的完整官方组件组合**（按空实例非 Optional 并集闭包精确去重）：基础工具链 `VC.Tools.x86.x64` + `Windows11SDK.28000` + `Component.MSBuild` + `VC.CMake.Project` 本身需 103 包、约 1.14 GiB（1,144.7 MiB）下载；再叠加 `ComponentGroup.MSIX.Packaging` 后的**并集闭包**合计 **299 个包、约 1.80 GiB（1,799.7 MiB）** 下载（其中叠加 targets 补丁相对干净基础工具链新增约 196 包、655 MiB，因为基础 VS 组件在空系统也需补齐）。
- **“最小”的严格含义**：在**能通过 `setup.exe modify --add`（或 `--config`）被官方选择器接受（属于 `allSelectables`）的所有 `Workload` 和 `Component` 根节点中**（本机已装基础上闭包含 `Windows.Build` 者全部遍历排序），`ComponentGroup.MSIX.Packaging` 严格排名第一（347.3 MiB）；第二名是 `ComponentGroup.Maui.Windows`（493.8 MiB，无关 MAUI 组件），其后是 1 GiB 以上的 UWP 组。数学原因：`Windows.Build` 的非 Optional 父包只有 4 个，其中 `Vsix` 类型 `DesktopBridge.Build` 和 `Group` 类型 `PackageGroup.UWP.Common.Build` 均不被 `--add` 接受（实测 `Cannot find`），余下两个 UWP VC 大组闭包都超过 1.3 GiB。若彻底脱离 `--add` 白名单、直接调用底层 Setup Engine 接口塞入 `PackageGroup.UWP.Common.Build`（`type=Group`），理论上本机增量可压到 34 包 / 181.2 MiB，但那不属于微软公开命令行接口用法，且仍只适用于已装基础工具链的机器，本项目不采用该做法。

在装好上述任一项组件的机器上：

- `ui/BNet-Patcher.WinUI.vcxproj` 按微软官方 WinUI 3 C++ 未打包桌面模板设置 `ApplicationType=Windows Store`、`ApplicationTypeRevision=10.0`、`AppContainerApplication=false`、`AppxPackage=false`、`WindowsPackageType=None`、`DesktopCompatible=true`（另设 `MinimalCoreWin=false`、`UseWinUI=true`、`WinUISDKReferences=false`、`EnableMsixTooling=false`）。
- 官方 `Microsoft.Cpp.Common.props` 因 `WindowsStoreApp=true` 导入官方 `Microsoft.Cpp.AppContainerApplication.props`，自动将 `TargetPlatformIdentifier` 设为 `UAP`，并把 `_CppCommonExtensionTargets` 设为 `$(MSBuildExtensionsPath)\Microsoft\WindowsXaml\v$(VisualStudioVersion)\Microsoft.Windows.UI.Xaml.Cpp.targets`；随后官方 `Microsoft.CppCommon.targets` 自动 `<Import>` 该文件。
- 根 `CPP.Targets` 根据 `TargetPlatformIdentifier=UAP` 且 `TargetPlatformMinVersion=10.0.17763.0` 重定向到官方 `8.21` targets，再与 NuGet `Microsoft.WindowsAppSDK.WinUI` 的 `Microsoft.UI.Xaml.Markup.Compiler.interop.targets` 衔接（`DefaultXamlRuntime=WinUI`，不走 Windows Kits 内置 UWP XAML 编译器）：
  - `_ClCompile` 的 `BeforeClCompileTargets` 运行官方 `MarkupCompilePass1`（产出 `*.xaml.g.h`、`XamlTypeInfo.Impl.g.cpp` 等），随后 CppWinRT / `Midl` / `mdmerge` 产出中间 `BNetPatcher.winmd` 与投影头；
  - `ComputeCompileInputsTargets` 中官方 `ComputeXamlGeneratedCompileInputs` 把 `XamlTypeInfo.g.cpp`（`CompilerIteration=XamlGenerated`）和 `XamlTypeInfo.Impl.g.cpp` 加入 `ClCompile`；
  - `AfterBuildCompileTargets` 按官方顺序执行 `ComputeLinkInputsTargets` → `CreateWinMD` → `MarkupCompilePass2`（生成 `*.xaml.g.hpp`、`XamlTypeInfo.g.cpp` 和 `.xbf`）→ `CompileXamlGeneratedFiles`；
  - `ClInclude` 项带 `<DependentUpon>App.xaml</DependentUpon>` / `<DependentUpon>MainWindow.xaml</DependentUpon>`（官方模板原有写法），使 XAML 编译器建立 `ClassToHeaderFileMap`，`XamlTypeInfo.g.cpp` 自动 `#include` 各页面的 `.xaml.h` 与 `.xaml.g.hpp`（其中含模板显式实例化），无需任何手写包装 `.cpp`；
  - 官方 `XamlPreLink`（`BeforeTargets="Link"`）把 `CompilerIteration=XamlGenerated` 的 `.obj` 并入链接输入；
  - `.xbf` 由官方 `interop.targets` 的 `CopyGeneratedXaml` / `CopyFilesToOutputDirectory` 链复制到 `OutDir`；
  - `.pri` 由已随 NuGet 还原的官方 `Microsoft.Windows.SDK.BuildTools.MSIX` MRT Core targets（`EnableCoreMrtTooling=true`，调用 `MakePri.exe`）生成：对 `OutputType=WinExe` 自动置 `PrependPriInitialPath=false` → `PriIndexName` 为空（因此 URI 为根相对的 `ms-appx:///App.xaml` 和 `ms-appx:///MainWindow.xaml`），输出 `$(TargetDir)BNet-Patcher.pri`（`$(TargetName).pri`，不是 `resources.pri`）。
- 官方 `AppContainerApplication.props` 默认把 `Link.AppContainer` 和 `Link.EnableUAC` 设为面向 UWP 的值；本项目在 `ItemDefinitionGroup` 中显式恢复桌面值 `AppContainer=false`、`EnableUAC=true`、`UACExecutionLevel=AsInvoker`，并引入官方模板式 `ui/app.manifest`（`supportedOS` Win10/11 + `dpiAwareness` PerMonitorV2），最终嵌入清单包含 `asInvoker`、`uiAccess="false"`、`PerMonitorV2`。
- 编译宏 `DISABLE_XAML_GENERATED_MAIN` 和 `_VSDESIGNER_DONT_LOAD_AS_DLL` 继续关闭生成的 `wWinMain` 与 VS 设计器 DLL 导出，由 `src/main.cpp` 管理生命周期；MSBuild `/MT`（Debug `/MTd`）链接 CMake 产出的同运行库 `bnp_core.lib`，PCH 仅用于 `ui/` 下 UI `.cpp`。

### 3.2 CMake 与脚本入口（配置阶段硬检查）

- 标准入口不变：`& .\scripts\build.ps1 -Configuration Release`（或 `Debug`）。脚本默认平台为 `pwsh`（PowerShell 7），所有 `scripts/*.ps1` 同时兼容 Windows PowerShell 5.1（`powershell.exe`）。
- **共享编译依赖前置检查**：`build.ps1` 在导入 `vcvars`、运行 CMake 配置或 MSBuild 之前，dot-source `scripts/build-deps-common.ps1` 执行与 `install-build-deps.ps1` **完全相同**的依赖检查（MSVC x64、CMake/Ninja、完整 Windows SDK、MSBuild.exe、NuGet.targets、官方 XAML targets 与 UWP Windows Store x64 平台 props 共 6 类）。通过 `vswhere -products *`（含 Build Tools，回退 `_Instances\*\state.json`）枚举全部实例并优先选依赖全满足的实例（也可用 `-VsInstallationPath` 指定优先实例）。
- **缺依赖只提醒不安装**：若没有任何实例全部满足，`build.ps1` 打印候选实例逐项 `[已具备]/[缺少]` 明细与原因，明确提醒先运行 `scripts/install-build-deps.ps1`（给出默认 `pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1` 与 5.1 `powershell.exe` 两条命令及 `-DryRun` / `-Yes` 用法），随后 `throw` 终止（直接 `pwsh -File` / `powershell.exe -File` 退出码为 `1`；交互式 `&` 调用抛出可捕获异常而**不会用 `exit` 关闭用户终端**）。**不自动调用安装器、不修改 VS、不下载、不回退自写 targets**。
- `CMakeLists.txt` 也保留配置阶段的官方 targets 前置 `FATAL_ERROR`（供绕过 `build.ps1` 直接调 CMake 的场景），报错中同样指向 `scripts/install-build-deps.ps1` 与手动 `MSIX.Packaging` 最小闭包方案（含 GUI 备选 `.NET WinUI 应用开发工具` 及其 8 GB 体积提示）。
- CMake 配置阶段执行一次 MSBuild `Restore`（获取 Foundation 头文件与 `Bootstrap.lib` 以编译 `bnp_bootstrap_tests`）。
- Ninja 自定义命令通过 `cmake/RunMsBuild.cmake` 运行 MSBuild `Restore` 和 `Build`：完整 stdout/stderr 保存到 `build/winui-logs/`，成功时只打印摘要行，失败时完整输出日志并让构建失败。
- `cmake/StageWinUiApp.cmake` 使用**允许列表**重建唯一干净便携目录 `build/app/`（只复制 `BNet-Patcher.exe`、`Bootstrap.dll`、两个 `.xbf`、`BNet-Patcher.pri`，加上 x86 插件和 `signatures/`），**不再向 `build/` 根目录复制 EXE/DLL/XBF/PRI**。MSBuild 原始链接输出中的中间 `.winmd`、`.pdb` 和 WebView2 副本留在 `build/winui-bin/`，不进入 `build/app/`。
- 固定目录布局：CMake Ninja 主构建树为 `build/`（`scripts/build.ps1` 固定 `-B build -G Ninja`，检测到非 Ninja 的 `CMakeCache.txt` 会在配置前报错提醒清理）；原生测试可执行文件输出到 `build/bin/`、`bnp_core.lib` 到 `build/lib/`；Win32 插件子构建在 `build/payload-build/`；测试脚本从 `build/app/` 复制到 `build/test-output/` 下的隔离目录运行。

### 3.3 PRI / XBF 与 x86 插件外置的决定

`06-decisions.md` 与 `05-roadmap.md` 允许“内嵌/同目录 x86 插件”以及由后续原型决定“PRI/XBF 是否外置”。原型实测后确认采用**同目录外置**：

- `agent-hook-x86.dll` 直接放在 EXE 同目录（无需资源提取和运行时哈希释放逻辑）；
- `App.xbf`、`MainWindow.xbf` 和 `BNet-Patcher.pri` 直接放在 EXE 同目录，外置 `.xbf` 与 `.pri` 配合在实测中正确加载全部控件；
- 不在运行时向 `state/` 释放任何文件。

## 4. 实测体积与依赖

### 4.1 `build/app/` 干净发布目录（Release；2026-12-30 起统一到此路径，含 2026-12-30 删除卡片视觉修正后实测体积）

| 文件 | 字节数 |
|---|---:|
| `BNet-Patcher.exe` | 1,426,432 |
| `agent-hook-x86.dll` | 148,480 |
| `Microsoft.WindowsAppRuntime.Bootstrap.dll` | 399,928 |
| `App.xbf` | 692 |
| `MainWindow.xbf` | 11,357 |
| `BNet-Patcher.pri` | 12,928 |
| `signatures/agent-9922.json` | 2,783 |
| **合计（7 个文件，2 个目录）** | **2,002,600（约 1.910 MiB / 1,955.66 KiB）** |

其中（官方 MSBuild C++ XAML targets 构建、含官方中文产品名、`app.manifest`、内嵌品牌图标 `app.ico`、账号切换（含跨服环境同步与删除已保存快照）与 UI 生命周期加固后实测）：

- 核心 EXE + x86 插件 = `1,574,912` 字节（约 1.502 MiB）。
- PRI + XBF 合计 `24,977` 字节（约 24.39 KiB），XBF/PRI 与图标均在原有 7 文件布局内交付，发布目录文件清单未增加。
- `Bootstrap.dll` 是 399,928 字节的本地引导 DLL（不是完整 WinUI 框架）；框架本体由共享 `Microsoft.WindowsAppRuntime.1.8` 提供，**不计入也不复制进**应用目录；BattleTag 读取使用 Windows 10+ 系统自带 `winsqlite3.dll` 运行时动态加载，不捆绑 SQLite 库或 DLL。
- 相比提交 `2ece858` 的 Frida + Win32 版本（104,155,648 字节，约 99.33 MiB），当前应用目录约为其 **1.92%**。
- 运行后程序会在同目录生成 `settings.json`（默认约 170 字节）以及 `logs/`、`state/`、`backups/`（用户运行数据，不属于静态发布文件）；账号切换另使用 `state/accounts/` 存放凭据快照与索引（同样属于运行时生成数据）。**注意：`build/app/` 是由构建系统拥有的暂存目录，`StageWinUiApp.cmake` 每次暂存都会整体重建它（且运行中的 `build/app/BNet-Patcher.exe` 会导致重建复制失败）**；需要长期运行或保存账号快照时请把 `build/app/` 复制到其他目录使用，构建前先退出运行中的实例。仓库内测试脚本一律复制 `build/app/` 到 `build/test-output/` 下运行（含 `test-cli.ps1`，因 `--scan` 也会在 EXE 目录生成默认 `settings.json`），不直接执行 `build/app/` 内的 EXE。

研究预算 `2–8 MiB` 为估算区间，最新实测 `2,002,600` 字节（约 `1.910 MiB`）仍低于 2 MiB（`2,097,152` 字节）、处于估算目标内且未使用 UPX 或任何压缩。（历史基线：2026-12-23 首次迁移为 1,636,073 字节 / 约 1.560 MiB；2026-12-29 视觉现代化后、账号切换前为 1,662,612 字节 / 约 1.586 MiB；跨服环境同步后、UI 生命周期加固前为 1,961,357 字节 / 约 1.870 MiB；UI 生命周期加固后、删除功能前为 1,991,565 字节 / 约 1.899 MiB；删除功能初版提交 `673fbd5` 为 2,004,230 字节 / 约 1.911 MiB（该版卡片存在反馈文字同格重叠，已由后续修正提交取代），仅作历史记录。）

### 4.2 二进制依赖（`dumpbin` 实测）

- `BNet-Patcher.exe` 导入（加入账号切换后最新实测导入表）：`bcrypt.dll`、`CRYPT32.dll`（账号快照外层 DPAPI 信封）、`COMCTL32.dll`、`SHELL32.dll`、`ole32.dll`、`OLEAUT32.dll`、`USER32.dll`、`GDI32.dll`、`ADVAPI32.dll`、`KERNEL32.dll` 和两个 WinRT API Set（`api-ms-win-core-winrt-l1-1-0.dll`、`api-ms-win-core-winrt-error-l1-1-1.dll`），以及本地 `Microsoft.WindowsAppRuntime.Bootstrap.dll`。
- **不导入** `MSVCP140.dll`、`VCRUNTIME140.dll`、`VCRUNTIME140_1.dll`（MSVC 运行库为静态 `/MT`）；**不导入** `Microsoft.UI.Xaml.dll`、`Microsoft.WindowsAppRuntime.dll`、`WebView2Loader.dll` 或任何 Frida/JS DLL。
- `Microsoft.WindowsAppRuntime.Bootstrap.dll` 静态只依赖系统 API Set/UCRT，`Microsoft.WindowsAppRuntime.dll` 位于**延迟加载**段（实测 `dumpbin /imports` 的 delay load 段）。
- 嵌入清单由 MSVC 链接器与 `ui/app.manifest` 合并生成（`mt -inputresource` 实测提取确认 `requestedExecutionLevel level="asInvoker" uiAccess="false"`、`dpiAwareness` = `PerMonitorV2`、`supportedOS` `{8e0f7a12-...}`），DPI 运行时实测 `GetAwarenessFromDpiAwarenessContext` 返回 `2` = `DPI_AWARENESS_PER_MONITOR_AWARE`。

### 4.3 用户运行要求

目标机器需要：

1. Windows 10 1809（`10.0.17763.0`）或更高版本（代码 `TargetPlatformMinVersion` 设为 `10.0.17763.0`）；
2. 已安装共享 **`Microsoft.WindowsAppRuntime.1.8` x64 Runtime**（最低框架版本 `8000.616.304.0`）；
3. 完整复制 `build/app/` 目录内容（EXE、`agent-hook-x86.dll`、引导 DLL、两个 `.xbf`、`.pri` 和 `signatures/`），不能只复制 EXE。

缺少第 2 项时明确报错退出，不自动下载、安装或请求 UAC。

## 5. 原生托盘桥与 WinUI 消息泵集成要点

实现中验证了两个重要事实：

1. **`HWND_MESSAGE` 消息专用窗口与 WinUI 消息泵不兼容 `PostMessage` 派发。** 最初沿用 `CreateWindowExW(..., HWND_MESSAGE, ...)` 时，`SendMessage`（跨线程同步直达窗口过程）可以工作，但 `PostMessage` 投递的托盘回调（`WM_TRAY_CALLBACK`）和菜单命令（`WM_COMMAND`）未被 WinUI 的消息循环分发到窗口过程——这会直接导致真实 Explorer 托盘单击和右键菜单失效。
   改为**隐藏的普通顶层工具窗口**（父窗口 `nullptr`、扩展样式 `WS_EX_TOOLWINDOW`、不带 `WS_VISIBLE`、类名仍为 `BNet-Patcher.MessageWindow`、标题仍为 `BNet-Patcher`）后，`PostMessage` 的托盘单击、菜单打开、菜单退出全部被 WinUI 消息泵正确分发，`FindWindow` 和 `EnumWindows` 也都能找到它。
2. **窗口隐藏/显示使用 HWND 子类化（`SetWindowSubclass`）与 `AppWindow` 配合（2026-12-30 生命周期加固后更新）。** 子类过程在 `!allowClose_` 时拦截 `WM_CLOSE`，先关闭打开的保存弹窗（`ContentDialog.Hide()`）并收起 `AccountComboBox` 下拉，再调用 `AppWindow.Hide()` 与 `ShowWindow(SW_HIDE)` 并返回 0（保持 XAML `AppWindow` 与 Win32 可见性状态一致）；真正退出时 `UiSession::requestExit()` 若检测到 `modalLoopDepth_ > 0`（有 Win32 `MessageBox` 模态泵在跑）则置 `pendingExit_` 延迟到模态循环退出后的 `tick()` 执行；正式退出先停止 Controller（等待钩子 detach）并关闭托盘，再在 `exitWindow` 回调中置 `exitingUi_ = true`、停掉 `DispatcherTimer`、隐藏弹窗并调用 `Window.Close()` 与 `Application::Current().Exit()`，**不再调用 `PostQuitMessage(0)`，也不在析构中 `Cancel()` 弹窗异步句柄**（原实现在模态对话框或弹窗仍开着时从托盘菜单退出，叠加 `PostQuitMessage` 和析构期取消弹窗，曾在实机引发 `WinUIEdit.dll`/`textinputframework.dll` 空指针 `0xc0000005` 崩溃，详见 `13-account-switching.md` 第 7 节）。正常启动隐藏使用 `AppWindow.Hide()` 和 `ShowWindow(SW_HIDE)`，显示使用 `AppWindow.Show()` + `SW_SHOW`/`SW_RESTORE` + `SetForegroundWindow`，再执行 `renderSnapshotSafe`（先显示窗口再原地刷新内容）。

## 6. 本轮验证证据

所有测试均在本机非交互附加、不启动游戏、不启动 Battle.net、不下载语言包的条件下完成。

> 路径书写说明（2026-12-30）：本节历史证据中的构建/暂存路径已按当前统一布局书写为 `build/` 与 `build/app/`；当时实际使用的旧子目录 `build/native/` 及旧 Visual Studio 缓存现已废弃并删除，测试可执行文件现位于 `build/bin/`。历史测试结论与当时验证范围保持不变。

### 6.1 构建与 CTest

**本轮（闭包计划按实例/系统架构与语言过滤 catalog 变体）实测证据**：

- **修复原因（对应用户截图“1 个根组件却写约 2 个包、0.88 MiB”）**：用户已装好 `MSIX.Packaging` 后，旧脚本闭包展开仍算出 2 个“未安装底层包”（`vcvars.arm64_x64.Shortcuts` 1,331 字节 + `MinShell.Resources.arm64` 的 `cs-CZ` 变体 916,251 字节 = 917,582 字节 ≈ 0.88 MiB）。原因是 `catalog.json` 中同一个包 ID 有多条变体（如 `MinShell.Targeted` 有 `productArch=arm64`、`(x64, machineArch=ARM64)`、`(x64, machineArch=x64)`、`x86` 四行；`MinShell.Resources.arm64` 有 14 种语言行），旧 `Initialize-CatalogMap` 只按 `id` 建表、同版本保留第一条，结果拿了排在第一条的 **ARM64 变体**依赖表，且未过滤 `machineArch=arm64` 的不适用包；而微软安装器在本机（x64 OS、`productArch=x64`、已装语言 `en-US`/`zh-CN`/`zh-TW`）根本不会安装这 2 个包。
- **修复方式**：新增 `Get-PackageApplicabilityContext`（优先从目标实例 `_Instances\<id>\state.json` 的 `product.productArch` 与 `state.packages.json` 已安装非 neutral `language` 读取实例架构与语言，按 `$env:PROCESSOR_ARCHITECTURE` 计算机兼容 `machineArch` 集：`x64` 主机兼容 `x64`/`x86`、`arm64` 主机兼容 `arm64`/`x64`/`x86`）。`Initialize-CatalogMap` 先按 `id` 分组，依次过滤 `productArch`（空/`neutral`/等于实例 `productArch`）、`machineArch`（空或在兼容集内）、`language`（优先已装语言匹配项，无匹配则用无语言/`neutral` 项；纯未安装语言资源包整条排除），再在剩余候选中取最新版本，对其依赖取并集（仍跳过 `type='Optional'`/`'Recommended'`，字符串值仅为版本范围或空串不再误当 `type`）、对 payload 大小按所选变体求和；无适用变体的包 ID 不进 `DepsMap`，闭包遍历自动跳过。`install-build-deps.ps1` 统一查找目标实例的 `$instStateDir` 并传给全部 `Initialize-CatalogMap` 调用与基线读取。
- **与微软安装器日志 100% 精确对账（本机真实 catalog + 安装器原始计划日志）**：解析微软安装器安装 `MSIX.Packaging` 时写下的 `dd_installer_elevated_20261225011153.log`（计划引擎逐包 `CurrentState`/`PlannedAction`），安装前 `CurrentState: Present` 共 **615** 个不同包 ID，安装后当前 `state.packages.json` 共 **674** 个（安装前 615 个全部保留，净增 **59** 个新 ID，其中 `PlannedAction: Install` 且原先 `Absent` 的 payload 包为 **53** 个 ID / **80** 个包实例）。用修复后的 `Initialize-CatalogMap` + `Resolve-ComponentPlan` 以安装前 615 个 `Present` ID 为基线计算 `MSIX.Packaging`，在 `pwsh` 7 和 Windows PowerShell 5.1 下均得到：`RootIds=1`（`MSIX.Packaging`）、`NewPackageCount=59`、`NewPackageIds` 与微软安装器净新增的 59 个 ID **双向差集均为 0（集合完全相等）**、`EstimatedDownloadBytes=365,605,945`（**348.67 MiB**，与微软实际下载的 80 个包实例 payload 总字节 **一字节不差**）。
- **已安装场景零误报**：以当前真实 `state.packages.json`（674 个 ID）为基线时，`MSIX.Packaging` 适用闭包为 **209** 个 ID（旧闭包 210 个：去掉 2 个不适用包 `vcvars.arm64_x64.Shortcuts`、`MinShell.Resources.arm64`，补上 1 个 x64 适用项 `MinShell.Resources.x64`），闭包内 209 个全部在已安装集合中，`Resolve-ComponentPlan` 返回 `RootIds=0`、`NewPackageCount=0`、`EstimatedDownloadBytes=0`（两宿主一致）。安装器日志另证实本机没有任何已安装包 `productArch` 为 `arm64/x86`、`machineArch` 为 `arm64` 或非安装语言（如 `cs-CZ`）的卫星资源包。
- **补充说明闭包差异模型边界**：VS 安装器除 `Optional` 外默认还包含 `Recommended`（本机 `state.json` 的 `includeRecommended` 为 `"1"`）并会按 `conditions`（如 OS 版本范围）进一步跳过个别包（例如本机 Windows `10.0.28000.0` 下 4 个 `Microsoft.Net.4.8.FullRedist*` 因 OS 版本不支持未安装）。对已有实例的增量计划本脚本使用**实际已装包集合 `state.packages.json`** 做基线，不受 Recommended 闭包口径影响；闭包展开仍保持项目既定的“最小非 Optional/非 Recommended 闭包”策略不变。

**上一轮（移除用不到的 `VCLibs.Desktop` 检查，对齐真实编译与安装器行为）实测证据**：

- **MSBuild Target 实证 VCLibs.Desktop 不参与本项目构建**：用真实 `MSBuild.exe` 对 `ui/BNet-Patcher.WinUI.vcxproj`（`Release|x64`、`v145`）执行 `ComputeCrtSDKReference` 依赖调用，输出 `WindowsAppContainer = 'false'`、`@(SDKReference)` 数量为 **0**、退出码 `0`（`MSB8024` 未触发）。此前把 `VCLibs.Desktop` 当作必需项源于“WebView2 在 UAP 下会引用它”的未验证假设；现从 `Test-InstanceDependencies` 中移除 VCLibs 判定并删除 `-MicrosoftSdksRoot` 参数，只检查 `WindowsXaml` targets、`Windows Store\10.0\Default.props` 与 `Platforms\x64\Platform.props` 三项实际文件。
- **去掉 VCLibs 检查后的复测结果**：`install-build-deps.ps1 -DryRun` 在 `pwsh` 7 与 Windows PowerShell 5.1 下均输出全部就绪并退出 `0`；`build.ps1 -Configuration Release` 在两宿主下均通过构建前检查、MSBuild 官方 targets 构建成功、CTest **4/4** 通过并退出 `0`；隔离文件沙箱（含完整 MSVC/CMake/SDK/MSBuild/NuGet 假文件但**完全没有 VCLibs Extension SDK**）验证三项 XAML 文件齐全时 6 类依赖全部满足，任意缺少其中一项时 `xaml` 不满足且 `MissingDetail` 只列出实际缺失的那一项。

**上一轮（修复 VCLibs `ExtensionSDKs` 路径误判并跑通标准全链路）历史证据（其中 VCLibs 目录兼容方案已被本轮彻底移除 VCLibs 检查取代）**：

- **当时误判根因与处理**：用户安装 `MSIX.Packaging` 后，WindowsXaml targets 与 UWP props 均已就位，但脚本仍报 `xaml` 缺少，原因是脚本把 `VCLibs.Desktop` 子目录写成了带空格的 `Extension SDKs`（实际装在无空格 `ExtensionSDKs`）。当时先修复为兼容两种拼写并细化缺失明细，随后经进一步 MSBuild Target 验证确认本项目根本不用 VCLibs Extension SDK，遂按上方最新证据直接移除了该项检查。
- **双宿主检测一致（当时）**：修复后 `install-build-deps.ps1 -DryRun` 在 `pwsh` 7 与 Windows PowerShell 5.1 下均输出“构建依赖已全部就绪……无需安装任何组件”并以退出码 `0` 结束。
- **标准全链路真实跑通（无任何沙箱参数）**：在本机真实 VS 实例上执行 `pwsh -File .\scripts\build.ps1 -Configuration Release` 和 Windows PowerShell 5.1 执行 `scripts\build.ps1 -Configuration Release`，两者均通过构建前预检查、完成 CMake/Ninja、NuGet `MSBuild Restore succeeded`、官方 XAML targets `MSBuild Build succeeded`、`StageWinUiApp` 生成 `build/app/`，CTest **4/4 全部通过（100%）**，退出码均为 `0`。
- **路径与负例测试（当时）**：在 Temp 临时目录验证了当时 `ExtensionSDKs` 与 `Extension SDKs` 两种拼写路径判定与缺失明细逻辑；两宿主下均通过，测试后临时目录已删除。

**上一轮（依赖检测共享给 `build.ps1` 与构建前预检查）历史证据**：

- **DryRun 零回归**：`install-build-deps.ps1` 改为 dot-source `scripts/build-deps-common.ps1` 并调用共享 `Resolve-BuildDepsDirectories` / `Get-InstalledVsInstances` / `Select-BestVsInstance` 后，在本机真实环境执行 `install-build-deps.ps1 -Yes -DryRun` 的完整输出与重构前基线**逐字节一致**（`powershell.exe` 5.1 与 `pwsh` 7 各 1625 字节，`True` 相等，退出码 `0`，仍计划 1 个根组件 `MSIX.Packaging`、约 61 包 / 347.29 MiB）；模拟输入 `n` 取消时两宿主退出码均为 `2`；全部 6 个 `.ps1` 在 5.1 与 7 Parser 下均 0 错误。
- **真实本机缺 XAML targets 时拦截（当时用户尚未安装组件时的结果）**：用户安装官方 XAML targets 之前，运行 `build.ps1` 在 `powershell.exe -File` 与 `pwsh -File` 下均退出码 `1`，输出 `[缺少]` 的 XAML 项及原因并明确提醒运行 `install-build-deps.ps1`（含 `pwsh` 默认命令与 `powershell.exe` 5.1 命令）；`build/CMakeCache.txt` 时间戳不变，未调用安装器；在交互式 `&` 方式（`try/catch`）下抛出可捕获异常，PowerShell 宿主继续存活、未被 `exit` 关闭。
- **隔离沙箱端到端验证（零真实安装、零真实编译写入）**：在 Temp 沙箱构造带空格的 VS 实例目录（假 `vswhere.exe`、`setup.exe` 探针、记录命令行参数并返回 0 的 `cmake.exe`/`ctest.exe`/`ninja.exe` 探针、完整的 SDK/VCLibs/UWP props 文件树，仅区分 XAML targets 有无），`build.ps1` 与 `install-build-deps.ps1` 通过参数指向沙箱目录运行；在 **5.1 与 `pwsh` 7 两套宿主下各跑一遍全部 7 组场景通过**：① 候选含 1 个仅缺 XAML 的实例与 1 个齐全实例时自动跳过前者选用后者并传对 `cmake`/`ctest`/`-DBNP_MSBUILD_EXE`/`-DBNP_PLATFORM_TOOLSET=v145` 参数；② `-Configuration Debug -SkipTests` 传 Debug 且不调用 `ctest`；③ 仅存在缺 XAML 实例时 `build.ps1` 退出 `1` 且不调用 `cmake`/`ctest`/`setup.exe`，同一环境下 `install-build-deps.ps1 -DryRun` 同样算出 `缺失依赖项数: 1` 且根组件为 `MSIX.Packaging`（共享逻辑一致性实证）；④ 无任何实例时提示 Build Tools 与 `install-build-deps.ps1` 并退出 `1`；⑤ 无 `vswhere.exe` 时经 `_Instances\*\state.json` 回退发现实例并正常走构建分支；⑥ `-VsInstallationPath` 覆盖生效；⑦ `cmake` 返回码 `7` 时正确传播 `CMake configure failed: 7` 且跳过 `ctest`。全程未修改系统 VS 安装，测试后沙箱已清理。

**上一轮（删除 `NativeXaml.targets`、切换官方 MSBuild C++ XAML targets 与官方中文产品名）历史证据与边界**：

- **前置拦截实测（历史记录：当时用户尚未在 VS 中安装官方 XAML targets 组件，现已安装并跑通）**：程序与测试均不擅自修改用户 VS 安装；用户曾在 GUI 预览中查看 `.NET WinUI 应用开发工具`，发现其带出 C# 组件且预览总空间达 8.05 GB 后未执行安装，之后改用最小闭包 `MSIX.Packaging` 安装。当时实测 `scripts/build.ps1` 在 Windows PowerShell 5.1（`.ps1` 含 UTF-8 BOM）和 PowerShell 7 下都以退出码 `1` 给出完整中文安装提示，且 `build/CMakeCache.txt` 时间戳完全未变；在 `vcvars64` 环境下直接调用 `cmake` 配置临时目录，也在 `CMakeLists.txt` 前置检查处以 `FATAL_ERROR` 报出预期文件路径和安装方式，不会回退自写编排。
- **只读 `setup.exe export` 预演验证 `--add` 行为**：用 `.NET ProcessStartInfo.ArgumentList` 正确传递含空格路径参数运行 `setup.exe export`（纯只读，退出码 `0`），确认 `--add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging` 会写入 `.vsconfig` 的 `components` 且无 `Cannot find` 警告，而 `--add PackageGroup.UWP.Common.Build`（`type=Group`）与 `--add Windows.Build`（`type=Vsix`）均记 Warning 并不写入 `.vsconfig`。
- **官方 targets 真实编译验证（隔离沙箱模拟组件已安装路径，不写入系统 VS 目录）**：从 `catalog.json` 对应微软官方 CDN payload 下载并提取 `Windows.Build` VSIX、`VC.MSBuild.v180.Base/X64/X86.UWP` VSIX 与 `VC_CRT.Desktop.Appx.140.msi`（含外置 CAB）到 Temp 沙箱，仅在命令行通过标准 MSBuild 全局属性 `-p:VCTargetsPath`、`-p:_CppCommonExtensionTargets`（指向沙箱内微软官方未修改的 `v18.0\Microsoft.Windows.UI.Xaml.CPP.Targets`）、`-p:SDKExtensionDirectoryRoot` 模拟组件已安装后的文件位置，其余 MSBuild 参数与 `cmake/RunMsBuild.cmake` 完全一致，直接编译仓库真实 `ui/BNet-Patcher.WinUI.vcxproj`：
  - 清空 `winui-obj`/`winui-bin` 后从零 Release 构建：`Restore` 与 `Build` 均退出码 `0`，`/W4` 下 **0 警告、0 错误**；随后运行当时的 `cmake/StageWinUiApp.cmake` 生成便携暂存输出（现固定为 `build/app/`，不再另存构建根目录副本）。
  - 独立 Debug 构建（`Configuration=Debug`、`MultiThreadedDebug`）：`Restore` 与 `Build` 均退出码 `0`，**0 警告**；暂存到独立目录验证通过（测试后清理临时目录）。
- **单元与策略测试**：在隔离目录以 `-DBNP_BUILD_APP=OFF` 编译最新 `bnp_core`（含新的 `product.cpp` 中文名与 `test_main.cpp` 新断言），CTest **3/3 通过**（`bnp_unit_tests`、`bnp_native_injection`、`bnp_native_policy`）；`bnp_bootstrap_tests.exe` 直接运行通过。`product.cpp` 中所有中文显示名与类型词另经 Python 脚本与战网官方缓存 `strings['zhCN']` 值做逐字相等比对，全部精确命中。
- **安装组件后的标准全链路补跑（已完成，见上方最新实测证据）**：用户安装 `MSIX.Packaging` 最小闭包后，已无沙箱参数地在 `pwsh` 7 和 Windows PowerShell 5.1 下跑通 `scripts\build.ps1 -Configuration Release` 标准 Ninja + `RunMsBuild.cmake` + CTest 4/4 全链路（期间修复了 VCLibs `ExtensionSDKs` 目录名误判）。

**上一轮（`NativeXaml` 时期）历史证据（仅作参考，非本轮标准入口结果）**：当时 `scripts/build.ps1` Release 与独立 Debug 构建成功、CTest 4/4 通过、二次 Ninja 构建跳过 MSBuild。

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

**2026-12-29 界面视觉现代化后的复测证据（最新结果）**：

- **构建与 CTest**：`scripts/build.ps1 -Configuration Release` 分别在 `pwsh`（7.7.1）与 Windows PowerShell 5.1（`powershell.exe -File`）下通过构建前依赖检查、CMake/Ninja、官方 MSBuild C++ XAML targets 编译与 `StageWinUiApp`，MSBuild `/W4` **0 警告**，CTest **4/4** 通过。
- **原生 `scripts/smoke-tray.ps1` 在本机 175% DPI 下的既有坐标限制（非本次回归）**：脚本写死 `SetWindowPos` 缩放到 `960x680` **物理像素**并断言误差 ≤4，而当前窗口最小拖动尺寸为 `720x560` **DIP**（加入账号卡片前为 `720x480` DIP，`WM_GETMINMAXINFO` 的 `ptMinTrackSize` 对 `SetWindowPos` 同样生效）。本机窗口 DPI 为 168（175%），当前最小物理尺寸为 `1260x980`（此前为 `1260x840`），因此原样脚本在 `960x680` 断言处会因最小尺寸夹紧失败，需用下文 DPI 换算临时副本运行。
- **按窗口 DPI 换算缩放尺寸的完整冒烟（仅在 Temp 临时副本中改测试尺寸与宿主 DPI 感知，仓库 `scripts/smoke-tray.ps1` 未改）**：临时副本将窄/宽目标尺寸改为按 `$windowDpi` 换算的 `900x560 DIP` 与 `1200x800 DIP` 物理像素，并在测试进程调用 `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)`（消除 `powershell.exe` 5.1 宿主自身 DPI 虚拟化对 `SetWindowPos` 的影响），随后执行 `smoke-tray.ps1 -RequireLocalBaseline`。在 **`pwsh` 与 Windows PowerShell 5.1** 下均完整通过：干净 7 文件目录、暂停态 gray/paused、不附加 Agent、托盘图标注册、原生标题栏含 `WS_THICKFRAME` 与 `WS_MAXIMIZEBOX`、DPI 感知为 PerMonitorV2（窗口 DPI 168）、托盘单击打开、`WM_CLOSE` 仅隐藏、第二实例退出码 0 并聚焦、菜单 `ID_OPEN`/`ID_TRAY_EXIT` 生效、菜单退出码 0 且无残留；UIA 在窄宽两个尺寸下均读到恰好 6 个表头（`Header_Product` 文本为“产品”、宽度均 >0 且不超出窗口右边界）和恰好 6 个产品行（`ProductRow_*`），变宽后 `Header_Status`/`Header_Error` 相对 X 显著右移；按钮集合恰好为 `LogsButton, PauseButton, RescanButton, StartupButton` 且名称不含“语言”；`AgentStatusText` 以 `Agent` 开头、`LastRefreshText` 非空、底部含“保护已暂停”；最小尺寸夹紧、`Run` 注册表前后不变。两次运行结束后残留 `BNet-Patcher` 进程均为 0。
- **实机视觉截图核对**：在隔离临时目录以 `protection_enabled=false`（暂停、不附加 Agent）运行并设置内嵌图标后，通过 `PrintWindow(PW_RENDERFULLCONTENT)` 分别抓取浅色与暗色主题（暗色抓取在 `try/finally` 中临时切换 `AppsUseLightTheme` 并已复核恢复为 `1`，未改 `SystemUsesLightTheme`）在默认 `1040x700 DIP` 与最小宽度 `720 DIP` 下的真实窗口像素：浅色与暗色 Mica、卡片边框、Hero 徽章、胶囊与 CN 标签配色、暗色 `AccentButtonStyle` 浅蓝底深字（`TextOnAccentFillColorPrimaryBrush`）均对比清晰；最小宽度下 6 个产品全名、类型、CN、完整版本号与状态胶囊均无截断。
- **只读 CLI 与二进制依赖**：`scripts/test-cli.ps1 -AgentPath 'C:\ProgramData\Battle.net\Agent\Agent.9922\Agent.exe'`（不带 `-RequireLocalBaseline`）在 `pwsh` 与 `powershell.exe` 5.1 下均通过（输出 `AgentVerified=True`，只读 `--scan`、非法参数拒绝、`--verify-agent` 签名校验均正常）；另对只读扫描结果复核 Titan 固定 10 语言全 `mask=3` 且不含 `itIT`、Retail 保留自身 11 语言。`dumpbin /dependents` 确认 EXE 导入 DLL 列表与下方 4.2 节完全一致，无动态 CRT、WebView2 或 Frida 依赖。
- **本机硬编码分类基线漂移说明（环境变化，非代码改动）**：`test-cli.ps1 -RequireLocalBaseline` 当前在本机因 `wow_classic_anniversary` 被分类为 `CN / PATCH`（脚本按历史研究基线预期为 `Global / SKIP_GLOBAL`）而失败；只读扫描显示本机当前多个产品的 `.build.info`/缓存区域标签已变为 CN。本次仅改 `ui/` 界面文件，`src/`、`payload/`、`scripts/`、CMake 均无改动，该漂移属于本机安装状态相对历史研究基线的变化。另注意 `test-cli.ps1`、`build.ps1` 用 `throw` 终止而不调用 `exit`，在会话内用 `&` 调用后不应读取前一个原生进程遗留的 `$LASTEXITCODE` 判断成败。

**以下为 2026-12-23 迁移时的历史证据（保留作追溯，非本轮新跑结果）**：

- 冒烟脚本从暂存目录整目录复制（验证干净发布目录本身自足），在暂停配置下运行。本轮官方 targets 构建的 Release 暂存目录（`build/app/`）在 **PowerShell 7** 和 **Windows PowerShell 5.1**（`powershell.exe -File`）下均通过；Debug 官方 targets 暂存目录在 PowerShell 7 下也通过（测试后清理 Debug 临时目录）。
- UIA 快照子进程的平台策略已改为：**优先使用默认平台 `pwsh`**（`Get-Command pwsh -CommandType Application`），仅当系统未安装 `pwsh` 时才回退内置 `powershell.exe`；子快照脚本自身同时兼容两种宿主，结果 JSON 用 `[IO.File]::WriteAllText`（无 BOM UTF-8）写入，消除 PS 5.1 / PS 7 `Set-Content -Encoding utf8` 默认是否带 BOM 的差异。
- 实测通过项：
  - 干净目录 7 个必需文件全部存在；暂停状态为 `gray`，Agent 状态 `paused`，无受保护产品，日志无 `agent_attached`/`product_protected`/`agent_attach_error`；
  - `Shell_NotifyIconGetRect` 返回 `HR = 0` 且屏幕矩形非空（托盘图标真实存在于 Shell 通知区域）；
  - 窗口样式含 `WS_THICKFRAME` 和 `WS_MAXIMIZEBOX`；DPI 感知为 `2`（PerMonitor Aware），本机窗口 DPI 实测为 `168`（175% 缩放）；
  - 异步 `PostMessage` 模拟托盘左键单击能打开窗口；`WM_CLOSE` 只隐藏不退出；第二实例退出码为 `0` 且重新聚焦窗口；`PostMessage` 的菜单 `ID_OPEN (1001)` 和 `ID_TRAY_EXIT (1007)` 均能执行；
  - 实际 `SetWindowPos` 缩放到 `960x680` 和 `1360x900` 均精确生效；UIA 在两个尺寸下均读到 6 个列标题和 6 个产品行（含 `ProductRow_wow`、`ProductRow_wow_classic_titan` 等 AutomationId），6 个表头宽度均大于 0 且不超出窗口右边界；`Header_Status` 和 `Header_Error` 的相对 X 坐标随窗口变宽而显著右移（按比例列宽）；
  - 请求缩到 `300x200` 时被最小尺寸限制拦截；
  - UIA 确认按钮集合恰好为当前固定的 7 个业务按钮（账号切换加入前记录为 4 个控制器按钮，账号切换加入后 6 个，2026-12-30 加入删除已保存账号按钮后 7 个）、无包含“语言”字样的按钮，底部暂停提示与 `AccountFeedbackText` 可见；2026-12-29 账号切换后已在 `pwsh` 与 `powershell.exe` 5.1 下按 DPI 换算临时副本（`-RequireLocalBaseline`）复测通过，并额外通过主列表无已保存账号时切换按钮禁用、主行与弹窗内完整邮箱（不含 `***`）、弹窗打开后固定等待 1.5 秒再读输入框确认 BattleTag 已立即预填（2026-12-30 修复 `ShowAsync` 前赋值被可编辑 `ComboBox` 模板加载清空的问题）、弹窗“取消”后不改动 `state/accounts` 的非破坏性 UIA 检查（详见 `13-account-switching.md` 第 6 节）；
  - 菜单退出在 10 秒内完成、退出码为 `0`，消息窗口销毁、无残留进程；
  - `Run` 注册表值测试前后完全不变，控制器未尝试任何 Agent 附加。

### 6.4 内存引擎回归（WinUI 构建下真实 Agent 9922）

更新后的 `smoke-agent.ps1` 从 `app/` 复制应用，三种模式全部通过。脚本原先使用的 PS 7 专属三元运算符（`?:`）已改为兼容 PS 5.1 的 `if/elseif/else` 分支，`utf8NoBOM` 写入也已改为 `[IO.File]::WriteAllText`，现同时支持 `pwsh` 与 Windows PowerShell 5.1：

- 晚附加：`ready`、正常 detach、Agent 存活，两个 CN 产品为 `waiting`；
- 早期附加：两个目标产品（`wow_classic_titan`、`wow`）对象层保护生效（`ProtectedCount = 2`，层为 `overlay`），正常 detach，Agent 存活；
- 控制器崩溃恢复：强杀首个控制器后看门狗清理，第二个控制器重新接管同一 Agent（运行时序言校验通过），正常退出后 Agent 存活。

### 6.5 CLI、签名与文件完整性

- Agent 9922 真实磁盘签名验证及单字节/签名包篡改拒绝：`bnp_unit_tests` 与 `test-cli.ps1` 的 `--verify-agent` 均通过。
- `test-cli.ps1 -AgentPath ... -RequireLocalBaseline` 在 **PowerShell 7** 与 **Windows PowerShell 5.1** 下均完整通过：六产品（`wow`/`wow_classic_titan` 为 CN `PATCH`，其余四个为全球版 `SKIP_GLOBAL`），Titan 固定 10 语言全 `mask=3` 且不含 `itIT`，Retail 保留自身 11 语言，非法参数拒绝，AgentVerified=`True`。此前 5.1 下末尾 `Set-Content -Encoding utf8NoBOM`（PS 5.1 不支持该枚举值）写汇总失败的问题已修复：统一改为 `[IO.File]::WriteAllText` 写无 BOM UTF-8，两宿主产物字节一致。
- 本轮 `--scan` 输出 JSON 已核对 `display_name` 与 `kind` 字段为新的官方中文值（`魔兽世界`/`正式`、`泰坦重铸`/`经典怀旧服`、`魔兽世界（经典怀旧服）`/`经典怀旧服`、`旧世经典服务器`/`经典怀旧服`、`“燃烧的远征”周年纪念`/`经典怀旧服`、`《魔兽世界》：“无限”`/`“无限”`）。
- 上一轮已验证 CLI 不依赖共享 Runtime 初始化（仅 EXE + `Bootstrap.dll` 目录下 `--scan`/`--verify-agent` 返回 `0`，本轮未改 `main.cpp` CLI 优先路径）；上一轮 14 份受保护文件 SHA-256 变化数为 0、Product Config 语义差异为空的结论属于历史证据，本轮未改动任何受保护文件写入逻辑。
- 本轮测试结束后 `BNet-Patcher`、`Agent`、`Battle.net`、`Wow` 和无害注入测试进程残留数均为 `0`，`Run` 启动项为空（默认手动启动），`smoke-agent.ps1` 三次报告 `StartupRegistryUnchanged: true`。
- **双宿主兼容与 pwsh 默认平台复测（本轮）**：`test-cli.ps1 -RequireLocalBaseline`（含 `--verify-agent`）在 `powershell.exe`（5.1.28000.3779）与 `pwsh`（7.7.1）下均退出码 `0`、`AgentVerified=True`、`result.json` 无 BOM 且 JSON 合法；`smoke-agent.ps1` 三种模式（晚附加、早期附加、控制器崩溃恢复）在 5.1 与 7 下各跑一遍全部退出码 `0`（早期两 CN 产品 `ProtectedCount=2` 且为 `overlay`，崩溃后第二控制器重新接管成功），测试后残留进程为 `0`、`Run` 键不变；`smoke-tray.ps1 -RequireLocalBaseline` 在「7 父进程」「5.1 父进程且 `pwsh` 在 PATH」「5.1 父进程且 PATH 移除 `WindowsApps`（无 `pwsh`）」三种场景下均通过，`UiAutomationHost` 实测前两者子进程为 `pwsh.exe`（保持 `pwsh` 默认），第三种正确回退为 `powershell.exe` 且中文表头/按钮断言全部通过。

## 7. 构建与复现命令

前置条件：先安装构建依赖（推荐直接运行 `pwsh -ExecutionPolicy Bypass -File .\scripts\install-build-deps.ps1`，缺什么补什么；也可按 3.1 节手动执行 `setup.exe modify ... --add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging --passive` 或在「单个组件」页勾选 `.NET WinUI 应用开发工具`）。`build.ps1` 每次构建前都会用同一套共享逻辑复查依赖，缺依赖会直接提醒而不开始构建。

以下命令默认在 `pwsh`（PowerShell 7）会话中执行；所有脚本同样可在 Windows PowerShell 5.1 会话中执行，或用 `powershell.exe -ExecutionPolicy Bypass -File <脚本路径>` 调用。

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

构建与产物目录约定（全部固定，不再使用旧的 `build/native/` 或 `build/` 根目录 EXE 副本）：

- `build/`：唯一 CMake Ninja 主构建目录（`scripts/build.ps1` 固定 `-B build -G Ninja`；若发现非 Ninja 生成器的 `CMakeCache.txt` 会在配置前报错提醒删除缓存，不混用 Visual Studio 与 Ninja 缓存）。
- `build/app/`：唯一干净便携运行/发布目录（允许列表 7 个文件），用于复制分发和体积统计。每次暂存整体重建；不要在此目录长期保存个人 `settings.json` 或 `state/accounts/` 快照。
- `build/bin/`、`build/lib/`：CMake 原生测试可执行文件（`bnp_tests.exe`、`bnp_account_tests.exe`、`bnp_native_injection_tests.exe`、`bnp_bootstrap_tests.exe` 及同目录引导 DLL）和 `bnp_core.lib`。
- `build/payload-build/`：x86 Win32 插件子构建目录（`<Config>/` 下生成 `agent-hook-x86.dll`、`native-injection-probe.dll`、`native-test-target.exe`、`native-policy-tests.exe` 和 `detours.lib`）。
- `build/winui-obj/`、`build/winui-bin/`、`build/winui-logs/`：MSBuild 中间目录、原始链接输出和 MSBuild 日志（`winui-bin/` 含 `.pdb`、中间 `.winmd` 及 NuGet 复制到本地的 WebView2 副本，**只通过 `StageWinUiApp.cmake` 按允许列表取文件，不要整目录分发或直接运行其中的 EXE**）。
- `build/test-output/`：CLI、托盘冒烟、受控 Agent 冒烟与 CTest 单元测试的隔离工作/输出目录。`test-cli.ps1`、`smoke-tray.ps1`、`smoke-agent.ps1` 都从这里运行 `build/app/` 的隔离副本，不修改干净暂存目录。

## 8. 仍未完成的发布门槛

- 真实 Agent 自然触发的有效输出（`effectiveHook`）读取与掩码验收（目前有效输出仍只有合成测试）。
- 真实 CN 战网 UI 三字段、语言安装/选择/移除/重装及 NGDP 更新；多个 CN 产品端到端保护。
- 至少一个真实新高版本游戏补丁的完整更新保留验收。
- 未来 Agent 版本样本与签名迁移；原生插件在不同系统补丁与杀软环境下的兼容性评估。
- 在物理未安装共享 Runtime 的干净机器（或虚拟机）上人工确认一次缺少 Runtime 时的错误弹窗文案与退出码（逻辑与真实失败 HRESULT 已在本轮验证）。
