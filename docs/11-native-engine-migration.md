# 原生内存引擎迁移与验证

日期：2026-12-23。

状态：**内存引擎迁移已完成并通过本轮无需用户操作、无需语言包的测试。** 后续 WinUI 3 迁移已于同日完成，当前默认界面为 WinUI 3 共享 Runtime 窗口（见 `12-winui-migration.md`）；本文保留内存引擎迁移时的实现与测试记录（当时主程序为 Win32 开发版）。真实战网语言操作、真实 Agent 自然触发的有效输出和未来版本验收仍未完成。

## 1. 最终运行结构

```text
x64 BNet-Patcher.exe（Win32 托盘开发版）
  ├─ 产品发现、策略、设置、日志和状态
  ├─ Agent 哈希 / PE / 唯一签名 / 调用与字符串布局验证
  ├─ x64 → x86 原生注入器
  └─ 共享内存配置、事件队列、停止事件和看门狗
                |
x86 agent-hook-x86.dll
  ├─ Microsoft Detours 4.0.1（静态链接）
  ├─ 根配置与覆盖配置返回包装
  ├─ 有效显示语言返回包装
  ├─ Agent 自身 append / vector assign helper
  └─ 全线程事务、活动调用计数和安全卸载
```

最终运行时代码不再包含 Frida、JavaScript、Node、C# 或 Python。原 `src/agent_hook.js` 和脚本生成模块已删除。早期未纳入 Git 跟踪的本地 Python/JS 研究原型（原 `prototype/`）在确认实现与踩坑经验已全部沉淀至正式 C++ 引擎和文档后，已于 2026-12-31 从本地工作区移除。

## 2. 实际体积与依赖

| 文件 | 实测大小 |
|---|---:|
| `BNet-Patcher.exe`（当时 Win32 开发版，非当前 WinUI EXE 路径） | 765,440 字节（747.5 KiB） |
| `agent-hook-x86.dll`（当时位于同一开发版目录；现随便携包输出到 `build/app/`） | 148,480 字节（145.0 KiB） |
| 合计 | **913,920 字节，约 0.87 MiB** |

对比：提交 `2ece858` 的 Frida 版本为 104,155,648 字节，约 99.33 MiB。

主程序与插件都使用静态 MSVC 运行库。主程序导入仅为 Windows 系统 DLL；没有 Frida、QuickJS、V8 或额外运行时 DLL。开发版运行需要同目录的：

```text
BNet-Patcher.exe
agent-hook-x86.dll
signatures/
settings.json（首次运行生成）
logs/
state/
backups/
```

构建依赖只有：

- nlohmann/json 3.12.0，归档 SHA-256 沿用原配置；
- Microsoft Detours 4.0.1，归档 SHA-256 `75df7f1f084acaf83c3b96a90328e93823c2506a97363d50556f1ee700c81f68`。

Frida devkit 及其约 78.8 MB 下载和约 98.80 MiB 静态基线已完全移除。未使用 UPX 或压缩伪装体积。

## 3. 原生注入与 IPC

### 3.1 x64 → x86

- 先验证正式主 Agent、SHA-256、x86 PE 和签名布局。
- 通过 `TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32` 获取 Agent 和 x86 kernel32 的真实模块基址。
- 从 SysWOW64 PE 导出解析 `LoadLibraryW`，支持有界的转发导出检查；不使用控制器本机的 x64 函数地址。
- 远程路径使用普通可写页，完成加载后释放；不使用固定绝对地址。
- 检查 x86 DLL 的 PE machine 和 COFF `IMAGE_FILE_DLL` 标志。
- 模块快照初始化期间的 `ERROR_BAD_LENGTH`、`ERROR_PARTIAL_COPY` 和 `ERROR_NO_MORE_FILES` 采用有界重试，真正超时仍失败关闭。

### 3.2 共享协议

`src/native_protocol.hpp` 定义固定宽度 POD：

