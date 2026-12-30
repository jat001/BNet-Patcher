# 技术路线与架构

状态：原生内存引擎与 WinUI 3 界面迁移均已实现并通过本轮测试。2026-12-22 复核后目标定为全 C++ 原生 Agent 插件与 WinUI 3 共享 Runtime，详见 `10-native-winui-reassessment.md`；实现与测试证据见 `11-native-engine-migration.md` 和 `12-winui-migration.md`。提交 `2ece858` 的 Frida/Win32 实现及验证记录仅作回退。

## 1. 目标实现栈

- **x64 C++23 控制器 + x86 C++ Agent 插件**；原生函数拦截库静态链接，优先验证 Microsoft Detours。
- **WinUI 3 + C++/WinRT + XAML** 状态窗口（已实现，位于 `ui/`）；托盘和单实例消息桥继续使用 Win32（`src/tray.cpp`），与 WinUI 共享主 UI 线程消息泵。
- 使用未打包、依赖共享 Windows App SDK 1.8 Runtime 的部署，不复制完整 WinUI 运行时到应用目录。
- 最终移除 frida-core、JavaScript 钩子和脚本生成层，不引入 C#/.NET 应用层。
- C++ 继续负责 PE 签名、模块基址、架构差异、原生注入、策略和错误诊断。

选择原生插件是为了消除约 98.80 MiB 的 Frida 静态基线，同时保留进程内函数包装和安全向量操作。选择 WinUI 3 是为了现代、可调整大小和响应式的界面；两者是独立迁移，必须先验证原生内存引擎再更换 UI。

## 2. 进程与模块

```text
WinUI 3 Window / 原生托盘
        |
Controller / 单实例与生命周期
        |
Process Watcher ---- Native Agent Session Manager
        |                    |
Product Discovery      x86 C++ Plugin（每 Agent 一个）
        |                    |
Install & Build        Version Adapter / 签名校验
        |                    |
Policy Engine <------- Product Config Hook
        |
State Store / Logger / Backup Manager

Account Switcher（src/accounts.*，Controller 调用，UI 通过 snapshot 与任务接口交互）
```

### Account Switcher（2026-12-29 新增）

负责战网账号凭据密文槽位快照与切换，边界与流程见 `06-decisions.md` L 节和 `13-account-switching.md`：

- 令牌库抽象（生产为 HKCU `UnifiedAuth` 注册表，测试注入内存实现）与进程/启动钩子抽象，保证单元测试不接触真实注册表和用户战网文件。
- 只读写账号自身的 `UnifiedAuth` 值名槽位（值名 = 登录名规范化 UTF-8 的 MurmurHash2 8 位 hex），从不解密令牌内容；只删除公共目录白名单 `Cookies*` 文件，不读取不备份。
- 快照外层以当前用户 DPAPI（`CRYPTPROTECT_UI_FORBIDDEN`）加密存放于 EXE 目录 `state/accounts/`，索引文件只存脱敏信息。
- 支持删除已保存账号快照（`deleteAccountSnapshot`）：仅删除 `state/accounts/<profileId>.dat` 并更新 `accounts.json`（严格校验 `profileId` 为 16 位小写 hex，索引损坏时失败关闭），完全不触碰注册表 `UnifiedAuth`、`Battle.net.config` 或战网进程；切走自动刷新只刷新已存在有效快照的原账号，不为未收录或已删除账号自动创建快照。

### Controller

负责配置、单实例、托盘状态和协调，不直接实现二进制细节。

### Process Watcher

- 首版可低频轮询 + 进程缓存，避免为了“实时”引入管理员驱动或 ETW 权限。
- 只接管正式主 Agent：路径位于当前 Agent 版本目录，命令行带 `--session=`。
- 不接管临时研究 Agent、AgentHelper 或其他产品进程。
- 发现新 Agent 后先校验哈希和架构，再附加。

### Native Agent Session Manager

- 每个 Agent PID 一个原生会话。
- 处理 x86 插件提取与校验、跨位数注入、共享内存消息、卸载、看门狗和断线。
- x64 控制器必须解析远程 x86 模块与导出地址，不能使用本机 x64 `LoadLibraryW` 地址。
- detach 后等待活动钩子调用归零再卸载；失败时不得强行释放插件代码。
- Agent 更新或重启后重新计算适配，不复用旧地址。

### Product Discovery

组合以下来源：

- Agent 产品 UID 和安装目录；
- 安装目录 `.build.info` 的 Product、Branch、Build Key 和 Tags；
- Product Config 的 `all.config.product`；
- 必要时的 WoW 产品别名表。

