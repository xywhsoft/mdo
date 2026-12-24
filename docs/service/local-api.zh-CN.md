# 让上游系统接入本机 mdo

[OpenAPI 3.1 契约](openapi.json) · [Python 客户端、结构化输出、签名回调和 MCP](integrations.zh-CN.md) · [实现与验收记录](README.md)

在 mdo 的「设置 → 服务 API」创建应用，选择项目、模型和默认 Agent。先勾选「读取会话」与「提交任务」，按需增加问答、取消和文件权限。为每个调用方签发独立密钥，立即把只显示一次的明文放入调用方的密钥管理器。最后启用服务并保存。

默认仅监听 127.0.0.1，端口 5391。mdo 宿主须保持运行，前端页面可以关闭。请从后端调用，禁止把密钥放到 URL、浏览器脚本或提交到仓库。管理接口只供本机设置页和本机管理命令使用。

每个应用绑定一个项目和一个模型，可授权最多 16 个主 Agent（含默认项）。原应用默认使用 `mdo.default`，保持问答模式。先请求 `GET /service/v1/me` 验证连通性、身份、权限与应用额度，这一步不消耗模型用量。不同系统需要隔离时应分别创建应用。轮换时可给旧密钥保留最多 7 天的过渡期，默认立即失效，过渡期不会延长原到期时间。请先妥善保存新密钥，再关闭一次性显示页面。

## 外部平台自动修复

以持续集成平台发现单元测试失败为例。修复任务在 mdo 主机绑定的项目目录中执行。上游应先确认该工作区对应失败的代码版本，并避免同时改写同一工作区。建议使用独立的工作副本和低权限系统账户。

1. 在本机安装修复用主 Agent，明确允许 `read`、`edit`、`exec` 等所需工具。可另建只读审查 Agent。在接入应用中选择默认 Agent，勾选允许按请求选择的其他 Agent。纯子智能体不能作为入口。
2. 给可信应用勾选「允许 Agent 执行工具」，再为修复平台签发同样勾选此项的新密钥。建议同时授予 `read` 和 `submit`。已有密钥不会因应用新增权限而升级。普通问答密钥和具有执行权限的密钥属于同一应用时仍可能共享历史，需隔离数据时请另建应用。
3. 上游先调 `GET /service/v1/agents`，从 `items` 获取已授权且可用的主 Agent ID。下例假设应用绑定 `ci` 项目，已安装并授权 `agent.fixer`。请求头使用 Bearer 密钥、`Content-Type: application/json` 和持久化的 `Idempotency-Key`。对 `POST /service/v1/runs` 发送以下请求体。

```json
{
  "project_id": "ci",
  "agent_id": "agent.fixer",
  "external_id": "build-482-test-add",
  "input": "构建 482 的加法测试失败，add(1, 2) 返回 -1。请复现、修复并运行测试，报告修改文件、实际命令、退出码和剩余问题。",
  "response_format": "json_object"
}
```

4. 保存 `run_id` 和 `session_id`。通过查询、SSE 或签名回调跟踪任务，终态后读取结果。检查 `agent_id`、`execute` 和验证证据。任务成功表示本轮执行完成，修复是否生效应以上游复测为准。请求超时时重用原幂等键和请求体，避免重复修改。
5. 复测仍失败时，使用原 `session_id` 和新的幂等键提交补充日志。要换成审查 Agent，请另开会话并提供要审查的工作区变更信息。

### 角色与权限边界

- `POST /sessions` 和 `POST /runs` 都接受 `agent_id`。新建时省略则选用应用默认项，续聊时省略则沿用绑定的角色。请求其他已授权角色返回 409 `agent_conflict`，请求未获授权的角色返回 403 `agent_not_allowed`，授权角色无法加载时不会回退到其他 Agent。
- `execute` 是本机授予的权限，请求体不能自行声明。应用和密钥都授予该权限时新建的专属会话才可以使用项目工具。普通会话和共享副本保持问答模式。执行会话的续聊、上传和回答同样需要执行权限。修改默认项或轮换密钥不会提升旧会话权限。移除已授权角色会阻止该角色继续执行。
- `execute: true` 表示会话获准使用工具，实际工具还要符合 Agent 的工具清单、允许的操作和项目配置。服务只开放 `read`、`ls`、`glob`、`grep`、`edit`、`write`、`exec`、`ask`。角色使用本机定义的系统提示词，不加载个人记忆、技能、MCP、子智能体或自定义路由钩子。只读角色无法改文件或运行命令。显式 `balanced` 仍需本机审批，`inherit` 和 `full-access` 的角色在上述授权范围内自动执行。
- **命令使用宿主系统账户运行，可能读写项目之外的文件并访问网络。** 仅给受信任的上游分配执行密钥。独立工作区不能隔离系统权限。建议隔离运行账户、凭据和网络，提交故障日志前先脱敏。撤销授权可阻止后续操作，已经执行的命令产生的影响不会自动回滚。

