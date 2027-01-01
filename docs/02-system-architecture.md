# 系统架构与模块设计

## 1. 技术栈总览

BNet-Patcher 采用跨架构纯原生 C++ 实现，兼顾轻量分发体积、强类型二进制安全校验与现代响应式桌面界面：

- **主控制器（x64 C++23）**：负责单实例生命周期、产品只读发现、PE 签名校验、跨位数远程注入、共享内存 IPC、战网账号切换、设置持久化与脱敏日志。
- **Agent 进程内插件（x86 C++23 + Microsoft Detours 4.0.1）**：针对 32 位 `Agent.exe` 编译的独立 DLL（`agent-hook-x86.dll`），静态链接 Detours，在目标进程内执行双层函数返回拦截与语言向量保护，无 JSON 解析器或脚本运行时开销。
- **图形界面与托盘宿主（WinUI 3 / C++/WinRT + Win32 托盘桥）**：未打包桌面应用（`WindowsPackageType=None`），显式引导共享 `Microsoft.WindowsAppRuntime.1.8`；系统托盘通知图标、原生右键菜单与单实例唤醒窗口使用纯 Win32 实现，与 WinUI 共享主 STA 线程消息泵。
- **运行库链接策略**：主程序与 x86 插件均使用静态 MSVC 运行库（Release `/MT`、Debug `/MTd`），仅导入 Windows 系统 DLL 与本地 `Microsoft.WindowsAppRuntime.Bootstrap.dll`。

## 2. 进程与模块拓扑

```text
┌───────────────────────────────────────────────────────────────────────────┐
│ BNet-Patcher.exe (x64, STA UI Thread + Controller Worker Thread)          │
│                                                                           │
│  ┌──────────────────────────────┐     ┌────────────────────────────────┐  │
│  │ WinUI 3 Window (MainWindow)  │◄───►│ UiSession & Win32 Tray Bridge  │  │
│  │ C++/WinRT + XAML + i18n      │     │ Hidden ToolWindow + NotifyIcon │  │
│  └──────────────┬───────────────┘     └───────────────┬────────────────┘  │
│                 │ 500 ms Snapshot Polling / Commands  │                   │
│                 ▼                                     ▼                   │
│  ┌─────────────────────────────────────────────────────────────────────┐  │
│  │ Controller (Lifecycle, State Snapshot, Task Coordination)           │  │
│  └──┬──────────────┬──────────────────┬──────────────┬──────────────┬──┘  │
│     │              │                  │              │              │     │
│     ▼              ▼                  ▼              ▼              ▼     │
│ ┌────────┐  ┌─────────────┐  ┌────────────────┐ ┌─────────┐ ┌───────────┐ │
│ │Process │  │  Product    │  │Version Adapter │ │ Account │ │ Settings  │ │
│ │Watcher │  │ Discovery & │  │(SHA-256 / PE / │ │Switcher │ │ Logger &  │ │
│ │        │  │Policy Engine│  │Signatures/RVAs)│ │(DPAPI)  │ │ Startup   │ │
│ └───┬────┘  └─────────────┘  └───────┬────────┘ └─────────┘ └───────────┘ │
│     │                                │                                    │
│     └──────────────►┌────────────────▼────────────────┐                   │
│                     │  Native Agent Session Manager   │                   │
│                     │  (SysWOW64 Export / Injection)  │                   │
│                     └────────────────┬────────────────┘                   │
└──────────────────────────────────────┼────────────────────────────────────┘
                                       │ Named Shared Memory (POD)
                                       │ + Named Events + Watchdog Handle
                                       ▼
┌───────────────────────────────────────────────────────────────────────────┐
│ Agent.exe (x86 Official Battle.net Agent, --session=...)                  │
│  ┌─────────────────────────────────────────────────────────────────────┐  │
│  │ agent-hook-x86.dll (x86 C++ + Static Microsoft Detours 4.0.1)       │  │
│  │  ├─ Configuration Object Hooks: json_root + json_overlay            │  │
│  │  ├─ Effective Output Hook:      effective_display                   │  │
│  │  ├─ Agent Vector Helpers:       append + vector_assign              │  │
│  │  └─ Active Call Ref-Counting, Detach Drain & Host Crash Watchdog    │  │
│  └─────────────────────────────────────────────────────────────────────┘  │
└───────────────────────────────────────────────────────────────────────────┘
```

## 3. 核心模块职责与源码映射

