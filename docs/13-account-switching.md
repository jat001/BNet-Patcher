# 战网账号切换：设计、实现与验收边界

状态：2026-12-29 经用户确认加入并修订边界基线（见 `06-decisions.md` L 节与 `AGENTS.md` §2、§8），随后按用户反馈调整为：**界面显示完整邮箱（不脱敏）与 BattleTag、主切换列表只列已保存凭据的账号、保存弹窗默认归属战网当前登录账号 `primaryLogin`**；2026-12-30 依据实机 `BLZBNTBGS80000023` 失败复盘加入**国服与国际服登录环境路由（`Services` 三键）同步切换**，同日按用户要求加入**删除已保存账号凭据快照**（仅删本地快照与索引，不动注册表令牌或战网当前登录，并禁止切走自动刷新重建已删除/未收录账号快照）。核心服务、Controller 集成、状态窗口账号卡片与托盘子菜单已实现；离线单元测试（含临时库真实 `winsqlite3` 读取与跨服往返模拟）、全套 CTest 与双宿主真实 WinUI UIA 冒烟通过。**真实战网多账号（含国服 ↔ 国际服）往返免密切换尚未在用户实机登录流程中验收**（见第 6 节）。

## 1. 本机与二进制实测事实（只读证据）

调查时未读取任何令牌明文、Cookie 内容或密码，未在日志或测试产物中写出完整邮箱（匹配与断言均在进程内存完成，只输出布尔/长度结果）。样本为本机 Battle.net `18141`（`Battle.net.18141\battle.net.dll`）。

1. **密码**：Windows 凭据管理器（`CredEnumerateW`）中没有任何 Battle.net/Blizzard 凭据项；战网不在本地存明文密码。本功能完全不接触密码，也不拦截任何网络或认证响应。
2. **客户端配置** `%APPDATA%\Battle.net\Battle.net.config`：
   - UTF-8 无 BOM JSON（字符串值为主）；实测 `Client.SavedAccountNames` 为逗号分隔登录邮箱字符串（无空格），`Client.AutoLogin` 为字符串 `"true"`。
   - `Client.SavedAccountNames` **只是战网登录窗口“记住的登录邮箱”列表**，不代表本程序保存了凭据。这就是用户在尚未点击“保存当前账号”时看到列表里出现两个邮箱的原因（那两个邮箱来自战网自身配置，分别形如 `ja…@qq.com`、`su…@vip.qq.com`）。
3. **免密登录令牌槽位** `HKCU\SOFTWARE\Blizzard Entertainment\Battle.net\UnifiedAuth`：
   - 每个值是 `REG_BINARY`（类型 3），实测长度 262 字节，前 4 字节 `01 00 00 00` 加 DPAPI provider GUID 前缀 `d08c9ddf...`，即标准 DPAPI `CryptProtectData` 密文 blob。
   - **值名算法已实证**：`Qt5 qHash(QString)`（MurmurHash2-32，`seed=0`、`m=0x5bd1e995`、`r=24`）作用于登录邮箱规范化（trim + 小写）后的 UTF-8 字节，格式化为 8 位大写 hex。本机 `Client.SavedAccountNames[0]` 按此算法计算出的值名与注册表 `UnifiedAuth` 下唯一非默认值名 `BE973AAD` **完全一致**。
   - 静态代码证据：`battle.net.dll` 中 `Software\Blizzard Entertainment\Battle.net\UnifiedAuth` 被三个相邻注册表令牌函数（保存 `0x102660b3`、读取 `0x10266360`、删除 `0x10266636` 引用）使用，对应 `"Failed to save/read/delete token from registry"`；`BattleNetLogin::DeleteToken()`（`0x102baf80`）内部调用该删除函数（`0x102665e0`）。
   - 字符串日志证实：`BattleNetLogin::Logout()`、`LoginController::onAutoLoginChanged(false)`、登录失败（`OnLoginFailed`）和区域切换都会调用 `DeleteToken()` 清除对应缓存令牌。原生战网点“登出”切号会删掉原账号槽位，这正是切回旧账号总要重新输密码的原因。
   - **2026-12-30 实机证实（跨服误登录会触发删槽）**：在 KR 登录环境下切到国服账号 `jat001@…` 时，战网在 KR 门户报 `BLZBNTBGS80000023 (49) 登录时效已过期`，随后战网自身逻辑**删除了注册表里国服账号的 `BE973AAD` 槽位**（事后只读大小查询 `UnifiedAuth` 仅剩另一账号的 `A1E34DC3` 262 字节槽位，而本机快照 `bcc5080426fc7c58.dat` 内保存的 `BE973AAD` 262 字节密文仍完好）。本程序从不删除 `UnifiedAuth` 任何值。
4. **BattleTag 与区域缓存（可用于展示昵称）**：
   - `%LOCALAPPDATA%\Battle.net\CachedData.db` 是**未加密 SQLite**（表 `login_cache` 含 `name, environment, battle_tag, account_id_hi, account_id_lo, connected_environments`）。实测：
     - `battle_tag` 列是真实 BattleTag（本机 11 行均形如 `Jat#数字`，前缀均为 `Jat`，数字后缀不同），`environment` 为 `cn.actual.battlenet.com.cn`（8 行）或 `kr.actual.battle.net`（3 行）。
     - `name` 列是 15–16 位无 `@` 的十六进制串（11 行互不相同），**与 `SavedAccountNames` 邮箱及其常见哈希/本地部分均不匹配**，不能用来直接映射邮箱。
     - `login_cache` 的 `account_id_lo` 与 `%LOCALAPPDATA%\Battle.net\Account\<lo>` 目录名及 `%APPDATA%\Battle.net\<hex>.config` 文件名的对应关系已验证：`<hex>` 是 `account_id_lo` 的**无补零小写十六进制**（如 `184410799` → `afde2af.config`），11 个 `.config` 文件名集合与 11 个 `account_id_lo` 的 hex 集合完全相等。
     - **如何关联当前活跃账号**：战网正常退出写配置时，当前活跃账号的 `<hex(lo)>.config` 与 `Battle.net.config` 修改时间仅相差 **1.1 毫秒**（实测第二名相差约 4.6 小时；次近 `account.db` 在 33 秒前）。因此用“与全局最新文件修改时间差 ≤ 5 秒”的窗口取唯一候选 `account_id_lo`，可在本机唯一确定当前/最近活跃账号及其 BattleTag。若窗口内有多个候选（如刚连续切换过两个账号）则判定为**歧义、不推断昵称**。
     - 使用 **Windows 10+ 系统自带 `winsqlite3.dll`**（`LoadLibraryExW` + `LOAD_LIBRARY_SEARCH_SYSTEM32`）以 `SQLITE_OPEN_READONLY`（`0x1`）+ `sqlite3_busy_timeout(300)` 读取 `CachedData.db`，只执行 `SELECT account_id_lo, battle_tag, environment FROM login_cache`（最多 2000 行）。Python ctypes 实测与 C++ 实测均确认：打开后数据库文件**内容与修改时间不变**，目录下**不会新增 `-wal`/`-shm` 文件**。不捆绑第三方 SQLite 库，不增加发布文件或导入依赖（运行时动态加载）。
   - **凭据槽位与昵称标签的解耦原则**：读取/恢复哪个 `UnifiedAuth` 槽位，永远只取决于用户在弹窗确认的**完整邮箱的哈希值名**（严格校验 `hash8(email)`）。BattleTag 只是显示标签：预填来自“推断当前活跃账号 + `login_cache`”，弹窗提示用户与战网左上角核对并允许直接修改或下拉选择；即使昵称标签填错也只影响界面显示文字，绝不会导致读取或写入别的账号的令牌。**注意**：昵称标签虽不决定读哪个令牌槽位，但若错绑了别的账号的 `accountLo` 并被用来推导登录环境，可能影响路由——因此路由环境**优先记录快照收录时的实际登录环境 `login_environment`**（见下条），不单独依赖昵称。

5. **国服战网与国际服战网的登录环境路由（`Battle.net.config` `Services` 节）——互切关键**：
   - 战网国服与国际服（KR/US/EU 等）**共用同一套客户端安装**（本机同为 `C:\Program Files (x86)\Battle.net\Battle.net.exe`、版本 `2.54.2.18141`），同一个 `login_cache` 同时存有国服（`environment = cn.actual.battlenet.com.cn`）和国际服（`kr.actual.battle.net`）的 `account_id_lo` 记录；客户端连哪个登录环境由 `Battle.net.config` 中顶层产品配置段（本机为 `5a61123b37cafce1`，内含 `Path = C:\Program Files (x86)\Battle.net`）下的 **`Services` 对象**决定。
   - **实测证据（本程序 `backups/` 中 6 份切换前自动备份 + 当前配置全量 JSON diff）**：国服模式备份与 KR 模式配置相比，**整个文件只有三个字段不同**（其余含 `Games`、`Client.Language`、`LoginSettings` 完全一致）：

     | `Services` 键 | 国服模式实测值 | 国际服（KR）实测值 |
     |---|---|---|
     | `LastLoginAddress`（登录环境地址，与 `login_cache.environment` 一致） | `cn.actual.battlenet.com.cn` | `kr.actual.battle.net` |
     | `LastLoginRegion`（登录区域码） | `CN` | `KR` |
     | `LastLoginTassadar`（认证网关地址） | `account.battlenet.com.cn` | `account.battle.net` |
     两种模式下 `Client.Language` 均为 `"zhCN"`，`Client.LoginSettings` 均为 `{"AllowedRegions": "", "AllowedLocales": ""}`。截图中右侧繁体中文 `登入或註冊` 是 KR 门户返回的登录网页语言，并非由上述三个键之外的 `Language` 字段控制；因此切换时**只写这三个 `Services` 路由键**，不碰 `AllowedRegions`/`AllowedLocales`/`Language`。
