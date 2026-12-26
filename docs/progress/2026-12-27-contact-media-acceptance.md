# 好友通话独立验收

2026-12-27 03:33（UTC+8），基线 `265a93f6` 加本轮改动。两项独立验收首轮通过，退出码均为 0。

## 结果

- Win32 英文客户端 **68/68**，耗时 50.588 秒，限时 180 秒。保留好友申请、分页、解除、重建、身份切换、邀请和手动编辑别名测试。第 59 项通过 `BM_CLICK` 操作可见的 `Clear setup`，确认手动房间、别名还原，信令地址不变，按钮恢复禁用的 `End call`。第 60 项确认原邀请仍可重开，房号和临时别名一致。配置的 TCP 探针全过程未收到连接，摄像头、麦克风及共享按钮仍显示未开启。
- 原生 `luma_contact_call_tests.exe` 耗时 7.718 秒，限时 45 秒，控制进程限时 55 秒。同名账户经好友邀请配对，先拒绝、再反向呼叫和接听。两端均连接至少 1 秒，匹配远端明暗方向的视频帧为 **31 / 31**，非静音音频帧为 **100 / 99**。第三名参与者无媒体回调，挂断后两端恢复就绪，远端身份、视频源及计时已重置。
- 进程存活期间独立采样 200 次，其中 34 次同时观测到两条账户连接和三条信令连接。按本次子进程 PID 过滤，并核对每条连接在同进程内的两端，两项 IPv4 TCP 服务均监听 `127.0.0.1`。这项检查只覆盖账户与信令监听地址，未检查全部 ICE 媒体路径。

## 范围与清理

界面测试使用两个合成账号轮流登录同一客户端，未点击加入、呼叫或采集。原生测试在单机进程内使用内存账户服务、实际 WebRTC 和合成音视频。未验证双机公网、物理设备、音频频率、主观质量或信令身份认证。未访问正式账户服务。静态核对了准备、清除、取消呼叫、挂断与好友对象过滤。清除准备仅恢复本地设置。

两个 Windows Job 已确认为空，客户端和测试服务均退出，私有 UI 配置目录已删除。可控缓存和证据位于 D 盘，主动写入 C 盘 0 字节，未计量操作系统及第三方内部写入。证据未记录账号标识、凭据、房号或临时别名。

## 执行与复核

Python 3.14.7。复验时请更换两处 `01`，以保留已有证据。

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$ErrorActionPreference = "Stop"
$env:TEMP = $env:TMP = 'D:\workspace\luma-live\output\codex-temp'
$env:APPDATA = 'D:\workspace\luma-live\output\codex-work\20261226-contact-media\qa\appdata'
$env:LOCALAPPDATA = 'D:\workspace\luma-live\output\codex-work\20261226-contact-media\qa\localappdata'
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:XDG_CACHE_HOME = 'D:\workspace\luma-live\output\codex-work\20261226-contact-media\qa\cache'
$env:PYTHONUTF8 = '1'
& 'C:\Python314\python.exe' -B scripts/windows/test_friend_requests_ui.py output/rtc-config-20261029/Release/luma_studio.exe --evidence-dir output/codex-work/20261226-contact-media/qa/ui-01
& 'C:\Python314\python.exe' -B output/codex-work/20261226-contact-media/qa/native_job.py 01
```

`ui-01/summary.json` 的 17 项输入和 `native-01.json` 的 10 项输入 SHA-256 在运行前后及复核时均一致。与本轮构建记录共有的源码和二进制摘要一致。步骤见 `ui-01/driver.json`。

| 文件 | SHA-256 |
|---|---|
| `summary.json` | `2a8b4b3f7601ca3149ceab7e869d1230e6d14306d9f69a4d3812ad3a4befe28f` |
| `driver.json` | `6ff66a1906d4723bc117563f6393cca6f21655864e0dfd01a63c26a1a15fdf6a` |
| `native-01.json` | `9cfb6d465a55525724e6e974079c13d42b2e77553fa14575beab862c50bf0e55` |
| `native_job.py` | `33f5506873f75403db7e12af81a1a0c227bc003e75d834892ff1a84b0a109ebc` |
| `test_friend_requests_ui.py` | `f8ac9ca2f57fba6bc0038f14d2ab93f0c52d987316013d6801d834ccdc79db8c` |
| `luma_studio.exe` | `7d438a997ace5664b851473e8ec37d9df6bd409021a7449a3657b6102bc68975` |
| `luma_account_ui_fixture.exe` | `16702072b945f229b53722a9d621d50745e4c8bd201913cbce0bf77e68c082a5` |
| `luma_contact_call_tests.exe` | `669f0dd1cd0ff0f057ed64ce5f1546528b818b58aaa6347eb8175bfe48a5c967` |
| `StudioPreview.cpp` | `2e82daa7d4da035eb031613b2a6039d310ad7f0ef87ce4293beb041970a162ab` |
| `ContactCallTests.cpp` | `857ce1d0b230402256b703fa69617f6fb7fe4ce4eb945f357273ee1a04bf1cd6` |
