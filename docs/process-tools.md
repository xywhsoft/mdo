# 命令输出与后台任务

`exec` 和 `spawn` 直接执行 `argv`，不增加 shell 展开。需要脚本语法时，显式调用
相应的解释器。`exec` 等待命令结束；`spawn` 返回任务编号及立即可读取的日志路径。

## 输出

stdout、stderr 默认分开保存。短输出直接返回；输出较长时，先保留已收到的前缀，
再按原始字节顺序写入文件，结果只带简短预览及文件位置，不使用尾部循环缓冲区。
日志可以在进程运行时读取；读取不会消费输出，也不会改变其他调用者的读取位置。

会话的自动文件位于 `mdo-home/sessions/<项目>/<会话>/artifacts/process/<id>/` 下的
`stdout.log` 和 `stderr.log`。独立调用也可以使用主目录的 `artifacts/process/`。
所有工具统一遵循[先保存、再预览的输出规范](tool-output.md)。
工具返回 `@results/process/<id>/stdout.log` 等逻辑路径及 `native_path`：

- `read` 分页读取逻辑路径，继续使用返回的字节偏移。
- `grep` 可以搜索完整结果日志，不受普通工作区文本文件的 2 MiB 限制；仍有总扫描量、单行长度和结果数量限制，未完成时会明确提示。
- `ls` 和 `glob` 可以查看结果目录，返回可继续读取的逻辑路径。
- `@results` 为只读入口，`write/edit` 不接受它作为目的地。
- 外部程序或 SDK 文件接口使用 `native_path`。

`exec` 默认优先展示 stdout，命令失败时优先展示 stderr。两个流共用预览额度。
`max_output_bytes` 只缩小本次预览，通常可省略。重复警告会在预览中折叠，原日志保持不变。

每个流的 `bytes` 表示收到的字节数，`saved_bytes` 表示保留的字节数。`preview_bytes`、
`omitted_bytes`、`lost_bytes` 分别表示预览长度、已保存但省略的字节数、未能保留的字节数。
有剩余内容时按 `read_more` 提示将 `path` 和 `next_offset` 传给 `read`。
例如 stdout 共 200000 字节，预览前 1024 字节，其余部分可用
`{"path":"@results/process/<id>/stdout.log","offset":1024}` 继续读取。
折叠警告或转换编码后需从原始文件开头读取，`next_offset` 会返回 0。

`preview_omitted` 表示预览有所省略。`output_complete` 表示收到的两个流是否均已完整保留。
保存异常会返回 `output_error`，命令的退出状态仍由执行结果决定。
直接调用 `grep`、`rg`、`diff`、`git grep` 及带 `--exit-code`、`--quiet` 或 `--no-index`
的 `git diff` 时，退出码 1 可以表示未匹配或存在差异。`git diff --check` 和 shell 脚本
沿用一般规则。显式提供的 `exec.expected_exit_codes` 优先，真实退出码始终保留。

可选 `stdout_path`、`stderr_path` 指定保存位置，相对路径以命令的 `cwd` 为基准。
它们必须是尚不存在的文件；不覆盖、不追加已有文件，并在启动命令前检查。
使用 `merge_stderr: true` 可将两个流合并到 stdout，此时不能再指定 `stderr_path`。
路径仍遵守当前 Agent 的访问范围及写入批准规则。

在设置的「命令输出」中可以调整以下 `agent` 选项。

| 选项 | 默认值 | 含义 |
| --- | --- | --- |
| `process_preview_kib` | 32 | 单次预览上限，1–64 KiB |
| `process_turn_kib` | 128 | 一轮工具调用共享的预览额度，至少等于单次预览，最大 1024 KiB |
| `process_capture_mib` | 64 | 单次 stdout 和 stderr 共用的保存额度，1–1024 MiB |
| `process_store_mib` | 1024 | 每个进程日志目录的容量，至少等于单次保存额度，最大 16384 MiB |
| `process_retention_days` | 7 | 自动日志保留期，1–365 天 |
| `process_auto_save` | true | 前台命令自动保存长输出。关闭后超出预览的部分可能丢失 |
| `process_fold_warnings` | true | 折叠预览中连续重复的警告 |

同批调用均分预览额度。较小的模型窗口会进一步缩短预览，日志保存额度独立计算。
日志额度被占用时，前台命令会尝试保留内存预览。达到保存上限或磁盘写入失败后仍继续
排空子进程的管道。先检查退出状态和已保存内容，
避免重复执行有副作用的命令。

## 状态与生命周期

后台任务始终创建日志。`status(task_id)` 默认只返回任务状态、退出结果及文件位置。
进程结束后可指定 `include_preview: true` 获取预览，受启动时额度及当前批次额度约束。
`wait(task_ids, ...)` 等待结束并返回相同的状态资料，不再收割进程输出。
`stdin` 继续负责输入及关闭标准输入；`stop` 负责停止任务，默认保留状态收据和日志。
SubAgent 的状态与最终报告仍通过 `status/wait` 获取，大报告同样可以返回文件位置。
原有子任务报告保留预算若导致截断，会另外标记 `result_truncated` 和 `result_offset`，
说明保留范围，不把截断后的报告冒充完整结果。

后台进程退出并排空管道后，宿主自动释放进程句柄、读取线程和外部工具使用租约；
即使模型从未调用 `status/wait` 也会释放。应用关闭时会停止其拥有的后台进程并等待
读取结束。任务收据与日志的生命周期分开，释放收据不会删除日志。

每个 `artifacts/process/` 目录的默认预算为 1 GiB，各会话分开计算。
活跃任务预留其输出上限并持有生存锁，回收器跳过它们。
新日志预留空间时及应用运行期间的定期维护都会回收已过期的日志，超出容量时优先回收最旧的已完成日志。
服务启动约 30 秒后开始检查主目录和各会话目录，每批最多遍历 8 个项目或会话目录项，
约一秒后继续下一批，整轮结束后约 30 分钟再检查。闲置会话也参与回收。
显式输出文件不参与回收，
由调用者负责保管。日志是临时结果，不保证永久存档或断电时的持久化。

## 工具短名

| 原名称 | 新名称 |
| --- | --- |
| `poll` / `task_status` | `status` |
| `ask_user` | `ask` |
| `web_search` | `search` |
| `web_open` | `open` |
| `web_find` | `find` |
| `tool_search` | `tools` |
| `tool_load` | `load` |
| `mcp_read` | `fetch` |

新目录、提示词和调用使用短名。旧名称仅作为导入/执行别名保留，避免恢复已有会话或
读取原有 Agent 配置时失效；不重复向模型暴露两套工具。配置项 `agent.web_search`
仍表示联网搜索开关，它不是工具名。

## Application SDK

`process.run` 使用相同存储和路径规则，增加 `stdout_path`、`stderr_path`、
`max_output_bytes`、`max_capture_bytes`、`merge_stderr`。`max_output_bytes` 仅限制预览。
需要限制实际保存量时使用 `max_capture_bytes`，不得超过配置的单次保存额度。
短输出保留 `text/base64` 兼容字段。大输出返回
文件位置，不将整个文件再编码到 JSON。`stream: true` 继续发送进程输出事件。
`truncated` 表示实际保留不完整，预览省略本身不算截断。

非零退出仍是带 `exit_code` 的正常 SDK 结果。超时或取消返回对应错误，同时保留
结果对象及已收到的输出；HTTP SDK 调用可在错误的 `details.result` 中读取它。
