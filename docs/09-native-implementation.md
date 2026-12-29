# 原生实现、构建与本轮验证

日期：2026-12-22。本文记录提交 `2ece858` 的 **Frida/Win32 开发实现**和可复现测试，不替代真实战网验收。

> 后续目标架构已在 `10-native-winui-reassessment.md` 中修订为全 C++ 原生 Agent 插件与 WinUI 3 共享 Runtime，且两项迁移均已于 2026-12-23 完成（见 `11-native-engine-migration.md` 和 `12-winui-migration.md`）。当前文档仅保留回退实现与历史测试证据。

## 1. 当前已实现

- **只读产品发现器**：解析 Agent `product.db` 的 Protobuf 记录，读取活动 `.build.info` 和现有公开 Product Config 缓存；不扫描全盘，不读取战网账号配置。
- **按实例策略**：以活动 `CN?` 标签和区域交叉信息分类；Build Key 只用于身份核对。Titan 使用固定 10 语言及 `mask=3`，其他中国产品保留自己的完整语言集合和文本/语音掩码。全球版、PTR/Beta、未知产品和身份冲突均不进入修改目标。
- **版本适配层**：`signatures/agent-9922.json` 绑定 Agent SHA-256、x86 PE、唯一签名、直接相对调用、append 相对调用解析、语言向量布局、对象尺寸和关键字段字符串引用。运行时以实际模块基址加动态 RVA，并再次验证关键序言。
- **双层 Agent 脚本**：根配置与覆盖配置返回后的对象层，以及有效显示语言返回后的临时输出层。非 Titan 只接受完整官方集合、空继承覆盖或已知 `zhCN(mask=3)` 限制，未知子集失败关闭。脚本不读取或修改 installed/selected 集合，不扫描进程内存，不注入游戏，不包含重连、结束 Agent 或删除缓存功能。
- **原生运行时**：C++23、Win32 托盘、单实例、Agent WMI 进程发现、frida-core C API 会话、断线与脚本错误处理、暂停和退出时卸载。
- **便携状态**：EXE 同目录的设置、日志、状态和备份目录；设置 schema 迁移前备份、原子状态替换、日志大小轮转与路径/认证字段脱敏。
- **界面**：单击托盘打开或聚焦状态窗口，右键菜单，绿/黄/红/灰总体图标。状态窗口不含语言安装、语言选择或更新控件。可选登录 Windows 后启动仅使用当前用户 Run 项，不安装服务，不请求 UAC。

Frida 和 MSVC 运行库均为静态链接，不需要额外 Frida/VC Runtime DLL。运行仍需要 EXE 同目录的 `signatures/` 适配包。

## 2. 源码入口

- `src/product.*`：Product DB、Build Info、Product Config、产品分类与策略。
- `src/adapter.*`、`signatures/`：哈希、PE、签名、调用关系与布局验证。
- `src/agent_hook.js`、`src/agent_script.*`：双层运行时保护及配置生成。
- `src/agent.*`、`src/process.*`：正式主 Agent 发现、Frida 会话及断线清理。
- `src/controller.*`：生命周期、按产品状态和便携状态输出。
- `src/tray.*`、`src/main.cpp`：托盘、状态窗口、单实例和只读 CLI。
- `src/settings.*`、`src/logger.*`、`src/startup.*`：设置、日志和可选开机启动。
- `tests/`、`scripts/`：单元测试、可复现构建和集成检查。

## 3. 构建

> **当前路径约定（2026-12-30 更新）**：当前主干的构建目录与产物路径已统一：`build/` 是唯一 CMake Ninja 主构建目录，唯一干净便携运行/发布目录是 `build/app/`（含 `BNet-Patcher.exe`、`agent-hook-x86.dll` 和 `signatures/`），原生测试程序位于 `build/bin/`。本文最初记录的 Frida 版单文件 `build/BNet-Patcher.exe` 与旧的 `build/native/` 目录均已废弃清理。下方未特别标注的命令均为当前可用命令；历史依赖说明仅用于理解提交 `2ece858`。

