# mdo Agent 会话运行时

xllm 处理模型协议与回放，xllm-session 管理账本、窗口和整体压缩。xwork 执行主子 Agent、工具、Skill 和 MCP，负责工具结果定稿和恢复。mdo 提供项目、账号、权限、配置、界面及持久化位置。各层的独立验证见[重构验证记录](agent-infrastructure-validation.md)。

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
和最终 tool catalog generation。热重载后，原有实例保留所引用的 TCC 代码。执行前仍要检查权限和撤销状态。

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

xwork 在首次交付时决定工具图片是否随文字发送。视觉模型收到有效图片和引用，纯文本模型收到可读说明。PNG 头部无效时标记工具失败。图片、文字、调用 ID 和是否附图一起定稿。同一窗口的后续请求与重启均保留这份结果。`read_tool_image` 可以通过获准的引用显式回读，产生新消息。原件和引用的生命周期见[工具结果与原文回读](tool-context.md)。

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

创建会话时固定模型目录并校验 profile 和 route。xwork 对普通生成和压缩摘要逐次调用 `OnAcquireModel`。成功取得的 `xwork_model_route` 提供借用的 xllm 客户端、请求头、回放身份、上限和工具筛选。`Admit` 只能检查最终视图和预留预算，`Release` 负责结算用量并释放租约。凭据由产品在运行时解析，不写入可见目录、会话信息、诊断日志或模型账本。

一次传输由 xllm 完成。xwork 决定是否重试、纠正或中止。离线测试通过 `xllm_client_config.OnExchange` 接收序列化请求并供应模拟报文，仍执行协议编码、解码与终态检查。

自定义回调状态必须成对提供 `OnOwnerRetain` 与 `OnOwnerRelease`。模型、审批、权限、钩子和事件共享的 owner 会保留到最后一个物理 xwork Agent 销毁。异步子任务可能比根运行更晚释放。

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
复用已保存的工具结果。只有确认可安全重试的工具才会自动补跑，无法确认外部效果时由用户核对。待发消息按原顺序在恢复的运行结束后继续。主动停止、手动暂停和
缺乏中断证据的旧记录保留人工续接。

普通对话收到明确的临时拒绝后，只有在未交付模型数据、没有待核对工具且预算允许时才可登记恢复计时器。若用户在回包前已选择同一供应商、同一协议的另一实际模型，调度器可立即用新模型续接原轮。原尝试和续跑有各自的运行 ID，共享轮次 ID、用量和重试上限。调度时核对会话、用户选择和当前目录，派发前再次校验路由、权限及恢复令牌。切换别名、跨供应商、跨协议或依赖在线账号租约时不自动转交。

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

[会话运行时](../tests/test_agent_runtime.py)覆盖角色、Skill、生命周期和回调归属。[会话续接](../tests/test_conversation_resume_runtime.py)覆盖停止、切换模型和重启。[三协议连续任务](../tests/test_packed_agent_continuity.py)对照原生 xwork 与实际打包程序。测试使用本机模拟端点。产品使用个人配置或登录后取得的在线模型租约，安装包不内置供应商访问令牌。
