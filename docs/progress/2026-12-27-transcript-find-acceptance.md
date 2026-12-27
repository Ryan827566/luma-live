# 当前会话查找独立验收

2026-12-27 15:35（UTC+8），真实 Windows Studio 英文界面首轮 **22/22 通过**，耗时 12.715 秒，限时 110 秒。Studio、隔离账户服务与驱动均返回 0，Windows Job 已空，私有资料目录已删除。

## 已验证

- 登录一次，分别打开通话和会议助手。在两份独立的只读多行编辑框中各注入 120 行合成文本，含中文、英文大小写、表情符号和 CRLF。三处命中均按 UTF-16 位置核对选区，正反向、首尾回绕、选区滚入视野均通过。
- 按钮与查找输入框在助手页面内无重叠，前后 Tab 顺序通过。向查找框投递 Enter 后命中下一处，按键重复和模拟输入法组合阶段未跳转。未命中显示 `No matches`，选区、首行和保存提示不变。点击 `Latest` 后光标回到文末，未命中提示消失。
- 调整窗口宽度保留查询。切到历史页清空查询，也会清理已经删除但仍可撤销的查找词。切换通话与会议后查找框为空，两个助手面板及会话内容独立，返回通话后原文保留。
- 字幕按钮保持未启动，未操作摄像头、麦克风、屏幕共享或剪贴板。测试账户仅连接私有回环内存服务，配置的本机 AI 网关探针未收到连接，未调用外部模型。

## 证据边界

静态审阅 `TranscriptView.hpp`、`AiPanel.hpp`、Studio 切页与缩放代码、`TranscriptPanelTests.cpp` 和 `Try-Transcript-Find.cmd`。本次使用 `WM_SETTEXT` 向真实控件注入文字，未模拟实时转写或新增字幕。普通 Enter 通过消息队列触发。未向系统发送组合键，Ctrl+F、Shift+Enter 和离线示例需以单独宿主的执行记录为准。首轮集成测试另有离线宿主失败，未计入这 22 项。

12 项输入的 SHA-256 在运行前后及复核时一致。完整证据为 `ui-01/summary.json` 和 `ui-01/driver.json`，未保留账号、密码、查询内容或会话原文。所有测试资料和可控缓存均在 D 盘，主动写入 C 盘 0 字节，系统及第三方内部写入未计量。

## 复验

使用 Python 3.14.7，另选未使用的证据目录。

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$ErrorActionPreference = "Stop"
$env:TEMP = $env:TMP = 'D:\workspace\luma-live\output\codex-temp'
$env:APPDATA = 'D:\workspace\luma-live\output\codex-work\20261227-transcript\qa\appdata'
$env:LOCALAPPDATA = 'D:\workspace\luma-live\output\codex-work\20261227-transcript\qa\localappdata'
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:XDG_CACHE_HOME = 'D:\workspace\luma-live\output\codex-work\20261227-transcript\qa\cache'
$env:PYTHONUTF8 = '1'
& 'C:\Python314\python.exe' -B scripts/windows/test_transcript_find_ui.py output/rtc-config-20261029/Release/luma_studio.exe --evidence-dir output/codex-work/20261227-transcript/qa/ui-01
```

| 文件 | SHA-256 |
|---|---|
| `luma_studio.exe` | `25b031ae767e3bb2568cd78f27322df4772e0ad592d29af6bcdd628184c47998` |
| `luma_account_ui_fixture.exe` | `16702072b945f229b53722a9d621d50745e4c8bd201913cbce0bf77e68c082a5` |
| `test_transcript_find_ui.py` | `87aacfd83aa3d3886582419c746f8662de99d02af3cdf522fca097153f60af96` |
| `summary.json` | `58610c71b5e3d46431dea930188111c901e39715e19ad4dd69949bedf9886c63` |
| `driver.json` | `bad287a95796a2c2f3ff5e89adc07b8117cfedfcea5aa7d09914ed9713ea9e95` |

## 最终只读复核

首轮宿主启动失败已解决。两次构建记录中仅 `TranscriptPanelTests.cpp` 的源码摘要变化。修正后的宿主用 `ICC_WIN95_CLASSES` 初始化公共控件并增加错误提示。`final01` 的原生测试 3/3 通过，通话与会议宿主验证了 Ctrl+F、Enter、Shift+Enter、追加字幕保留选区及回到最新。批处理验证和导航回归通过。`offline-01` 通过实际中文示例入口验证三处命中、回绕、回到最新与关闭。

重新核对 `final01` 和 `offline-01` 的 26 个源码与 7 个二进制文件，两份清单相同并与磁盘匹配。真实 Studio 的 12 项输入保持不变，启动冒烟测试使用相同 Studio，登录窗口加载后正常退出，Job 和临时配置均已清理。本次只复核源码、脚本与已有证据，未重复运行测试。未发现阻断项。
