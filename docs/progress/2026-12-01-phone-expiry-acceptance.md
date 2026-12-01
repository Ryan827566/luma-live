# 手机验证码到期字段：独立 QA（2026-12-01）

状态：独立验收通过。收到 root 新三项 hash 冻结后，仅运行 `--phone-expiry-worker` 一次，30/30 格按独立预期通过，native 0.211 秒、退出码 0。未单独复跑上包 120 格，不构建或改开发源码。

## 修后独立实际结果

18 个非法值均无异常外抛，返回 `invalid_response`；目标操作返回后、followup / Stop 前已 running/auth/token/refresh_token/id_present=0，user_empty/all_cleared=1，两会话 expiry=0。12 个合法值全部保持 seed 的完整 AuthSession，running/auth=1，即使验证码期限为 0 或过去的 1，也不改变既有登录会话。合法 followup_success=1、followup_threw=0、phone_matches=1；非法值没有执行 followup。

30 格 seeded/challenge_seeded/server_ok/stopped=1；每格实际注入 hex、独立算出的格式是否合法、实际公开快照、旧登录时间窗口、后续结果和唯一汇总行均符合预期，无重复/缺漏。private pending 无公开 getter，`pending_observable=0`；仅静态代码支持清私有缓存的结论。Security/sessions/events 未预种非空值（`auxiliary_caches_seeded=0`），不能把 all_cleared 等同于验证过非空辅助缓存清理。

三项冻结输入以及其他六项引用文件共 9 项 SHA256 运行前后完全一致。actor 验证自己位于自有 kill-on-close Job；controller 结束后确认 Job 清零、无错误。唯一 D profile 已删除，随后只读复查确认路径不存在。`native.stderr.log` 与 `controller.log` 均 0 字节。

实际命令，cwd 为 `D:\workspace\luma-live`：

```powershell
python -B 'D:\workspace\luma-live\output\codex-work\20261201-phone-expiry\qa\run_independent.py' 'D:\workspace\luma-live\output\rtc-config-20261029\Release\luma_client_account_tests.exe' --expected-sha256 d202b0ac09e243845eff227511762434791aa29d7ee397b7ac78143e0f6255a5 --expected-source-sha256 c7fa0d9581cb19686dfb216aec3eea40d4ab8fd596def197fb95b57839cdff26 --expected-tests-sha256 f14fe1f9a9bed6c16063a24b32d2f42feeab36372f0742c7e8040217a6de01c2
```

| 输入 | SHA256 |
| --- | --- |
| luma_client_account_tests.exe | `d202b0ac09e243845eff227511762434791aa29d7ee397b7ac78143e0f6255a5` |
| AccountService.cpp | `c7fa0d9581cb19686dfb216aec3eea40d4ab8fd596def197fb95b57839cdff26` |
| AccountServiceTests.cpp | `f14fe1f9a9bed6c16063a24b32d2f42feeab36372f0742c7e8040217a6de01c2` |
| 独立 driver | `d5b6d29510f02fb6d4df5001521039f80c2d10eafda5b494140b9fb2470a58ca` |

`independent-run.json` 保存 30 格独立复算、完整命令/Job 名/profile 环境、9 项前后 hash 与清理证据；`native.stdout.log` 保存原始 byte 输出，末行为 `phone_expiry_summary cases=30 failures=0 status=PASS`。本次完成后没有修改 driver 或重复执行 native。

## 已核对的红测与修复

只读检查 `../release-build-integration-red-20261201.json` 与 `../release-build-identity-red-20261201.log`：构建 23.891 秒通过；实际运行 `--phone-expiry-worker` 1.078 秒、退出码 1，owned Job 清零。独立统计日志为 30 个唯一格，18 FAIL / 12 PASS；empty/alpha/overflow/non_ascii 各两格，共 8 格外抛异常；其余五种非法格式各两格，共 10 格被旧解析器错误接受。18 个无效格全部仍 running=1/auth=1/session_unchanged=1。全部 30 格 seeded/challenge_seeded/server_ok/stopped=1，支持故障来自响应解析而非未成功种入旧状态或协议失败。日志 SHA256：`572be475dca7ee86e2bbf265a51e722534a60a289b4bead2edb9785dd677cd1d`。历史文件名 `identity` 不代表测试范围，实际命令与记录均是 phone expiry。

修后 diff 已只读核对：两个请求都先调用既有 `ParseSessionExpiry(q.fields[2], expires_at)`，成功后才更新 pending challenge，登录手机号赋值也在解析成功之后。拒绝走新 `InvalidPhoneChallengeExpiryLocked()`，调用 `DisconnectLocked()` 并返回 `invalid_response`；后者的 ClearSessionLocked 静态包含公开会话与私有两个 phone challenge/手机号清理。严格数字规则复用上包实现，没有加入必须未来的校验。当前范围未发现阻断项。

## 验收规范与服务端契约

