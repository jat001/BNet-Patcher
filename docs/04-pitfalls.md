# 已踩过的坑与证据

本文件记录研究过程中已经验证的失败路线，避免后续重新走弯路。

## 1. 启动参数、WTF 与登录

### 直接启动与战网启动不是同一路径

已验证：

- 同一个 China Release `WowClassic.exe` 直接启动时，WTF 的 `textLocale=enUS` 可以显示英文，并流式下载缺失数据。
- 直接启动不能替代正常 Battle.net 认证。
- 战网启动命令仅为：
  `-launcherlogin -initialgamemode=standard -uid wow_classic_titan`，没有语言参数。
- `-locale`、`-gluescriptFile` 等路线无效；`-config` 干扰正常配置保存。

结论：不要再研究隐藏语言命令行或替换全球 EXE。

### WTF 不是战网启动时的最终来源

ProcMon 时间线证明：

1. Battle.net 先写 `HKCU\...\Launch Options\WoW\LOCALE` 和 `LOCALE_AUDIO`。
2. 随后创建 WowClassic。
3. 游戏先读取 WTF。
4. 约 18ms 后读取上述注册表值。
5. 更晚才首次连接 Agent。

因此 WTF 直启有效、战网启动被覆盖并不矛盾。正式方案已删除注册表钩子，因为 Product Config 修正后战网可原生管理语言。

## 2. Agent API 与代理

### Agent.dat 是端口发布文件

当前内容就是回环 HTTP 端口，游戏和战网都会读取。端口和 PID 都是动态值，不能写死。

### 外部反向代理会改变调用进程身份

普通 Python 代理转发后，真实 Agent 看到上游连接属于 Python，而不是 WowClassic/Battle.net，返回 401。

另外：

- 临时 `--internalclienttools` Agent 的令牌不能被正常主 Agent 接受。
- 正常 Agent 的 API 会话还会随 Battle.net 接管变化；外部进程即使拿到日志中的值，也可能继续得到 401。
- 游戏 POST 的 Authorization 不能写入日志。

结论：正式方案不依赖外部代理，也不需要 API 令牌。

### 游戏 POST 是结果，不是最初原因

完整 Npcap 抓包显示游戏的 Agent 会话约 0.5 秒：

- `GET /agent`
- `GET /game/wow_classic_titan`
- 多个 `selected_locale / selected_asset_locale / region` POST
- `DELETE /agent`

Header 中没有隐藏语言字段。只改这些 POST 可以让 Agent 接受英文，但不能保证游戏启动语言或安装计划正确。

## 3. 响应改写与状态一致性

曾只修改 `/game` 响应中的支持语言或 `selected_*`，出现：

- Battle.net 缓存状态与 Agent 内部状态不一致；
- 重复 `/update`；
- 更新计划仍按 `zhCN` 标签执行；
- 额外语言被移除。

结论：必须修改 Agent 用于生成更新计划的内部 Product Configuration，不能只改展示响应。

## 4. 禁用更新不是解决方案

尝试设置 Titan：

```text
AutoUpdate=false
DownloadAllUpdates=false
UserPausedUpdate=true
```

这会掩盖问题并影响正常游戏更新，已全部撤销。正式方案不采用。

## 5. Product Config 与 Channels 缓存

### 自定义版本源和 CDN 路线无效且副作用大

曾尝试本地 versions/CDNs、自定义 Product Config、测试 UID 和安装源。当前 Agent 优先使用 TACT Channels，并且已有产品数据库/缓存会覆盖实验配置。

这些实验还导致测试条目出现在战网下载列表中，已全部移除。未来不得再创建测试 UID。

### 晚附加没有事件不等于缓存绕过 JSON

早期曾根据晚附加后没有 JSON 钩子事件，推测 Agent 可从 Channels 缓存或 protobuf 直接创建配置、完全不经过 JSON 解析。2026-12-21 的启动前动态跟踪修正了这一解释：Agent 9922 的本机 31 份已有产品配置在启动时全部经过同一 JSON 根配置解析器。

因此需要区分：

- **网络/TLS 观察**仍不足以覆盖本地缓存初始化；
- **启动前安装的配置根解析钩子**可以覆盖当前版本的缓存初始化；
- **晚附加**错过初始解析后，不会因为钩子已安装而自动重放；
- 未来版本是否引入其他缓存格式必须另行验证，不能外推。

