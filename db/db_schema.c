// [Claude] 0.9.0 5d db_schema.c: making a database from its schema (db/sandlion.sql for a TG database, db/types.sql
// for a build's types.db) and checking an existing one's schema version
//
// db_open ── db_open_schema
// db_open_types ── db_open_schema
// db_open_schema
// ├── db_create_tables ── db_exec
// ├── db_exec
// └── db_check_version

#include<stdio.h>
#include<string.h>
#include<sys/types.h>
#include<sys/stat.h>
#include<errno.h>
#include<sqlite3.h>
#include<glib.h>

#include "collector.h"
#include "schema.h"
#include "types_schema.h"		// [Claude] 0.9.0 db/types.sql

static int db_check_version(sqlite3 *, const char *);		// [Claude]

/////////////////////////////////
// Tables from db/sandlion.sql, built into schema.h
// [Claude] 0.9.0 or from the schema given (db/types.sql for types.db)
static int db_create_tables(sqlite3 *db, const unsigned char *schema, unsigned int schema_len) {

	char *text = g_strndup((const char *) schema, schema_len);
	int result = db_exec(db, text);
	g_free(text);

	return result;
}

/////////////////////////////////
// Open the database, creating its tables when the file is new
// [Claude] 0.9.0 from the schema given: db_open() and db_open_types() below
static int db_open_schema(sqlite3 **db, const char *filename, const unsigned char *schema, unsigned int schema_len) {

	struct stat	filestat;
	int		need_tables;
	int		result;

	result = stat(filename,&filestat);

	if(result) {
		if(errno == ENOENT) {
			need_tables = 1;
		}
		else {
			fprintf(stderr, "db_open_schema() - error searching for file '%s': %m\n",filename);
			return result;
		}
	}
	else {
		need_tables = 0;
	}

	if((result = sqlite3_open(filename,db)) != SQLITE_OK) {
		fprintf(stderr, "db_open_schema() - cannot open database: %s\n",sqlite3_errmsg(*db));
		sqlite3_close(*db);
		*db = NULL;

		return result;
	}

	db_exec(*db, "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL;");

	if(need_tables) {
		result = db_create_tables(*db, schema, schema_len);

		// [Claude] a new database records the schema version it was made with
		if(result == SQLITE_OK)
			result = db_exec(*db, "INSERT INTO \"meta\" (key, value) VALUES ('schema_version', '" SCHEMA_VERSION "');");
	}
	else {
		// [Claude] an existing database must carry this schema version
		result = db_check_version(*db, filename);
	}

	if(result != SQLITE_OK) {
		sqlite3_close(*db);
		*db = NULL;
	}

	return result;
}

/////////////////////////////////
// [Claude] 0.9.0 A TG (or project) database, db/sandlion.sql
int db_open(sqlite3 **db, const char *filename) {

	return db_open_schema(db, filename, sandlion_sql, sandlion_sql_len);
}

/////////////////////////////////
// [Claude] 0.9.0 A build's types.db, db/types.sql
int db_open_types(sqlite3 **db, const char *filename) {

	return db_open_schema(db, filename, types_sql, types_sql_len);
}

/////////////////////////////////
// [Claude] SQLITE_OK when meta.schema_version is SCHEMA_VERSION; a database without the row (or the meta table)
// predates versioning and fails
static int db_check_version(sqlite3 *db, const char *filename) {

	sqlite3_stmt	*stmt;
	int		result = SQLITE_ERROR;

	if(sqlite3_prepare_v2(db, "SELECT value FROM \"meta\" WHERE key = 'schema_version';", -1, &stmt, NULL) != SQLITE_OK) {
		fprintf(stderr, "db_check_version() - '%s' has no schema version: %s\n", filename, sqlite3_errmsg(db));
		return result;
	}

	if(sqlite3_step(stmt) == SQLITE_ROW) {
		const char *version = (const char *) sqlite3_column_text(stmt, 0);

		if(version && strcmp(version, SCHEMA_VERSION) == 0)
			result = SQLITE_OK;
		else
			fprintf(stderr, "db_check_version() - '%s' has schema version %s, this collector writes %s\n",
				filename, version ? version : "(null)", SCHEMA_VERSION);
	}
	else {
		fprintf(stderr, "db_check_version() - '%s' has no schema version\n", filename);
	}

	sqlite3_finalize(stmt);

	return result;
}
