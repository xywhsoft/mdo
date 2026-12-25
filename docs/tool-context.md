# 工具结果与原文回读

工具完成后，xwork 按调用顺序为本批次分配展示预算，保留状态、诊断和必要引用。它在写入账本前定稿，模型第一次看到的就是后续沿用的内容。工具完成先后顺序、历史长度、缓存压力和重启都不会触发旧结果改写。

## 扩展写入

模块 ABI 为 2。使用 [mdo_result_writer_v1](../include/mdo/module.h) 写入实际结果。完整示例见 [context-report/tool.c](../examples/tools/context-report/tool.c)。

```c
(void)Out->SetPreview(Out->Context, "{\"passed\":80,\"failed\":0}");
for (unsigned i = 1; i <= 80; ++i) {
    char line[64];
    snprintf(line, sizeof(line), "Case %03u: PASS\n", i);
    if (!Out->WriteText(Out->Context, line)) return MDO_RESULT_LIMIT;
}
return Out->SetSuccess(Out->Context, true) ? MDO_RESULT_OK : MDO_RESULT_ERROR;
```

- `Write` 或 `WriteText` 提交正文。`SetImage` 提交图片，`SetSuccess` 报告执行状态。检查写入返回值。采集上限仍然生效，超出上限的内容不能承诺可以回读。
- `SetPreview` 可以成功设置一次，宿主立即复制非空、最多 8192 字节的合法 UTF-8 文本。它是超长成功文本的候选摘要。建议只提供正文可以核对的计数、关键位置或结论。设置失败不阻止继续写正文。
- 小结果可以完整发出。xwork 决定是否使用预览，失败或有图的结果不会被成功摘要替代。工具不能借预览改写调用 ID、授权、退出状态或外部效果记录。
- 进程输出的采集、模型首发预览和磁盘保留由不同预算约束。并行批次按模型原始次序结算。工作台展示和模型视图可各有不同的信息量。

## 回读和恢复

模型可用 `read` 读取结果中的 `@results/…` 定位符。按工具返回的路径及支持的行或字节范围读取。大报告可分段读取。结果存储与工作区源文件相互独立，修改源文件不会改变已采集的快照。定位符本身不授予读取权限。

同一版本和范围的重复读取可在新增结果中引用活动窗口中的完整来源。旧条目保持原样。来源被压缩掉、内容变化或范围变化时重新建立完整来源。整体压缩只有在摘要和边界验证、持久化提交成功后才切换窗口。快照、分支和备份保留所需原件及其校验信息。

恢复时，xwork 对照会话分支、执行身份、参数、工具实现和授权范围检查收据。已保存的结果在当前授权下恢复，已提交的结果不重复追加。无法确认外部效果时需要明确决策。放弃该轮只补齐未配对调用的未知状态，不再执行工具或读取原件。

## 回归

- [打包报告](../tests/test_packed_tool_context.py) 验证首次预览、分段读回 80 行正文、分支和备份。
- [读文件复用](../tests/test_packed_token_economy.py) 验证编码说明、版本和范围。
- [图片恢复](../tests/test_tool_image_packed.py) 检查多轮可见图片、文本模型、无效图片和显式回读。
- [三协议连续任务](../tests/test_packed_agent_continuity.py) 对照原生 xwork 和打包程序，覆盖中断、压缩、子任务及撤权。
