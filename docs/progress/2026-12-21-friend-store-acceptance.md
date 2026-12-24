# LumaLive 好友申请存储层独立验收

**通过。** 2026 年 12 月 21 日北京时间 01 时 18 分，独立 QA 在同一台 Windows 主机上验证了内存存储和临时 PostgreSQL 17.11。两个后端各通过 6 组检查，分别输出预期汇总行。数据库的两套建表方式分别通过独立 SQL 约束检查。

| 执行环节 | 结果 | 退出码 | 用时 |
| --- | --- | --- | --- |
| 内存存储 | 6 组通过 | 0 | 0.115 秒 |
| PostgreSQL 存储 | 6 组通过 | 0 | 0.899 秒 |
| 检查程序创建的表 | 16 次非法写入均返回预期 SQLSTATE，其他断言通过 | 0 | 0.323 秒 |
| 在已有表上再次执行 schema.sql | 执行成功 | 0 | 0.208 秒 |
| 在事务内另建空 schema 并执行 schema.sql | 同一套约束检查通过，事务回滚 | 0 | 0.289 秒 |
| 关闭自建 PostgreSQL | 数据库进程和 pg_ctl 均正常退出 | 0 | 0.710 秒 |
| 全流程，含初始化、进程与文件清理 | 16 条短命令全部成功，专属 Job 已空 | 0 | 18.608 秒 |

## 实测及源码复核

1. **校验与缺失用户。** 空 ID、内嵌 NUL、129 字节、自发申请以及非正时间戳均被拒绝，128 字节边界允许。缺失发送者或接收者返回 `UserNotFound`。关闭状态和非法查询均会清掉预先放入的旧结果。
2. **首条申请及重开。** 首次创建后，同向重试返回 `AlreadyPending`，反向申请返回 `IncomingPending`。改名、重复发送和重开均保留原方向与时间戳。内存测试关闭并重开同一存储对象。PostgreSQL 测试在同一个数据库进程内关闭并重建两条存储连接，读取原有数据。**本轮未重启 PostgreSQL。**
3. **删除。** 删除发送者或接收者都会清除对应申请，重建同 ID 用户不会恢复旧申请，无关账户的申请仍在。内存分支在互斥锁内同时更新用户与申请，数据库分支通过两个外键的 `ON DELETE CASCADE` 处理。
4. **同向及反向并发。** 每个后端分别运行一次同向、一次反向竞发。两线程由栅栏同步起跑，内存端共享同一存储对象，数据库端使用两条连接。每次只有一方创建记录，另一方得到正确的待处理状态，收件箱保留胜出记录的方向与时间。源码中数据库通过无序对唯一索引裁决冲突，插入冲突后再用独立语句读取原方向。
5. **顺序与上限。** 写入 105 条记录，时间戳分布于 7 个秒值，含大小写不同且跨第 100 条边界的同秒 ID。逐条核对时间降序、同秒按发送者字节升序及前 100 条截断。删除最前一条后第 101 条进入结果。恢复该用户不会恢复已删除申请。数据库 ID 列使用 `COLLATE "C"`，查询带有明确的两列排序和 `LIMIT 100`。
6. **独立 SQL。** 在两个独立建表路径中，各检查 2 次同向或反向唯一冲突、9 次 CHECK 约束、2 次外键和 3 次非空约束，分别要求 `23505`、`23514`、`23503`、`23502`。覆盖 65 个双字节字符超过 128 字节的情形，还核对索引、两端级联删除、字节序、无关记录。原生测试清理及 SQL 回滚后分别确认用户表与申请表均为零行。

## 隔离与复验

本次从空目录初始化专属集群，仅复用项目中已有的 PostgreSQL 程序和库。首次连接前检查 Job 归属、进程号、数据目录、监听地址及端口归属。SQL 再次确认集群目录和应用身份。本次随机端点为 `127.0.0.1:9219`，测试角色及数据库均为 `luma_friend_test`，角色拥有本库且无管理权限。初始化和应用分别使用独立随机口令。初始化所需的短期文件放在限制访问的私有目录中，用完立即删除。应用连接使用 SCRAM-SHA-256，口令仅经私有标准输入或子进程环境传递，未写入报告和命令行。

