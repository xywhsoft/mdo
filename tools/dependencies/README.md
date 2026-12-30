# mdo 的 XS 依赖基线

## 当前基线，2026-12-31

以 [deps.lock](../../deps.lock) 为准。构建工具校验 XRT 提交、XS 主线、
紧凑宿主、增量包及三库生产树。可在相邻 xserver 仓库运行
`git bundle verify <增量包绝对路径>` 核对构建机是否包含前置提交。

- XS 主线 `0617cbf9` 对应 XRT `6c39a9ab`，紧凑宿主为 `2ee3a45e7210`。
  增量包要求构建机包含 XS 提交 `9e670956` 和 `a3fd5d33`。合并后的源码树与 `818d1f19` 一致。
  xllm 标注未完成的工具调用，xwork 可按单次生成限制断流重试。
- XS 主线 `9e670956` 对应 XRT `ce05854a`，紧凑宿主为 `2105765ec6a4`。
  增量包要求 XS 主线 `a3fd5d33`。本次一并更新核心与声明头，核心的公开函数声明不变。
  已核对 Windows 平台补丁应用前后的头文件哈希。更新器仅复制与已审查锁值一致的核心头。
  默认前缀按保留成本选取切点，分段和摘要草稿重试共用请求限额。
  xwork 支持显式选择的响应头前断开恢复策略，普通请求的幂等规则不变。
  动态输出额度保留输入用量基准，跨压缩边界的读取引用从历史结果补全。
  xllm 标识尚未完成的流式草稿和带通用包装的临时错误。
  xwork 按每次生成统计连续重试，允许宿主在接收草稿超时时选择重新生成，保留取消和总期限限制。
  重载时，XS 先编译全部候选脚本，再创建服务实例并绑定端口。紧凑宿主在编译前
  为每个候选创建 Application VFS 快照，成功后移交给新实例，失败时由重载计划释放。
- XS 主线通过 `tools/sync_xrt.py` 接收模块化源码和 TCC 符号。紧凑宿主通过
  XRT 的 `tools/export_agent_libraries.py` 导出同一提交的三个库。
  应用 `xs-host.patch` 前后均检查生产源码哈希。该补丁仅用于平台、传输和宿主适配。
- 三库统一使用 4.0.0。xllm-session 使用 ABI 7、持久化格式 7，
  xwork 使用 ABI 25、事件格式 4。mdo 模块 ABI 为 2。必须一起重编宿主与依赖公开结构体的调用方。
  产品会话事件格式为 16，旧会话文件只在独立归档目录保留，不能交给新宿主写入。
- 紧凑宿主保留 XRTPACK、Application/SDK 双 VFS、原生 WebView 和 Android 嵌入模式。
  Windows 下用 `xs.exe --version` 核对提交号，通用 XS 和产品宿主都会显示 1.0.0。

[上下文整理的配置、接口与验证](../../docs/context-compaction.md)记录了通用摘要、Responses 原生检查点和可选后台整理的行为。

## 更新三个库

1. 在 XRT 修改规范源码、重新生成单头并运行对应模块和单头测试，提交版本。
2. 在 xserver 执行 `python tools/sync_xrt.py --source ../xrt --ref <XRT提交>` 和
   `python tools/sync_xrt.py --check`。验证导出和构建后提交同步结果。
3. 在 mdo 执行 `python tools/native/refresh_agent_sdk.py`。默认以原先锁定的 XS 主线
   为增量包前置提交，可用 `--bundle-base` 指定构建机都拥有的更早祖先。
   脚本校验两个仓库的版本、重新导出三个库并验证平台适配，再写入快照与依赖锁。
   核心头文件或无关 XS 模块变化时需先审查紧凑宿主的适配范围。
4. 分别执行 `python tools/build_mdo.py --edition gui` 和
   `python tools/build_mdo.py --edition server`。Windows GUI 构建的宿主和回执位于
   `.build/host/`，将验证过的 `xs.exe` 和 `xsw.exe` 一起复制到项目根目录。
   修改原生平台文件时使用 `tools/native/update_sdk_overlay.py`，不要复制或修补三个库的实现。
