#ifndef NET_APP_LIBS_SQLITE_SQLITE_DB_H
#define NET_APP_LIBS_SQLITE_SQLITE_DB_H

#include <stdint.h>

#ifndef SQLITE_DB_PATH
#define SQLITE_DB_PATH "/userdata/parkia/db/net_app.db"
#endif

/* Connection only. Business modules use db_context. */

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
	const char *text; /* SQLITE_DB_TEXT, valid only for the current callback */
} sqlite_db_value_t;

/* Return 0 to continue, non-zero to stop. That value is returned to the caller. */
typedef int (*sqlite_db_row_fn)(void *user, int col_count,
				const sqlite_db_value_t *cols);

/* Return 0 to commit, non-zero to roll back. */
typedef int (*sqlite_db_tx_fn)(void *user);

int sqlite_db_open(void);
void sqlite_db_close(void);
int sqlite_db_is_open(void);

int sqlite_db_exec(const char *sql,
		   const sqlite_db_value_t *args, int arg_count,
		   sqlite_db_row_fn on_row, void *user);

int sqlite_db_tx(sqlite_db_tx_fn fn, void *user);

#endif
