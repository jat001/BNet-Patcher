# 战网账号切换：设计、实现与验收边界

状态：2026-12-29 经用户确认加入并修订边界基线（见 `06-decisions.md` L 节与 `AGENTS.md` §2、§8）。核心服务、Controller 集成、状态窗口账号卡片与托盘子菜单已实现，离线单元测试、全套 CTest 与双宿主 WinUI 冒烟通过；**真实战网多账号端到端免密切换尚未在用户实机登录流程中验收**（见第 6 节）。

## 1. 本机与二进制实测事实（只读证据）

调查时未读取任何令牌明文、Cookie 内容或密码，未打印完整邮箱。样本为本机 Battle.net `18141`（`Battle.net.18141\battle.net.dll`）。

1. **密码**：Windows 凭据管理器（`CredEnumerateW`）中没有任何 Battle.net/Blizzard 凭据项；战网不在本地存明文密码。本功能完全不接触密码，也不拦截任何网络或认证响应。
2. **客户端配置** `%APPDATA%\Battle.net\Battle.net.config`：
   - UTF-8 无 BOM JSON（字符串值为主）；实测 `Client.SavedAccountNames` 为逗号分隔登录邮箱字符串（无空格，如 `a,b`），`Client.AutoLogin` 为字符串 `"true"`。
   - `Client.SavedAccountNames` 只是登录名下拉记忆；真正免密登录依赖下面的 `UnifiedAuth` 槽位。
3. **免密登录令牌槽位** `HKCU\SOFTWARE\Blizzard Entertainment\Battle.net\UnifiedAuth`：
   - 每个值是 `REG_BINARY`（类型 3），实测长度 262 字节，前 4 字节 `01 00 00 00` 加 DPAPI provider GUID 前缀 `d08c9ddf...`，即标准 DPAPI `CryptProtectData` 密文 blob。
   - **值名算法已实证**：`Qt5 qHash(QString)`（MurmurHash2-32，`seed=0`、`m=0x5bd1e995`、`r=24`）作用于登录邮箱规范化（trim + 小写）后的 UTF-8 字节，格式化为 8 位大写 hex。本机 `Client.SavedAccountNames[0]` 按此算法计算出的值名与注册表 `UnifiedAuth` 下唯一非默认值名 `BE973AAD` **完全一致**。
   - 静态代码证据：`battle.net.dll` 中 `Software\Blizzard Entertainment\Battle.net\UnifiedAuth` 被三个相邻注册表令牌函数（保存 `0x102660b3`、读取 `0x10266360`、删除 `0x10266636` 引用）使用，对应 `"Failed to save/read/delete token from registry"`；`BattleNetLogin::DeleteToken()`（`0x102baf80`）内部调用该删除函数（`0x102665e0`）。
   - 字符串日志证实：`BattleNetLogin::Logout()`、`LoginController::onAutoLoginChanged(false)`、登录失败（`OnLoginFailed`）和区域切换都会调用 `DeleteToken()` 清除对应缓存令牌。原生战网点“登出”切号会删掉原账号槽位，这正是切回旧账号总要重新输密码的原因。
4. **排除项（本功能一律不碰）**：
   - `HKCU\...\Battle.net\Launch Options\<Game>\WEB_TOKEN`、`ACCOUNT`、`ACCOUNT_STATE`：游戏启动参数/短期令牌，绝不读写。
   - `%LOCALAPPDATA%\Battle.net\Account\<id>\account.db`：AES-256 加密数据库（密钥在 `EncryptionKey\CacheDatabase` DPAPI 值中），不碰。
   - `%LOCALAPPDATA%\Battle.net\CachedData.db`：实测为未加密 SQLite，但 `login_cache.name` 与 `SavedAccountNames` 邮箱匹配数为 0（`battle_tag` 列为带 `#` 的战网昵称），不用于凭据归属。
   - `UnifiedAuth` 同时也可能被 cross-launch URI 机制写入一次性值（`Launch Options\URI_TOKEN` 指向的值名）。我们只按目标账号邮箱哈希定位属于该账号的槽位，从不枚举读取全部值，也不改 `URI_TOKEN`。

## 2. 模块、接口与文件布局

### 模块边界