5. 用新宿主运行 `tests/test_compact_host_runtime.py`、`tests/test_context_usage_runtime.py`、
   `tests/test_io_reliability_runtime.py`、`tests/test_rudp_transport.py`、
   `tests/test_full_access_file_tools.py` 和 `tests/test_mcp_reliability_runtime.py`，
   参数为 `--host .build/host/xs.exe`。压缩用例覆盖 1,024 轮跨轮复用 ID 的并行调用、
   倒序结果和再次缩小摘要前缀。用 `tests/test_memory_read_recovery_packed.py --packed mdo-server.exe`
   验证打包后的记忆路径恢复。

## 历史版本，2026-12-15

该版本使用 `xs-stability-20261215.bundle`。增量包要求本机 xs 仓库已有
`3906503ae8229b841e51b8061b88fb7d7acb9350`。包内 `aaa014d9` 保存本次构建时
本机 xs 工作区尚未提交的稳定性修复，`a49be2f3` 是 mdo 的适配提交。
这两个提交仅用于固定源码，均未发布到 xs 上游。

- 沿用 `tools/host-profile.json` 中的 `mdo-compact`，由扩展依赖自动补齐
  xllm 与 xllm-session。保留 mdo 的 XRTPACK、应用与 SDK 双 VFS、TCC、
  原生窗口与浏览器接口。HTTP 收发、连接回收、重载和限额使用新版 xs 实现。
- XRT 2.0.0 和 XRUDP 同步到 `cfeac8be`。新版 XRUDP 改动了原生结构体布局，
  必须同时重编原生实现并嵌入配套头文件。构建时按 `lib/xrt_sources.lock.json`
  校验 XRUDP 源码、头文件和 TCC 导出。该清单记录上游快照，
  mdo 的 Agent 库仍使用 `deps.lock.libraries` 中的独立版本和生产树校验。
- `xwork-mcp.patch` 保留产品专用的进程树与 ConPTY、模型、工具、MCP、
  浏览器和平台适配。上游已包含的 TCP 就绪事件和系统证书兼容修复已从补丁移除。

## 上游维护约定

2026-11-09 的上下文修复继续保留原 native 核心，三套 Agent 库从 XRT 主线机械导出。
摘要材料保留结构化文字和附件引用；完整摘要请求检查输入预算，按安全的消息与工具对
边界缩小前缀。上游拒绝上下文或请求体后由 xwork 重建上下文；摘要再次被拒绝时按
实际被拒绝的输入缩减，重试次数遵守配置。Anthropic 输入统一包含缓存读写，并通过
profile 指纹使旧检查点中的低估锚点失效。新增预算 API 的 TCC 导入符号也随宿主更新。
应用、SDK 锁和实际成品的验证见 `docs/build-records/2026-11-09-context-compaction-recovery.json`。

2026-11-23 将 XRT `814c1c6d8f0fe37fd2e75486ce11820a87cb8ab9` 的上下文修复
回移到锁定宿主。预算、用量增长和请求都只使用最新的固定系统提示，旧提示版本仍可用于
回退。自动压缩没有安全前缀时，允许预算内的请求继续，并及时报告真正超限的输入。
原始长会话快照验证为 6,600 token，成功构建后续请求。Windows 打包回归覆盖了上下文
恢复、摘要缩减和重试，SDK 生产树校验覆盖回移后的两个库。

2026-11-24 从 XRT 主线 `d6c9ba6e` 回移 xwork 的同步委派恢复上限、重复文件观察
保护和增量会话保存。使用原有 xwork ABI。Windows 打包版通过进程中断后重放日志的
测试，已完成的文件写入只执行一次。

2026-12-10 从 XRT 主线 `1a65f01e` 回移本地快照加载修复。读取预算根据磁盘文件
实际大小计算，保留格式和校验和验证。打包版通过 64 MiB 以上的真实会话快照读取，
并将损坏快照报告为会话读取失败。

从 XRT 主线 `c65605d1` 回移快照加载性能修复。按历史轮次校验工具配对，
加载结束后再推导当前工具状态，复用现有快照格式与 SDK ABI。

- XRT 的通用改动优先直接提交 `master`。确实需要临时分支时，按小阶段验证并尽快
  合并回主线，不长期保留 mdo 专用分支。
- 先把产品所需行为和回归纳入 XRT 的规范源码，再同步宿主；不要用旧快照覆盖上游
  新实现，也不要以仅修改版本号或空合并代替实际接线。
