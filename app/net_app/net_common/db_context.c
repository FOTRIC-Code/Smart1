#include "db_context.h"

#include "libs/sqlite/sqlite_db.h"

#include "libs/log/log.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define DB_SQL_MAX 768
#define DB_MAX_BIND DB_SET_MAX_COLS

static int s_ready;
static char s_version[DB_VERSION_MAX];

static const db_column_t s_alarm_cols[] = {
	DB_COL_PK_AUTO(alarm_db_t, id, "id"),
	DB_COL_I64_NN(alarm_db_t, channel, "channel"),
	DB_COL_I64_NN(alarm_db_t, time_stamp_us, "time_stamp_us"),
	DB_COL_I64_NN(alarm_db_t, type, "type"),
	DB_COL_TXT(alarm_db_t, snapshot_path, "snapshot_path"),
	DB_COL_TXT(alarm_db_t, record_path, "record_path"),
	DB_COL_TXT(alarm_db_t, data_path, "data_path"),
	DB_COL_TXT(alarm_db_t, info, "info"),
};

static const db_index_t s_alarm_indexes[] = {
	{ "idx_alarm_ts", "time_stamp_us" },
	{ "idx_alarm_lookup", "type, channel, time_stamp_us" },
};

static const db_column_t s_system_cols[] = {
	DB_COL_TXT_NN(system_db_t, version, "version"),
};

const db_set_t db_set_alarm = {
	"alarm",
	sizeof(alarm_db_t),
	s_alarm_cols,
	DB_COL_COUNT(s_alarm_cols),
	s_alarm_indexes,
	DB_COL_COUNT(s_alarm_indexes),
};

const db_set_t db_set_system = {
	"system",
	sizeof(system_db_t),
	s_system_cols,
	DB_COL_COUNT(s_system_cols),
	NULL,
	0,
};

static const db_set_t *const s_sets[] = { &db_set_alarm, &db_set_system };

static int sql_append(char *sql, size_t sql_size, int *used, const char *part)
{
	int n;

	if (!sql || !used || !part || sql_size == 0)
		return -1;
	n = snprintf(sql + *used, sql_size - (size_t)*used, "%s", part);
	if (n < 0 || (size_t)*used + (size_t)n >= sql_size)
		return -1;
	*used += n;
	return 0;
}

static const char *sql_type(const db_column_t *col)
{
	if (!col)
		return "TEXT";
	if ((col->flags & DB_COL_PK) && (col->flags & DB_COL_AUTOINC))
		return "INTEGER PRIMARY KEY AUTOINCREMENT";
	if (col->kind == DB_COL_INT64)
		return (col->flags & DB_COL_NOT_NULL) ? "INTEGER NOT NULL" :
							"INTEGER";
	return (col->flags & DB_COL_NOT_NULL) ? "TEXT NOT NULL" : "TEXT";
}

static const db_column_t *find_pk(const db_set_t *set)
{
	int i;

	if (!set)
		return NULL;
	for (i = 0; i < set->column_count; i++) {
		if (set->columns[i].flags & DB_COL_PK)
			return &set->columns[i];
	}
	return NULL;
}

static int col_is_auto_pk(const db_column_t *col)
{
	return col && (col->flags & DB_COL_PK) && (col->flags & DB_COL_AUTOINC);
}

static void bind_column(const db_column_t *col, const void *row,
			sqlite_db_value_t *arg)
{
	const char *p = (const char *)row + col->offset;

	memset(arg, 0, sizeof(*arg));
	if (col->kind == DB_COL_INT64) {
		arg->type = SQLITE_DB_INT64;
		arg->i64 = *(const int64_t *)p;
		return;
	}
	arg->text = p;
	if (!p[0] && !(col->flags & DB_COL_NOT_NULL))
		arg->type = SQLITE_DB_NULL;
	else
		arg->type = SQLITE_DB_TEXT;
}