- `src/accounts.hpp` / `src/accounts.cpp`（编入 `bnp_core`）：纯 C++23 + Win32 核心逻辑。
  - `AccountTokenVault` 抽象：生产实现 `RegistryTokenVault` 只打开 `HKEY_CURRENT_USER\SOFTWARE\Blizzard Entertainment\Battle.net\UnifiedAuth`。
    - 日常列表查询只调 `contains(valueName)`，内部用 `RegQueryValueExW` 以 `lpData=nullptr` **只查询类型与大小，不读取值字节**（要求 `REG_BINARY` 且 `1..8192` 字节）。
    - 只有“保存凭据”或“切走自动刷新”时才对**属于该账号邮箱哈希的值名**调用 `read`；从不读取其他账号或无关值名（如 cross-launch 值）的数据。写入只写快照内通过值名白名单校验的槽位，从不删除注册表其他值。
  - `AccountProcessHooks` 与 `AccountPaths` 全部可注入：单元测试使用内存 `FakeTokenVault`、临时目录和 mock 进程钩子，**绝不触碰真实注册表或真实战网文件**。
- `src/controller.*`：
  - `requestAccountSwitch(accountId)`：UI 线程调用立即返回；在 `accountRequestMutex_` 内设去重 pending 与 `accountSwitchBusy_` 标志，通过 `rescan_` 唤醒 `run()` 循环，在 Controller 工作线程执行 `switchAccount`。执行前先 `session.stop()` 卸载当前 Agent 钩子，完成后触发重扫并自动适配新 Agent。
  - `captureAccount` / `capturePrimaryAccount`：同步毫秒级操作（不关闭战网、不等进程），通过 `accountOpMutex_` 与切换互斥，执行后立即刷新 `snapshot_.accounts`。
  - `AppSnapshot.accounts`（`AccountSnapshotState`）只含脱敏字段与状态文本；`AppSnapshot.overall` 与托盘图标颜色**完全不受账号切换或收录成败影响**。
- UI：`ui/MainWindow.xaml(.cpp)` 的“战网账号”卡片和 `src/tray.*` / `ui/ui_session.*` 的托盘子菜单，全部通过 UI 线程 `DispatcherTimer` 读取 `Controller::snapshot()` 与调用公开方法，不跨线程操作 XAML。

### 文件位置与内容（均在 EXE 所在目录下）

1. `state/accounts/<profileId>.dat`（DPAPI 外层信封加密的二进制文件）：
   - `profileId` = `sha256(canonicalLogin)` 的前 16 位小写 hex（文件名不含邮箱，且读取前严格校验 `^[0-9a-f]{16}$` 防路径穿越）。
   - 外层用当前 Windows 用户 `CryptProtectData`（`CRYPTPROTECT_UI_FORBIDDEN`，固定应用域 entropy `BNet-Patcher.AccountContainer.v1`）加密 JSON 包装。
   - 包装内 JSON 含 `schema_version=1`、`login_name`、`login_hash`（`sha256(canonicalLogin)`）、`captured_at`、`values`（`[{name, data_b64}]`）。
   - **重要区分**：外层 `CryptUnprotectData` 只解开我们自己的 JSON 包装（为保护文件中的完整邮箱）；`UnifiedAuth` 的 blob 只是被 base64 编解码的原样字节，**从不解密其内容**，注册表写回的字节与战网原 blob 逐字节相同。
2. `state/accounts/accounts.json`（明文索引，但**零完整邮箱、零令牌字节**）：
   - `{ "schema_version": 1, "profiles": [{ id, masked_login, alias, has_snapshot, updated_at, value_names }] }`。
   - `masked_login` 格式示例：`alice@example.com` → `al***e@example.com`，`bob@example.com` → `bo***@example.com`，手机号 → `138****78`；便于区分相似账号又不暴露完整登录名。
3. `backups/Battle.net.config.<UTC时间>.<profileId前8位>.bak`：
   - 切换前 `Battle.net.config` 原字节备份（只含客户端配置，与战网自身配置文件同级，不含密码/令牌/Cookie），写后读回逐字节比对一致才继续。

## 3. 流程与失败关闭

### 3.1 收录当前账号凭据（手动确认归属）

- 不后台静默扫描归属。窗口“保存当前账号”弹出 `ContentDialog`：
  - 下拉项显示脱敏邮箱 + 已有备注 + `当前有令牌 / 当前无令牌` + 是否已收录，供用户确认“当前战网实际登录的是哪个账号”；备注框预填已有别名、可修改（UTF-8 清洗、去控制字符、最多 48 个 UTF-16 单元，保证 nlohmann JSON 序列化不抛非法 UTF-8）。
  - 默认选中主下拉选中项或 `SavedAccountNames[0]`（`isPrimary`）。
  - 托盘“保存当前登录账号…”则用原生确认框确认当前首位（`SavedAccountNames[0]`）账号。