### 新会话的 Git 工作区基线

在本机「设置 → 服务 API」创建或编辑应用时，可以调整「为新会话保存 Git 工作区基线」。默认开启，已有配置缺少该选项时也按开启处理。需要比较会话开始后工作区发生的净变化时，请保留此选项。

纯对话应用可关闭以加快建会话。关闭后，通过创建会话、直接发起任务或分享摘录生成的新会话不再采集初始 Git 快照，按会话比较会返回 `git_baseline_missing`。重新开启不会为已有会话补拍，关闭也不会删除已有快照。个人会话、只读分享的原会话、分叉及每轮变更记录保持原有行为。

本机管理接口的 `create_app` 和 `update_app` 接受布尔字段 `capture_git_baseline`。应用获得 `execute` 时自动开启，即使密钥权限更窄也会保留基线。同时指定 `execute` 和关闭基线会返回 422。服务密钥无法更改此设置，外部 `POST /sessions` 和 `POST /runs` 不接受覆盖参数。单独切换基线不会撤销运行中任务的授权。若原请求只预留了编号就中断，恢复创建时只有原请求和当前配置都允许才跳过采集。

## 局域网与迁移

在 mdo-home 的 `service/private/` 下由管理员放置 PEM 证书链 `fullchain.pem`（叶证书在前，最多 8 张）和匹配的 P-256 或 RSA 未加密私钥 `server-key.pem`。将私钥文件访问权限制为宿主运行账户。调用方应信任签发证书的 CA，并使用与证书匹配的主机名或 IP。服务不会通过设置接口收发证书或私钥。

展开「网络与证书」，选择 HTTPS，填写网卡的具体私有 IP 和一个来源网段，例如 `192.168.1.8` 与 `192.168.1.0/24`。也支持 IPv6 唯一本地地址和同族网段。拒绝通配地址、非本机明文监听及空的局域网来源范围。来源检查使用实际连接对端，忽略请求内的转发地址。切换新端口时先启动新监听，失败保留旧监听。在相同地址与端口上更换协议、网段或证书时，先关闭、再重新开启服务。

宿主启动时核对 Home 路径以及 `service/private` 目录的文件系统标识。复制到新路径或替换该目录后，监听和旧授权被锁定。本人在本机确认「重置服务授权」后可以另建应用及密钥。此操作保留会话内容，不会自动恢复原有应用对它们的访问。目录标识无法区分保留同一文件系统标识的整盘快照回滚，也无法检测仅覆盖原目录中文件的操作。做这类恢复前请停用服务，恢复后检查授权并轮换凭据。

## 请求额度

所有密钥共用其接入应用的请求额度，默认每分钟 600 次，可设为 1 至 6000。令牌桶容量为一分钟额度，随时间补充，服务重启后重新计数。订阅 SSE 只在建立请求时计一次。请求超过额度时按响应头 `Retry-After` 的秒数等待，对写请求继续使用最初的幂等键。

## 一次提交、等待与确认

下面的 Python 3 示例只用标准库，从进程环境变量 `MDO_SERVICE_KEY` 读取密钥。示例用固定的业务消息编号，重复运行将查询同一次委托。实际应用应持久保存每条消息的幂等键，网络中断或未收到响应时继续使用原键和相同请求体。

```python
import json
import os
import time
from urllib.request import Request, urlopen

base = "http://127.0.0.1:5391/service/v1"

def call(path, body=None, idem=None):
    headers = {"Authorization": "Bearer " + os.environ["MDO_SERVICE_KEY"]}
    data = None
    if body is not None:
        headers["Idempotency-Key"] = idem
        headers["Content-Type"] = "application/json"
        data = json.dumps(body).encode()
    with urlopen(Request(base + path, data=data, headers=headers), timeout=35) as response:
        return json.load(response)

print(call("/me")["scopes"])
run = call("/runs", {"external_id": "ticket-9527", "input": "请用一句话概括这个工单。",
                     "wait_ms": 2000}, "ticket-9527-message-1")
while not run["terminal"] and run["status"] in {"queued", "running", "retrying", "waiting_service"}:
    time.sleep(1)
    run = call("/runs/" + run["run_id"])
print(run["session_id"], run["run_id"], run["status"])
if run["status"] == "succeeded":
    print(run["output"]["text"])
```

