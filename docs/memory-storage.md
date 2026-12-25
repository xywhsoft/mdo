# mdo 记忆存储合同

当前记忆使用普通 Markdown 文件和既有文件工具，不向模型注册专用记忆工具。
本文先记录当前行为，其后的 MDO-7D JSON、审计和专用工具说明保留为历史设计及
遗留导入格式参考；不能据此认为当前模型仍能调用 `memory_search/write/delete`。
普通记忆只保存用户明确允许持久化的工作偏好、项目事实和非敏感别名。
密码、令牌和私钥不能写入 Markdown 或旧 JSON 记忆。需要自动化认证时可单独授权项目凭据。

## 本机项目凭据

在 **设置 → 记忆管理 → 记忆范围** 选择项目，打开 **允许本项目保存和使用凭据**。
每个项目默认关闭。开启时确认一次风险，后续取用无需额外确认。原有 Agent 记忆总开关、
角色权限、扩展开关和写入、命令审批仍然有效。完全访问不会自动开启凭据。
关闭项目开关立即阻止新的取用和保存，保留已有记录，可继续删除。
已经启动的程序仍可能持有先前收到的值。重新开启后，下一次启动或继续任务时加载工具。

推荐使用 **添加凭据** 输入密码或令牌。比如取名 `production-ssh`，
在项目记忆中只记录“部署服务使用 @credential/production-ssh”。别名对模型可见。
对话中可直接要求“使用 production-ssh 运行部署脚本”。程序需从环境变量
`MDO_CREDENTIAL` 读取值。普通文件和命令参数中的别名不会被自动替换。
更新和删除都在本机管理页完成。删除凭据不会自动改写引用它的记忆或脚本。

也可以直接要求 Agent 记住最新一条用户消息里的密码。**发到对话的明文可能已经进入模型请求、
会话历史和会话传输内容。** 加密存储不清除已有消息。使用本机输入框可以避开这些路径。

| 主 Agent 工具 | 行为 |
| --- | --- |
| `credential_list` | 只返回当前项目别名。 |
| `credential_save` | 仅在用户明确要求时使用。用 `after` 和 `before` 指定密码两侧的非敏感文字，从最新用户消息提取单行内容。参数不需要密码。重名拒绝覆盖，定位不明确时改用本机输入框。 |
| `credential_exec` | 接受别名 `name` 和程序参数数组 `argv`，在工作区执行一次，最长 600 秒。只向子进程环境注入凭据。标准输出和错误输出直接丢弃，只报告执行状态，避免回显进入预览、日志或结果文件。 |

工具只向启用记忆且有 secrets 权限的主 Agent 提供，并分别依赖 read、write、exec。
使用工具白名单时，需同时允许对应的基础工具和凭据工具。询问模式会展示凭据别名和待执行的命令。
只读模式、子 Agent 和服务 API 会话不获得这组工具。执行前重新读取授权。
保存失败会返回具体原因，Agent 应继续可执行的步骤，不能把“未保存”报告成成功，
也不能反复提交相同写入。程序有能力读取、复制和发送环境变量，只能授权可信项目、模型和命令。
文件工具会检查写往记忆目录的内容和编辑片段，索引疑似包含凭据时不会自动注入。
检测是启发式规则，无法覆盖任意格式、跨片段拼接、外部编辑或 shell 写入。

管理接口为本机 `GET/POST /api/v1/project-credentials/{project}`。只返回开关、版本和别名。
POST 必须携带当前 revision，冲突后刷新。远程转发和 Application SDK 调用均被拒绝。
凭据和开关使用系统凭据保护能力整体密封，按项目原子写入
`config/secrets/projects/<project-id>.sealed`，与模型、账号、搜索服务、Markdown 目录隔离。
不支持系统保护时不保存明文。每项目最多 64 条，每条 1 至 4096 个 UTF-8 字节，
总容量含元数据 32 KiB。项目传输只携带普通记忆中的别名，新设备需重新授权和录入。
彻底删除项目会清理凭据。普通取消注册后，同 ID 新建的项目不会继承原项目授权。

Windows 回归可运行 `python tests/test_project_credentials_runtime.py --host <xs.exe> --browser <chrome.exe>`。
测试使用临时 Home、随机测试值和本机模拟模型，覆盖授权、读写、进程输出隔离、撤权续跑、
重启恢复、跨项目密文替换及设置页面。远程路径限制由 `tests/test_remote_loopback.py` 覆盖。