- 核心收录步骤：
  1. 按 `accountId` 解析完整 `loginName`（优先从已有快照解密读取，其次从当前 `Battle.net.config` 的 `SavedAccountNames` 匹配哈希；UI 与 `AppSnapshot` 全程不携带完整邮箱）。解析不到报 `account_not_found`。
  2. 只查该账号的候选槽位值名（`hash8(canonicalLogin)`，以及首尾空白处理不同情况下的 `hash8(trimmedRaw)`），读取存在的第一个合法 `REG_BINARY` 槽位（`1..8192` 字节）。
  3. 若槽位不存在 → 返回 `account_token_not_found` 并提示“先在战网登录该账号并勾选保持登录”，**保留原有旧快照不覆盖**。
  4. 写 `<profileId>.dat` 后立即读回解密并比对 `login_hash`、值名与字节完全一致；校验失败删除坏文件并报 `snapshot_verify_failed`。最后原子更新 `accounts.json`。

### 3.2 一键切换流程

未收录有效快照的账号**不做一键切换**（UI 按钮禁用、菜单项置灰），避免把当前账号顶下线后新账号又登不上。

执行顺序（在 Controller 工作线程）：

1. **游戏守卫**：Toolhelp32 枚举进程检查 `wow.exe` / `wowt.exe` / `wowb.exe`；有游戏运行（或进程快照创建失败失败关闭）→ 立即返回 `game_running`，不关闭战网、不改任何文件或注册表。
2. **读取目标快照**：`loadProfileSnapshot` 解密外层包装并校验 `schema_version`、`login_hash`、`accountIdForLogin(login_name)==profileId`、每个 `name` 都是 8 位大写 hex 且**属于该登录名的候选哈希值名集合**（防止跨账号槽位注入）、解码字节 `1..8192`。任一项失败 → `snapshot_missing`。
3. **读取原配置**：读不到或 JSON 解析失败 → `config_not_found` / 直接中止，零修改。
4. **关闭战网客户端**：找到所有 `Battle.net.exe` 进程，对其顶层窗口发 `WM_CLOSE` 等最多 10 秒 → 对未退出者再发 `WM_CLOSE` 等 5 秒 → `forceKill`（先 `OpenProcess` 再用 `QueryFullProcessImageNameW` 校验映像文件名确为 `Battle.net.exe` 才 `TerminateProcess`）再等 3 秒。仍退出不了 → `battlenet_close_failed`，未写配置/注册表/未删 Cookie。不主动强杀 Agent（交由战网/Agent 正常生命周期，Controller 已有 PID 变化自动 detach/reattach 逻辑）。
5. **切走时自动刷新原账号**：原 `SavedAccountNames[0]` 存在且不是目标账号时，尽力用 `captureForLogin` 更新其快照（保留其别名）；若原账号槽位已不存在则保留旧快照，刷新失败不阻断切换。
6. **配置备份**：写 `backups/Battle.net.config.*.bak` 并读回比对原字节一致；失败 → 若战网原本在运行则重启原战网恢复现场，返回 `config_backup_failed`。
7. **写客户端配置**：用 `nlohmann::ordered_json` 保留原结构与键序，仅把 `Client.SavedAccountNames` 改为目标 `trim` 后原名置首 + 其余不重复原名逗号连接，把 `Client.AutoLogin` 设为字符串 `"true"`，其余字段原样保留；以 UTF-8 无 BOM 原子写回。写失败 → 恢复原配置原文并尽量重启原战网，返回 `config_write_failed`。
8. **恢复目标令牌槽位**：把快照内各值通过 `vault->write` 写回 `UnifiedAuth` 对应值名（不删其他值）。任一项失败 → 原子回滚 `Battle.net.config` 为原字节并尽量重启原战网，返回 `registry_write_failed`。
9. **清理公共网页会话缓存**：仅删除 `%LOCALAPPDATA%\Battle.net\BrowserCaches\common\Network\` 下白名单 `Cookies`、`Cookies-journal`、`Cookies-wal`、`Cookies-shm`（检查存在性与属性，跳过目录和重解析点/符号链接，**从不读取内容、从不备份**）。个别文件删除失败返回 `switched_cookie_warning` 警告提示，不回滚已完成的切换。
10. **启动战网**：解析 `Battle.net.exe` 路径（测试覆盖路径 → `Battle.net.config` 含 `Services`/`Client` 节的 `Path` 下存在的 `Battle.net.exe` 或 `Battle.net Launcher.exe` → `%ProgramFiles(x86)%\Battle.net\...`）并 `ShellExecuteW` 启动。启动失败返回 `battlenet_launch_failed` 提示手动启动。成功后 Controller 立即重新扫描 Agent 并自动重新附加语言保护。

### 3.3 切换后预期与限制

- 正常情况：战网重启后 `SavedAccountNames[0]` 与 `m_lastEmailUsed` 指向目标账号，`UnifiedAuth` 中已恢复其 DPAPI 槽位，战网走缓存令牌登录（`LoginUsedCachedToken`）免密进入。
- 令牌失效回退：若服务器端令牌过期、用户改密/改 MFA、曾在别处登出导致令牌被吊销或公共网页会话清理未完成，战网会按自身逻辑在 `OnLoginFailed` 后删除失效槽位并停在登录窗口要求手动验证。程序**不做自动重试循环**，只提示用户如需长期免密切换，可在下次手动登录并勾选“保持登录”后重新点击“保存当前账号”更新该账号快照。

## 4. 界面与托盘细节

- **状态窗口“战网账号”卡片**（位于操作按钮行下方、产品保护标题上方，圆角卡片）：
  - 左侧“战网账号”标题 + `AccountPrimaryText`（`当前默认：<备注或脱敏邮箱>`，悬停显示脱敏邮箱与是否已收录）。
  - `AccountComboBox`：下拉项显示 `<备注 (脱敏邮箱) 或 脱敏邮箱> [已收录]/[未收录]`（不在 `SavedAccountNames` 中的已收录档案额外标 `（战网列表外）`）；`Tag` 存 `accountId`，刷新列表时按 `accountId` 保留用户当前选中项，不因定时轮询跳回第一项。
  - `AccountSwitchButton`（“切换账号”）：仅当选中账号已收录快照且非 `busy` 时启用，文本在切换中变为“切换中…”。点击弹 `MB_YESNO | MB_DEFBUTTON2` 确认框后异步切换。
  - `AccountCaptureButton`（“保存当前账号”）：非 `busy` 时可用，点击弹出 `ContentDialog`（`DefaultContentDialogStyle`）确认归属并收录。
  - `AccountFeedbackText`：显示最近收录/切换结果或默认引导说明，按 `success`（绿）/ `warning`（琥珀）/ `error`（红）/ 空闲（次级文字色）着色，不进入顶部 `ErrorBanner` 或 `OverallStatus`。
- **尺寸调整**：默认尺寸由 `1040x700` 调整为 `1040x790` DIP，最小尺寸由 `720x480` 调整为 `720x560` DIP（最小宽度下账号卡片控件总宽小于可用宽度，无横向溢出）。
- **托盘右键“切换战网账号”子菜单**：
  - 列出全部已知账号（已收录可点击、未收录 `MF_GRAYED` 并标注“（未收录）”、`busy` 时全部置灰），底部附分隔线与“保存当前登录账号…”。
  - 命令 ID：`ID_TRAY_ACCOUNT_CAPTURE = 1008`；账号动态项从 `ID_TRAY_ACCOUNT_SWITCH_BASE = 2000` 起（上限 128 个），原菜单 ID `1001–1007` 不变。
  - 子菜单 `HMENU` 挂到主菜单后由末尾 `DestroyMenu(menu)` 级联销毁（不二次销毁句柄）。菜单弹出时重建 `menuAccountIds_` 映射动态项下标，点击后弹原生确认框再执行；切换从托盘发起时打开状态窗口展示进度与结果。
  - 所有菜单仍在隐藏普通顶层窗口（非 `HWND_MESSAGE`）接收 `WM_COMMAND`，沿用已验证的 WinUI 消息泵分发机制。

## 5. 日志与隐私

- 只记三类事件：`account_capture_finished`、`account_switch_started`、`account_switch_finished`；字段仅 `profile_id`（哈希前 16 hex）、`result_code`、`ok`。
- 不记录完整邮箱、备注原文、界面提示文本、`Battle.net.config` 内容、令牌 base64/字节或 Cookie 内容；`Logger::sanitize` 原有的 `token`/`cookie`/`authorization` 键名与路径脱敏保持启用。

## 6. 测试证据与未完成的验收

### 已完成验证

1. **核心离线单测 `bnp_account_tests`（`tests/account_tests.cpp`，注册进 CTest）**：
   - MurmurHash2 固定参考向量（与上述 Python 参考实现对拍）、规范化与哈希值名一致性、`accountId` 稳定性、邮箱/手机号脱敏格式。
   - 列表查询 `read` 调用次数为 0（只查存在性）；收录只读该账号哈希槽位（不读 B 槽位或 `"DEADBEEF"` 无关槽位）；`accounts.json` 与 `.dat` 文件均不含完整邮箱明文，`.dat` 密文不含原始 token 字节；空别名保留原备注；无槽位收录失败且保留旧快照；已收录但不在当前 `SavedAccountNames` 的账号仍保留在列表中可切回。
   - 切换：游戏运行拒绝且零副作用；无快照拒绝；A→B 正常切换完成原账号轮换令牌自动刷新、配置目标置首与去重、`AutoLogin="true"`、其他配置字段原样保留且无 BOM、备份逐字节一致、目标槽位精确恢复、无关槽位不变、白名单 Cookie 删除且非白名单文件内容与 Cookie 秘密字符串不出现在任何状态文件中；B→A 切回能恢复 A 刷新后的令牌且 `SavedAccountNames` 不重复。
   - 失败关闭与回滚：配置备份目录不可建（被同名文件占用）时中止并重启原战网；战网无法退出时中止且不碰配置；注册表写失败时按字节回滚配置并重启战网；DPAPI 密文篡改拒绝；用同一 DPAPI 参数伪造“B 的登录名却引用 A 的槽位值名”的快照也被跨账号白名单拒绝。
2. **全量构建与 CTest**：`pwsh -File scripts/build.ps1`（官方依赖预检 + Ninja + 微软官方 MSBuild C++ XAML targets）构建通过，5/5 CTest 全部通过。
3. **真实 WinUI 冒烟（UIA）**：采用 `12-winui-migration.md` §6.3 已记录的本机 175% DPI 临时副本尺寸换算方法（仓库 `scripts/smoke-tray.ps1` 坐标常量未改，仅同步了按钮集合与 `AccountFeedbackText` 断言），在 `pwsh` 7 与 `powershell.exe` 5.1 下均完整通过：
   - 按钮集合恰为 6 个（`AccountCaptureButton`、`AccountSwitchButton`、`LogsButton`、`PauseButton`、`RescanButton`、`StartupButton`），`Header_*` 恰为 6 个且宽度不溢出，产品行 6 行，响应式列宽随窗口缩放，单实例、最小尺寸夹紧、`WM_CLOSE` 仅隐藏、菜单退出码 0 均通过。
   - 额外账号卡片检查（在临时副本中追加执行）：未收录时 `AccountSwitchButton` 在 UIA 中 `IsEnabled == false`；`AccountCaptureButton` 能打开含 `AccountCaptureDialogCombo` 的 `ContentDialog`，点击“取消”后对话框关闭，且 `state\accounts` 目录未被创建（取消零副作用）。
   - 测试前后 `Run` 注册表不变，用户真实 `%APPDATA%\Battle.net\Battle.net.config` 的修改时间与内容未被触碰，结束后无残留 `BNet-Patcher`、`Battle.net`、`Agent`、`Wow` 进程。
4. **体积**：最新干净发布目录 `build/native/app/` 实测 **1,897,129 字节（约 1.809 MiB，7 个文件）**，仍满足 2–8 MiB 研究预算；`BNet-Patcher.exe` 新增 `CRYPT32.dll` 导入，仍为 `/MT` 静态运行库，无 Frida/JS/WebView2 依赖。

### 环境观察与未验收项（明确边界）

- **本机环境历史基线漂移（与账号切换无关）**：本轮运行 `test-cli.ps1 -RequireLocalBaseline` 时，脚本硬编码的 2026-12 历史本机分类基线（仅 Retail/Titan 为 CN、其余 4 个为 KR 全球）与当前机器实时 Agent 数据不符——当前 6 个 WoW 产品在只读 `--scan` 中均为 `CN / PATCH`。按 `AGENTS.md` §3“历史本机基线不可硬编码到其他机器或当前状态”，未改动 `src/product.cpp` 识别逻辑或篡改数据迎合旧断言；`bnp_unit_tests` 的隔离夹具分类测试全部通过。同理未运行会启动临时真实 `Agent.exe` 并依赖旧 CN/Global 数量基线的 `smoke-agent.ps1`。
- **未完成的真实验收（不得写成已通过）**：
  - 未在开发机上对用户真实账号自动执行“保存凭据”或“切换”（不擅自重启用户战网或写入真实 `UnifiedAuth` 槽位）。
  - 仍需用户在正常使用时实机完成：账号 A 在战网登录并勾选“保持登录”→ 保存凭据 → 切换至已收录的账号 B → 保存 B → A/B 往返切换免密进入战网；并确认切换后 WoW 仍为 CN 区域、语言选择/安装正常且语言保护在新 Agent 会话自动重新生效。
  - 令牌被服务器吊销或跨地区账号（如 CN 与 KR 账号同时切换）的表现需在真实使用时观察；跨地区登录仍受战网自身登录区域设置与账号归属约束，本功能不修改 `LastLoginRegion`、`AllowedRegions` 等区域配置。