- 下一条消息换用新的幂等键。可继续使用同一 `external_id`，或只传返回的 `session_id`。两种寻址方式互斥。不同应用可以使用相同业务编号。
- 不传会话标识时新建独立对话。默认同会话串行，`if_busy=reject` 在忙时返回 409。`wait_ms` 为可选的短等预算，最大 30000 毫秒，容量不足时可提前返回。202 表示已受理，HTTP 超时不等于取消。
- `429 application_busy` 表示应用待办已满。首次提交在此处被拒绝时不会创建会话、登记新意图或占用首次共享摘录。按 `Retry-After` 等待，保留原幂等键和请求体。已受理任务可以按原键查询，仍受身份、权限和请求频率限制。
- `409 session_limit` 表示应用无法再添加会话绑定。每个应用最多 8,192 条，绑定文件上限为 4 MiB。新绑定会预留 4 KiB 元数据空间，共享摘录按 JSON 转义后的大小另计。请核对应用容量，避免持续改用新编号重试。已有会话的读取和续写仍按原权限处理。
- `waiting_input` 时，可在本机回答，或 GET `/runs/{run_id}/questions` 后向 `/runs/{run_id}/questions/{id}/answer` POST `{"answer":"A"}`。只接受仍在等待的业务问题。工具授权保留给本人。
- POST `/runs/{run_id}/cancel` 只停止指定任务。所有 POST 均需独立的 `Idempotency-Key`，包括回答和取消。已完成的副作用不会被撤回。
- `paused` 或 `reconciling` 表示存在待核对状态，请保留编号核实。不要换新键重复提交。错误体提供 `request_id`、`error.code`、`retryable` 和 `may_have_executed`。
- `retrying` 表示当前模型请求正在等待重试。可恢复的断连可能在短重试次数耗尽后转入低频重试。请继续查询原任务，需要终止时调用取消接口。上游是否已收到断连前的请求可能无法确认。
- `waiting_service` 且 `reason=storage` 表示运行中正在等待本机存储恢复。发送前读不到授权信息时不会发送模型请求，恢复后会重新核验。派发前遇到读错的任务仍可能显示为 `queued`。如果状态查询也返回 503，请等待存储恢复后查询原编号。
- `waiting_service` 且 `reason=result_storage` 表示已执行完毕，宿主正在补写结果。检查存储空间和目录权限，尽量让宿主保持运行。内存最多保留 64 份待写结果和累计 8 MiB 待写长文本。超限或写盘前进程退出时，无法确认的结果进入核对流程。
- `GET /sessions/{session_id}` 在本应用的任务运行时提供 `active_run_id`，本机用户自行发起的轮次没有此字段。在设置页展开对应应用的共享会话列表，点击「打开会话」可直接进入本机聊天界面。
- GET `/sessions/{session_id}/messages` 每页 1 至 4 轮。用 `before` 向前翻页，`after` 查询增量，两者均传给 `cursor`。按 `message_id` 合并。历史换代返回 409 时重新获取基页。发件人来源区分本机、接入应用和助手。
- GET `/runs` 可按 `session_id`、`client_request_id`、`status` 和时间区间 `[since,before)` 过滤。时间使用 UTC 微秒。分页时保持过滤条件不变，将 `next_cursor` 原样传回 `cursor`，即使当前页为空也以有无下一页游标为准。
- 结果超过 16 KiB 时，`output.truncated` 为真。使用具有 read 和 files 权限的密钥 GET `/artifacts/{artifact_id}`，按 `next_offset` 继续，拼接每页的 `text` 至没有下一页。偏移按字节计，不能把字符数直接作为偏移。
- 未授权执行的服务会话只启用业务问答工具。请避免在对外可见的会话中输入私密内容。密钥可以在同应用内轮换，旧密钥被撤销后不能继续读取。

## 本人接管与共享

本人可在接入应用的会话列表中接管，选择让当前任务继续执行或同时请求停止。接管后，列表隐藏该会话，按原编号直接访问返回 409 和 `session_taken_over`，后续服务任务暂停。只有本人明确确认共享完整会话后才交回。此前已经发出的请求可能仍然完成，停止操作不撤销已完成的动作。

原有会话有三种显式授权方式。每种方式仍受应用及密钥权限约束。

- 只读（`read`）提供独立的外部编号，可读取已有及后续的正式消息。无法发送消息、上传图片或控制任务。
- 续聊（`continue`）创建隔离会话，只将本人确认的摘录随第一条委托发给模型，允许提交任务和图片。
- 控制（`control`）在隔离续聊的基础上允许回答业务问题和取消任务。应用自身创建的会话默认采用此模式。

撤销共享或原会话清空、移入回收站后，原授权失效。重新共享只读历史会产生新编号。私有内容不能随完整交回而公开时，保持原会话接管，另建仅含确认摘录的共享副本。

## 图片附件