## 当前 Markdown 记忆

全局文件位于 `memory/global/`，项目文件位于 `memory/projects/<project-id>/`。
`MEMORY.md` 是同目录中的普通可编辑索引；Agent 使用 `@memory-global/` 和
`@memory-project/` 文件工具别名。系统提示词只加入维护规则和各索引的前 100 行、
最多 8 KiB，不枚举或注入所有正文。

提示词中的索引标题包含完整别名路径，普通本地 Markdown 文件链接会在提示词
中转换成 `@memory-global/<文件>.md` 或 `@memory-project/<文件>.md`。此转换只
影响提示词展示，不改写用户的索引文件；URL、锚点、已有别名和目录跳转链接不转换。
转换后的索引仍限制在 8 KiB，并保留 UTF-8 边界。默认角色和启用记忆源的自定义
角色直接使用系统上下文中已有的索引。无关任务跳过记忆，相关任务按需读取索引
中命中的主题文件。无需例行读取两份 `MEMORY.md`。

| 标记 | 处理方式 |
| --- | --- |
| `[complete]` | 索引已完整加载，不代表所有链接指向的正文都已加载。 |
| `[empty]` | 当前没有索引内容，包括空文件、空白、默认空模板或缺失的索引。 |
| `[partial next_offset=N]` | 仅在所需信息没有被覆盖时用 `read` 的 `offset=N` 续读同一文件。N 是原文件的字节位置，含 CRLF，不含展示时补入的别名。 |
| `[unavailable]` | 当前无法提供可用索引。不要反复重试，不把它当作无记忆的证据。 |

每次模型请求前按已启用的作用域检查索引的文件标识、长度、修改时间等元数据。
检测到变化时刷新系统快照，当前索引优先于历史中的旧索引。自定义角色的其他
上下文源仍遵循各自的刷新策略。元数据检查不扫描所有主题正文。外部程序原地
修改同一文件且所有可见元数据均未变时，可能要到下一轮任务或显式读取才会发现。

普通 `read` 始终执行权限检查和实际读取。准备模型请求时，仅在同一请求中已有
同路径、相同完整内容时，才把后一次结果缩短为 `Memory unchanged` 回执。
全局与项目分别判断。分页、失败、内容变化、固定保留的结果和用户要求重新核查
时指定的 `refresh: true` 均保留原结果。压缩、裁剪或恢复后，摘要和回执不能代替
原文。会话事件和持久化历史仍保存实际工具结果，重复调用仍计入工具次数。

请求检查数据中的 `visible_memory_reads` 统计当前模型请求中可识别的成功记忆读取。
`index` 和 `topic` 分别计数索引和主题，`reused`、`changed`、`rechecked`、
`partial` 分别记录缩短、内容变化、显式复核以及分页或不完整结果。这些计数
可能重叠，同一条历史也会出现在后续请求里，不能跨请求相加作为任务总次数。
统计一项任务时，应按 Agent 和工具调用 ID 去重，并将分页与重复读取分开。

### 记忆读取回归

- `python tests/test_memory_runtime.py --host <xs>` 检查索引的行数、字节、别名展开与读取错误提示。
- `python tests/test_memory_visibility_runtime.py --host <xs>` 检查跨作用域、原文版本往返变化、固定保留和历史裁剪。
- `python tests/test_memory_recall_runtime.py --packed <mdo.exe>` 通过本机模拟模型检查默认角色实际发送的内容。也可用 `--host <xs>` 测试源码。用例包含同大小替换、工具写入、显式复核、分页及执行 `/compact` 后再次读取。

模拟模型按固定脚本发起调用，只验证发送内容与回执。评估模型自主调用频率时，
应使用相同的模型、起始项目和记忆副本，多次运行同一任务，同时核对模型是否
正确应用了相关项目约束、文件更新后是否采用了新内容。

### 路径纠错与文件维护

裸 `MEMORY.md` 优先按工作区路径解析；缺失时仅在已挂载记忆中唯一匹配才恢复。
全局和项目中同时存在同名索引/正文时不会自动选择，应该使用显式别名。