6. **排除项（本功能一律不碰）**：
   - `HKCU\...\Battle.net\Launch Options\<Game>\WEB_TOKEN`、`ACCOUNT`、`ACCOUNT_STATE`：游戏启动参数/短期令牌，绝不读写。
   - `%LOCALAPPDATA%\Battle.net\Account\<lo>\account.db`：AES-256 加密数据库（密钥在 `EncryptionKey\CacheDatabase` DPAPI 值中），只读其文件修改时间用于活跃度参考，**从不打开或解密内容**；绝不碰 `EncryptionKey`。
   - `%LOCALAPPDATA%\Battle.net\Logs\` 认证/客户端日志：本功能**不读取日志文件内容**。
   - `UnifiedAuth` 中可能被 cross-launch URI 机制写入的一次性值（`Launch Options\URI_TOKEN`）：只按目标账号邮箱哈希定位槽位，从不枚举读取全部值，也不改 `URI_TOKEN`。

## 2. 模块、接口与文件布局

### 模块边界

- `src/accounts.hpp` / `src/accounts.cpp`（编入 `bnp_core`）：纯 C++23 + Win32 核心逻辑。
  - `AccountTokenVault` 抽象：生产实现 `RegistryTokenVault` 只打开 `HKEY_CURRENT_USER\SOFTWARE\Blizzard Entertainment\Battle.net\UnifiedAuth`。
    - 日常列表查询只调 `contains(valueName)`，内部用 `RegQueryValueExW` 以 `lpData=nullptr` **只查询类型与大小，不读取值字节**（要求 `REG_BINARY` 且 `1..8192` 字节）。
    - 只有“保存凭据”或“切走自动刷新”时才对**属于该账号邮箱哈希的值名**调用 `read`；从不读取其他账号或无关值名的数据。写入只写快照内通过值名白名单校验的槽位，从不删除注册表其他值。
  - `AccountProcessHooks`、`AccountPaths` 与 `queryBattleTags` 回调全部可注入：单元测试使用内存 `FakeTokenVault`、假 `BattleTagRecord` 列表、临时目录和 mock 进程钩子，**绝不触碰真实注册表或真实战网文件**；另有专门测试用 `winsqlite3` 在临时目录自建 SQLite 库，验证默认 `winsqlite3.dll` 读取器本身。
- `src/controller.*`：
  - `requestAccountSwitch(accountId)`：UI 线程调用立即返回；在 `accountRequestMutex_` 内设去重 pending 与 `accountSwitchBusy_` 标志，通过 `rescan_` 唤醒 `run()` 循环，在 Controller 工作线程执行 `switchAccount`。执行前先 `session.stop()` 卸载当前 Agent 钩子，完成后触发重扫并自动适配新 Agent。
  - `captureAccountByLogin` / `capturePrimaryAccount`：同步毫秒级操作（不关闭战网、不等进程），通过 `accountOpMutex_` 与切换互斥，执行后立即用完整 `queryAccountState` 刷新 `snapshot_.accounts`（保留操作结果状态文本）。`run()` 每次循环在空闲时用 `queryAccountState` 结果合并状态文本后完整替换 `snapshot_.accounts`（避免只刷 `.accounts` 向量导致 `primaryLogin`/`availableBattleTags` 不刷新）；启动循环前先初始化一次。
  - `deleteAccountSnapshot(accountId)`：同步操作（仅本地文件删除与索引原子更新，毫秒级），与切换/收录共用 `accountOpMutex_` 并在前后检查 `accountSwitchBusy_`（切换中返回 `account_switch_busy` 拒绝删除），完成后立即用 `queryAccountState` 刷新 `snapshot_.accounts` 并保留结果文本与着色（`deleted`→`success`、`snapshot_not_found`→`warning`、其余失败→`error`），写日志事件 `account_delete_finished`（`profile_id` 仅在严格匹配 16 位小写 hex 时附带）。
  - `suggestBattleTag(loginName)`：只读查询建议昵称（已有快照优先，其次唯一活跃推断），供弹窗预填。
  - `AppSnapshot.overall` 与托盘图标颜色**完全不受账号切换或收录成败影响**。

### 文件位置与内容（均在 EXE 所在目录下）

1. `state/accounts/<profileId>.dat`（DPAPI 外层信封加密的二进制文件）：
   - `profileId` = `sha256(canonicalLogin)` 的前 16 位小写 hex（文件名不含邮箱，且读取前严格校验 `^[0-9a-f]{16}$` 防路径穿越）。
   - 外层用当前 Windows 用户 `CryptProtectData`（`CRYPTPROTECT_UI_FORBIDDEN`，固定应用域 entropy `BNet-Patcher.AccountContainer.v1`）加密 JSON 包装。
   - 包装内 JSON 含 `schema_version=1`（新增可选字段不 bump 版本，向后兼容）、`login_name`（完整登录邮箱）、`login_hash`（`sha256(canonicalLogin)`）、`battle_tag`（昵称标签，可空）、`region`（显示用区域如 `CN`/`KR`，可空）、**`login_environment`（该令牌所属的登录环境地址，即收录时 `login_cache` 绑定环境或当时 `Services.LastLoginAddress`，如 `cn.actual.battlenet.com.cn` / `kr.actual.battle.net`，旧快照可缺省）**、**`login_tassadar`（匹配的 `Services.LastLoginTassadar` 地址）**、`account_lo`（关联的 `account_id_lo`，未绑定时为 `0`）、`captured_at`、`values`（`[{name, data_b64}]`）。读取 `login_environment`/`login_tassadar` 时只接受合法小写主机名（`[a-z0-9.-]`、4–64 字符、含点且 `accountRegionFromEnvironment` 可识别），非法字符串清空处理。
   - **重要区分**：外层 `CryptUnprotectData` 只解开我们自己的 JSON 包装（为保护文件中的完整邮箱）；`UnifiedAuth` 的 blob 只是被 base64 编解码的原样字节，**从不解密其内容**，注册表写回的字节与战网原 blob 逐字节相同。
2. `state/accounts/accounts.json`（明文索引，**不含完整邮箱、不含令牌字节**）：
   - `{ "schema_version": 1, "profiles": [{ id, alias, has_snapshot, updated_at, value_names }] }`。
   - 只有从 `<profileId>.dat` 成功解密并通过完整性校验的档案，才会进入 UI 的 `AppSnapshot.accounts` 列表（能自动跳过磁盘上缺失或损坏的快照）。
   - 界面显示完整邮箱（用户明确要求不脱敏）：`queryAccountState` 从解密的 `.dat` 内存结果组装 `AccountItemStatus.login`，只在进程内存与本机界面呈现；`accounts.json` 本身不写完整邮箱。
   - 昵称展示：若快照绑定了 `account_lo` 且 `login_cache` 中存在该 ID，则用 `login_cache` 里的最新 `battle_tag` 与区域实时刷新显示（用户改昵称后自动反映）；未绑定时显示 `.dat` 中保存的 `battle_tag` 文字（如手动填写的自定义标签）。
3. `backups/Battle.net.config.<UTC时间>.<profileId前8位>.bak`：
   - 切换前 `Battle.net.config` 原字节备份（只含客户端配置，与战网自身配置文件同级，不含密码/令牌/Cookie），写后读回逐字节比对一致才继续。

## 3. 流程与失败关闭

### 3.1 收录当前账号凭据（手动确认归属）

- 不后台静默猜测凭据归属。窗口“保存当前账号”弹出 `ContentDialog`：
  - **归属邮箱框**（可编辑 `ComboBox`，`AccountCaptureDialogCombo`）：下拉列出 `Client.SavedAccountNames`（战网已记住的完整邮箱）以及已保存档案中不在该列表的完整邮箱；也可直接键入完整邮箱。**初始值始终默认 `primaryLogin`（即 `SavedAccountNames[0]`，与主卡片只读“战网当前”和托盘“保存当前账号…”一致）**；只有 `primaryLogin` 为空时才回退到第一个候选邮箱。**不取主切换下拉框当前选中的已保存目标账号**（2026-12-30 修正：该弹窗标题与语义都是“保存当前账号”，此前优先取切换下拉框选中项导致战网已切到新账号 `B` 时下拉里还开着旧保存账号 `A`、弹窗却默认填 `A` 的不一致）。
  - **BattleTag 框**（可编辑 `ComboBox`，`AccountCaptureTagCombo`）：标签为“BattleTag：”，下拉列出本机 `login_cache` 中的全部 BattleTag 候选，也可手动输入。初始默认当前登录邮箱且 `primaryBattleTag` 非空时，直接预填主卡片“战网当前”所示的 `primaryBattleTag` / `primaryRegion`（保证卡片显示与弹窗默认值逐项一致）；无 `primaryBattleTag` 或后续切换邮箱下拉项时来自 `suggestBattleTagForLogin`：该邮箱已有保存昵称则优先用已有昵称，否则若有唯一活跃账号推断则预填推断的 BattleTag 与区域提示（`AccountCaptureTagHint`），两者都没有则留空。活跃推断分支额外要求该邮箱自身 `UnifiedAuth` 槽位仍存在（`contains` 只查大小），避免把别的登录中账号的昵称预填给一个已掉线的残留默认邮箱。
  - **预填写入时机（2026-12-30 修复）**：WinUI 3 可编辑 `ComboBox` 在模板加载/进入可视树时会用 `SelectedItem`（默认 `nullptr`）同步内部 `TextBox.Text`，因此在 `dialog.ShowAsync()` 之前单独给 `.Text` 赋的预填值会在弹窗打开时被清成空白，只有手动下拉选一项才出现。现改为在 `ContentDialog.Opened`（控件已完成加载）中执行初始预填，并由 `applyTagValue` 同时设置匹配的 `SelectedItem`（若在候选列表中）和 `.Text`；邮箱 `SelectionChanged` 同样走统一的 `applyLoginPrefill`（用 `CaptureDialogGuard` 抑制程序化赋值期间的重入与提示覆盖）。这样弹窗一打开输入框内就已填好 BattleTag，且下拉选择某项后能正确同步 `accountLo`。
  - **备注框**（`TextBox`）：预填该邮箱已有备注，可修改（UTF-8 清洗、去控制字符、最多 48 个 UTF-16 单元）。
  - 点“保存凭据”后调用 `captureAccountByLogin`（`explicitBattleTag=true`）：
    - `accountLo` 绑定规则：若用户点选了下拉项且文本未改动则使用该选项的 `accountLo`（核心仍会校验该 `accountLo` 对应记录与最终 `battleTag` 一致才绑定，不一致自动解绑）；否则传 `0` 让核心在 `login_cache` 中按最终 `battleTag` 精确查找——**恰好 1 条匹配**才自动绑定 `accountLo`（便于以后昵称变化自动刷新）；多条同名或找不到则保持 `accountLo=0`，只把用户填写的文字作为普通标签保存，绝不张冠李戴。
  - 托盘“保存当前账号…”则用原生确认框确认当前 `SavedAccountNames[0]` 完整邮箱并显示推断 BattleTag 供核对，确认后执行 `capturePrimaryAccountSnapshot`（自动附带推断出的 BattleTag 如有）。
- **登录环境归属记录（`login_environment` / `login_tassadar`）**：显式收录时，`login_environment` 优先取已验证绑定 `accountLo` 在 `login_cache` 中的 `environment`（用户确认过 BattleTag 绑定），无绑定时取当前 `Battle.net.config` `Services.LastLoginAddress`；`login_tassadar` 在当前 `Services` 地址与 `login_environment` 相同时原样采用 `Services.LastLoginTassadar`（逐字保留客户端实测值），否则按区域推导（`CN` → `account.battlenet.com.cn`，非 CN 两字母区域 → `account.battle.net`）。切走时静默自动刷新（`explicitBattleTag=false`）若已有 `login_environment` 则**原样保留**不覆盖，防止配置里暂时残留的别的环境地址污染已存令牌的路由归属。
- 核心收录步骤：
  1. 规范化并校验 `loginName`（trim、非空、3–254 字节、不含逗号与控制字符、合法 UTF-8）；非法报 `invalid_account_name`。
  2. 只查该账号的候选槽位值名（`hash8(canonicalLogin)` 及必要时 `hash8(trimmedRaw)`），读取存在的第一个合法 `REG_BINARY` 槽位（`1..8192` 字节）。
  3. 若槽位不存在 → 返回 `account_token_not_found` 并提示“先在战网登录该账号并勾选保持登录”，**不新增列表项、保留原有旧快照不覆盖**。
  4. 写 `<profileId>.dat` 后立即读回解密并比对 `login_hash`、值名与字节完全一致；校验失败删除坏文件并报 `snapshot_verify_failed`。最后原子更新 `accounts.json`（空备注保留原备注）。

### 3.2 一键切换流程

主切换列表只包含已保存快照的账号；没有已保存账号时下拉列表为空、`AccountSwitchButton` 禁用，托盘菜单只显示置灰“（尚未保存账号）”与“保存当前账号…”。避免无凭据盲切把当前账号顶下线后新账号又登不上。

执行顺序（在 Controller 工作线程）：

1. **游戏守卫**：Toolhelp32 枚举进程检查 `wow.exe` / `wowt.exe` / `wowb.exe`；有游戏运行（或进程快照创建失败失败关闭）→ 立即返回 `game_running`，不关闭战网、不改任何文件或注册表。
2. **读取目标快照**：`loadProfileSnapshot` 解密外层包装并校验 `schema_version`、`login_hash`、`accountIdForLogin(login_name)==profileId`、每个 `name` 都是 8 位大写 hex 且**属于该登录名的候选哈希值名集合**（防止跨账号槽位注入）、解码字节 `1..8192`。任一项失败 → `snapshot_missing`。
3. **读取原配置**：读不到或 JSON 解析失败 → 直接中止，零修改。
4. **解析目标登录环境（关闭战网前失败关闭，支持国服 ↔ 国际服互切）**：`resolveSnapshotLoginEnvironment` 按顺序取目标环境地址：
   - 快照 `.dat` 里的 `login_environment`（非空且合法）；
   - 快照绑定的 `account_lo` 在 `login_cache`（`runQueryBattleTags` 只读）里对应记录的 `environment`；
   - 快照 `region` 推导（`CN` → `cn.actual.battlenet.com.cn`；`KR`/`US` 等两字母区域 → `<小写>.actual.battle.net`）。

   目标 `LastLoginRegion` = `accountRegionFromEnvironment(targetEnv)`，`LastLoginTassadar` 取快照 `login_tassadar`（与 `targetEnv` 匹配时）或按区域推导。三者任一为空 → 返回 `target_region_unknown`：**不关闭战网、不改配置/注册表、不删 Cookie、不建备份，零副作用返回**。
5. **关闭战网客户端**：找到所有 `Battle.net.exe` 进程，对其顶层窗口发 `WM_CLOSE` 等最多 10 秒 → 对未退出者再发 `WM_CLOSE` 等 5 秒 → `forceKill`（先 `OpenProcess` 再用 `QueryFullProcessImageNameW` 校验映像文件名确为 `Battle.net.exe` 才 `TerminateProcess`）再等 3 秒。仍退出不了 → `battlenet_close_failed`，未写配置/注册表/未删 Cookie。不主动强杀 Agent（交由战网/Agent 正常生命周期，Controller 已有 PID 变化自动 detach/reattach 逻辑）。
6. **切走时自动刷新原账号（仅限已保存快照的账号）**：原 `SavedAccountNames[0]` 存在且不是目标账号时，**先检查它是否已是本程序已保存的账号**（`accounts.json` 中存在该 `id` 且 `has_snapshot == true`，且 `loadProfileSnapshot` 能成功解密校验磁盘 `<id>.dat`）——只有满足这两个条件才用 `CaptureOptions`（`explicitBattleTag=false`）尽力更新其快照（保留备注、保留已绑定昵称标签、保留已存 `login_environment` 并从 `login_cache` 刷新昵称）；若原账号槽位已不存在则保留旧快照，刷新失败不阻断切换。**若原账号从未被用户收录、或刚被用户删除，则完全跳过自动刷新：不调用 `vault->read` 读取其令牌字节、不新建 `.dat`、不加入 `accounts.json`**（2026-12-30 修复：原实现无条件对 `SavedAccountNames[0]` 调 `captureForLogin`，会把未保存账号静默收录进列表，也会让刚删除的账号在下次切走时复活）。
7. **配置备份**：写 `backups/Battle.net.config.*.bak` 并读回比对原字节一致；失败 → 若战网原本在运行则重启原战网恢复现场，返回 `config_backup_failed`。
8. **写客户端配置**：用 `nlohmann::ordered_json` 保留原结构与键序：
   - `Client.SavedAccountNames` 改为目标 `trim` 后原名置首 + 其余不重复原名逗号连接，`Client.AutoLogin` 设为字符串 `"true"`；
   - 定位拥有 `Services` 的顶层配置段（优先 `Services` 里含 `LastLoginAddress`/`LastLoginRegion`/`LastLoginTassadar` 键的段，其次任何含 `Services` 对象的顶层段；都没有才使用 `5a61123b37cafce1` 段键创建），写入 `Services.LastLoginAddress = targetEnv`、`Services.LastLoginRegion = targetRegion`、`Services.LastLoginTassadar = targetTassadar`；
   - 其余字段（含 `LoginSettings.AllowedRegions`、`AllowedLocales`、`Client.Language`、`Games` 等）原样保留，UTF-8 无 BOM 原子写回。写失败 → 恢复原配置原文并尽量重启原战网，返回 `config_write_failed`。
9. **恢复目标令牌槽位**：把快照内各值通过 `vault->write` 写回 `UnifiedAuth` 对应值名（不删其他值）。任一项失败 → 原子回滚 `Battle.net.config` 为原字节（连同原 `Services` 三键一起回滚）并尽量重启原战网，返回 `registry_write_failed`。
10. **清理公共网页会话缓存**：仅删除 `%LOCALAPPDATA%\Battle.net\BrowserCaches\common\Network\` 下白名单 `Cookies`、`Cookies-journal`、`Cookies-wal`、`Cookies-shm`（国服 `.battlenet.com.cn` 与国际服 `.battle.net` 的公共会话 Cookie 一并清除，避免旧区域门户会话抢占；检查属性，跳过目录和重解析点/符号链接，**从不读取内容、从不备份**；不动 `BrowserCaches\<lo>` 按账号目录与 `LocalPrefs.json`）。个别文件删除失败返回 `switched_cookie_warning` 警告提示，不回滚已完成的切换。
11. **启动战网与提示**：解析 `Battle.net.exe` 路径并启动。成功提示带上目标账号与环境标签（如 `（国服环境）` 或 `（国际服 KR 环境）`）；启动失败返回 `battlenet_launch_failed` 提示手动启动。成功后 Controller 立即重新扫描 Agent 并自动重新附加语言保护。

### 3.3 切换后预期与限制

- 正常情况：战网重启后 `SavedAccountNames[0]` 与 `m_lastEmailUsed` 指向目标账号，`UnifiedAuth` 中已恢复其 DPAPI 槽位，战网走缓存令牌登录（`LoginUsedCachedToken`）免密进入。
- 令牌失效回退：若服务器端令牌过期、用户改密/改 MFA、曾在别处登出导致令牌被吊销或公共网页会话清理未完成，战网会按自身逻辑在 `OnLoginFailed` 后删除失效槽位并停在登录窗口要求手动验证。程序**不做自动重试循环**，只提示用户如需长期免密切换，可在下次手动登录并勾选“保持登录”后重新点击“保存当前账号”更新该账号快照。

### 3.4 删除已保存账号快照（2026-12-30 新增）

- **入口**：状态窗口账号卡片下拉框选中目标已保存账号后点击“删除所选”（`AccountDeleteButton`）。托盘右键“切换战网账号”子菜单维持原有范围（账号项 + “保存当前账号…”），不在托盘提供删除。
- **二次确认与模态安全**：点击后先收起 `AccountComboBox` 下拉，再通过 `UiSession::showModalBox` 弹出 `MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2` 确认框（默认焦点在“否”，显示待删账号的邮箱/BattleTag/备注标签，并说明“仅删除本工具保存的快照，不影响战网当前登录”）。确认框走模态计数保护，开着期间定时器不重绘、托盘退出延迟到模态循环退出后执行；选“否”直接返回且零改动。
- **核心删除步骤（`bnp::deleteAccountSnapshot`）**：
  1. 严格校验 `accountId` 匹配 `^[0-9a-f]{16}$`（防路径穿越），非法直接返回 `invalid_account_id`、不触碰任何文件。
  2. 读取 `accounts.json`：若索引文件存在但 JSON 损坏/格式非法（`loadIndex` 返回 `false`），返回 `account_index_invalid` **失败关闭、不删 `.dat`**。
  3. 查找索引项与磁盘 `<id>.dat`（`state/accounts/<16 hex>.dat`）：两者都不存在返回 `snapshot_not_found`（`ok=false`，幂等无副作用，界面将其按 warning 提示并刷新列表）。
     - **删除前先从快照预读显示标签**：若索引中存在该条目，先调用 `loadProfileSnapshot` 读取 `loginName` 并结合 `alias` 组装成功提示里的 `accountLabel`（在删文件前读取；曾因先删 `.dat` 再 `loadProfileSnapshot` 导致读不到文件，提示退化成“该账号”占位词，已通过截图发现并修复）。只有当索引里没有该条目（残留孤儿 `.dat`）时才回退使用“该账号”。
  4. 若 `.dat` 存在：调用非递归 `std::filesystem::remove` 删除该单个 `.dat` 并确认磁盘上已不存在；删除失败（文件占用/权限/目录不可写）→ 保留原索引，返回 `snapshot_delete_failed`（列表保持原样可重试）。
  5. 若索引中存在该条目：从 `profiles` 数组移除该条并用 `saveIndex` 原子写回 `accounts.json`（删最后一个账号后保留合法空数组 `{"schema_version":1,"profiles":[]}`，`accounts.json` 不删除）。若 `saveIndex` 写失败，因 `queryAccountState` 本就跳过 `.dat` 读取失败的索引行，UI 列表也不会再显示该账号（自愈），返回 `account_index_write_failed` 说明索引写入异常。
- **明确不触碰的范围**：
  - **完全不调用 `AccountTokenVault` 的任何方法**（不 `read`、不 `write`、连只查大小的 `contains` 都不调用）；绝不删除 `HKCU\...\UnifiedAuth` 的任何值（删除已保存账号 ≠ 登出战网，也不删战网自己的缓存令牌；若该账号正处于战网登录态，战网照常保持登录）。
  - 不读写 `%APPDATA%\Battle.net\Battle.net.config`（`Client.SavedAccountNames` 原样保留，因此只读“战网当前”仍可能显示该邮箱，保存弹窗候选邮箱里也能再选到它，方便日后重新保存）；`AccountPaths.localCookieDir` 下的 Cookie 文件不动。
  - 不写 `backups/` 配置备份、不关闭或启动 `Battle.net.exe`、不动 Agent 会话/语言钩子、`OverallStatus` 与托盘图标颜色不变。
  - 其他账号的 `.dat` 文件字节不变、备注 `alias` 保留。
- **删除后的可恢复性**：删除只移除本工具里的免密切换凭据副本。之后若用户在战网正常登录该账号并勾选“保持登录”，再点“保存当前账号”即可重新收录（全新 `<id>.dat` 与索引项、可填新备注）。
- **并发互斥与日志**：经 `Controller::deleteAccountSnapshot` 执行，切换进行中（`accountSwitchBusy_`）直接返回 `account_switch_busy` 拒绝删除（UI 上 `acc.busy` 时也禁用按钮）；日志只记 `account_delete_finished`（`profile_id` 仅合法 16 hex 时附带、`result_code`、`ok`），不记邮箱、备注或令牌字节。

## 4. 界面与托盘细节

- **状态窗口“战网账号”卡片**（位于操作按钮行下方、产品保护标题上方，圆角卡片）：
  - 左侧“战网账号”标题 + `AccountPrimaryText`（只读 `战网当前：<完整邮箱>（推断 BattleTag）`；无 `SavedAccountNames` 时显示 `战网当前：未检测到`。`primaryBattleTag`/`primaryRegion` 仅在 `primaryLogin` 自身的 `UnifiedAuth` 槽位仍存在（`contains` 查询）时才从最近活跃推断填入，若上次跨服登录失败导致槽位已被战网删除，则只显示邮箱不拼接其他账号的 BattleTag。悬停提示显示同一行完整文本以便查看长邮箱，不附加来源解释）。左栏宽 190 DIP 自动换行，确保完整邮箱与 BattleTag 可读。
  - `AccountComboBox`：**只列出已保存凭据的账号**，`Items` 存**纯字符串（`hstring`）数据项**，字符串为 `accountListLabel`（`accountDisplayLabel` 即 `<完整邮箱> [BattleTag 区域]`，有备注再附 ` - 备注`；若与战网当前默认邮箱一致再标 `（当前）`）。未保存过时为空列表，`PlaceholderText` 为“尚未保存可切换账号”。**不在 `Items` 中放预建的 `ComboBoxItem` UIElement**：早期在 `Items` 中放 `ComboBoxItem` 容器并在删除后原地改 `Content`/`Tag` + 移除尾部容器，会让选择框视觉显示空白而 UIA `SelectionPattern` 仍报告选中项（真实截图实测复现）；改成字符串数据项后由 WinUI 自动管理容器与选择框 `ContentPresenter`，`selectedAccountId()` 通过当前快照 `accountListLabel` 匹配选中字符串反查 `id`，刷新列表时按 `desiredId` 保留选中项（下拉展开时不改 `Items`，等收起后同步），轮询不跳选中项。
  - **卡片内部布局（2026-12-30 视觉截图复核后修正版）**：平铺 **3 行 × 2 列 `Grid`**（`RowSpacing="8" ColumnSpacing="12"`，3 个 `Auto` 行，`Auto` + `*` MinWidth 180 列，无内层包装 Grid）——左栏标题与 `AccountPrimaryText`（宽 190 DIP）在 `Grid.Column="0" Grid.Row="0" Grid.RowSpan="2"`（只占第 0–1 行）垂直居中；`AccountComboBox` 独占 `Grid.Column="1" Grid.Row="0"`（通栏宽横向拉伸）；三个按钮的水平 `StackPanel`（`Spacing="10"`）独占 `Grid.Column="1" Grid.Row="1"`；`AccountFeedbackText` **独占 `Grid.Row="2" Grid.Column="0" Grid.ColumnSpan="2"`（第 2 行）**。（早期版本只定义了 2 行却让反馈文字放在 `Grid.Row="1"`，与左栏 `RowSpan="2"` 和右栏 `RowSpan="2"` 同格叠加，造成严重叠字，已由用户截图反馈并修复。）该结构保证默认、窄宽（780 DIP）与最小窗口（720 DIP）下全部控件互不重叠、不横向溢出，已经真实屏幕截图逐张看图确认。
  - `AccountSwitchButton`（“切换账号”）：仅当选中已保存账号且非 `busy` 时启用，文本在切换中变为“切换中…”。点击弹 `MB_YESNO | MB_DEFBUTTON2` 确认框（显示完整邮箱与 BattleTag）后异步切换。
  - `AccountDeleteButton`（“删除所选”）：有选中项（`selectedItem != nullptr`）且非 `busy` 时启用；点击调用 `confirmDeleteSelectedAccount()`（带 `modalLoopDepth() == 0` 守卫与 `ui_exception_caught` 兜底捕获），走 3.4 节确认与删除流程。成功后立即原地刷新列表（`lastRenderSignature_` 与 `lastAccountListSignature_` 清空后走 `renderSnapshotSafe`）；若删除的是下拉框当前选中项，`desiredId` 失效后按“优先当前登录 `isPrimary`、其次第一个剩余账号”自动改选，列表空了则 `SelectedIndex=-1` 并禁用切换/删除按钮。确认返回后若删除失败（非 `snapshot_not_found`）再顺序弹出一次 `MB_OK` 警告框（此时前一个确认框的模态循环已退出、`modalLoopDepth_` 已归零，不构成嵌套模态）。
  - `AccountCaptureButton`（“保存当前账号”）：非 `busy` 时可用，点击弹出上述三栏 `ContentDialog`（`DefaultContentDialogStyle`）。所有子控件只 `Append` 一次（避免重复 `Append` 同一 XAML 元素抛 `0x800F1000`）。
  - `AccountFeedbackText`：0 已保存账号时显示“尚未保存可切换账号，请登录战网后保存当前账号。”，有已保存账号且无最近操作结果时显示“已保存 N 个可切换账号”（`queryAccountState` 生成；此前 `statusText` 默认固定写死“尚未保存”，导致已有 5 个已保存账号时仍提示尚未保存，已由截图发现并修复）；有收录/切换/删除操作后显示最近操作结果并按 `success`（绿）/ `warning`（琥珀）/ `error`（红）着色（Controller 轮询在 `lastResultKind` 或 `lastResultTime` 非空时保留该结果提示），不进入顶部 `ErrorBanner` 或 `OverallStatus`。**i18n 渲染（2026-12-31）**：`AccountOpResult` 与 `AccountSnapshotState` 除保留当前语言格式化好的 `message`/`statusText`（供测试与兼容读取）外，还携带 `messageId`/`statusTextId`（`StrId`）及 `arg0`/`arg1`；界面统一用 `formatAccountMessage(id, arg0, arg1)` 渲染（跨服切换结果只把原始区域码如 `CN`/`KR` 存进 `arg1`，环境标签在格式化时按当前语言生成），因此切换界面语言后已有账号提示也会立即重译，写入失败回退等 `messageId == StrId::None` 时回退到 `message`/`statusText` 原文。日志仍只记 `code`/`result_code`，绝不记 `message` 或 `statusText`。
- **尺寸**：默认 `1040x790` DIP，最小 `720x560` DIP；最小宽度下账号卡片各列与按钮总宽不横向溢出。
- **托盘右键“切换战网账号”子菜单**：
  - 只列出已保存凭据的账号（格式同 `accountDisplayLabel`，当前默认账号附 `（当前）`）；没有已保存账号时只显示一行置灰“（尚未保存账号）”，底部始终附“保存当前账号…”。`busy` 时全部置灰防重复点击。
  - 命令 ID：`ID_TRAY_ACCOUNT_CAPTURE = 1008`；界面语言菜单 `ID_TRAY_LANG_AUTO/ZHCN/ENUS = 1009/1010/1011`；账号动态项从 `ID_TRAY_ACCOUNT_SWITCH_BASE = 2000` 起（上限 128 个），原菜单 ID `1001–1007` 不变。子菜单 `HMENU` 挂到主菜单后由末尾 `DestroyMenu(menu)` 级联销毁，不二次销毁句柄。菜单仍在隐藏普通顶层窗口接收 `WM_COMMAND`。

## 5. 日志与隐私

- 账号业务事件只记四类：`account_capture_finished`、`account_switch_started`、`account_switch_finished`、`account_delete_finished`（2026-12-30 删除功能新增）；字段仅 `profile_id`（哈希前 16 hex，可空或非法 16 hex 时省略）、`result_code`、`ok`。
- UI 兜底异常防护另记第四类诊断事件 `ui_exception_caught`（2026-12-30 生命周期加固新增）：仅含 `handler`（固定英文处理器名如 `timer_tick`/`capture_primary` 等）与 `hresult`（十六进制错误码字符串，捕获到未知异常时记 `0xFFFFFFFE` 即 `-2` 无符号值），不含异常消息原文或任何账号数据；正常情况下应为 0 条（双宿主稳定性测试已断言为 0 条）。
- 不记录完整邮箱、备注原文、昵称标签（虽然昵称非凭据也不进日志）、界面提示文本、`Battle.net.config` 内容、令牌 base64/字节或 Cookie 内容；`Logger::sanitize` 原有的 `token`/`cookie`/`authorization` 键名与路径脱敏保持启用。
- 明文 `accounts.json` 不含完整邮箱；完整邮箱只在 DPAPI 加密的 `<profileId>.dat` 与本地内存/界面中出现。测试脚本亦遵循同一约束：UIA 断言在测试子进程内存中比对完整邮箱，不打印、不写入结果文件。

## 6. 测试证据与未完成的验收

### 已完成验证

1. **核心离线单测 `bnp_account_tests`（`tests/account_tests.cpp`，注册进 CTest）**：
   - MurmurHash2 固定参考向量、规范化与哈希值名一致性、`accountId` 稳定性、区域码映射、纯函数 `selectUniqueActiveAccount` 窗口选择（空集/窗口内多候选歧义/唯一明确候选）。
   - **列表语义与完整邮箱**：未保存任何快照时 `accounts` 为空（不混入 `SavedAccountNames` 的两个邮箱）、`rememberedLogins` 提供 2 个完整邮箱；收录 A 后 `accounts` 只含 A，`AccountItemStatus.login` 为完整未脱敏邮箱；`queryAccountState` 对令牌库 `read` 调用次数始终为 0（只 `contains`）；`accounts.json` 不含完整邮箱明文而内存视图有完整邮箱；`.dat` 密文不含完整邮箱和原始 token 字节；失败收录不增加列表项。
   - **BattleTag 与推断**：无时间戳证据时不给建议昵称；单候选时间戳占优（第二名 60 秒前）时推断正确并映射区域；两候选均在 5 秒窗口内（歧义）时不推断、不强填昵称；确认昵称后按 `accountLo` 绑定且 `login_cache` 改名后自动刷新显示；同名多账号/跨区同名昵称不绑定 `accountLo` 只保留文字；`accountLo` 与标签不匹配时拒绝绑定；静默重收录保留已存昵称与绑定。
   - **真实 `winsqlite3` 读取器**：测试内用系统 `winsqlite3.dll` 在临时目录建真实 SQLite `CachedData.db`（含 `login_cache` 表与两行数据），让 `deps.queryBattleTags` 留空调用默认生产读取器，正确读出 2 个昵称/区域/`accountLo`，且读前后数据库字节完全一致；`Account/<lo>/account.db` 修改时间参与活跃度推断也通过。
   - 切换回归：游戏运行拒绝、无快照拒绝、A↔B 往返恢复与切走自动刷新、配置顺序与字段保留、备份逐字节一致、白名单 Cookie 只删指定文件且秘密内容不出现在任何状态文件中；备份失败/关闭失败/注册表写失败全部中止或回滚并重启原战网；DPAPI 篡改与跨账号伪造快照全部拒绝。
   - **国服 ↔ 国际服互切回归（2026-12-30 新增）**：
     - `accountEnvironmentForRegion`/`accountTassadarForRegion` 映射（`CN`/`kr`/`US`/非法输入）。
     - 完整 `KR ↔ CN` 跨服往返：初始 CN 环境收录 A，切到 KR 环境收录 B，从 KR 切回 A 时 `Services` 三键变为 `cn.actual.battlenet.com.cn`/`CN`/`account.battlenet.com.cn` 并恢复 A 令牌，同时 Cookie 被清理、`CustomPreservedKey`/`Install` 等无关键保留；再从 CN 切到 B 时 `Services` 切回 `kr.actual.battle.net`/`KR`/`account.battle.net` 并恢复 B 令牌。
     - 静默切走自动刷新保留 `login_environment`：在 `Services` 暂时为 KR 而 `SavedAccountNames[0]` 是 CN 账号 A 的错配状态下切走，A 刷新保存了 `tokenANew` 字节且之后切回 A 仍正确路由到 `cn.actual.battlenet.com.cn`。
     - 旧版快照兼容：`.dat` 无 `login_environment` 字段时，分别按 `accountLo`（`login_cache` 可用）和 `region="CN"`（`login_cache` 为空）正确推导环境三键。
     - `target_region_unknown` 失败关闭零副作用：无 `login_environment`/`region`/`accountLo` 信息的快照切换直接返回 `target_region_unknown`，断言进程关闭/启动钩子零调用、配置字节不变、注册表写次数为 0、Cookie 文件保留、备份目录未创建。
     - `Services` 段定位不硬编码单一键名：段键改名为 `1111222233334444` 后切换只更新该段 `Services`，不额外创建 `5a61123b37cafce1` 段。
     - 昵称防错配：`primaryLogin` 令牌槽位被移除（模拟登录失败被战网删槽）但 mtime 推断活跃账号为另一号时，`queryAccountState.primaryBattleTag`/`primaryRegion` 与 `suggestBattleTagForLogin` 均不配对另一号昵称，且 `vault.read` 调用次数保持为 0；补回槽位后控制组恢复显示。
   - **删除已保存快照与自动刷新收窄回归（2026-12-30 新增，`testDeleteSavedAccount`）**：
     - 删除 A 后仅 A 的 `<id>.dat` 消失，`accounts.json` 只剩 B（无邮箱明文），B 的 `.dat` 字节不变、别名保留；`deleteAccountSnapshot` 本身 `vault.read`/`vault.write`/`vault.contains` 调用次数全为 0，注册表值内容映射逐项不变，`Battle.net.config` 逐字节不变，Cookie 不动、进程钩子零调用、`backups` 不创建；删除后切到 A 返回 `snapshot_missing` 且不重建 `.dat`；重复删除或删从未保存 id 返回 `snapshot_not_found`；空串、`../evil`、大写 hex、15/17 位长度全部返回 `invalid_account_id`。
     - 删除当前战网正在登录的原账号 A（注册表 A 令牌仍在）后切到已保存 B：切换成功，自动刷新**不读取 A 的令牌槽位、不重建 A 的 `.dat`**，列表保持只有 B；对照组验证从未保存的 `SavedAccountNames[0]` 切走时也从不读取其令牌、不自动建快照；而已保存的原账号 A 正常切走仍自动刷新 `tokenANew` 并在切回时恢复（正负对照齐全）。
     - 删到最后一个账号时 `accounts.json` 保留合法空 `profiles: []`，随后重新保存该账号成功且使用新别名；`accounts.json` 损坏为非法 JSON 时删除失败关闭（`account_index_invalid`），磁盘 `.dat` 完好保留；删除成功 `message` 必须包含被删账号真实登录名与别名（不能退化为“该账号”占位词），空闲 `statusText` 在有快照时含“已保存 1 个可切换账号”、删空后含“尚未保存可切换账号”。
2. **全量构建与 CTest**：`pwsh -File scripts/build.ps1` 构建通过，5/5 CTest 全部通过。
3. **真实 WinUI UIA 冒烟（双宿主）**：采用 `12-winui-migration.md` §6.3 的本机 175% DPI 临时副本尺寸换算方法，在 `pwsh` 7 与 `powershell.exe` 5.1 下均完整通过：
   - 原有断言全部通过（6 产品行、6 个 `Header_*`、当时固定的 6 个按钮集合（2026-12-30 加入删除按钮后现行固定为 7 个，见下条）、响应式列宽、单实例、最小尺寸夹紧、干净退出）。
   - 针对本次反馈的真实环境 UIA 断言（在临时副本中运行，完整邮箱仅在内存比对）：未保存时主切换按钮禁用且主列表为空；`AccountPrimaryText` 含完整当前邮箱（无 `***`）且 `PrimaryTagInferred=True`（本机真实用 `winsqlite3` 读到 `Jat#…` 推断昵称）；`AccountCaptureButton` 能打开含 `AccountCaptureDialogCombo`、`AccountCaptureTagCombo`、`AccountCaptureTagHint` 的弹窗，邮箱框 `ValuePattern` 文本等于完整当前邮箱（无 `***`），昵称框预填含 `#` 的 BattleTag（`DialogTagPrefilled=True`）；点击“取消”后弹窗关闭，且 `state\accounts` 目录未被创建。
   - **2026-12-30 预填时机回归（复现并修复“打开弹窗 BattleTag 框空白、选下拉项才填入”）**：用户实机发现打开弹窗时 `tagHint` 已显示“推断参考区域：CN”但 BattleTag 输入框为空。根因即 `.Text` 在 `ShowAsync` 前赋值、被可编辑 `ComboBox` 模板加载清空（此前 UIA 轮询在 150ms 内提前读到尚未被清空的瞬态文本，掩盖了时序竞争）。修复后专门 UIA 测试在 `pwsh` 7 与 `powershell.exe` 5.1 双宿主通过：分别在**干净状态（0 已保存账号）**与**含用户已保存快照的隔离副本**中打开弹窗，**不做任何点击并固定等待 1.5 秒让模板与延迟同步全部稳定后**再读内层 `Edit` 的 `ValuePattern.Value`，两次打开均立即读到 `Jat#5740`；BattleTag 下拉选择 `Jat#51366` 后输入框精确变为该项；切换归属邮箱下拉项后 BattleTag 输入框仍保持非空预填；全程点“取消”关闭后 `state\accounts` 文件 SHA-256 与测试前完全一致，干净环境未创建快照目录。
   - **2026-12-30 默认归属当前账号回归（修复“弹窗默认邮箱不是战网当前账号”）**：用户实机反馈主卡片“战网当前”已是 `sunyuecn@…`（昵称 `Jat#31370`），但保存弹窗默认却是旧保存账号 `jat001@…`（昵称 `Jat#5740`）。原因是 `initialLogin` 曾被主切换下拉框的 `selectedAccountId()` 覆盖。去掉该覆盖、固定默认 `primaryLogin` 并让初始昵称优先取 `primaryBattleTag` 后，在双宿主 UIA 下于隔离副本中复刻该错配条件（`accounts.json` 含旧保存账号快照且主下拉框已有选中项，同时本机真实 `SavedAccountNames[0]` 哈希与旧快照 ID 不同）验证通过：固定 1.5 秒后读弹窗输入框，默认邮箱 SHA-256 前 16 hex 等于 `SavedAccountNames[0]` 的哈希（`emailIsPrimary=True`、`emailNotSavedSwitcher=True`、`emailMatchesCard=True`），预填昵称 `Jat#31370` 与主卡片 `AccountPrimaryText` 完全一致（`tagMatchesCard=True`）；0 保存账号的干净环境同样默认当前账号；点“取消”后 `state\accounts` 哈希零变化。全流程未在测试输出中打印邮箱明文。
   - 过程中通过 UIA 与用户实测共发现并修复了四个真实问题：一是 Controller 循环只刷 `.accounts` 向量漏刷 `primaryLogin` 等新字段导致首启显示“未检测到”；二是弹窗局部控件重复 `Append` 抛 `0x800F1000 Element is already the child of another element`；三是 `ShowAsync` 前给可编辑 `ComboBox.Text` 赋值被模板加载清空导致预填框空白；四是“保存当前账号”弹窗默认邮箱误取切换下拉框选中项而非当前登录 `primaryLogin`。均已修复并复测通过。
   - 测试后无残留测试进程，用户真实 `Battle.net.config` 未被修改；干净便携产物 `build/app/BNet-Patcher.exe` 已更新为最新构建（2026-12-30 起统一只输出到 `build/app/`，不再复制到 `build/` 根目录，也不再使用 `build/native/`）。若用户直接在 `build/app/` 运行并保存过账号快照，重新执行完整构建（`StageWinUiApp.cmake` 会整体重建 `build/app/`）前应先备份 `build/app/` 下的 `state/`、`backups/`、`logs/`、`settings.json` 并在构建后恢复。
   - **2026-12-30 跨服互切回归后的双宿主 UIA 冒烟（当时构建）**：在 `build/test-output` 隔离副本中运行，标准 `smoke-tray.ps1`（DPI 换算版）与账号卡片 UIA 检查在 `pwsh` 7 与 `powershell.exe` 5.1 下均通过：当时 6 固定按钮（现行 7 固定按钮见下条）、响应式列宽、单实例、干净退出；在含用户 2 个已保存快照且当前注册表缺失 `SavedAccountNames[0]` 槽位的真实状态下，主卡片只显示邮箱（无错配括号昵称，`cardTagConsistent=True`），打开保存弹窗默认邮箱与卡片 `primaryLogin` 一致（`emailInCard=True`），昵称预填为该账号自己快照里的 `Jat#5740`，点“取消”后 `state/accounts` 所有文件 SHA-256 与测试前完全一致，全程未打印邮箱明文。
   - **2026-12-30 删除已保存账号首轮双宿主 UIA 测试（首轮构建，在 `build/test-output/delete-test-<host>` 隔离副本运行；当时仅验证核心删除语义与部分按钮矩形，未覆盖反馈文字位置及视觉选中框，后续暴露的问题见下一条）**：复制 7 个干净发布文件与用户 `state/` 快照到隔离目录（以隔离 `settings.json` 设 `protection_enabled=false` 不接管 Agent），在 `pwsh` 7 与 `powershell.exe` 5.1 下均完整通过：
     - **最小宽度布局**：`SetWindowPos` 缩到最小 `720x560 DIP` 后，`AccountSwitchButton`/`AccountDeleteButton`/`AccountCaptureButton` 均在窗口内不越界、互不横向重叠，且与上方 `AccountComboBox` 无垂直重叠（本机 175% DPI 下最右按钮距窗口右缘仍有 194 物理像素余量）。
     - **取消路径**：用独立 STA Runspace 后台调用 `AccountDeleteButton` 的 `InvokePattern.Invoke()`（避免单线程 `Invoke` 与同步 `MessageBox` 互相等待），主线程确认 `#32770` 确认框弹出、主窗口被禁用（`IsWindowEnabled=false`），发送 `IDNO`（7）后 `Invoke` 在 10 秒内正常返回 `'OK'`、模态框关闭、主窗口重新启用、进程存活；隔离目录 `state/accounts` 全部文件 SHA-256 与操作前完全一致（100% 零变化）。
     - **确认路径**：再次调用并发送 `IDYES`（6），确认指定 `profileId` 的 `.dat` 被删除、剩余 `.dat` 数量精确减 1（5→4），**其余所有 `.dat` 文件 SHA-256 逐一不变**，`accounts.json` `profiles` 数量减 1 且不含被删 `id`、不含完整邮箱明文；下拉项去重列表中不再出现被删邮箱且数量等于剩余档案数；`AccountFeedbackText` 非空；隔离日志含 `account_delete_finished`、**不含 `account_switch_started`、不含 `ui_exception_caught`、不含被删账号完整邮箱**，`backups/` 内 0 文件；托盘菜单退出在 15 秒内干净退出且退出码为 `0`。
     - **真实环境零副作用断言（测试前后对比）**：用 `RegEnumValueW(lpData=nullptr)` 只查询类型与大小（从不读取字节）计算真实 `UnifiedAuth` 值槽布局摘要，测试前后完全一致（当时 2 个槽位）；真实 `Battle.net.config` SHA-256 不变；真实 `build/app/state/accounts` 所有文件 SHA-256 与数量不变。
     - **标准 `smoke-tray.ps1`（更新为 7 按钮断言 `AccountCaptureButton, AccountDeleteButton, AccountSwitchButton, LogsButton, PauseButton, RescanButton, StartupButton` 与 `ButtonsChecked = 7` 的 DPI 换算临时副本）**：在 `pwsh` 7 与 `powershell.exe` 5.1 下均通过。
   - **2026-12-30 用户截图反馈叠字问题与“真实截图 + 屏幕像素”视觉复核（最新构建）**：
     - **教训复盘（为什么首轮 UIA 全绿却仍然界面出错）**：首轮只断言了按钮/下拉框的部分几何矩形，未覆盖 `AccountFeedbackText` 与 `AccountPrimaryText` 的位置关系，也未截图看真实画面。用户实机截图暴露反馈文字与“战网当前”及按钮叠在一起。随后我们主动用 `Graphics.CopyFromScreen` 在隔离副本中对真实窗口置顶截图并逐张 `read` 查看，又接连发现并修复了三个纯 UIA 断言完全测不出的问题：① `AccountFeedbackText` 放在被左右面板 `RowSpan="2"` 占用的 `Grid.Row="1"` 上（根因：2 行网格塞了跨 2 行面板又塞第 1 行反馈文字）；② 删除成功提示显示“该账号”（`deleteAccountSnapshot` 先删 `.dat` 再 `loadProfileSnapshot` 必然失败，改为删前预读标签并加单测断言）；③ 删除后下拉框**视觉空白**但 UIA `SelectionPattern` 报有选中项（往 `Items` 塞 `ComboBoxItem` UIElement 后原地改 `Content`/`Tag` 并移除尾部，选择框 `ContentPresenter` 不刷新；改为 `Items` 存纯 `hstring` 字符串数据项后彻底解决）。同时顺手修复了启动后已有已保存账号却仍显示“尚未保存可切换账号”的固定默认文案问题（有账号时显示“已保存 N 个可切换账号…”）。
     - **最终构建的双宿主视觉与像素级验证（`pwsh` 7 与 `powershell.exe` 5.1 全部通过）**：在隔离副本中分别测试“含用户已保存快照”和“0 已保存快照”两个场景，覆盖默认 `1040x790`、窄宽 `780x640`、最小 `720x560` 以及删除“取消”后与“确认”后共 9 个状态点：每点断言 **6 个互不嵌套的控件**（`AccountPrimaryText`、下拉框、3 按钮、反馈文字）共 **15 组两两矩形零重叠**、反馈文字顶部位于所有内容控件底部之下（实测间距 14 物理像素）、下拉框与按钮行垂直不重叠、三按钮同一行顶部对齐、卡片标题与 `AccountPrimaryText` 不重叠、反馈文案与当前已保存数量一致（有账号时不以“尚”开头，0 账号时切换/删除按钮均置灰）。
     - **删除后真实画面断言与人工看图**：确认删除 1 个账号后，将 UIA 焦点移到 `AccountComboBox`（消除删除按钮的焦点 ToolTip，实测剩余 ToolTip 元素数为 **0**），断言下拉框选择区域（左 360px 文字区，确认无 ToolTip 相交）屏幕采样暗色文字像素数为 **364**（空白框接近 0，阈值 >25），并实际查看双宿主生成的 `PNG` 截图确认：默认界面左栏“战网当前”、下拉框（显示 `… [Jat#… CN]（当前）`）、三个按钮与底部“已保存 5 个可切换账号…”分层清晰；删除后界面下拉框清楚显示改选后的剩余账号（非空白）、绿字显示被删账号真实标签（不再含占位词“该账号”）；0 已保存快照界面下拉框显示“尚未保存可切换账号”Placeholder、切换与删除按钮均置灰、提示文字独占一行。所有截图仅存放在仓库外临时目录，不入库，截图进程托盘退出码均为 `0`，`ui_exception_caught` 均为 0。
     - **防回归规则**：已将“`AccountComboBox.Items` 只放字符串数据项”“Grid 子项行列不得与 `RowSpan` 面板同格”“凡界面布局/文本显示改动必须截图亲眼查看”写入 `AGENTS.md` §8。
