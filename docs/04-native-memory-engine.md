# 原生内存引擎与二进制适配规范

## 1. 双层保护模型

Agent 进程内的产品语言配置在生命周期中经历“JSON 配置解析构造对象”与“按需读取有效显示语言”两个阶段。为同时覆盖**控制器先于 Agent 启动**与**控制器晚于 Agent 启动（晚附加）**两种场景，同时避免网络中间人、磁盘缓存篡改或全进程内存盲扫，`agent-hook-x86.dll` 实现双层幂等拦截：

### 1.1 第一层：配置对象层（`json_root` + `json_overlay`）

- **触发时机**：Agent 启动初始化本地缓存配置（Agent 启动加载 `product.db`/Channels 缓存的完整产品配置均经过同一公共 JSON 根解析器）或从官方配置源拉取/刷新配置时。
- **拦截点**：
  - `json_root` 返回后：识别解析器关联的 `ProductConfiguration` 产品身份，对目标产品应用支持语言与显示语言策略。
  - `json_overlay` 返回后：处理 `cn.config` 等区域/语言/安装覆盖配置（如 `cn.config.display_locales = ["zhCN"]`），在保留 `extra_tags: ["Alternate"]` 等其余覆盖字段的前提下恢复目标显示语言集合。
- **传播特性**：`ProductConfiguration` 在根解析与覆盖解析返回后被复制到 Agent 内部各子系统（复制构造器继承已修改的语言向量），无需重启或重连 Agent，磁盘官方缓存字节与 SHA-256 保持不变。

### 1.2 第二层：有效输出层（`effective_display`）

- **触发时机**：控制器晚于 Agent 初始解析附加时，现存 `ProductConfiguration` 对象不会再次经过 `json_root`。每当 Agent 为 `/game` 状态查询、语言设置查询或更新验证读取某产品的有效显示语言时，均会调用 `effective_display` 计算并填充一个调用方新建的临时语言向量。
- **拦截点**：在 `effective_display` 入口通过 `this` 指针反向定位所属 `ProductConfiguration`（`configuration = ecx - supportedOffset`）精确识别产品；在原函数返回后，仅针对目标产品修正本次调用新建的**临时输出向量**，不扫描进程堆，也不改写现存 `ProductConfiguration` 对象。
- **下游覆盖范围**：该临时向量同时进入 `/game` 状态序列化函数（按掩码拆分生成 `display_locales`、`supported_speech_languages`、`supported_text_languages`）与更新验证函数（校验 `installed_locales` 有效性），因此一次输出保护即可保持战网 UI 三字段与 NGDP 更新验证状态一致。
- **状态转换**：晚附加成功后、目标产品第一次触发有效读取前，控制器将该产品标记为 `waiting`（黄色过渡态“已接管，等待产品状态读取”）；首次目标保护事件到达后转为 `protected`（绿色“已保护”）。

### 1.3 幂等与失败关闭约束

- 两层操作在修改前均先检查当前向量：若已与目标集合（含语言代码及掩码）完全一致，标记 `unchanged = true` 直接返回，绝不重复追加。
- 非 Titan 中国产品仅在源向量为完整官方集合、继承哨兵态或已知单语言限制 `zhCN (mask=3)` 时执行 `vector_assign` 恢复；若遇到未知子集或异常元素布局，立即报错（`unexpected_product_display_source`）并保留原内存不动。
- 所有针对 Agent 内存的原始读取与写入均封装在受控 SEH（`__try` / `__except`，仅捕获 `EXCEPTION_ACCESS_VIOLATION` 与 `EXCEPTION_IN_PAGE_ERROR`）边界函数中，防止异常指针导致宿主 Agent 崩溃。

## 2. Agent `2.42.2.9922` 二进制基线与内存布局

以下 RVA 与结构偏移是签名包 `signatures/agent-9922.json` 的静态与动态逆向基线证据，**仅绑定于该已知版本二进制**，严禁作为跨版本硬编码常量复用。

### 2.1 样本标识

| 属性 | 基线值 |
|---|---|
| Agent 版本 | `2.42.2.9922` |
| PE 架构 | 32 位 x86（`IMAGE_FILE_MACHINE_I386 = 0x014C`，PE32 `0x010B`） |
| 默认镜像基址 | `0x00400000`（运行时受 ASLR 影响，必须使用实际模块基址 + 动态 RVA） |
| 文件 SHA-256 | `0f08c8e92bb8dac9b672c51c31e9fb66cf187db8bf44a8b1aab4cd03e7f76981` |