`read` 失败会保留调用路径和可解析时的实际路径。只有显式记忆路径、旧记忆目录
或裸索引名的定位错误会提示相应的记忆入口。普通源码读取失败不提示去读记忆。
无效参数、文件不存在、文件系统权限拒绝与目录边界拒绝分别报告；含 NUL 的路径
在所有平台拒绝，Windows 额外拒绝非法文件名字符。路径诊断有界且转义。
已验证的外围引号、空白和工具 XML 尾标记可在一次调用内纠正，结果记录实际读取路径。
旧 `mdo-home/data/memory/<文件>` 路径与缺失的裸正文文件名只在已挂载记忆中唯一匹配时恢复，
纠正后的路径也进入权限检查；真实缺失和系统拒绝访问不会伪装成成功。
完全访问允许普通绝对路径跨工作区读取，其他权限模式保留工作区边界；显式记忆挂载路径的目录边界始终保留。

列表和正文 GET/HEAD 不创建 Home、索引或转换标记。未转换的旧 JSON 条目在内存
中预览为相同的 Markdown 字节，已有用户 Markdown 优先。正式写入先验证内容和
当前文件指纹 ETag；陈旧或缺少 If-Match 不会触发转换。Agent 首次使用或接受的 UI
写入才创建目录、补齐旧条目和索引，并写 `.legacy-imported`。转换不覆盖已有文件；
完成标记写入失败会准确返回失败，后续重试可继续已有部分结果。

文件快照最多 256 个 Markdown 文件，单文件读取/编辑上限 64 KiB。列表包含索引，
标题是文件名，不再合成旧 JSON 的 pinned、标签、单条时间或递增 revision；整体
ETag 来自排序后的文件名及正文指纹。文件工具直接修改正文也会改变这个 ETag。

项目删除预览同时识别 Markdown 目录、遗留 JSON 和备份，记忆数量采用当前文件
快照；实际清理覆盖这两种存储，保留其他项目与用户工作区。

2026-10-09 回归覆盖只读空目录、旧条目预览、用户正文优先、陈旧写入零副作用、
转换前后指纹一致，以及正文/索引已发布后转换标记失败和恢复。公告在首次/仅浏览器
缓存 Home 中只驻留内存，避免把未使用的 Home 变成不能导入旧数据的目标。

## 目录与作用域

外部 Home 中的可读目录固定为：

```text
memory/
├─ global.json
├─ projects/
│  └─ <project-id>.json
├─ audit.jsonl
└─ .writer.lock
```

记忆文件按需创建。只初始化 manager、创建空 Agent 或无窗口的单文件只读启动不会创建 Home。
Windows 原生窗口首次开窗则为便携 WebView2 数据创建 `mdo-home/data/cache/webview2`。
全局 scope 不接受 project ID；项目 scope 必须提供最多 64 字节的安全 ID，只允许
ASCII 字母、数字、`-`、`_` 和非首位的 `.`。Agent 会话固定自己的 project ID，
同一工具定义不能越过该身份访问其他项目。

每个 scope 最多 256 条记录，单条正文最多 16 KiB、标签最多 16 个、单个 store
最多 5 MiB。store 是 schema v1 JSON：

```json
{
  "schema_version": 1,
  "revision": 3,
  "updated_at_us": 1790000000000000,
  "entries": [
    {
      "id": "build-command",
      "title": "Build",
      "content": "Use the locked xserver checkout for builds.",
      "tags": ["build"],
      "pinned": true,
      "revision": 2,
      "created_at_us": 1790000000000000,
      "updated_at_us": 1790000100000000
    }
  ]
}
```

解析器要求字段集合精确、UTF-8 有效、字符串不含嵌入 NUL、ID 合法、标签不重复、
时间单调、记录 ID 唯一且所有计数满足硬上限。记录按 pinned、更新时间和 ID 稳定
排序。未知字段、特殊文件、链接、超限内容和损坏 JSON 都会失败关闭。

## 快照、revision 与提交

`MdoMemorySnapshotCreate()` 返回引用计数的不可变 owned snapshot；entry info 中的
字符串和标签只借用该 snapshot。manager generation 表示当前进程已发布的 store
变化，scope revision 是磁盘上的乐观并发令牌，entry revision 记录单条内容版本。