4. **体积**：最新干净发布目录 7 文件集合实测 **2,002,600 字节（约 1.910 MiB，7 个文件，`BNet-Patcher.exe` 1,426,432 字节）**，低于 2 MiB（`2,002,600 < 2,097,152`）；`BNet-Patcher.exe` 不导入 `winsqlite3.dll`（运行时动态加载系统 DLL），仍为 `/MT` 静态运行库。

### 环境观察与未验收项（明确边界）

- **本机环境历史基线漂移（与账号切换无关）**：`test-cli.ps1 -RequireLocalBaseline` 硬编码的 2026-12 历史本机分类基线（仅 Retail/Titan 为 CN，其余 4 个为 KR 全球）与当前机器实时 Agent 数据不符——当前 6 个 WoW 产品在只读 `--scan` 中均为 `CN`。未改动 `src/product.cpp` 识别逻辑或硬编码分类迎合旧断言；`bnp_unit_tests` 的隔离夹具分类测试全部通过。
- **未完成的真实验收（不得写成已通过）**：
  - 未在开发机上自动对用户真实账号点击“保存凭据”或“切换”（不擅自写真实 `UnifiedAuth` 槽位或重启用户战网）。
  - 仍需用户在正常使用时实机完成：账号 A 在战网登录并勾选“保持登录”→ 点“保存当前账号”核对邮箱与 BattleTag 后保存 → 在战网切换到账号 B 登录后同样保存 → 在应用里做 A/B 往返切换，确认免密进入战网、WoW 区域仍为 CN、语言选择/安装正常且语言保护在新 Agent 会话自动重新生效。
  - **国服 ↔ 国际服互切实机验收仍待用户在正常战网操作中确认（代码已实现同步 `Services` 三键，不得把单测/界面冒烟写成真实免密切换已通过）**：
    - 代码现会在切换时同步写入 `Services.LastLoginAddress`/`LastLoginRegion`/`LastLoginTassadar` 与 `SavedAccountNames`/`AutoLogin`/`UnifiedAuth` 槽位并清理公共会话 Cookie，不再拿国服令牌去 KR 门户或反之；`AllowedRegions`/`AllowedLocales`/`Language` 保持原值。
    - 针对本机当前已被上次失败切换影响的状态：注册表 `BE973AAD`（`jat001@…`）槽位已被战网删除，但快照 `bcc5080426fc7c58.dat` 里保存的 `BE973AAD` 密文仍在。用户可直接在应用里选 `jat001@qq.com` 切回国服测试：程序会把 `Services` 切到国服环境并恢复该快照令牌；如果该令牌因 2026-12-29 收录至今被服务器端过期/吊销而再次提示失效，请在战网用国服登录环境正常手动登录 `jat001@qq.com` 一次并点击一次“保存当前账号”更新快照，后续国服 ↔ 国际服往返切换即可使用新令牌。
    - 若服务器端令牌过期、改密/改 MFA 或在别处登出导致令牌吊销，战网仍会按自身逻辑回到登录窗口并要求验证（登录失败会删除对应槽位），程序不做循环重试。跨服切换时游戏内可启动的产品与区域仍由战网账号授权和本机游戏安装区域决定，本程序不修改 `.build.info` 或游戏区域标签。

