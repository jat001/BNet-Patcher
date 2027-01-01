# 产品识别与语言策略规范

## 1. 产品发现流水线

产品发现器（`src/product.*`）以纯只读方式组合三类本地数据源，不扫描全盘，也不读取战网账号凭据：

1. **Agent 产品数据库**（默认 `C:\ProgramData\Battle.net\Agent\product.db`）：解析 Protobuf 记录，提取已注册产品 `uid`、构建产品代码、安装目录、活动区域以及当前 `installed_locales`。
2. **客户端构建清单**（`<安装目录>\.build.info`）：解析活动行（`Active = 1`）的 `Branch`、`Build Key`、`CDN Hosts`、`Tags`、`Version` 与 `Product` 字段。
3. **官方 Product Config 缓存**（默认 `C:\ProgramData\Battle.net\Agent\data\cache`）：解析对应产品的 JSON 配置，提取 `all.config.product`、`all.config.supported_locales`、`all.config.display_locales`、`cn.config.display_locales` 与 `cn.config.extra_tags`。

### 1.1 UID 与产品代码命名空间消歧

Agent `uid`、`.build.info` 中的 `Product` 与 Product Config 中的 `all.config.product` 属于不同命名空间，不能简单将字符串转小写后视为同一标识符：

| 产品类别 (`ProductKind`) | Agent `uid` 示例 | `.build.info` / Product Config `product` 示例 |
|---|---|---|
| `Retail` | `wow` | `wow` / `WoW` |
| `Classic` | `wow_classic` | `wow_classic` |
| `Era` | `wow_classic_era` | `wow_classic_era` |
| `Anniversary` | `wow_classic_anniversary` | `wow_anniversary` |
| `Forever` | `wowf` | `wowf` |
| `Titan` | `wow_classic_titan` | `wow_classic_titan` |
| `PTR` | `wow_ptr` / `wow_classic_ptr` 等 | `wowt` / `WoWT` / `wowxptr` 等 |
| `Beta` | `wow_beta` / `wow_classic_beta` 等 | `wow_beta` 等 |

发现器通过经验证的别名映射表（`identifyProduct` / `canonicalProduct`）结合安装目录、Build Key 与 `Branch` 字段交叉核对产品身份；若各数据源指示的产品类别相互冲突，立即标记 `product_identity_conflict` 并失败关闭。遇到尚未纳入识别表的全新产品 UID 时归类为 `Unknown` 并跳过，不默认修改。

## 2. 区域判定与共享 Build Key 语义

### 2.1 中国客户端（CN）判定优先级

1. **核心判据**：活动 `.build.info` 的 `Tags` 字段必须包含构建区域标签 `CN?`。
2. **全球版排除**：`Tags` 包含其他区域构建标签（如 `US?`、`EU?`、`KR?`、`TW?`）且不含 `CN?` 时，明确判定为 `Global`（全球版）并跳过。
3. **交叉验证**：结合 `Branch`、`CDN Hosts` 与 Product Config 中的区域分支一致性进行核对；可执行文件资源中的 `China Release` 仅作辅助信息，不单独作为判定依据。
4. **失败关闭**：`.build.info` 缺失、格式损坏或区域信号相互矛盾时，分类为 `Unknown`（诊断码 `missing_or_invalid_build_info` 或 `region_not_confirmed`），绝不猜测修改。

### 2.2 明确禁止的误判依据

以下字段在跨区登录或共享构建下均可能出现于全球版客户端，**严禁单独用于判定中国客户端**：

- **账号与地理位置标签**（`acct-CHN?`、`geoip-CN?`）：使用中国战网账号或在中国网络环境下运行全球版客户端（如 KR/TW/US 构建）时，`.build.info` 同样会写入 `acct-CHN?` 与 `geoip-CN?`。
- **战网登录地区或游戏 `WTF/Config.wtf` 中的 `portal=CN`**。
- **产品 UID 相同**（除当前仅存在于中国区的 `wow_classic_titan` 外，其余 WoW 产品全球各区共用同一 UID）。
- **共享 Build Key / BuildConfig / ProductConfig 哈希**。