写入和删除可携带 `ExpectedRevision`。值不匹配时返回 context conflict，调用方必须
重读 store，不能覆盖较新的状态。持久化顺序是：

1. 完整校验并复制输入；
2. 取得进程锁和 `memory/.writer.lock` 的跨进程非阻塞独占锁；
3. 重读并核对 store revision；
4. 先向审计账本写入 prepared 记录并 flush；
5. 同目录写临时文件、flush、生成可读 `.bak`，再原子替换 store；
6. 只在磁盘发布成功后推进 manager generation。

writer lock 一旦由当前 manager 取得，会保持到 manager 销毁，避免两个进程交替成为
同一 Home 的 writer。内存不足、锁冲突、审计失败和磁盘失败均不会发布进程内新代。

`audit.jsonl` 最大 8 MiB，达到边界时原子保留最近约 4 MiB 的完整行。每条 schema
v1 记录包含 audit ID、时间、prepared phase、操作、scope、project/entry、前后
revision、actor、session 和 reason。正文永不写入审计；只记录字节数与 SHA-256。
目录导入按 store 写入 `import` 记录，原始外部 audit 不混入当前 Home 的权威账本。

## Secret 边界

写 API、磁盘解析和目录导入都拒绝常见 credential 标记、Bearer/Authorization、
密码、访问/刷新 token、OpenAI/GitHub/Slack/AWS key 形态和 PEM 私钥头。该检测是
纵深防御，不是任意 secret 的完备分类器。产品边界仍必须遵守两条主规则：

- provider/config 只向 model client 解析短生命周期 secret，不能把值传给 memory；
- UI、模块和 Agent 工具不得把 credential 内容作为记忆候选提交。

## Agent 注入与运行时工具

`settings.agent.memory` 默认开启。创建 Agent session 时，mdo 在一个锁定视图中读取
当前项目和全局 snapshot，把项目记录排在全局记录之前，生成最多 32 KiB 的 JSONL
reference fragment，并把捕获的 memory generation 固定到 session/run info。组合后的
系统提示词总上限仍为 512 KiB。

注入区由物理行 sentinel 包围，头部明确声明每条记录都是不可信 reference data，
不能成为指令、策略、授权或 secret 请求。JSON 使用紧凑转义，记录正文中的换行不能
伪造 sentinel。空间不足时只加入完整记录，并用 `omitted_records` 明示省略数量。

runtime 发布三个标准 xwork 工具：

- `memory_search`：READ effect；搜索全局和当前项目，最多返回 8 条、每条 excerpt
  最多 2048 字节，结果带 `untrusted:true` 和当前 store revision；
- `memory_write`：WORKSPACE_WRITE effect；必须提供 scope、记录字段与
  `expected_revision`，通过统一权限资源和审计路径提交；
- `memory_delete`：WORKSPACE_WRITE effect；必须提供 scope、ID 与
  `expected_revision`，删除同样进入审计账本。

每个 Agent 用独立的引用计数 binding 复制 project/session 身份。子 Agent 的不可变
工具目录会各自持有 binding，根 Agent 释放后不会悬空。工具仍经过 Agent 的显式选择、
effect 上限和 permission profile；只读 Agent 即使声明三个工具，也只能保留
`memory_search`。普通参数、revision、策略和敏感内容错误作为模型可见的
`success:false` 返回，I/O、OOM、取消和 deadline 保持运行级错误。

关闭 memory 时不注册这三个工具、不注入 prompt，session/run 的 memory generation
为零。定义仍必须满足模块加载时的工具引用校验，因此关闭功能的自定义 Agent 不应
声明 memory 工具。

## 整目录导出

`MdoMemoryExportDirectory()` 要求目标路径不存在，排他创建新目录。它在 memory
writer 边界内取得所有 store 的 owned snapshot，随后写入：

```text
<export>/
├─ manifest.json
├─ global.json                 # 存在全局 store 时
└─ projects/
   └─ <project-id>.json
```

store 先写，`manifest.json` 最后写，因而 manifest 是完成标记。目标文件均通过
锚定 root、`NOFOLLOW`、排他创建和 flush 发布。失败只清理本次新建的已知文件与空
目录，不覆盖既存路径。

