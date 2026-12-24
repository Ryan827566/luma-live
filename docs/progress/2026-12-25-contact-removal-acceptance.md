# 解除好友独立验收

2026-12-25 02:15:36（UTC+8），基线 `09ddf32f` 加本轮修改。真实 Win32 英文客户端首轮 **52/52 通过**，28.764 秒，退出码 0，未超时。测试仅连接私有回环端口 56844 的内存服务。子进程均退出，Windows Job 已空，私有资料目录已移除。

- 保留原 42 项。翻页时撤销旧确认，直接触发隐藏的确认按钮无效。
- 43–47 项核对 B 仅有 A 一名好友时默认禁用解除操作。取消、刷新、离开账户页及模拟写入失败后，重新读取仍有 A。
- 48–50 项核对单独确认后 B 刷新为空，A 刷新仅余其他 101 人。另在确认期间强制改变选中行，再次刷新并逐条比对两页 100 + 1 人，两行均保留。
- 51–52 项核对 A 可重发，B 只收到一条待处理申请，联系人仍为空。

审阅代码确认 70/71 返回联系人和关系 ID，72/73 按会话、对方与已接受的关系 ID 解除并核对回执。此轮界面测试未覆盖 PostgreSQL、旧服务、TLS 或关系重建竞态。

## 执行命令

在 `D:\workspace\luma-live` 使用 Python 3.14.7。TEMP 和 TMP 指向项目的 `output\codex-temp`，APPDATA、LOCALAPPDATA 和 XDG_CACHE_HOME 均在本次 qa 目录。复验请使用新的证据目录。

```powershell
python -B scripts/windows/test_friend_requests_ui.py output/rtc-config-20261029/Release/luma_studio.exe --evidence-dir output/codex-work/20261225-remove/qa/ui-01
```

## 证据

本机 output/codex-work/20261225-remove/qa/ui-01/summary.json 中的 13 项输入 SHA-256 运行前后一致。同目录的 driver.json 列出所有通过的检查及核对页长。

| 输入 | SHA-256 |
|---|---|
| `luma_studio.exe` | `1a74a982a15af241e7c71b20eca30f642c80daad9bf00a648b1af702232c45c5` |
| `luma_account_ui_fixture.exe` | `0b1c74fc952bfa5cfc8a100c300400db4d31bbe53e0330bf7531b57683190d73` |
| `test_friend_requests_ui.py` | `1deac1a6f294dd3eb09b99c4869677b10035b829456cd71888c208916361d1ab` |
