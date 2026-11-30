# net_app SQLite 访问库

数据库分两层，对齐 Microsoft EF Core 的 [DbContext](https://learn.microsoft.com/en-us/ef/core/dbcontext-configuration/)。`db_context` 在 `net_common/` 里，随公共头文件对各模块公开；`libs/sqlite/` 是唯一打开 sqlite3 的地方。

| 层 | 文件 | 对应 EF Core | 谁调用 |
| --- | --- | --- | --- |
| 上下文 | `net_common/db_context.h` / `db_context.c` | `DbContext`、`DbSet<T>`、`EnsureCreated`、`Add`/`Update`/`Remove` | 各业务模块（经 `net_common.h`） |
| 连接 | `libs/sqlite/sqlite_db.h` / `sqlite_db.c` | 底层连接 | 仅 `db_context` |

业务模块不包含 `sqlite3.h`，不持有 `sqlite3 *`，不直接 `sqlite_db_exec`。`sqlite_db` 仍是全进程唯一连接。

连接层用法对齐 SQLite 官方 C 接口（[C/C++ Interface](https://sqlite.org/cintro.html)、[事务](https://sqlite.org/lang_transaction.html)）：

- 全进程一个连接。SQLite 同时只允许一个写入者。
- 每条 SQL 在库内走 `prepare` → `bind` → `step` → `finalize`。参数用 `?` 绑定，不把外部字符串拼进 SQL。
- 没有显式事务时，一条语句自己开始并在结束时提交。这是 SQLite 的默认行为。
- 多条写入要快、要一起成功或一起失败时，放进同一个事务。官方说明里，相关写入用 `BEGIN IMMEDIATE` 包住。

`/etc/cfg` 的 JSON 配置继续走 `config_manager`。第一版不做 `ALTER`。

## db_context

启动时 `db_context_init(version)` 打开连接，并按结构体字段映射 `CREATE TABLE IF NOT EXISTS`（EnsureCreated）。表定义是 `db_set_t`（DbSet）：列名、类型、主键、偏移都从 C 结构体来。

当前实体：

```sql
CREATE TABLE IF NOT EXISTS alarm (
  id INTEGER PRIMARY KEY AUTOINCREMENT,
  channel INTEGER NOT NULL,
  time_stamp_us INTEGER NOT NULL,
  type INTEGER NOT NULL,
  snapshot_path TEXT,
  record_path TEXT,
  data_path TEXT,
  info TEXT
);
CREATE INDEX IF NOT EXISTS idx_alarm_ts ON alarm(time_stamp_us);
CREATE INDEX IF NOT EXISTS idx_alarm_lookup ON alarm(type, channel, time_stamp_us);

CREATE TABLE IF NOT EXISTS system (
  version TEXT NOT NULL
);
```

当前只有两张表：`alarm` ↔ `alarm_db_t` / `db_set_alarm`，`system` ↔ `system_db_t` / `db_set_system`。落库结构体后缀为 `_db`。

`system.version` 启动时写入 `g_config.hsi_info.firmware_version`（空则 `NET_APP_VERSION`），单行。`alarm` 行在报警发布时由 `alarm_store` 插入；路径列在 SD 就绪后更新为 `/userdata/parkia/record/{YYYYMMDD}/{type}/{id}/` 下的 `snapshot.jpg`、`record.mp4`、`data.json`。

`GET /storage/alarm_datas` 走 `db_context_query_alarms`（不回调 `alarm/` / `main_process`）。`info` 列原样作为响应 `alarm_info` 对象。循环覆盖删目录后走 `db_context_delete_alarms_by_path_prefix`；格式化 SD 成功后 `db_context_delete_all(&db_set_alarm)` 清空索引。

```c
int db_context_init(const char *version);
void db_context_uninit(void);
int db_context_recreate(const char *version);
int db_context_is_ready(void);

int db_context_insert(const db_set_t *set, void *row);
int db_context_update(const db_set_t *set, const void *row);
int db_context_delete(const db_set_t *set, int64_t id);
int db_context_delete_all(const db_set_t *set);

int db_context_query_alarms(const alarm_db_query_t *query,
                            alarm_db_row_fn on_row, void *user,
                            int64_t *total);
int db_context_delete_alarms_by_path_prefix(const char *prefix);
```

| 函数 | 作用 |
| --- | --- |
| `db_context_init` | 打开连接并按 `db_set_*` 建表、写 `system.version` |
| `db_context_uninit` | 关闭连接 |
| `db_context_delete_files` | 关闭连接并删除库文件与 journal（恢复出厂） |
| `db_context_recreate` | 删库文件后重新 init |
| `db_context_insert` | 按结构体插入；自增主键写回 `row->id` |
| `db_context_update` | 按主键更新其余列 |
| `db_context_delete` | 按主键删除一行 |
| `db_context_delete_all` | 清空该表（格式化 SD 成功后用来清空 `alarm`） |
| `db_context_query_alarms` | 按类型/通道/时间分页查 `alarm`；`page_size=0` 只返回 `total` |
| `db_context_delete_alarms_by_path_prefix` | 循环覆盖删除目录后，按 `snapshot_path` / `record_path` / `data_path` 前缀清行 |

`insert` / `update` / `delete` 立刻落盘（Add / Update / Remove + SaveChanges）。返回值与现有 libs 一致：`0` 成功，`-1` 失败。

```c
alarm_db_t row;
memset(&row, 0, sizeof(row));
row.channel = NET_ALARM_CHANNEL_ID;
row.time_stamp_us = (int64_t)event->timestamp_us;
row.type = event->type;
if (db_context_insert(&db_set_alarm, &row) != 0)
	return -1;
event->id = row.id;
```

`main.c` 在 `config_init()` 成功后调用 `db_context_init()`，退出时在 `config_uninit()` 之前调用 `db_context_uninit()`。打开失败只记日志，配置和实时报警照常启动。

恢复出厂：`config_reset_factory_defaults()` 会删掉 `net_app.db` 及其 journal，随后 `db_context_delete_files()` 关闭连接再删一次。重启后 `db_context_init()` 再建空表。

## 位置与依赖

| 项 | 选择 |
| --- | --- |
| 源码 | `net_common/db_context.*`、`libs/sqlite/sqlite_db.*` |
| 引擎 | 系统 `libsqlite3`（Buildroot `sqlite` 3.44.2） |
| 库文件 | `/userdata/parkia/db/net_app.db` |
| 链接范围 | 仅 `net_app` |

`buildroot/package/net_app/net_app.mk` 的 `NET_APP_DEPENDENCIES` 加上 `sqlite`。`CMakeLists.txt` 把 `net_common/db_context.c` 与 `libs/sqlite/sqlite_db.c` 加入 `NET_APP_SOURCES` 并链接 `sqlite3`。不把 SQLite 源码放进本仓库。

库文件在根文件系统的 UBIFS 上。tiny OTA 只换 app 槽位，文件会留下。整包升级重写 rootfs 时文件消失。

## 连接层（sqlite_db）

仅 `net_common/db_context` 调用。失败由本库写日志，不再另设取错误字符串的函数。

```c
int sqlite_db_open(void);
void sqlite_db_close(void);
int sqlite_db_is_open(void);

int sqlite_db_exec(const char *sql,
                   const sqlite_db_value_t *args, int arg_count,
                   sqlite_db_row_fn on_row, void *user);

int sqlite_db_tx(sqlite_db_tx_fn fn, void *user);
```

```c
typedef enum sqlite_db_type {
	SQLITE_DB_NULL = 0,
	SQLITE_DB_INT64,
	SQLITE_DB_DOUBLE,
	SQLITE_DB_TEXT
} sqlite_db_type_t;

typedef struct sqlite_db_value {
	sqlite_db_type_t type;
	int64_t i64;
	double real;
	const char *text; /* SQLITE_DB_TEXT，以 \0 结尾 */
} sqlite_db_value_t;

/* 返回 0 继续下一行，非 0 停止并把该值返回给调用方。 */
typedef int (*sqlite_db_row_fn)(void *user, int col_count,
				const sqlite_db_value_t *cols);

/* 返回 0 提交，非 0 回滚。 */
typedef int (*sqlite_db_tx_fn)(void *user);
```

| 函数 | 作用 |
| --- | --- |
| `sqlite_db_open` | 创建目录，打开固定路径，设置下面的 PRAGMA |
| `sqlite_db_close` | 关掉这一个连接 |
| `sqlite_db_exec` | 执行一条语句。`on_row` 为 `NULL` 时用于建表、插入、更新、删除 |
| `sqlite_db_tx` | 持有锁，执行 `BEGIN IMMEDIATE`，调用 `fn`。`fn` 里可以多次 `sqlite_db_exec`。`fn` 返回 `0` 则 `COMMIT`，否则 `ROLLBACK` |

约定：

- `args` 顺序对应 SQL 里的 `?`。没有参数时 `args` 为 `NULL`，`arg_count` 为 `0`。
- `on_row` 在锁内调用。回调里只读本行，不再调用 `sqlite_db_tx`。`text` 指针只在本次回调内有效。
- 插入后要拿行号时，再执行 `SELECT last_insert_rowid()`。这是 SQLite 自带的函数，不另做接口。
- 时间用 `INTEGER`。整数列用 `SQLITE_DB_INT64`，温度用 `SQLITE_DB_DOUBLE`，短字符串用 `SQLITE_DB_TEXT`。

## 打开时固定的参数

调用方不能改。依据是 SQLite 的 [PRAGMA](https://sqlite.org/pragma.html) 和 [Atomic Commit](https://sqlite.org/atomiccommit.html)：

| PRAGMA | 值 | 依据 |
| --- | --- | --- |
| `journal_mode` | `PERSIST` | 回滚日志。提交时改写日志头，不每次删除日志文件。适合同步的嵌入式文件系统 |
| `synchronous` | `FULL` | 回滚日志模式下，提交前把内容同步到存储介质，避免断电损坏 |
| `foreign_keys` | `ON` | 外键默认关闭，必须在每次打开连接时打开 |
| `cache_size` | `-256` | 页缓存约 256KB。默认约 2MB，这颗板子上 CMA 已占 32MB |
| `temp_store` | `MEMORY` | 临时结果留在内存 |
| `busy_timeout` | `1000` | 遇到锁最多等 1 秒 |

桌面和服务器上常见的是 `journal_mode=WAL` 加 `synchronous=NORMAL`。WAL 会在库旁边留下 `-wal` 和 `-shm`，并依赖共享内存。本机根文件系统是 UBIFS，这里用 `PERSIST` 回滚日志。

进程内一把互斥锁。`sqlite_db_exec` 在锁内做完一条语句再释放。`sqlite_db_tx` 在整个回调期间持有这把锁。视频采集和编码线程不调用本库。

## 验收

- 交叉编译链接 sysroot 里的 `libsqlite3`。
- 首次启动生成 `/userdata/parkia/db/net_app.db`，`journal_mode` 为 `persist`，`synchronous` 为 `2`，并有 `alarm` / `system` 表。
- 一条 `db_context_insert` 返回后断电再开机，该行还在。
- `sqlite_db_tx` 中途失败时，这次回调里的写入都不在。
- 业务模块的源文件不包含 `sqlite3.h`，也不直接调用 `sqlite_db_*`。