不能只靠 UID：例如 Agent UID、Build Info Product 与 Product Config Product 可能不同，如 `wow_classic_anniversary` / `wow_anniversary`。

### Policy Engine

输出每个有效产品配置的决策：

```text
PATCH(product, locale_set, reason)
SKIP_GLOBAL(product, reason)
SKIP_READ_ONLY(product, reason)
SKIP_UNKNOWN(product, reason)
ERROR(product, reason)
```

策略必须能同时应用于多个产品，不能保存“当前唯一产品”的全局状态。

### Version Adapter

当前原型使用固定 RVA。2026-12-21 至 2026-12-22 的静态研究已在 Agent 9922 上找到根配置解析、覆盖配置解析、语言合并 helper、有效显示语言读取和已安装语言验证函数的唯一通配符签名；通用 append 序言不唯一，应从已验证 helper 的相对调用解析目标。详见 `07-research-findings.md` 和 `08-late-attach-research.md`。

正式程序分三层：

1. 已知 Agent SHA-256、架构和签名包作为入口门槛。
2. 用唯一签名定位函数，再验证函数序言、相对调用、关键字符串引用和结构布局。
3. 运行时始终使用实际模块基址加动态求得的 RVA；禁止固定绝对虚拟地址。

其他 Agent 版本必须重新取样和验证。签名匹配成功不能替代结构校验，未知版本不得复用旧偏移。

## 3. 配置修改点

推荐修改 **Agent 完成 Product Config 解析/合并后的 ProductConfiguration**，而不是：

- TLS/HTTP 中间人；
- 本地反向代理；
- 修改 CDN 文件；
- 修改官方 hash 对应的缓存内容；
- 仅修改 `/game` HTTP 响应。

原因：

- 更新计划使用 Agent 内部 ProductConfiguration，仅改 API 响应不能阻止语言删减。
- 当前 Agent 9922 的启动缓存配置也经过 JSON 根配置解析；晚附加看不到事件是因为初始解析已结束，不能笼统解释为缓存必然绕过 JSON。
- 修改完整解析后的对象可同时覆盖网络配置和当前版本的启动缓存配置。
- 无需处理认证、TLS 分片、压缩或 CDN hash。

当前版本采用“配置对象层 + 有效输出层”的双层保护：

1. 完整配置解析返回：处理产品身份和完整支持语言集合。
2. 区域/语言/安装覆盖配置解析返回：处理 `cn.config.display_locales` 等有效覆盖，同时保留 `Alternate` 等其他字段。
3. 有效显示语言读取返回：保护每次新建的临时输出向量。该输出同时生成 `display_locales`、文本/语音支持列表，并进入更新验证，适用于晚附加且不需要扫描或改写现存对象。

前两层让后续内部配置副本继承修改；第三层保证晚于初始解析附加时仍能按产品应用同一策略。已经是目标集合时必须幂等，不重复追加。

当前版本的语言合并 helper 还有游戏语言设置调用点，不能不加区分地统一修改。未来版本若引入其他缓存格式或无法验证有效输出读取点，必须单独研究和签名；未知版本失败关闭。函数关系、对象布局和动态验证证据见 `07-research-findings.md`、`08-late-attach-research.md`。

## 4. CN 与全球版识别

不能依据以下条件单独判断中国客户端：

- Battle.net 登录地区；
- `acct-CHN?`；
- `geoip-CN?`；
- WTF `portal=CN`；
- 产品 UID 相同。

当前全球构建也可能带 `acct-CHN? / geoip-CN?`。

建议按优先级判断：

1. 活动 `.build.info` Tags 是否包含 `CN?`；包含其他区域标签且不含 `CN?` 的，判定全球版。
2. Branch、CDN Hosts 和 Product Config 的 CN 分支作为交叉验证。Build Key 只用于核对构建一致性，不能区分 CN/Global，因为多个区域可共享同一 Build Key。
3. 可执行文件版本信息中的 `China Release` 只作辅助，不作为唯一依据。
4. 信息不足或相互矛盾时跳过并报状态，不猜测。

对尚未安装的产品，可依据 Agent 选择的有效区域和 Product Config 的 CN 合并结果判断；不得因为同 UID 的全球安装存在而误判。

## 5. 语言策略

### Titan

目标语言集合是程序内置、经用户确认的固定列表：

```text
enUS, esMX, ptBR, deDE, esES, frFR, ruRU, koKR, zhTW, zhCN
```

明确要求：

