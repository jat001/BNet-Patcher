# AGENTS.md

本文件适用于仓库根目录及所有子目录，用于约束后续设计、编码、研究和验收工作。

## 1. 项目目标与当前基线

BNet-Patcher 的目标是让 WoW 中国客户端通过 Battle.net 原生界面安装、移除和选择语言，同时保留 CN 区域、正常认证以及游戏和语言更新。

当前工程基线：

- 技术栈已定型并落地：**x64 C++23 控制器 + x86 C++ Agent 插件（静态链接 Microsoft Detours 4.0.1）+ WinUI 3 / C++ WinRT（共享 Windows App SDK 1.8 Runtime）+ 原生 Win32 托盘桥**。Frida、JavaScript 与早期本地 Python 研究原型均已彻底移除。
- 唯一 CMake Ninja 主构建目录固定为 `build/`，唯一干净便携运行/发布暂存目录固定为 `build/app/`（7 文件白名单，Release 实测约 1.96 MiB；缺少共享 Runtime 时明确报错并失败关闭）。
- 单元测试、跨位数注入、受控真实 Agent `2.42.2.9922` 早期配置对象层多产品保护、晚附加加载卸载、控制器崩溃看门狗恢复、双语 WinUI 界面及账号切换状态机均已验证；真实战网自然有效输出触发、完整语言管理闭环与新版本补丁更新等正式发布门槛仍待完成。
- 后续改动严禁恢复 Frida、JavaScript 或 Python 原型，也不得在未验证进程内存行为的情况下顺手改写内存策略。

修改对应子系统前，必须阅读 `docs/` 下的规范文档（索引见 `docs/README.md`）：

1. `docs/01-overview-and-boundaries.md`（需求、范围与安全隐私边界）
2. `docs/02-system-architecture.md`（系统架构、模块职责与受控重连后备规范）
3. `docs/03-product-and-locale-policy.md`（产品识别、区域判定与语言掩码策略）
4. `docs/04-native-memory-engine.md`（双层保护、Agent 9922 内存布局、签名适配、注入与卸载）
5. `docs/05-winui-and-i18n.md`（WinUI 3 布局、官方产品命名、i18n、托盘桥与模态生命周期约束）
6. `docs/06-account-switching.md`（战网账号切换机制、DPAPI 快照容器与状态机）
7. `docs/07-build-and-verification.md`（编译工具链、最小依赖闭包、目录布局与验证状态）
8. `docs/08-design-rationale.md`（架构演进与已排除方案依据）

上述文档构成当前实现基线。不得自行推翻已确认的架构决策与安全边界；确需变更时必须先说明原因并取得用户明确确认。

## 2. 不可突破的产品边界