要求 Windows、Visual Studio 的 MSVC x64 工具、CMake 3.24+、Ninja、MSBuild 与官方 C++ XAML targets（详见 `README.md` 与 `12-winui-migration.md`）。构建脚本会自动寻找满足依赖的 Visual Studio 实例并使用其 CMake/Ninja：

```powershell
& .\scripts\build.ps1 -Configuration Release
```

当前输出：`build/app/BNet-Patcher.exe` 及同目录便携文件（插件、引导 DLL、XBF/PRI、`build/app/signatures/`），测试程序在 `build/bin/`。

当前 CMake 只下载声明的代码依赖（nlohmann/json `3.12.0` 与 Detours `4.0.1`，哈希见 `CMakeLists.txt`），不下载游戏或语言包。

**历史记录（仅提交 `2ece858` Frida 版）**：当时曾输出 `build/BNet-Patcher.exe`（Frida 静态链接大文件）与 `build/signatures/`，并额外下载 `frida-core`；当前版本已完全不使用 Frida。`2ece858` 固定下载的两个归档哈希如下（其中 nlohmann/json 沿用至今，Detours 哈希见 `CMakeLists.txt`）：

- nlohmann/json `3.12.0`，归档 SHA-256 `42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa`；
- frida-core devkit `17.32.1`（已移除），归档 SHA-256 `ca40704c18bc1a1993a47dce7564e91d8630a80192773085135060d6ba2d5511`。

当前所有 CMake 外部依赖的版本与归档哈希仍以根目录 `CMakeLists.txt` 固定值为准。

## 4. 可复现测试

### 单元与真实样本只读校验

```powershell
& .\scripts\build.ps1 -Configuration Release
& .\build\bin\bnp_tests.exe .\signatures 'C:\ProgramData\Battle.net\Agent\Agent.9922\Agent.exe'
```

（历史提交 `2ece858` 另有 `node --check .\src\agent_hook.js`，当前已删除 JS 钩子，不再执行。）

默认 CTest 不依赖本机 Agent；显式传入第二个参数时才启用真实样本校验。测试只读取磁盘 PE，并在构建目录制作不执行的篡改副本，不启动或附加 Agent。

覆盖：

- CN/Global/冲突区域、共享 Build Key 语义及账号/地理标签不误判；
- UID/Product 别名、未知 UID、PTR/Beta 只读；
- Titan 固定集合和掩码、其他产品自身集合及 `mask=1/2/3` 合并；
- Product DB/JSON 损坏、语言字段不一致、身份冲突；
- 设置迁移与备份、日志脱敏及轮转；
- 已知 Agent 正向校验、单字节篡改拒绝、伪造匹配哈希后的签名/字符串/布局拒绝；
- 生成脚本不包含 installed/selected 修改、进程扫描或重连路径。

### CLI 与本机 6 产品基线

```powershell
& .\scripts\test-cli.ps1 `
  -AgentPath 'C:\ProgramData\Battle.net\Agent\Agent.9922\Agent.exe' `
  -RequireLocalBaseline
```

也可直接运行：

```powershell
& .\build\app\BNet-Patcher.exe --scan --output .\build\test-output\local-scan.json
& .\build\app\BNet-Patcher.exe --verify-agent 'C:\ProgramData\Battle.net\Agent\Agent.9922\Agent.exe'
```

`--scan` 的“只读”指不修改 Agent、游戏、Product Config 或更新状态；便携设置和指定诊断输出仍按设计写入 EXE 目录或指定路径（因此在 `build/app/` 直接执行 `--scan` 会生成 `build/app/settings.json`，需要保持干净 7 文件目录时请优先用 `scripts/test-cli.ps1`，它会自动复制到 `build/test-output/cli/app/` 中运行）。CLI 使用 stdout/stderr 和退出码，不弹模态错误框。

### 无注入托盘冒烟

```powershell
& .\scripts\smoke-tray.ps1 -RequireLocalBaseline
```