### 2.2 核心函数关系表

| 符号角色 | RVA (Hex) | RVA (Dec) | 调用约定与职责说明 |
|---|---:|---:|---|
| 配置解析外层包装器 | `0x5B0B5` | `372917` | 启动缓存与在线配置的公共解析入口（内部 `0x5B0B8` 调用 `json_root`） |
| `json_root` | `0x5A375` | `369525` | `__thiscall`：完整产品根配置解析函数，配置对象层挂钩点 1 |
| 递归配置分发器 | `0x5AC3D` | `371773` | 在完整配置块与区域/安装覆盖块之间分派 |
| 完整 `all.config` 解析 | `0x5A4FA` | `369914` | 解析产品代码、`supported_*`、`display_*` 等顶层字段 |
| `json_overlay` | `0x5ACD2` | `371922` | `__thiscall`：区域/语言/安装覆盖解析函数，配置对象层挂钩点 2 |
| `locale_merge` | `0x5DD63` | `384355` | 合并通用/语音/文本三组语言数组并按位或合并掩码；用于定位 `append` |
| `append` | `0x5329F` | `340639` | `__thiscall(vec, &agentStr, &mask)`：由 `locale_merge + 0x48` 相对调用解析 |
| `vector_assign` | `0x59EE6` | `368358` | `__thiscall(dstVec, srcVec)`：Agent 原生语言向量深拷贝赋值函数 |
| `effective_display` | `0x713C9` | `463817` | `__thiscall`：计算有效显示语言并写入新建临时输出向量，有效输出层挂钩点 |
| 语言状态序列化器 | `0x4384E` | `276558` | 消费 `effective_display` 输出，按掩码生成 UI 的三个语言列表字段 |
| `installed_validation` | `0xB82FE` | `754430` | 更新流程中遍历 `installed_locales` 并调用 `0x713C9`（于 `0xB8322`）校验合法性 |
| `ProductConfiguration` 构造/复制/赋值 | `0x701CD`<br>`0x6FF1A`<br>`0x709D0` | `459213`<br>`458522`<br>`461264` | 默认构造、复制构造与赋值运算符，决定对象尺寸与字段继承语义 |

**调用点隔离警告**：`locale_merge`（`0x5DD63`）在二进制中共有 4 处直接调用（`call` 指令位于 `0x5A6B8`、`0x5AA1B`、`0x5ADB5` 与 `0x3DC86`）：前 3 处分别对应完整配置 `supported_locales`、完整配置 `display_locales` 和覆盖配置 `display_locales`，而第 4 处（`0x3DC86`）属于**游戏语言设置逻辑**而非 `ProductConfiguration`。因此严禁无差别挂钩 `locale_merge`；本引擎仅挂钩 `json_root`、`json_overlay` 与 `effective_display`。

### 2.3 `ProductConfiguration`、字符串与向量布局

Agent 内部容器具有特定内存布局与堆分配所有权，严禁使用宿主编译器的 `std::vector` / `std::string` 直接强转或手工伪造堆块：

1. **`ProductConfiguration` 对象（总大小 `0x398` = 920 字节）**：
   - `+0x000`：产品代码 `AgentString`（如 `"wow"`、`"wow_classic_titan"`）；解析器对象的首字段 `[parser + 0x00]` 存放指向当前 `ProductConfiguration` 的 32 位指针。
   - `+0x2C0`（704）：有效支持语言向量（`supported_locales`）。`effective_display` 调用时的 `ECX` 即指向 `configuration + 0x2C0`。
   - `+0x2DC`（732）：显示语言共享存储区（`display_locales`，紧邻 `+0x2C0` 之后偏移 `28` 字节）。
2. **`+0x2DC` 显示语言区的双态布局（关键安全校验）**：
   - **独立覆盖态**：当 `display_locales` 与 `supported_locales` 不同（如 `cn.config.display_locales = ["zhCN"]`）时，该位置存放标准 12 字节语言向量头（`begin`、`end`、`capacity` 指针）。
   - **无独立覆盖继承哨兵态**：当产品未定义独立 `display` 覆盖时，`+0x2DC` **不是空 vector**，而是保留内部备用对象：
     - `+0x00` 固定为 32 位浮点 `1.0f` 标记 `0x3F800000`；
     - `+0x0C`、`+0x10`、`+0x14` 为内部存储区的 `begin`、`end`、`capacity` 指针（满足非空、`begin <= end <= capacity`、跨度 `<= 4096` 且为 16 字节整数倍）；
     - `+0x18` 与 `+0x1C` 固定为 `7` 与 `8`。
   - 插件 `readDisplayVector` 仅在上述哨兵条件**全部匹配**时判定为 `inherit = true` 并保持原对象不变；任何其他不满足标准向量对齐的字节布局一律判定为非法布局并失败关闭。