- 只处理 WoW 产品族，不扩展到其他暴雪游戏。
- 只修改 Battle.net Agent 内的目标产品配置对象或有效语言临时输出，不注入任何 WoW 游戏进程。
- 不修改游戏 EXE、`WTF`、游戏启动命令行、注册表游戏启动语言或游戏网络通信。
- 不修改 CDN、Ribbit/Versions、Channels、版本目录、官方哈希或 `.build.info`。
- 不关闭、暂停或屏蔽自动更新、`/update`、NGDP 和版本刷新。
- 不锁游戏数据文件，不创建测试游戏 UID。
- 不主动调用 `/update` 安装语言，不提供第二套游戏语言安装、移除、文本/语音选择或更新界面。
- 不使用 TLS/HTTP 中间人、本地反向代理或仅篡改 `/game` 响应的方案。
- 严禁读取、拦截、解密、记录、展示或导出密码、`WEB_TOKEN`、Authorization、Cookie 明文、会话令牌明文及原始认证响应，严禁网络/TLS 中间人或认证请求拦截。
- 战网账号切换（详见 `docs/06-account-switching.md`）仅允许以下两项凭据豁免，其余凭据一律不碰：
  - 按账号原样读取、备份、保存和恢复 `HKCU\SOFTWARE\Blizzard Entertainment\Battle.net\UnifiedAuth` 下对应该账号的 `REG_BINARY` 加密值（值名为登录名规范化 UTF-8 的 MurmurHash2 8 位大写 hex；blob 作为不透明字节处理，**从不调用 `CryptUnprotectData` 解密其内容**，绝不触碰 `Launch Options` 下的 `WEB_TOKEN`/`ACCOUNT`/`URI_TOKEN` 等值）；
  - 切换账号关闭战网客户端后，仅删除（**不读取、不备份、不上传**）`%LOCALAPPDATA%\Battle.net\BrowserCaches\common\Network\` 下白名单会话缓存文件 `Cookies`、`Cookies-journal`、`Cookies-wal`、`Cookies-shm`，防止旧账号网页登录态抢占；绝不处理其他目录或文件。
- 正常运行不需要 PCAP、ProcMon 或认证日志；含认证信息的研究材料不得提交或分享。

不得把修改磁盘官方 Product Config 作为常规实现路线。第 7 节定义的受控重连缓存处理是唯一文档化后备例外，且必须同时满足其全部前置条件。

## 3. 产品识别与失败关闭

- CN 识别以活动 `.build.info` Build Tags 中的 `CN?` 为核心，并用 Branch、CDN Hosts、Product Config 和安装信息交叉验证。
- 含其他区域标签且不含 `CN?` 的安装按全球版跳过（`SKIP_GLOBAL`）。
- Build Key 只用于核对构建一致性，不能区分 CN/Global；多个区域可以共享同一 Build Key、BuildConfig 和 ProductConfig。
- `acct-CHN?`、`geoip-CN?`、账号地区、WTF `portal=CN`、产品 UID 或 `China Release` 均不能单独作为 CN 判定依据。
- 信息不足或相互矛盾时分类为 `Unknown` 并跳过，不猜测、不修改。
- 全球版始终跳过，且不应仅因正常跳过把总体图标变红。
- PTR/Beta 只允许只读识别和状态展示，策略固定为 `SKIP_READ_ONLY`；不得为其实施任何配置修改。
- 策略必须按产品实例独立求值，不得使用“当前唯一产品”全局状态；一个产品失败不能影响其他产品。

研究期的历史本机分类快照（Retail、Titan 为 CN，Classic、Era、Anniversary、Forever 为 KR 全球版）仅作可选发现器回归夹具参考，绝不能硬编码为通用机器的分类结果。

## 4. 语言策略

### Titan

正式实现只能使用以下程序内置固定集合，保持不含 `itIT`：

```text
enUS, esMX, ptBR, deDE, esES, frFR, ruRU, koKR, zhTW, zhCN
```

- 不联网获取或同步 Retail 列表，不随在线配置自动增加、删除或重命名。
- 离线行为与在线行为一致。
- 通用语言项使用 `mask=3`，同时支持文本和语音。
- 只有用户确认后的程序更新才能改变此列表。

### 其他中国 WoW 产品

- 恢复每个产品自身未受 CN 覆盖前的官方完整语言集合，取自 `all.config.supported_locales` 并校验 `all.config.display_locales` 一致性。
- 必须复制语言代码及原始文本/语音掩码，不得套用 Titan 列表。
- 不得将“10 种”或“11 种”语言数量写成通用硬编码规则。
- 保留 `Alternate` 等无关 CN 配置，不做整对象替换式清理。

### 掩码与安装集合

语言元素掩码语义：

- `1`：仅文本；
- `2`：仅语音；
- `3`：文本和语音。

不得把仅文本或仅语音项擅自提升为 `mask=3`。同一语言合并时按 Agent 原语义按位或合并掩码。

保护逻辑不得读取或修改：

- `installed_locales`；
- `selected_locale`；
- `selected_asset_locale`。

扩展支持集合不等于强制安装全集。用户主动移除语言必须被允许，不能由策略重新补回。

## 5. 正式技术架构

技术栈固定为 **x64 C++23 控制器 + x86 C++ Agent 插件 + WinUI 3/C++ WinRT/XAML**。原生函数拦截库静态链接 Microsoft Detours 4.0.1，不使用 Frida、JavaScript、Python 或 C#。状态窗口采用可调整大小的 WinUI 3 响应式布局，托盘与单实例消息桥使用原生 Win32。部署使用共享 Windows App SDK 1.8 Runtime，不做自包含 WinUI；缺少 Runtime 时明确报错，不自动安装或请求 UAC。详见 `docs/02-system-architecture.md` 与 `docs/05-winui-and-i18n.md`。

主要模块职责保持分离：

- WinUI 3 主窗口 / `UiSession` / 原生 Win32 托盘桥；
- Controller / 单实例与生命周期；
- Process Watcher；
- Product Discovery & Policy Engine；
- Native Agent Session Manager / x86 C++ 插件；
- Version Adapter / 签名包；
- Account Switcher；
- Settings / Logger / Startup / i18n。

Process Watcher 只接管当前 Agent 版本目录中的正式主 Agent，且命令行带 `--session=`；不得接管 `AgentHelper`、临时研究 Agent 或其他产品进程。每个 Agent PID 使用独立原生会话；Agent 退出、崩溃、更新或重启后释放旧会话和地址并重新适配。x64 控制器不得把本机 x64 `LoadLibraryW` 地址用于 x86 Agent，必须通过 `TH32CS_SNAPMODULE32` 解析远程 x86 模块和导出。插件 `DetourDetach` 后必须等待活动调用计数归零才允许卸载，控制器异常退出也要由插件看门狗触发同一清理流程。

默认手动启动，可选“登录 Windows 后启动”；不得安装 Windows 服务。默认不要求管理员权限，高完整性 Agent 导致附加失败时明确报错，不自动弹 UAC。

## 6. 双层保护与版本适配

正式实现必须同时覆盖：

1. **配置对象层**：完整根配置解析（`json_root`）返回后应用产品策略；区域/语言/安装覆盖配置解析（`json_overlay`）返回后处理 `cn.config.display_locales` 等覆盖。
2. **有效输出层**：有效显示语言读取函数（`effective_display`）返回后保护本次新建的临时输出向量。

有效输出同时供 `display_locales`、文本/语音支持列表和更新验证使用。它是正常晚附加路径，不得因为晚于初始解析附加就默认重连 Agent，也不得盲目扫描和改写现存对象。两层操作都必须幂等：已经是目标集合时不得重复追加。晚附加后、第一次目标产品有效读取完成前，状态为“已接管，等待产品状态读取”。

### 当前适配基线

当前适配样本为 Agent `2.42.2.9922`，SHA-256：

```text
0F08C8E92BB8DAC9B672C51C31E9FB66CF187DB8BF44A8B1AAB4CD03E7F76981
```

关键函数 RVA（详见 `docs/04-native-memory-engine.md` 与 `signatures/agent-9922.json`）：

| 用途 | RVA |
|---|---:|
| 根配置解析 (`json_root`) | `0x5A375` |
| 覆盖配置解析 (`json_overlay`) | `0x5ACD2` |
| 语言合并 helper (`locale_merge`) | `0x5DD63` |
| 语言向量追加 (`append`，由 `locale_merge + 0x48` 解析) | `0x5329F` |
| 语言向量赋值 (`vector_assign`) | `0x59EE6` |
| 有效显示语言读取 (`effective_display`) | `0x713C9` |
| 已安装语言验证 (`installed_validation`) | `0xB82FE` |

这些值是当前签名包的逆向证据，不是可跨版本复用的硬编码常量。正式实现必须：

- 先验证已知 Agent SHA-256、x86 PE 架构和签名包 schema；
- 用唯一通配符签名定位核心函数，再验证函数序言、相对调用、调用者、关键字符串引用和结构布局；
- 从已唯一验证的 `locale_merge` 相对调用解析 `append`，不得使用不唯一的短通用序言扫描 `append`；
- 运行时使用实际模块基址加动态求得的 RVA 并再次复核内存序言，禁止固定绝对虚拟地址；
- 未知哈希、签名不唯一或布局校验失败时完全不修改，显示“不受支持”；
- 不阻止 Agent 更新，不对未知版本尝试旧偏移、盲目扫描或重连。

Agent 内部 vector/string 不是可随意伪造的宿主 STL 内存。追加或复制语言元素必须使用已验证的 Agent 自身 helper 并遵守其堆所有权与析构规则（Agent 9922 中元素大小为 `0x1C`、掩码偏移为 `0x18`；`ProductConfiguration +0x2DC` 无独立覆盖时为带 `0x3F800000` 标记、`7/8` 字段及 16 字节对齐跨度的继承哨兵对象，必须严格校验完整哨兵形态，不得忽略非法布局，其他版本必须重新验证）。

## 7. 受控重连后备

只有**已适配版本**中配置对象层和有效输出层均确认无法覆盖，且签名包明确允许该后备流程（`allow_controlled_reconnect: true`）时，才考虑受控重连。它不是正常晚附加步骤（当前 `agent-9922.json` 固定为 `false`）。

执行前必须同时满足：

- 无任何 WoW 游戏运行；
- Agent 确认空闲且无更新或写入；
- 仅处理目标 WoW 产品，不清空整个 Agent 缓存；
- 只备份公开 Product Config，并成功校验备份哈希；
- 跨卷采用“复制 + 哈希校验 + 删除”，严禁误用同卷 `rename`；
- 每个 Agent 会话最多自动重连一次；
- 状态窗口明确说明原因和结果。

任一空闲、备份或哈希条件不满足都不得删除缓存或重连；备份失败时保留原缓存。

## 8. 界面、托盘、账号切换与多语言约束

### 托盘与窗口交互边界

- 单击托盘图标打开或聚焦状态窗口，右键打开菜单，不设置双击专属行为或独立气泡面板。
- 图标只用绿、黄、红、灰表达语言保护总体状态；悬浮提示固定为单行程序名和简短总体状态，不展示多行产品或语言详情。账号切换成败不影响总体图标颜色。
- 状态窗口使用可调整大小、适配 `PerMonitorV2` DPI 的 WinUI 3 响应式布局（默认 `1040×790 DIP`，最小 `720×560 DIP`），展示总体状态、界面语言下拉框、Agent 状态、产品分类、保护状态、最近刷新、简短错误以及“战网账号”切换卡片；除用户确认的战网账号切换外不提供其他战网已有功能，不提供游戏语言安装、选择或更新按钮。保留系统原生标题栏，不开启 `ExtendsContentIntoTitleBar` 或自绘标题栏颜色（保持 UIA `Button` 集合恰好为固定 7 个业务按钮）。
- 托盘右键菜单除基础项外，包含“切换战网账号”子菜单（仅列已保存快照的账号并附“保存当前账号…”）和“界面语言 / Language”子菜单（跟随系统、简体中文、English 单选）。
- 托盘隐藏消息窗口必须是隐藏普通顶层工具窗口（`WS_EX_TOOLWINDOW`、无 `WS_VISIBLE`、父窗口 `nullptr`），**禁止改回 `HWND_MESSAGE`**（WinUI 消息泵不会将 `PostMessage` 投递的托盘回调和菜单命令派发给 `HWND_MESSAGE` 窗口）。
- 用户可见文案简洁直接（`zh-CN` 与 `en-US` 同样适用）：只写当前状态、必要后果与操作入口，不写按钮教学、内部路径或免责清单，不在疑问句后叠加“是否继续？”；用户可见文案中 BattleTag 统一只称 `BattleTag`，不与“昵称”/“nickname”混用。

### 界面多语言（i18n）与官方产品命名

- 所有面向用户的 GUI 文案（WinUI 窗口、`ContentDialog`、`MessageBox`、托盘提示与菜单、账号操作结果与反馈提示、Bootstrapper/启动失败弹窗）必须经 `src/i18n.hpp` 的 `StrId` 与 `trView`/`tr`/`trFormat`/`trUtf8` 获取。
- **每种语言独立一个源文件**：简体中文在 `src/i18n_zh_cn.cpp`（`kZhCN`）、英文在 `src/i18n_en_us.cpp`（`kEnUS`），共享 `Entry`、`kCount` 与 `validateEntries` 声明在 `src/i18n_strings.hpp`，`src/i18n.cpp` 只保留语言解析、原子活动语言和查找/格式化逻辑，不放具体语言文案。新增 `StrId`（追加到 `Count` 前）必须同步在两个语言文件**同一位置**插入 `{StrId::X, L"..."}`（各文件独立 `static_assert(validateEntries(...))` 编译期校验顺序与非空，单元测试校验双语非空且英文无汉字）。新增界面语言时新增对应语言文件、注册表引用并同步 CMake `bnp_core` 与 `bnp_bootstrap_tests` 源文件列表。不得在 `MainWindow.xaml.cpp`、`ui_session.cpp`、`tray.cpp`、`accounts.cpp`、`bootstrap.cpp`、`main.cpp` GUI 分支中直接硬编码中英文界面文案（原生语言名 `简体中文`/`English` 和固定产品名 `BNet-Patcher` 除外）。
- 语言选择存于 `settings.json` 的 `ui_language`（`"auto"` 默认 / `"zh-CN"` / `"en-US"`，`schema_version` 保持 `1` 的可选字段，未知值规范化为 `"auto"`）；`"auto"` 默认取 `GetUserDefaultUILanguage()`（中文 UI 用 `zh-CN`，其余用 `en-US`），可选 `BNP_UI_LANGUAGE` 环境变量仅用于测试覆盖 `auto`。状态窗口 `UiLanguageComboBox`（位于 Hero 区 `Grid.Column="2"`，是 `ComboBox` 不是 `Button`，沿用 `updatingUiLanguageCombo_` 守卫与纯字符串 `Items`）与托盘 `Language` 子菜单统一走 `UiSession::setUiLanguagePreference`：先 `saveSettings`（失败不改语言）再 `setActiveUiLanguage`（内部 `std::atomic<int>`，工作线程并发读取安全），即时生效、无需重启。
- 静态 XAML 文案统一由 `MainWindow::applyStaticTexts()` 设置；`renderSnapshot` 的 `signature` 与 `renderAccountCard` 的 `listSig` 必须包含 `activeUiLanguage()` 以刷新动态单元格和下拉项。账号结果/空闲提示同时保留 `messageId`/`statusTextId` 与 `arg0`/`arg1`，UI 通过 `formatAccountMessage` 实时重译（跨服环境标签由原始区域码参数即时生成）；`result.message`/`statusText` 继续填充供测试与兼容读取。
- **非本地化表面**：日志内容、`state/state.json` 的状态码/错误码、`accounts.json` 的 `result_code`、`--scan` 与 `--verify-agent` 的英文 CLI 文本输出，以及 `--scan` JSON 的官方 zhCN `display_name`/`kind` 字段绝不随界面语言改变。状态窗口产品名与类型列使用 `status_text.hpp` 的 `productDisplayNameUi`/`productKindNameUi`（`zh-CN` 为战网官方 `strings.zhCN`，`en-US` 为战网官方 `strings.default`，对照表见 `docs/05-winui-and-i18n.md`；不使用裸 `Retail` 或自造“永久服”等名称），`product.cpp` 的 `productDisplayName`/`productKindName` 保持官方 zhCN 供 JSON 使用。已知错误码在 UI 经 `localizedErrorDisplay` 映射为简短文案，未知码原样透传。
- 界面语言选择器只切换本工具自身界面文案，绝不修改 WoW 游戏语言、`Client.Language`、`supported_locales` 或 `installed_locales`。

### 战网账号切换安全与隐私规则

- 只使用战网本地已有的登录令牌密文槽位，不读取、不拦截、不保存密码；未收录有效快照的账号不做一键切换。
- 有 WoW 游戏进程运行时必须拒绝切换；切换前仅对 `accounts.json` 中已有有效快照记录的原账号尽力自动刷新凭据快照（绝不为未收录或已被用户删除的账号静默新建快照），备份并逐字节校验 `Battle.net.config` 成功后才写入；写入或注册表恢复失败必须原子回滚原配置文件字节并尽量重启原战网进程。
- 国服与国际服战网互切：除 `Client.SavedAccountNames`、`Client.AutoLogin` 外，允许同步写入顶层配置段 `Services` 节的登录环境路由三键 `LastLoginAddress`、`LastLoginRegion`、`LastLoginTassadar`（国服 `cn.actual.battlenet.com.cn` / `CN` / `account.battlenet.com.cn`，国际服如 `kr.actual.battle.net` / `KR` / `account.battle.net`）；`AllowedRegions`、`AllowedLocales`、`Language` 及其余字段原样不动。目标环境优先取快照 `login_environment`，旧快照依次回退 `accountLo` 查 `login_cache` 与 `region`；仍无法确定环境时返回 `target_region_unknown` 并在关闭战网前失败关闭（零副作用）。
- 收录凭据由用户在战网正常登录后主动确认归属并触发“保存当前账号”（保存弹窗默认取 `primaryLogin` 即 `Client.SavedAccountNames[0]`，绝不误取切换下拉框选中项），不在后台静默猜测归属；快照槽位值名必须与该账号邮箱哈希严格匹配，防止串号。
- 界面显示**完整邮箱（不脱敏）**与可识别的 BattleTag/区域；主切换列表（状态窗口下拉与托盘子菜单）**只列出已保存凭据快照的账号**，不混入 `SavedAccountNames` 中未保存凭据的邮箱。凭据槽位始终按用户确认的邮箱哈希定位。
- 删除已保存账号快照（`AccountDeleteButton`，二次确认走 `showModalBox`）：只删除本程序 `state/accounts/<profileId>.dat`（严格校验 16 位小写 hex，删前预读标签供提示）并移除 `accounts.json` 对应索引项；**绝不读取、写入或删除注册表 `UnifiedAuth` 任何值（连 `contains` 都不调用）**，不退出战网当前登录，不改 `Battle.net.config`、不写备份、不动 Cookie 或语言保护状态。
- BattleTag 只读来源：使用系统自带 `winsqlite3.dll`（`LoadLibraryExW` + `LOAD_LIBRARY_SEARCH_SYSTEM32`）以 `SQLITE_OPEN_READONLY` 打开 `%LOCALAPPDATA%\Battle.net\CachedData.db`，**只查询 `login_cache` 表的 `account_id_lo`、`battle_tag`、`environment` 三列**；按 `<hex(lo)>.config` 与 `Account/<lo>/account.db` 修改时间在 ≤5 秒窗口做唯一最近活跃推断用于预填，且仅在该邮箱自身 `UnifiedAuth` 槽位仍存在（`contains` 查询）时才与 `primaryLogin` 配对或预填。绝不读取/解密 `EncryptionKey`、`account.db` 内容或 `UnifiedAuth` 内容。
- 快照存放于 EXE 所在目录 `state/accounts/`：`<profileId>.dat` 外层用当前用户 DPAPI 信封（`CRYPTPROTECT_UI_FORBIDDEN`）加密保存完整登录名、标签、路由环境与 `UnifiedAuth` 密文槽位；`accounts.json` 明文索引只存 `profileId`、备注、值名、`has_snapshot` 和更新时间（**不存完整邮箱明文**）；`Battle.net.config` 备份放 `backups/`。日志只记录 `profile_id`、结果码、布尔与计数等脱敏字段，不记录完整邮箱、备注原文、BattleTag、令牌字节、Cookie 或配置备份内容。

### WinUI 弹窗、生命周期与视觉验收规则

- 状态窗口更新通过 UI 线程 `DispatcherTimer` 读取 `Controller::snapshot()`，Controller 工作线程不得直接操作 XAML 控件。
- 所有 Win32 `MessageBox` 必须走 `UiSession::showModalBox`（维护 `modalLoopDepth_`），不得嵌套弹出模态框；`modalLoopDepth_ > 0` 时定时器跳过 XAML 重绘，托盘 `requestExit()` 通过 `pendingExit_` 延迟到模态循环退出后的 `tick()` 执行。`ContentDialog.PrimaryButtonClick` 内不弹 `MessageBox` 也不销毁控件，失败提示存 `pendingCaptureError_` 由对话框关闭后的定时器统一弹出。可编辑 `ComboBox` 初始预填必须在 `ContentDialog.Opened` 中执行。
- `AccountComboBox` 在 `IsDropDownOpen()` 时不改 `Items`；**`AccountComboBox.Items` 只存纯字符串数据项（`hstring`），严禁存 `ComboBoxItem` UIElement 再原地改 `Content`/`Tag`**；`selectedAccountId()` 通过当前快照 `accountListLabel` 反查 `id`。产品行只在产品结构或深浅主题变化时重建容器，日常状态/刷新变化原地更新单元格属性，不得每次清空 `Children` 拆毁带 `ToolTip`/悬停状态的行。
- **界面布局与视觉验收硬规则**：网格中任何控件所在的 `Grid.Row`/`Grid.Column` 不得与别的 `RowSpan`/`ColumnSpan` 面板占用同一格（如 `AccountFeedbackText` 必须独占第 2 行）；凡涉及界面布局、控件增删或文本显示逻辑的改动，**必须对真实渲染窗口截图并实际查看图片效果**（涉及 i18n 或双语共用文本时须同时检查 `zh-CN` 与 `en-US`，截图时避免被其他桌面窗口遮挡并移开光标防止 `ToolTip` 遮挡），不能只看 UIA 属性或矩形断言。
- 弹窗事件 lambda 不得强引用捕获自身控件或裸捕获 `MainWindow*`（使用 `winrt::make_weak` + `uiAlive_` 存活令牌 + `weak_ptr` 状态对象）；弹窗关闭统一用 `ContentDialog.Hide()`（隐藏或关闭主窗口前先 `closeCaptureDialogSafely()`），严禁在析构里对 `IAsyncOperation` 调 `Cancel()`。正常退出顺序为停定时器 → 关闭弹窗 → `Window.Close()` → `Application.Exit()`，**不再调用 `PostQuitMessage(0)`**。UI 异常兜底只记脱敏事件 `ui_exception_caught`（`handler`、`hresult` 十六进制）。

### Runtime 引导、XAML 构建与便携目录约束

- 禁止开启 NuGet 包自带的 `WindowsAppSdkBootstrapInitialize` / `AutoInitialize` 自动初始化；保留 `src/main.cpp` 在 CLI 和单实例之后显式调用 `MddBootstrapInitialize2`（`options = MddBootstrapInitializeOptions_None`），缺少共享 Runtime 时不自动安装、不请求 UAC。
- XAML 构建只用微软官方 MSBuild C++ XAML targets（`ApplicationType=Windows Store` + `AppContainerApplication=false` + `WindowsPackageType=None` + `DesktopCompatible=true` 自动导入 `Microsoft.Windows.UI.Xaml.CPP.Targets`）。**禁止恢复自写 `NativeXaml.targets` 或任何手写 XAML 编排**，程序与构建脚本不得擅自修改用户的 VS 安装。缺官方 targets 时推荐通过 `scripts/install-build-deps.ps1` 或官方 `setup.exe modify --installPath <VS路径> --add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging --passive` 按最小闭包安装（`catalog` 类型为 `Component`，GUI「单个组件」页因 `isUiGroup=True` 不显示该项，但 `--add` 走 `TrySelectPackageAsync` 原生支持；GUI 手动勾选备选 `.NET WinUI 应用开发工具` 会拉入较大 C# 依赖，详见 `docs/07-build-and-verification.md`）。
- 构建目录与产物路径固定：`build/`（唯一 Ninja 主构建目录，禁止混入 Visual Studio 生成器缓存）、`build/app/`（唯一便携运行/分发暂存目录，仅允许列表 7 文件，`StageWinUiApp.cmake` 每次重建，不向 `build/` 根目录复制 EXE/DLL/XBF/PRI）、`build/bin/`（原生测试 EXE）、`build/lib/`（静态库）、`build/payload-build/`（Win32 子构建）、`build/test-output/`（测试隔离输出）。禁止恢复 `build/native/`。测试脚本必须将 `build/app/` 复制到 `build/test-output/` 下运行，不直接执行 `build/app/` 内的 EXE。
- `settings.json`、`logs/`、`state/`、`backups/`、`signatures/` 均位于 EXE 所在目录；EXE 目录不可写时明确报错，不静默改用 AppData。设置包含 `schema_version`，升级迁移前备份；日志脱敏并按大小轮转；单实例运行，退出时安全卸载钩子且不删除用户已安装语言。

## 9. 证据边界与待完成发布门槛

详细构建、测试命令与验证矩阵见 `docs/07-build-and-verification.md`。汇报与维护时必须严格区分以下证据边界：

- 受控临时 Agent `2.42.2.9922` 早期解析已验证 Retail（11 语言）与 Titan（固定 10 语言 `mask=3`）配置对象层保护、晚附加卸载与控制器强杀看门狗恢复；但早期对象层或合成 `effectiveHook` 测试通过**不等于**真实战网自然有效输出触发、UI 三字段或 NGDP 更新端到端验收通过。
- 已安装语言不会被支持全集自动补回目前来自 `0xB82FE` 的静态逆向结论，不能替代真实战网取消勾选、移除与重新安装验收。
- 以下项目需真实用户操作、未来样本或大量下载，应继续保持诚实待验收状态，不得擅自启动游戏、触发大下载、篡改用户真实战网登录状态或宣称已经完成正式版验收：
  - 真实战网会话下自然触发的有效输出读取及 CN 战网 UI 三字段、语言安装/选择/主动移除/重装与 NGDP 更新；
  - 多个真实 CN 产品同时端到端保护与真实多账号（含跨服）往返免密切换实机确认；
  - 至少一个真实新高版本游戏的完整补丁更新验收；
  - 物理无共享 Runtime 环境弹窗人工确认及未来新版 Agent 的样本签名迁移。

隔离研究或受控 Agent 测试结束后必须关闭本次启动的临时 Agent、释放会话，并核对官方 Product Config、`.build.info` 等受保护文件未发生意外变化（Agent 自身可能正常刷新 `product.db` 元数据，保留前后副本诊断即可，严禁擅自回写官方数据库）。

## 10. 仓库维护规范

- 保留现有 `.git`、`LICENSE` 和用户已有文件；不熟悉的变更先调查，不直接覆盖或删除。
- 修改产品策略、版本适配、界面规范、生命周期或验证状态时，同步更新 `docs/` 下对应规范文档，避免代码与文档脱节。
- **PowerShell 脚本双宿主兼容、`pwsh` 默认**：所有 `scripts/*.ps1` 默认面向 `pwsh`（PowerShell 7+）运行（文档示例与派生子进程均优先 `pwsh`），同时必须能在 Windows PowerShell 5.1（`powershell.exe`）下完整运行。禁止使用 PS 7 专属语法（`?:`、`??` 等）或 PS 5.1 不支持的参数（如 `Set-Content -Encoding utf8NoBOM`）；写无 BOM UTF-8 统一用 `[System.IO.File]::WriteAllText($path, $text, [System.Text.UTF8Encoding]::new($false))`。
- **文本格式遵循 `.editorconfig`**：全仓文本统一 LF、末尾换行、去行尾空白、4 空格缩进；仅 `scripts/*.ps1` 使用 `utf-8-bom`，其余所有文件一律无 BOM `utf-8`。保持 `.editorconfig` 既有规则与键名顺序不变。
- **构建与脚本输出固定英文、不做 i18n**：`scripts/*.ps1` 的所有运行时输出、`throw` 消息、`Read-Host` 提示与注释帮助一律使用硬编码纯 ASCII 英文，不随系统语言或 `ui_language` 改变，也不接入 `src/i18n`；`CMakeLists.txt`、`cmake/*.cmake` 的 `message()`/`FATAL_ERROR` 以及 `--scan` / `--verify-agent` 的 CLI 文本输出同样固定英文。安装计划列表打印规范组件 ID（ASCII）。
- **编译依赖检查共享、构建只提醒不安装**：依赖检测、VS 实例发现与闭包计算统一放在 `scripts/build-deps-common.ps1`，由 `scripts/install-build-deps.ps1` 与 `scripts/build.ps1` 共同 dot-source 使用。`build.ps1` 缺少依赖时列出明细并提醒运行 `install-build-deps.ps1`（同时给出 `pwsh` 与 `powershell.exe` 命令），用 `throw` 而非 `exit` 终止（避免关闭交互式会话），绝不自行调用安装器。`install-build-deps.ps1` 仅在用户确认安装且非 `-DryRun`、当前进程未提权时，经 `Invoke-SetupProcess -Elevate`（`runas`）自动请求 UAC 提权运行官方安装器进程（依赖已满足、`-DryRun`、取消安装或 `build.ps1` 均不弹 UAC；UAC 取消返回 `1223` 提示后直接退出，不轮询也不列出历史安装日志）。
- **单一职责提交**：一个 commit 只能做一件事，不把不相干的修改混入同一 commit；不同主题的改动拆分为各自独立的 commit（与某改动直接配套且不可分割的测试与文档属于同一件事）。
- **提交 Sign-off**：自 2026-12-24 起，所有新 commit 必须包含 `Signed-off-by` 尾注（统一使用 `git commit --signoff` / `-s` 生成并核对尾部签名行）；不回改或重写此前无 sign-off 的历史 commit。