该测试复制 EXE 到构建目录下的隔离便携目录，固定 `protection_enabled=false`。验证暂停灰色状态、6 产品状态、单击处理、关闭时隐藏、第二实例聚焦、菜单退出和开机启动注册表不变。日志中不得出现附加或保护事件。

### 受控 Agent 晚附加冒烟（研究测试）

```powershell
& .\scripts\smoke-agent.ps1
```

该脚本会启动真实 Agent 9922 的临时无战网会话，再启动隔离便携目录中的原生托盘。已有 Battle.net、Agent 或 WoW 进程时拒绝运行。它验证脚本加载、`ready`、正常卸载和 Agent 在托盘退出后仍存活，随后只结束本次启动的临时 Agent。

**注意：Agent 自身可能保存正常的 `product.db` 元数据。** 脚本在构建目录保留前后字节副本和哈希用于诊断，绝不回写或恢复官方数据库。它不操作语言、不调用更新，也不能替代真实战网验收。

## 5. 本轮实际结果

- Release 构建与默认 CTest：通过。
- Agent `2.42.2.9922` 真实磁盘样本及负向适配测试：全部通过。
- 本机只读扫描：发现 6 个安装。
  - Retail `12.1.7.71586`：CN，目标为自身 11 种语言，保留 `itIT`。
  - Titan `3.80.2.71312`：CN，目标为固定 10 种语言，不含 `itIT`，全部 `mask=3`。
  - Classic、Era、Anniversary、Forever：Global，全部 `SKIP_GLOBAL`，目标为空。
- CLI 正常参数、错误参数、只读扫描和真实 Agent 校验：通过。
- 暂停态托盘、状态窗口、单实例和退出冒烟：通过；没有 Agent 附加。
- 受控 Agent 9922 晚附加：原生 Frida 脚本加载并进入 `ready`，Agent 版本和 SHA-256 匹配；两个 CN 产品均为“等待产品状态读取”，没有保护事件。托盘正常退出并卸载后 Agent 仍存活。
- 早期接管尝试：控制器先启动，但 500 ms 轮询未赶上根配置解析，未观察到对象层保护事件；该次早期测试不计为通过，也未产生语言修改。
- 只读与暂停态测试前后核对的 15 份文件（6 份 `.build.info`、Agent `product.db`、`Agent.dat`、Agent EXE 和 6 份 WoW Product Config）：当时 SHA-256 全部不变。
- 动态 Agent 测试后再次核对同一 15 份文件：14 份不变，`product.db` 字节发生变化。没有擅自回写官方数据库。前后只读扫描逐项比较六产品的 Product、版本、Build Key、区域、类型、已安装语言、supported/display、有效显示语言、CN 额外标签和 Product Config，全部一致。
- 两次已附加会话均没有 `product_protected` 或 `product_hook_error` 事件，因此本次 `product.db` 变化不能作为语言保护生效的证据，也没有观察到原生语言对象修改。
- 测试结束后没有残留本程序或 Agent 进程。

## 6. 尚未验收，不能视为正式发布

本轮只完成了真实 Agent 上的**晚附加脚本加载、等待状态和正常卸载**。晚附加期间没有观察到目标产品的有效语言读取，早期轮询也没有捕获根配置解析。因此，**正式原生双层钩子尚未动态验证任何语言向量修改**；研究原型的隔离验证不能替代原生程序验收。

仍待完成：

- 原生程序在受控 Agent 9922 会话中的早期根/覆盖对象层、晚附加有效输出层、断线、崩溃、重启和多次卸载测试；
- 真实 CN 战网 UI 三字段、语言安装/选择/移除/重装和 NGDP 更新；
- 多个真实 CN 产品同时端到端保护；
- 至少一个真实新高版本游戏的完整补丁验收；
- 未来 Agent 版本的样本分析和签名迁移。

受控重连后备没有实现，当前签名包明确设置 `allow_controlled_reconnect=false`。正常晚附加只等待有效输出读取，不会结束 Agent、删除缓存或触发下载。
