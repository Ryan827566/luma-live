# WebVTT 字幕导出独立验收

2026-12-27 20:39（UTC+8），首轮 **11/11 通过**，耗时 7.272 秒，限时 110 秒。20 项输入 SHA-256 在运行前、结束时及独立复核时均一致。

## 结果

- 通过 `scripts\windows\Try-Caption-Export.cmd` 无参数启动真实离线宿主。核对宿主进程所属 Job、可执行路径和控件 PID。确认导出前显示明文、文件格式及 `call` 子目录提示，提示框只读，Tab 正反顺序正确。取消后未创建指定目录。
- 在隔离资料中以普通文件阻断目标路径，收到失败提示，保留原文件和可重试表单。改填包含中文与空格的 D 盘目录，确认后成功，界面给出的完整路径与落盘位置一致。
- 同一秒内连续导出两份字幕，均为 253 字节，文件标识不同，第一份内容、文件标识及修改时间均未变。逐字节核对 UTF-8、CRLF、`WEBVTT` 文件头、空行、无序号、说话人、三组中英原译行，以及尖括号和与号的转义。三段分别覆盖 0–5、5–10、10–15 秒。
- 另在真实 Studio 通过私有回环内存账户服务登录。通话和会议的两个助手面板无字幕时均显示 `No captions to export.`，未打开确认表单。未操作采集或剪贴板，AI 网关回环探针未收到连接。
- 启动批处理、Studio、账户夹具及测试驱动均返回 0。受控 Windows Job 已空，私有配置及阻断文件清理完毕。独立运行目录只保留两份 JSON 和两份字幕。

## 输出与范围

- [第一次导出](<D:/workspace/luma-live/output/codex-work/20261227-captions/qa/ui-01/字幕 export/call/LumaLive-20261227-203945-01BB9DFF-0029-40AD-A978-E957E1CB82F3.vtt>)
- [第二次导出](<D:/workspace/luma-live/output/codex-work/20261227-captions/qa/ui-01/字幕 export/call/LumaLive-20261227-203945-C2CC8E3F-E61F-40E4-83B5-7D817DE3F76C.vtt>)

离线宿主使用真实 SessionAi 队列和导出逻辑，输入是三个五秒的合成 PCM 块，识别及翻译由本地替身提供。有内容的导出覆盖通话工作区。未验证有内容的会议导出、真实语音识别质量或外部模型。时间码按整块计。可控缓存和输出位于 D 盘，主动写入 C 盘 0 字节，操作系统及第三方内部写入未计量。

## 复验与摘要

复验需更换证据目录。完整哈希和分步记录见 `ui-01/summary.json` 与 `ui-01/driver.json`。

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$ErrorActionPreference = "Stop"
$env:TEMP = $env:TMP = 'D:\workspace\luma-live\output\codex-temp'
$env:APPDATA = 'D:\workspace\luma-live\output\codex-work\20261227-captions\qa\appdata'
$env:LOCALAPPDATA = 'D:\workspace\luma-live\output\codex-work\20261227-captions\qa\localappdata'
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:XDG_CACHE_HOME = 'D:\workspace\luma-live\output\codex-work\20261227-captions\qa\cache'
$env:PYTHONUTF8 = '1'
& 'C:\Python314\python.exe' -B scripts/windows/test_caption_export_ui.py --evidence-dir ("output/codex-work/20261227-captions/qa/retest-" + [guid]::NewGuid().ToString("N"))
```

| 文件 | SHA-256 |
|---|---|
| 两份 WebVTT | `f61eb6bc5ffc7552f2120f34ff6d703912fd8fc1779f0975eb980e972200a9e1` |
| `test_caption_export_ui.py` | `a600815d041bb4fecda40820cbc0491d1479399a7483019b8f6c238c9bd8231a` |
| `Try-Caption-Export.cmd` | `7db8d9bbb65992c08fd8cf105e9078155bce6e8274b5a54d37777a7b6cd65f1c` |
| `luma_transcript_panel_tests.exe` | `6f6e8ce70d4706aa01cdc3f16b60d752d35c2d1f82d2713b2ec9552aed6ef01e` |
| `luma_studio.exe` | `1d4515bed5b6404093c7fc83ca3bd9da21650eef275f4ce1c012ae2e79bd1e8d` |
| `summary.json` | `6d088c78cd0e6e9a7500ed924c295f055dab42bc7247a676bbd10c2c448dd3fa` |
| `driver.json` | `3ad3d5437403cacfea789682f46d4db01de272319cf19a9d805fbc907375fd1f` |