3. **语言向量元素（大小 `0x1C` = 28 字节）与 `AgentString`（大小 `0x18` = 24 字节）**：
   - 元素 `+0x00..+0x17`：`AgentString`（`+0x10` 为 32 位 `size`，`+0x14` 为 32 位 `capacity`；`capacity < 16` 时 `+0x00..+0x0F` 为内联 SSO 字符缓冲，`capacity >= 16` 时 `+0x00` 为堆字符指针）。
   - 元素 `+0x18`（24）：32 位无符号能力掩码（合法值域 `1..3`）。
   - 追加或复制元素必须调用 Agent 自身的 `append`（传入 `capacity = 15` 的内联短字符串模板，由 Agent 自身堆分配器管理内存）与 `vector_assign`，确保析构时堆所有权完全一致。

## 3. 多级版本适配层（`Version Adapter`）

控制器在附加任何 Agent 进程前，先由 `verifyAgentAdapter`（`src/adapter.cpp`）对磁盘 `Agent.exe` 与 `signatures/*.json` 执行完整离线校验：

1. **SHA-256 与 PE32 结构校验**：计算目标二进制 SHA-256 精确匹配签名包；验证 DOS/PE 签名、`Machine == 0x014C`（x86）、PE32 Optional Header `0x010B` 及节区边界合法性。
2. **结构偏移一致性校验**：核对 `product_configuration_size == 920`、`locale_element_size == 28`、`locale_mask_offset == 24`、`display_offset == supported_offset + 28` 且不越界。
3. **唯一通配符签名扫描**：在可执行节区中扫描 `json_root`、`json_overlay`、`locale_merge`、`effective_display` 与 `installed_validation` 五个函数的通配符字节模式（`??` 屏蔽重定位绝对地址）；每个签名在全二进制可执行节中**匹配次数必须恰好为 1**，且命中 RVA 与签名包一致。
4. **相对调用链与序言校验**：
   - 因 `append` 的短通用序言在二进制中存在多处匹配（不唯一），适配层不对其单独扫签名，而是验证已唯一确认的 `locale_merge + 0x48` 处 `E8` 相对 `call` 位移精确指向 `append.rva`，并核对 `append` 与 `vector_assign` 入口精确序言字节。
   - 验证 `merge_callers`（4 处）、`effective_callers`（3 处）与 `root_callers`（1 处）的 `E8` 相对调用目标全部吻合。
5. **关键字符串引用校验**：验证 `json_root`、`json_overlay` 与 `effective_display` 函数体内指定偏移处的 `push <imm32>`（`0x68`）指令精确引用 `"product"`、`"supported_locales"`、`"supported_speech_locales"`、`"supported_text_locales"`、`"display_locales"`、`"display_speech_locales"`、`"display_text_locales"`、`"acct-"`、`"geoip-"` 等 C 字符串常量。
6. **重连标志门禁**：核对 `allow_controlled_reconnect == false`。
7. **进程内运行时复核**：插件注入目标进程后，在实际 `agentBase + RVA` 地址处再次读取并核对 5 个核心目标函数的机器码序言（`verifyRuntime`），确认内存映像未被第三方篡改或重复挂钩后才提交 Detours 事务。

任一步骤失败均立即中止附加并报告具体错误码（如 `unsupported_agent_hash`、`signature_not_unique`、`call_relationship_mismatch`、`string_reference_mismatch`、`native_runtime_prologue_mismatch`）。

## 4. 跨位数注入、共享协议与安全卸载

### 4.1 x64 → x86 远程模块解析与注入（`src/native_injector.cpp`）

64 位控制器绝不能将自身地址空间的 x64 `LoadLibraryW` 地址传给 32 位 Agent。受控注入步骤如下：

