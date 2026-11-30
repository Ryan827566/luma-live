# 会话到期时间响应边界：独立 QA（2026-11-29）

状态（2026-12-01）：独立验收通过。收到 root 修后构建冻结与三项 SHA256 后，只运行新 `--expiry-worker` 一次；120/120 格按独立预期通过，退出码 0，运行 0.588 秒，stderr 为 0 字节。未重复先前 61 秒复现，不构建、不修改开发源码。目录名沿用原包日期 20261129。

## 修后实际证据

72 格无效值均返回 `invalid_response`，未抛异常，在 Stop 前已 running/auth/token/refresh_token/id_present 全为 0、user_empty/all_cleared 为 1，两 expiry 均 0。48 格合法值均成功；其中字段 9 注入 zero/past 的 8 格保持 running=1、auth=0，另外 40 格 auth=1。新密码/短信登录允许替换非空 identity，Validate/Refresh 保持原 identity；Validate 空 refresh-token 响应保留既有 token 的内置断言通过。

独立 driver 核对完整 120 格无遗漏/重复、注入字节、每项可见状态与唯一汇总行，而非仅接受 exit 0 或开发自报。所有 120 格 seed/server/stopped 均 1。运行前后三项冻结输入以及另外六项引用文件（共 9 项）hash 完全相同。actor 确认自身位于受控 Job，controller 最终确认 Job 内进程清零、没有错误；唯一 D profile 已删除，随后额外检查路径不存在。

完整命令（cwd 为 `D:\workspace\luma-live`）：

```powershell
python -B 'D:\workspace\luma-live\output\codex-work\20261129-account-expiry\qa\run_independent.py' 'D:\workspace\luma-live\output\rtc-config-20261029\Release\luma_client_account_tests.exe' --expected-sha256 d0cdde25f93df26af689337368cc841802d14e14152222804e53b4a120330778 --expected-source-sha256 fd504e84fbcad989dd3ecf162340ba2136d671f9b2df66ca1a77518332243f3d --expected-tests-sha256 b27a44e930d24a94b0ce31bccc9e8fad975911ec93e3ccb6d8c9119af8c3c167
```

| 冻结输入 | SHA256 |
| --- | --- |
| luma_client_account_tests.exe | `d0cdde25f93df26af689337368cc841802d14e14152222804e53b4a120330778` |
| AccountService.cpp | `fd504e84fbcad989dd3ecf162340ba2136d671f9b2df66ca1a77518332243f3d` |
| AccountServiceTests.cpp | `b27a44e930d24a94b0ce31bccc9e8fad975911ec93e3ccb6d8c9119af8c3c167` |
| 独立 driver | `5f6fd95daa8c2682278e518a2aafdf28415c5480ba450d75b9fa76bfbd5cb17c` |

`independent-run.json` 保存逐格复算结果、native 与 controller 精确 argv、全部 hash、独有 Job 名、完整私有目录/环境和清理证据；`native.stdout.log` 保存各格原生状态，`native.stderr.log` 与 `controller.log` 均为空。最终 worker 行为 `expiry_summary cases=120 failures=0 status=PASS`。没有在本轮独立 QA 后再次执行 native 或改动 driver。

## 已核对 root 红测

只读核对 `../release-build-integration-red-20261129.json` 与 `../release-build-identity-red-20261129.log`，独立 QA 未重跑 native。root 构建通过，23.063 秒；`--expiry-worker` 1.656 秒、退出码 1；自有 Job 清零。日志 121 行，恰好 120 个唯一操作/字段/case 和一行 summary：72 FAIL、48 PASS。

empty/alpha/overflow/non_ascii 各 8 格，共 32 格 `threw=1`；trailing_junk/leading_space/plus/minus/trailing_space 各 8 格，共 40 格 `threw=0, success=1`，说明旧解析器错误接受不符规范的文本。6 种合法边界全部 48 格通过。120 格 `seeded/server_ok/stopped` 均为 1，失败并非建链或合成协议错误。日志 SHA256：`cdc6907a400c9c17e7b9c9edcf60402b655e18bca563f3cd08d02707c065fe7b`。红测文件历史名中的 `identity` 仅为沿用命名，实际 command 是 `--expiry-worker`，内容前缀为 `expiry`。

## 验收契约与范围

四条成功响应路径 Login、PhoneLogin、ValidateSession、RefreshSession 的 AuthWire 字段 9、10（从零计数）必须是非空 ASCII 十进制数字串，数值落在 0..INT64_MAX。允许前导零；空值、非数字、溢出、正负号、前后空白、尾随垃圾和非 ASCII 数字均不接受。两字段都解析成功后才可以写入会话。拒绝响应应以 `invalid_response` 返回、断连清会话，不向 API 调用方抛出数字解析异常。

0 和过去时间属于合法数值，不等于有效登录凭据；`IsAuthenticated` 仍以连接存活、token 非空和 access expiry 大于当前时间判断。refresh expiry 不单独改变当前认证状态。本包不新增“必须未来”或“refresh >= access”的约束。

