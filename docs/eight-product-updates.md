# 八种发行版的下载与更新

## 2026-10-21：mdo 0.2.1 已发布

八种正式产物已同步官网与自动更新，Build ID 为 30000110–30000117。修复网页超时误终止会话，权限切换立即生效，Android 增加系统分享到会话草稿；Android 沿用正式签名，工具包修订 3，源码下载保持撤下。见 [0.2.1 发布记录](build-records/2026-10-21-0.2.1-public-release.md)。

## 2026-10-20：mdo 0.2.0 已发布

八种正式产物已更新官网与自动更新，Build ID 为 30000102–30000109；Android 沿用原正式签名，工具包修订 3，源码下载保持撤下。发布内容、验证结果、网络限制和备份位置见 [0.2.0 发布记录](build-records/2026-10-20-0.2.0-public-release.md)。


2026-10-16（0.1.1）：八个产物更新为 30000091–30000098，官网及更新通道同步发布；
修复上下文统计、重启后用量基准和压缩判断，配套网关正文上限提升至 32 MiB。
Android 沿用正式签名，保留大文件安装修复；工具包修订 3，源码下载继续撤下。
详见[验证与发布记录](build-records/2026-10-16-request-size-and-context-audit.md)。

2026-10-13（0.1.1）：桌面/服务版 30000081–86；安卓安装大小限制修复后，
轻量版更新为 30000089，完整版为 30000090。旧安卓首次请从官网覆盖安装，
或先在应用内更新轻量版再切回完整版；详见[修复记录](build-records/2026-10-13-android-update-installer.md)。
2026-10-11（0.1.0 正式版）：八个产物全部重新打包发布为 30000073–80；Android 改用正式签名并完成真机验收（全新安装、同签名 lite→full 升级保留数据、重启保留设置与会话），工具包修订 3。
2026-10-09：官网直接提供八个单文件产物；网站统一 `mdo` 插件的“应用发布”
页面独立维护八条通道。检查更新不需要会员登录。

| 发行版 | platform | edition | 当前编号 |
| --- | --- | --- | --- |
| Windows 桌面 | windows-x86_64 | desktop | 30000110 |
| Windows 服务 | windows-x86_64 | server | 30000111 |
| Linux glibc 桌面 | linux-x86_64-glibc | desktop | 30000112 |
| Linux glibc 服务 | linux-x86_64-glibc | server | 30000113 |
| Linux musl 桌面 | linux-x86_64-musl | desktop | 30000114 |
| Linux musl 服务 | linux-x86_64-musl | server | 30000115 |
| Android 精简 | android-arm64-v8a | lite | 30000116 |
| Android 完整 | android-arm64-v8a | full | 30000117 |

接口：`GET https://ai.xywhsoft.com/update/version?platform=…&edition=…&build_id=…`。
服务器只返回匹配平台与发行版的包。旧 Windows 客户端省略 edition 时仍选择桌面版；
Windows 服务版必须携带完整平台、发行版和编号，拒绝桌面版及缺少发行版的响应。
glibc、musl 和桌面/服务版不会互相升级。Android 用户可在现有更新界面选择精简/完整。

`app/release.json` 中八个编号必须唯一。任何已发布编号与 hash 不可复用；新编号
高于服务器的 `last_build_id`。2026-10-09 一轮：Windows 服务版增加更新能力，单独重新打包为 30000054，其余七个包保留前一轮验证的原始字节；2026-10-11 一轮：0.1.0 正式版八个包全部重新打包为 30000073–80；上表反映最新线上通道。根目录 `mdo-builds.json` 记录实际
文件大小和 SHA-256，不能用源代码当前状态推断旧包的内容。

## 安装行为

默认启动和每十分钟检查，提示后由用户执行下载、安装；本次发布均非强制更新。
安装时暂停接收新任务，保存正在运行的会话恢复状态，并请求在途任务安全停止。
可恢复的普通会话、队列和 Goal 在新版启动后自动续接。如果安装取消或失败，仍在运行的版本也会尝试续接。
独立进程和缺少会话检查点的计划任务只记录中断，避免自动重复执行。界面和服务版均使用网页的更新入口。