static void fill_column(const db_column_t *col, void *row,
			const sqlite_db_value_t *val)
{
	char *p = (char *)row + col->offset;

	if (col->kind == DB_COL_INT64) {
		*(int64_t *)p = (val && val->type == SQLITE_DB_INT64) ?
					val->i64 :
					0;
		return;
	}
	if (val && val->type == SQLITE_DB_TEXT && val->text)
		snprintf(p, col->size, "%s", val->text);
	else
		p[0] = '\0';
}

static int ensure_set(const db_set_t *set)
{
	char sql[DB_SQL_MAX];
	int used = 0;
	int i;

	if (!set || !set->table || !set->columns || set->column_count <= 0)
		return -1;
	if (sql_append(sql, sizeof(sql), &used, "CREATE TABLE IF NOT EXISTS ") !=
		    0 ||
	    sql_append(sql, sizeof(sql), &used, set->table) != 0 ||
	    sql_append(sql, sizeof(sql), &used, " (") != 0)
		return -1;
	for (i = 0; i < set->column_count; i++) {
		if (i > 0 && sql_append(sql, sizeof(sql), &used, ",") != 0)
			return -1;
		if (sql_append(sql, sizeof(sql), &used, set->columns[i].name) !=
			    0 ||
		    sql_append(sql, sizeof(sql), &used, " ") != 0 ||
		    sql_append(sql, sizeof(sql), &used,
			       sql_type(&set->columns[i])) != 0)
			return -1;
	}
	if (sql_append(sql, sizeof(sql), &used, ")") != 0)
		return -1;
	if (sqlite_db_exec(sql, NULL, 0, NULL, NULL) != 0)
		return -1;
	for (i = 0; i < set->index_count; i++) {
		used = 0;
		if (sql_append(sql, sizeof(sql), &used,
			       "CREATE INDEX IF NOT EXISTS ") != 0 ||
		    sql_append(sql, sizeof(sql), &used, set->indexes[i].name) !=
			    0 ||
		    sql_append(sql, sizeof(sql), &used, " ON ") != 0 ||
		    sql_append(sql, sizeof(sql), &used, set->table) != 0 ||
		    sql_append(sql, sizeof(sql), &used, "(") != 0 ||
		    sql_append(sql, sizeof(sql), &used,
			       set->indexes[i].columns) != 0 ||
		    sql_append(sql, sizeof(sql), &used, ")") != 0)
			return -1;
		if (sqlite_db_exec(sql, NULL, 0, NULL, NULL) != 0)
			return -1;
	}
	return 0;
}

typedef struct {
	const db_set_t *set;
	void *row;
} insert_tx_t;

static int on_rowid(void *user, int col_count, const sqlite_db_value_t *cols)
{
	int64_t *id = user;

	if (!id || col_count < 1 || cols[0].type != SQLITE_DB_INT64)
		return -1;
	*id = cols[0].i64;
	return 0;
}

static int insert_tx(void *user)
{
	insert_tx_t *job = user;
	const db_set_t *set;
	char sql[DB_SQL_MAX];
	sqlite_db_value_t args[DB_MAX_BIND];
	int bind_index[DB_MAX_BIND];
	int used = 0;
	int nbind = 0;
	int i;
	const db_column_t *pk;

	set = job->set;
	if (sql_append(sql, sizeof(sql), &used, "INSERT INTO ") != 0 ||
	    sql_append(sql, sizeof(sql), &used, set->table) != 0 ||
	    sql_append(sql, sizeof(sql), &used, "(") != 0)
		return -1;
	for (i = 0; i < set->column_count; i++) {
		if (col_is_auto_pk(&set->columns[i]))
			continue;
		if (nbind >= DB_MAX_BIND)
			return -1;
		if (nbind > 0 && sql_append(sql, sizeof(sql), &used, ",") != 0)
			return -1;
		if (sql_append(sql, sizeof(sql), &used, set->columns[i].name) !=
		    0)
			return -1;
		bind_index[nbind++] = i;
	}
	if (sql_append(sql, sizeof(sql), &used, ") VALUES(") != 0)
		return -1;
	for (i = 0; i < nbind; i++) {
		if (i > 0 && sql_append(sql, sizeof(sql), &used, ",") != 0)
			return -1;
		if (sql_append(sql, sizeof(sql), &used, "?") != 0)
			return -1;
		bind_column(&set->columns[bind_index[i]], job->row, &args[i]);
	}
	if (sql_append(sql, sizeof(sql), &used, ")") != 0)
		return -1;
	if (sqlite_db_exec(sql, args, nbind, NULL, NULL) != 0)
		return -1;
	pk = find_pk(set);
	if (pk && col_is_auto_pk(pk)) {
		int64_t id = 0;

		if (sqlite_db_exec("SELECT last_insert_rowid()", NULL, 0,
				   on_rowid, &id) != 0)
			return -1;
		*(int64_t *)((char *)job->row + pk->offset) = id;
	}
	return 0;
}

