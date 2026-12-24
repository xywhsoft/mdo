# 模型设置

模型设置分为供应商引导和高级编辑。中文界面统一使用“供应商”；配置文件中的 `provider` 字段和协议标识保持不变。

## OpenCode Go

打开“设置 → 模型 → 添加供应商 → OpenCode”，选择 **OpenCode Go**，填写自己的 API Key。
下一步会自动读取模型列表。选中模型后检查参数，点击“添加并验证”。验证会产生实际模型请求。
按量付费 API 是另一个产品，使用独立地址。Go 请求失败时不会改走按量付费接口。

向导根据公开目录中的模型类型和 API 声明选择 Chat Completions、Responses 或 Anthropic Messages。
手动添加时请选对协议。模型返回的地址不会覆盖本地连接地址。没有专门的请求预算时，
OpenCode 预设使用 16,384 tokens，并按模型能力和上下文上限收窄，用户可在参数页调整。
模型最大输出仍显示供应商声明的容量。

Go 预设在模型调用时附加 `x-opencode-session`。同一个供应商和会话在后续对话、工具结果回传、
压缩和重启恢复时沿用相同的匿名标识。新会话和分支使用独立标识。工具探针使用临时会话。
参见 [OpenCode 的客户端接入说明](https://opencode.ai/docs/console/harnesses) 和
[模型目录](https://opencode.ai/docs/console/api/models)。

## 自定义 HTTP 请求头

添加供应商时展开“高级设置 → 认证与 HTTP 请求头”，也可以在已有供应商的编辑页设置。
模型编辑页的“覆盖供应商请求头”用于单个模型。名称忽略大小写，同名时模型规则优先。
关闭某个模型规则可阻止继承对应的供应商请求头。移除这个模型规则会恢复继承。
单独填写模型列表 URL 时，协议、主机和端口必须与供应商接口一致。

认证方式可选协议默认、Bearer、API Key（可改字段名）、自定义认证头或不自动添加认证头。
后两项都只发送显式配置的认证字段。使用自定义认证时，例如将 `Authorization` 设为
`Token ${credential.api_key}`。通过向导保存的 API Key 使用本机凭据库。
独立密钥可选“凭据引用”并填写 `env:`、相对 mdo-home 的 `file:` 或已有的 `vault:` 引用。
**普通文本会原样写入配置**，请勿把密钥粘贴到普通值、URL 或批量添加框。

以下是可合入供应商配置的示例。批量添加框接受逐行 HTTP 请求头或名称到字符串的 JSON 对象。

```json
{
  "auth_mode": "bearer",
  "headers": [
    {"name": "X-Client", "value": "${app.ua}", "scope": "all"},
    {"name": "X-Trace", "value": "${request.id}", "scope": "inference"},
    {"name": "X-Tenant", "secret_ref": "env:MY_TENANT", "scope": "discovery"}
  ]
}
```

- `scope` 可选 `all`、`inference` 或 `discovery`。模型覆盖仅参与推理。
- `protocol` 可选 `openai-chat-completions`、`openai-responses` 或 `anthropic-messages`，省略时适用于所有协议。
- 可用变量包括 `${app.name}`、`${app.version}`、`${app.ua}`、`${app.platform}`、`${app.arch}`、`${provider.id}`、`${protocol}`、`${session.id}`、`${request.id}`、`${model.id}` 和 `${credential.api_key}`。传输重试沿用本次请求 ID。`model.id` 是实际发送给模型服务的名称，只能用于推理。`User-Agent` 仅支持应用变量和文本。
- 每层最多 32 条。不能设置 Host、Content-Length、Connection 等由传输层负责的字段。预览不解析密钥。修改连接或模型请求头后请重新验证。
- 这些配置只影响个人供应商的请求。账号服务、墨斗公共目录和托管模型不会接收这些请求头。

## 添加方式与请求默认值

向导最后提供“添加并验证”和“不验证添加”。后者仍检查配置格式、修订号和凭据安全保存，
但不向模型供应商发送验证请求，不生成通过记录；模型列表显示尚未验证，可稍后验证。
API `/api/v1/models/add` 使用可选布尔值 `verify`，省略为 true；返回的 `verified` 与
`verification_skipped` 明确区分两种结果。默认模型选择对两种添加方式均有效。

公共模型参数目录可按接口、模型声明 `fields.temperature` 数字及
`fields.reasoning={kind,efforts,default}`。向导自动填入推荐值，用户可以在参数编辑器中修改。
保存后的 `items[].temperature` 与 `default_reasoning_effort` 是实际请求默认值；
`parameters.fields` 则保留能力、来源与推荐值。温度为 0 是有效设置，留空表示不发送温度。
验证、普通 Agent、子智能体及 Application SDK 模型调用共用捕获的模型默认值；
显式的会话/角色思考设置或请求温度优先。更改实际默认值会使原验证记录失效。
仅更新参数来源日期不会改变请求默认值或验证状态。

温度的通用数值范围是 0..2；供应商可能进一步限制或忽略某个模式下的温度参数。
未发布推荐温度的模型不会被臆造一个统一数值。DeepSeek 当前推荐温度 1、思考 high，
可选择 none/low/high/max；上下文由其 API 的 `context_window` 读取。

工具验证采用自动工具选择和明确提示词，仍核对测试工具名、参数、工具结果回传和最终可见回复。
不再强制指定一个思考模式不支持的工具。需要在工具调用后继续推理的模型按下表回传对应字段。

新客户端通过 `?sampling_defaults=1` 请求温度推荐字段；服务器对旧客户端省略该新增字段，
避免旧版本配置校验拒绝。此兼容措施不改变用户的供应商 Key 或已有模型配置。

## 工具调用后的推理状态

mdo 按当前协议保存服务端返回的推理状态。工具执行完毕或重新打开会话时，mdo 会在原助手消息中回传对应字段。

| 接口 | 回传内容 |
|---|---|
| Anthropic Messages | 保留 `thinking` 与对应的 `signature`，以及 `redacted_thinking.data`。空思考块的签名、文本和工具调用都保留原有顺序。 |
| Gemini 的 OpenAI Chat Completions 兼容接口 | 将 `extra_content.google.thought_signature` 放回对应的工具调用。并行调用各自保留自己的签名。 |
| OpenRouter 等 Chat Completions 网关 | 保留 `reasoning_details` 列表、加密内容和扩展字段。按块合并流式分片。 |
| DeepSeek、Kimi K2/K3、GLM 4.7/5 的 Chat Completions 接口 | 回传原有的 `reasoning_content`，支持带路由前缀的模型名，例如 `vendor/deepseek-...`。其他需要此字段的自定义 Chat 模型可在高级设置启用“回传 reasoning_content（Chat）”，对应能力为 `reasoning-replay`。 |
| GPT、Grok 等 Responses 接口 | 请求并保留 `reasoning.encrypted_content`，同时保留推理项目及消息的 `phase`。 |

回传要求协议、接口地址、实际模型名和凭据身份一致。自配密钥或租户请求头变化会隔离旧状态。请求头中的动态请求 ID 和会话 ID 使用模板参与匹配。在线模型按账号区分，同一账号刷新访问令牌后仍能续接。工具结果仍可按原有规则精简，附带推理状态的调用保留原参数。旧会话中已经丢失的字段无法补回。

## 工具调用与结束状态

Responses 流按项目合并增量、完整参数、最终消息及推理内容。若两份完整参数含义冲突，或服务明确取消了响应、未完成工具项，mdo 会停止派发本批工具。拒绝、内容过滤、上下文耗尽与普通输出截断分别处理。Chat 和 Messages 的工具调用必须带有效结束原因。

配置为串行工具调用时，Chat 和 Responses 发送 `parallel_tool_calls: false`，Messages 使用 `tool_choice.disable_parallel_tool_use`。Messages 在工具执行失败时回传 `tool_result.is_error`。

Claude 选择供应商默认值时省略思考控制，选择关闭时发送 `thinking.type=disabled`。支持自适应思考的模型使用 `thinking.type=adaptive` 和 `output_config.effort`。已识别的旧版手动预算模型按 low、medium、high 分别请求 1024、4096、8192 个思考 token，预算上限为 `max_tokens - 1`。手动思考需要 `max_tokens` 大于 1024。网关和模型版本需支持相应参数。

DeepSeek 的 `prompt_cache_hit_tokens` 在缺少标准缓存字段时计入已缓存输入。缓存命中属于输入的一部分，不重复计入总量。实际费用以服务商统计为准。

## 账号模型与启动

原生 `MdoModelInfo.RequiresLogin` 和 `/api/v1/models` 的 `requires_login` 标识需要账号的模型。
目录同时返回 `login_state`：`pending` 表示登录恢复或账号模型目录尚未加载，`signed_out` 表示需要登录，
`unavailable` 表示目录加载失败，`ready` 表示账号及目录均已就绪。账号快照通过 `model_catalog_state`
报告这一状态，独立于额度查询结果。

启动时保留原来的模型选择。所选模型需要登录时，发送、自动队列和恢复运行等待目录就绪，草稿仍可编辑，
也可以选择自己的供应商模型。目录就绪后自动刷新模型及会话恢复状态；只有成功加载的目录中确实没有
该模型时才报告模型不存在。网络失败不等同于模型被移除。线上模型目录不写入用户模型配置，保存过的
`mdo-online.*` 身份在启动时仍可识别；同名的明确个人配置优先。

回归：`python tests/test_login_model_startup.py` 使用本地模拟账号、模型与独立 Home，覆盖记住登录后的
启动、延迟登录和目录读取、读取失败、确认移除，以及就绪后的一次真实协议请求，不访问线上服务。

## 普通用户

1. 在“基础设置 → 模型管理”选择“添加供应商”。
2. 选择供应商和 API 产品，填写 API Key。标准 API 与 Coding Plan 使用各自的地址，不会自动混用。
3. OpenCode 默认自动获取。其他供应商第二步默认“手动填写”，不会自动请求供应商。可填写换行、逗号或分号分隔的模型 ID；点击“自动获取”立即显示旋转加载提示，请求结束后在当前页展示可搜索、勾选的模型清单，无需点击下一步才能看到模型。已有模型标记为“已添加”，不重复添加。切回手动取消过时请求并保留输入，再次进入自动页签重新获取。
4. 第三步确认所选模型及参数，不补查第二步未勾选的模型。供应商 API 的上下文、最大输出及思考声明优先使用；缺项自动查询墨斗公开目录，仍未知的字段必须补全。可搜索、取消勾选和调整参数，不需要点击读取参数按钮。
5. 第四步点击“添加并验证”，逐个验证流式回复及（声明支持时）工具调用，通过后才安装这一模型和所需凭据。请求会消耗 Token；工具验证携带本机内置工具定义及指定探针，不执行实际工具，不读取会话。失败返回第三步，只保留失败或尚未处理的模型；成功项不会重复请求。停止或关闭设置页取消后续处理，已添加项保留。

供应商选择和四步向导均使用公共弹窗，背景保留原模型列表。桌面默认宽 `60rem`、高视口的 85%，允许最大化和拖动；手机宽度自动全屏，跟随主题和可视视口。内容区独立滚动，“取消 / 上一步 / 下一步 / 添加并验证 / 停止”位于固定底部操作区，与内容用分割线分开。关闭弹窗取消未完成请求并清除凭据草稿，已成功添加的模型保留；退出设置也会销毁弹窗。

第三方兼容服务统一从“自定义供应商”进入，选择 Chat Completions、Responses 或 Anthropic Messages 协议，填写包含 `/v1` 等前缀的服务地址和 Key。切换协议保留已经输入的地址、Key 和手动模型 ID；只为所选协议创建端点，不假定兼容服务支持其他协议。原先配置的 OpenAI/Anthropic 兼容供应商继续可用。

勾选“首个通过工具验证的模型设为默认”时，只将通过工具验证的首个模型设为 Agent 默认模型；纯文本模型不设为默认。失败、取消或配置变化不会将未验证项设为默认。也可手动点击“设为默认模型”。内置 ornith-1.5-35b 保持只读。同一供应商可配置多个实例，同一 API 模型也可配置到不同实例。

供应商和新模型的代理编辑器放在同一个默认收起的“高级设置”中，上方供应商、下方新模型；新模型默认跟随供应商。已有供应商添加模型时复用其连接与凭据，更换凭据或地址仍从供应商“编辑”入口进行。

模型卡片只保留一个“验证”入口，自动完成回复和工具验证。“编辑”提供完整模型配置；卡片直接显示上下文、输出预算和思考选择，“模型参数”使用文字链接进入参数编辑。

PC 显示供应商列表和详情；手机先显示列表，选择后进入详情。聊天输入区的模型面板有“管理模型”入口。

## 专业配置

“编辑”保留多协议地址、凭据引用、TLS 校验、超时、模型能力、思考强度、附件类型和独立输入/输出限制。模板只填初始配置，刷新模型列表不会覆盖已有模型的名称或高级参数。

引导添加时，未知模型的必要参数不能用猜测值代替，也不推断图片或并行工具能力。模型目录只提供 ID 时不足以证明能力，需要自动补查或用户明确填写。若供应商的限制更小，应在“模型参数”或“编辑”中调整；不把模型列表连接成功当作模型可用。

新增模型默认跟随供应商的代理，与读取模型列表的网络路线一致；显式选择的模型代理仍优先。构造请求时按模型声明省略未支持的可选并行控制和无思考控制，不更改已有模型的高级参数，也不轮流试用不同协议。

“已验证”表示该配置下的简短流式回复和（如声明支持）携带本机内置工具定义的指定探针调用曾通过，不证明所有上下文长度、附件、用户角色的模型选项、按需加载的第三方 MCP 工具或未来服务可用性。回复必须包含可见文本，仅有思考内容不算成功；工具调用必须具有正确名称、调用 ID 和符合探针 schema 的参数。测试不读取会话历史，不启动用户 Agent 生命周期或工具执行。

OpenAI 的严格工具模式要求每个对象关闭额外字段、将所有字段列入 `required`。mdo 在 SDK 的公开请求正文回调中检查实际序列化的函数定义：兼容的严格定义保持 `strict:true`；具有可选字段等不兼容约束的定义明确发送 `strict:false`。SDK 本身不修改，工具原有参数 schema、可选字段、名字、权限与执行校验保持原样；调用方请求级回调继续转发。明确发送 `false` 也避免 Responses 在字段省略时自行归一化参数。参考：[OpenAI Function calling](https://developers.openai.com/api/docs/guides/function-calling)。

验证记录保存在 Home 的 `data/model-verification/<模型ID的SHA256>.json`，刷新页面和重启后保留。schema 2 的 `contract` 为 `runtime-tools-stream-v2`，原 schema 1 的简单探针记录不再当作已验证，需要重新测试。记录绑定模型、供应商、全局传输配置及本机内置工具定义的指纹，能力、限额、端点、凭据引用、代理或工具定义变化后不再显示旧标记；修改默认模型不使记录失效。只存阶段状态、耗时、稳定错误类型及指纹，不保存 Key、请求正文或回复。外部 `env:`/`file:` 引用内容、系统代理或上游服务变化后，应重新验证。

“恢复模板连接参数”只修改编辑中的地址、TLS 和超时，仍需保存。原有 `env:`、`file:` 等凭据引用继续可用。模型可停用后重新启用；默认模型不能直接停用或删除。

## 凭据与保存

直接输入的 Key 由本机 xs 凭据封装接口加密，保存为：

```
mdo-home/config/secrets/models/<random-id>.key
```

模型配置只有 `vault:<random-id>` 引用，不含明文 Key。浏览器不把 Key 写入 URL、localStorage 或 sessionStorage；草稿只保留在当前设置页内存中。移动 Home 到另一台设备后，加密 Key 可能无法使用，需要重新输入；环境变量和文件引用适用于自行管理跨设备凭据。

Key 更换使用新的不可变文件，旧文件继续为配置备份和正在运行的客户端保留。设置事务失败时清除本次新增的密钥文件，回滚无法确认时保留文件以便恢复。清理旧凭据必须同时考虑配置备份和活动客户端，不能仅按当前配置引用删除。

保存使用配置 ETag。提交前重新读取模型配置：无关的设置保存只更新版本号；真正的模型配置冲突会拒绝提交，并保留草稿。已保存但回读失败时，先刷新再继续写入。

## 接口与运行时

以下接口使用现有 API 的认证和错误结构：

| 接口 | 用途 |
| --- | --- |
| `GET /api/v1/models/config` | 非明文密钥的完整模型配置及 ETag，附加只读 `verification` 对象，以模型 ID 为键 |
| `POST /api/v1/models/setup` | `{patch, keys:[{provider,value}]}`，带 `If-Match`；凭据与配置在一次设置事务内提交 |
| `POST /api/v1/models/discover` | `{provider,key?,protocol?}`，只读供应商目录，返回 ID 和 API 参数声明，不保存 Key |
| `POST /api/v1/models/parameters` | `{provider,key?,protocol,models,catalog_only?}`，自动补查缺项；引导使用 `catalog_only:true` 避免重复读取供应商列表 |
| `POST /api/v1/models/add` | `{provider,model,key?,make_default?}`，带 `If-Match`；草稿验证通过后才事务性添加单个模型及所需凭据，返回 201 与新 ETag |
| `POST /api/v1/models/test` | `{model_id,tools?:boolean}`，只测试已保存且启用的模型，保存对应阶段结果 |

发现请求按完整模型地址推导 `/models`，保持代理、证书设置，禁止携带凭据跟随重定向。目录限 256 KiB、2048 项、15 秒。每个验证阶段最多 1024 输出 Token（不超过模型自身上限）；已保存模型测试限 30 秒，新增模型的回复和工具两阶段总期限为 60 秒。专用后台任务池为一个工作线程和一个等待项，避免在 xs 网络工作线程内同步阻塞；卸载前取消并等待任务结束。添加向导只处理本次选中模型，顺序执行，不验证未勾选项。停止不会撤销已经成功提交的模型，尚未提交的模型在连接取消、超时或配置冲突时不再安装。接受的后台验证持有写入准入租约，破坏性清理和更新安装不能穿过正在验证的设置事务。

`models/add` 使用未发布的临时模型目录，复用生产传输、代理、凭据解析和原生工具 schema；失败不会先留下供应商、模型或密钥。已有供应商必须与当前快照一致，不允许借添加模型替换其 Key。提交前重新检查配置 ETag、请求是否仍存活及工具定义指纹，避免旧验证结果写入新配置。成功提交后验证记录写入失败时返回 `added:true, verification_saved:false`，页面提示刷新或重新验证，不能将已经安装的模型当作未安装重新请求。回复丢失时先回读配置与验证证明，不自动重放模型请求。

测试成功响应中的 `verified` 表示本次阶段通过，`verification.verified` 才表示整体通过；整体还要求已声明的工具能力验证成功。测试期间配置发生变化返回 `409 model_config_changed`，不为新配置写入通过标记。`verification` 不属于模型配置补丁，不应随 `providers`、`items`、`default_model` 一起写入设置。

当前 xs TCC SDK 没有提供全部 xhttp 扩展声明，`app/include/mdo/model_http_sdk.h` 补充锁定版本的公开声明，不包含第二份实现。升级 SDK 时运行 `python tools/model_http_sdk.py <locked-xs-root>`；CI/本地可用 `--check` 检查声明是否一致。

## 对话模型重连

上下文圆环与自动压缩使用同一份原生上下文状态：以上次主模型返回的 input+output
为基准，累加之后新增消息、工具结果和当前输入的估算。在每次调用前检查压缩阈值，
并保留输出预算；重启不会清除有效基准。旧记录缺少服务端用量时明确显示估算。
这与 HTTP 正文字节上限不同：官方网关支持 32 MiB 请求正文，超过时提示字节限制。
估算不等于供应商精确分词，单次极长输入、图像及模型切换仍需安全余量。

主 Agent 遇到网络中断、单次请求超时、临时限流或服务暂不可用时，会在原任务内
持续重连。遇到事件流提前结束、流式数据损坏、只返回思考或没有可用内容的
情况，也会重新生成当前回复。自动恢复重试次数默认 10 次，设为 0 会跳过快速重试，直接
进入通常每五分钟一次的低频重连。手动停止、账号退出或切换、任务期限和预算
仍然生效。墨斗线上和本地托管模型默认等待十分钟。流式请求在收到有效正文、思考或工具参数后重新计时，连续输出可以超过十分钟。显式任务期限和主动停止仍然优先。

同一次连续故障按 1、2、4、8、16、32、64、128、256 秒递增退避，加入少量
正向随机抖动，常规上限五分钟。服务端要求更长的 `Retry-After` 时遵守该最小
等待时间，后续失败也不会把间隔缩短。一次完整回复成功后，下次请求从第一次
尝试和最短间隔重新开始；统计里的实际尝试总数仍保留，不伪装为一次请求。

余额或额度不足、账号及权限、模型或请求配置错误按具体原因等待或提示处理。
已交付且不能替换的流不自动重放。重连时，新草稿会替换失败草稿，已完成的工具
结果会保留，草稿中的工具调用在完整回复成功前不会执行。工具参数被输出上限截断
或只返回思考就达到上限时，主 Agent 会请求模型缩短回复，继续遵守原来的输出限制。
已经交付的截断正文保留供手动续写。无法识别的上游错误或不兼容的协议只进行有限次修复。

## 验证

```
node tests/test_provider_presets.mjs
node --test tests/test_model_verification.mjs
python tests/test_model_verification_runtime.py --host .build/host/xs.exe
node tests/test_frontend_i18n.mjs
python tests/test_model_setup_runtime.py --host .build/host/xs.exe
python tests/test_model_setup_runtime.py --packed mdo.exe
python tests/test_model_runtime.py --host .build/host/xs.exe
python tests/test_settings_runtime.py --host .build/host/xs.exe
python tools/model_http_sdk.py --check .build/implementation-xs
```

集成测试使用真实 xs/TCC 和本地 mock 供应商，覆盖目录、认证失败、不支持目录、拒绝重定向、配置冲突、加密保存、重启、回复、工具调用和启停。`tests/manual_model_settings_qa.py` 可启动隔离的浏览器测试站点，不读取实际用户 Key。

第三方供应商模板是默认值，模型可用性由用户的 Key、API 产品和地区决定；没有各供应商真实凭据时，不能将模板验证当作全平台线上联调通过。

模板地址参考：[ZCode 配置说明](https://zcode.z.ai/cn/docs/configuration)、[百炼 Coding Plan](https://help.aliyun.com/zh/model-studio/coding-plan)、[硅基流动快速开始](https://docs.siliconflow.cn/docs/userguide/quickstart)、[DeepSeek API](https://api-docs.deepseek.com/)。

## 对话权限即时切换

输入框中的“询问 / 完全访问”修改成功后立即作用于当前任务，无需重新发送消息或重启任务。
切换到完全访问会唤醒该会话尚未决定的工具审批；切回询问会清除“本轮均允许”的授权，
之后的工具调用重新遵守询问策略。文件工具的工作区边界与权限同步切换，已创建的子任务
（包括后台任务）共享该状态；其他会话不受影响。已开始执行的操作继续完成。
显式声明只读的 Agent 保持只读上限。

模型和思考强度在任务运行期间仍作为后续消息配置保存。排队消息里的旧权限不覆盖
会话的最新权限；切换权限也不提前应用排队消息的模型或思考强度。
权限更新使用独立的 `PUT /api/v1/projects/{project}/sessions/{session}/permission`，
请求体只含 `permission_profile`，并要求当前会话的 `If-Match`。先持久化，再发布运行时
权限；写入失败时维持旧权限。客户端会确认丢失的响应，仅在权限字段未变时合并无关的
元数据版本变化。设置在重启后保留。
