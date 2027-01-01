# BNet-Patcher 技术文档目录

本目录包含 BNet-Patcher 的产品规格、系统架构、模块设计、构建部署与验证规范。所有文档按子系统与职责划分，描述当前主干的技术基线。

## 文档结构

| 文档 | 主题 | 核心内容 |
|---|---|---|
| [01-overview-and-boundaries.md](01-overview-and-boundaries.md) | 需求、范围与安全边界 | 产品目标、支持范围、安全与隐私红线、便携目录模型、生命周期与失败关闭策略 |
| [02-system-architecture.md](02-system-architecture.md) | 系统架构与模块设计 | 技术栈选型、进程与模块拓扑、源码目录映射、受控重连后备规范、更新兼容性与风险边界 |
| [03-product-and-locale-policy.md](03-product-and-locale-policy.md) | 产品识别与语言策略 | 产品发现流水线、CN/全球版判定准则、共享 Build Key 语义、按产品语言策略与文本/语音掩码规范 |
| [04-native-memory-engine.md](04-native-memory-engine.md) | 原生内存引擎与二进制适配 | 双层保护机制、Agent `2.42.2.9922` 函数与对象布局、多级签名适配、跨位数注入、共享内存协议与安全卸载 |
| [05-winui-and-i18n.md](05-winui-and-i18n.md) | WinUI 3 界面、托盘与多语言 | 共享 Runtime 引导、窗口响应式布局、官方产品命名表、双语 i18n 架构、Win32 托盘桥接与模态生命周期约束 |
| [06-account-switching.md](06-account-switching.md) | 战网账号切换规范 | 战网本地令牌槽位与跨服路由机制、DPAPI 快照容器格式、收录/切换/删除状态机与脱敏日志规范 |
| [07-build-and-verification.md](07-build-and-verification.md) | 构建、部署与验证状态 | 编译工具链与最小依赖闭包、构建目录布局、便携发布清单、自动化测试命令与发布验收门槛 |
| [08-design-rationale.md](08-design-rationale.md) | 架构演进与排除方案 | 关键架构决策依据，以及直启参数、本地代理、响应篡改、游戏注入、Frida 静态运行时等排除路线的技术分析 |

## 阅读指引

- **修改 Agent 钩子、签名包或注入逻辑**：阅读 `01` → `03` → `04` → `08`。
- **修改产品发现、区域判定或语言策略**：阅读 `01` → `03` → `04`。
- **修改 WinUI 窗口、托盘菜单或界面多语言**：阅读 `01` → `02` → `05`。
- **修改战网账号切换逻辑或账号卡片**：阅读 `01` → `05` → `06`。
- **配置开发环境、执行构建或核对验收状态**：阅读 `07`。
