# mdo 会话存储合同

## 回收站彻底删除

当前会话移到回收站或彻底删除成功后，工作区立即切换到所属项目的新建会话界面，
清除旧会话的显示与发送上下文；删除其他会话不会切换当前工作区。移到回收站保留
会话记录和草稿，服务端拒绝删除时保留原页面。

回收站会话在侧栏和会话标题菜单中提供“恢复”和“彻底删除”。彻底删除必须确认，
会移除该会话目录中的记录、草稿、图片、队列、回执和产物，以及对应的旧迁移提示词。
仅引用这个会话的全局草稿和上次打开记录随同一事务删除；其他会话、项目定义、项目草稿、
记忆、工作区源文件和不可变的备份还原回执保留。

`POST /api/v1/projects/{project}/sessions/{session}/purge` 不接受请求体，要求当前的
`If-Match: "mdo-session-ID-N"` 和宿主写入令牌。当前状态必须为 `trash`，版本变化返回
412。操作取得项目独占生命周期租约；仍有会话/运行对象、备份捕获或其他读写占用时返回
409 `session_purge_busy`，不会删除数据。

清理复用 Home 删除事务，新会话范围清单使用版本 3，只接受精确的会话目录、旧提示词和
受锁保护的关联全局引用。提交前异常会回滚，提交后中断由重启恢复继续清理。成功响应包含
`deleted: true`；`restart_required: true` 表示删除已提交，仍需重启完成清理。缺失会话返回
404，客户端不会自动重发删除请求；确认响应丢失时仅读取会话以核对是否已不存在。

删除当前会话后页面进入新任务，移除本地草稿引用并取消对应的在途保存，列表立即移除该项。
回归见 `tests/test_session_purge_runtime.py`、`tests/test_session_purge.mjs` 和
`tests/test_session_purge_browser.py`，均使用临时会话和独立 Home。

本文记录 MDO-7A～7C 的持久会话、事件回放和高级操作。mdo 负责产品身份、生命周期和目录索引；
xllm-session 继续拥有模型上下文账本、snapshot、journal 与恢复语义。两层不得
各自保存一份消息历史。

## 目录与权威数据

每个会话位于外部 Home 的固定目录：

```text
sessions/<project-id>/<session-id>/
├─ meta.json
├─ snapshot.json
├─ journal.jsonl
├─ ui-events.jsonl
├─ .runtime.lock
└─ artifacts/
```

`project-id` 和 `session-id` 只能使用有界的 ASCII 字母、数字、`-`、`_` 和
非首位的 `.`。新 session ID 由 xrt XID 生成，末级目录通过 Home 的锚定 root
独占创建。创建 Agent 失败时会删除已知的 journal、snapshot、meta、空 artifact
目录和空 session 目录，不向 catalog 留下半创建条目。

`snapshot.json` 与 `journal.jsonl` 是 xllm-session 的权威账本。新会话先附加
journal，再由 xwork 在稳定边界 checkpoint；重开会话必须使用
`xllmSessionRecover()` 同时处理二者。恢复出的 context/input/output 上限不得
超过当前所选模型和 Agent profile，否则恢复失败。

`artifacts/` 是该会话的默认 artifact 根。artifact registry 与事件源仍由
xwork 管理；mdo 把该会话收到的 xwork 事件写入独立的 `ui-events.jsonl` replay
层。UI 事件不会成为模型上下文的第二份真值。

上下文用量由 xllm-session 持有：最近一次有效主模型调用的服务端 input+output
构成基准，锚点后的消息、工具结果与提示词净增长另行估算。snapshot v4 的可选
`context_usage` 与 journal 的 `usage` 操作保存基准、消息位置和模型指纹；同模型重开
继续使用，切换模型或压缩后重建。旧记录缺少基准时估算现存上下文，不能视为无压力。
UI 事件中的可选 `context` 仅投影基准、增长、预计输入、预算与压缩阈值，供圆环显示；
它不替代原生账本。备份导入保留并验证这些新增可选字段。

`.runtime.lock` 是保留的空锁文件。活动 Agent 在其上持有跨进程非阻塞独占锁，
进程内还登记一份可观察的 active lease。lease 由 Agent callback owner 保活，
所以调用方释放 `MdoSession` 后，只要 run 仍持有 Agent，就不能从另一个句柄或
进程再次打开同一个 journal writer。锁文件本身会保留，以避免解锁后删除再创建
造成 inode 竞态。

## UI event replay

