# 联系人分页独立验收

**2026-12-24 13:14:36 UTC**　真实 Windows 客户端测试耗时 27.057 秒。首轮 42 项全部通过，0 项失败。本机 output/codex-work/20261224-paging/qa/ui-run-01 下的 driver.json 与 summary.json 保留了检查顺序、每次核对的页长、输入哈希和清理状态。

| 项目 | 实测结果 |
|---|---|
| 1–33 | 原有双账号好友申请、拒绝、重新发送、同意、双向联系人及退出清理全部通过。空列表和单人列表的下一页按钮均禁用。 |
| 34–37 | 通过私有管道给发件人增加 101 个合成联系人，加上原有 1 人。按用户 ID 的 ASCII 字节序独立排序，逐字核对每个公开名与 ID。第一页 100 人，第二页 2 人，无遗漏或重复。末页禁用下一页并忽略直接命令，刷新返回第一页。 |
| 38–39 | 模拟加载下一页时存储失败。界面提示失败，旧资料清空，下一页禁用。恢复存储后，刷新和翻页再次得到 100 人及 2 人。 |
| 40–42 | 切换分区、离开账户页及退出后均无原列表残留。切换账号再刷新，只能看到该账号原有的 1 名联系人。 |

## 独立代码审阅

`AuthServiceImpl.cpp` 从连接会话取得账号，68 只带令牌和上一页末尾 ID，首屏使用空 ID。69 返回数量、是否还有下一页以及公开 ID 和显示名。`AuthStore.cpp` 只考虑已接受关系，筛选严格大于上一页末尾 ID 的联系人。内存实现保留最小的 100 个 ID，PostgreSQL 查询按 ID 排序取最多 101 条，用第 101 条判断是否还有下一页。

`AccountService.cpp` 校验页长、标志、严格递增顺序及边界。仅首页收到 `unsupported` 时回退至 66/67。翻页期间发生变化的联系人列表没有快照保证，新增且排序在已读边界之前的联系人需重新刷新才能看到。

## 复验

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$env:TEMP = 'D:\workspace\luma-live\output\codex-temp'
$env:TMP = $env:TEMP
$qa = (Resolve-Path '.\output\codex-work\20261224-paging\qa').Path
$env:APPDATA = $qa
$env:LOCALAPPDATA = $qa
$env:XDG_CACHE_HOME = $qa
$env:PYTHONDONTWRITEBYTECODE = '1'
$run = Join-Path $qa ('ui-' + [guid]::NewGuid().ToString('N'))
python -B .\scripts\windows\test_friend_requests_ui.py .\output\rtc-config-20261029\Release\luma_studio.exe --evidence-dir $run
```

| 输入 | SHA-256，运行前后一致 |
|---|---|
| `luma_studio.exe` | `daadca3be92285f0772e5f07ed70346f49e09f02cd2ccc4ed3274c4378acacc0` |
| `luma_account_ui_fixture.exe` | `e25391db7f0136f81f3d9760a201ca9a0763ef887137a4a942b54af24de6ee57` |
| `test_friend_requests_ui.py` | `1a6379f1df5044efd85a74685487531b63d9d7cf80f6e78e87035fe8febd9acf` |

测试使用 Python 3.14.7、英文界面、180 秒限时 Windows Job 和随机回环端口 45670。仅内存测试进程收到 `LUMALIVE_TEST_PAGING=1`。驱动退出码 0，测试进程已退出，Job 已空，私有资料目录已清理。本轮未实测旧服务、PostgreSQL、TLS 或并发更新。未接触既有客户端、正式账户服务或剪贴板，未读取密码框。项目和可配置缓存均在 D 盘，未主动写入 C 盘，未测量操作系统内部缓存。
