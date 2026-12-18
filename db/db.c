// [Claude] 0.9.0 5d db.c: connections, transactions and the helpers every db/ file uses: running, preparing, binding
// and stepping statements. No table is named here
//
// db_exec, db_begin ── db_exec, db_commit ── db_exec, db_rollback ── db_exec, db_open_readonly, db_close,
// db_prepare_statement, db_bind_id, db_bind_blob, db_bind_text_or_null, db_step_done, db_step_find,
// db_step_insert ── db_step_done

#include<stdio.h>
#include<sqlite3.h>
#include<glib.h>

#include "collector.h"

/////////////////////////////////
// Run statements that return no rows; prints the error when they fail
int db_exec(sqlite3 *db, const char *text) {

	char *errmsg = NULL;
	int result = sqlite3_exec(db, text, NULL, NULL, &errmsg);

	if(result != SQLITE_OK) {
		fprintf(stderr, "db_exec() - %s\n", errmsg ? errmsg : sqlite3_errmsg(db));
		sqlite3_free(errmsg);
	}

	return result;
}

/////////////////////////////////
// A statement prepared on db; prints the statement and the error when it cannot be
int db_prepare_statement(sqlite3 *db, sqlite3_stmt **stmt, const char *text) {

	int result = sqlite3_prepare_v2(db, text, -1, stmt, NULL);

	if(result != SQLITE_OK)
		fprintf(stderr, "db_prepare() - cannot prepare '%s': %s\n", text, sqlite3_errmsg(db));

	return result;
}

/////////////////////////////////
// An id parameter: base + idx, NULL for idx NONE
void db_bind_id(sqlite3_stmt *stmt, int col, long base, long idx) {

	if(idx == NONE)
		sqlite3_bind_null(stmt, col);
	else
		sqlite3_bind_int64(stmt, col, base + idx);

	return;
}

/////////////////////////////////
// Run a statement that returns no rows (an insert or update of what), reset it; 1 when it fails
int db_step_done(sqlite3 *db, sqlite3_stmt *stmt, const char *what) {

	int result = sqlite3_step(stmt);
	sqlite3_reset(stmt);

	if(result != SQLITE_DONE) {
		fprintf(stderr, "db_step_done() - cannot add %s: %s\n", what, sqlite3_errmsg(db));	// [Claude] 0.9.0 6.0 review: was db_insert_function()
		return 1;
	}

	return 0;
}

/////////////////////////////////
// A blob that may be empty: an empty blob, never NULL
void db_bind_blob(sqlite3_stmt *stmt, int col, const void *data, int len) {

	if(len > 0)
		sqlite3_bind_blob(stmt, col, data, len, SQLITE_TRANSIENT);
	else
		sqlite3_bind_zeroblob(stmt, col, 0);
}

/////////////////////////////////
// The id a find statement returns, NONE when no row; the statement is reset
long db_step_find(sqlite3_stmt *stmt) {

	long id = NONE;

	if(sqlite3_step(stmt) == SQLITE_ROW)
		id = sqlite3_column_int64(stmt, 0);

	sqlite3_reset(stmt);

	return id;
}

/////////////////////////////////
// [Claude] 0.9.0 A text parameter, NULL for a NULL string
void db_bind_text_or_null(sqlite3_stmt *stmt, int col, const char *text) {

	if(text)
		sqlite3_bind_text(stmt, col, text, -1, SQLITE_TRANSIENT);
	else
		sqlite3_bind_null(stmt, col);
}

/////////////////////////////////
// An insert's new row id, NONE when it fails
long db_step_insert(sqlite3 *db, sqlite3_stmt *stmt, const char *what) {

	if(db_step_done(db, stmt, what))
		return NONE;

	return sqlite3_last_insert_rowid(db);
}

/////////////////////////////////
// A transaction; SQLITE_OK or the error
int db_begin(sqlite3 *db) {

	return db_exec(db, "BEGIN;");
}

/////////////////////////////////
// Commit the transaction; SQLITE_OK or the error
int db_commit(sqlite3 *db) {

	return db_exec(db, "COMMIT;");
}

/////////////////////////////////
// Roll the transaction back; SQLITE_OK or the error
int db_rollback(sqlite3 *db) {

	return db_exec(db, "ROLLBACK;");
}

/////////////////////////////////
// A database opened read-only, for reading another TG's rows (an archive's TG database). SQLITE_OK, or the error
// with *db NULL
int db_open_readonly(sqlite3 **db, const char *filename) {

	int result = sqlite3_open_v2(filename, db, SQLITE_OPEN_READONLY, NULL);

	if(result != SQLITE_OK) {
		fprintf(stderr, "db_open_readonly() - cannot open '%s': %s\n", filename, *db ? sqlite3_errmsg(*db) : sqlite3_errstr(result));
		sqlite3_close(*db);
		*db = NULL;
	}

	return result;
}

/////////////////////////////////
// Close a database opened with db_open, db_open_types or db_open_readonly
void db_close(sqlite3 *db) {

	sqlite3_close(db);
}
