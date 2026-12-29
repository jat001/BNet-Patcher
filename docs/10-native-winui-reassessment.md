# 轻量原生运行时与 WinUI 3 架构复核

日期：2026-12-22。

状态：原生内存引擎与 WinUI 3 共享 Runtime 迁移均已于 2026-12-23 完成并通过本轮测试，实现与实测见 `11-native-engine-migration.md` 和 `12-winui-migration.md`。本文保留架构复核和决策过程，下面第 7 节预算表补充了最终实测行。当前代码已移除 Frida 和 JavaScript。

## 1. 已确认的新决策

1. 最终运行时不继续携带 frida-core，移除 JavaScript 钩子。
2. 内存保护改为 **x64 C++ 控制器 + x86 C++ Agent 插件**。产品策略、函数签名、双层保护语义和失败关闭原则不变。
3. 插件使用静态链接的原生函数拦截库，优先考虑 Microsoft Detours；不把手写整套复杂机器码作为正式路线。
4. 状态窗口改为 **WinUI 3 + C++/WinRT + XAML**。不使用 C#、Python 或 JavaScript 实现运行时功能。
5. 托盘单击/右键、总体颜色、关闭时隐藏等交互仍由少量 Win32 托盘代码负责；窗口使用 WinUI 3 响应式布局并允许调整大小。
6. 使用 **依赖共享 Windows App SDK Runtime 的未打包应用**，目标兼容本机已经安装的 1.8 Runtime。不采用自包含 WinUI 部署。
7. 缺少 Runtime 时明确报错，不自动下载、不自动安装、不请求 UAC。共享 Runtime 是用户确认的依赖，不能再宣称完全零依赖。
8. 先完成原生内存引擎的等价性与安全卸载，再替换 UI；不同时重写内存引擎和界面。

详细决策同步到 `06-decisions.md`，实施顺序同步到 `05-roadmap.md`。

## 2. 体积实测与参考项目

### 2.1 当前实现的体积不是 UI 或 JS 导致

当前 EXE：104,155,648 字节，约 **99.33 MiB**。

使用同一个 frida-core 17.32.1 静态库和 `/OPT:REF /OPT:ICF` 构建的最小探针：

| 探针 | 大小 |
|---|---:|
| 仅调用 `frida_init()` | 约 **98.80 MiB** |
| 创建并关闭 DeviceManager | 约 **98.81 MiB** |
| 获取本地 Device | 约 **98.80 MiB** |

因此，仅初始化 Frida 就几乎确定了最终体积，DeviceManager 不是额外来源。当前完整程序相对最小 Frida 探针只增加约 **0.53 MiB**。

`src/agent_hook.js` 为 10,163 字节、249 行。它会被嵌入 EXE，但本身对体积的影响可以忽略。当前 `tray.cpp + tray.hpp` 为 507 行，其中真正自绘的托盘圆点约 51 行，列表和菜单主要是系统控件，也不是体积来源。

### 2.2 CNWoW_Patcher 为什么只有约 188 KiB

只读检查了：

- `J:\Code\CNWoW_Patcher`
- `C:\Users\Jat\scoop\apps\cnwow-patcher\current`

已安装 EXE 为 **193,024 字节，约 188.5 KiB**。其特点是：

- C / Win32，无第三方运行时库随包分发；
- 普通内存修改使用 `ReadProcessMemory / WriteProcessMemory`；
- 需要进程内执行时，通过 `VirtualAllocEx + WriteProcessMemory + CreateRemoteThread` 放入一个定制原生机器码 stub；
- 可选注入只执行很窄的写值逻辑，不包含通用脚本运行时；
- 导入的是系统 DLL 和系统 UCRT，不是 Electron、.NET 或 Frida。

这证明内存工具不需要天然接近 100 MiB，但不能据此推断本项目也能原样用 188 KiB 完成：本项目需要在 x86 Agent 内持续包装三个函数、保留调用约定、操作语言向量、报告事件并安全卸载，复杂度明显高于参考项目的短写值 stub。

**可以借鉴轻量原生思路，不借鉴其未知版本自动扫描偏移行为。** BNet-Patcher 仍必须先验证已知 Agent 哈希、唯一签名和布局，未知版本失败关闭。

## 3. JavaScript 是否必需