field 2 按非空 ASCII 十进制解析，允许 0..INT64_MAX 及前导零。空值、非数字、超界、正负号、前后空白、尾随垃圾、非 ASCII 数字均拒绝。先完整验证期限，再更新 pending challenge/手机号；非法值无异常外抛，返回 `invalid_response` 并断连清状态。0 和过去时间仍属于可解析的数值，不增加必须未来的限制。

只读核对 `AuthServiceImpl.cpp`：绑定发码返回 `PhoneVerificationIssued`，登录发码返回 `PhoneLoginCodeIssued`，都是 `{challenge_id, debug_code, std::to_string(now_epoch()+5*60)}`。绑定发码须已有有效会话；登录发码对未知手机号与短信供应商失败仍保持成功包形状，避免泄露账号是否存在。因此发码 API 成功不能单独证明外部短信已经投递。

服务端在后续 VerifyPhone / PhoneLogin 检查 challenge 的保存期限。客户端接受 zero/past 仅证明格式兼容；合成 peer 对后续验证的成功响应不代表真实服务器会接受过期验证码。该小包不改变服务端到期判断。

## 旧 pending 风险与可观测边界

旧实现使用 `PendingPhoneChallenge{q.fields[0], std::stoll(q.fields[2])}`。当 stoll 抛异常时，临时对象构造未完成，pending 赋值没有发生；登录手机号赋值也在其后，可能保留旧 challenge / 旧手机号，同时连接和原会话仍存活。这与上包会话字段先改后抛的“部分会话更新”不同，不能混写。stoll 对符号、空格与未核对长度的尾随字符串也可能过于宽松地接受。

pending challenge ID / expires 无公开 getter，且当前客户端的后续 VerifyPhone / LoginWithPhoneCode 使用调用方传入的 challenge，不读取该 pending expiry 做有效性判断；LoginWithPhoneCode 成功后会把 `pending_phone_login_number_` 写到公开 user.phone。因而本包只把后者的正确性作为动态可观测证据，不将私有 pending 的清理声称为直接观测结果。清理路径如经 `DisconnectLocked` → `ClearSessionLocked` 清空私有缓存，只能另标为静态代码结论。

`AccountPanel` 的通用操作后台线程捕获异常并 Stop；不能仅从旧 API 的异常外抛推断 Studio 崩溃。本次不运行 UI；root 的 UI 正常路径与完整回归属于另份证据。

## 固定 30 格矩阵与独立预期

两种 operation 各以 field=2 注入相同 15 值：empty、alpha=`abc`、overflow=`9223372036854775808`、trailing_junk=`4102444800x`、leading_space、plus、minus=`-1`、trailing_space、non_ascii=全角 `１`（前九项拒绝）；future=`4102444800`、leading_zero=`0004102444800`、long_leading_zero=64 个 0 加 future、zero=`0`、past=`1`、int64_max=`9223372036854775807`（后六项接受）。

每格先种入有效 TCP 登录，再取得同操作的旧 challenge / 旧手机号，之后发送目标响应。目标操作返回后、followup / Stop 前采集公开状态：有效值保持原 AuthSession、running/auth/token/refresh_token/identity 和两会话 expiry；非法值应返回 invalid_response，连接、认证和公开会话/安全状态清空。合法值后续 VerifyPhone / PhoneLogin 应成功且公开手机号符合新手机号；非法值不执行后续验证。pending_observable 固定 0，明确没有直接读取私有缓存。

独立 driver 用自己的固定字面值表、ASCII 正则和整数上界复算合法性，核对每格 bytes hex、完整 operation×case 无缺失重复、实际公开状态、seed 时刻、后续结果与汇总行，不只看 native PASS / exit 0。预期拒绝 18 格、接受 12 格；验证码期限为 0 / past 不应改变原登录会话的 IsAuthenticated。

## 执行约束与产物

仅运行 root 冻结 binary + AccountService.cpp + AccountServiceTests.cpp 三项 SHA256；额外保存 wire/types/server/UI/Job helper/driver 自身，共九项运行前后 hash。native 使用 `--phone-expiry-worker`，不调用旧 `--expiry-worker`。真实 TCP 与随机 loopback 端口由测试内有界合成 peer 提供；这不是 TLS、正式 AuthService 或外部短信投递测试。

唯一 D 盘 private-profile，明确设置 APPDATA / LOCALAPPDATA / TEMP / TMP / cache；Python `-B`。actor 收到 permit 后验证其在自有 kill-on-close Job；native timeout 30 秒，controller 45 秒。只清理自有 Job，确认进程数为零；删除前验证 profile 绝对路径仍在本 D 盘 QA 目录。原始 stdout/stderr 按 bytes 保存，避免 Windows 换行二次转换。

所有本包产物在此 D 盘 QA 目录，无主动 C 盘写入。操作系统、Codex 或第三方程序不可控内部写入未测量。
