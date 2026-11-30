#ifndef NET_APP_DB_CONTEXT_H
#define NET_APP_DB_CONTEXT_H

#include <stddef.h>
#include <stdint.h>

/*
 * Process-wide DbContext, modeled on EF Core:
 * https://learn.microsoft.com/en-us/ef/core/dbcontext-configuration/
 *
 * sqlite_db is the only sqlite3 connection. This maps C structs to tables
 * (DbSet), creates them on init (EnsureCreated), and exposes insert /
 * update / delete (Add / Update / Remove + SaveChanges).
 *
 * Storage row types use the _db suffix. The database has two tables:
 * alarm (alarm_db_t) and system (system_db_t).
 */

#define DB_PATH_MAX 128
#define DB_ALARM_INFO_MAX 512
#define DB_VERSION_MAX 16
#define DB_SET_MAX_COLS 16

typedef enum db_col_kind {
	DB_COL_INT64 = 0,
	DB_COL_TEXT
} db_col_kind_t;

#define DB_COL_PK (1u << 0)
#define DB_COL_AUTOINC (1u << 1)
#define DB_COL_NOT_NULL (1u << 2)

typedef struct db_column {
	const char *name;
	db_col_kind_t kind;
	size_t offset;
	size_t size;
	unsigned flags;
} db_column_t;

typedef struct db_index {
	const char *name;
	const char *columns;
} db_index_t;

typedef struct db_set {
	const char *table;
	size_t row_size;
	const db_column_t *columns;
	int column_count;
	const db_index_t *indexes;
	int index_count;
} db_set_t;

typedef struct alarm_db {
	int64_t id;
	int64_t channel;
	int64_t time_stamp_us;
	int64_t type;
	char snapshot_path[DB_PATH_MAX];
	char record_path[DB_PATH_MAX];
	char data_path[DB_PATH_MAX];
	char info[DB_ALARM_INFO_MAX];
} alarm_db_t;

typedef struct system_db {
	char version[DB_VERSION_MAX];
} system_db_t;

typedef struct alarm_db_query {
	uint32_t alarm_type;
	uint32_t channel_id;
	uint64_t start_us;
	uint64_t stop_us;
	uint32_t page_no;
	uint32_t page_size;
} alarm_db_query_t;

typedef int (*alarm_db_row_fn)(void *user, const alarm_db_t *row);

extern const db_set_t db_set_alarm;
extern const db_set_t db_set_system;

#define DB_COL_COUNT(arr) (int)(sizeof(arr) / sizeof((arr)[0]))

#define DB_COL_PK_AUTO(st, f, n) \
	{ (n), DB_COL_INT64, offsetof(st, f), sizeof(int64_t), \
	  DB_COL_PK | DB_COL_AUTOINC | DB_COL_NOT_NULL }

#define DB_COL_I64_NN(st, f, n) \
	{ (n), DB_COL_INT64, offsetof(st, f), sizeof(int64_t), DB_COL_NOT_NULL }

#define DB_COL_TXT(st, f, n) \
	{ (n), DB_COL_TEXT, offsetof(st, f), sizeof(((st *)0)->f), 0 }

#define DB_COL_TXT_NN(st, f, n) \
	{ (n), DB_COL_TEXT, offsetof(st, f), sizeof(((st *)0)->f), \
	  DB_COL_NOT_NULL }

int db_context_init(const char *version);
void db_context_uninit(void);
int db_context_delete_files(void);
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

#endif
