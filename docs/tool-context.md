# 工具上下文 SDK

工具可以分别提供完整结果、精简结果、摘要和可回读的原文。mdo 只修改本次发给模型的请求副本。用户看到的执行记录、调用 ID、状态、会话账本和实际工具参数保持原样。生成历史视图不会再次执行工具，也不会额外请求模型。

## 接入方式

| 场景 | 入口 |
|---|---|
| 工具作者只需筛选 JSON 字段、去重、截取或比较进度 | 在扩展的 `extension.json` 写 `tool_context`，键为本扩展注册的工具 ID |
| C 工具需要理解自己的输出格式 | 引入 [tool_context.h](../include/mdo/tool_context.h)，在 AddTool 成功后注册策略 |
| 应用插件使用 JS 前端和 C 工具 | 在同一插件清单中写声明，或由 C 实现回调。前端关闭时仍然有效 |
| 用户定制内置工具、MCP 或第三方工具 | 在 Agent 或 SubAgent 的高级配置中写 history，支持按最终工具名指定 |
| 没有声明的旧工具 | 保留原来的行为，旧模块不要求重新填写描述符 |

[可运行的报表示例](../examples/tools/context-report/tool.c) 演示写入业务元数据和按级别渲染。[Browser Use 清单](../app/default-home/plugins/mdo.browser-use/extension.json) 演示纯声明方式。浏览器只处理旧观察、标签列表和帮助内容。截图、操作和下载回执不参与这组规则。

## 扩展声明

下列字段放入已有的工具或应用插件清单。只有当前模块实际注册的工具可以挂接。模块注册时会拒绝不存在的工具、其他模块的工具、重复回调和越界参数。声明可以和同一个工具的 C 策略配合使用。

```json
{
  "tool_context": {
    "build_report": {
      "strategy": "structured",
      "fields": ["target", "passed", "failed", "first_error"],
      "keep_recent": 6,
      "compact_after_tokens": 2048,
      "importance": 60
    }
  }
}
```

`fields` 只选择结果 JSON 对象的顶层字段，缺失全部字段时不生成空摘要。`resource_field` 和 `revision_field` 分别读取顶层字符串作为资源键和版本号。使用最新状态和进度策略时，资源键应区分项目、任务和查询范围。一次不同过滤条件的查询可能有不同含义。

## Agent 和 SubAgent

每个角色从自己的配置独立解析。覆盖顺序从低到高为宿主或 C 工具默认值、扩展清单、角色的 `history.tool_context`、`history.tool_context_overrides` 中的工具规则。精确 MCP 工具名优先于 `mcp__*`。未接入的第三方工具默认保留原行为，要主动指定其工具名。系统消息、用户消息及权限规则不受这些配置影响。

```json
{
  "history": {
    "tool_context": {
      "mode": "adaptive",
      "keep_recent": 4,
      "allow_summary": true,
      "allow_reference": true
    },
    "tool_context_overrides": {
      "exec": {"strategy": "excerpt", "keep_recent": 8},
      "read": {"mode": "full"},
      "mcp__reports__status": {
        "strategy": "progress",
        "resource_field": "job",
        "revision_field": "revision"
      },
      "write": {
        "allow_arguments": true,
        "argument_fields": ["content"],
        "compact_after_tokens": 4096
      }
    }
  }
}
```

| 配置项 | 语义 |
|---|---|
| mode | adaptive 按历史压力分档，full 保留原文，compact 优先精简，summary 优先摘要，reference 优先回读路径 |
| strategy | default 使用工具贡献，excerpt 摘取首尾与诊断，structured 选字段，custom 使用 C 视图。dedup、delta、latest、progress 处理重复、差异、状态和进度 |
| keep_recent | 保护最近的助手消息批次，至少 4，最多 256。并行调用按整批保护 |
| compact_after_tokens | 0 按输入预算计算。1 到 1000000 按当前候选与后续可处理旧记录的累计估算量触发，不是单条结果长度 |
| importance | 0 到 100。数值越大，自动阈值越高。100 固定全文。显式阈值优先于自动阈值 |
| allow_summary | 默认 true。关闭后不采用 summary 候选 |
| allow_reference | 默认 true。当前工具目录须有 read，写入和校验成功才使用引用。显式设为 false 允许只传精简文本，原文仍留在会话中 |
| allow_arguments | 默认 false。仅普通 OpenAI Chat Completions 的无原生回放、无推理内容的调用可启用。其他协议保留完整参数 |
| argument_fields | 可选，最多 32 个顶层字符串字段。只对超过 512 字节的值生成带长度的占位文本。工具自行提交的参数视图优先 |

