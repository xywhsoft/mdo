# mdo 服务化实施记录

[六阶段目标与验收条件](mdo-service-api.zh-CN.md) · [改造前操作清单](mdo-service-routes.zh-CN.html)

[本机接入](local-api.zh-CN.md) · [OpenAPI 3.1](openapi.json) · [Python、MCP 与 Webhook](integrations.zh-CN.md)

[服务端持久化专项排查与复测方法](persistence-audit-1.3.2.md)

| 阶段 | 进展 | 验收依据 |
| --- | --- | --- |
| 0 现状基线 | 已通过 | 下方的隔离探针与入口清单 |
| 1 公共执行服务 | 已通过 | 前端和 SDK 保持原契约，原生队列无需构造 HTTP |
| 2 提交与查询 | 已通过 | 无页面派发、回执、取消、恢复、问答和历史一致性 |
| 3 本机接入 | 已通过 | 开关、应用与 Key、权限、幂等、上游与界面协作闭环 |
| 4 稳定服务 | 已通过 | SSE、附件、重启、共享与接管、HTTPS、审计、故障和性能验证 |
| 5 增强集成 | 已通过 | 签名回调、Python SDK、JSON 对象与 MCP stdio |

验收范围为 Windows 隔离环境中的 v1 契约。原设计草案保留规划时的选项和示意，接入以当前 OpenAPI 和操作指南为准。前端和 Application SDK 通过进程内 C 业务层工作，无需开启外部端口。每个接入应用绑定一个项目和模型，可配置默认及允许调用的主 Agent。普通会话保留业务问答工具，授权自动化任务可使用项目工具和命令。见[外部平台自动修复](local-api.zh-CN.md#外部平台自动修复)。按应用查看并打开会话的入口位于本机设置页。常驻运行需要宿主进程在线。

## 阶段 0

产品基线为 `e3911d0a`。测试使用 Windows XS、锁定的 SDK、隔离 Home 和本机模拟模型。
先运行 `python tools/build_mdo.py --prepare-only --xserver-root <SDK>`，确保版本与生成代码一致。
下表中运行时探针的调用方式为 `python tests/test_<名称>_runtime.py --host <xs.exe>`。

| 通过的探针 | 固定行为 |
| --- | --- |
| service_parity | UI → 原生队列 → SDK 各执行一次，共三次模型请求。无令牌 428、非法输入 422、忙碌与重复认领 409 均未增加调用。进程重启后回执、会话内容和事件序列一致 |
| api | 正常发送与停止、附件能力、等待提问、会话历史、恢复计划及队列回执冲突 |
| application_sdk | 真实 TCC 调用、原生服务、钩子、错误与重入 |
| write_admission | 双客户端、排他清理、旧页面和重启令牌 |
| queue_actions | 受理前连续失败、手动停止、优先项、队列接续、草稿、预备阶段取消不调用模型 |
| queue_event_cursor | 8 MiB 初次扫描，第二次只补读 64 KiB |

另运行 `node tests/test_submission_lifecycle.mjs`（11 项）和
`python -m unittest discover -s tests -p test_application_sdk_contract.py`（14 项）。

### 运行入口与边界

- `api/runs.c` 接收直接启动和带队列编号的启动。原 SDK 通过 `application/broker.c` 选择路由。普通新消息可产生新输入。
- `api/queue_dispatch.inc.c` 启动已认领的输入，另有继续、更新重启与计时恢复。恢复必须保留原输入及停止意图。
- `api/recovery.c` 处理用户提交的恢复计划。不可将其转为新消息。
- `api/goal.inc.c` 负责目标续跑。`application/state_run_route.inc.c` 处理显式实例，保持各自的执行身份。
- `runs/manager.c` 保留执行前预留、准备完成、可能已执行三个边界。队列抢占的取消和用户明确停止使用不同语义。
- 计划任务、子智能体与本机受信扩展保留自身生命周期。外部接入不能从这些路径获得额外授权。

## 阶段 1

- `application/admission.c` 统一写入计数、代次核验、更新检查、Home 冻结和项目租约。浏览器请求必须携带页面令牌。后台派发不再模拟浏览器。
- `application/turn_start.c` 负责新输入、模型与图片校验、队列认领、预留和绑定。只有确定没有进入执行才允许释放认领。UI、原生队列、SDK 普通调用共用此实现。带特殊请求头和二进制的 SDK 调用预先选择原有校验入口，最终使用同一启动函数。
- 通过阶段 0 的运行时探针和 22 项 API 契约检查。新增 `service_sdk` 在执行后注入回执失败，SDK 简写、正式名称与带请求头的调用均报告可能已执行，不自动重放。合计三次调用，模拟模型收到三次请求。

## 阶段 2

- `application/session_create.inc.c` 处理新建与按指定编号复用。创建、启动、队列读写和运行查询、取消走原生 C。SDK 特殊传输、问答和历史保留既有适配，进入相同业务函数和决策回执缓存。
- `application/submission.inc.c`、`receipt.inc.c` 和 `run_control.c` 统一排队与回执。已完成的旧输入收到迟到取消时，不会再暂停下一轮。前端只在对端明确声明旧版派发方式时直发，切换设备后失去派发权。
- `application/recovery.c` 汇总恢复检查、工具重试判定和续跑启动，保留显式、队列、目标和实例的归属。恢复关联原任务，不重复加入用户消息。
- `application/history.c` 提供有界页面与事件读取。增量历史换代时返回新基页，旧物理位置被拒绝。问题管理器支持执行编号约束、有效期限和重启后独立编号。工具授权只能由用户来源决定。

| 验收 | 结果 |
| --- | --- |
| service_parity、service_sdk、service_submission | 无网页时顺序执行。两个工作线程下 100 次 UI 与 SDK 混合重试共 1 次新建、99 次复用、1 次后续模型请求。已消费编号重启后不重放 |
| service_control、service_questions | 旧停止不影响后续运行。两个不同答案并发时 1 个生效、另 1 个冲突。跨会话和重启前的旧回答均被拒绝 |
| api、goal、queue_actions、queue_event_cursor、application_sdk | 回归通过。涵盖草稿、预备阶段取消、目标优先级、并发恢复、显式停止和 SDK 回执 |
| 独立打包测试 | `test_conversation_faults_runtime.py` 七组历史损坏与超限场景全通过，日志哈希未变。`test_packed_queue_start_recovery.py` 和 `test_queue_failure_continuation_packed.py` 验证重启、失败续跑和停止，不重复调用模型 |
| 前端 | Node 运行 `test_prompt_queue*.mjs`、`test_submission*.mjs`、`test_queue_*.mjs` 及 `test_frontend_session_runtime.mjs` 共 109 项通过 |

这些结果仅覆盖本机产品、队列和 SDK。外部接口的并发首次请求、鉴权隔离与故障验收另计。

## 阶段 3 · 本机服务预览

| 已验证范围 | 隔离实例上的证据 |
| --- | --- |
| 本机管理 | `test_service_access_runtime.py` 校验写令牌、配置修订、密钥摘要、权限、损坏配置及重启。管理入口不进入远程控制或 SDK 目录 |
| 独立监听 | `test_service_listener_runtime.py` 使用真实 HTTP 连接验证端口冲突、热切换、密钥失效、仅授权目录、并发读取、重启与关闭 |
| 设置页 | `test_service_settings_runtime.py` 运行本地 Chromium 和 xs，1366 与 390 像素窗口均可建应用、签发、轮换及撤销密钥，再开启监听。切换页面丢弃明文 |
| 会话 | `test_service_sessions_runtime.py` 验证不同应用使用同一业务编号、并发复用、分页、密钥轮换、重启及移入回收站后恢复。原 API 全量回归也通过 |
| 自动修复 | `test_service_agents_runtime.py` 在独立项目中用模拟模型触发真实 read、edit 和 exec，完成 Python 编译和断言，覆盖多 Agent、默认选择、只读、跨密钥降权、重放、重启和撤权 |
| 权限 | `test_service_confinement_runtime.py` 检验发给模拟模型的真实请求。未授权执行的会话只提供 ask，排除本机指令和路由钩子。本机普通会话保留原工具。复测覆盖重启 |
| 委托 | `test_service_runs_runtime.py` 使用 12 个客户端线程并发重发 100 次，只有一组任务与会话编号、一次模型请求。另测排队取消、活动取消、延迟取消、用量、短等和重启后确认 |
| 协作 | `test_service_collaboration_runtime.py` 上游发起，本机回答，本机继续，上游再发起并回答。旧问题、越权和异内容重放被拒绝，跨两次模型调用的累计用量为输入 40、输出 4 |

此阶段使用仓库锁定的 xs 与本机模拟模型。故障注入、网络和性能证据见阶段 4。

[本机接入说明](local-api.zh-CN.md) · [机器可读契约](openapi.json)

- `test_service_openapi_runtime.py` 用 OpenAPI 3.1 验证器检查契约，并对照模拟模型、真实网络和隔离 Home 的 15 项 HTTP 操作。覆盖会话及任务分页、时间与业务编号过滤、撤权、应用归属、业务问答和双方继续。
- `test_service_artifacts_runtime.py` 的 102,500 字节 UTF-8 回复，首屏受限、分段可取回。撤销旧密钥后读取被拒，重启后使用同应用的另一把授权密钥拼回完整内容。
- 历史节点根据持久任务记录标识外部来源。普通输入不显示来源标签。时间线、成员和历史合并 17 项 Node 测试通过。

## 阶段 4 的分项验收

| 隔离用例 | 已验证的结果 |
| --- | --- |
| `test_service_restart_runtime.py` | 模拟模型收到请求后杀掉宿主。单轮、排队续接及恢复后按原编号取消均通过。模型调用次数含中断前已登记的一次 |
| `test_service_crash_runtime.py` | 仅向临时副本插入 13 个停点。覆盖会话预留、索引页与分页可见性、暂存和发布。8 处按原键重试后成功，另 5 处保留核对状态。逐项检查索引位置、待办编号与调用次数 |
| `test_service_events_runtime.py` | SSE 双订阅、容量耗尽时查询、撤权、重启补读、过期游标和终态关闭。仅承诺已观察到的状态变化 |
| `test_service_upload_runtime.py` | 二进制上传、重复上传、权限与跨会话隔离、模型能力校验。模拟模型收到原图。新增 SSE 和附件后，OpenAPI 实际请求及响应校验覆盖 17 项操作 |
| `test_service_sharing_runtime.py`、`test_service_consent_runtime.py` | 只读授权、隔离续聊与控制，接管后隐藏并暂停，重启和明确交回。私密测试原文没有进入共享副本的模型请求 |
| `test_service_settings_runtime.py` | 1366 和 390 像素宽度实际浏览器操作。创建应用、密钥轮换、启停和会话授权管理 |
| `test_service_tls_runtime.py`、`test_service_move_runtime.py` | 回环临时证书 P-256 与 RSA，HTTPS 提交，拒绝伪造转发来源，证书缺失保留旧端口。不同 Home 路径下默认锁定，重置后旧密钥失效且会话保留 |
| `test_service_limits_runtime.py` | 按应用共享请求额度，轮换密钥不能绕开。验证 429 等待提示、补充额度和其他应用隔离 |
| `test_service_audit_runtime.py` | 按应用与任务筛选，重启后保留。日志轮换、写入故障、私密数据不落日志 |
| `test_service_policy_runtime.py` | 运行中关闭监听后由本机回答并完成。撤销密钥和停用应用会取消等待任务，重命名或调整请求频率不取消 |
| `test_service_operator_runtime.py` | 立即重开和重启均不放行被暂停的排队项。单项恢复、单项停止、停止所有服务任务时本机对话正常完成 |
| `test_service_revision_runtime.py` | 按历史版本提交。同键重试命中原任务，旧版本提交返回 409，排队期间出现新回复时暂停 |
| `test_service_faults_runtime.py` | 模型首次断连后重新请求。分别阻断终态记录和长文本落盘，观察到等待存储状态。解除故障后不轮询也能补写，重启后取回相同内容，未再次调用模型 |
| `test_service_ownership_runtime.py` | 隔离副本模拟账号身份切换。使用真实项目清理接口删除测试项目并同名重建，旧密钥和原幂等请求无法取得新项目权限 |
| `test_service_move_runtime.py` 扩展 | 在相同路径替换服务凭据目录，旧授权同样被锁定，普通会话仍能使用 |
| `test_service_cli_runtime.py` | 无界面管理命令通过本机控制面完成配置和凭据管理 |

### 本机隔离性能对照

基线是 `e3911d0a`，逐一核对原发布副本 929 个应用文件的内容，忽略工作区换行。对照版本为 `1adcf403`。同一台 Windows 机器、同一 xs 宿主、同一个回环模拟模型，进程独立。每组预热 1 次，测 20 次本机 UI HTTP 提交、首次读到事件及停止请求回执，另连续处理 10 个队列项。耗时包含测试客户端读取当前写令牌和请求往返。停止回执之后另核对真实终态。满载指 6 个外部工作线程全部被慢 HTTP 请求头占用，不代表模型或 CPU 饱和。

| 模式 | 提交 P95 ms | 停止 P95 ms | 首事件 P95 ms | 队列轮/秒 | 进程工作集峰值 KiB | 稳定后 KiB | 帧间隔 P95 ms |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 改造前 | 126.49 | 42.06 | 191.29 | 3.33 | 39404 | 29284 | 16.7 |
| 关闭 | 118.81 | 40.21 | 191.26 | 3.80 | 39892 | 28768 | 16.8 |
| 空闲 | 112.70 | 31.66 | 173.25 | 3.85 | 39932 | 29164 | 16.7 |
| 满载 | 121.26 | 33.05 | 202.32 | 3.42 | 39888 | 29912 | 16.8 |

Chrome 1366×900，每组用相同内容的 500 轮合成会话上下滚动 240 帧，均加载了旧消息，均无超过 50 ms 的帧。断开全部慢连接后首次确认连接数归零耗时 0.71 ms，500 ms 后读取稳定工作集。满载首事件较基线增加 11.03 ms。样本为单机单次对照，无法据此推断普遍性能提升或移动设备帧率。

复测时使用两个已生成 unity 文件的源码目录，在当前目录执行 `python tests/benchmark_service_runtime.py --host <xs路径> --baseline <旧源码目录>`。

## 阶段 5 的分项验收

| 用例 | 结果 |
| --- | --- |
| `test_service_structured_runtime.py` | 大于预览的完整 JSON 仍可解析。数组、重复键、非 JSON、超限均保留原回复与用量，重启可查 |
| `test_service_webhook_config_runtime.py` | 校验地址、回环明示授权、密钥一次性显示和配置移除 |
| `test_service_webhook_runtime.py` | 校验 HMAC 与最小载荷、503 退避、307 不跟随、重启、人工重投、目标轮换。回调队列与任务名额各限为 1 时，积压不会占用未受理任务名额 |
| `test_service_webhook_tls_runtime.py` | 临时副本用测试 CA 与本机解析映射进行真实 TLS 握手。正确主机名收到签名通知，错误主机名未收到正文。未改系统信任库 |
| `test_service_client_runtime.py` | 标准库客户端调用全部资源，覆盖 SSE、附件、长回复、重试、验签、过期和正文变更 |
| `test_service_mcp_runtime.py` | 真实 MCP stdio 子进程。权限决定工具列表。HTTP 和 MCP 使用相同业务编号时只有一次执行 |

## 综合验收与复测

在产品基线 `e3911d0a` 上分阶段提交。最终应用代码为 `a25182cd`，依赖宿主为 `5a9b9df7ea73`。未修改发布版本、官网资源或线上服务。

- 共 36 组 `tests/test_service_*_runtime.py` 专项测试分批通过。OpenAPI 3.1 校验覆盖 17 项 HTTP 操作。通过 `python tools/service_openapi.py --check` 核对生成物。仅契约测试需要额外安装 `openapi-spec-validator` 和 `jsonschema`，浏览器与 TLS 测试分别使用 Chrome 和 OpenSSL。
- 原有 API、Application SDK、运行、会话共 45 项 Python 契约通过。提交、队列、时间线、恢复、历史、设置与实时更新相关的 523 项 Node 测试通过。原有 API、SDK、写入准入、队列、事件游标、目标与 WebSocket 运行时测试也通过。WebSocket 大回复样本使用等长的确定性非重复内容，以免测试数据触发模型重复输出保护。
- Windows 独立打包程序用 `--packed <exe路径>` 通过 `test_packed_service.py`、`test_packed_queue_start_recovery.py`、`test_queue_failure_continuation_packed.py`、`test_conversation_faults_runtime.py` 和 `test_live_runtime.py`。验证了外部提交、本机回答、无页面重启、历史补读、幂等重放、故障恢复和实时传输。
- 测试使用一次性 Home、回环模拟模型与测试凭据，未使用生产账户或外部模型。两种浏览器宽度覆盖桌面与窄屏布局，未在 Android 真机、Linux 宿主或公网回调目标上运行本轮验收。

服务端只在能确认结果时发布终态。未持久化的异常中断可能进入 `reconciling`。Webhook 可能重复到达，消费方须持久去重。存储重试上限、迁移检查范围、密钥轮换与运行边界见[操作指南](local-api.zh-CN.md)。