测试程序的实际调用为 `luma_friend_request_store_tests.exe` 与 `luma_friend_request_store_tests.exe --test-pg-port 9219`。后者所需的 `LUMA_FRIEND_TEST_PASSWORD` 和 `LUMALIVE_AUTH_LIBPQ_PATH` 由控制器仅向该进程注入。**复验时运行控制器，由它选择新的端口和口令。** 使用 Windows、Python 3.12 或更高版本，以及本次已构建的测试程序。在项目根目录执行以下 PowerShell 命令。

```powershell
Set-Location -LiteralPath 'D:\workspace\luma-live'
$qa = 'D:\workspace\luma-live\output\codex-work\20261221-friend-store\qa'
foreach ($part in 'tmp','appdata','localappdata','cache') {
    New-Item -ItemType Directory -Path (Join-Path $qa $part) -Force | Out-Null
}
$env:TEMP = $env:TMP = Join-Path $qa 'tmp'
$env:APPDATA = Join-Path $qa 'appdata'
$env:LOCALAPPDATA = Join-Path $qa 'localappdata'
$env:XDG_CACHE_HOME = Join-Path $qa 'cache'
$env:PYTHONDONTWRITEBYTECODE = $env:PYTHONNOUSERSITE = $env:PYTHONUTF8 = '1'
& 'C:\Python314\python.exe' -B "$qa\verify_friend_store.py" --sha256 '2b8fdd04609e21e15093ac60f8b3f386170393d67cebb7dae639fc6fe5a40351'
```

仅验内存可加 `--memory-only`。各命令单独限时，两个原生测试各限 65 秒，控制器总限时 310 秒。正常收尾只向经核实的自有集群执行 `pg_ctl -m fast -w -t 15 stop`。控制器随后确认 Job 无活动进程，校验私有目录的绝对路径、随机标记及重定向情况，最后删除该目录。此次已确认目录不存在。未访问正式集群、正式服务或用户账户。QA 文件及可配临时目录均在 D 盘，主动写入 C 盘 0 字节，系统内部写入未测量。

## 证据与限制

本地证据目录为 `D:\workspace\luma-live\output\codex-work\20261221-friend-store\qa\run-ec77b9f43b834e95bcf45deecca683e5`。其中 `actor.json` 记录实际命令、进程信息、退出码和全部 14 项输入摘要，`summary.json` 记录外层验收和清理结果。复核时 14 项输入的运行前、运行后与磁盘哈希完全一致。

| 文件 | SHA-256 |
| --- | --- |
| luma_friend_request_store_tests.exe | `2b8fdd04609e21e15093ac60f8b3f386170393d67cebb7dae639fc6fe5a40351` |
| IAuthStore.hpp | `2c06ca3d1ecbf1627104d76a68526501aeed558929e8d43ad8ceca661ac6a076` |
| AuthStore.cpp | `fef1c1fb92a58f573b0e57fbd838f560d6c9ebe66ccf5b63342cf47867f6162a` |
| FriendRequestStoreTests.cpp | `6c6abb97d0f8867750323ffec00b49ca9244dbcd63dad8510771c285cdfa2e2f` |
| schema.sql | `8f7426cbc28e2eeaf25f9da19b839760c335d7ad135ba53a6c78f3cd3888bf87` |
| verify_friend_store.py | `b84e147f024af27a7d486e37b3be1c5f36fabdbb20eb106cc05a560ffd991c40` |
| constraints.sql | `4d2d015b5372f8d64060c46b4a9e59922dad8977dfd49ae92ea050a318cc880a` |
| actor.json | `61f7ebc149b5a16fcd004b6509e845a347bf009a3f6265826a73877b4f1be65d` |
| summary.json | `d03c6781f4dd13ef61386af4961eefb1d996a45c2238bc92fe267af3cfd5ff8b` |

PostgreSQL 原生测试和重放已有 DDL 的标准错误流分别为 3024、752 字节。控制器为避免记录连接详情仅保存长度，无法据此确认其中的消息级别。两者退出码均为 0，预期检查输出和数据库状态均符合断言。

本次覆盖存储接口和指定版本的临时数据库，不覆盖跨进程重启恢复、存量生产库迁移、异常断电、高并发压力、并发删号竞态、网络协议、界面、申请接受或拒绝、联系人列表和部署。

签署人　Codex 独立 QA 代理 `delivery_verifier`　北京日期 2026 年 12 月 21 日
