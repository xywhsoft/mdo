# mdo 服务集成

先在「设置 → 服务 API」创建应用、为调用方签发密钥并开启监听。[接入说明](local-api.zh-CN.md)介绍项目授权、会话共享和网络配置。[OpenAPI 契约](openapi.json)描述可调用的接口。

## 选择主 Agent

调用 `client.agents()["items"]` 或 MCP 的 `mdo_agents` 获取已授权的主 Agent，使用返回的 ID。Python 的 `client.create_session` 和 `client.submit` 支持 `agent_id`，MCP 的 `mdo_submit` 支持同名参数。新会话使用指定角色或应用默认项，续聊沿用原角色。[外部平台自动修复](local-api.zh-CN.md#外部平台自动修复)介绍如何在本机授予执行权限。

## Python 客户端

使用 Python 3.10 或更高版本。把 [mdo_service.py](../../sdk/python/mdo_service.py) 放在调用程序旁，或将仓库的 `sdk/python` 加入 `PYTHONPATH`。只用标准库。下面的工单系统需要 `read` 和 `submit`，读取超过 16 KiB 的完整原文还需要 `files`。

```python
import os
from mdo_service import Client, ServiceError

client = Client(
    os.environ["MDO_SERVICE_KEY"],
    os.getenv("MDO_SERVICE_URL", "http://127.0.0.1:5391/service/v1"),
    ca_file=os.getenv("MDO_SERVICE_CA") or None,
)

# 同一工单复用 external_id。每条新消息分配新的业务编号。
run = client.submit("请将故障现象归类并给出下一步建议。设备通电后屏幕不亮。",
                    external_id="ticket-482", key="ticket-482-event-1",
                    response_format="json_object", wait_ms=2000)
# 持久保存这两个编号。稍后也可以在另一个进程中读取。
sid, rid = run["session_id"], run["run_id"]
if not run["terminal"]:
    run = client.run(rid)
if run["status"] == "succeeded":
    print(run["output"]["json"])
elif run["status"] == "waiting_input":
    print(client.questions(rid)["items"])
else:
    print(rid, run["status"], run.get("reason"))
```

- `Client` 的首个参数是服务密钥。各写方法的 `key=` 是幂等键，取 1 至 128 个无空格可见 ASCII 字符。用同一幂等键跨 HTTP、Python 和 MCP 重试时，保持业务参数相同。`wait_ms` 可调整。
- 默认单次网络超时 40 秒，可重试的请求最多额外重试 2 次。`ServiceError` 提供 `status`、`code`、`request_id`、`retryable` 和 `may_have_executed`。超时后保留业务编号，用原键重试或查询已有任务。收到 409 时检查错误码与历史版本。
- 通过 `client.submit("补充信息", session_id=sid, key="ticket-482-event-2")` 继续。需要限定历史版本时传 `expected_revision=client.session(sid)["history_revision"]`，同一次委托重试要保留原始版本号。
- 用 `client.messages(sid)`、`client.runs(session_id=sid)` 补读消息和任务。`client.text(run)` 根据字节偏移拼回整个文本，适用于结果大小可控的任务。大结果可用 `client.artifact(artifact_id, offset)` 逐页处理。
- `client.events(rid, after=cursor)` 逐条返回状态事件。首次传 `None`，每次消费成功后保存 `id`。断流后从保存的游标重连。410 时读取任务和历史快照，清空旧游标再订阅。遇到 `waiting_input` 时可以用 `client.answer(rid, question_id, answer, key=...)`，或等待本机用户回答。停止用 `client.cancel(rid, key=...)` 并继续确认终态。

## 结构化结果

`POST /runs` 接受 `response_format`。默认 `text`。选择 `json_object` 时，mdo 在发给模型的输入末尾追加对象格式要求，然后校验完整回复。成功时从 `output.json` 获取对象。调用方仍需校验自己的字段、类型与业务规则。

仅接受单个 JSON 对象，最大 32 KiB、最大深度 24、最多 8192 个值。重复键、顶层数组、Markdown 围栏和额外解释会导致 `failed`，原因为 `invalid_structured_output`，超长为 `structured_output_too_large`。保留原始回复预览、长文本产物和用量。格式不合格不会自动再次计费请求模型。

## 签名回调

在接入应用卡片中展开「签名回调」。将接收地址设为可从宿主访问的公网 HTTPS 地址，例如 `https://hooks.example.org/mdo`。必须包含路径，禁止凭据、查询串、片段和百分号编码。每次投递重新检查 DNS 返回的全部地址，核对连接对端并验证证书。不会跟随重定向。仅限同机联调时可勾选允许回环，使用 `http://127.0.0.1:8765/receive` 这类地址，要求端口至少为 1024。

使用单独的签名密钥。默认由宿主生成并放入凭据库，仅在设置时显示一次。也可在启动宿主前通过 `MDO_WEBHOOK_<app_id>` 环境变量提供 64 个小写十六进制字符，再在设置中切换到环境变量模式。接收方独立保管相同的签名密钥。每次保存配置产生新的目标标识，旧事件不会改投新目标。清空地址并确认即可移除回调。

只为配置后提交的任务登记通知。接收方收到 `POST`，正文仅含 `type`（`run.terminal`）、`app_id`、`run_id`、`status`。详情仍需凭服务密钥查询。验签前保留原始请求体，限制大小并拒绝重复的签名头。

| 请求头 | 约定 |
| --- | --- |
| `Mdo-Event-Id` | 与任务编号相同，重投时不变 |
| `Mdo-Timestamp` | 本次投递的 UTC 秒数 |
| `Mdo-Signature` | `v1=` 加小写十六进制 HMAC-SHA256，密钥按 64 字符文本编码，签名内容是时间戳、点、事件编号、点、原始请求体的字节拼接 |

```python
from mdo_service import verify_webhook

def receive(headers, raw_body, signing_secret, expected_app, inbox):
    try:
        event = verify_webhook(signing_secret, headers, raw_body)
    except ValueError:
        return 401
    if event["app_id"] != expected_app:
        return 403
    # 由接收端实现。持久化时用 (app_id, run_id) 做唯一约束。
    # 已记录的事件也返回 204。存储暂不可用时返回 503。
    inbox.record_once(event["app_id"], event["run_id"], event)
    return 204
```

验签函数默认允许前后 300 秒的时钟偏差。校验成功后，先可靠记录事件再响应 2xx。接收端处理业务动作时也要去重。遇到连接故障、408、429 或 5xx，宿主按 1、2、4 秒逐次加倍至 256 秒，正常一轮共尝试 10 次。其余非 2xx 进入失败记录。进程重启或响应丢失可能造成重复投递。

投递队列最多 1024 条，容量不足时先淘汰已送达或已退役记录。没有空位时新委托返回 `503 outbox_unavailable`，检查接收端并处理积压后以原键重试。管理员可以在原目标仍有效时重新投递失败或已送达的事件。重投沿用事件编号，不重跑任务。关闭服务时暂停投递，撤权或停用会阻止旧授权继续投递，已经发出的请求可能完成。建议定期使用任务列表核对业务状态。

## MCP stdio

将 [mdo_mcp.py](../../sdk/python/mdo_mcp.py) 与 Python 客户端放在同一目录。由 MCP 客户端启动子进程，指定 `python` 或 Python 解释器完整路径，参数为 `mdo_mcp.py` 的绝对路径。通过进程环境提供 `MDO_SERVICE_KEY`，按需设置 `MDO_SERVICE_URL` 与 `MDO_SERVICE_CA`。不要把服务密钥放入命令行或工具参数。

适配器使用 MCP `2025-11-25`，通过标准输入输出交换逐行 JSON-RPC。初始化后执行 `tools/list` 获取当前密钥允许的操作。工具包括 `mdo_agents`、`mdo_submit`、`mdo_run`、`mdo_runs`、`mdo_session`、`mdo_sessions`、`mdo_messages`、`mdo_questions`、`mdo_answer`、`mdo_cancel` 和 `mdo_artifact`。每次操作仍由服务端鉴权。该适配器不启动第二套调度器，也不提供本机管理接口。

例如调用 `mdo_submit` 时传入如下参数，之后用返回的 `run_id` 查询 `mdo_run`。

```json
{"text":"请汇总工单进展","external_id":"ticket-482","key":"ticket-482-event-3","wait_ms":2000}
```
