# 已确认决策

状态：以下决策均已确认，作为实现基线。原生内存引擎与 WinUI 3 共享 Runtime 界面迁移均已于 2026-12-23 完成，Frida 和 JavaScript 已移除。旧提交 `2ece858` 仅作回退。详见 `11-native-engine-migration.md` 和 `12-winui-migration.md`。后续变更应通过设计修订记录。

## A. 产品范围

首版只处理 WoW 全产品族，不处理其他暴雪游戏。

PTR/Beta 只读处理：允许识别、分类和状态展示，永远不安装修改钩子，不改变其语言、安装或更新行为。

## B. Titan 固定语言列表

Titan 固定使用以下 10 种语言：

```text
enUS, esMX, ptBR, deDE, esES, frFR, ruRU, koKR, zhTW, zhCN
```

明确规则：

- 删除 `itIT`；
- 不自动获取正式服语言列表；
- 不随正式服配置变化自动扩展或缩减；
- 离线列表相同；
- 后续变更只能由用户确认并随程序更新发布。

正式服当前官方配置含 11 种语言只是研究事实，不是 Titan 的同步来源。

## C. 其他中国客户端

恢复每个产品自身官方全局语言集合，不统一使用 Titan 列表。例如 Classic/Era/Anniversary/Forever 当前通常为 10 种，其集合与 Titan 固定列表不强制一致。

## D. 全球版识别

以活动 Build Tags 中的 `CN?` 为核心，并结合 Build Key、Product Config 和安装信息交叉验证。

仅 `acct-CHN? / geoip-CN? / 账号地区=CN` 不足以判定中国客户端。信息冲突时跳过。

## E. 技术栈与交付（2026-12-22 修订）

目标运行时：

- x64 C++23 控制器与 x86 C++ Agent 插件；Microsoft Detours 4.0.1 静态链接。
- 移除 frida-core 和 JavaScript 钩子，不使用 C#、Python 或 JavaScript 实现最终运行时功能。
- 状态窗口使用 WinUI 3 + C++/WinRT + XAML；托盘继续保留必要的 Win32 代码。
- 采用未打包、依赖共享 Windows App SDK Runtime 的部署方式，先固定 1.8；不采用自包含 WinUI。
- 缺少 Runtime 时明确报错，不自动下载、安装或请求 UAC。
- 原“零依赖单 EXE”目标修订为“小型应用目录 + 明确共享 Runtime 依赖”。经原型实测确认：x86 插件以同目录文件分发（不内嵌提取），签名包、XBF 和 PRI 均外置于程序目录（已允许的同目录交付选项）。
- 应用自有目录以约 2–8 MiB 作为研究预算；官方 MSBuild C++ XAML targets 构建的 2026-12-23 迁移基线实测干净发布目录为 **1,636,073 字节（约 1.560 MiB）**（2026-12-29 界面视觉现代化并内嵌图标后约 1.586 MiB；2026-12-29 加入战网账号切换，2026-12-30 完成跨服环境同步、UI 生命周期崩溃加固与已保存账号删除（含卡片布局与选中项渲染修正）后最新实测 **2,002,600 字节，约 1.910 MiB**，仍低于 2 MiB），包含 EXE、x86 插件、本地 `Bootstrap.dll`、XBF/PRI 和签名包，VC 运行库为静态 `/MT`。详见 `12-winui-migration.md`。
- WinUI XAML 构建编排只使用微软官方 MSBuild C++ XAML targets（官方 VC props 自动导入 `Microsoft.Windows.UI.Xaml.Cpp.targets`）；严禁恢复自写 `NativeXaml.targets` 或任何替代性的手写 XAML 挂接/包装 `.cpp` 生成编排。缺少官方 targets 时明确报错，推荐通过官方 `setup.exe modify --add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging` 按最小闭包安装（约 347 MiB 下载、不新增 Workload 和 C# 子组件；GUI“单个组件”备选 `.NET WinUI 应用开发工具` 会拉入约 8 GB 总空间预览的 C# 依赖），程序与构建脚本不得自行修改用户的 VS 安装。
- 界面支持 `zh-CN` / `en-US` 双语 i18n（默认跟随系统，支持窗口下拉框、托盘菜单与 `ui_language` 设置即时切换）。状态窗口的产品显示名与类型列在 `zh-CN` 下采用战网官方目录 `strings.zhCN` 现成中文译名（如 `魔兽世界`、`魔兽世界（经典怀旧服）`、`旧世经典服务器`、`泰坦重铸`、`《魔兽世界》：“无限”`、`公开测试服`、`Beta测试`），在 `en-US` 下采用官方 `strings.default` 英文值（`World of Warcraft`、`World of Warcraft Classic`、`Classic Era`、`Burning Crusade Anniversary`、`WoW: Forever`、`Titan Reforged Classic`、`PTR`、`Beta` 等），均不自造括号名或裸 `Retail` 类别名；JSON（`--scan`/`state.json`）保持官方 zhCN 名称不变。