- mdo 使用完整主线提交、源码哈希和实际宿主收据锁定依赖。更换核心时，实现头、
  声明头、native 宿主和 TCC SDK 必须同步，并验证进程、模型与会话恢复。
- 宿主快照使用固定标签和可验证 bundle，不新增维护分支。已有完整且验证通过的 SDK
  缓存直接复用，避免为每次构建再创建 checkout；全新构建仍可从 bundle 重建。

mdo 的 native overlay 另包含浏览器面板与窗口位置记忆。窗口状态文件由
`window.state_file` 按与 `profile_dir` 相同的 Home 选择规则解析，保存在 Home 的
`data/ui`，与浏览器缓存分开。原生头文件在 `tools/native/`；更新后执行
`python tools/native/update_browser_patch.py` 再构建宿主。构建盘空间不足时，
可将 `MDO_SDK_OVERLAY_CACHE` 指向另一个磁盘的 SDK 缓存目录；仍校验锁定提交和补丁摘要。

HarmonyOS 的系统 CA 导入修复通过 SDK overlay 回移到产品宿主，来源提交记录
在 `deps.lock.xrt.upstream_fixes`。此补丁只修改自动发现的 POSIX 哈希证书目录。
显式 CA 配置和 TLS 对端验证沿用原有规则。需要重新构建宿主。

The preceding lock used `xs-regex-acceptance.bundle` on `refs/heads/master`.
It retains XRT `3d55ec41` with the upstream DFA acceptance fix from
`xrt@a539c579` and records that backport in `deps.lock.xrt.upstream_fixes`.
The native host must be rebuilt: changing application sources alone does not
repair the regex engine. This fixes ordinary `grep` searches such as `match .*`
against `xrtahomatch Match;`, including retrying an interrupted persisted call.
No application/extension ABI or persistence schema is changed.

The preceding `xs-xrt-current.bundle` upgraded the product host while retaining the existing
product APIs and fixes from `4b0dddaa`. XRT is implemented exactly once; the
HTTP client compiles as native sources instead of embedding an old core.
Product Unix/monotonic microsecond records retain their meaning; native XRT
waits receive signed relative milliseconds. See
`docs/build-records/2026-10-18-xs-xrt-upgrade.md` for the migration and gates.

The preceding lock used `xs-context-governance.bundle`, extending the compatible
history described below. It preserves native process failure causes for
exec/spawn/stop (including system codes, without argv/environment or error Data),
and reports relevant bounded edit contexts and actual multiline match locations.
Exact matching, atomic batch writes, public ABI 8 and the locked xrt ABI are
unchanged. Rebuild native hosts to include these fixes.

Context governance now retains the last server input/output usage as a prefix
anchor and estimates the actual later messages, tool results and system prompt
changes. The checkpoint and journal preserve the anchor and its model identity;
reapplying the same model keeps it, and a different model or missing legacy
feedback falls back to the retained context estimate. Context events expose the
same statistics to the token meter. Structured text and image parts participate
in estimates. This compatibility extension preserves the public ABI and schema
4, with additive checkpoint fields and a usage journal record.

The continuation extension aligns UTF-8 cursors and separates invalid encoding
from binary data. Tool-local failures become failed results instead of aborting
the loop; cancellation, OOM, lost context and uncertain receipts retain their
fatal semantics. Successful repeated batches continue. All completed batch
results are saved before applying a consecutive failure guard. Unusable model
responses are rejected before ledger commit, and product recovery owns retries.

The memory-read extension distinguishes invalid path arguments, missing files,
filesystem permissions and mount/workspace boundary failures. Read diagnostics
include bounded escaped locators and the actually mounted memory index aliases.
Embedded NUL is rejected on every platform; Windows also rejects invalid file
name characters. Other platforms retain their legal file names, and the existing
workspace boundary remains the default. The new additive host opt-in allows
ordinary external file paths in full access; explicit mounts retain their own
boundaries. Subagents inherit the host-selected scope. The read handler verifies
unambiguous formatting/memory path recovery, declares the corrected resource to
permission callbacks, clamps page options and pages large text files. True
missing files and OS denial remain errors. The original tool-diagnostics bundle
remains available as historical source evidence; ABI 8 and the xrt lock are unchanged.

