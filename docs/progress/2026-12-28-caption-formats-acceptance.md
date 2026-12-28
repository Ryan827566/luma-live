# 通话与会议字幕导出独立验收

2026-12-28 17:38（UTC+8），英文 Win32 界面 **23/23 首轮通过**，耗时 9.28 秒，限时 110 秒。21 项输入的 SHA-256 在运行前后和复核时一致，与构建报告共有的 14 项也一致。

分别通过 `Try-Caption-Export.cmd` 和 `Try-Meeting-Captions.cmd` 启动离线示例。每次打开默认 WebVTT，勾选 SRT 后明文提示、扩展名和目标子目录正确，切换不改目录。Tab 正反顺序、取消不写入、普通文件阻断目录后的报错和保留格式重试均通过。四种组合各导出两次，文件独立，首份内容、文件标识和修改时间均未改变。

| 工作区 | 格式 | 单份字节 | 两份共同的 SHA-256 |
|---|---|---:|---|
| 通话 | WebVTT | 253 | `f61eb6bc5ffc7552f2120f34ff6d703912fd8fc1779f0975eb980e972200a9e1` |
| 通话 | SRT | 248 | `bf34b9e3a7bcc8297dd01db9ba81e96c7d77987c52d3a50b9a7ba2cf1849903e` |
| 会议 | WebVTT | 232 | `f1a9e9d961d42f1003e373c5f09f45f43015e1cd14b4554ea3b6f96dfc466960` |
| 会议 | SRT | 231 | `fb857339e7b1ff170018d7ca5fbe40e158e9b3b0435248dd04c3b642c91d936c` |

逐字节核对 UTF-8 无 BOM、CRLF、说话人和中英双语行。WebVTT 保留文件头、点号毫秒和实体转义。SRT 从 1 连续编号，使用逗号毫秒，示例中的尖括号和与号转为全角。会议中小林、Alex 各占一条 0–5 秒字幕，顺序正确，第三条为小林 5–10 秒。

有内容的示例使用合成 PCM、模拟时钟及本地识别和翻译替身。真实 Studio 通过隔离的回环账户夹具验证通话、会议空字幕提示，未出现导出表单。未验证外部识别、硬件采集或第三方播放器的重叠字幕显示。未调用真实账户服务，AI 网关探针未接到连接。

两次示例启动、Studio、账户夹具及驱动均返回 0，Job 已空，私有目录已删。`ui-01` 仅保留 8 份字幕和两份 JSON。主动写入 C 盘 0 字节，系统与第三方内部写入未计量。

## 复验

复验需更换证据目录。完整文件路径、摘要与分步记录见 [driver.json](D:/workspace/luma-live/output/codex-work/20261227-subrip/qa/ui-01/driver.json) 和 [summary.json](D:/workspace/luma-live/output/codex-work/20261227-subrip/qa/ui-01/summary.json)。测试脚本 SHA-256 为 `3627f523923b3b4796c24c2ec5e444935f859ed5fee511edf5943523b1ae30f0`。

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$ErrorActionPreference = "Stop"
$env:TEMP = $env:TMP = 'D:\workspace\luma-live\output\codex-temp'
$env:APPDATA = 'D:\workspace\luma-live\output\codex-work\20261227-subrip\qa\appdata'
$env:LOCALAPPDATA = 'D:\workspace\luma-live\output\codex-work\20261227-subrip\qa\localappdata'
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:XDG_CACHE_HOME = 'D:\workspace\luma-live\output\codex-work\20261227-subrip\qa\cache'
$env:PYTHONUTF8 = '1'
& 'C:\Python314\python.exe' -B scripts/windows/test_caption_export_ui.py --evidence-dir ("output/codex-work/20261227-subrip/qa/retest-" + [guid]::NewGuid().ToString("N"))
```
