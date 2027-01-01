# AGENTS.md

本文件适用于仓库根目录及所有子目录，用于约束后续设计、编码、研究和验收工作。

## 1. 项目目标与当前阶段

BNet-Patcher 的目标是让 WoW 中国客户端通过 Battle.net 原生界面安装、移除和选择语言，同时保留 CN 区域、正常认证以及游戏和语言更新。

当前状态：

- 设计已确认，可独立完成的核心技术研究已完成。
- 原生内存引擎迁移已完成：x64 C++ 控制器、x86 C++ Agent 插件和静态 Detours，Frida 与 JavaScript 已移除。
- 真实 Agent 早期对象层、多 CN 产品、晚附加加载卸载和控制器崩溃恢复已验证；真实自然有效输出和正式发布门槛仍未完成。
- 当前唯一 CMake Ninja 主构建目录固定为 `build/`，干净便携运行/发布目录固定为 `build/app/`（不再使用 `build/native/`）；内存引擎实现与测试见 `docs/11-native-engine-migration.md`，WinUI 3 实现、体积与测试见 `docs/12-winui-migration.md`。
- WinUI 3/C++ WinRT 共享 Windows App SDK 1.8 Runtime 迁移已完成：干净发布目录 `build/app/`（首次迁移基线约 1.56 MiB，最新体积实测见 `docs/12-winui-migration.md`），缺少 Runtime 时明确报错并失败关闭；提交 `2ece858` 的旧 Frida 构建仅作历史记录，不再生成。
- 内存策略与 WinUI 界面均已落地；后续改动不要恢复 Frida/JavaScript，也不要在未验证内存行为的情况下顺手重写内存策略。

开始修改 Agent 钩子或产品策略前，必须阅读：

1. `docs/01-requirements.md`
2. `docs/02-technical-design.md`
3. `docs/03-product-locales.md`
4. `docs/06-decisions.md`
5. `docs/07-research-findings.md`
6. `docs/08-late-attach-research.md`
7. `docs/10-native-winui-reassessment.md`
8. `docs/11-native-engine-migration.md`
9. `docs/12-winui-migration.md`

`docs/06-decisions.md` 和 `docs/02-technical-design.md` 是实现基线；晚附加、有效输出和语言掩码发生描述差异时，以较新的 `docs/08-late-attach-research.md` 及同步后的技术设计为准。不得自行推翻已确认决策；确需改变时先说明原因并取得用户确认。

## 2. 不可突破的产品边界

