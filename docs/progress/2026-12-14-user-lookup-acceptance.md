# LumaLive 按账户 ID 查询公开资料 · 独立验收

**通过，限于本地隔离环境下的精确 ID 查询。** 2026 年 12 月 14 日，北京时间 15 时 27 分，独立 QA 对下列构建分别运行一次原生和界面测试。签署人为 Codex 独立 QA 代理 lookup_qa。

| 验收项 | 结果 | 耗时 | 可核验证据 |
| --- | --- | --- | --- |
| 原生账户服务与客户端 | 27/27，退出码 0 | 10.634 秒 | 驱动报告 `native/independent-run.json` · 逐项输出 `native/native.stdout.log` |
| 实际 Win32 查询界面 | 11/11，退出码 0 | 驱动 4.729 秒，内部 UI 测试 4.230 秒 | 驱动报告 `ui-bc42da0ad78542cf936e0945a17134c1/independent-run.json` · 各阶段与断言 `ui-bc42da0ad78542cf936e0945a17134c1/driver/ui-driver.json` · 运行日志 `ui-bc42da0ad78542cf936e0945a17134c1/independent-run.log` |
| 关联核验，原账户 UI | 主任务另行执行，通过，退出码 0 | 43.000 秒 | 原账户回归 `../ui-regression/independent-run.json`，客户端、测试服务与面板源码哈希与本次一致 |