准确结论是：

- **在 frida-core 脚本路线内**，JavaScript 是 `Interceptor`、进程内寄存器访问和 `NativeFunction` 调用的实现方式。
- **在本项目目标层面**，JavaScript 不是必需品。

持续拦截函数并操作临时输出确实需要某种代码在 Agent 进程内执行；单靠控制器定时 `WriteProcessMemory` 无法可靠替代函数返回钩子，也不能诉诸被禁止的全内存猜测扫描。但这段进程内代码可以是 x86 C++ DLL，而不是 JavaScript。

因此最终方案可以完全删除：

- `agent_hook.js`；
- Frida 脚本生成和嵌入；
- frida-core 的获取、链接和会话层。

这些是后续实施时的目标，当前提交中它们仍存在。

## 4. 目标原生架构

```text
WinUI 3 / C++ WinRT 窗口
          |
原生托盘 + 单实例 + Controller
          |
Product Discovery / Policy / Version Adapter
          |
Native Agent Session（每 Agent PID 一个）
          |
跨位数注入器 ---- 共享内存配置与事件队列
          |
x86 C++ Agent 插件
  ├─ 根配置返回包装
  ├─ 覆盖配置返回包装
  ├─ 有效显示语言返回包装
  └─ 卸载、活动调用计数与控制器看门狗
```

### 4.1 控制器保留的能力

以下模块与 Frida 无本质绑定，应尽量复用：

- Product DB、Build Info 和 Product Config 只读发现；
- CN/Global/PTR/Beta/Unknown 分类和逐产品策略；
- Agent 哈希、PE、唯一签名、相对调用、字符串引用和布局验证；
- 设置、日志、状态、便携目录、单实例和开机启动；
- 当前状态机和错误隔离原则。

原生会话层接收动态求得的 RVA 和逐产品目标，不在插件里另建一套产品识别规则。

### 4.2 x86 插件职责

插件只处理已经适配的 Agent：

- 运行时再次校验目标序言和模块基址；
- 用原生 trampoline 调用原函数；
- 根配置与覆盖配置在原函数返回后应用对象层策略；
- 有效显示语言函数保留输出参数，在返回后保护临时向量；
- Titan 固定 10 语言及 `mask=3`；其他 CN 产品复制自身 supported 集合和原掩码；
- 不读取或修改 installed/selected 集合；
- 通过固定大小 POD 事件向控制器报告 ready/protected/error，不在插件中引入 JSON 或脚本引擎。

Detours 要求目标、trampoline 和包装函数具有完全一致的调用签名。当前 thiscall 研究点需要通过经过测试的 x86 调用约定桥接，不能凭 C++ 外观猜测。

## 5. 跨位数注入与安全卸载约束

### 5.1 x64 控制器到 x86 Agent

不能直接把控制器本机的 `GetProcAddress(..., "LoadLibraryW")` 地址用于远程线程。该地址属于 x64 控制器，不是目标 x86 地址空间中的有效入口。

计划中的受控步骤：

1. 确认目标是正式主 Agent、PE 为 x86，并完成磁盘哈希与签名校验。
2. 从嵌入且已校验的资源提取 x86 插件到程序自己的可写状态目录；文件名包含版本或哈希，不能信任任意已有同名 DLL。
3. 使用 `TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32` 获取目标中的 x86 模块及真实基址。微软文档明确支持 x64 进程用该标志枚举目标的 32 位模块。
4. 从目标 x86 系统 DLL 的 PE 导出计算远程 `LoadLibraryW` 地址，并检查导出是否为转发导出；不能使用固定绝对地址。
5. 在远程进程写入插件路径，以远程进程中的有效入口调用 `CreateRemoteThread`。微软文档要求线程入口必须存在于远程进程，并说明无效入口可能直到线程运行时才失败，所以必须等待并验证结果。
6. 插件加载后先验证共享配置签名、PID、Agent 哈希上下文和运行时序言，再安装任何钩子。

当前系统的 SysWOW64 kernel32 导出表中可以直接看到 `LoadLibraryW` 的 RVA，但这只是当前样本事实；实现仍应使用导出解析和转发检查，不写死该值。

模块快照可能暂时返回 `ERROR_BAD_LENGTH`，官方文档要求重试。进程尚未初始化或模块列表不稳定时应等待，不得猜测。