### 2.3 共享 Build Key 与 NGDP 标签生成机制

官方 Ribbit/Versions 元数据证实：除 `wow_classic_titan` 仅存在 `cn` 区域行外，`wow`、`wow_classic`、`wow_classic_era`、`wow_anniversary` 与 `wowf` 在 `us`、`eu`、`cn`、`kr`、`tw` 等区域行中经常**完全共享同一 `BuildConfig`、`CDNConfig`、`BuildId` 与 `ProductConfig` 哈希**。

- `BuildConfig` 仅描述构建内容清单（编码表、安装清单与 VFS 结构），不包含安装区域身份。
- 客户端的最终 `.build.info` 与 NGDP 更新标签由 Agent 根据**活动安装区域 + 有效 Product Config 区域覆盖 + 平台标签 + 用户已选安装语言**动态合成（例如 `cn.config.extra_tags` 产生 `Alternate` 标签）。
- 因此，Build Key 只可用于核对构建一致性，不能用于区分 CN 与全球版；扩展有效语言集合也无需修改 `BuildConfig`、`CDNConfig` 或官方缓存哈希。

## 3. 官方配置限制形态与按产品语言策略

### 3.1 官方 Product Config 语言字段结构

官方 WoW Product Config 存在两类截然不同的中国区语言限制形式：

1. **顶层单语言型（`wow_classic_titan`）**：
   - `all.config.supported_locales = ["zhCN"]`
   - `all.config.display_locales = ["zhCN"]`
   - `cn.config` 无额外语言覆盖。
   - 仅处理区域覆盖层无法解除其限制，必须在完整配置层与有效输出层将有效语言集合扩展为目标列表。
2. **区域覆盖缩减型（`WoW`、`wow_classic`、`wow_classic_era`、`wowf` 等常见形态）**：
   - `all.config.supported_locales` 与 `all.config.display_locales` 已列出该产品的完整全球语言集合（例如正式服 `WoW` 为含 `itIT` 的 11 种语言，经典怀旧系列通常为不含 `itIT` 的 10 种语言）；
   - `cn.config.display_locales = ["zhCN"]` 将中国区有效显示与可选语言强制缩减为仅简体中文，同时 `cn.config.extra_tags = ["Alternate"]` 提供中国区专用构建标签。
   - 仅扩展顶层 `all.config` 无法解除 `cn.config` 合并覆盖；必须在处理覆盖层与有效输出时恢复完整语言列表，同时**完整保留 `extra_tags: ["Alternate"]` 等非语言 CN 配置字段**，严禁做整对象替换式清理。

注：`replacement_locales` 中的区域别名映射（如 `enGB -> enUS`、`enCN / enSG / enTW -> enUS`、`ptPT -> ptBR`）属于替代映射而非独立安装语言包，不得误当作额外语言项。

### 3.2 各产品策略对照矩阵

| Product Config `product` | 官方顶层语言集合特征 | 典型 CN 限制形式 | 策略动作 (`PolicyAction`) | 目标语言集合来源 |
|---|---|---|---|---|
| `WoW` (Retail) | 11 种（含 `itIT`） | `cn.config.display_locales = [zhCN]` | CN: `Patch`<br>Global: `SkipGlobal` | 复制产品自身 `all.config.supported_locales` 及原掩码 |
| `wow_classic` | 通常 10 种（不含 `itIT`） | `cn.config.display_locales = [zhCN]` | CN: `Patch`<br>Global: `SkipGlobal` | 复制产品自身 `all.config.supported_locales` 及原掩码 |
| `wow_classic_era` | 通常 10 种（不含 `itIT`） | `cn.config.display_locales = [zhCN]` | CN: `Patch`<br>Global: `SkipGlobal` | 复制产品自身 `all.config.supported_locales` 及原掩码 |
| `wow_anniversary` | 通常 10 种（不含 `itIT`） | 视有效配置而定 | CN: `Patch`<br>Global: `SkipGlobal` | 复制产品自身 `all.config.supported_locales` 及原掩码 |
| `wowf` (Forever) | 通常 10 种（不含 `itIT`） | `cn.config.display_locales = [zhCN]` | CN: `Patch`<br>Global: `SkipGlobal` | 复制产品自身 `all.config.supported_locales` 及原掩码 |
| `wow_classic_titan` | 仅 `zhCN`（1 种） | 顶层直接单语言 | CN: `Patch` | 程序内置固定 10 语言集合（全部 `mask=3`） |
| `WoWT` / `wowxptr` / Beta | 视测试分支而定 | 视有效配置而定 | `SkipReadOnly` | 空（永不修改） |
| 未知产品 | 未知 | 未知 | `SkipUnknown` / `Error` | 空（失败关闭） |