## 7. 两次实机闪退的取证、根因与修复（2026-12-30）

### 7.1 取证材料（只读分析，不改用户战网或令牌）

用户报告“闪退”时战网与 `Agent.exe`（PID 30372）仍在正常运行，闪退的是本程序 `BNet-Patcher.exe`。Windows 事件日志（Application Error ID 1000）与 WER 生成的 minidump 共捕获了当晚两次不同阶段的 UI 崩溃：

1. **第一次：`2026-12-30 21:54:32`（PID 12220）**
   - 事件参数：异常码 `0xc0000005`（访问冲突，参数 `p0=0` 读、`p1=0x1C8` 即读取近似空指针 `0x1C8`），故障模块 `Microsoft.UI.Xaml.dll`（偏移 `0x77765`），转储 `BNet-Patcher.exe.12220.dmp`。
   - 自身日志证据：`13:54:31Z`（本地 `21:54:31`）刚记录 `controller_stopped`（用户在托盘菜单点了退出，Controller 已停），**约 1 秒后进程在 XAML 文本/焦点拆除中崩溃**（没有正常 `controller_stopped` 之后的完整退出收尾）。
   - 崩溃线程栈（本地 PDB 行号 + PE 导出表解析）：
     - 栈底为 `Application::Start`（`app_host.cpp:27`）→ `CoreMessagingXP` 消息泵 → `PeekMessageW`/`GetMessageW` → **`ntdll!NtdllDialogWndProc_W`（Win32 模态对话框消息泵仍在栈上）**；
     - 从 Win32 回调进入 XAML → **`WinUIEdit.dll`（WinUI 富文本/TextBox 引擎）** → **`textinputframework.dll`（系统文本服务框架 TSF/IME 焦点）** → `Microsoft.UI.Xaml.dll` 空指针解引用（`0x1C8`）。