源代码提交 [dbafc5cb](https://github.com/Ryan827566/luma-live/commit/dbafc5cbb761850054da9bbedfddd767928c3271) 和 [efe9814d](https://github.com/Ryan827566/luma-live/commit/efe9814da316ad73db3a18d66cd171903cb741d3) 已于 12 月 19 日推送。证据路径相对于本机 output/codex-work/20261214-user-lookup/qa。复验须对应当时的程序和测试版本。

## 复核结论

- 旧版 25 项输出与历史签署结果相符。更新前只读比对的 9 份输入与旧证据一致。本轮运行了含两项新增检查的 27 项版本。驱动逐行核对 27 个标签和唯一汇总行 `lookup_summary cases=27 failures=0 status=PASS`，标准错误为空。
- 原生测试覆盖三个合成账户、自查与跨账户查询、仅返回 ID 和显示名、调用者资料保留、非法和缺失目标、改名与删除、匿名及跨连接令牌拒绝、会话撤销与退出。每个已认证账户的不同连接共享 60 秒内 30 次预算，混合成功、缺失、非法请求计数。测试时钟推进至第 59 秒仍拒绝，第 60 秒恢复，其他账户可继续查询。
- 新增检查将回车插入真实生成的目标 ID，验证客户端与原始 TCP 请求均拒绝。另行验证正常 CRLF、含内嵌回车的 57 号响应解码以及其他报文非法行内回车。旧显示名含控制字符时仅返回公开资料不可用，调用者会话、目标资料及后续正常查询保持有效。
- 实际 Win32 客户端对接随机回环端口上的内存服务。测试创建两个独立合成账户，登录后核对本人 ID，验证查询入口、目标公开信息、无额外私有资料与未添加联系人提示。编辑、目标缺失、非法 ID、切换栏目、直接隐藏再显示、导航离开再返回、退出登录后均无旧结果。
- 旧证据只标出 `signing_in` 阶段，无法还原当时究竟先卡在哪个等待点。源码确认旧驱动隐藏主窗口后从未显示，子面板可见性检查无法通过。另有登录完成早于工作区就绪的时序风险。新驱动保留可见性检查及原等待上限，按 PID 验证窗口归属，在登录后用 `SW_SHOWNOACTIVATE` 显示自有窗口并置底，等待导航和账户按钮真实可见后才打开面板。实测登录成功后 `root_visible_before_show=false`，第 2.739 秒进入打开面板步骤，第 2.813 秒进入查找用户步骤。
- 源码复核确认只在查找页隐藏时重绘查询详情，避免刷新其他页面的临时恢复码。回包受请求代号、当前用户、目标 ID、界面可见性和认证状态约束。未动态注入延迟回复、伪造服务端的畸形响应或后台验证竞态，57 号报文的解码用例不覆盖完整恶意服务端链路。

## 复核输入及证据哈希

原生 10 份、界面驱动 11 份输入在运行前后逐项一致。运行后再次读取磁盘校验均匹配。完整明细见上述两个驱动报告。

| 文件 | SHA-256 |
| --- | --- |
| luma_user_lookup_tests.exe | `b979c1358cd118b7ae521483fd3482478d7fd8014f5cf67c2b4ec0804d9d0396` |
| luma_studio.exe | `acc960aed3f6f5e6d2913d634c9c253ab322c84b65d65dd2a0843044318f91c2` |
| luma_account_ui_fixture.exe | `6be442a3de5de8b56f314992cd07e6f41f82d2777bc50f7467deffc0b2db30c0` |
| test_account_lookup_ui.py | `609d2dc11664f0814f4f11d68797eb3e018d944b5ab38b00adfa12293842ba81` |
| 原生驱动报告 | `8374f3f5ef28726d215db800326085b96c78083410b837693df5cdcb6fb3b4d0` |
| 界面驱动报告 | `8416b803bdb78eb1919121e01d6e4aa283c70633de439dbcca1ee59a238c0962` |
| 界面阶段报告 | `57daf22168dd2daa746ebb6549953514f6de44e9da3d9ebeabec06329fac55ed` |

## 本次执行命令

以下为实际执行记录。驱动拒绝覆盖既有证据，复验须复制各自的驱动到项目 D 盘下不同的新空目录，再调整命令中的驱动路径。若构建或源码改变，应重新核验输入哈希。

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$env:TEMP=$env:TMP='D:\workspace\luma-live\output\codex-temp'
$env:APPDATA='D:\workspace\luma-live\output\codex-work\20261214-user-lookup\qa\appdata'
$env:LOCALAPPDATA='D:\workspace\luma-live\output\codex-work\20261214-user-lookup\qa\localappdata'
$env:PYTHONDONTWRITEBYTECODE='1'
& 'C:\Python314\python.exe' -B 'D:\workspace\luma-live\output\codex-work\20261214-user-lookup\qa\native\run_independent.py' 'D:\workspace\luma-live\output\rtc-config-20261029\Release\luma_user_lookup_tests.exe' --expected-sha256 'b979c1358cd118b7ae521483fd3482478d7fd8014f5cf67c2b4ec0804d9d0396' --expected-source-sha256 '3ea7f77442ff592f33bb6ab27157bdfb8507c2c1b9f51d8353bb9d85358e814e' --expected-tests-sha256 'c3156aab2b685cd713fc4bf981887b55f2e83765d8506f688a9227b6630f63e7'
& 'C:\Python314\python.exe' -B 'D:\workspace\luma-live\output\codex-work\20261214-user-lookup\qa\ui-bc42da0ad78542cf936e0945a17134c1\run_ui_regression.py' 'acc960aed3f6f5e6d2913d634c9c253ab322c84b65d65dd2a0843044318f91c2' '6be442a3de5de8b56f314992cd07e6f41f82d2777bc50f7467deffc0b2db30c0' '609d2dc11664f0814f4f11d68797eb3e018d944b5ab38b00adfa12293842ba81'
```

## 隔离与清理

原生进程上限为 90 秒，界面测试进程为 220 秒。两个控制器分别验证执行进程属于自己的 Windows Job，收尾确认各自 Job 为空，控制器退出码均为 0。复查原生、界面外层及界面内层私有配置目录均已删除。界面客户端与测试服务均已退出，测试服务标准错误及客户端日志均为 0 字节。未使用剪贴板或切换 WindowStation，未操作用户已有窗口、正式服务或真实凭据。

本次检查使用本地内存存储与回环 TCP，不覆盖正式数据库、TLS、外部投递、线上部署、好友关系持久化或完整客户端验收。QA 新增文件和可配置临时路径均位于 D 盘。主动 C 盘写入为 0 字节，系统及应用内部写入未测量。
