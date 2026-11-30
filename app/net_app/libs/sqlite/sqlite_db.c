#include "libs/sqlite/sqlite_db.h"

#include "libs/file/file_util.h"
#include "libs/log/log.h"

#include <ctype.h>
#include <pthread.h>
#include <sqlite3.h>
#include <string.h>

#define SQLITE_DB_MAX_COLS 32

static sqlite3 *s_db;
static int s_in_tx;
static int s_stepping;
static pthread_mutex_t s_lock;
static pthread_once_t s_lock_once = PTHREAD_ONCE_INIT;

static void init_lock(void)
{
	pthread_mutexattr_t attr;

	pthread_mutexattr_init(&attr);
	pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&s_lock, &attr);
	pthread_mutexattr_destroy(&attr);
}

static void db_lock(void)
{
	pthread_once(&s_lock_once, init_lock);
	pthread_mutex_lock(&s_lock);
}

static void db_unlock(void)
{
	pthread_mutex_unlock(&s_lock);
}

static void log_db(const char *what)
{
	LOGE("%s: %s", what, s_db ? sqlite3_errmsg(s_db) : "database is not open");
}

static int tail_is_empty(const char *tail)
{
	if (!tail)
		return 1;
	while (*tail) {
		if (!isspace((unsigned char)*tail))
			return 0;
		tail++;
	}
	return 1;
}

static int bind_args(sqlite3_stmt *stmt, const sqlite_db_value_t *args,
		     int arg_count)
{
	int i;
	int expect;

	if (arg_count < 0 || (arg_count > 0 && !args)) {
		LOGE("sqlite bind arguments are missing");
		return -1;
	}
	expect = sqlite3_bind_parameter_count(stmt);
	if (arg_count != expect) {
		LOGE("sqlite bind count %d, statement expects %d", arg_count, expect);
		return -1;
	}
	for (i = 0; i < arg_count; i++) {
		int rc;
		int index = i + 1;

		switch (args[i].type) {
		case SQLITE_DB_NULL:
			rc = sqlite3_bind_null(stmt, index);
			break;
		case SQLITE_DB_INT64:
			rc = sqlite3_bind_int64(stmt, index, args[i].i64);
			break;
		case SQLITE_DB_DOUBLE:
			rc = sqlite3_bind_double(stmt, index, args[i].real);
			break;
		case SQLITE_DB_TEXT:
			if (!args[i].text)
				rc = sqlite3_bind_null(stmt, index);
			else
				rc = sqlite3_bind_text(stmt, index, args[i].text, -1,
						       SQLITE_STATIC);
			break;
		default:
			LOGE("sqlite bind type %d is unknown", (int)args[i].type);
			return -1;
		}
		if (rc != SQLITE_OK) {
			log_db("sqlite bind");
			return -1;
		}
	}
	return 0;
}

static int fill_column(sqlite3_stmt *stmt, int index, sqlite_db_value_t *out)
{
	memset(out, 0, sizeof(*out));
	switch (sqlite3_column_type(stmt, index)) {
	case SQLITE_NULL:
		out->type = SQLITE_DB_NULL;
		return 0;
	case SQLITE_INTEGER:
		out->type = SQLITE_DB_INT64;
		out->i64 = sqlite3_column_int64(stmt, index);
		return 0;
	case SQLITE_FLOAT:
		out->type = SQLITE_DB_DOUBLE;
		out->real = sqlite3_column_double(stmt, index);
		return 0;
	case SQLITE_TEXT:
		out->type = SQLITE_DB_TEXT;
		out->text = (const char *)sqlite3_column_text(stmt, index);
		if (!out->text)
			out->text = "";
		return 0;
	default:
		LOGE("sqlite column %d is a blob; this library does not return blobs",
		     index);
		return -1;
	}
}

static int exec_unlocked(const char *sql, const sqlite_db_value_t *args,
			 int arg_count, sqlite_db_row_fn on_row, void *user)
{
	sqlite3_stmt *stmt = NULL;
	const char *tail = NULL;
	int rc;

	if (!s_db) {
		LOGE("sqlite database is not open");
		return -1;
	}
	if (s_stepping) {
		LOGE("sqlite_db_exec called from a row callback");
		return -1;
	}
	if (!sql || !sql[0]) {
		LOGE("sqlite statement is empty");
		return -1;
	}

	rc = sqlite3_prepare_v2(s_db, sql, -1, &stmt, &tail);
	if (rc != SQLITE_OK || !stmt) {
		log_db("sqlite prepare");
		sqlite3_finalize(stmt);
		return -1;
	}
	if (!tail_is_empty(tail)) {
		LOGE("sqlite_db_exec accepts one statement");
		sqlite3_finalize(stmt);
		return -1;
	}
	if (bind_args(stmt, args, arg_count) != 0) {
		sqlite3_finalize(stmt);
		return -1;
	}

	for (;;) {
		rc = sqlite3_step(stmt);
		if (rc == SQLITE_ROW) {
			sqlite_db_value_t cols[SQLITE_DB_MAX_COLS];
			int col_count;
			int stop;
			int col;

			if (!on_row)
				continue;
			col_count = sqlite3_column_count(stmt);
			if (col_count < 0 || col_count > SQLITE_DB_MAX_COLS) {
				LOGE("sqlite result has %d columns", col_count);
				sqlite3_finalize(stmt);
				return -1;
			}
			for (col = 0; col < col_count; col++) {
				if (fill_column(stmt, col, &cols[col]) != 0) {
					sqlite3_finalize(stmt);
					return -1;
				}
			}
			s_stepping = 1;
			stop = on_row(user, col_count, cols);
			s_stepping = 0;
			if (stop != 0) {
				sqlite3_finalize(stmt);
				return stop;
			}
			continue;
		}
		if (rc == SQLITE_DONE)
			break;
		log_db("sqlite step");
		sqlite3_finalize(stmt);
		return -1;
	}

	sqlite3_finalize(stmt);
	return 0;
}