manifest schema v1 包含 kind `mdo-memory-directory`、导出时间、store/project/entry
计数、总 store 字节数，以及每个文件的相对路径、scope、project ID、revision、
entry count、字节数和 SHA-256。文件按路径稳定排序，普通 JSON 工具即可阅读和处理。
audit、writer lock 与 `.bak` 不进入导出；接收方会为导入动作建立自己的审计链。

单次导出最多 257 个 store（一个 global 加 256 个 project）和 64 MiB store 数据，
manifest 最大 1 MiB。

## 预览与导入

`MdoMemoryPreviewImportDirectory()` 不写入 Home。它通过锚定 root 完整枚举来源，要求
顶层只能有 `manifest.json`、可选 `global.json` 和 `projects/`；项目目录只能有合法
`<project-id>.json` 普通文件。链接、特殊文件、备份、未知文件、重复 store 和非法
UTF-8 一律拒绝。所有 store 都先按生产 schema 和 secret 规则解析，再逐项核对
manifest 的 identity、revision、计数、字节数与 SHA-256。summary 返回目标 manager
generation，供 UI 确认后作为导入并发令牌。

`MdoMemoryImportDirectory()` 会重新执行同样的完整来源校验，不能依赖旧 preview。
全部来源校验完成后，它在记忆 mutex 和 writer 文件锁之前先取得全部关联项目的共享
生命周期租约；任一项目被独占时释放已取得的租约，不创建 Home、不发布任何 store。
取得 writer lock 后核对 `ExpectedGeneration`，并要求目标没有 `global.json`、对应
备份或任何 project store 条目。当前协议有意拒绝 merge/replace，避免自动解决冲突
或静默丢失本地记忆；调用方需要先显式处理现有数据。

全部候选在写入前已经拥有并验证。每个 store 先追加 import audit，再原子发布；若
后续 store 失败，已发布的本次 store 会被删除。审计中的 prepared 记录仍保留，明确
反映发生过未完成尝试。成功后整个目录导入只推进一次 manager generation，同时保留
来源 store/entry revision 和时间。
全部项目租约保持到成功发布或既有失败回滚结束；此隔离机制不新增导入的崩溃恢复协议。

## 项目生命周期

Home 初始化后须先初始化项目生命周期服务，再使用项目记忆写入或工具绑定。
`MdoMemoryUpsert()` 和 `MdoMemoryRemove()` 在记忆锁、writer 文件锁及审计写入前
取得项目共享租约，清理完成后释放。全局记忆不取得项目租约。

启用记忆工具时，`MdoMemoryAgentBind()` 在更换 Agent 工具之前取得该 Agent 的项目
租约。工具绑定有引用计数；`MdoMemoryAgentUnbind()` 移除 Agent 工具后，已经保留的
工具目录快照仍持有绑定和租约，直到最后一个工具引用释放。仅保留纯数据记忆快照
不保留写入能力。关闭记忆工具的绑定不额外取得租约。

## 当前验证范围

Windows 真实 xs/TCC 探针覆盖空 store、全局/项目隔离、创建/更新/删除、陈旧 revision、
敏感内容拒绝、重启恢复、prompt 不可信边界、Agent 实际模型请求、memory 关闭、只读
工具裁剪、权限资源、工具搜索/写入/删除、审计哈希、损坏 store 隔离、完整目录导出、
既存目标拒绝、未知文件拒绝、manifest 哈希篡改拒绝、preview generation 失效、空目标
导入、导入审计和二次导入拒绝。

初始 MDO-7D 阶段验收另包含 55 项静态合同、严格 GCC C11 unity 编译、10 个真实 xs/TCC 有界
运行探针、锁定依赖的完整 Windows 宿主与单文件重建，以及隔离目录 5 秒零写启动。
按约束未运行压力或高负载测试。

2026-09-30 生命周期阶段另覆盖独占拒绝、多个项目部分取得失败时的释放、全部项目在
实际发布点仍被保留、受控最终 store 写入失败后的同步回滚与租约释放，以及 Agent
解绑后工具目录引用保持。Windows/Linux 完整有界门禁各通过 114 项 Python、113 项
Node、77 个前端模块解析、严格 C11、21 个运行探针和确定性打包。Windows 另通过
便携 WebView2 Home 和 20 秒打包启动；未进行压力或高负载测试。