| 模块 | 源码文件 | 核心职责 |
|---|---|---|
| 启动与 Runtime 引导 | `src/main.cpp`<br>`src/bootstrap.*` | 解析只读 CLI（`--scan` / `--verify-agent` 提前退出，不初始化单实例或 WinUI）；创建单实例互斥体；校验便携目录可写性；加载设置并初始化活动界面语言；显式调用 `MddBootstrapInitialize2` |
| 界面会话与主窗口 | `ui/app_host.cpp`<br>`ui/ui_session.*`<br>`ui/MainWindow.xaml*` | 管理 WinUI `Application` 与 `MainWindow`；以 500 ms `DispatcherTimer` 拉取 `Controller::snapshot()` 增量更新界面；统一封装 `showModalBox` 模态深度计数、i18n 即时切换与窗口关闭隐藏子类化 |
| 原生托盘桥 | `src/tray.*` | 维护隐藏顶层工具窗口 `BNet-Patcher.MessageWindow`；绘制绿/黄/红/灰四态托盘图标；处理左键唤醒、右键菜单、`TaskbarCreated` 重建与第二实例聚焦消息 |
| 国际化目录 | `src/i18n.hpp`<br>`src/i18n_strings.hpp`<br>`src/i18n.cpp`<br>`src/i18n_zh_cn.cpp`<br>`src/i18n_en_us.cpp`<br>`src/status_text.hpp` | 提供编译期校验的双语字符串表（`StrId`）、原子活动语言切换、`{0}`/`{1}` 占位格式化、战网官方中英文产品名称映射及错误码本地化展示映射 |
| 控制器 | `src/controller.*` | 驱动后台扫描与状态机循环；聚合 Agent 状态、逐产品保护状态与账号切换状态生成线程安全 `AppSnapshot`；原子落盘 `state/state.json` |
| 进程发现 | `src/process.*` | 低频枚举系统进程，精确筛选位于当前 Agent 版本目录且命令行含 `--session=` 的正式主 `Agent.exe`，排除 `AgentHelper`、临时研究进程与其他无关进程 |
| 产品发现与策略 | `src/product.*` | 只读解析 Agent `product.db`（Protobuf）、各安装目录 `.build.info` 与公开 Product Config 缓存 JSON；执行区域分类、产品别名消歧与逐实例语言策略求值 |
| 版本适配层 | `src/adapter.*`<br>`signatures/agent-9922.json` | 执行已知 Agent SHA-256、x86 PE 头、唯一通配符字节签名、相对调用目标、调用者列表、字符串引用与结构偏移的离线校验，输出动态 RVA |
| 跨位数注入与会话 | `src/agent.*`<br>`src/native_injector.*`<br>`src/native_protocol.hpp` | 为每个受管 Agent PID 建立独立原生会话；通过 `TH32CS_SNAPMODULE32` 解析远程 x86 `kernel32!LoadLibraryW` 注入插件；管理 POD 共享内存配置、环形事件队列与安全卸载 |
| x86 进程内插件 | `payload/agent_hook.cpp` | 在 loader lock 外校验共享块与运行时函数序言；启用全线程 Detours 事务拦截三个目标函数；调用 Agent 原生向量 helper 应用语言策略并维护看门狗线程 |
| 战网账号切换 | `src/accounts.*` | 管理 DPAPI 加密凭据槽位快照、只读 `winsqlite3.dll` BattleTag 查询、活跃账号推断、`Battle.net.config`（含跨服 `Services` 路由三键）备份写入与白名单会话 Cookie 清理 |
| 设置、启动与日志 | `src/settings.*`<br>`src/startup.*`<br>`src/logger.*`<br>`src/utility.*` | 管理带 `schema_version` 的 `settings.json`（升级迁移前自动备份）、`HKCU\...\Run` 登录启动项，以及按大小轮转、自动脱敏路径与敏感键名的 JSON 行日志 |

## 4. 启动流水线与执行模式

`wWinMain` 按严格顺序初始化各层，确保只读诊断命令零副作用、缺少共享 Runtime 时在进入任何 WinRT 代码前干净退出：

1. **命令行诊断模式（无单实例锁、无 WinUI 依赖）**：
   - `--scan [--output <path>]`：执行一次只读产品发现与策略求值，输出 JSON 并直接返回退出码；
   - `--verify-agent <Agent.exe>`：对指定二进制执行完整版本适配校验并输出英文诊断结果。
2. **单实例检查**：创建命名互斥体 `Local\BNet-Patcher.SingleInstance`。若已有实例运行，向其隐藏消息窗口发送唤醒消息聚焦既有窗口并以退出码 `0` 退出。
3. **便携目录与设置初始化**：验证 EXE 目录可写性并创建 `logs/`、`state/`、`backups/`；读取或生成 `settings.json`；根据 `ui_language` 解析并设置全局活动界面语言。
4. **DPI 与共享 Runtime 引导**：设置进程 `DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2`；显式调用 `MddBootstrapInitialize2`（`options = MddBootstrapInitializeOptions_None`）加载 Windows App SDK 1.8 框架包。若失败，弹出当前界面语言的原生 `MessageBoxW` 错误说明并以退出码 `1` 退出，不构造 `Controller`。
5. **UI 宿主与控制器循环**：初始化 STA 公寓并启动 WinUI `Application`；`UiSession::start()` 启动后台 `Controller` 工作线程与原生托盘图标，主窗口初始隐藏驻留托盘。
6. **有序退出**：用户触发菜单退出时，先通知 `Controller` 停止（向插件发停止事件、等待 Detours 卸载与活动调用归零）、销毁托盘图标，再停止 UI 定时器、关闭打开的弹窗并退出 WinUI 应用循环，最后调用 `MddBootstrapShutdown()`。