Windows 服务版的普通命令行进程：保存完整原始启动参数，包括 `--port` 和 `--home`，
旧进程优雅停止后在同一目录原子替换 EXE，再隐藏控制台重新启动。安装失败保留错误
记录，已替换时恢复旧 EXE。备份和下载缓存位于 Home 的 `data/update/`。

注册为 Windows 服务：安装器按当前进程 ID、创建时间、可执行路径和 SCM 注册路径
识别当前唯一的独立进程服务。在退出前验证重新启动该服务的权限；退出后通过 SCM
启动，保留服务账号、注册参数、启动类型和恢复策略。专用服务账号必须有本服务的
`SERVICE_START | SERVICE_QUERY_STATUS` 权限，以及程序目录/Home 的写权限。
[Windows 服务权限说明](https://learn.microsoft.com/en-us/windows/win32/services/service-security-and-access-rights)。
共享进程服务或权限不足时拒绝安装，不停止当前程序。

Linux 保留现有同目录原子替换和 exec 重启流程；systemd 管理的服务保留 PID 与参数。
运行账号需要程序目录写权限。Android 经系统安装器确认，保持原包名和签名。

## 发布流程和验证

1. 将八个已验证文件放在仓库根目录，更新 `app/release.json` 与 `mdo-builds.json`。
2. 运行 `python tools/prepare_release.py --update-signing-key <PEM> --android-build-tools <目录>`，核对文件记录、EXE/ELF 结构、内置编号和发行版以及 APK 正式签名，在 `.build/releases/` 暂存清单和文件。
3. 更新官网下载页面的三种语言与 `site-facts.json`，下载入口在 JS 未运行时也可见。
4. 在网站现有 `mdo` 插件发布八条记录，保留通知和工具包；按 hash 保存不可变对象。
5. 分别验证八条公开更新接口、实际下载 hash 和官网三种语言。

### 桌面更新签名

构建 Windows 和 Linux 六个产物前，将同一个 32 字节 Ed25519 公钥的十六进制值放入构建环境变量 `MDO_UPDATE_PUBLIC_KEY`。可在离线签名机上用以下命令导出公钥。签名机需安装 Python 的 `cryptography` 包。若 PEM 加密，通过该进程的 `MDO_UPDATE_SIGNING_PASSWORD` 提供解锁口令。

```sh
python tools/prepare_release.py --update-signing-key <private-key.pem> --print-update-public-key
```

发布服务验证八种产物的清单签名，桌面客户端也使用内置公钥验签。签名覆盖平台、发行版、构建号、版本码、文件摘要、文件大小、强更状态和说明。发布服务使用相同的 `MDO_UPDATE_PUBLIC_KEY` 或插件配置的 `update_public_key`。在管理页上传安装包后导入暂存的 `manifest.json`。调整强更状态或说明后，重新签名并导入。1.0 发布时会把更早版本移出更新目录，保留各产品的 0.9.9 兼容包和后台历史。

暂存正式发布时使用 `--android-build-tools` 指定 Android Build Tools，Windows 通过 WSL 调用时同时传入 `--android-wsl-user`。脚本会读取实际 APK 的签名证书、包名和安装编号。用 `--products-dir`、`--record`、`--output` 和 `--packer` 可对独立目录的候选执行检查。开发暂存使用 `--unsigned-development`，输出标记为 `development-only`。

有限功能测试：`tests/test_update_installer.py` 检查替换、回滚、身份与 hash 拒绝，
`tests/test_windows_server_update.py` 使用真实打包程序检查网页下载/安装/重启、
桌面版拒绝及端口/Home 保留；home 仓库 `tests/test_mdo_linux_delivery.py` 实际上传
八个文件，验证独立通道、非法组合和编号冲突。无压力或高负载测试。

早期非管理员检查中，SCM 注册服务的安装重启未做实机测试；普通 Windows 服务版的网页
更新已实测。Android 于 2026-10-11 一轮完成正式签名真机验收（lite 全新安装、lite→full 同签名升级、重启保留设置与会话）；Linux 沿用构建与打包验证，SCM 服务安装重启仍未实机测试。

0.2.0 本轮已重新构建全部八个产物，完成四个 Linux 实际打包产物的隔离启动、默认工作区与重启持久化验证；Android 完成签名、安装器策略与包结构验证，未新增真机回归。Windows SCM 安装重启和 Linux 桌面窗口显示本轮未实机测试。
