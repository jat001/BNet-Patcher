# 战网账号切换设计与安全模型

## 1. 战网本地凭据与跨服路由机制

本模块（`src/accounts.*`）基于对 Battle.net 桌面客户端（样本基线 `2.54.2.18141`）本地存储结构的只读分析设计，完全复用战网客户端自身生成的本地加密令牌槽位实现免密切换，不接触明文密码，也不拦截任何网络认证流量。

### 1.1 注册表免密令牌槽位（`UnifiedAuth`）

- **存储位置**：`HKCU\SOFTWARE\Blizzard Entertainment\Battle.net\UnifiedAuth`。
- **数据格式**：每个账号对应一个 `REG_BINARY` 值（实测约 262 字节，以 `01 00 00 00` 与 DPAPI Provider GUID 开头），由战网客户端调用当前 Windows 用户 `CryptProtectData` 生成。
- **值名派生算法**：登录邮箱经规范化（去除首尾空白并转 ASCII 小写）后，对其 UTF-8 字节序列计算 **`Qt5 qHash(QString)`**（即 **MurmurHash2-32**，`seed = 0`、`m = 0x5bd1e995`、`r = 24`），格式化为 **8 位大写十六进制字符串**。
- **原生失效行为**：战网客户端在用户点击“登出”、关闭自动登录、切换区域或登录失败（`BattleNetLogin::OnLoginFailed` → `DeleteToken()`）时，会主动删除注册表中对应邮箱哈希的 `UnifiedAuth` 值。本工具通过在本地加密归档该不透明密文槽位并在切换时原样写回，消除重复输入密码与二次验证的开销。

### 1.2 客户端配置与跨服登录环境路由（`Battle.net.config`）

战网国服与国际服（KR / US / EU 等）共用同一套客户端程序，登录时连接哪个认证门户由 `%APPDATA%\Battle.net\Battle.net.config`（UTF-8 无 BOM JSON）决定：

1. **账号记忆与自动登录**：
   - `Client.SavedAccountNames`：逗号分隔的已记住登录邮箱列表，**首位邮箱（`SavedAccountNames[0]`）即为下次启动尝试自动登录的目标账号**（该列表仅代表战网记住的邮箱名，不代表本工具已保存其凭据快照）；
   - `Client.AutoLogin`：字符串 `"true"` 开启缓存令牌自动登录。
2. **跨服登录环境路由三键（顶层客户端配置段下的 `Services` 对象）**：
   国服与国际服的 `UnifiedAuth` 令牌与各自门户绑定；若持国服令牌连接国际服门户（或反之），门户会返回会话过期错误（如 `BLZBNTBGS80000023`）并触发战网客户端删除该注册表槽位。配置比对证实，国服模式与国际服模式仅在 `Services` 下的三个路由键存在差异：

   | `Services` 路由键 | 国服（CN）值 | 国际服示例（以 KR 为例，其他两字母区同理） |
   |---|---|---|
   | `LastLoginAddress` | `cn.actual.battlenet.com.cn` | `<region_lower>.actual.battle.net`（如 `kr.actual.battle.net`） |
   | `LastLoginRegion` | `CN` | `<REGION_UPPER>`（如 `KR`、`US`、`EU`、`TW`） |
   | `LastLoginTassadar` | `account.battlenet.com.cn` | `account.battle.net` |

   切换时仅更新 `Client.SavedAccountNames`、`Client.AutoLogin` 及上述 `Services` 三键；`Client.Language`、`Client.LoginSettings`（`AllowedRegions` / `AllowedLocales`）、`Games` 及其余所有字段均原样保留。

### 1.3 BattleTag 只读查询与活跃账号推断

- **只读 SQLite 数据源**：`%LOCALAPPDATA%\Battle.net\CachedData.db` 为未加密 SQLite 数据库。程序运行时通过 `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` 动态加载系统自带 `winsqlite3.dll`，以 `SQLITE_OPEN_READONLY`（配合 300 ms `busy_timeout`）只读执行：
  `SELECT account_id_lo, battle_tag, environment FROM login_cache`（上限 2000 行），不写数据库、不改变文件时间戳、不生成 `-wal`/`-shm` 临时文件，也不捆绑第三方 SQLite 库。