## 5. 双层保护与受控重连后备规范

### 5.1 常规双层内存保护

系统不采用网络中间人、磁盘缓存篡改或全进程内存扫描，而是直接在 Agent 内部配置管线的两个层级实施幂等保护（二进制细节见 [04-native-memory-engine.md](04-native-memory-engine.md)）：

1. **配置对象层（早于初始解析附加）**：在完整 JSON 根配置解析返回点与区域/安装覆盖配置解析返回点修正 `ProductConfiguration` 对象。由于 Agent 启动加载本地缓存配置同样经过该公共 JSON 解析器，启动前附加即可让后续所有内部配置副本自动继承完整语言集合，磁盘官方缓存字节与哈希保持不变。
2. **有效输出层（晚附加及统一防线）**：在有效显示语言计算函数返回点修正本次新建的临时输出向量。该函数的输出同时供给 `/game` 状态序列化（生成 `display_locales`、`supported_text_languages`、`supported_speech_languages`）与更新流程的已安装语言校验。因此，控制器晚于 Agent 启动时**无需重启或重连 Agent**，在首次产品状态读取触发时即可无缝完成保护；首次读取发生前该产品状态显示为黄色过渡态“已接管，等待产品状态读取”。

### 5.2 受控重连后备条件

受控重连**不是**常规晚附加步骤。仅当未来某个已适配 Agent 版本经逆向确认配置对象层与有效输出层均无法覆盖已缓存对象，且对应签名包显式声明 `allow_controlled_reconnect: true` 时，才允许启用该后备路径（当前 `signatures/agent-9922.json` 固定为 `false`，且未包含删除缓存或结束 Agent 的代码）。

若未来版本启用受控重连，必须同时满足以下全部前置条件，任一条件不满足即放弃重连并保持原缓存不动：

- 系统中无任何 WoW 游戏进程正在运行；
- Agent 确认处于空闲状态，无正在进行的下载、补丁应用或数据库写入；
- 每个 Agent 会话最多自动触发一次重连；
- 仅处理需要保护的目标中国 WoW 产品的公开 Product Config 缓存文件，绝不清空整个 Agent 缓存；
- 跨卷备份必须执行“复制 → SHA-256 校验一致 → 删除原缓存”三步操作，严禁使用跨盘符会失败的同卷 `rename`；
- 未知或未通过签名校验的 Agent 版本严禁借重连尝试旧偏移；
- 状态窗口必须明确展示重连原因与执行结果。

## 6. 更新兼容性与风险模型

### 6.1 游戏与 Agent 更新兼容性

- **游戏与语言更新**：不拦截 `/update` 或 NGDP 版本刷新。语言支持集合扩展后，NGDP 按用户实际勾选的 `installed_locales` 生成下载与验证标签；用户取消勾选语言后，验证函数只遍历已安装集合，不会将未安装的支持语言强制补回。
- **Agent 自动更新**：不阻止 Battle.net 更新 Agent。当新版本 Agent 发布且尚未提供匹配签名包时，版本适配层因 SHA-256 不匹配立即失败关闭，托盘变红并显示“Agent 版本不受支持”，确保不会在新二进制上执行越界内存读写；签名包位于独立 `signatures/` 目录，可单独分发更新。

### 6.2 核心工程风险与缓解措施

| 风险项 | 缓解机制 |
|---|---|
| Agent 无公开内部 ABI，版本升级可能改变结构偏移 | 严格采用“SHA-256 准入 + 唯一签名 + 调用链/字符串引用校验 + 运行时序言复核”四重门禁，任何偏差直接失败关闭 |
| 进程完整性级别差异（如战网以管理员运行） | `OpenProcess` 失败记录 `agent_process_access_denied` 并在界面给出明确提示，不自动请求 UAC 提权 |
| 跨位数注入或宿主异常崩溃导致目标 Agent 不稳定 | 动态解析 SysWOW64 导出地址，维护包装函数活动引用计数排空后再卸载，内置宿主进程句柄看门狗在控制器崩溃时自动卸载钩子 |
| WinUI XAML 控件树刷新与 Win32 模态消息泵重入冲突 | 集中经 `UiSession::showModalBox` 跟踪模态深度，模态期间挂起定时重绘并延迟退出；产品行原地更新属性，下拉框纯字符串数据绑定 |