### 3.3 Titan 固定语言集合规范

`wow_classic_titan` 严格使用以下程序内置的 10 种语言有序集合（明确排除 `itIT`）：

```text
enUS, esMX, ptBR, deDE, esES, frFR, ruRU, koKR, zhTW, zhCN
```

约束规则：

- 所有语言项统一使用通用能力掩码 `mask = 3`（同时支持文本与语音）；
- 不联网读取或同步正式服（Retail）在线配置，不因正式服新增、删除或重命名语言而自动变化；
- 离线与在线行为完全一致；仅在经用户确认的程序版本更新中才可变更此内置集合。

### 3.4 其他中国 WoW 客户端语言恢复规范

- 动态读取该产品自身未受 CN 覆盖前的 `all.config.supported_locales`，并与 `all.config.display_locales` 校验集合一致性（不一致或为空时返回 `official_locale_set_mismatch` / `official_locale_set_unavailable` 并失败关闭）。
- 逐项复制语言代码及其原始文本/语音能力掩码，严禁套用 Titan 固定列表，也严禁将“10 种”或“11 种”硬编码为通用数量断言。

## 4. 语言能力掩码与已安装集合语义

### 4.1 语言元素掩码定义

Agent 内部语言向量的每个元素均携带 32 位能力位掩码（`Locale::mask`），由配置解析器在合并三组 JSON 语言数组时按位或（bitwise OR）生成：

| JSON 来源字段 | 掩码值 | 能力含义 |
|---|---:|---|
| `*_text_locales` | `1` (`0b01`) | 仅支持文本语言 |
| `*_speech_locales` | `2` (`0b10`) | 仅支持语音语言 |
| `supported_locales` / `display_locales` | `3` (`0b11`) | 同时支持文本和语音 |

当有效语言向量在下游序列化为 `/game` 状态响应时（Agent `2.42.2.9922` RVA `0x4384E`），Agent 按掩码拆分生成三个字段：

- `display_locales`：仅纳入 `mask == 3` 的通用语言；
- `supported_speech_languages`：纳入 `(mask & 2) != 0`（`mask == 2` 或 `3`）的语言；
- `supported_text_languages`：纳入 `(mask & 1) != 0`（`mask == 1` 或 `3`）的语言。

因此，保护逻辑必须原样保留或按位合并掩码：既不能只复制语言字符串丢弃掩码（会导致文本/语音支持列表残缺），也不能将未来可能出现的仅文本（`1`）或仅语音（`2`）项擅自提升为 `mask = 3`。

### 4.2 已安装语言集合不变性与用户移除保障

保护逻辑**绝不读取或修改**以下用户选择状态字段：

- `installed_locales`
- `selected_locale`
- `selected_asset_locale`

对 Agent `2.42.2.9922` 更新验证函数（RVA `0xB82FE`）的静态逆向证实：

1. 验证函数首先调用有效语言读取函数（`0x713C9`）获取有效支持集合，再从独立接口获取当前**已安装语言向量**；
2. 函数**仅遍历已安装语言向量**，对每个已安装项检查其是否存在于有效支持集合且满足 `(supported.mask & installed.mask) == installed.mask`；
3. 函数中不存在任何“将有效支持集合中未安装的语言补回已安装集合”的逻辑。

因此，扩展有效支持与显示集合不会触发全量语言包强制下载；当用户在战网界面主动取消勾选某一语言并执行更新时，该语言从已安装遍历集合中移除，战网按用户意愿正常卸载对应语言数据，不会被本程序重新添加。