2. **第二次：`2026-12-30 22:20:34`（PID 29252）**
   - 事件参数：异常码 **`0xc000027b`**（`STATUS_STOWED_EXCEPTION`，WinRT/C++ 未处理异常以 stowed exception 形式抛到 UI 线程），故障模块 `Microsoft.UI.Xaml.dll`（偏移 `0x3A7515`），转储 `BNet-Patcher.exe.29252.dmp`（38 MB）。
   - 栈顶反汇编/导出解析：UI 主线程消息泵 → `CoreMessagingXP` → `Microsoft.UI.Xaml.dll`（事件分发包装器 `0x7E67BC`）→ **`combase!RoReportFailedDelegate` / `combase!RoReportUnhandledError`** → **`combase!RoFailFastWithErrorContextInternal2` → `RaiseFailFastException`**；栈中间调用链穿过 `twinapi.appcore.dll` 的 `CoreApplication`（源文件 `onecoreuap\shell\coreapplication\application\lib\coreapplication*.cpp`）事件分发与订阅者遍历（`0xB7D2C` 遍历委托列表调用 `Invoke`）。
   - 栈上活动异常帧内发现两次 **`HRESULT 0x80070490`**（`HRESULT_FROM_WIN32(ERROR_NOT_FOUND)`，`0x490 = 1168` = `ERROR_NOT_FOUND`，“找不到元素 / Element not found”）——正是 `twinapi` 内 `E_BOUNDS`（`0x8000000B`）被映射为 `0x80070490` 的路径。
   - 该异常发生时非退出流程（日志无 `controller_stopped`，`14:20:34Z` 仍有 `products_discovered`）。