原型对晚接管采用备份目标 Product Config 缓存并让 Agent 空闲重连的后备方案。新研究已验证：先于 Agent 启动时，根解析返回后的修改可进入后续内部配置副本，无需重连；晚附加时也可通过有效显示语言返回后的按需输出保护覆盖界面与更新验证，当前版本正常晚附加不再需要默认重连。详见 `07-research-findings.md` 和 `08-late-attach-research.md`。

### 缓存不能跨卷 rename

C 盘 Agent 缓存到 D 盘备份时，`Path.replace()` 失败。正确方式是：

1. 复制；
2. 校验源与备份哈希；
3. 删除原文件。

正式程序可能跨任意盘符，必须考虑。

## 6. 安装完成判断

曾使用额外参数启动临时 Agent，出现：

- 传输进度已到 100%；
- `/update` 为 `state=1004`；
- `.build.info` 已写入语言标签；
- 但 `/game` 的 `download_complete` 和 `patch_application_complete` 仍长期为 false。

后续严格按已成功的原始流程执行，才得到两个完成标志均为 true。

结论：

- 下载字节完成不等于安装元数据完成。
- 不应只看网络/磁盘占用。
- 正式程序不主动安装语言，避免把这套状态机暴露给用户；由战网 UI 管理。

## 7. 进程内观察与注入

### Wow 游戏进程不应成为目标

曾在 CREATE_SUSPENDED 游戏进程上附加 Frida，出现无法附加并导致启动崩溃。后来改用 Npcap 和 Agent 日志完成研究。

最终技术路线不需要注入 Wow 进程，也不再尝试该路线。

### Battle.net 注册表钩子已删除

原型曾用 Frida 修改注册表写入验证启动链路，遇到：

- 替换字符串内存生命周期错误；
- 完整 key 路径过滤失效；
- 影响其他产品的潜在范围问题；
- 与战网原生语言设置重复。

Product Config 方案跑通后，该功能已完全移除。

## 8. ProcMon 使用

未过滤的 ProcMon 捕获在短时间生成约 1.5GB 和 2.15GB 文件。正式诊断必须：

- 使用进程、路径和操作过滤；
- 限制时长；
- 只导出相关事件；
- 删除原始大文件；
- 不输出敏感注册表值。

## 9. 二进制钩子细节

### ASLR 与版本适配

不能保存绝对地址。当前原型使用模块基址 + RVA，并验证 Agent SHA-256 和函数序言。

曾把磁盘中的静态地址字节当作运行时固定值，忽略了重定位，导致签名校验失败。运行时校验应忽略可重定位字段，或从当前进程重新解析。

### C++ vector 不能伪造内存

Agent 内部语言列表为特定布局的 vector/string 结构。手工分配伪 vector 会在 Agent 析构时造成堆错误。

原型使用 Agent 自身 append 函数，并只构造短字符串输入，避免不兼容的堆所有权。后续研究确认每个元素还包含文本/语音掩码；追加或复制时必须保留该字段，不能只恢复语言字符串。

### 产品过滤必须精确

曾通过扫描配置对象中的字符串判断是否 Titan，会把其他对象误识别为 Titan。最终使用 ProductConfiguration 起始的产品字段，并校验调用点。

未来多产品支持必须沿用精确身份判断，不能靠“内存里出现过某产品名”。

### 生命周期和错误恢复

常驻 Python 控制器曾因空 API 响应和战网退出而异常退出。正式程序必须：

- 对进程退出、空响应、Frida 回调晚到和会话分离分别处理；
- 不让单个 Agent 错误终止整个托盘程序；
- 退出时清理状态文件并卸载钩子。

## 10. 抓包与敏感信息

Agent 应用日志只有请求 body 和响应，不是完整网络抓包。Npcap + `dumpcap` 的 `\Device\NPF_Loopback` 可获得完整 TCP/HTTP。

原始 PCAP 含本机认证信息，不应公开分享。正式工具不生成 PCAP，日志只保留脱敏状态。

## 11. 当前已验证的成功路径

1. Agent 获取官方 Product Config，官方 hash 和 CDN 不变。
2. 解析后仅修改 Titan 的 `supported_locales` 和 `display_locales`。
3. 战网原生界面显示安装语言、文本和语音选项。
4. 战网正常更新生成多语言 NGDP 标签。
5. 游戏启动、退出和后续版本刷新后：
   - `installed_locales` 保持；
   - `supported_text_languages / supported_speech_languages` 保持；
   - `download_complete / patch_application_complete` 为 true；
   - 不再出现强制缩回中文的 NGDP 计划。
