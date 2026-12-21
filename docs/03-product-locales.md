# 产品识别与语言矩阵

研究日期：2026-12-21。数据来自本机 `.build.info`、Agent 官方 Product Config 缓存，以及官方 `us.version.battle.net` / `cn.version.battlenet.com.cn` versions 响应。

## 1. 当前正式服语言全集

当前 `WoW` Product Config：

- Build：`12.1.7.71586`
- BuildConfig：`33705b012b953d21be161436f5bdec70`
- ProductConfig：`53020d32e1a25648c8e1eafd5771935f`

`all.config.supported_locales`：

```text
enUS  English (US)
esMX  Español (Mexico)
ptBR  Português (Brazil)
deDE  Deutsch
esES  Español (Spain)
frFR  Français
itIT  Italiano
ruRU  Русский
koKR  한국어
zhTW  繁體中文
zhCN  简体中文
```

`display_locales` 包含同一集合，仅顺序不同。

`enGB` 不是独立安装语言；当前 `replacement_locales` 将 `enGB` 映射到 `enUS`。`enCN / enSG / enTW / ptPT` 也有替代映射，不应误当作额外语言包。

上述 11 种是正式服当前官方配置的研究事实，**不是 Titan 的自动同步来源**。

**Titan 使用固定 10 种语言，明确删除 `itIT`：**

```text
enUS, esMX, ptBR, deDE, esES, frFR, ruRU, koKR, zhTW, zhCN
```

该列表写死在程序策略中，不联网获取，不随正式服配置自动变化。

## 2. 官方产品配置结构

### Titan 当前形式

```text
all.config.product           = wow_classic_titan
all.config.supported_locales = [zhCN]
all.config.display_locales   = [zhCN]
cn.config                    = 无额外限制
```

需要扩展顶层有效语言集合。

### Retail、Classic、Era、Forever 常见形式

顶层已经列出全部语言，但存在：

```text
cn.config.display_locales = [zhCN]
cn.config.extra_tags      = [Alternate]
```

因此仅扩展顶层数组不足以解除所有中国客户端限制。必须处理有效 CN 合并结果，同时保留 `Alternate` 等其他配置。

### Anniversary

当前缓存的 `wow_anniversary` 顶层列出 10 种语言，未见 `cn.config.display_locales` 限制。未来若出现 CN 专用覆盖，应由通用策略处理，而不是写死“Anniversary 永远无限制”。

## 3. 语言集合对照

| Product Config product | 全局支持语言数 | 当前全局集合特征 | 中国限制形式 | 目标策略 |
|---|---:|---|---|---|
| `WoW` | 11 | 含 `itIT` | `cn.config.display_locales=[zhCN]` | 恢复自身 11 种 |
| `WoWT` / `wowxptr` | 11 | 含 `itIT` | 按有效配置判断 | PTR/Beta 只读，永不修改 |
| `wow_classic` | 10 | 不含 `itIT` | `cn.config.display_locales=[zhCN]` | 恢复自身 10 种 |
| `wow_classic_era` | 10 | 不含 `itIT` | `cn.config.display_locales=[zhCN]` | 恢复自身 10 种 |
| `wow_anniversary` | 10 | 不含 `itIT` | 当前未见 CN 覆盖 | 全球版跳过；未来 CN 限制按自身集合恢复 |
| `wowf` | 10 | 不含 `itIT` | `cn.config.display_locales=[zhCN]` | 恢复自身 10 种 |
| `wow_classic_titan` | 1 | 仅 `zhCN` | 顶层直接单语言 | 固定 10 种，不含 `itIT`，不自动获取 |

注意：语言数量是配置研究结论，不等于已经在每个产品的每个构建中完成资源下载验证。

## 4. 本机当前安装快照

| 安装目录 | Agent/Build 产品 | 当前版本 | 活动区域 | 关键构建标签 | 应否处理 |
|---|---|---|---|---|---|
| `retail` | `wow` | 12.1.7.71586 | cn | `CN?` | 是，中国客户端 |
| `classic_titan` | `wow_classic_titan` | 3.80.2.71312 | cn | `CN?` | 是，中国客户端 |
| `classic` | `wow_classic` | 5.5.4.71317 | kr | `KR?` | 否，全球版 |
| `classic_era` | `wow_classic_era` | 1.15.9.71313 | kr | `KR?` | 否，全球版 |
| `anniversary` | `wow_anniversary` | 2.5.6.71321 | kr | `KR?` | 否，全球版 |
| `forever` | `wowf` | 1.60.1.71542 | kr | `KR?` | 否，全球版 |

所有全球版条目也可能包含 `acct-CHN? / geoip-CN?`，这正好证明账号和地理标签不能用于中国客户端判定。

## 5. UID 与产品代码不是同一命名空间

已观察到：

- Retail Agent UID 为 `wow`，Product Config product 为 `WoW`。
- Anniversary Agent UID 为 `wow_classic_anniversary`，Build/Product Config 可为 `wow_anniversary`。
- PTR 产品也存在独立 UID 和 Product Config product。

正式程序必须维护经过验证的映射，并以安装目录、Build Key 和 Agent 状态交叉验证。不能简单把所有字符串转小写后当作同一 UID。

## 6. 动态发现原则

首版不应把上表当作永久硬编码名单。

启动时：

1. 枚举已安装 WoW 产品及 Build Key。
2. 识别活动构建是否为中国构建。
3. 读取对应 Product Config 的有效合并结果。
4. 根据产品策略计算语言集合。
5. 全球版直接跳过。
6. PTR/Beta 产品仅记录身份和状态，策略固定为只读跳过。
7. 新正式产品先进入“未支持/待验证”，不默认修改。

## 7. 已解决：共享 Build Key 与区域标签

官方 versions 元数据确认，Retail、Classic、Era、Anniversary、Forever 的 CN、US、EU、KR、TW 当前可共享同一 BuildConfig、CDNConfig 和 ProductConfig。Build Key 标识构建内容，不标识安装区域。

最终标签由活动区域、有效 Product Config 区域覆盖、平台和语言选择共同生成：`cn.config.extra_tags` 可产生 `Alternate`，有效语言集合及用户安装选择影响语言标签。因此共享 Build Key 不妨碍按 `.build.info` 的活动 `CN?` 分类，也不要求修改 BuildConfig。完整证据见 `07-research-findings.md`。

## 8. 语言掩码与用户移除的静态结论

当前 Agent 的语言向量元素包含文本/语音掩码：通用项为 `3`，语音项为 `2`，文本项为 `1`。有效显示语言向量会被拆成 `display_locales`、文本支持列表和语音支持列表，因此保护逻辑必须保留掩码，不能只复制语言代码。

更新验证函数单独读取已安装集合，只遍历已安装项并检查其是否存在于有效支持集合、掩码是否兼容；没有把支持但未安装项补回已安装集合的逻辑。扩展支持集合不等于强制安装全集，策略也不得修改 installed/selected 集合。详见 `08-late-attach-research.md`。

## 9. 暂缓逐产品实测

以下事项需要真实战网操作、用户参与或可能产生大量下载，本轮研究暂缓：

- 每种语言是否在该产品的文本和语音 NGDP 标签中均有可下载资源。
- 战网是否把全部语言同时显示为文本和语音选项。
- 用户主动取消某语言后，更新计划是否正确移除且不被保护逻辑重新添加。
- Titan 使用固定 10 种语言后，所有文本/语音资源是否均可从其官方 CDN 获取。
- 真实新 Build 发布后，正常补丁和语言标签保持。