### 5.2 插件加载与卸载

- `DllMain` 只做最小初始化，实际挂钩和控制线程在 loader lock 外执行。
- Detours 事务用于 attach/detach，原函数 trampoline 在插件生命周期内保持有效。
- 每个包装函数进入/退出维护活动调用计数。
- 暂停、退出或控制器失联时：停止接收新工作 → detach → 等待活动调用归零 → 再卸载 DLL。
- 若 detach 失败或调用长期不能退出，不得强行释放仍在执行的代码；保留模块到 Agent 退出并报告错误。
- 控制器异常退出必须由看门狗触发同样的卸载流程，不能依赖托盘正常退出才清理。
- 不在 `DllMain` 中执行复杂卸载或等待，避免 loader lock 死锁。

这部分是原生路线相对于 Frida 新增的核心安全验证，不能只以“DLL 更小”为验收标准。

## 6. WinUI 3 与共享 Runtime

### 6.1 技术形态

- C++/WinRT，无 C#/.NET 应用层；
- XAML 仅作为声明式界面和资源描述，不是可执行脚本；
- WinUI 3 Window 默认支持调整大小，使用 Grid 星号列、ListView、InfoBar 等响应式控件；
- 可提供 Mica、明暗主题和 Fluent 样式；不支持 Mica 的系统使用普通背景回退；
- 单击托盘仍打开或聚焦同一个窗口，右键仍使用原生菜单；
- 状态刷新通过 DispatcherQueue 切回 UI 线程，Controller 不直接操作 XAML 控件；
- 不引入语言安装、文本/语音选择或更新控件。

WinUI 3 没有为本项目自动解决托盘生命周期，少量 `Shell_NotifyIconW` 和隐藏消息窗口代码仍应保留。

### 6.2 部署

目标为未打包、依赖框架的 C++ WinUI 3 应用：

- `WindowsPackageType=None`；
- 使用 Windows App SDK Bootstrapper 初始化共享 Runtime；
- 目标版本先固定为 1.8，本机已经存在多个 1.8 x64 Runtime；
- 构建依赖通过可复现的 NuGet/MSBuild 配置获取，运行时安装包不随应用自包含复制；
- 没有 Runtime 时在 XAML 初始化前用原生错误提示说明，不自动安装。

微软官方文档明确说明：依赖框架的未打包应用要求用户机器安装 Windows App SDK Runtime；自包含会把框架二进制复制到应用目录并显著增大输出。本文选择前者。

XAML 编译可能产生 PRI/XBF 等资源文件。因此新目标应表述为“**小型应用目录**”，不能在原型构建前承诺所有 WinUI 资源都能继续压进一个 EXE。x86 插件可以作为资源嵌入主程序并在运行时提取，签名包仍位于程序目录。

只读 `--scan` 应在 WinUI/Bootstrapper 初始化前执行，保留无界面诊断能力。

## 7. 体积预算与证据边界

| 形态 | 当前证据或研究预算 |
|---|---:|
| 当前 Frida + Win32 EXE | 实测 **99.33 MiB** |
| 仅 Frida 初始化 | 实测 **98.80 MiB** |
| 参考 CNWoW_Patcher | 实测 **188.5 KiB**，功能与复杂度不同 |
| 原生控制器 + x86 插件 + Win32 开发版（已实现过） | 实测合计 **913,920 字节，约 0.87 MiB** |
| 原生引擎 + WinUI 3，共享 Runtime（研究预算） | 应用自有目录研究预算 **约 2–8 MiB** |
| **原生引擎 + WinUI 3，共享 Runtime（首次迁移实测）** | **当时干净发布目录（现固定为 `build/app/`）完整 7 文件合计 1,636,073 字节，约 1.560 MiB**（官方 MSBuild C++ XAML targets 构建；含插件、XBF/PRI、Bootstrap.dll 和签名包；不含共享 Runtime；加入账号切换后的最新体积见 `12-winui-migration.md`） |

这些预算是后续原型的测量目标，不是当前成果，也不是虚构的发布承诺。188 KiB 不应作为硬指标；为了压到该尺寸而手写复杂机器码或移除必要校验，会损害可靠性。