提交 `2ece858` 的 C++23 + Win32 + frida-core 构建仅作回退和研究基线。当前原生内存引擎与 WinUI 3 界面均已实现并通过本轮测试。

## F. 托盘与窗口交互

- 托盘图标仅用颜色区分总体状态。
- 托盘不展示产品列表、语言列表或详细错误。
- 悬浮提示最多是程序名和简短总体状态，不使用多行信息。
- **单击托盘图标**打开或聚焦状态窗口。
- WinUI 3 窗口默认可调整大小，使用响应式布局和 DPI 适配；不再保留固定尺寸、固定列宽的 Win32 状态窗口。
- 右键托盘图标打开菜单。
- 不设置双击专属行为，不使用独立气泡面板。
- 状态窗口显示 Agent、产品分类、保护状态、简短错误，以及 2026-12-29 经用户确认新增的“战网账号”切换卡片（详见下文 L 节与 `13-account-switching.md`）。
- 托盘右键菜单允许“切换战网账号”子菜单。
- 不提供语言安装、语言选择或更新按钮；这些操作均在战网完成。除战网账号切换外不扩展其他战网功能。

## G. 配置目录

设置、日志、状态、备份和签名包均位于 EXE 所在目录。账号切换的凭据快照位于 `state/accounts/`，`Battle.net.config` 备份位于 `backups/`。

若目录不可写则报错，不自动切换到 AppData。共享 Windows App SDK Runtime 安装在系统位置，不复制到便携目录；程序不自动安装它。x86 插件等资源若需提取，应放在 EXE 同目录下的受控状态目录并校验哈希。

## H. Agent 更新策略

未知 Agent 版本显示“不受支持”，不自动禁用 Agent 更新，也不使用旧偏移尝试修改。

这样保持正常更新，但新 Agent 未适配前保护可能暂时不可用。版本适配包可以独立更新，主程序不因此强制升级。

## I. 晚接管与缓存

首版同时接管配置对象层和有效输出层。当前 Agent 9922 已验证：

- 初始解析前附加时，根配置和覆盖配置修改可进入后续内部配置副本，无需重连。
- 晚于初始解析附加时，可在有效显示语言每次计算返回后保护临时输出；该输出同时供界面语言字段和更新验证使用，正常晚附加也无需重连。
- 不盲目扫描和改写现存对象；晚附加后第一次产品读取前显示过渡状态。

只有已适配版本中上述两层确认无法覆盖时，才使用受控重连后备：

- 必须确认无游戏运行、无更新执行；
- 每个 Agent 会话最多自动重连一次；
- 状态窗口明确提示重连原因和结果；
- 备份失败或空闲状态无法确认时不重连；
- 不清空整个 Agent 缓存，只处理目标 WoW 产品。

## J. 开机启动

默认手动启动，提供可选“登录 Windows 后启动”，不安装 Windows 服务。

## K. 原型处理

