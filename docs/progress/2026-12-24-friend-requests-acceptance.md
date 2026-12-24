# LumaLive 好友申请独立验收

本地验收记录以 D:\workspace\luma-live\output\codex-work\20261224-friends\qa 为根目录。被测源码已提交至 [eeb08770](https://github.com/Ryan827566/luma-live/commit/eeb0877063e902aeb9ecd5501407cecf9fd1ad3b)。

**结论**　2026-12-24 03:32:14 UTC 启动的第二轮运行在 8.3 秒内通过 18 项检查。真实 Windows 客户端与内存测试服务完成发送、查询收件箱、退出及换号。第一轮留存失败记录。两轮均在 180 秒上限内结束。

| 运行 | 回环端口 | 结果 | 清理证据 |
|---|---|---|---|
| 第一轮（`ui-run-01/driver.json`） | 24011 | 10 项通过，发件人退出检查中断，耗时 5.769 秒 | 汇总（`ui-run-01/summary.json`）记录 Job 为空、临时资料已删除 |
| 第二轮（`ui-run-02/driver.json`） | 24040 | 18 项全部通过，驱动退出码 0 | 汇总（`ui-run-02/summary.json`）记录 Job 为空、临时资料已删除 |

第一轮在退出阶段收到 Windows 错误 5。初版测试在清空检查中尝试用 `WM_GETTEXT` 读取口令编辑框。修订版去掉该读取，沿用账号输入框为空、旧账号资料和状态消失、切换账号收件箱隔离等检查。客户端与服务二进制没有改变。口令编辑框内容未作直接断言。

## 第二轮检查

| 序号 | 实测结果 |
|---|---|
| 1–2 | 内存服务创建两个不同的合成账号。发件人在真实登录页进入个人资料，用户 ID 一致。 |
| 3–6 | 查询本人时发送按钮禁用，向控件处理程序发出命令后仍保留查询状态。查询对方显示公开信息。修改 ID 后清空旧详情并禁用发送。不存在的用户不可发送。 |
| 7–9 | 测试服务拒绝写入时显示失败、清除旧结果并禁用发送。恢复后重新查询可成功申请。再查再发显示已有待处理申请。 |
| 10–12 | 发件人收件箱为空。退出后清空账号和详情，收件人可在同一客户端登录。 |
| 13–15 | 刷新收件箱后仅有一条，详情逐字匹配发件人公开名、用户 ID 标签及 ID。离开账户页并返回后旧详情消失。反向申请显示对方已有申请。 |
| 16–18 | 收件人再次查看仍只有原申请。退出并重新登录发件人后，收件箱仍为空。最终退出清空成功，客户端正常关闭。 |

## 身份和隐私边界

以下为代码核对，独立于上表 UI 实测。

- `AuthWire.hpp` 第 36–37 行及 `AccountService.cpp` 第 326–382 行定义 58 请求只带访问令牌和目标 ID，60 请求只带访问令牌。
- `AuthServiceImpl.cpp` 第 711–726、935–999、1381–1389 行核对连接令牌、有效会话、账号存在性与参数数量。发件人和收件箱归属均从该会话获取。请求正文不能指定其他身份。
- 59 响应仅含目标 ID 和结果状态。61 响应含数量以及每条发件人 ID、公开名和时间戳，最多 100 条。收件箱界面仅展示公开名和 ID。客户端核对字段数量、行序、重复、自身 ID 和时间戳。错误或异常的存储诊断不会原样发回。
- `UserLookupTests.cpp` 包含额外身份字段、跨连接令牌、会话撤销、预算及公开字段的专门断言。这里仅审阅这些用例，未计入 18 项 Win32 结果。

## 复验

本次使用 Python 3.14.7 x64。下方 PowerShell 命令为每次复验分配新目录。运行前核实本地二进制与下表相符。

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$env:TEMP = 'D:\workspace\luma-live\output\codex-temp'
$env:TMP = $env:TEMP
$env:PYTHONDONTWRITEBYTECODE = '1'
$qa = (Resolve-Path -LiteralPath '.\output\codex-work\20261224-friends\qa').Path
$env:APPDATA = $qa
$env:LOCALAPPDATA = $qa
$env:XDG_CACHE_HOME = $qa
$bin = (Resolve-Path -LiteralPath '.\output\rtc-config-20261029\Release').Path
$client = Join-Path $bin 'luma_studio.exe'
$fixture = Join-Path $bin 'luma_account_ui_fixture.exe'
Get-FileHash -LiteralPath $client, $fixture -Algorithm SHA256
$run = Join-Path $qa ('ui-run-' + [guid]::NewGuid().ToString('N'))
python -B .\scripts\windows\test_friend_requests_ui.py $client --evidence-dir $run
```

| 输入 | 第二轮 SHA-256，运行前后一致 |
|---|---|
| `luma_studio.exe` | `429f8a36c5a485b50668f3a83fb7a295148fca557c8fb8385777be7702364831` |
| `luma_account_ui_fixture.exe` | `607844686fa614ce4de1c0a946a4511c9c74084158b88e88a7a0815de1d11980` |
| `scripts/windows/test_friend_requests_ui.py` | `405c19f64bb56491a1c9c6110bc4495e55e16cc0d7ebddf8511c57df67493fed` |

## 环境与范围

驱动等待控制器将其分配给专属 Windows Job 后才启动服务和客户端。两次都使用随机回环端口、专用配置文件和 D 盘临时目录，仅对本次客户端所属窗口发送消息。未使用剪贴板、真实账号、现有客户端或现有账户服务。没有启动或验证 PostgreSQL、TLS、真实投递、跨设备同步或好友通过与拒绝流程。本记录覆盖英文界面控件状态和文本，不涉及像素级视觉审核。

两次 `driver.json` 均记录子进程已退出。目录复核只看到四个 JSON 证据文件，合计 7,557 字节，未保留临时用户目录、界面内容、账号 ID、凭据或协议帧。脚本和证据均在 D 盘，本项未向 C 盘指定写入，未测量操作系统和应用内部缓存。
