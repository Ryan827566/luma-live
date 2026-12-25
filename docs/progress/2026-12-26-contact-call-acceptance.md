# 联系人通话邀请独立验收

2026-12-26 07:32:08（UTC+8）开始，基线 `41563569` 加本轮修改。真实 Win32 英文客户端首轮 **66/66 通过**，耗时 43.339 秒，退出码 0。180 秒限时内完成。测试进程及其子进程均退出，Windows Job 已空，私有资料目录已删除。

## 双账号结果

- 第 1–52 项保留好友查找、申请、接受和拒绝、分页、解除与重新申请回归。102 人按 100 + 2 分页，解除目标好友后其余 101 人按 100 + 1 核对。
- 第 53–56 项由 B 重新接受 A 的申请。未选择、下拉框实际选项与已记录选项不一致、正在确认解除时，直接发送邀请按钮命令均无效。模拟存储故障后仍停留在联系人页，未填入临时房间。恢复存储并刷新后，联系人没有邀请标记。
- 第 57–59 项由 A 选 B 点击邀请，客户端自动切到视频通话页并展开原信令地址。手动修改参与者别名后，房间还原。A 刷新联系人时仅 B 标记为已发出，再次打开得到相同的房间和别名。退出后恢复原手填房间和进程默认别名。
- 第 60–62 项由 B 在同一客户端登录。刷新后，仅有的联系人 A 在详情和下拉框中均有来电标记。打开后两方房号相同、各自别名不同。三者都是 32 位小写十六进制字符串，均与两个账号 ID 不同。B 退出也还原房间和别名。
- 第 63–65 项由 B 重开邀请并解除好友。未加入的房间恢复原值，列表为空，旧按钮命令无效。重新建立好友关系后，旧标记消失。B 发起的新邀请使用新的房间和别名。
- 第 66 项核对本机随机 TCP 信令监听器在上述邀请流程中未收到连接。每次打开后还检查加入按钮可用、参与者列表为空、呼叫与接听等按钮禁用，摄像头、麦克风和屏幕共享按钮均处于未开启状态。

## 范围与边界

两个合成账号在同一进程内轮流登录，连接私有回环内存账户服务。未操作已有客户端、生产服务或剪贴板。没有点击加入、拨号、采集或共享，也未检查物理设备驱动。本轮 UI 验收未测试双机同时在线、音视频传输、PostgreSQL、旧服务、TLS、并发重建关系或等待邀请自然过期。

静态审阅确认 74/75 处理邀请，76/77 返回联系人及邀请方向。服务端按当前已接受关系校验，邀请从首次创建起计 10 分钟。客户端对未加入的准备态从最近一次打开起计 10 分钟。这两个计时点不同。信令层不验证账号身份，邀请时效不能证明已知房号在信令端不可再用。

## 执行与证据

Python 3.14.7。下列为本次运行命令，复验请换用新的空证据目录。

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$env:TEMP = $env:TMP = 'D:\workspace\luma-live\output\codex-temp'
$qa = 'D:\workspace\luma-live\output\codex-work\20261226-contact-call\qa'
$env:APPDATA = "$qa\appdata"
$env:LOCALAPPDATA = "$qa\localappdata"
$env:XDG_CACHE_HOME = "$qa\cache"
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:PYTHONUTF8 = '1'
python -B scripts/windows/test_friend_requests_ui.py output/rtc-config-20261029/Release/luma_studio.exe --evidence-dir output/codex-work/20261226-contact-call/qa/ui-01
```

证据目录为 `D:\workspace\luma-live\output\codex-work\20261226-contact-call\qa\ui-01`。两份 JSON 均未记录房号、临时别名、测试账户 ID 或凭据。17 项输入 SHA-256 在运行前、运行后与复核时一致，完整清单见 `summary.json`。

| 文件 | SHA-256 |
|---|---|
| `luma_studio.exe` | `ae2f900202279fa62c0be35e449dc34848c8c837b87f8458d65a510cbf1d19dc` |
| `luma_account_ui_fixture.exe` | `16702072b945f229b53722a9d621d50745e4c8bd201913cbce0bf77e68c082a5` |
| `test_friend_requests_ui.py` | `069533bfdfed8d1bc9ddee09b4e2be29162a7465f04b3eb86c5d3b20f4d41da5` |
| `driver.json` | `96f0e7a2e0bed2e42b5b9d012a05106cad9bc0ccbef6c06263c88eb64f6de6b4` |
| `summary.json` | `d7949d45be96b81e2fbf632c0c9aa6a7df69ea7364fdccbdccf962951daf982b` |

测试脚本、临时目录与验收证据均在 D 盘。此次验收主动写入 C 盘 0 字节，系统和第三方运行时的内部缓存未计量。
