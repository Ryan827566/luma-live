# 双客户端重连与通话质量独立验收

2026-12-27 08:44（UTC+8），基线 `f4b45917` 加本轮修改。双客户端和原生测试均首轮通过，退出码均为 0。

## 双客户端

`scripts\windows\Try-Contact-Call.cmd --verify` 完成 **25 步**，用时 15.159 秒，含外层监测共 16.261 秒。两个不同 PID 的 Studio 使用临时账号，拒接首次呼叫后回拨、接听。接听方、拨出方依次发起重连。每次均核对发起方显示 `Reconnecting`、重连禁用、挂断可用，随后双方质量信息和重连按钮恢复，房间、别名、通话对象及服务器地址不变。准备、等待和响铃时质量控件为空且隐藏，挂断和离房后恢复该状态。

外层监测在 104 次采样中确认两个客户端同时连到本次账户与信令服务，两个 TCP 监听器均为 `127.0.0.1`。收集到 80 组双端质量读数，见到缺省 `RTT --   Loss --`，也见到 RTT 为 0、1、2 毫秒且累计丢包率为 0.0%。另有 17 次读到重连文案且按钮禁用。测试未操作摄像头、麦克风或共享按钮，关键步骤核对了未启动文案。连接和统计显示不证明媒体送达。

## 原生双向媒体

单机实测 WebRTC，输入为合成图像与音频。总计匹配视频 91 / 91 帧，非静音音频 291 / 289 帧，用时 10.006 秒。下表分别从每次双方恢复连接后重新计数。

| ICE 重启发起方 | 新增方向匹配视频 A / B | 新增非静音音频 A / B | 新增接收包 A / B |
|---|---|---|---|
| 拨出方 | 26 / 26 | 82 / 83 | 81 / 81 |
| 接听方 | 30 / 30 | 94 / 94 | 82 / 81 |

用例还检查重复重连被拒绝、通话计时不倒退、第三方未获媒体、挂断清除统计。未验证物理设备、公网或真实丢包场景，ICE 重启不代表网络路径发生改变。

## 审阅和证据

审阅 `PreviewCall.hpp` 的重连准入、`CallNetworkLabel.hpp` 的独立缺省与数值格式、`StudioPreview.cpp` 的同步状态切换和 `ContactCallTests.cpp` 的恢复后计数，未发现阻断项。双端 11 项和原生 10 项输入 SHA-256 在运行前、结束时和复核时一致，与本轮构建记录共有的项目一致。两客户端与 fixture 正常退出，私有资料目录已删除，所有受控 Job 均为空。未访问正式账户服务。主动写入 C 盘 0 字节，系统和第三方内部写入未计量。

外层证据为本目录的 `automatic-01.json` 和 `native-01.json`。入口证据目录为 `output\codex-work\contact-pair\370e22b9a2f24d28a089ca7dc9ef2861`。复验请更换记录编号。

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$ErrorActionPreference = "Stop"
$env:TEMP = $env:TMP = 'D:\workspace\luma-live\output\codex-temp'
$env:APPDATA = 'D:\workspace\luma-live\output\codex-work\20261227-reconnect\qa\appdata'
$env:LOCALAPPDATA = 'D:\workspace\luma-live\output\codex-work\20261227-reconnect\qa\localappdata'
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:XDG_CACHE_HOME = 'D:\workspace\luma-live\output\codex-work\20261227-reconnect\qa\cache'
$env:PYTHONUTF8 = '1'
& 'C:\Python314\python.exe' -B output/codex-work/20261227-reconnect/qa/audit_pair.py automatic 01 --verify
& 'C:\Python314\python.exe' -B output/codex-work/20261227-reconnect/qa/native_job.py 01
```

| 文件 | SHA-256 |
|---|---|
| `luma_studio.exe` | `eaa8f63a3b2c87ebfc3e4c6491865ed45ab6b7ec460abc722b5cd1c192a4b1c7` |
| `luma_contact_call_tests.exe` | `6a9a6de9910d2b1361969a95bf35991d359bd545e1d12b5c599973dd54adee4f` |
| `contact_pair_ui.py` | `5e8fdba58b8007237fe6ae26161a7553391a86654dd559b719d89f375673704c` |
| `automatic-01.json` | `f3007e992390697b57dc251edb4a3b29a7ff4bacc4ffc274dbdd29e29aa9c373` |
| `native-01.json` | `8163bc47cccb4e3e8b7bf4237ac3d5263f41b80133b7509aad55bd8c92ac0897` |