静态来源：`Auth.hpp` 两时间字段类型为 `std::int64_t`。`AuthServiceImpl.cpp` 密码登录与短信登录都发出 `now + 24h`、`now + 30d` 的 `std::to_string`；Validate 从已存在会话取两时间，故意发空 refresh-token 字段，让客户端保留已持有 refresh token。Refresh 更新 access expiry 为 `now + 24h`，保留原 refresh expiry，因而临近 refresh 到期时，refresh expiry 小于新 access expiry 是真实可能的服务端行为，不能额外禁止该排序。

## 异常与 UI 的证据边界

旧实现四路径先更改若干会话字段，再使用 `std::stoll`，可能让无效或溢出值向 API 调用方抛异常，并留下一部分新字段；`std::stoll` 对前导空格、正负号及未核对 consumed-length 的尾随字符串也过于宽松。本包实验应证明 API 返回和快照状态，不应将其直接写成“客户端崩溃”。

只读核对 `AccountPanel.cpp`：用户操作后台线程和 StartValidation 后台线程都有 `catch (...)`，调用 `Stop()` 并形成失败快照；StartValidation 的正常返回失败同样 Stop，Poll 清认证并转回登录。有效但已到期的 access expiry 可由 `IsAuthenticated` 与 validation 层识别。旧 `AccountView.cpp` 的 Login/PhoneLogin 是直接调用服务，没有同等局部 catch，但这只是静态异常传播风险，未在本次独立 QA 中运行窗口或证实崩溃。

修后生产 diff 只读审查：四路径均在身份检查之后，把两时间读入局部 `std::int64_t`，两者通过才清理/更新会话字段。`ParseSessionExpiry` 使用 ASCII `'0'..'9'` 比较，并在 `value * 10 + digit` 前用 `(INT64_MAX - digit) / 10` 检测溢出；无符号/空白/前后垃圾容忍，也不对前导零长度加限制。拒绝统一经 `DisconnectLocked` → `ClearSessionLocked` 清除会话、security、sessions/events 和私有 phone challenge，返回 `invalid_response`。该私有缓存清理为静态代码结论，区别于下面没有种入非空缓存的动态证据。未发现本包范围内的阻断问题。

## 固定独立矩阵

每个操作 × 字段 9/10 × 以下 15 值，共 120 格。另一字段固定为 `4102444800`；有效新登录允许 `another-opaque-user`，Validate/Refresh 保持 `fixture-user`。每格先种入有效 TCP 登录，再注入指定响应；必须在测试自行 Stop 之前采集状态。

| 值类型 | 注入值 | 解析结果 |
| --- | --- | --- |
| empty | 空串 | 拒绝 |
| alpha | `abc` | 拒绝 |
| overflow | `9223372036854775808` | 拒绝 |
| trailing_junk | `4102444800x` | 拒绝 |
| leading_space | 空格 + `4102444800` | 拒绝 |
| plus | `+4102444800` | 拒绝 |
| minus | `-1` | 拒绝 |
| trailing_space | `4102444800` + 空格 | 拒绝 |
| non_ascii | 全角 `１`，UTF-8 `efbc91` | 拒绝 |
| future | `4102444800` | 接受 |
| leading_zero | `0004102444800` | 接受 |
| long_leading_zero | 64 个 `0` + `4102444800` | 接受 |
| zero | `0` | 接受 |
| past | `1` | 接受 |
| int64_max | `9223372036854775807` | 接受 |

独立 driver 根据自己固定的字面值表、ASCII 正则和 Python 整数边界逐格重新算预期，不以 native 的 PASS/expected_success 或退出码为唯一依据。它核对注入字节 hex、完整操作×字段×case，无重复遗漏；核对 success/running/auth/token/refresh token/identity/两时间/error_code/清理状态以及 seed/server 标记。0/past 注入字段 9 时应 success=1、running=1、auth=0；注入字段 10 时 auth=1。有效字段 9 为 INT64_MAX 时仍允许另一字段较小。

`all_cleared` 覆盖公开 AuthSession 所有字段、Security 以及 sessions/events；辅助缓存先前默认空，没有先种入非空缓存，不能据此声称证明非空缓存或不可见 phone challenge 清除。无重试恢复实验。

## 受控执行与限制

`run_independent.py` 接受 root 冻结的 binary、AccountService.cpp、AccountServiceTests.cpp SHA256；执行前验证并在执行后重新核对，另记录 AuthWire/Auth 类型、server、Studio UI、Job helper 与 driver 自身 hash。唯一 D 盘 private-profile，TEMP/TMP/APPDATA/LOCALAPPDATA/cache 都明确指向该目录，Python 使用 `-B`。actor 收 permit 后先检查自身位于自有 kill-on-close Job；native timeout 30 秒、controller timeout 45 秒。只终止自有 Job，检查 ActiveProcesses 清零；删除前验证 profile 的绝对路径仍在 QA 目录和 D 盘中。

peer 为测试进程内随机 loopback 端口的合成对端；生产客户端仍走真实 TCP/AuthWire。该证据不是 TLS、正式 AuthService、外部邮件或短信集成，不操作正式服务。root 的完整客户端 CTest 与真实 UI 正常路径属于另外证据，不能混算进这里的独立执行。

所有新增文件在本 D 盘 QA 目录。本任务没有主动 C 盘写入；操作系统、Codex 和其他程序内部不可控写入未测量。
