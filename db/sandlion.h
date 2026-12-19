// [Claude] 0.9.0 5d sandlion.h: the consumer interface to Sandlion's databases, for programs that read what the
// collector wrote and link TG databases (a dynamic link). Reading, and the writes a link makes; nothing here adds
// or removes collected rows. The collector's own interface is db/db_internal.h
#pragma once
#include<sqlite3.h>
#include<glib.h>

// No row, node, block or slot
#define NONE	-1

////////////////////
// [Claude] 0.9.0 step 8.2 A TU of a TG database as an archive member (db_lookup_archive_members): its symbols as its object file
// has them, keys "name\tversion"
struct archive_member {
	long		tu_id;
	char		*source;	// resolved source path; NULL for the TG's own object
	GHashTable	*defined;
	GHashTable	*undefined;
};

// db.c: connections and transactions; SQLITE_OK or the error
int		db_open_readonly(sqlite3 **, const char *);
void		db_close(sqlite3 *);
int		db_begin(sqlite3 *);
int		db_commit(sqlite3 *);
int		db_rollback(sqlite3 *);

// db_read.c [Claude] 0.9.0 step 8.2
int		db_lookup_archive_members(sqlite3 *, long, GPtrArray *);
int		db_lookup_tu_link_symbols(sqlite3 *, long, GHashTable *, GHashTable *);
long		db_lookup_tu_of_source(sqlite3 *, const char *);
int		db_lookup_tus(sqlite3 *, GPtrArray *);			// [Claude] 0.9.0 6
void		archive_member_free(gpointer);

// db_link.c: link a module scope's undefined symbols (module, a scopes id); counts, -1 on failure
long		db_link_undo(sqlite3 *, long);
long		db_link_bind_symbols(sqlite3 *, long);
long		db_link_function_references(sqlite3 *);
long		db_link_variable_references(sqlite3 *);
long		db_count_multiply_defined(sqlite3 *, long);

// [Claude] 0.9.0 6a a symbol of the dynamic scope: a definition the output can export (entity_id its function or
// variable), version its version node ("" without a version script, NULL when it is not exported)
struct dynamic_symbol {
	char		*name;
	const char	*version;
	long		entity_id;
	int		type;
	int		bind;
	int		visibility;
};

// db_link.c [Claude] 0.9.0 6a the dynamic scope (dynamic, a scopes id); counts, -1 on failure
long		db_link_dynamic_undo(sqlite3 *, long);
long		db_lookup_dynamic_definitions(sqlite3 *, long, GArray *);
long		db_link_dynamic_export(sqlite3 *, long, GArray *);
long		db_link_dynamic_imports(sqlite3 *, long, long, int, long *);
long		db_link_dynamic_bind(sqlite3 *, long, const char *, int);	// [Claude] 0.9.0 6b