参数视图必须是 JSON 对象，键集合保持一致，只允许缩短无额外约束的字符串字段，其他值不变。宿主校验当前工具 schema，只有原始参数可回读且估算总量下降时才替换。不要为敏感参数启用文件回读。模型不会获得调用原工具以外的新权限。

默认保留宿主原有的历史分块摘要和同文件完整读取的无损行差异。精确重复的列表可引用仍在同一请求中的完整结果。给工具显式指定策略后，不再叠加旧的摘要处理。角色已有的 `history.mode`、`tool_result_max_bytes` 等更早的历史过滤仍然生效。

默认分块摘要保护最近四轮助手消息及其工具结果。后台线程会为下一块中符合条件的纯文本结果（960 到 16,384 字节）提前生成摘录。发送请求时若摘录尚未就绪、缓存已满或 Agent 刚重建，宿主会同步从原文提取相同的摘录。冷启动时会多一次本地文本处理，无需调用模型。同一裁剪档位内，后台计算完成不会再改写已发送的摘录。原文变更、分块范围扩大或 SDK 先行裁剪仍可能改变请求前缀。

## C 生命周期和资源限制

1. 保持 `mdo_tool_v1` 布局不变。检查 `MDO_HAS_TOOL_CONTEXT(Registrar)`，用 `MDO_V1_HEADER(mdo_tool_context_policy_v1)` 初始化策略，再调用 `Registrar->AddToolContextPolicy`。宿主复制描述符并绑定到工具所属代码代。UserData 和函数地址应在该代存活期间保持有效，回调应支持并发。
2. 执行时用 `MDO_TOOL_HISTORY(Writer)` 取得可选写入器。写入器同步复制字符串，调用结束后不得持有它或借用的指针。设置资源键、版本、重要性、保留级别、元数据、精简参数、精简结果或摘要。保留级别为 NORMAL、PIN 或 NO_ARTIFACT。PIN 保留原文，NO_ARTIFACT 不为本条额外写回读文件。
3. 成功的纯文本执行可依次触发一次 Capture、一次 COMPACT Render 和一次 SUMMARY Render。FULL 来自账本，REFERENCE 由宿主生成。写入器与回调共用同一份候选，后写的同名字段覆盖先写的值。某一级不需要内容时返回 MDO_RESULT_OK 并跳过写入。回调应限于本地数据处理，不能依赖 UI 或调用模型。
4. Compare 和 Merge 可选。仅对相同工具、相同非空资源键、匹配源码身份的记录调用。只提供冻结的元数据、摘要、键和版本，原始输入输出指针为空。Compare 小于零跳过、零表示等价、大于零允许 Merge。Merge 应描述旧记录相对较新完整记录的差别。运行期按记录对缓存，缓存淘汰和重启后可能重算，因此回调应无副作用。
5. 工具原始输出捕获上限为 1 MiB。资源键 512 字节、版本 256 字节、元数据 JSON 和参数 JSON 各 4096 字节、精简文本 8192 字节、摘要 2048 字节，均须为有效 UTF-8。单个候选记录序列化后最多 32 KiB。参数和元数据仅接受对象。每个角色最多选取 256 条候选。数据非法、回调失败、来源变化或缓存缺失时，保留账本中原有内容。C 模块为受信任的进程内代码，回调自身的崩溃或阻塞不具备进程隔离。
6. 失败、图片、原生消息、已有产物路径的结果、固定记录不进行二次精简。已有的超长输出继续使用 xwork 的原生分段读取。常规引用使用只读 `@results/run-…/…-history-<sha256>.txt`。按当前角色权限使用 `read` 分页读取。原文相同则复用文件，内容不符时拒绝引用。
7. `sessions/<项目>/<会话>/tool-context/` 保存与工具源码、工具名、调用 ID、原参数和结果摘要值绑定的候选。备份包含这些记录和回读文件。分支按实际保留的账本前缀选取候选，引用文件可按需重建。请勿将密钥、隐藏设置或其他会话内容写入候选。

## 验证

在项目根目录执行。打包测试使用本机回环模拟模型和临时 Home，不需要模型账号。

```powershell
python tools/build_mdo.py --skip-host-build --output .build/mdo-tool-context.exe
python tests/test_tool_context_runtime.py --host xs.exe
python tests/test_token_history_runtime.py --host xs.exe
python tests/test_packed_tool_context.py --packed .build/mdo-tool-context.exe
python tests/test_packed_token_economy.py --packed .build/mdo-tool-context.exe
```
