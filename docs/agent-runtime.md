# mdo Agent 会话运行时

本文记录 MDO-6D 的产品层边界。底层执行、工具调度、子 Agent、任务、
MCP、artifact 和事件能力由 xwork 提供；mdo 负责把配置、模型、模块与
Skill 的不可变 generation 组合成一次可追溯的 Agent 会话。

## 对象与生命周期

```text
MdoAgentSession
├─ xwork_agent
├─ xllm_session
├─ model/module/skill catalog snapshots
├─ resolved model routes
└─ acquired module Agent lifecycles

MdoAgentRun
├─ xwork_run
└─ retained MdoAgentSession
```

`MdoAgentSessionCreateWithRuntime()` 接收进程级 `xwork_runtime`，解析并固定
当前 config revision、model generation、module generation、Skill generation
和最终 tool catalog generation。模块或 Skill 在此后 reload，不会改变已经
创建的会话；旧 TCC generation 会一直保留到最后一个使用它的 run 释放。

每个 prompt 使用 `MdoAgentRunCreate()` 创建独立 run。run 会持有 session，
所以调用方可在 run 创建后立即释放自己的 session 句柄。`Start`、`Wait`、
`Cancel` 和 `GetInfo` 直接保留 xwork 的并发与取消语义；`Wait` 超时只结束
本次等待，不隐式取消仍在运行的任务。

通过 `MdoAgentSessionInfo` 与 `MdoAgentRunInfo` 返回的字符串是借用视图，
只在对应 session/run 仍被调用方持有时有效。`xwork_run_result` 由调用方使用
`xworkRunResultUnit()` 释放。

## 选择与继承

主 Agent 默认是不可编辑的内置 `mdo.default`。有效选择顺序如下：

1. 调用方显式指定的 Agent、model、wire protocol、reasoning 和输出上限；
2. Agent descriptor 固定的值；
3. 全局 Agent 配置中的 reasoning、并行工具数、并行子 Agent 数和默认权限；
4. model profile 的默认协议、reasoning 与预算。

模型 profile 是硬上限。Agent 与调用方只能收窄 context、input 和 output
预算。子 Agent 使用自身模型的窗口和输出额度，并共享用户授权、取消、截止时间与执行资源限制。未知
model、协议、reasoning、权限档位和任何越权预算都在 session 创建阶段失败。

托管角色的模型 route 由角色实际选择的 profile、协议与 reasoning 决定。
即使 wire model 名称相同，也不会把两个供应商混用。没有角色绑定的底层
SDK 请求仍要求可以从请求唯一确定 route，否则明确报告歧义。

## Tool、Skill 与子 Agent

工具批次的图片仅用于紧接着处理该批结果的模型请求。中断后继续同一请求时，
支持图片输入的模型仍可查看原图。更早的工具图片用占位文字和引用替代，
保留工具文字和调用 ID。`read_tool_image` 可以用引用重新读取本 Agent 会话
中的有效原图，仍受角色工具范围和模型能力约束。适配只作用于模型请求视图，
原图及工具记录保留在会话中。`read`、MCP、自定义 C 工具及子 Agent 共用这套规则。

用户主动提交的图片不会降级为文本。模型不支持时返回
`profile_image_unsupported`，界面提示选择支持图片输入的模型。
新图片工具结果同时保存文字与图片，避免进入结构化 parts 后丢失文字。
墨斗线上模型在发送前检查序列化后的请求体大小，超出网关 32 MiB 上限时报告请求过大。
有界验证：`tests/test_agent_media_runtime.py`；打包读图与重启继续：
`tests/test_tool_image_packed.py --packed <candidate>`，均使用离线模型。

Agent descriptor 可以声明 tool allowlist、effect ceiling、Skill 列表和子 Agent
能力。mdo 先让 xwork 构造实际工具目录和子 Agent roster，再按 allowlist 与
effect 删除不可用工具。只读档位保留读取与只读委派能力，写入、进程、网络、
外部服务、secret 和计划任务能力会被移除。

只有 Agent 显式选择的 Skill 才会加载正文。正文总注入上限为 512 KiB；外部
Skill 会附加不可信 reference 提示。Skill 声明的每个必需工具必须同时满足：

- 位于 Agent allowlist，或 Agent 未设置 allowlist；
- 存在于最终有效工具目录；
- effect 没有超过 Agent 或父 Agent 的 ceiling。

任一条件不满足都拒绝创建 session。这样不会出现“提示词要求使用某工具，
运行时却已因权限被删掉”的半有效 Agent。

所有带 `MDO_AGENT_SUBAGENT` 的 descriptor 按当前角色的 delegation allow/deny
组成 roster；嵌套委派使用各角色自己的选择。v1 角色的自身工具、模型预算与
委派授权分开，均受用户授权与共享深度/并行资源限制。主 Agent 未声明 delegation
时发布空 roster。完整开发接口、格式及示例见 [Agent 开发](agent-authoring.md)。

## 回调所有权

生产路径在创建 session 时固定 model catalog、校验 profile 和 route。首次
实际模型调用时才解析 endpoint 与 credential reference，并为对应 route 创建
共享的 `xllm_client`；并发调用由 route 锁串行初始化。因此，即使运行环境尚未
配置模型服务，也可以创建和持久化任务；模型调用仍会准确报告配置失败。
secret 只在 client factory 内短暂出现并立即清零，不进入公开 catalog、
session info、日志或持久化数据。