### 7.2 代码根因（四个相互叠加的生命周期缺陷）

1. **模态 `MessageBox` 与 Win32 模态消息泵重入 / 在模态泵内拆毁主窗口（解释第一次崩溃）**：
   - 所有确认框、提示框均直接调用 Win32 `MessageBoxW`（从 `Button.Click`、托盘 `WM_COMMAND` 或 `ContentDialog.PrimaryButtonClick` 内调用），其内部运行 Win32 模态消息循环（`NtdllDialogWndProc_W`），会分发线程上所有投递消息，包括 `DispatcherTimer`（500ms 间隔）的 `Tick` 和发给隐藏托盘窗口的 `WM_COMMAND`（如托盘退出 `ID_TRAY_EXIT`）。
   - 在模态泵运行期间，原 `timer_.Tick` 仍照常执行 `renderSnapshot()` 清空重建控件；更严重的是，用户可在模态框还开着时从托盘菜单点“退出”，`UiSession::requestExit()` 在模态泵内部直接执行 `shutdown()` → `Window.Close()` → `Application.Exit()` → `PostQuitMessage(0)`（三重叠加的退出机制，`PostQuitMessage` 提前投递 `WM_QUIT` 打断 XAML 正常拆除），同时 `~MainWindow()` 里又对未完全关闭的弹窗调用 `IAsyncOperation.Cancel()`，导致已半销毁窗口下的 `WinUIEdit`/TSF 文本焦点对象继续收到回调而空指针崩溃。