- **最近活跃账号推断**：`login_cache.name` 为内部哈希标识，无法直接反推邮箱；但 `account_id_lo` 的无前导零小写十六进制恰好对应 `%APPDATA%\Battle.net\<hex(lo)>.config` 文件名及 `%LOCALAPPDATA%\Battle.net\Account\<lo>\account.db` 目录名。程序采集这些文件的最后修改时间，在距离全局最新时间戳 **≤ 5 秒**窗口内仅存在**唯一候选** `account_id_lo` 时推断其为当前活跃账号（窗口内存在多个候选则判为歧义、不予推断）。
- **防错配门禁与凭据解耦**：仅当 `SavedAccountNames[0]` 自身的 `UnifiedAuth` 槽位当前仍存在（`contains` 仅查注册表项类型与大小，不读字节）时，才将活跃推断出的 BattleTag 显示在主卡片“战网当前”提示旁或预填至保存弹窗，防止跨服登录失败删槽后把其他账号的 BattleTag 错配给失效邮箱。**凭据读写永远只按用户确认的邮箱哈希定位槽位**，BattleTag 仅作为显示辅助标签。

### 1.4 严格排除的数据范围

本模块绝不读取、写入、枚举或删除以下内容：

- `HKCU\...\Battle.net\Launch Options\<Game>\WEB_TOKEN`、`ACCOUNT`、`ACCOUNT_STATE`、`URI_TOKEN`；
- `UnifiedAuth` 下不属于目标邮箱哈希的其他注册表值（本程序**从不删除**任何 `UnifiedAuth` 注册表值）；
- `%LOCALAPPDATA%\Battle.net\Account\<lo>\account.db` 文件内容及 `EncryptionKey`（仅读取 `account.db` 文件元数据修改时间）；
- `%LOCALAPPDATA%\Battle.net\Logs\` 下的任何日志文件内容；
- `%LOCALAPPDATA%\Battle.net\BrowserCaches\<lo>\` 按账号子目录及 `LocalPrefs.json`。

## 2. 快照容器格式与模块抽象

### 2.1 本地存储结构（位于 `<EXE目录>\` 下）

1. **加密凭据快照 `state/accounts/<profileId>.dat`**：
   - `profileId` 为 `sha256(canonicalLogin)` 的前 16 位小写十六进制字符串；所有读写入口均严格校验 `^[0-9a-f]{16}$` 防止路径穿越。
   - 外层采用当前 Windows 用户 DPAPI 信封（`CryptProtectData`，标志 `CRYPTPROTECT_UI_FORBIDDEN`，固定应用域附加熵 `BNet-Patcher.AccountContainer.v1`）加密一份 UTF-8 JSON 容器，确保磁盘上不出现明文完整邮箱。
   - 容器内部 JSON 字段（`schema_version = 1`）：
     - `login_name`（完整登录邮箱）与 `login_hash`（完整 `sha256(canonicalLogin)`）；
     - `battle_tag`、`region`、`account_lo`（关联的 `login_cache.account_id_lo`，未绑定为 `0`）；
     - `login_environment`（令牌绑定的登录门户主机名，如 `cn.actual.battlenet.com.cn`）与 `login_tassadar`（对应认证网关主机名），读取时严格校验合法小写主机名白名单字符集；
     - `captured_at`（UTC 时间戳）与 `values`（`[{ "name": "<8位大写HEX>", "data_b64": "<原样UnifiedAuth密文Base64>" }]`）。
   - **双层加密边界说明**：外层 `CryptUnprotectData` 仅解封本工具自建的 JSON 包装容器以还原界面所需的登录邮箱和元数据；内层 `UnifiedAuth` 的 `data_b64` 解码后直接原样写回注册表，**从不对其内部战网 DPAPI 密文做二次解密**。
2. **脱敏明文索引 `state/accounts/accounts.json`**：
   - 仅保存 `{ "schema_version": 1, "profiles": [{ "id", "alias", "has_snapshot", "updated_at", "value_names" }] }`，**不含完整邮箱明文，不含任何令牌字节**。
   - UI 列表仅展示能够从对应 `<id>.dat` 成功解密并通过哈希与值名归属校验的已保存档案；`Client.SavedAccountNames` 中未收录快照的邮箱绝不混入主切换下拉框或托盘切换子菜单。
3. **配置备份 `backups/Battle.net.config.<UTC时间>.<profileId前8位>.bak`**：
   - 每次切换写入配置前生成的原始字节备份，写后立即读回逐字节校验一致后方可继续。

### 2.2 可测试性依赖注入抽象

`AccountDeps` 将外部系统交互全部解耦为可注入接口：

- `AccountTokenVault`（`contains` / `read` / `write`）：生产环境绑定 `HKCU\...\UnifiedAuth`（日常刷新 `queryAccountState` 仅调用 `contains`，即 `RegQueryValueExW(..., lpData=nullptr)`，`read` 调用次数严格为 0）；单元测试注入纯内存 `FakeTokenVault`。
- `AccountProcessHooks`（游戏运行检测、查找 `Battle.net.exe` PID、发送 `WM_CLOSE`、等待退出、校验路径后强杀、重新启动）与 `queryBattleTags` 回调：单元测试全部使用临时目录与模拟钩子，完全隔离真实注册表与用户战网环境。

## 3. 核心业务流程与失败关闭状态机

### 3.1 手动确认收录流程（`captureAccountByLogin` / `capturePrimaryAccountSnapshot`）

程序不在后台静默猜测并收录新账号，所有新快照均由用户在战网正常登录（勾选“保持登录”）后主动确认归属：

1. 状态窗口点击“保存当前账号”打开 `ContentDialog`：归属邮箱默认预填当前战网默认邮箱 `primaryLogin`（`SavedAccountNames[0]`，绝不误取切换下拉框中的旧选中项），候选列表包含 `SavedAccountNames` 与已有档案邮箱并支持手动键入完整邮箱；BattleTag 框在 `Opened` 事件中自动预填匹配昵称并支持下拉选择或手输；备注框限制 48 个 UTF-16 代码单元并清洗控制字符。
2. 校验 `loginName` 合法性（3–254 字节、无逗号与控制字符、合法 UTF-8），失败返回 `invalid_account_name`。
3. 仅按该邮箱的候选哈希值名查询并读取 `UnifiedAuth` 中的 `REG_BINARY`（`1..8192` 字节）；若不存在则返回 `account_token_not_found`，不新增索引项、不覆盖该账号此前已有的有效旧快照。
4. 校验 `accountLo` 绑定：仅当所选 `accountLo` 在 `login_cache` 中与最终填写的 `battleTag` 精确匹配，或 `login_cache` 中同名 `battleTag` 全局唯一匹配时才建立 `accountLo` 绑定（后续用户改名可自动同步显示）；同名多号或未匹配时保持 `accountLo = 0` 仅存纯文本标签。
5. 记录 `login_environment`（优先取已绑定 `accountLo` 的 `login_cache.environment`，无绑定时取当前 `Battle.net.config` 的 `Services.LastLoginAddress`）与对应 `login_tassadar`。
6. DPAPI 加密写入 `<profileId>.dat` 并**立即读回解密逐字节校验**（失败删除残余文件并返回 `snapshot_verify_failed`），最后原子更新 `accounts.json`。

### 3.2 十一阶段原子切换流程（`switchAccount`）

切换操作在 `Controller` 工作线程异步串行执行（执行前先停止当前 Agent 钩子会话），任一前置阶段失败均严格失败关闭：

1. **游戏运行守卫**：Toolhelp32 枚举检查 `wow.exe`、`wowt.exe`、`wowb.exe`；若存在运行中的游戏（或枚举本身失败），立即返回 `game_running`，零修改退出。
2. **目标快照校验**：加载并解密目标 `<profileId>.dat`，验证 `login_hash`、`accountIdForLogin(login_name) == profileId`，且所有槽位值名均属于该邮箱自身的候选 MurmurHash2 值名集合（杜绝跨账号槽位覆盖）；失败返回 `snapshot_missing`。
3. **当前配置解析**：读取并解析 `Battle.net.config`；失败直接中止，零修改。
4. **目标登录环境解析（关战网前失败关闭）**：按“快照 `login_environment` → 绑定 `account_lo` 的 `login_cache.environment` → 快照 `region` 推导”三级顺序确定目标 `LastLoginAddress`、`LastLoginRegion` 与 `LastLoginTassadar`。若仍无法确认目标区域，立即返回 `target_region_unknown`，**不关闭战网、不写文件、不删 Cookie**。
5. **受控关闭战网客户端**：枚举 `Battle.net.exe` 顶层窗口发送 `WM_CLOSE`（等待 10s + 重试 5s）；仍未退出时仅在 `OpenProcess` + `QueryFullProcessImageNameW` 核实映像名为 `Battle.net.exe` 后执行 `TerminateProcess`（再等 3s）。若仍无法退出，返回 `battlenet_close_failed` 中止后续写入。不主动强杀 `Agent.exe`。
6. **已收录原账号切走自动刷新**：若切走前的 `SavedAccountNames[0]` 不是目标账号，**仅当该原账号在 `accounts.json` 中已标记 `has_snapshot == true` 且磁盘 `.dat` 解密校验有效时**，以静默模式（保留原备注、原 `battle_tag` 绑定及已存 `login_environment`）刷新其最新令牌槽位。**从未被用户保存或已被用户删除的账号绝不触发自动刷新**，杜绝静默收录或删后复活。
7. **配置文件备份与校验**：写入 `backups/Battle.net.config.*.bak` 并读回逐字节比对；失败则按需重启原战网并返回 `config_backup_failed`。
8. **原子更新 `Battle.net.config`**：使用 `nlohmann::ordered_json` 保持原有键序，将目标邮箱置为 `Client.SavedAccountNames` 首位、置 `Client.AutoLogin = "true"`，并定位含 `Services` 的顶层配置段同步写入 `LastLoginAddress`、`LastLoginRegion`、`LastLoginTassadar` 三键后原子替换落盘。写失败恢复原字节并尽力重启原战网（`config_write_failed`）。
9. **写回注册表令牌槽位**：将目标快照中的密文槽位写回 `UnifiedAuth`（不删除注册表其他槽位）。若写入失败，**将 `Battle.net.config` 完整原子回滚为备份原字节（含原 `Services` 三键）**并尽力重启原战网（`registry_write_failed`）。
10. **清理公共网页会话 Cookie**：仅删除 `BrowserCaches\common\Network\` 下 `Cookies`、`Cookies-journal`、`Cookies-wal`、`Cookies-shm` 四个常规文件（检查文件属性跳过目录与符号链接/重解析点，不读取、不备份）；个别文件占用删除失败返回 `switched_cookie_warning` 警告，不回滚已完成的切换。
11. **重启战网与重新接管 Agent**：启动 `Battle.net.exe`，在界面展示附带目标环境标签（如国服环境 / 国际服 KR 环境）的成功反馈，并唤醒 `Controller` 重新扫描附加新 Agent 会话。若服务器端令牌已过期或被吊销，战网将按自身逻辑停在登录页要求验证，本程序绝不执行自动重试循环。

### 3.3 删除已保存快照流程（`deleteAccountSnapshot`）

状态窗口选中已保存账号并点击“删除所选”（经 `UiSession::showModalBox` 默认焦点在“否”的二次确认后执行）：

1. 校验切换未在进行中（否则返回 `account_switch_busy`）且 `accountId` 严格匹配 16 位小写十六进制（否则返回 `invalid_account_id`）。
2. 解析 `accounts.json`（若文件损坏为非法 JSON，返回 `account_index_invalid` 失败关闭，保留 `.dat` 不删）。
3. 删除文件前先从 `<accountId>.dat` 预读登录名与备注组装界面反馈标签，随后调用非递归 `std::filesystem::remove` 删除该单个 `.dat` 文件并从 `accounts.json` 的 `profiles` 数组中移除对应项（删空最后一个账号时保留合法空数组 `"profiles": []`）。
4. **严格零外部副作用**：全程**不调用 `AccountTokenVault` 的任何方法（含 `contains`）**，不删除注册表 `UnifiedAuth` 任何值，不退出战网当前登录，不修改 `Battle.net.config`（`SavedAccountNames` 原样保留，后续仍可重新保存），不写备份，不删 Cookie，不影响总体保护状态与托盘图标颜色。

## 4. 脱敏日志规范

账号模块仅向日志写入四类结构化业务事件，且严禁记录完整邮箱、用户备注原文、BattleTag、界面提示文本、配置文件内容或任何令牌字节/Base64：

| 日志事件名 | 允许记录的字段 |
|---|---|
| `account_capture_finished` | `profile_id`（16 位 hex，合法时附带）、`result_code`、`ok` |
| `account_switch_started` | `profile_id` |
| `account_switch_finished` | `profile_id`、`result_code`、`ok` |
| `account_delete_finished` | `profile_id`（合法 16 位 hex 时附带）、`result_code`、`ok` |