struct pragma_match {
	const char *expect;
	int ok;
};

static int pragma_on_row(void *user, int col_count, const sqlite_db_value_t *cols)
{
	struct pragma_match *match = user;

	if (col_count < 1 || !cols)
		return 0;
	if (cols[0].type == SQLITE_DB_TEXT && cols[0].text &&
	    strcmp(cols[0].text, match->expect) == 0)
		match->ok = 1;
	return 0;
}

static int pragma_text_is(const char *sql, const char *expect)
{
	struct pragma_match match = { expect, 0 };

	if (exec_unlocked(sql, NULL, 0, pragma_on_row, &match) != 0)
		return -1;
	if (!match.ok) {
		LOGE("sqlite pragma did not apply: %s", sql);
		return -1;
	}
	return 0;
}

int sqlite_db_open(void)
{
	static const char *const setup[] = {
		"PRAGMA synchronous=FULL",
		"PRAGMA foreign_keys=ON",
		"PRAGMA cache_size=-256",
		"PRAGMA temp_store=MEMORY",
		"PRAGMA busy_timeout=1000",
	};
	size_t i;
	int rc;

	db_lock();
	if (s_db) {
		db_unlock();
		return 0;
	}
	if (file_ensure_dir(SQLITE_DB_PATH) != 0) {
		LOGE("sqlite directory for %s could not be created", SQLITE_DB_PATH);
		db_unlock();
		return -1;
	}
	rc = sqlite3_open(SQLITE_DB_PATH, &s_db);
	if (rc != SQLITE_OK) {
		log_db("sqlite open");
		sqlite3_close(s_db);
		s_db = NULL;
		db_unlock();
		return -1;
	}
	if (pragma_text_is("PRAGMA journal_mode=PERSIST", "persist") != 0) {
		sqlite3_close(s_db);
		s_db = NULL;
		db_unlock();
		return -1;
	}
	for (i = 0; i < sizeof(setup) / sizeof(setup[0]); i++) {
		if (exec_unlocked(setup[i], NULL, 0, NULL, NULL) != 0) {
			sqlite3_close(s_db);
			s_db = NULL;
			db_unlock();
			return -1;
		}
	}
	db_unlock();
	LOGI("sqlite open %s", SQLITE_DB_PATH);
	return 0;
}

int sqlite_db_is_open(void)
{
	int open;

	db_lock();
	open = s_db != NULL;
	db_unlock();
	return open;
}

void sqlite_db_close(void)
{
	db_lock();
	if (s_in_tx || s_stepping) {
		LOGE("sqlite_db_close ignored during exec or transaction");
		db_unlock();
		return;
	}
	if (s_db) {
		sqlite3_close(s_db);
		s_db = NULL;
	}
	db_unlock();
}

int sqlite_db_exec(const char *sql, const sqlite_db_value_t *args, int arg_count,
		   sqlite_db_row_fn on_row, void *user)
{
	int rc;

	db_lock();
	rc = exec_unlocked(sql, args, arg_count, on_row, user);
	db_unlock();
	return rc;
}

int sqlite_db_tx(sqlite_db_tx_fn fn, void *user)
{
	int rc;

	if (!fn)
		return -1;

	db_lock();
	if (!s_db) {
		LOGE("sqlite database is not open");
		db_unlock();
		return -1;
	}
	if (s_in_tx || s_stepping) {
		LOGE("sqlite_db_tx cannot nest");
		db_unlock();
		return -1;
	}
	if (exec_unlocked("BEGIN IMMEDIATE", NULL, 0, NULL, NULL) != 0) {
		db_unlock();
		return -1;
	}
	s_in_tx = 1;
	rc = fn(user);
	s_in_tx = 0;
	if (rc == 0) {
		if (exec_unlocked("COMMIT", NULL, 0, NULL, NULL) != 0) {
			exec_unlocked("ROLLBACK", NULL, 0, NULL, NULL);
			db_unlock();
			return -1;
		}
		db_unlock();
		return 0;
	}
	if (exec_unlocked("ROLLBACK", NULL, 0, NULL, NULL) != 0) {
		db_unlock();
		return -1;
	}
	db_unlock();
	return -1;
}