int db_context_insert(const db_set_t *set, void *row)
{
	insert_tx_t job;

	if (!s_ready || !set || !row)
		return -1;
	job.set = set;
	job.row = row;
	return sqlite_db_tx(insert_tx, &job);
}

int db_context_update(const db_set_t *set, const void *row)
{
	const db_column_t *pk;
	char sql[DB_SQL_MAX];
	sqlite_db_value_t args[DB_MAX_BIND];
	int used = 0;
	int nbind = 0;
	int i;

	if (!s_ready || !set || !row)
		return -1;
	pk = find_pk(set);
	if (!pk)
		return -1;
	if (sql_append(sql, sizeof(sql), &used, "UPDATE ") != 0 ||
	    sql_append(sql, sizeof(sql), &used, set->table) != 0 ||
	    sql_append(sql, sizeof(sql), &used, " SET ") != 0)
		return -1;
	for (i = 0; i < set->column_count; i++) {
		if (&set->columns[i] == pk)
			continue;
		if (nbind >= DB_MAX_BIND - 1)
			return -1;
		if (nbind > 0 && sql_append(sql, sizeof(sql), &used, ",") != 0)
			return -1;
		if (sql_append(sql, sizeof(sql), &used, set->columns[i].name) !=
			    0 ||
		    sql_append(sql, sizeof(sql), &used, "=?") != 0)
			return -1;
		bind_column(&set->columns[i], row, &args[nbind]);
		nbind++;
	}
	if (sql_append(sql, sizeof(sql), &used, " WHERE ") != 0 ||
	    sql_append(sql, sizeof(sql), &used, pk->name) != 0 ||
	    sql_append(sql, sizeof(sql), &used, "=?") != 0)
		return -1;
	bind_column(pk, row, &args[nbind]);
	nbind++;
	return sqlite_db_exec(sql, args, nbind, NULL, NULL);
}

int db_context_delete(const db_set_t *set, int64_t id)
{
	const db_column_t *pk;
	char sql[DB_SQL_MAX];
	sqlite_db_value_t arg;
	int used = 0;

	if (!s_ready || !set)
		return -1;
	pk = find_pk(set);
	if (!pk)
		return -1;
	if (sql_append(sql, sizeof(sql), &used, "DELETE FROM ") != 0 ||
	    sql_append(sql, sizeof(sql), &used, set->table) != 0 ||
	    sql_append(sql, sizeof(sql), &used, " WHERE ") != 0 ||
	    sql_append(sql, sizeof(sql), &used, pk->name) != 0 ||
	    sql_append(sql, sizeof(sql), &used, "=?") != 0)
		return -1;
	arg.type = SQLITE_DB_INT64;
	arg.i64 = id;
	return sqlite_db_exec(sql, &arg, 1, NULL, NULL);
}

int db_context_delete_all(const db_set_t *set)
{
	char sql[DB_SQL_MAX];
	int used = 0;

	if (!s_ready || !set)
		return -1;
	if (sql_append(sql, sizeof(sql), &used, "DELETE FROM ") != 0 ||
	    sql_append(sql, sizeof(sql), &used, set->table) != 0)
		return -1;
	return sqlite_db_exec(sql, NULL, 0, NULL, NULL);
}

