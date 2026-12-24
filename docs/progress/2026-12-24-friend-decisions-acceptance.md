# 好友申请处理与联系人独立验收

**验收结果**　2026-12-24 08:08:55 UTC，真实 Win32 客户端在 17.198 秒内通过 33 项检查，原有 18 项全部保留。本机 output/codex-work/20261224-decisions/qa/ui-run-01 下的 driver.json 和 summary.json 可供复查。本轮一次通过，0 项失败。

| 场景 | 实测 |
|---|---|
| 原有 18 项 | 双账号登录、本人及无效目标、查询公开资料、写入失败、申请、同向重复、反向申请、收件箱、切页及退出均通过。 |
| 19–22 | 收件人初始无联系人。未选择申请时无法同意或拒绝，切页清空已选项。模拟写入失败后仍无联系人，刷新可见原申请。 |
| 23–26 | 拒绝后收件箱清空，双方联系人均为空。原发送人可再次申请，收件人同意新申请后收件箱清空。 |
| 27–33 | 双方各有一条联系人记录，详情逐字匹配对方公开名和用户 ID。两个方向重发均提示已是好友。切页清空详情，退出后标识输入框为空、无残留账号信息。 |

## 协议和客户端核查

- `AuthWire.hpp` 与 `AuthServiceImpl.cpp` 保留 58–61。62、66 仅带当前连接令牌，64 另带发送人、正整数申请 ID 和处理动作。服务端拒绝重复的申请 ID。接收人由服务端会话确定，存储层同时匹配收件人、发送人及申请 ID。
- `AccountService.cpp` 核对 63 的申请 ID、行数和顺序，65 的发送人、申请 ID 与决定，以及 67 中公开资料的数量、格式和顺序。仅在收到 `unsupported` 时退回 60/61 只读收件箱，无申请 ID 时无法提交决定。
- 上述源码审阅单独列示。33 项只包含本轮英文界面控件实测，未覆盖旧服务、PostgreSQL、TLS、生产部署或多设备并发。

## 复验

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$env:TEMP = 'D:\workspace\luma-live\output\codex-temp'
$env:TMP = $env:TEMP
$qa = (Resolve-Path '.\output\codex-work\20261224-decisions\qa').Path
$env:APPDATA = $qa
$env:LOCALAPPDATA = $qa
$env:XDG_CACHE_HOME = $qa
$env:PYTHONDONTWRITEBYTECODE = '1'
$run = Join-Path $qa ('ui-' + [guid]::NewGuid().ToString('N'))
python -B .\scripts\windows\test_friend_requests_ui.py .\output\rtc-config-20261029\Release\luma_studio.exe --evidence-dir $run
```

| 输入 | SHA-256，运行前后一致 |
|---|---|
| `luma_studio.exe` | `ceef8d900d95729965a95f1d033b86a0f29b1ad16788d58a3edea195d0558031` |
| `luma_account_ui_fixture.exe` | `24369b0dfb20fcc564c9214b9b4641cceec9c23149e0f23df45b2e8368ac6dfc` |
| `test_friend_requests_ui.py` | `9ac53a6ed8b2eeed10815b04120f5d9443875b52cd64861cc0ec8b04d1c1bf99` |

测试使用 Python 3.14.7、180 秒限时 Windows Job、随机回环端口 34040 和两个合成账号。驱动退出码为 0，客户端和内存服务已退出，Job 已空，私有资料目录已删除。未读取密码框、使用剪贴板或接触现有客户端和正式账户服务。脚本、证据及可配置临时目录均在 D 盘，未主动向 C 盘写入，系统内部缓存未计量。