- ABI、块长度、状态、宿主/Agent PID、实际模块基址和动态 RVA；
- 最多 8 个目标产品和 64 个事件；
- 每个语言项保留代码及 `mask=1/2/3`；
- root/overlay/effective 的总调用与目标命中计数；
- 队列丢弃计数和插件错误码。

不包含账号、Cookie、令牌、命令行、原始认证响应或 Product Config 原文。x86 插件不使用 JSON。

### 3.3 卸载与看门狗

- DllMain 只做最小初始化，实际工作在线程中完成。
- Detours 事务枚举 Agent 内其他线程，不只更新控制线程。
- 每个包装函数维护活动调用计数。
- 暂停/退出/控制器失联时先 detach，再等待活动调用归零，然后才卸载。
- detach 失败或排空超时保留插件及 IPC，不强行释放执行中代码。
- 控制器被强制结束后，Agent 内看门狗执行同一卸载流程。

## 4. display 备用布局研究修正

原生失败关闭测试发现，`ProductConfiguration +0x2DC` **不是始终为普通语言 vector**。旧研究把无法按 vector 读取的结果当成“空 display”，不够准确。

Agent 9922 存在两种存储形态：

1. **无独立 display 覆盖**：保留一种备用对象。其 `+0x00` 为 `0x3F800000`，`+0x18/+0x1C` 为 `7/8`，`+0x0C/+0x10/+0x14` 为内部数组 begin/end/capacity。
2. **独立 display 覆盖**：当 display 与 supported 不同时，解析器在相同位置写入普通语言 vector。

当前原生策略只把满足全部条件的备用对象视为继承：

- `0x3F800000` marker；
- begin/end/capacity 指针顺序有效；
- 数组跨度不超过 4096 且为 16 字节倍数；
- `7/8` 标记匹配。

满足时保持原对象不变。其他无法识别的布局继续报错，不把任意非法 vector 当作空覆盖。合成测试覆盖备用形态，真实 Agent 早期解析也验证了该处理。

同步修正 `07-research-findings.md` 和 `08-late-attach-research.md` 中“空 display”的表述。这不改变有效输出函数研究结论：有效输出参数本身是普通临时语言 vector。

## 5. 本轮验证结果

### 5.1 构建、单元与静态验证

- Release x64 主程序、x86 插件和 Detours 构建通过。
- `bnp_unit_tests`：产品发现、区域/策略、设置、日志、签名、PE 导出与协议检查通过。
- `bnp_native_injection`：x64 控制器向无害 x86 目标加载探针通过；随后连续 **20 次迭代全部通过**。
- `bnp_native_policy`：合成 Agent string/vector、备用 display、非法指针、Titan 固定 10 语言、其他产品掩码恢复、未知源拒绝通过。
- Agent 9922 真实磁盘签名、相对调用、字符串和布局检查，以及单字节/签名包篡改拒绝：全部通过。
- 只读六产品扫描：Retail/Titan 为 CN，其他四个全球版跳过；语言矩阵与之前一致。
- 暂停态托盘、状态窗口、单实例、退出和无附加测试：通过。

### 5.2 真实 Agent 早期对象层

测试使用控制器先启动和 50 ms 扫描间隔，不使用战网或游戏，不触发语言下载：

- `root_calls = 31`，`root_target_calls = 2`；
- `overlay_calls = 293`，`overlay_target_calls = 29`；
- Retail 与 Titan 均为已保护，随后正常 detach，Agent 保持运行；
- Titan 首批事件为固定 10 语言，全部 `mask=3`，不含 `itIT`；
- Retail 首批事件为自身 11 语言，包含 `itIT`，全部保持原掩码；
- 首批保护事件来自嵌套 overlay 返回点，随后根层调用也完成；
- 没有修改 installed/selected 集合。

这证明当前原生插件可以在真实 Agent 中完成多 CN 产品的配置对象层保护。

### 5.3 晚附加与控制器崩溃