static int set_system_version(const char *version)
{
	system_db_t row;

	memset(&row, 0, sizeof(row));
	snprintf(row.version, sizeof(row.version), "%s",
		 version && version[0] ? version : "0");
	if (db_context_delete_all(&db_set_system) != 0)
		return -1;
	return db_context_insert(&db_set_system, &row);
}

static int ensure_created(const char *version)
{
	size_t i;

	for (i = 0; i < sizeof(s_sets) / sizeof(s_sets[0]); i++) {
		if (ensure_set(s_sets[i]) != 0)
			return -1;
	}
	s_ready = 1;
	if (set_system_version(version) != 0)
		LOGW("db_context: system.version write failed");
	return 0;
}

int db_context_init(const char *version)
{
	snprintf(s_version, sizeof(s_version), "%s",
		 version && version[0] ? version : "0");
	if (sqlite_db_open() != 0) {
		s_ready = 0;
		return -1;
	}
	if (ensure_created(s_version) != 0) {
		s_ready = 0;
		sqlite_db_close();
		return -1;
	}
	LOGI("db_context ready");
	return 0;
}

void db_context_uninit(void)
{
	s_ready = 0;
	sqlite_db_close();
}

int db_context_delete_files(void)
{
	int rc = 0;

	db_context_uninit();
	if (unlink(SQLITE_DB_PATH) != 0 && errno != ENOENT) {
		LOGW("db_context: unlink %s failed: %s", SQLITE_DB_PATH,
		     strerror(errno));
		rc = -1;
	}
	if (unlink(SQLITE_DB_PATH "-journal") != 0 && errno != ENOENT) {
		LOGW("db_context: unlink %s-journal failed: %s", SQLITE_DB_PATH,
		     strerror(errno));
		rc = -1;
	}
	return rc;
}

int db_context_recreate(const char *version)
{
	if (db_context_delete_files() != 0)
		return -1;
	return db_context_init(version);
}

int db_context_is_ready(void)
{
	return s_ready && sqlite_db_is_open();
}

typedef struct {
	alarm_db_t *row;
} alarm_fill_t;

static int on_alarm_entity(void *user, int col_count,
			   const sqlite_db_value_t *cols)
{
	alarm_fill_t *fill = user;
	int i;

	if (!fill || !fill->row || col_count < db_set_alarm.column_count)
		return -1;
	memset(fill->row, 0, sizeof(*fill->row));
	for (i = 0; i < db_set_alarm.column_count; i++)
		fill_column(&db_set_alarm.columns[i], fill->row, &cols[i]);
	return 0;
}

typedef struct {
	const alarm_db_query_t *query;
	alarm_db_row_fn on_row;
	void *user;
	int64_t total;
	int count;
} alarm_query_tx_t;

static void bind_alarm_filters(sqlite_db_value_t *args,
			       const alarm_db_query_t *q)
{
	args[0].type = SQLITE_DB_INT64;
	args[0].i64 = q->alarm_type;
	args[1].type = SQLITE_DB_INT64;
	args[1].i64 = q->alarm_type;
	args[2].type = SQLITE_DB_INT64;
	args[2].i64 = q->channel_id;
	args[3].type = SQLITE_DB_INT64;
	args[3].i64 = q->channel_id;
	args[4].type = SQLITE_DB_INT64;
	args[4].i64 = (int64_t)q->start_us;
	args[5].type = SQLITE_DB_INT64;
	args[5].i64 = (int64_t)q->start_us;
	args[6].type = SQLITE_DB_INT64;
	args[6].i64 = (int64_t)q->stop_us;
	args[7].type = SQLITE_DB_INT64;
	args[7].i64 = (int64_t)q->stop_us;
}

static int on_count(void *user, int col_count, const sqlite_db_value_t *cols)
{
	int64_t *total = user;

	if (!total || col_count < 1 || cols[0].type != SQLITE_DB_INT64)
		return -1;
	*total = cols[0].i64;
	return 0;
}