每条新事件是单行 schema v14 JSON，读取时仍支持 v1 至 v13。事件包含 session-local `event_id`、xwork 原始事件
ID、Unix 微秒时间、project/session、kind、Agent/run/task/artifact 血缘、tool
元数据、effect、终态和有界文本。文本最大 64 KiB，单条记录最大 96 KiB。
事件先完成持久化，再调用产品注入的 event callback；写盘失败会让 callback
返回 false，请求 xwork 协作取消当前运行，不能在事件审计失败后静默继续。

v13 的 `model_done` 增加 `model_usage`，保存模型报告的缓存读取、写入和推理
计数，以及发送前系统、用户、助手、工具结果和工具定义的五项输入估算。
不增加消息正文副本。历史记录没有的分项不从其他调用补齐。SDK 将缺省计数
与零合并，所以 API 只在明确获得有效的正缓存读取数时返回命中与未命中拆分。
缓存命中仍占上下文，写入量已在输入统计内。分支沿用原事件的计数。
v14 在取得请求预览时把以下诊断字段写入 `model_usage`，分支和回放保留这些字段。
`tool_count` 和 `mcp_count` 统计请求中的工具总数和 MCP 工具数。
`goal_present` 表示请求声明了内置工具，`goal_bound` 表示请求发出前已经绑定长期任务。
普通对话可以有前者而没有后者。创建目标的请求成功后，后续请求才显示绑定。

`tool_fingerprint` 取有序工具名、描述、参数定义与严格模式，`system_fingerprint`
取系统消息文本及其文本分段。两个字段均使用长度分隔的 SHA-256 前 64 位，
不保存原文。它们用于本机前后比较。实际缓存命中量以供应商返回的计数为准。
`tool_change` 是同一运行实例内的变化线索。首次记录为 `initial`，工具清单相同为
`stable`，其他提示包括模型切换、权限筛选、MCP 变化、角色或配置变化。
新记录不保证可由旧版客户端回读。

事件文件不再有自动裁剪上限。历史保存在 `ui-events.jsonl`，仅用户明确清空、
编辑或重试时才移除对应范围。模型上下文整理不会删除显示历史。旧版本已经
裁掉的记录无法凭空恢复，replay 仍能通过首个 ID 与 cursor 明确报告
`history_lost`。启动时不完整尾行会先以换行封口；损坏的完整记录在 replay
中形成 history gap，但不阻止 xllm-session 恢复或后续事件继续使用更大的 ID。

`MdoSessionEventReplay()` 返回引用计数 owned snapshot，字符串由 snapshot
持有。调用方提供 `after_event_id` 与最多 1000 条的 limit；返回 next cursor、
当前文件 latest ID 和 history-lost 标志。读取按单行分段进行，按 event ID
二分定位文件字节区间，内存与单次请求条数有关，不随整个历史文件大小增长。
这样 Web API 可以按 cursor 重连，无需让前端读取文件或依赖进程内数组。

`GET /api/v1/projects/{project}/sessions/{session}/turns?before=0&limit=64`
反向读取最近的顶层用户回合摘要，返回 `first_event_id`、`end_event_id`、问题、
最终回答前缀、状态和时间，以及 `next_before`、`has_more` 和 `latest_event_id`。
`before=0` 表示最新页，其他值只返回起始 ID 更小的回合；limit 为 1–64，页内
按时间正序。摘要由原始 JSONL 派生，不写额外索引或复制会话数据库。读取旧页
同样从其字节位置开始，忽略子 Agent 起点和没有新用户输入的恢复起点。

`GET .../conversation` 按公开回复及其前面的执行过程分页。如果最新页从用户
回合中间开始，主 Agent 回复会携带 `action_prompt`：来自同一文件视图的原始
用户消息 ID、持久化序号、文本预览和附件引用。输入定位最多额外扫描 16 MiB，
文本预览最多 4096 字节；遇到历史截断、损坏记录或不可恢复的输入时不提供定位。
这些信息不增加可见用户消息，不改变分页游标，也不写入 journal 或模型上下文。
前端校验文件 epoch 与定位 ID 后立即提供分支、重试操作；长输入在操作时按原始
事件 ID 获取全文。继续加载历史时，原始用户消息仍只显示一次。

## meta.json schema v2

`meta.json` 是严格的 UTF-8 JSON 对象，最大 64 KiB，必须恰好包含以下字段：

- schema 与并发：`schema_version`、`revision`；
- 身份：`id`、`project_id`、`title`；
- 固定运行选择：`agent_id`、`model_id`、`protocol`、`reasoning_effort`、
  `max_output_tokens`、`workspace_root`；