- 只处理 WoW 产品族，不扩展到其他暴雪游戏。
- 只修改 Battle.net Agent 内的目标产品配置对象或有效语言临时输出，不注入 WoW 游戏进程。
- 不修改 Wow EXE、WTF、游戏启动命令行、注册表启动语言或游戏网络通信。
- 不修改 CDN、Ribbit/Versions、Channels、版本目录、官方哈希或 `.build.info`。
- 不关闭、暂停或屏蔽自动更新、`/update`、NGDP 和版本刷新。
- 不锁游戏数据文件，不创建测试游戏 UID。
- 不主动调用 `/update` 安装语言，不提供第二套语言安装、移除、文本/语音选择或更新界面。
- 不使用 TLS/HTTP 中间人、本地反向代理或仅篡改 `/game` 响应的方案。
- 严禁读取、拦截、解密、记录、展示或导出密码、`WEB_TOKEN`、Authorization、Cookie、会话令牌明文及原始认证响应，严禁网络/TLS 中间人或认证请求拦截。
- 战网账号切换（2026-12-29 经用户确认新增，详见 `docs/13-account-switching.md`）仅允许两项凭据豁免，其余凭据一律不碰：
  - 按账号原样读取、备份、保存和恢复 `HKCU\SOFTWARE\Blizzard Entertainment\Battle.net\UnifiedAuth` 下对应该账号的 `REG_BINARY` 加密值（值名为登录名规范化 UTF-8 的 MurmurHash2 8 位 hex；blob 作为不透明字节处理，**从不调用 `CryptUnprotectData` 解密其内容**，绝不触碰 `Launch Options` 下的 `WEB_TOKEN`/`ACCOUNT` 等值）；
  - 切换账号关闭战网客户端后，仅删除（**不读取、不备份、不上传**）`%LOCALAPPDATA%\Battle.net\BrowserCaches\common\Network\` 下白名单会话缓存文件 `Cookies`、`Cookies-journal`、`Cookies-wal`、`Cookies-shm`，防止旧账号网页登录态抢占；绝不处理其他目录或文件。
- 正常运行不需要 PCAP、ProcMon 或认证日志；含认证信息的研究材料不得提交或分享。

不得把修改磁盘官方 Product Config 作为常规实现路线。文档允许的受控重连缓存处理是唯一例外，必须满足第 7 节的全部条件。

## 3. 产品识别与失败关闭

- CN 识别以活动 `.build.info` Build Tags 中的 `CN?` 为核心，并用 Branch、CDN Hosts、Product Config 和安装信息交叉验证。
- 含其他区域标签且不含 `CN?` 的安装按全球版跳过。
- Build Key 只用于核对构建一致性，不能区分 CN/Global；多个区域可以共享 Build Key、BuildConfig 和 ProductConfig。
- `acct-CHN?`、`geoip-CN?`、账号地区、WTF `portal=CN`、产品 UID 或 `China Release` 均不能单独作为 CN 判定依据。
- 信息不足或相互矛盾时分类为 Unknown 并跳过，不猜测、不修改。
- 全球版始终跳过，且不应仅因正常跳过把总体图标变红。
- PTR/Beta 只允许只读识别和状态展示，策略固定为 `SKIP_READ_ONLY`；不得为其实施任何配置修改。
- 策略必须按产品实例独立求值，不得使用“当前唯一产品”全局状态；一个产品失败不能影响其他产品。

研究时的本机分类基线是 Retail、Titan 为 CN，Classic、Era、Anniversary、Forever 为 KR 全球版。该基线只用于发现器回归，绝不能硬编码为其他机器的分类结果。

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

- 恢复每个产品自身未受 CN 覆盖前的官方完整语言集合，通常来自 `all.config.supported_locales`，并校验 `all.config.display_locales`。
- 必须复制语言代码及原始文本/语音掩码，不得套用 Titan 列表。
- 不得因为当前某产品通常有 10 或 11 种语言，就把该数量写成通用规则。
- 保留 `Alternate` 等无关 CN 配置，不做整对象替换式清理。

### 掩码与安装集合

语言元素掩码语义：

- `1`：仅文本；
- `2`：仅语音；
- `3`：文本和语音。

不得把仅文本或仅语音项擅自提升为 `mask=3`。同一语言合并时按 Agent 原语义按位合并掩码。

保护逻辑不得修改：

- `installed_locales`；
- `selected_locale`；
- `selected_asset_locale`。

扩展支持集合不等于强制安装全集。用户主动移除语言必须被允许，不能由策略重新补回。

## 5. 正式技术架构

目标技术栈为 **x64 C++23 控制器 + x86 C++ Agent 插件 + WinUI 3/C++ WinRT/XAML**。原生函数拦截库静态链接，优先验证 Microsoft Detours；最终运行时移除 Frida 和 JavaScript，不使用 C#。状态窗口采用可调整大小的 WinUI 3 响应式布局，必要的托盘代码继续使用 Win32。部署使用共享 Windows App SDK 1.8 Runtime，不做自包含 WinUI；缺少 Runtime 时明确报错，不自动安装或请求 UAC。详见 `docs/10-native-winui-reassessment.md`。

主要模块职责保持分离：

- WinUI 3 / 原生托盘；
- Controller / 单实例与生命周期；
- Process Watcher；
- Product Discovery；
- Native Agent Session Manager / x86 C++ 插件；
- Version Adapter / 签名包；
- Policy Engine；
- State Store / Logger / Backup Manager。

正式 Process Watcher 只接管当前 Agent 版本目录中的正式主 Agent，且命令行带 `--session=`。不得接管 AgentHelper、临时研究 Agent 或其他产品进程。每个 Agent PID 使用独立原生会话；Agent 退出、崩溃、更新或重启后释放旧会话和地址并重新适配。x64 控制器不得把本机 x64 `LoadLibraryW` 地址用于 x86 Agent；必须解析远程 x86 模块和导出。插件 detach 后必须等待活动调用归零，控制器异常退出也要触发看门狗清理。

默认手动启动，可选“登录 Windows 后启动”；不得安装 Windows 服务。默认不要求管理员权限，高完整性 Agent 导致附加失败时明确报错，不自动弹 UAC。

## 6. 双层保护与版本适配

正式实现必须同时覆盖：

1. **配置对象层**：完整根配置解析返回后应用产品策略；区域/语言/安装覆盖配置解析返回后处理 `cn.config.display_locales` 等覆盖。
2. **有效输出层**：有效显示语言读取函数返回后保护本次新建的临时输出向量。

有效输出同时供 `display_locales`、文本/语音支持列表和更新验证使用。它是正常晚附加路径，不得因为晚于初始解析附加就默认重连 Agent，也不得盲目扫描和改写现存对象。

两层操作都必须幂等：已经是目标集合时不得重复追加。晚附加后、第一次目标产品有效读取完成前，状态应为“已接管，等待产品状态读取”。

### 当前研究基线

当前仅适配研究样本 Agent `2.42.2.9922`，SHA-256：

```text
0F08C8E92BB8DAC9B672C51C31E9FB66CF187DB8BF44A8B1AAB4CD03E7F76981
```

已定位 RVA：

| 用途 | RVA |
|---|---:|
| 根配置解析 | `0x5A375` |
| 覆盖配置解析 | `0x5ACD2` |
| 合并 helper | `0x5DD63` |
| 有效显示语言读取 | `0x713C9` |
| 已安装语言验证 | `0xB82FE` |

这些值是制作当前签名包的研究证据，不是可跨版本复用的常量。正式实现必须：

- 先验证已知 Agent SHA-256、架构和签名包；
- 用唯一签名定位，再验证序言、相对调用、调用者、关键字符串引用和结构布局；
- 运行时使用实际模块基址加动态求得的 RVA，禁止固定绝对虚拟地址；
- 从已验证合并 helper 的相对调用解析 append，不能使用不唯一的通用 append 序言；
- 未知哈希、签名不唯一或布局校验失败时完全不修改，显示“不受支持”；
- 不阻止 Agent 更新，不对未知版本尝试旧偏移、盲目扫描或重连。

Agent 内部 vector/string 不是可随意伪造的通用 STL 内存。追加或复制语言元素应使用已验证的 Agent 自身 helper，并遵守其堆所有权和析构规则。当前研究中元素大小为 `0x1C`、掩码偏移为 `0x18`，其他版本必须重新验证。

## 7. 受控重连后备

只有**已适配版本**中配置对象层和有效输出层均确认无法覆盖，且签名包明确允许该后备流程时，才考虑受控重连。它不是正常晚附加步骤。

执行前必须同时满足：

- 无游戏运行；
- Agent 确认空闲且无更新或写入；
- 仅处理目标 WoW 产品，不清空整个缓存；
- 只备份公开 Product Config，并成功校验备份哈希；
- 跨卷采用复制、哈希校验、删除，不能误用同卷 rename；
- 每个 Agent 会话最多自动重连一次；
- 状态窗口明确说明原因和结果。

任一空闲、备份或哈希条件不满足都不得删除缓存或重连。备份失败时保留原缓存。

## 8. 托盘、目录与隐私

- 单击托盘图标打开或聚焦状态窗口，右键打开菜单，不设置双击专属行为或独立气泡面板。
- 图标只用绿、黄、红、灰表达语言保护总体状态；悬浮提示最多为程序名和简短总体状态，不展示多行产品或语言详情。账号切换成败不影响总体图标颜色。
- 状态窗口使用可调整大小、适配 DPI 的 WinUI 3 响应式布局，展示 Agent、产品分类、保护状态、最近刷新、简短错误以及“战网账号”切换卡片（选择已收录账号切换、保存当前登录账号凭据、删除已保存凭据快照）；除用户确认的战网账号切换外不提供其他战网已有功能；不提供语言安装、选择或更新按钮。
- 托盘右键菜单除原有项外，允许包含“切换战网账号”子菜单（列出账号供点击切换并附“保存当前账号”项）和“界面语言 / Language”子菜单（跟随系统、简体中文、English 单选）。
- 用户可见文案简洁直接（`zh-CN` 与 `en-US` 同样适用）：界面文字、Tooltip、弹窗只写当前状态、必要后果与操作入口，不写按钮用法教学、内部路径/实现细节或“不读取 X、不改 Y”式免责清单（安全边界由代码保证），不在疑问句后叠加“是否继续？”；脚本不重复打印冗长说明与免责段落；用户可见文案中 BattleTag 只称 BattleTag（英文也只称 BattleTag），不与“昵称”/“nickname”混用（界面不展示昵称）。
- 界面多语言（i18n）规则（2026-12-31 新增，支持 `zh-CN` 与 `en-US`）：
  - 所有面向用户的 GUI 文案（WinUI 窗口、ContentDialog、MessageBox、托盘悬浮提示与菜单、账号操作结果与反馈提示、Bootstrapper/启动失败 GUI 弹窗）必须经 `src/i18n.hpp` 的 `StrId` 与 `trView`/`tr`/`trFormat`/`trUtf8` 获取。**每种语言一个独立文件**存放文案：简体中文在 `src/i18n_zh_cn.cpp`（`kZhCN`）、英文在 `src/i18n_en_us.cpp`（`kEnUS`），共享的 `Entry` 结构、`kCount` 与 `validateEntries` 声明在内部头 `src/i18n_strings.hpp`，`src/i18n.cpp` 只保留语言解析、原子活动语言和查找/格式化逻辑，不放任何具体语言文案。新增 `StrId`（追加到 `Count` 前）必须同步在两个语言文件**同一位置**插入 `{StrId::X, L"..."}`（各文件独立 `static_assert(validateEntries(...))` 编译期校验自身表顺序与每项非空，单元测试再全量校验双语非空且英文无中文汉字）。新增界面语言时新增对应语言文件、在 `i18n_strings.hpp`/`i18n.cpp` 注册表引用并同步 CMake `bnp_core` 与 `bnp_bootstrap_tests` 源文件列表。不得在 `MainWindow.xaml.cpp`、`ui_session.cpp`、`tray.cpp`、`accounts.cpp` 返回结果或跨服环境标签、`bootstrap.cpp`、`main.cpp` GUI 分支中直接硬编码中文或英文界面文案（原生语言名 `简体中文`/`English` 和固定产品名 `BNet-Patcher` 除外）。
  - 语言选择存于 `settings.json` 的 `ui_language`（`"auto"` 默认 / `"zh-CN"` / `"en-US"`，`schema_version` 保持 `1` 的可选增量字段，未知值规范化为 `"auto"`）；`"auto"` 默认取 `GetUserDefaultUILanguage()`（中文 UI 用 `zh-CN`，其余用 `en-US`），可选 `BNP_UI_LANGUAGE` 环境变量仅用于覆盖 `auto` 做测试。状态窗口 `UiLanguageComboBox`（位于 Hero 区 `Grid.Column="2"`，是 ComboBox 不是 Button）与托盘 `Language` 子菜单统一走 `UiSession::setUiLanguagePreference`：先 `saveSettings`（失败不改语言）再 `setActiveUiLanguage`（内部 `std::atomic<int>`，工作线程安全读取），即时生效、无需重启。
  - 静态 XAML 文案统一由 `MainWindow::applyStaticTexts()` 设置；`renderSnapshot` 的 `signature` 与 `renderAccountCard` 的 `listSig` 必须包含 `activeUiLanguage()` 以便语言切换时刷新动态单元格和下拉项。`UiLanguageComboBox` 沿用 `updatingUiLanguageCombo_` 守卫与纯字符串 `Items`。
  - 账号结果/空闲提示必须同时保留 `messageId`/`statusTextId` 与 `arg0`/`arg1`，UI 通过 `accounts.cpp` 的 `formatAccountMessage` 渲染以支持切换语言后重译旧提示（跨服环境标签由原始区域码参数即时生成）；`result.message`/`statusText` 继续填充供测试与兼容使用。
  - 非本地化表面（绝不因界面语言改变）：日志内容、`state/state.json` 的状态码/错误码、`accounts.json` 的 `result_code`、`--scan` 与 `--verify-agent` 的英文 CLI 文本输出，以及 `--scan` JSON 的官方 zhCN `display_name`/`kind` 字段。UI 产品名与类型列用 `status_text.hpp` 的 `productDisplayNameUi`/`productKindNameUi`；`product.cpp` 的 `productDisplayName`/`productKindName` 保持官方 zhCN 供 JSON 使用。已知错误码在 UI 经 `localizedErrorDisplay` 映射为简短文案，未知码原样透传。
  - 界面语言选择器只切换本工具自身界面文案，绝不修改 WoW 游戏语言、`Client.Language`、`supported_locales` 或 `installed_locales`；不得因提供界面语言下拉框而误删或改变游戏语言策略与产品边界。
- 战网账号切换安全与隐私规则：
  - 只使用战网本地已有的登录令牌密文槽位，不读取、不拦截、不保存密码；未收录有效快照的账号不做一键切换。
  - 有 WoW 游戏进程运行时必须拒绝切换；切换前对正在使用的原账号尽力自动刷新其已保存凭据快照（仅限 `accounts.json` 中有有效快照记录的原账号，绝不为未收录或已被用户删除的账号静默新建快照），备份并校验 `Battle.net.config` 成功后才写入；写失败恢复原配置并尽量恢复原战网进程。
  - 国服战网与国际服战网互切（2026-12-30 实机失败复盘后明确）：除 `Client.SavedAccountNames`、`Client.AutoLogin` 外，允许写入战网 `Services` 节的登录环境路由三键 `LastLoginAddress`、`LastLoginRegion`、`LastLoginTassadar`（国服为 `cn.actual.battlenet.com.cn` / `CN` / `account.battlenet.com.cn`，国际服 KR 为 `kr.actual.battle.net` / `KR` / `account.battle.net`）；`AllowedRegions`、`AllowedLocales`、`Language` 及其余字段原样不动。令牌的环境归属优先取快照中记录的 `login_environment`（收录时的 `login_cache` 绑定环境或 `Services.LastLoginAddress`），旧快照回退 `accountLo` 查 `login_cache` 再回退 `region`；仍无法确定环境时返回 `target_region_unknown` 并在关闭战网前失败关闭（零修改），绝不拿国服令牌去国际服登录器或反之。
  - 收录凭据由用户在战网正常登录后主动确认归属并触发“保存当前账号”（默认取 `Client.SavedAccountNames` 首位或用户在确认框中指定），不在后台静默猜测账号归属；快照槽位值名必须与该账号登录名哈希严格匹配，防止串号。
  - 界面与列表范围（2026-12-29 用户二次确认）：界面显示**完整邮箱（不脱敏）**与可识别的 BattleTag/区域；主切换列表（状态窗口下拉与托盘子菜单）**只列出已保存凭据快照的账号**，不把 `SavedAccountNames` 中未保存凭据的邮箱混入列表。`Client.SavedAccountNames` 仅用于卡片只读“战网当前”提示和保存弹窗的候选邮箱列表（支持手动输入完整邮箱）。凭据槽位始终按用户确认的邮箱哈希定位，昵称标签选错只影响显示不影响凭据归属。
  - 删除已保存账号快照（2026-12-30 用户确认）：状态窗口账号卡片提供“删除所选”（`AccountDeleteButton`，二次确认走 `showModalBox`）。只删除本程序 `state/accounts/<profileId>.dat`（`profileId` 严格校验 16 位小写 hex）并移除 `accounts.json` 对应索引项；**绝不读取、写入或删除注册表 `UnifiedAuth` 任何值（连 `contains` 都不调用）**，不退出战网当前登录，不改 `Battle.net.config`（`SavedAccountNames` 原样保留）、不写配置备份、不动 Cookie、语言保护或托盘图标颜色。删除后切换其他账号时不得被切走自动刷新重新收录。日志事件 `account_delete_finished` 仅记 `profile_id`（合法 16 hex 时）、`result_code`、`ok`。
  - BattleTag 只读来源：允许用 Windows 10+ 系统自带 `winsqlite3.dll`（`LoadLibraryExW` + `LOAD_LIBRARY_SEARCH_SYSTEM32`）以 `SQLITE_OPEN_READONLY` 打开 `%LOCALAPPDATA%\Battle.net\CachedData.db`，**只查询 `login_cache` 表的 `account_id_lo`、`battle_tag`、`environment` 三列**（不读其他表、不写库、不改文件内容/时间戳）；并按 `<hex(lo)>.config` 与 `Account/<lo>/account.db` 修改时间做唯一最近活跃推断用于预填，弹窗由用户核对确认。活跃推断昵称只在该邮箱自身 `UnifiedAuth` 槽位仍存在（仅 `contains` 类型/大小查询，不读字节）时才与 `primaryLogin` 配对或预填，避免登录失败删槽后把别的账号昵称拼到旧邮箱旁。绝不读取/解密 `EncryptionKey`、`account.db` 或 `UnifiedAuth` 内容。
  - 快照存放于 EXE 所在目录 `state/accounts/`：`<profileId>.dat` 外层用当前用户 DPAPI 信封（`CRYPTPROTECT_UI_FORBIDDEN`）加密保存完整登录名、昵称标签与对应的 `UnifiedAuth` 密文槽位；`accounts.json` 明文索引只存 `profileId`（登录名哈希前缀）、用户备注、值名、`has_snapshot` 和更新时间（**不存完整邮箱明文**），UI 从解密快照的内存视图获取完整邮箱；`Battle.net.config` 备份放 `backups/`。
  - 日志只记录 `profile_id`、结果码、计数等脱敏字段，不记录完整邮箱、备注原文、令牌字节、Cookie 或配置备份内容。
- 状态窗口为 WinUI 3 `Window`（`ui/MainWindow.xaml`），窗口更新通过 UI 线程 `DispatcherTimer` 读取 `Controller::snapshot()`，Controller 工作线程不得直接操作 XAML 控件。
- WinUI 弹窗与 Win32 模态循环安全约束（2026-12-30 两次实机 dump 取证后确立，详见 `docs/13-account-switching.md` 第 7 节）：
  - 所有 Win32 `MessageBox` 必须走 `UiSession::showModalBox`（维护 `modalLoopDepth_`），不得在模态循环未退出时再嵌套弹出 `MessageBox`；`modalLoopDepth_ > 0` 时 `timer_.Tick` 不做 XAML 重绘，托盘 `requestExit()` 通过 `pendingExit_` 延迟到模态循环退出后的 `tick()` 执行。`ContentDialog.PrimaryButtonClick` 内不弹 `MessageBox` 也不销毁窗口控件，失败提示存 `pendingCaptureError_` 由对话框完全关闭后的定时器统一弹出。
  - `AccountComboBox` 在 `IsDropDownOpen()` 时不改 `Items`；**`AccountComboBox.Items` 只存纯字符串数据项（`hstring`），不要存 `ComboBoxItem` UIElement 再原地改 `Content`/`Tag`**（原地改已选中 `ContentControl.Content` 会导致选择框视觉空白而 UIA 仍报告有选中项）；`selectedAccountId()` 通过当前快照 `accountListLabel` 反查 `id`。产品行只在产品结构或主题变化时重建容器，日常状态/刷新变化原地更新单元格属性，不得每次清空 `Children` 拆毁带 ToolTip/悬停状态的行（防止 `0x80070490 Element not found` 经 XAML 委托抛成 `0xc000027b`）。
  - **界面布局与视觉验收规则（2026-12-30 卡片反馈文字叠字教训）**：卡片子网格任何控件所在的 `Grid.Row`/`Grid.Column` 不得与别的 `RowSpan`/`ColumnSpan` 面板占用同一格（如 `AccountFeedbackText` 必须独占第 2 行，不能放在被 `RowSpan="2"` 占用的第 1 行）；凡涉及界面布局、控件增删或文本显示逻辑的改动，**必须对真实渲染窗口截图并实际查看图片效果**（涉及 i18n 或双语共用文本时须同时检查 `zh-CN` 与 `en-US`，截图时避免被其他桌面窗口遮挡并移开光标防止 ToolTip 遮挡），不能只看 UIA `SelectedItem`/`BoundingRectangle` 断言（UIA 无法发现 `ContentPresenter` 未刷新或视觉占位异常），必要时在确保采样区无 ToolTip 遮挡后做屏幕像素级非空断言。
  - 弹窗事件 lambda 不得强引用捕获自身控件或依赖已析构的 `MainWindow*`（用 `winrt::make_weak` 控件弱引用 + `uiAlive_` 存活令牌 + `weak_ptr` 状态对象），`Closed` 只清 `weak_ptr` 锁出的状态；弹窗关闭统一用 `ContentDialog.Hide()`（隐藏主窗口或关闭前先 `closeCaptureDialogSafely()`），严禁在析构里对 `IAsyncOperation` 调 `Cancel()`。正常退出顺序为停定时器→关闭弹窗→`Window.Close()`→`Application.Exit()`，**不再调用 `PostQuitMessage(0)`**。UI 异常兜底捕获只记脱敏事件 `ui_exception_caught`（`handler`、`hresult` 十六进制）。
- 托盘隐藏消息窗口必须是隐藏普通顶层窗口（`WS_EX_TOOLWINDOW`、无 `WS_VISIBLE`、父窗口 `nullptr`），**不要改回 `HWND_MESSAGE`**：WinUI 消息泵不会把 `PostMessage` 投递的托盘回调和菜单命令分发给消息专用窗口（已实测验证）。
- 不要重新开启 NuGet 包自带的 `WindowsAppSdkBootstrapInitialize` / `AutoInitialize` 自动初始化；必须保留 `src/main.cpp` 在 CLI 和单实例之后显式调用 `MddBootstrapInitialize2`（`options=None`），缺少共享 Runtime 时不得自动安装或请求 UAC。
- XAML 构建只用微软官方 MSBuild C++ XAML targets：官方 `ApplicationType=Windows Store` + `AppContainerApplication=false` + `WindowsPackageType=None` + `DesktopCompatible=true` 属性链让官方 VC props 自动导入 `Microsoft.Windows.UI.Xaml.CPP.Targets`。**禁止恢复自写 `ui/NativeXaml.targets` 或任何手写 XAML 挂接/包装 `.cpp` 生成编排**，也不要让程序或构建脚本擅自修改用户的 VS 安装。缺官方 targets 时推荐用户用官方安装器最小闭包方式安装（`setup.exe modify --installPath <VS路径> --add Microsoft.VisualStudio.ComponentGroup.MSIX.Packaging --passive`：catalog 类型为 `Component` 而非 `Workload`，增量约 347 MiB、不带 C# Roslyn/4.8 SDK/ClickOnce）；若用户只接受 GUI「单个组件」手动勾选，则告知 `.NET WinUI 应用开发工具`（`Microsoft.VisualStudio.Component.WindowsAppSdkSupport.CSharp`）可用但会带出大量 C# 子组件（预览总空间约 8 GB）。维护组件清单时注意：GUI「单个组件」页只显示 `isUiGroup` 非真的项，但 `setup.exe modify --add` 走 `TrySelectPackageAsync` 不检查 `isUiGroup`（已用只读 `setup.exe export --add` 实测验证，详见 `docs/12-winui-migration.md` 3.1 节）。
- 状态窗口“产品”和“类型”列使用 `status_text.hpp` 中 `productDisplayNameUi`/`productKindNameUi`：`zh-CN` 为已核对的战网官方 `strings.zhCN` 中文译名，`en-US` 为已核对的战网官方 `strings.default` 英文值（键映射与中文完全同源，见 `docs/12-winui-migration.md` 表格）；不要改回裸 `Retail` 或自造“永久服”“周年纪念服”等括号名，也不要让 JSON（`--scan`/`state.json`）里的 `productDisplayName`/`productKindName` 随 UI 语言漂移。
- 构建目录与产物路径固定：`build/`（唯一 Ninja 主构建目录，禁止混入 Visual Studio 生成器缓存）、`build/app/`（唯一便携运行/分发暂存目录，仅允许列表 7 文件，`StageWinUiApp.cmake` 每次重建该目录，不向 `build/` 根目录复制 EXE/DLL/XBF/PRI）、`build/bin/`（原生测试 EXE）、`build/lib/`（静态库）、`build/payload-build/`（Win32 子构建）、`build/test-output/`（测试隔离输出）。禁止恢复 `build/native/`。测试脚本必须从 `build/app/` 复制到 `build/test-output/` 下运行，不直接在 `build/app/` 内运行 EXE（避免生成 `settings.json`/`logs/`/`state/` 污染干净目录或误删账号快照）。
- `settings.json`、`logs/`、`state/`、`backups/`、`signatures/` 均位于 EXE 所在目录。
- EXE 目录不可写时明确报错，不静默改用 AppData。
- 共享 Windows App SDK Runtime 不复制到应用目录，不自动安装；x86 插件若从资源提取，必须放在 EXE 同目录的受控状态目录并校验哈希。
- 设置包含 schema version，升级迁移前备份；日志脱敏并按大小轮转。
- 单实例运行；退出时卸载钩子、释放会话，不删除用户已安装语言。

## 9. 实施、测试与证据边界

实施顺序遵循 `docs/05-roadmap.md`：

1. 原生 x64 → x86 注入、IPC、双层对象保护和崩溃恢复已完成；
2. Frida、JavaScript 和脚本生成层已移除，C++/WinRT WinUI 3 共享 Runtime 界面已完成，干净发布目录实测约 1.56 MiB；
3. 下一步完成真实自然有效输出、便携目录与缺 Runtime 实机环境验收，以及条件允许时的真实战网验收。

新增代码应保持模块边界、错误隔离和失败关闭；不要因为原型使用固定路径、Python 全局状态或固定 RVA 而把这些做法带入正式实现。当前构建系统为根目录 `CMakeLists.txt`、`payload/CMakeLists.txt`、`ui/BNet-Patcher.WinUI.vcxproj`（由 CMake 自定义目标调用 MSBuild）和统一入口 `scripts/build.ps1`，主构建目录固定为 `build/`、干净便携运行/发布目录固定为 `build/app/`（测试程序 `build/bin/`、测试隔离输出 `build/test-output/`）；命令与证据边界见 `docs/11-native-engine-migration.md` 和 `docs/12-winui-migration.md`。

必须区分以下证据：

- 原生 Detours 已在真实 Agent 早期解析中保护 Retail 与 Titan；Titan 固定 10 语言全部 `mask=3`，Retail 保留自身 11 语言。早期对象层通过不等于真实战网 UI、NGDP 或自然有效输出验收通过。
- `ProductConfiguration +0x2DC` 可能是无独立 display 的备用对象而非空 vector，必须按 `docs/11-native-engine-migration.md` 验证完整备用形态，不能忽略非法布局。
- Retail/Classic 的多产品测试只验证了从人为截断的临时输出恢复各自 supported 集合及掩码；它不是实际 CN 区域合并或真实战网会话验收。
- 已安装语言不会被支持全集自动补回目前是更新验证的静态结论，不能替代真实取消、移除和重装测试。

以下事项需要正常用户操作、未来样本或大量下载，应继续暂缓，不得擅自启动游戏、触发大下载或宣称已经验收：

- 真实 CN 战网 UI 三字段、语言安装/选择及晚附加 NGDP 更新；
- 用户主动取消、移除和重新安装语言；
- 多个真实 CN 产品同时端到端保护；
- 至少一个真实新高版本游戏的完整补丁验收；
- 未来 Agent 版本的样本分析和签名迁移。

隔离研究结束后应关闭临时 Agent、释放会话，并核对官方 Product Config、`.build.info` 和其他承诺不变的文件未发生意外变化。不得为了让测试通过而保留后台研究进程或修改用户真实安装状态。

## 10. 仓库维护

- 保留现有 `.git`、`LICENSE` 和用户已有文件；不熟悉的变更先调查，不直接覆盖或删除。
- 早期 Python/Frida 研究原型（原 `prototype/`）已于 2026-12-31 移除；不得恢复其启动脚本、Frida/vendored Python 环境、JavaScript 钩子或固定本机路径。
- 修改产品策略、版本适配、生命周期或验收结论时，同步更新对应设计文档，避免新旧结论并存。
- 不把研究上的“隔离测试通过”写成“端到端验收通过”，也不在真实高版本补丁测试完成前移除发布限制。
- **PowerShell 脚本双宿主兼容、pwsh 默认**：所有 `scripts/*.ps1` 默认面向 `pwsh`（PowerShell 7+）运行（文档示例与派生子 PowerShell 进程均优先 `pwsh`），同时必须能在 Windows PowerShell 5.1（`powershell.exe`）下完整运行。禁止在脚本中使用 PS 7 专属语法（三元 `?:`、`??` 等）或 PS 5.1 不支持的参数/枚举（如 `Set-Content -Encoding utf8NoBOM`）；写无 BOM UTF-8 统一用 `[System.IO.File]::WriteAllText($path, $text, [System.Text.UTF8Encoding]::new($false))` 保证两宿主字节一致。
- **文本格式遵循 `.editorconfig`**：全仓文本统一 LF、末尾换行、去行尾空白、空格缩进（`indent_size = 4` / `tab_width = 4`）；编码仅 `scripts/*.ps1` 使用 `utf-8-bom`（确保 Windows PowerShell 5.1 正确解析 UTF-8 脚本），其余所有文件一律 `utf-8` 无 BOM。新建或修改文件后保持 `.editorconfig` 各 section 键名字母序及规则不变。
- **构建与脚本输出固定英文、不做 i18n**：`scripts/*.ps1`（特别是 `build.ps1`、`install-build-deps.ps1`、`build-deps-common.ps1`，以及 `test-cli.ps1`/`smoke-*.ps1`）的所有运行时输出、`throw` 消息、`Read-Host` 提示与注释帮助一律使用硬编码英文（脚本字符串本身保持纯 ASCII，不随系统语言或界面 `ui_language` 改变，也不接入 `src/i18n`）；`CMakeLists.txt` 与 `cmake/*.cmake` 的 `message()`/`FATAL_ERROR` 输出同样固定英文。`--scan` 与 `--verify-agent` 的 CLI 标准输出/错误文本也保持英文。安装计划列表打印规范组件 ID（ASCII），不打印随 VS 目录语言变化的本地化标题。
- **编译依赖检查共享、构建只提醒不安装**：构建依赖检测、VS 实例发现与闭包计算统一放在 `scripts/build-deps-common.ps1`，由 `scripts/install-build-deps.ps1` 和 `scripts/build.ps1` 共同 dot-source 使用，不得在两脚本中各维护一份检测条件。`build.ps1` 在导入 `vcvars` 和运行 CMake/MSBuild 前做完整依赖检查；缺少依赖时列出缺失明细并提醒用户运行 `install-build-deps.ps1`（默认 `pwsh`，同时给出 `powershell.exe` 5.1 命令），绝不自行调用安装器或修改 VS 安装。`build.ps1` 失败时用 `throw` 而非 `exit`，避免交互式 `& .\scripts\build.ps1` 直接关闭用户的 PowerShell 会话。`install-build-deps.ps1` 仅在用户确认执行安装且非 `-DryRun` 时，若当前进程未提升则由 `build-deps-common.ps1` 的 `Invoke-SetupProcess -Elevate` 通过 `runas` 自动请求 UAC 提权运行官方安装器（只提权安装器进程，保留原终端交互与输出；依赖已满足、`-DryRun`、取消安装或 `build.ps1` 均不提权不弹 UAC）；UAC 取消/拒绝返回 `1223` 并明确提示后直接退出，不轮询也不列出无关历史安装日志。
- **单一职责提交**：一个 commit 只能做一件事，不把不相干的修改放进同一个 commit；规则变更、脚本新增、引擎/界面/文档等不同主题的改动必须拆成各自独立的 commit（与某改动直接配套且不可分割的测试与文档属于同一件事，纯无关改动必须分开）。
- **提交 Sign-off**：自 2026-12-24 本条规则生效起，所有新 commit 必须包含 `Signed-off-by` 尾注（统一使用 `git commit --signoff` / `-s` 生成，并核对尾部签名行存在）；不回改或重写此前无 sign-off 的历史 commit。