static int on_alarm_page_row(void *user, int col_count,
			     const sqlite_db_value_t *cols)
{
	alarm_query_tx_t *job = user;
	alarm_db_t row;
	alarm_fill_t fill = { .row = &row };

	if (on_alarm_entity(&fill, col_count, cols) != 0)
		return -1;
	if (job->on_row && job->on_row(job->user, &row) != 0)
		return -1;
	job->count++;
	return 0;
}

static int query_alarms_tx(void *user)
{
	alarm_query_tx_t *job = user;
	sqlite_db_value_t args[10];
	char sql[DB_SQL_MAX];
	int used = 0;
	int i;

	bind_alarm_filters(args, job->query);
	if (sql_append(sql, sizeof(sql), &used,
		       "SELECT COUNT(*) FROM alarm WHERE "
		       "(? = 0 OR type = ?) AND (? = 0 OR channel = ?) AND "
		       "(? = 0 OR time_stamp_us >= ?) AND "
		       "(? = 0 OR time_stamp_us <= ?)") != 0)
		return -1;
	if (sqlite_db_exec(sql, args, 8, on_count, &job->total) != 0)
		return -1;
	if (job->query->page_size == 0 || !job->on_row)
		return 0;
	used = 0;
	if (sql_append(sql, sizeof(sql), &used, "SELECT ") != 0)
		return -1;
	for (i = 0; i < db_set_alarm.column_count; i++) {
		if (i > 0 && sql_append(sql, sizeof(sql), &used, ",") != 0)
			return -1;
		if (sql_append(sql, sizeof(sql), &used,
			       db_set_alarm.columns[i].name) != 0)
			return -1;
	}
	if (sql_append(sql, sizeof(sql), &used,
		       " FROM alarm WHERE "
		       "(? = 0 OR type = ?) AND (? = 0 OR channel = ?) AND "
		       "(? = 0 OR time_stamp_us >= ?) AND "
		       "(? = 0 OR time_stamp_us <= ?) "
		       "ORDER BY time_stamp_us DESC, id DESC LIMIT ? OFFSET ?") !=
	    0)
		return -1;
	args[8].type = SQLITE_DB_INT64;
	args[8].i64 = job->query->page_size;
	args[9].type = SQLITE_DB_INT64;
	args[9].i64 = (int64_t)((uint64_t)job->query->page_no *
				job->query->page_size);
	return sqlite_db_exec(sql, args, 10, on_alarm_page_row, job);
}

int db_context_query_alarms(const alarm_db_query_t *query,
			    alarm_db_row_fn on_row, void *user, int64_t *total)
{
	alarm_query_tx_t job;

	if (!s_ready || !query)
		return -1;
	memset(&job, 0, sizeof(job));
	job.query = query;
	job.on_row = on_row;
	job.user = user;
	if (sqlite_db_tx(query_alarms_tx, &job) != 0)
		return -1;
	if (total)
		*total = job.total;
	return 0;
}

int db_context_delete_alarms_by_path_prefix(const char *prefix)
{
	sqlite_db_value_t args[3];
	char pat[DB_PATH_MAX + 8];
	int n;

	if (!s_ready || !prefix || !prefix[0])
		return -1;
	n = snprintf(pat, sizeof(pat), "%s%%", prefix);
	if (n < 0 || (size_t)n >= sizeof(pat))
		return -1;
	memset(args, 0, sizeof(args));
	args[0].type = SQLITE_DB_TEXT;
	args[0].text = pat;
	args[1].type = SQLITE_DB_TEXT;
	args[1].text = pat;
	args[2].type = SQLITE_DB_TEXT;
	args[2].text = pat;
	return sqlite_db_exec("DELETE FROM alarm WHERE snapshot_path LIKE ? "
			      "OR record_path LIKE ? OR data_path LIKE ?",
			      args, 3, NULL, NULL);
}