2. **弹窗闭包自引用环泄漏可编辑 `ComboBox` 与 `WinUIEdit`/TSF 文本存储，且捕获裸 `this`**（解释第一次崩溃中的 `WinUIEdit`/`textinputframework` 参与及生命周期隐患）：
   - `accountPicker.SelectionChanged` 按值捕获 `accountPicker`、`tagPicker.SelectionChanged` 按值捕获 `tagPicker`（强引用捕获自身 → 控件引用自己的委托 → 永久引用环）；`applyLoginPrefill`/`Opened`/`PrimaryButtonClick` 还裸捕获 `this`（`MainWindow*`）。
   - 每次打开并关闭保存弹窗都会泄漏一整套控件（包括可编辑 `ComboBox` 内部的 `TextBox`/`WinUIEdit` 文本存储及 TSF 注册），多次打开后进程内积累多份失效文本存储，在退出/焦点/IME 事件清理时容易触发 `WinUIEdit`/`textinputframework` 空指针崩溃；若弹窗在 `MainWindow` 销毁后还有回调触发则会使用悬空 `this`。
3. **每次刷新无条件 `ProductRows().Children().Clear()` 全拆重建、`AccountComboBox.Items().Clear()` 重插**（解释第二次 `0x80070490` “找不到元素”）：
   - `renderSnapshot()` 的 `signature` 包含 `statusText`、`lastRefresh`、`tokenPresentNow`、`isPrimary`、`selectedAccountId()` 等易变字段，而每次 `signature` 变化都会 `rows.Clear()` 拆毁所有产品行（含正在悬停/弹出 `ToolTip` 的行）再重建；`renderAccountCard` 在 `listSig` 变化（切账号后 `isPrimary` 立即改变）时 `AccountComboBox.Items().Clear()` 重插并改 `SelectedIndex`。
   - 若 `AccountComboBox` 下拉弹出（`Popup` 开着）时执行 `Items().Clear()`，或鼠标正悬停在旧行/`ToolTip` 上时拆毁行容器，XAML `Popup`/项目容器/`CoreApplication` 焦点事件随后按缓存的元素/索引查找已不存在的对象，返回 `0x80070490`（`Element not found`）给 XAML 事件包装器（`0x7E67BC`），经 `RoReportFailedDelegate`/`RoReportUnhandledError` → `RoFailFastWithErrorContextInternal2` 触发进程崩溃。UIA 测试中用户也常保持下拉框展开（多张截图可见）。

