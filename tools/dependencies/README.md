# Locked xs host source

## 长会话压缩，2026-12-24

`xwork-mcp.patch` 中的 xllm-session 在一次候选位置扫描中按轮次和工具调用 ID 建立配对索引。
调用与结果之间的区间不能切分，尚未返回结果的调用必须保留在尾部。索引只在本次扫描内有效，
避免跨会话变更复用旧指针。缩小摘要预算时，同一轮候选检查不再逐条重新遍历全部历史。
快照版本保持不变。更新此补丁需要重新编译宿主。

用 `python tests/test_context_usage_runtime.py --host .build/host/xs.exe` 验证长历史压缩。
用例包含 1,024 轮跨轮复用 ID 的并行工具调用，结果倒序返回，摘要预算要求再次缩小前缀。

## 当前紧凑宿主，2026-12-20

`deps.lock` 的 `xserver.upstream_commit` 指向 XS 主线
`21918199b9e91d45cd99ff43abd41f1bbb269e4a`。`xserver.commit` 是直接基于该提交
生成的产品适配快照 `5a9b9df7`，对应 `xs-compact-20261220.bundle` 中的固定标签
`mdo-xs-compact-20261220`。首次构建需要相邻的 xserver 仓库包含上述主线提交。
无需导入 12 月 15 日的旧快照，也无需切换 xserver 工作分支。

- XRT 2.1.0 的实现、声明和 XRUDP 均来自 `a0423366`。xllm、xllm-session 和
  xwork 继续按 `deps.lock.libraries` 单独锁定。宿主、构建时符号探测和 TCC
  使用相同的内存调试开关。
- 保留 XRTPACK 和 Application/SDK 双 VFS。重载时由快照持有脚本字节，
  编译器借用只读视图。Windows 窗口跨服务换代时持有独立的服务名称。
  Android 由应用管理嵌入式宿主的生命周期，不使用桌面守护进程共享内存。
- 在 mdo 根目录执行 `python tools/build_mdo.py --edition gui`，校验
  `.build/host/` 下的构建回执后，将 `xs.exe` 和 `xsw.exe` 一起复制到项目根目录。
  `xs.exe --version` 显示产品适配快照的提交号。通用 XS 与产品宿主的版本文本
  均可能为 `1.0.0`，核对时以提交号为准。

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
