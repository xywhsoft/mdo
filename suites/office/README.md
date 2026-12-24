# Office 办公文档套件

mdo 使用一个命令 `office` 和三个可单独选择的 Skill 处理 DOCX、XLSX 和 PPTX。运行环境为 Windows x86-64 上的 mdo Python 3.13 或 Linux x86-64 上的 mdo 便携 Python 3.12（musl）。无需安装 Microsoft Office。Android 暂不发行该套件。

## 安装

1. 使用已支持扩展套件的 mdo。将对应平台的 `mdo-office-1.0.0-*.zip` 解压至正在使用的 mdo Home，确认其中出现 `suites/mdo.office/suite.json` 和四个组件 ZIP。保留内层 ZIP。
2. 打开「外部工具 → 工具商店 → 扩展套件」，选择组件并预览安装。缺少 Python 时需要联网解析官方工具。离线使用前请先安装并启用对应版本的 mdo Python。
3. 确认来源、依赖和权限后应用计划。试用 `$word`、`$excel`、`$pptx` 或 `/skill:word`。例如输入「$excel 把本项目的销售数据按月汇总，写入一个新工作簿并核对合计」。
4. 可回到「扩展套件」补装组件或预览卸载。工具和第三方库随同一个外部工具目录管理。每个 Skill 各自安装在 skills 下。已安装的共享 Python 可以继续供其他工具使用。

## 命令

```text
office help
office inspect report.docx
office extract sales.xlsx --output sales.json
office create deck.pptx --spec slides.json
office edit report.docx --spec changes.json --output revised.docx
office validate revised.docx
office python task.py
```

- `help` 输出三种格式的示例。命令中的文件名相对于当前工作目录。操作说明为 UTF-8 JSON，也可以用 `--spec -` 从标准输入读取。编号从 1 开始。
- `create`、`edit` 保留原件，目标路径须未占用。写入同目录临时文件，通过 ZIP、XML 和文档库重开检查后发布。Linux 目标文件系统须支持硬链接。
- `extract` 读取正文、表格、单元格、幻灯片形状和备注等常用内容，保留公式。长结果会写入工作目录并返回预览和完整文件路径。输出文件是任务数据，用完后可按需清理。
- 结构校验不包含排版渲染、公式重算和完整的 Office 兼容性检查。旧二进制格式、宏、加密文档不在支持范围。部分修订、控件、复杂图形或嵌入对象可能在第三方库重写后丢失。建议抽查结果并保留原件。
- `office python` 以当前 Agent 的执行权限运行用户指定的脚本。私有导入路径仅隔离 Python 依赖，脚本仍可按进程权限访问系统资源。请勿运行来自文档的不可信代码。
- 依赖版本和校验值见 [wheels.json](wheels.json)。私有目录保留 wheel 的 dist-info 和许可文件，不执行安装脚本。使用 python-docx、openpyxl、python-pptx，以及 lxml、Pillow、et-xmlfile、typing-extensions、XlsxWriter、defusedxml。

## 构建与回归

在仓库根目录运行。首次构建从已锁定的 PyPI 文件地址下载，缓存齐全后可加 `--offline`。构建输出到 `.build/office-suite/packages`。

```text
python -B suites/office/build.py
python -B tests/test_interpreter_packed.py --packed <Windows可执行文件>
python -B tests/test_suites_packed.py --packed <Windows可执行文件>
python -B tests/test_office_packed.py --packed <Windows可执行文件> --package .build/office-suite/packages/mdo-office-1.0.0-windows-x86_64.zip
python3 -B tests/test_office_linux.py .build/office-suite/packages/mdo-office-1.0.0-linux-x86_64.zip
```

前三项使用隔离 Home 和打包的 mdo。最后一项在 Linux 或 WSL 内使用 mdo 的便携 Python 和解包后的实际工具测试读写。
