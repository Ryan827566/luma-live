# 双客户端独立验收

2026-12-27 03:45 至 03:46（UTC+8），基线 `7b3aecf1` 加本轮改动。独立运行正式体验入口的 `--verify` 分支两次，**两次均完成 17 步**。同一台 Windows 电脑上运行了两个独立 Studio 进程。测试账户服务、信令服务和 STUN 目标均使用本机回环地址。

## 观察和复核

- 在独立外层 Windows Job 内按完整可执行路径和 PID 区分 2 个 Studio 与 1 个 fixture 进程。复验有 142 次采样确认两个客户端进程与两个本机监听端口同时存在，其中 17 次由 TCP 连接两端核对出两个客户端同时连上两个服务，监听地址均为 `127.0.0.1`。只检查本次进程树。
- 两个账号分别登录，先后打开同一邀请，房间相同、别名不同。加入后每边只显示预期的对方。A 拨出后 B 拒绝，B 回拨后 A 接听。双方均观察到挂断与重新连接按钮同时可用，说明已进入过连接状态。B 挂断，双方退出房间，恢复原房号及各自默认别名。
- 每轮两客户端与 fixture 均返回 0，主控制器的 Job 已空，私有配置已删除。首次 UI 用时 13.385 秒。外层工具在工作进程刚退出时立即断言无成员，故 `automatic-01.json` 失败。首轮清理后已确认为空。仅调整外层观察脚本，改用 Windows 活动进程计数并等待最多 2 秒。复验 UI 用时 12.187 秒（含外层 13.322 秒），活动数从 1 自然降至 0，随后清理复核仍为 0。
- 独立输入边界 **7/7 通过**，耗时 7.594 秒。直接 EOF、空行、31 字符、65 字符、非法字符与未换行截断均无标准输出或错误输出，退出码为 1。合法临时凭据后关闭管道，只收到 `READY` 与两个不同的有效端口，退出码为 0。外层 Job 已空。
- 两轮控制器证据目录只留 `summary.json`、`driver.json`，逐项核对 17 步、退出码和 8 项运行输入 SHA-256。标准输出未发现临时密码格式，标准错误为空。两份 JSON 均未发现账号、密码、房号或临时别名。未记录真实凭据，未访问正式服务。
- 静态审阅确认退出登录时无条件清空状态，避免跨会话提示残留。此次执行走自动关闭路径，未用屏幕截图验证退出提示。脚本不操作采集按钮，关键步骤检查摄像头、麦克风、共享均为待开启文案。未检查硬件驱动，未证明远端音视频帧送达，未覆盖公网环境或手动试用的 15 分钟自然到期。

## 执行与证据

Python 3.14.7。自动路径内部运行 `cmd.exe /d /c scripts\windows\Try-Contact-Call.cmd --verify`，内层限时 180 秒，外层限时 210 秒。故障测试外层限时 65 秒。复验时请更换记录编号。

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$ErrorActionPreference = "Stop"
$env:TEMP = $env:TMP = 'D:\workspace\luma-live\output\codex-temp'
$env:APPDATA = 'D:\workspace\luma-live\output\codex-work\20261227-contact-pair\qa\appdata'
$env:LOCALAPPDATA = 'D:\workspace\luma-live\output\codex-work\20261227-contact-pair\qa\localappdata'
$env:PYTHONDONTWRITEBYTECODE = '1'
$env:XDG_CACHE_HOME = 'D:\workspace\luma-live\output\codex-work\20261227-contact-pair\qa\cache'
$env:PYTHONUTF8 = '1'
& 'C:\Python314\python.exe' -B output/codex-work/20261227-contact-pair/qa/audit_pair.py automatic 02 --verify
& 'C:\Python314\python.exe' -B output/codex-work/20261227-contact-pair/qa/audit_pair.py faults 01
```

独立证据在本目录。入口另存的两轮证据依次为 `output\codex-work\contact-pair\bc2c28285ea24f2e8e309fbab378d90e` 和 `output\codex-work\contact-pair\7e9ac8e22ebd4c7fb3bd4446508f6ecd`。未改源码、未执行 Git 写操作。可控临时目录与证据留在 D 盘，主动写入 C 盘 0 字节，操作系统或第三方内部写入未计量。

| 复验文件 | SHA-256 |
|---|---|
| `luma_studio.exe` | `5a5082ff97dd3e1cd4f273a2077a287aa3f72c34bb1e6ffa861f8afd938ef1b0` |
| `luma_contact_pair_fixture.exe` | `ccd967f19c14505614d7a23b36871e51fe81a0995dfda4992e76241ae8918d88` |
| `Try-Contact-Call.cmd` | `94a0cfc7d7e785370e891a743023e7f25576db3bea9fd3545ba4a56e7a129dc9` |
| `automatic-02.json` | `6654ea9c40c8c62ca56198fe596f0abe699164ebdcb6abc5718bc768e919e775` |
| `faults-01.json` | `4058ceed5353ffe1a145ae9bf02999ee4d1227545879f006c5b69323e7a09ffc` |
| `summary.json` | `85f47712fdbc3a26c11be8630128ff2e7d939cbf6fcc0f2710bb455b04958a97` |
| `driver.json` | `d1660e0be86d4cfc8e93ea16f3b9f6ec2abb502da1b4685cb8c94bb1c30532e8` |