共享 Runtime 只是不计入应用自己的发行目录，不代表它没有下载、磁盘或维护成本。发布说明必须同时列出：

- 应用自有文件实际总大小；
- x86 插件及资源大小；
- 所需 Windows App SDK Runtime 版本；
- 是否携带 VC/UCRT 依赖；
- 运行时提取的文件和目录。

不使用 UPX 等方式掩盖真实结构，也不以压缩安装包大小冒充运行目录大小。

## 8. 后续实施时的代码影响（已执行完毕，实际结果见 `12-winui-migration.md`）

预计保留：产品发现、策略、版本适配、设置、日志、状态和大部分 Controller。

预计替换或删除：

- frida-core FetchContent 和静态链接；
- `agent_hook.js` 与脚本生成模块；
- Frida AgentSession，改为原生注入/IPC 会话；
- 当前固定尺寸的 Win32 状态窗口，改为 WinUI 3 窗口；
- 构建系统需要同时产出 x64 主程序和 x86 插件，再处理资源嵌入。

WinUI 可以删除现有约 250–350 行窗口注册、消息转发和手工布局样板，但仍需新的 XAML、代码后置和托盘桥接；不能把“删除旧文件行数”当成净代码减少量。

## 9. 推荐迁移顺序与验收

### A. 先替换内存引擎，不动 UI

1. 在无害测试进程中验证 x64 → x86 原生插件加载、配置、事件与卸载。
2. 验证 Detours 对三个当前 RVA 的调用约定和 trampoline。
3. 在受控 Agent 9922 中比较原生插件与现有研究结论：根配置、覆盖配置、有效输出、幂等、掩码、installed/selected 不变。
4. 验证早期、晚附加、暂停、正常退出、控制器崩溃、Agent 崩溃和重启。
5. 原生等价性通过后再删除 Frida 和 JS。

### B. 再替换 UI（已完成，见 `12-winui-migration.md`）

1. 建立最小 C++/WinRT WinUI 3 共享 Runtime 应用并测量真实输出。
2. 接入现有状态快照，实现响应式可调整窗口和原生托盘。
3. 保留 CLI、单实例、便携目录和无 Runtime 明确报错。
4. 重跑暂停态、单击、右键、第二实例、DPI、窗口缩放和退出测试。

### C. 最后测量和发布验收

- 报告实际应用目录和依赖，不只报告 EXE；
- 检查签名包、插件哈希及未知 Agent 拒绝；
- 继续保留真实战网语言管理、NGDP 更新、多 CN 产品和未来 Build 的发布门槛。

此前临时 Agent 的自然启动曾使 `product.db` 字节变化，虽然六产品语义状态一致。后续原生动态测试应保留前后字节副本和语义扫描，不能承诺 Agent 自身数据库逐字节不变，也不能擅自回写官方数据库。

## 10. 研究来源

- 本地只读分析：`CNWoW_Patcher/src/patcher.c` 及已安装 EXE。
- [Microsoft Detours：Using Detours](https://github.com/microsoft/Detours/wiki/Using-Detours)
- [Microsoft Learn：CreateRemoteThread](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-createremotethread)
- [Microsoft Learn：CreateToolhelp32Snapshot / TH32CS_SNAPMODULE32](https://learn.microsoft.com/en-us/windows/win32/api/tlhelp32/nf-tlhelp32-createtoolhelp32snapshot)
- [Microsoft Learn：分发未打包的 WinUI 3 应用](https://learn.microsoft.com/zh-cn/windows/apps/package-and-deploy/unpackage-winui-app)
- [Microsoft Learn：Windows App SDK 部署概览](https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/deploy-overview)

## 11. 仍需原型回答的问题（2026-12-23 更新）

截至 2026-12-23，WinUI 最小输出集合、PRI/XBF 外置可行性、静态 VC Runtime 导入表和原生钩子多线程生命周期均已实测回答（见 `11-native-engine-migration.md` 与 `12-winui-migration.md`）。仍保持开放的是：

- 物理未安装共享 Runtime 机器上的最终弹窗与分发体验（逻辑与真实失败 HRESULT 已测）；
- x64 → x86 注入与原生钩子在未来不同系统补丁、未来 Agent 版本和更多杀软环境下的兼容性；
- 真实战网会话自然有效输出与长期更新稳定性。