先创建或选定一个活动会话。使用具有 `files` 权限的密钥 POST `/service/v1/attachments?session_id=会话编号`，请求体直接发送 PNG、JPEG 或 WebP 文件字节，设置对应的 Content-Type 和单独的幂等键。单张最多 8 MiB，沿用本机会话的配额和清理机制。成功后保存 `attachment_id`。

提交任务还需要 `submit` 权限和支持图片输入的模型。将 `session_id`、`input`、`attachments` 放在同一个请求中。附件数组最多放 4 个不同的编号。编号只能在原应用和原会话中使用，不能指定机器上的路径。

## 实时状态与断线补读

用带 Bearer 头的流式 HTTP 客户端请求 `GET /service/v1/runs/{run_id}/events`。每个 `run.status` 事件只包含任务编号、事件编号、观察时间、状态与终态标记。第一条是首次订阅时的状态。服务保存最近 64 次观察到的状态变化，快速经过的中间状态可能合并。文字、问题和结果通过各自的查询接口读取。

每次处理完成后保存 SSE 的 `id`。重新连接时通过 `Last-Event-ID` 传回，服务从下一条开始补读，终态后正常关闭。返回 410 时，重新查询任务和消息快照，清空游标再订阅。单实例同时允许两条订阅，超出时按 429 响应的 `Retry-After` 等待或改用轮询。断开连接不会停止任务。恢复执行时 `resumes` 表示恢复次数，`model_calls` 含中断前已登记的调用，令牌用量只统计本次执行已收到的计量数据。

完整字段见 [OpenAPI](openapi.json)。开发时运行 `python tools/service_openapi.py --check` 检查生成结果。安装仅用于验证的 `openapi-spec-validator` 和 `jsonschema` 后，运行 `python tests/test_service_openapi_runtime.py --host <xs路径>` 对照隔离环境中的实际 HTTP 请求与响应。产品不依赖这些 Python 包。

## 依赖特定历史的请求

`GET /sessions/{session_id}` 和创建会话的响应提供 `history_revision`。它包含会话元数据、日志代次和最后事件的变化。若上游的操作依赖刚读到的历史，在读取消息前后比较这个值，相同才将它作为 `expected_revision` 连同 `session_id` 交给 `POST /runs`。默认不做此限制。

提交时版本已过期会返回 409。等待派发期间发生冲突，任务会变为 `paused` 并给出 `history_changed`。先重新读取会话，取消不再适用的旧任务，再用新业务编号提交修订后的请求。原请求的网络重试仍使用原来的幂等键。

## 本机管理与排查

关闭监听会阻止新请求并冻结排队的服务任务。已经运行的任务可以继续，由本机回答问题或停止。重新开启后在「未完成的服务任务」核查编号，逐项恢复。停用应用、撤销签发的密钥或改变模型和权限时会重新核查执行授权。无效授权禁止恢复。停止全部服务任务只针对当前账号有权管理的应用，不会取消本机独立对话。停止请求还需要等待终态确认。

「最近活动」可按完整任务编号或错误过滤，最多显示 50 条。每应用文件达到 512 KiB 时重新开始记录。记录包含操作、编号、时间、状态、耗时或用量。不保存请求正文、回答、原始 URL、任意请求头或密钥明文。未鉴权请求及受限请求仅累计总数。计数器自本次启动开始统计。日志写入失败不会重放已经受理的任务。

## 无界面管理

已启动独立服务版时，可在同一台机器上运行 Python 3 工具，`--ui-port` 指向本机管理端口，默认 5390。该工具仅访问 IPv4 回环地址，不需要服务密钥。

```sh
python tools/service/admin.py --ui-port 5390 status
python tools/service/admin.py create tickets --model MODEL_ID --scopes read submit answer cancel
# 纯对话应用可在创建时关闭工作区基线
python tools/service/admin.py create chat --model MODEL_ID --no-git-baseline
python tools/service/admin.py issue APP_ID backend
# 仅用于受信任的自动修复平台，CI_APP_ID 取自上一条创建操作的返回值
python tools/service/admin.py create ci --project ci --model MODEL_ID --agent agent.reviewer --allow-agent agent.fixer --scopes read submit execute
python tools/service/admin.py issue CI_APP_ID repair --scopes read submit execute
python tools/service/admin.py enable --port 5391
python tools/service/admin.py pending APP_ID
python tools/service/admin.py audit APP_ID
python tools/service/admin.py rotate KEY_ID
python tools/service/admin.py revoke KEY_ID
python tools/service/admin.py disable
```

`issue` 与 `rotate` 的标准输出含一次性显示的新密钥，请直接交给受信任的密钥管理工具，避免将输出保存在日志、聊天或脚本中。