`xs-tool-image-text.bundle` carries the compatibility commits from
`bd7831704482cc7dd418260281a37c6bdb222b23` to the xs revision in `deps.lock`.
It contains the upstream xllm stream termination/output-limit fixes and xwork
draft restart markers, configured compaction summary formatting and accepted
task stop snapshots, preserving
mdo's currently locked xrt ABI. The compaction format fix is also committed in
the current xrt mainline and synced into current xs.

The task snapshot query is additive in the locked xwork API (ABI 7).
It captures the accepted stop flag with task metadata without changing the
public task-info layout. Current xs mainline uses a different xwork API; this
bundle keeps the compatible source reproducible until that migration.

It also includes the Linux desktop/server hosts, target-matched TCC CRT,
streamed tool-result file handling, the glibc 2.28 release build guard and
runtime selection of WebKitGTK 4.1 or 4.0 (>= 2.30). Linux release compilation
uses the isolated baseline described in `docs/linux.md`.

The bundle is source history, not an executable. Its exact SHA-256, branch ref
and destination commit are locked. When a normal xs clone has the base but is
on another revision, `build_mdo.py` imports the bundle and creates a detached
checkout under `.build/locked-xs`. The caller's branch and local files stay in
place. Explicit `--xserver` paths still require the exact locked revision.

The current product source bundle continues to pin the compatible native host
while its agent libraries track the consolidated XRT source. Another machine
can reproduce the build without the historical mdo branch names. Moving the
whole native host to regular XS mainline remains a separate core/SDK migration.

The locked fetch request also supports a v3 final-response-header callback.
The response layout is unchanged; genuine v1/v2 request prefixes remain valid.
The callback exposes borrowed views only after a complete fetch, preserving
Retry-After without making xhttp response types part of the SDK contract.
Premature response EOF has a distinct SDK error code, so mdo can recover safe
page reads without retrying malformed HTTP or replaying billed search POSTs.

The xllm snapshot also backports `xrt@7449e55e`: string assistant history in
Responses uses EasyInputMessage without an explicit message discriminator.
Strict servers otherwise parse it as an output message and reject follow-ups
with HTTP 400. Structured content and function call/output pairing are retained;
existing session snapshots need no migration.

The Android shell now defers saved-page navigation until the host is ready.
When the host port changes, the last local path/query/fragment follows the new
origin, retaining the selected conversation. An unchanged live origin can
restore WebView history. Lost-renderer callbacks wait for Activity recreation.
The source bundle includes the route resolver's JVM checks and compilation
test; actual WebView input and lifecycle verification still require a device.

The locked xwork command tools also preserve empty `argv` entries after the
program name, including `ssh-keygen -N ""`. Approval and command parsing reject
an empty program or embedded NUL. Descriptor failures retain their diagnostic
through batch execution instead of being reported as approval denials; actual
permission refusals retain their existing behavior. Empty arguments are shown
as `""` in command previews. This compatibility fix keeps ABI 8 unchanged and
requires rebuilding the Windows and Android native hosts.

The session library also retains the tool result's text/path as a text part
alongside image bytes (upstream `xrt@54676d1d`). This fixes the loss of text
when a message switches from plain content to structured parts. The session
schema and public ABI are unchanged; rebuild native hosts to use the fix.

The Android window shell now accepts document-picker `ClipData` as well as a
single URI. It keeps selection order, removes duplicates, honors single-input
mode and completes canceled selections once. Returned URIs must use the granted
`content` provider scheme; private `file` paths and other URL schemes are not
passed to WebView. Bounded JVM cases and the full Android shell compile are in
`tools/test_android_file_chooser.py`; actual ARM64 picker/send evidence is in
`tests/acceptance/android-file-chooser` in mdo. This changes Java only, not the
native ABI. Repackage Android to include it.

The compatible xwork source bundle also provides a retained `xwork_file_scope`.
Hosts attach it before executor binding and can change its external-path policy
atomically during execution. Existing and future child agents retain the same
scope; mounted aliases remain confined and read-only effect ceilings still apply.
mdo pairs this scope with its synchronized approval state, so a live permission
change updates both approval and native-path access without restarting an Agent.
The additional opaque APIs leave ABI 8 and persisted session schemas unchanged.