早期 Python/Frida 研究原型（原未纳入 Git 跟踪的 `prototype/` 目录）在确认全部有效实现、二进制布局、掩码语义和踩坑经验已迁移至正式 C++ 引擎、`signatures/agent-9922.json` 以及 `04`/`07`/`08` 文档后，已于 2026-12-31 经用户确认从本地工作区彻底移除，不再保留。正式实现不得恢复或依赖原型启动脚本、Frida/vendored Python 环境或固定本机路径；原型时期的历史验证结论仅作为研究证据保留在 `README.md` 与 `04-pitfalls.md` 中，不作为正式原生程序的端到端验收结论。

## L. 战网账号切换（2026-12-29 用户确认）

用户明确要求加入战网账号切换功能，并确认对原“不读取、保存会话令牌/Cookie”及“状态窗口不提供战网已有功能”边界作如下精确修订：

1. **凭据范围**：只使用战网本地已生成的加密登录凭据，不读取、不拦截、不保存密码，不调用 `CryptUnprotectData` 解密令牌内容，不碰 `WEB_TOKEN`，不做网络/认证拦截。
   - 按账号原样读取、备份、恢复注册表 `HKCU\SOFTWARE\Blizzard Entertainment\Battle.net\UnifiedAuth` 下的 `REG_BINARY` DPAPI 密文值。实测（Battle.net 18141）值名为登录邮箱小写规范化后 UTF-8 字节的 Qt5 `qHash`（MurmurHash2，seed=0）8 位大写 hex。
   - 切换退出战网后，仅删除（不读取、不备份）`%LOCALAPPDATA%\Battle.net\BrowserCaches\common\Network\` 下 `Cookies`、`Cookies-journal`、`Cookies-wal`、`Cookies-shm` 四个白名单文件，避免旧网页 SSO 会话抢占。
   - 同时读写 `%APPDATA%\Battle.net\Battle.net.config` 的 `Client.SavedAccountNames`（目标置首、保留其余不重复项）与 `Client.AutoLogin="true"`；国服与国际服互切时另同步 `Services` 节的登录环境路由三键（见下条第 6 点），其余字段（含 `AllowedRegions`、`AllowedLocales`、`Language`）原样保留。
2. **快照收录方式**：手动确认收录 + 切走时自动刷新**已保存的**原账号快照（仅限索引中已有有效快照的原账号，2026-12-30 起明确不为未收录或已删除账号自动新建快照）；不在后台静默猜测归属。按值名与登录名哈希精确绑定防止串号；切走时若原账号槽位已不存在则保留其旧快照不覆盖为空。
3. **入口位置**：状态窗口新增“战网账号”卡片 + 托盘右键“切换战网账号”子菜单。托盘图标颜色只反映语言保护状态，不受账号切换结果影响。
4. **安全与失败关闭**：有 WoW 游戏运行时拒绝切换；优雅关闭 `Battle.net.exe` 并等待退出后才写配置/注册表，必要时确认路径后强杀残留 `Battle.net.exe`；写前备份并校验 `Battle.net.config`，备份或写入失败恢复原配置并尽量重启原战网；不为账号切换请求 UAC。
5. **2026-12-29 二次确认（列表范围、完整邮箱与 BattleTag 显示）**：
   - 界面显示**完整邮箱，不脱敏**；主切换下拉框与托盘切换子菜单**只列出已保存凭据快照的账号**，不再把 `SavedAccountNames` 里未保存凭据的邮箱列进主切换列表（`SavedAccountNames` 的两个邮箱是战网自己记住的登录邮箱，不是程序保存的）。
   - 允许用系统自带 `winsqlite3.dll` 只读查询 `%LOCALAPPDATA%\Battle.net\CachedData.db` 的 `login_cache`（只取 `account_id_lo`、`battle_tag`、`environment`）读取真实 BattleTag 与区域；`<hex(lo)>.config` 文件名为 `account_id_lo` 的无前导零十六进制，其与 `Battle.net.config` 修改时间吻合（秒级窗口内唯一最近）可推断当前活跃账号，预填到保存弹窗供用户核对修改（可手输或下拉选择），不擅自把不确定昵称强绑到邮箱。凭据槽位始终只按用户确认的邮箱哈希定位。
   - 明文 `accounts.json` 索引仍不存完整邮箱明文（完整邮箱放在 DPAPI 外层加密的 `<profileId>.dat` 中，解密后只在内存和本地界面呈现）；日志仍只记 `profile_id` 与结果码。
6. **2026-12-30 三次补充（国服战网与国际服互切路由）**：
   - 用户实机测试国服/国际服互切后反馈“有没有考虑国服和国际服互切”，并给出报错截图：切回国服 `jat001@…` 时右侧战网停在 `kr.actual.battle.net` 环境，显示繁体中文登录页和 `BLZBNTBGS80000023 (49) 登录时效已过期`。
   - 只读核对本机 `backups/` 中的真实 `Battle.net.config` 备份证实：国服模式与国际服模式在**整个配置文件里只有 `5a61123b37cafce1` 段下 `Services` 的三个键不同**——国服 `LastLoginAddress="cn.actual.battlenet.com.cn"`、`LastLoginRegion="CN"`、`LastLoginTassadar="account.battlenet.com.cn"`；国际服（KR）`LastLoginAddress="kr.actual.battle.net"`、`LastLoginRegion="KR"`、`LastLoginTassadar="account.battle.net"`；`Client.Language`（均为 `"zhCN"`）和 `LoginSettings`（`AllowedRegions`/`AllowedLocales` 均为 `""`）完全相同。原切换器不改 `Services`，导致拿国服令牌去 KR 门户登录失败，战网自身 `OnLoginFailed`/`DeleteToken` 把注册表中该账号的 `BE973AAD` 槽位删除（本程序从不删除 `UnifiedAuth` 值）。
   - 决策：允许在上述切换范围内**额外写入 `Services` 节这三项登录环境路由键**（不动 `AllowedRegions`/`AllowedLocales`/`Language` 和其他任何配置）；快照 `.dat` 记录收录时对应的 `login_environment`（优先绑定的 `login_cache` 环境、否则当前配置 `Services.LastLoginAddress`）与 `login_tassadar`，静默自动刷新保留已存 `login_environment`；旧快照回退 `accountLo` 查 `login_cache` 再回退 `region`。无法确定环境时在关闭战网前以 `target_region_unknown` 失败关闭、零修改。同时修复登录失败后 `SavedAccountNames[0]` 无令牌槽位却仍拼接其他活跃账号昵称到“战网当前”和弹窗预填的问题（槽位缺失时不配对、不猜昵称）。详见 `13-account-switching.md`。
7. **2026-12-30 四次补充（支持删除已保存账号）**：
   - 用户要求已保存的账号支持删除。决策：状态窗口账号卡片新增“删除所选”（`AccountDeleteButton`），经 `showModalBox` 二次确认后**只删除本程序本地保存的凭据快照**（`state/accounts/<profileId>.dat` 与 `accounts.json` 中的索引记录，`profileId` 严格校验 16 位小写 hex；`accounts.json` 损坏时失败关闭不删 `.dat`）。
   - 删除**绝不触碰**注册表 `UnifiedAuth`（不读、不写、不删、不做 `contains` 查询）、不退出战网当前登录、不改 `Battle.net.config`（`SavedAccountNames` 保留原样，删后仍可在保存弹窗候选中选择重新保存）、不写配置备份、不动 Cookie 或语言保护状态，托盘图标颜色不受影响。
   - 同步收窄“切走自动刷新”：只有 `accounts.json` 中已有 `has_snapshot` 且 `.dat` 校验通过的原账号才刷新，保证已删除账号不会在之后切换时复活，也不会为从未保存的原账号静默收录（落实“收录须用户主动确认归属”）。