- 时间与状态：`created_at_us`、`updated_at_us`、`status`、
  `previous_status`、`pinned`；
- 追溯信息：`config_revision`、`model_generation`、`module_generation`、
  `skill_generation`；
- 分叉来源：`parent_session_id`、`forked_through_sequence`。普通新建会话的
  parent 为空且分叉序号为零。

读取器继续接受字段数严格固定的 schema v1，并把分叉来源解释为空；任何后续
元数据更新都会写成 schema v2。未知字段、字段缺失、非法来源 ID，以及无 parent
却带有非零分叉序号的记录都会被拒绝。

文件不保存 endpoint、credential reference、API key、回调地址或任意 secret。
workspace 在创建时转成绝对路径。模型 completion、审批、权限、hook 和 event
回调属于当前进程；调用方重开会话时通过 `MdoSessionRuntimeOptions` 重新注入。

初次发布和每次修改都使用同目录临时文件、flush、可读 `.bak` 与原子替换。
进程内 generation 表示 catalog 可观察变化；单会话 `revision` 是磁盘上的并发
令牌。修改前会重新读取 meta 并核对 revision。若另一个句柄已经提交新版本，
当前操作返回 context conflict，调用方必须重新加载，不能覆盖较新的字段。

## 生命周期

状态只有三种：

```text
active <-> archived
   |           |
   +-> trash <-+
         |
         +-> previous status
```

- `active` 可以创建 Agent 并恢复模型账本；
- `archived` 保留全部数据，但 `MdoSessionOpen()` 拒绝创建 Agent；
- `trash` 是可逆逻辑删除，不移动或永久删除目录；进入时清除 pinned，并记录
  原先的 active/archive 状态；
- restore 回到进入 trash 前的状态。

`MdoSessionLoad()` 只加载元数据，适合归档与回收站管理，其 Agent 引用为空。
catalog 与 info 的 `RuntimeOpen` 是瞬时字段，不进入 meta。归档和移入回收站会
拒绝仍有活动 runtime 的会话；重命名和置顶仍可在 revision 规则下执行。
已有活动 Agent 句柄的生命周期由引用计数保证；状态修改控制后续打开，不会在
任意线程中强制销毁调用方仍持有的 run。

## 搜索、账本维护、分叉与导出

`MdoSessionCatalogSearch()` 在不可变 catalog snapshot 上过滤 project、状态、
置顶和文本。文本覆盖 title、会话/项目/父会话 ID、Agent、model 与 workspace；
ASCII 字母忽略大小写，其他 UTF-8 字节精确匹配。默认最多返回 100 条，公开上限
1000 条。底层 catalog 最多载入 10000 个有效会话和 1024 条诊断，达到上限时
保留明确诊断，避免损坏或超大目录形成无界内存增长。

清空、截断、检查点和读取实时账本末尾 sequence 都会占用与 Agent run 相同的
排他运行窗口，运行中调用会失败。已完成回合的分叉另有只读路径。`MdoSessionTruncateAfter()` 只接受
xllm-session 判定合法的 message sequence，不能切开 tool call/result 对；成功
后立即 checkpoint。`MdoSessionClear()` 清理旧上下文后重新写入当前组合系统
提示词，再 checkpoint，因此下一轮不会丢失 Agent 身份和 Skill 指令。

消息编辑与重试使用 `MdoSessionTruncateMessage()`，同时提供保留边界和原始
顶层 `agent_start` 的事件 ID。账本 sequence 在截断后可能复用，单靠新 revision
或相同 sequence 无法证明用户选择的仍是原消息。该接口在准备 UI 裁切前检查
事件仍存在、深度为 0 且 sequence 等于保留边界加 1；检查与维护由 manager
串行，首条消息的清空计划也必须检查原始记录。来源不匹配返回
`MDO_SESSION_MESSAGE_CHANGED`，不写入元数据、模型账本或 UI 日志。
原 `MdoSessionTruncateAfter()` 保留通用账本维护语义。本检查不提供截断后运行
启动的整体原子事务，也不改变外部窗口的时间线刷新机制。

`MdoSessionFork()` 只接受打开且 active 的源会话。调用方可指定合法 sequence，
也可用 `UINT64_MAX` 选择当前保留尾部。子会话获得新的 session ID、snapshot、
journal、UI event、artifact 根和 runtime lease；模型历史是深拷贝的合法前缀，
后续写入与父会话相互独立。子 meta 记录直接父会话和实际分叉序号。非法边界、
Agent 恢复或元数据发布失败都会关闭 lease，并删除已知半成品目录。