- 晚附加：原生插件加载并进入 ready；两个 CN 产品保持等待，不误报已保护；正常 detach 后 Agent 存活。
- 控制器崩溃：在早期保护生效后强制结束托盘，Agent 内看门狗清理；第二控制器随后接管同一 Agent。
- 第二插件的运行时序言检查通过，证明旧钩子已恢复，而不是仅残留被 patch 的代码。第二控制器正常退出后 Agent 仍存活。

### 5.4 有效输出层

合成 ProductConfiguration 直接调用 `effectiveHook`：

- Titan 从受限临时输出恢复固定 10 语言；
- 其他产品从自己的 supported 恢复语言及 `mask=1/2/3`；
- 目标命中计数正确。

**无战网会话没有自然触发目标产品的有效输出读取，因此上述有效输出结果仍是合成测试，不是实际 Agent 自然调用验收。** 真实战网 UI 和 NGDP 更新继续暂缓。

### 5.5 文件与进程

- 14 份 `.build.info`、Agent EXE、`Agent.dat` 和 WoW Product Config 前后 SHA-256 不变。
- 最近一次动态测试的 `product.db` 字节哈希发生变化，未回写官方数据库。前后逐项比较六产品的 Product、版本、Build Key、区域、类型、installed、supported/display、有效 display、CN 额外标签和 Product Config，全部一致。
- 没有语言包安装、移除、选择或更新操作。
- 测试结束后没有残留托盘、Agent 或无害测试进程。

## 6. 构建与复现

以下命令默认在 `pwsh`（PowerShell 7）会话中执行；当前所有 `scripts/*.ps1` 同时兼容 Windows PowerShell 5.1（`powershell.exe`）。

```powershell
& .\scripts\build.ps1 -Configuration Release
& .\build\bin\bnp_tests.exe .\signatures 'C:\ProgramData\Battle.net\Agent\Agent.9922\Agent.exe'
& .\scripts\test-cli.ps1 `
  -AgentPath 'C:\ProgramData\Battle.net\Agent\Agent.9922\Agent.exe' `
  -RequireLocalBaseline
& .\scripts\smoke-tray.ps1 -RequireLocalBaseline
```

构建目录已统一（2026-12-30）：`build/` 固定为唯一 Ninja 主构建目录（旧 Visual Studio 生成器缓存与 Frida 残留已清理），不再使用 `build/native/`。便携可运行目录固定为 `build/app/`，测试可执行文件在 `build/bin/`，静态库在 `build/lib/`，Win32 子构建在 `build/payload-build/`，测试隔离输出在 `build/test-output/`。

受控 Agent 测试：

```powershell
& .\scripts\smoke-agent.ps1                    # 晚附加、ready、正常卸载
& .\scripts\smoke-agent.ps1 -EarlyAttach      # 早期对象层与多产品保护
& .\scripts\smoke-agent.ps1 -CrashController # 看门狗与第二控制器接管
```

这些研究脚本会启动临时 Agent，并在结束后只结束本次启动的 Agent。已有 Battle.net、Agent 或 WoW 进程时拒绝运行。Agent 自身可能保存 `product.db` 元数据；脚本保留前后副本和哈希，不回写官方文件。

## 7. 仍未完成的发布门槛

- 真实 Agent 自然触发的有效输出读取与掩码验证；
- 真实 CN 战网 UI 三字段、语言安装/选择/移除/重装及 NGDP 更新；
- 多个真实 CN 产品的端到端更新验证；
- 至少一个真实新高版本游戏的完整补丁验收；
- 未来 Agent 版本样本与签名迁移；
- （已于同日完成）WinUI 3 现代可调整窗口、DPI 和共享 Runtime 部署——后续实测记录见 `12-winui-migration.md`；
- 原生插件在不同系统补丁版本上的兼容性和杀软交互评估。

不得把当前原生对象层测试或合成有效输出测试写成正式版端到端验收通过。