`OnModelComplete` 是离线测试和受控宿主的可注入边界。使用它时仍会完整验证
model profile，但跳过 endpoint 和 credential 解析。调用方若传入任何回调状态，
应同时提供 `OnOwnerRetain` 与 `OnOwnerRelease`；mdo 将整组 model、approval、
permission、hook 和 event 状态作为一个 owner 固定到最后一个物理 xwork Agent
销毁。只提供一个 owner 回调会被拒绝。

注入的 `xllm_response` 必须遵守 xllm 的分配器契约，并能由
`xllmResponseDestroy()` 释放。它不能用 xrt 私有堆分配后交给 xllm/CRT 释放。

## Checkpoint 与有界读取

账本导出使用 `MdoAgentSessionWithCheckpoint()`：先持有 Session 引用并取得
与 Agent 运行相同的排他权，写入 checkpoint，再同步调用有界只读捕获函数，
最后释放排他权与引用。运行或其他账本维护已占用窗口时立即失败；checkpoint
失败时不调用捕获函数。捕获失败保留调用方错误，未给出错误时补充 I/O 错误，
所有失败路径均释放本次取得的资源。普通 `MdoAgentSessionCheckpoint()` 复用
这个实现，传空捕获函数。

捕获函数不能重入该 Agent 的运行或账本维护 API，也不应执行网络操作或等待
用户输入。它保护的是模型账本的 checkpoint 和读取；UI 事件、附件、草稿及
队列仍有各自的写入边界，不能据此宣称全会话目录已经具备原子快照。

## 重启后继续任务

运行在开始前登记本机恢复记录。服务退出与用户主动停止分别记录。
普通对话在输入框为空时用三角形按钮续接原轮，输入新消息后用上箭头放弃原轮并发送。
如果工具结果需要核对，对话会列出待处理的工具调用。

服务启动后，由后台工作线程检查有待发消息的托管队列和进行中的 Goal，按执行容量
恢复能确认被服务中断的运行，无需打开会话。恢复沿用原始输入和会话模型配置，
复用已保存的工具结果。只有确认可安全重试的工具才会自动补跑，其余记为结果未知并
交给 Agent 核对。待发消息按原顺序在恢复的运行结束后继续。主动停止、手动暂停和
缺乏中断证据的旧记录保留人工续接。

## 长期任务与工具目录

主会话按角色工具选择和调度权限安装原生 `goal`。普通提问、创建、续接及压缩后的
执行请求共用一份 `get/create/update` 定义。创建仍要求当前用户明确提出长期任务，
更新必须匹配当前目标代次、账号、运行和预算。子 Agent 与独立成员不继承这个入口。
用于生成摘要的模型请求可以不带工具。业务请求经过角色钩子后，运行时校验工具名、
原生来源和参数定义。任务需要 Goal 时，模型能力或工具选择冲突会阻止请求发送。
此时目标进入等待状态，详情显示 `tool_conflict` 对应的提示。修正设置后点击“继续”
可恢复原目标，等待期间不会循环发出同一请求。

通用续接校验恢复令牌时会读取同一份历史中的主运行标识。只有中断记录与目标所有者
一致才重绑，启动前再次检查目标修订、当前账号、预算和队列。显式停止不能被后台
重启自动撤销。普通消息不会因同一会话有目标而自动扣用目标预算。

同一运行固定已加载的模块实现。新配置在下次运行载入，项目撤销的工具在下次请求
剔除，执行前仍校验权限。仅成功的 MCP `load` 会记录当前会话的工具名、服务名、
远端工具名及配置和参数摘要。最多保留 16 项，重新装载的参数定义合计限制为
128 KiB。服务离线时保留索引，恢复时只接受当前已连接、已发现且仍在授权范围内的
一致定义。索引丢失时仍可用 `tools` 和 `load` 重新发现工具。大于 4 KiB 的参数定义
仍按需发送。

## 初始化与关闭顺序

bootstrap 顺序保持为：

```text
Home -> Config -> Models -> xwork runtime -> Skills -> Web -> MCP -> Modules -> Sessions
```

创建 session 前以上组件必须全部就绪。关闭时先停止并释放所有 run/session，
再按相反顺序卸载 Sessions、Modules、MCP、Web、Skills、runtime、Models、
Config 和 Home。

## 当前验证范围

Windows 真实 xs/TCC 探针覆盖：自定义主/子 Agent、Skill prompt 组合、Ling
Responses 默认选择、generation reload 后旧会话固定、无效 reasoning、缺失
Skill 工具、调用方提前释放 session、异步 run、实际选择信息和 callback owner
平衡。另有严格 GCC 编译、全量静态合同、相关 manager 回归与隔离目录单文件
启动。测试全部是有界功能测试，没有运行压力或高负载测试。

Ling 3.0 Tiny 的三种线上协议已由 catalog 和 client factory 支持。内置地址和
随程序分发的公共访问令牌让默认模型无需用户配置；部署环境可以用
`MDO_LING_*` 变量覆盖。2026-09-23 的隔离 mdo 实例在不设置这些变量时，
分别经 Responses、Chat Completions、Anthropic Messages 完成了真实对话，
每条路径均得到非空模型回复。