### 7.3 修复方案（全部在 UI 层，不改账号凭据/区域/保护策略）

- **统一模态循环跟踪（`UiSession::showModalBox` + `modalLoopDepth_`）**：所有 `MessageBox` 一律经 `UiSession::showModalBox`（RAII 增减 `modalLoopDepth_`）弹出。`modalLoopDepth_ > 0` 期间：
  - `UiSession::tick()` 与 `timer_.Tick` 跳过轮询和 `renderSnapshot`（模态泵内不做 XAML 重绘）；
  - `UiSession::requestExit()` 只置 `pendingExit_ = true` 立即返回，不拆窗口、不停 Controller；等模态框关闭、消息循环恢复非模态后的下一次 `tick()` 再真正执行 `requestExit()`；
  - 托盘/窗口的暂停、登录启动、托盘切账号、托盘保存、主窗口切账号/保存入口在 `modalLoopDepth_ > 0` 时直接忽略，禁止嵌套叠弹 `MessageBox`。
- **保存弹窗不弹嵌套 `MessageBox`**：`PrimaryButtonClick` 内只做凭据保存（纯 Win32/DPAPI 同步逻辑），成功后清理渲染签名并原地安全刷新，失败时把提示文本写入 `pendingCaptureError_` 立即返回让 XAML 正常关闭弹窗；待定时器确认弹窗异步状态不再是 `Started` 且 `modalLoopDepth_ == 0` 后，再通过 `showModalBox` 弹出失败提示。
- **消除自引用环与悬空指针**：
  - 弹窗事件 lambda 全部用 `winrt::make_weak` 控件弱引用（或用事件 `sender` 取控件），不再强引用捕获 `accountPicker`/`tagPicker`/`aliasBox`/`tagHint` 自身；
  - `MainWindow` 生命周期用 `std::shared_ptr<bool> uiAlive_` 令牌保护（析构最先置 `*uiAlive_ = false` 并 `exitingUi_ = true`，回调先检查令牌再访问 `session_`/`MainWindow`）；
  - 新增 `shared_ptr<CaptureDialogState>` 持有 `dialog` 与 `op`，`dialog.Closed` 只捕获 `weak_ptr<CaptureDialogState>` 清理内部句柄，不形成任何引用环。
- **非破坏性原地刷新**：
  - 产品行只在产品结构（UID 列表/数量）或深浅主题变化时重建 `Border` 容器；日常状态/文本变化只更新已有行的 `TextBlock.Text`、`Foreground`、`Background`、`ToolTip` 等属性，保留行对象与指针/ToolTip 目标；
  - `AccountComboBox` 在 `IsDropDownOpen()` 时完全不改 `Items`/`SelectedIndex`（留到下一拍再同步）；下拉关闭时若条目数未变则原地更新已有 `ComboBoxItem` 的 `Content`/`Tag`/`Name` 不调用 `Clear()`，只有数量变化才增删，且仅在 `SelectedIndex` 真正不同的时候赋值。
- **干净弹窗隐藏与退出顺序**：
  - `WindowSubclassProc` 的 `WM_CLOSE`（隐藏到托盘）先 `closeCaptureDialogSafely()`（对当前弹窗调 `ContentDialog.Hide()`，不调用 `Cancel()`）并收起 `AccountComboBox` 下拉，再 `AppWindow.Hide()` + `ShowWindow(SW_HIDE)`，保持 XAML `AppWindow` 与 Win32 可见性一致；`showWindowNow()` 改为先显示窗口再刷新内容。
  - 正常退出 `exitWindow` 回调幂等（`exitingUi_` 守卫）：停定时器并置空 → `closeCaptureDialogSafely()` → `Window.Close()` → `Application.Exit()`，**移除 `PostQuitMessage(0)`**；`UiSession` 由 `~MainWindow` 释放（不在 `UiSession` 自身方法栈帧里 `session_.reset()`），析构中不再 `Cancel()` 弹窗异步操作，并对 `timer_.Stop()` 包 `try/catch`。
- **UI 事件兜底异常捕获与脱敏日志**：定时器、按钮点击、`Activated`、主题变化、`renderSnapshot`、弹窗内部回调均包 `try/catch`（`winrt::hresult_error` 与未知异常），捕获后写日志事件 `ui_exception_caught`（只含 `handler` 与 `hresult` 十六进制码）而不让异常逃出 WinRT 委托 `Invoke` 边界。

### 7.4 验证证据（本机双宿主）

在 `build/test-output` 隔离副本中（`protection_enabled=false` 不接管真实 Agent、不重启真实战网、不写真实凭据，快照从用户目录只读复制到隔离目录）：

1. 全量构建与 CTest：5/5 通过（含既有账号核心与跨服全部单测）。
2. **标准 `smoke-tray.ps1`（本机 175% DPI 坐标换算副本）**：在 `pwsh` 7 与 `powershell.exe` 5.1 下均完整通过，证明移除 `PostQuitMessage(0)` 后托盘菜单退出（`ID_TRAY_EXIT`）依然干净退出且退出码为 `0`、无残留进程、6 按钮/6 表头/6 产品行/UIA 断言全部保持通过。
3. **专项生命周期稳定性 UIA 测试（双宿主 `pwsh` 7 与 `powershell.exe` 5.1 均通过）**：
   - **场景 A（复刻第一次崩溃的“模态对话框还开着时托盘退出”条件）**：打开保存弹窗并填入本机不存在令牌槽位的测试邮箱保存 → 捕获返回失败 → 断言错误 `MessageBox` 是在弹窗已经关闭后才弹出的（无嵌套模态泵）→ **在该 Win32 模态 `MessageBox` 仍打开时向托盘窗口发送 `WM_COMMAND ID_TRAY_EXIT`（1007）** → 断言 **1.2 秒后进程仍在运行（安全延迟退出，未在模态泵内拆毁窗口）** → 用 `PostMessage` 发送 `IDOK` 关闭提示框 → 断言进程在限定时间内干净退出且 **退出码为 `0`**、日志含 `controller_stopped`、`ui_exception_caught` 计数为 **0**、失败收录未创建 `state/accounts`。
   - **场景 B（弹窗开着隐藏主窗口、展开下拉时改选中项、再恢复）**：`AccountComboBox` 下拉展开时做选择并触发界面刷新无异常；打开保存弹窗后向主窗口发 `WM_CLOSE` → 主窗口隐藏、进程保持运行 → 通过托盘 `WM_SHOW_STATUS_MESSAGE` 重新打开窗口并再次打开保存弹窗 → 邮箱完整无 `***`、BattleTag 正常预填 → 点“取消”后 `state/accounts` 所有文件 SHA-256 与测试前完全一致 → 托盘菜单退出退出码 `0`、日志 `ui_exception_caught` 为 **0**。
4. **边界**：上述验证证明了弹窗/模态循环/隐藏恢复/退出链路不再发生这两类崩溃；真实战网账号（含跨服）切换功能本身的行为仍按第 6 节由用户实机确认。