运行中从历史回复分叉时，`MdoRunForkSource()` 持有源会话引用，通过
`Turn.EventFloor` 定位本轮最初的顶层 `agent_start`，以上一条账本序号为上限。
停止后恢复仍沿用本轮原始起点，所有尝试都留在父会话。创建时
`MdoSessionForkAtLimit()` 从已原子写入的快照加载独立账本，不接管运行中的
journal。非空分支还要求 UI 日志中下一轮顶层用户消息的序号恰好等于分叉
序号加一。缺少边界证据、账本已丢弃该前缀或涉及多个成员账本时拒绝复制。
分支与父会话各自运行，仍共享同一项目工作目录。

`MdoSessionExportJson()` 通过 `MdoAgentSessionWithCheckpoint()` 占用排他窗口、
写入 checkpoint，并在同一窗口内完成有界文件读取，避免下一次运行在读取前
改写 snapshot。metadata 的 revision 校验与读取另由 session manager 锁串行；
陈旧 handle 拒绝导出，未打开的 handle 返回明确的 context 错误。最后返回 owned 的 export
schema v1 JSON envelope，其中嵌入当前 `meta` 和 xllm `snapshot`。snapshot 读取
上限为 32 MiB。artifact 与 `ui-events.jsonl` 具有独立的大小、隐私和回放语义，
不混入该 envelope；调用方需要时应分别导出。

2026-10-01 的确定性运行探针验证：捕获期间排他权持续有效；成功、带错误失败、
无错误失败、checkpoint 路径缺失以及已占用窗口均正确处理；嵌套拒绝不会误放
原有运行窗口，空 error 参数可以使用。会话探针另验证元数据读取失败后 size 为
零、账本可继续访问并能重新导出。全部使用小型本地数据，不做压力测试。

## Catalog 与故障边界

catalog 是引用计数的不可变 owned snapshot。它扫描 `sessions/` 下的项目与会话
目录，并按状态、置顶、更新时间和 ID 稳定排序。调用方得到的 `MdoSessionInfo`
是定长值拷贝，不借用 manager 内部字符串。

单个丢失、损坏或不符合 schema 的 `meta.json` 会生成带路径的结构化诊断，
不会隐藏其他有效会话。无法读取顶层目录、目录迭代失败或内存不足会使整个
snapshot 失败，因为此时无法保证列表完整。

无窗口的单文件首次启动只初始化 manager，不创建 `mdo-home`；Windows 原生 GUI 会先在 Home 内创建 WebView2 缓存。第一次真正创建会话时
才建立外部 Home 与目录。所有目录枚举、元数据读写和清理都经过 Home 的锚定
文件系统接口。

## 当前验证范围

Windows 真实 xs/TCC 探针覆盖空 catalog、新建、多轮模型调用、checkpoint、
进程内释放后恢复、历史 prompt/answer 可见、搜索、导出、合法与非法分叉、
分叉来源、截断后重开、清空后系统提示词重建、清空后再次恢复、重命名、置顶、
归档阻止打开、回收站、还原、陈旧 revision 拒绝、失败创建/分叉回滚、schema v1
兼容、schema v2 写入、损坏 meta 隔离、重复 runtime 拒绝、事件 cursor、重开续号
和损坏尾部隔离。另有 51 项静态合同、严格 GCC C11 unity 编译、9 个真实
xs/TCC 有界探针、完整单文件重建及隔离目录 5 秒零写启动。测试全部有界，
没有运行压力或高负载测试。

## 大会话的可移植备份

完整备份和设备传输读取同一组文件。goal.json 用实时解码器验证，导入时保留目标、标准、进度、预算和账号约束，取消源设备的执行绑定，活动、等待或暂停的目标需要在目标设备核对后手动继续。清除目标留下的版本文件也可备份。

对原始数据超过 16 MiB 的会话，编码器按 64 KiB 输入块压缩较大的历史、快照和日志。压缩有效的条目标记为 gzip+base64，声明大小和 SHA-256 始终对应解压后的原文。旧客户端不能解读压缩条目。解码前检查声明和路径预算，并限制解压输出。当前保护上限为单份历史 320 MiB、原始总量 512 MiB、文件 8192 个，传输 JSON 仍限 96 MiB。大文件压缩和 Base64 按块处理，捕获文件与最终文档仍占用内存。

使用 tests/test_packed_restore.py --packed <程序> --large-history 检查完整回读和恢复。
