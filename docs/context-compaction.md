# 上下文整理

## 使用

通用文字摘要默认可用。模型仍按会话的推理强度生成摘要。模型配置不再提供 `window.summary_tokens`，旧值不参与新请求。模型自身的输出能力、上下文窗口、安全预留、显式任务预算和取消信号仍然有效。

| 选项 | 默认值 | 启用条件和行为 |
| --- | --- | --- |
| 模型高级设置里的「Responses 原生压缩」 | 关闭 | 个人模型的 `capabilities` 添加 `native-compaction`，且当前协议为 OpenAI Responses。先确认端点实现了 `compaction_trigger`。 |
| Agent 设置里的「后台整理上下文」 | 关闭 | `agent.async_compaction` 为真时，主 Agent 达到整理阈值且本批工具均为只读，才尝试与工具并发。 |

原生模式产生的检查点只能发回相同模型、端点和重放身份。在该会话中换模型或换服务商可能导致请求被拒绝。需要换路由时可以新建会话。不要把服务商返回的密文当作独立的摘要文本使用。会话文件中包含模型后续推理所需的记录，备份应与原会话一样妥善保管。

## 执行过程

1. **生成。** xllm 负责生成协议报文。通用摘要对 Chat 和 Responses 省略可选的输出上限。Anthropic Messages 按协议填写必需的 `max_tokens`。xllm-session 默认不设摘要专用 Token 上限和 32 KiB 字节上限。库的调用方仍可显式指定质量限制。
2. **判断收益。** xllm-session 先选择不拆分工具调用与结果的完整前缀。提交前重新核对代次、序号和配对。预估新窗口时同时计入固定消息、工具、摘要和保留的后缀。已有实际用量时，只有上次计量覆盖且仍保留的条目可以抵扣高估部分。候选必须降低完整请求的估算成本，无固定压缩比例。原始历史保留在账本中。
3. **原生检查点。** 支持的 Responses 路由把末尾的文字指令替换为 `compaction_trigger`。成功完成且只含一条有效的 `compaction` 检查点才可提交。快照和增量日志单独保存带作用域的密文，聊天事件只携带状态与计量。缺失、重复、截断或身份不匹配都不能冒充成功。
4. **复用前缀。** xwork 对整理和普通请求共用模型、角色、可见工具清单及路由过滤。xllm-session 复用固定内容、已有检查点和被选中的历史，通用模式在末尾追加交接指令。近期后缀留给下一轮。整理回复中的工具调用不会执行。客户端只能保证相同部分的序列化内容，服务商是否命中缓存仍由后端决定。
5. **后台执行。** 仅在实际达到软阈值后创建拥有独立消息副本的请求。路由授权、预算预留和工具执行都留在原线程。后台线程只做模型传输。原线程等待汇合后安装有效结果或放弃候选，再按顺序记入工具输出。下轮模型请求需要等待这次汇合。写入、进程、网络、子 Agent 和硬超限仍按顺序执行。

## 失败处理和观测

- 摘要变大或没有节省时发出 `compaction_no_gain`。软压力下保留历史继续，当前内存窗口抑制重复的软整理。硬超限或强制整理无法取得收益时明确返回错误。重启或路由变化后会重新判断。
- 同一次同步整理最多发出 4 次模型请求，限流、输入过大后重新选择前缀、截断和格式纠正共享次数。用户配置可以进一步减少重试。截断草稿不写入历史。通用模式可尝试一次更简短的交接指令，原生模式遇到长度截断直接结束。后台整理只尝试一次。
- 执行详情展示整理前后的上下文估算。事件中的 `input_tokens`、`output_tokens` 和 `model_usage.cached_input_tokens` 取自服务商报告的对应响应。没有用量报告的失败请求不能据此推算费用。

## 回归验证

依赖为 XRT `a4d6474a`、XS `6bc7956`、紧凑宿主 `8f5159d73e0e`，详见 [deps.lock](../deps.lock)。Windows 使用独立 Home、合成数据和本地 HTTP 服务。下面的测量只验证客户端行为。

| 场景 | 验收条件 |
| --- | --- |
| 500,000 窗口，xhigh，11 个工具 | 单次整理，输入需求估算由 456,375 降至 104,740。摘要超过 40 KB，重启后末尾标记仍在。 |
| 通用摘要异常 | 一次限流、一次长度截断、一次格式不合格，第 4 次成功。核对共同消息前缀、工具清单、推理强度和可选输出参数。 |
| 原生 Responses | 一次整理后重启继续。模拟服务重复发送同一匿名检查点时正确合并。真正的重复项和长度截断均只请求一次，不提交候选。 |
| 无收益和工具安全 | 软阈值继续、硬超限停止，均只尝试一次。后台成功、拒绝和取消三种情况都只执行一次读取。输入超限恢复不会重做已完成的写入。 |

### 2026-12-26 本地验收

- 三个库的 GCC 模块版、单头版、mdo 专项测试共 9 组通过。xwork 的并发测试让模型和工具互相等待对方开始，验证实际重叠。
- 桌面包和服务端包均以 `USE_WEBVIEW=0` 跑通大摘要与原生重启。桌面包 SHA-256 为 `3c3aa79b8dd9dbd045b931d96aaf7bb92be4b155f1bac88f1e836ea9cc2df2e3`，服务端为 `391b5f2f36e88add8503f7d3775e9ffe4efe659bd4a692eec8dd3f804bd7db63`。
- 服务端通过 11 个上下文治理场景。后台取消用例中模拟服务暂停响应，工具已完成，发出取消后 47 ms 返回，摘要未提交。这是单次观测值。还通过了人工整理、配额失败、重试取消、Skill 复用和旧对话资料读取测试。
- 原生截断回归最初在同一候选上发出两次相同的触发请求。xwork 修正后仅发一次，返回 `partial_length`。重复检查点也只尝试一次。
- 三协议请求序列化、上下文计量、文件和 MCP 探针通过。前端 Node 测试 1,594 项通过，1 项因缺少单独的平台仓库跳过。未连接办公机或使用实际付费模型，未验证服务商对原生压缩的支持、真实 Token 节省或套餐扣费。

复现时将下列命令中的程序路径替换为本次隔离构建输出。测试在临时目录内运行副本。

```powershell
$exe = ".build/compact-v2-test/server-final/mdo.exe"
python tests/test_packed_compaction_recovery.py --packed $exe --large
python tests/test_packed_compaction_recovery.py --packed $exe --headers
python tests/test_packed_compaction_recovery.py --packed $exe --native
python tests/test_packed_compaction_recovery.py --packed $exe --native-failure length
python tests/test_packed_compaction_recovery.py --packed $exe --native-failure duplicate
python tests/test_compaction_governance_runtime.py --packed $exe
python tests/test_packed_compaction_failure.py --packed $exe
python tests/test_command_compact_runtime.py --packed $exe
```