1. 验证本地 `agent-hook-x86.dll` 存在且本身为合法 x86 `IMAGE_FILE_DLL`。
2. 以 `TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32` 拍摄目标 Agent 的 32 位模块快照（对进程初始化期间暂态的 `ERROR_BAD_LENGTH`、`ERROR_PARTIAL_COPY`、`ERROR_NO_MORE_FILES` 执行有界重试），获取 `Agent.exe` 真实运行基址与 SysWOW64 `kernel32.dll` 32 位基址。
3. 解析远程 x86 `kernel32.dll` 的 PE 导出表计算 `LoadLibraryW` 真实远程入口（含转发导出有界检查），不使用任何硬编码系统地址。
4. 在目标进程分配普通 `PAGE_READWRITE` 页写入插件绝对路径，通过 `CreateRemoteThread` 调用远程 `LoadLibraryW` 等待加载完成，随后立即 `VirtualFreeEx` 释放路径缓冲页。

### 4.2 共享内存 POD 协议（`src/native_protocol.hpp`）

控制器与插件按目标 Agent PID 建立一组 `Local\` 命名内核对象，不在插件侧引入套接字、管道或 JSON 解析器：

- `Local\BNet-Patcher.Native.Shared.<pid>`：承载 4 字节对齐的固定大小 `SharedBlock`（`ABI_VERSION = 1`），包含状态机枚举（`Empty` / `ConfigReady` / `Attaching` / `Ready` / `Error` / `Stopped`）、宿主与 Agent PID、实际模块基址、5 个动态 RVA、结构偏移、最多 `MAX_PRODUCTS = 8` 个待保护产品目标、容量为 `EVENT_CAPACITY = 64` 的单生产者单消费者环形事件队列、丢包计数 `queueDrops`、错误码缓冲以及三层钩子的总调用/目标命中原子计数器。
- `Local\BNet-Patcher.Native.Ready.<pid>`：插件完成校验并提交 Detours 钩子（或启动失败）时置位。
- `Local\BNet-Patcher.Native.Stop.<pid>`：控制器请求暂停或退出时置位通知插件卸载。
- `Local\BNet-Patcher.Native.Stopped.<pid>`：插件完成钩子拆除与调用排空后置位。

协议块仅传输产品 `uid`/`product` 代码、层级名、错误码与语言掩码对，不包含任何账号信息、令牌或原始配置文件文本。

### 4.3 `__thiscall` 桥接、全线程事务与看门狗卸载

- **调用约定桥接**：x86 MSVC 成员函数使用 `__thiscall`（`ECX` 传 `this`，被调方清栈）。插件以 `__fastcall(void* ecx, void* edx, ...)` 声明包装函数与 trampoline 指针（`EDX` 占位忽略，栈参数与被调方清栈行为与 `__thiscall` 完全一致），保证栈平衡与寄存器语义零偏差。
- **Loader Lock 隔离与全线程事务**：`DllMain` 仅调用 `DisableThreadLibraryCalls`、打开已存在的命名共享内存与事件句柄并创建后台工作线程，不在 loader lock 内执行任何挂钩或等待。工作线程在 `DetourTransactionBegin()` 后通过 `TH32CS_SNAPTHREAD` 枚举当前 Agent 全部线程逐一调用 `DetourUpdateThread`，防止其他线程正处于被改写指令序言边界。
- **活动调用排空与崩溃看门狗**：
  - 每个钩子入口通过 RAII `ActiveCall` 原子增减 `g_activeCalls`。
  - 工作线程通过 `OpenProcess(SYNCHRONIZE, FALSE, hostPid)` 持有控制器进程同步句柄，并在 `WaitForMultipleObjects` 上同时等待 `g_stopEvent` 与 `g_hostProcess`。无论是控制器正常暂停/退出发信号，还是控制器进程异常崩溃终止，都会立即唤醒卸载流程。
  - 唤醒后先执行全线程 `DetourDetach` 事务恢复原始指令序言，再轮询等待 `g_activeCalls == 0`（最长 3 秒）。若全部归零则置 `StateStopped` 并调用 `FreeLibraryAndExitThread` 彻底卸载 DLL；若 `DetourDetach` 失败或超时仍有线程未退出包装体，插件主动放弃 `FreeLibrary`（返回 `1` 保留代码页、trampoline 与同步锁驻留至 Agent 退出）并写入 `native_detour_detach_failed` / `native_active_hook_drain_timeout` 错误码，严防卸载正在执行的代码页引发访问冲突。