- 不包含 `itIT`；
- 不读取或同步正式服在线语言列表；
- 不因正式服新增、删除或重命名语言而自动变化；
- 离线行为与在线行为一致；
- 只有用户确认后的程序更新才能修改该列表；
- 使 Titan 的有效支持语言和有效显示语言结果均为上述固定集合；通用语言项使用 `mask=3`，同时支持文本和语音。
- 若 Agent 用备用对象或空 vector 表示“与支持语言相同”，允许保留该内部表示，不强制创建冗余向量；`+0x2DC` 的备用对象不得误按普通 vector 读写，详见 `11-native-engine-migration.md`。

### 其他中国 WoW 客户端

使用该产品自身未受 CN 覆盖前的官方语言集合：

- 通常取 `all.config.supported_locales`；
- 同时校验 `all.config.display_locales`；
- 恢复有效 CN 配置中的语言显示和支持列表；
- 从该产品自身 supported 向量复制语言及文本/语音掩码，不能只复制字符串，也不能把仅文本或仅语音项擅自提升为通用项；
- 不把 Titan 的固定 10 种语言硬套到 Classic 产品。

### PTR/Beta

只读识别和状态展示，策略结果固定为 `SKIP_READ_ONLY`。不得为其安装修改钩子，即使检测到 CN 限制也不得修改。

### 全球版

不修改任何语言向量。状态页显示“全球版，跳过”。

## 6. 配置缓存与重连

当前版本已在启动前附加场景验证：已有缓存中的完整产品配置经过公共 JSON 根解析器，根解析返回后的语言修改会进入后续 ProductConfiguration 副本，无需重连，磁盘官方缓存哈希不变。

如果控制器晚于 Agent 初始解析附加，已经存在的配置对象不会自动重新经过根解析入口。当前 Agent 9922 已验证可在有效显示语言读取函数返回后保护临时输出；该输出同时供界面三字段和更新验证使用，因此正常晚附加不需要重连，也不需要扫描或改写现存对象。第一次目标产品读取发生前，状态为“已接管，等待产品状态读取”。

首版不采用高风险的全内存猜测性扫描和改写。只有在已适配版本中确认对象层与有效输出层都无法覆盖、且仍属于签名允许的后备流程时，才使用受控重连：

1. 确认游戏未运行且 Agent 空闲；
2. 结束 Agent；
3. 只备份目标产品的官方 Product Config 缓存；
4. 校验备份哈希后删除原缓存；
5. 由 Battle.net 正常重连；
6. Agent 从官方源重新下载相同配置，钩子在解析后生效。

重连必须满足：

- 不中断游戏或更新；
- 每个 Agent 会话最多自动重连一次；
- 备份失败或空闲状态无法确认时不重连；
- 跨卷备份使用复制 + 哈希校验 + 删除，不能用同卷 rename；
- 只处理目标 WoW 产品，不清空整个 Agent 缓存；
- 未知 Agent 版本不得借重连尝试旧签名或旧偏移。

## 7. 更新兼容性

- 不屏蔽 `/update`、NGDP 或版本刷新。
- Product Config 修改后，NGDP 根据扩展后的语言集合生成标签。
- 用户主动减少安装语言时，应生成对应的用户选择标签，不应被策略强制重新安装。当前版本的更新验证静态逻辑只遍历已安装集合并检查其是否受支持，不会把支持但未安装项自动补回；策略不得修改 installed/selected 集合。真实移除和重装仍需端到端验收。
- 新游戏版本发布时必须验证：Build Key 更新、语言标签保留、正常补丁完成。
- 新 Agent 版本发布时，未知版本保持未保护并提示适配。

## 8. 安全与隐私

- 不读取 Cookie 内容、不保存密码或明文令牌，不拦截认证网络流量；账号切换仅在上述豁免范围内原样存取 `UnifiedAuth` DPAPI 密文槽位并仅删除公共会话 Cookie 缓存文件。
- 账号切换快照与备份存放在便携目录 `state/accounts/` 与 `backups/`，索引与日志均脱敏。
- 正式运行不需要抓包或读取认证日志。
- 日志只记录非敏感产品配置状态。
- 备份文件仅包含公开 Product Config，不包含账号信息。
- 所有运行时修改限定在 Agent 进程。
- 对 Wow 游戏进程零注入、零文件修改。

## 9. 技术风险

- Agent 没有公开稳定的内部 ABI，版本适配是主要维护成本。
- Windows/战网完整性级别差异可能导致附加失败。
- 原生插件注入、跨位数导出解析、Detours 会话和卸载异常必须能恢复，不能让托盘程序随之退出。
- 配置对象布局若改变，签名校验必须失败关闭。
- 语言“显示支持”和 CDN 实际资源可用性仍需逐产品验证。
