#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/types.h>
#include<sys/stat.h>
#include<errno.h>
#include<sqlite3.h>
#include<glib.h>

#include "sapling.h"
#include "schema.h"

static int prepare(sqlite3 *, sqlite3_stmt **, const char *);
static int step_done(sqlite3 *, sqlite3_stmt *, const char *);
static int sql_check_version(sqlite3 *, const char *);		// [Claude]
static int sql_drop_unused_macros(sqlite3 *);			// [Claude]

/////////////////////////////////
int sql_exec(sqlite3 *db, const char *text) {

	char *errmsg = NULL;
	int result = sqlite3_exec(db, text, NULL, NULL, &errmsg);

	if(result != SQLITE_OK) {
		fprintf(stderr, "sql_exec() - %s\n", errmsg ? errmsg : sqlite3_errmsg(db));
		sqlite3_free(errmsg);
	}

	return result;
}

/////////////////////////////////
// Tables from db/sapling.sql, built into schema.h
static int sql_mk_tables(sqlite3 *db) {

	char *text = g_strndup((const char *) sapling_sql, sapling_sql_len);
	int result = sql_exec(db, text);
	g_free(text);

	return result;
}

/////////////////////////////////
// Open the database, creating its tables when the file is new
int sql_db_open(sqlite3 **db, const char *filename) {

	struct stat	filestat;
	int		need_tables;
	int		result;

	result = stat(filename,&filestat);

	if(result) {
		if(errno == ENOENT) {
			need_tables = 1;
		}
		else {
			fprintf(stderr, "sql_db_open() - error searching for file '%s': %m\n",filename);
			return result;
		}
	}
	else {
		need_tables = 0;
	}

	if((result = sqlite3_open(filename,db)) != SQLITE_OK) {
		fprintf(stderr, "sql_db_open() - cannot open database: %s\n",sqlite3_errmsg(*db));
		sqlite3_close(*db);
		*db = NULL;

		return result;
	}

	sql_exec(*db, "PRAGMA journal_mode = WAL; PRAGMA synchronous = NORMAL;");

	if(need_tables) {
		result = sql_mk_tables(*db);

		// [Claude] a new database records the schema version it was made with
		if(result == SQLITE_OK)
			result = sql_exec(*db, "INSERT INTO \"meta\" (key, value) VALUES ('schema_version', '" SCHEMA_VERSION "');");
	}
	else {
		// [Claude] an existing database must carry this schema version
		result = sql_check_version(*db, filename);
	}

	if(result != SQLITE_OK) {
		sqlite3_close(*db);
		*db = NULL;
	}

	return result;
}

/////////////////////////////////
// [Claude] SQLITE_OK when meta.schema_version is SCHEMA_VERSION; a database without the row (or the meta table)
// predates versioning and fails
static int sql_check_version(sqlite3 *db, const char *filename) {

	sqlite3_stmt	*stmt;
	int		result = SQLITE_ERROR;

	if(sqlite3_prepare_v2(db, "SELECT value FROM \"meta\" WHERE key = 'schema_version';", -1, &stmt, NULL) != SQLITE_OK) {
		fprintf(stderr, "sql_check_version() - '%s' has no schema version: %s\n", filename, sqlite3_errmsg(db));
		return result;
	}

	if(sqlite3_step(stmt) == SQLITE_ROW) {
		const char *version = (const char *) sqlite3_column_text(stmt, 0);

		if(version && strcmp(version, SCHEMA_VERSION) == 0)
			result = SQLITE_OK;
		else
			fprintf(stderr, "sql_check_version() - '%s' has schema version %s, this collector writes %s\n",
				filename, version ? version : "(null)", SCHEMA_VERSION);
	}
	else {
		fprintf(stderr, "sql_check_version() - '%s' has no schema version\n", filename);
	}

	sqlite3_finalize(stmt);

	return result;
}

/////////////////////////////////
static int prepare(sqlite3 *db, sqlite3_stmt **stmt, const char *text) {

	int result = sqlite3_prepare_v2(db, text, -1, stmt, NULL);

	if(result != SQLITE_OK)
		fprintf(stderr, "sql_prepare() - cannot prepare '%s': %s\n", text, sqlite3_errmsg(db));

	return result;
}

/////////////////////////////////
int sql_prepare(sqlite3 *db, struct sql_statements *sql) {

	int result = SQLITE_OK;

	result |= prepare(db, &sql->file_find,
		"SELECT id FROM \"files\" WHERE name = ?;");
	result |= prepare(db, &sql->file_insert,
		"INSERT INTO \"files\" (e_origin_id, name) VALUES (?,?);");
	result |= prepare(db, &sql->file_set_hash,
		"UPDATE \"files\" SET hash = ?1, version = version + 1 WHERE id = ?2 AND (hash IS NULL OR hash != ?1);");
	result |= prepare(db, &sql->file_version,
		"SELECT version FROM \"files\" WHERE id = ?;");
	result |= prepare(db, &sql->tu_find,
		"SELECT id, args_hash FROM \"translation_units\" WHERE file_id = ?;");
	result |= prepare(db, &sql->tu_insert,
		"INSERT INTO \"translation_units\" (file_id, args_hash) VALUES (?,?);");
	result |= prepare(db, &sql->tu_files_find,
		"SELECT f.id, f.name, f.hash, f.version, t.version FROM \"tu_files\" t JOIN \"files\" f ON f.id = t.file_id "
		"WHERE t.tu_id = ?;");
	result |= prepare(db, &sql->tu_file_insert,
		"INSERT OR REPLACE INTO \"tu_files\" (tu_id, file_id, version) VALUES (?,?,?);");
	result |= prepare(db, &sql->skipped_insert,
		"INSERT INTO \"skipped_ranges\" (tu_id, file_id, begin_line, begin_col, end_line, end_col) VALUES (?,?,?,?,?,?);");
	result |= prepare(db, &sql->node_insert,
		"INSERT INTO \"trees\" (id, e_node_kind, op_a, op_b, op_c, bound_right, depth, "
		"file_id, begin_line, begin_col, end_line, end_col, flags) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?);");
	result |= prepare(db, &sql->function_insert,
		"INSERT INTO \"functions\" (tu_id, symbol_id, tree_id, file_id, begin_line, begin_col, end_line, end_col) "
		"VALUES (?,?,?,?,?,?,?,?);");
	result |= prepare(db, &sql->function_find,
		"SELECT f.id FROM \"functions\" f JOIN \"symbols\" s ON s.id = f.symbol_id WHERE s.usr = ? AND f.file_id = ?;");
	result |= prepare(db, &sql->symbol_find,
		"SELECT id FROM \"symbols\" WHERE usr = ?;");
	result |= prepare(db, &sql->symbol_insert,
		"INSERT INTO \"symbols\" (e_symbol_kind, usr, name) VALUES (?,?,?);");
	result |= prepare(db, &sql->tu_function_insert,
		"INSERT OR IGNORE INTO \"tu_functions\" (tu_id, function_id) VALUES (?,?);");
	result |= prepare(db, &sql->function_set_blocks,
		"UPDATE \"functions\" SET entry_block_id = ?, exit_block_id = ? WHERE id = ?;");
	result |= prepare(db, &sql->block_insert,
		"INSERT INTO \"basic_blocks\" (function_id, e_block_kind, branch_depth, loop_depth, first_node_id, last_node_id) "
		"VALUES (?,?,?,?,?,?);");
	result |= prepare(db, &sql->edge_insert,
		"INSERT OR IGNORE INTO \"cfg_edges\" (function_id, flags, origin_id, dest_id) VALUES (?,?,?,?);");
	result |= prepare(db, &sql->call_insert,
		"INSERT INTO \"calls\" (node_id, caller_id, callee_id) VALUES (?,?,?);");
	// [Claude] SRG
	result |= prepare(db, &sql->occurrence_insert,
		"INSERT OR IGNORE INTO \"sym_locations\" (symbol_id, file_id, line, col) VALUES (?,?,?,?);");
	result |= prepare(db, &sql->occurrence_find,
		"SELECT id FROM \"sym_locations\" WHERE file_id = ? AND line = ? AND col = ? AND symbol_id = ?;");
	result |= prepare(db, &sql->srg_edge_insert,
		"INSERT OR IGNORE INTO \"srg_edges\" (occ_a_id, occ_b_id, reltype_id, arg_pos) VALUES (?,?,?,?);");
	// a symbol's scope is set by the first occurrence that knows it
	result |= prepare(db, &sql->symbol_scope_set,
		"UPDATE \"symbols\" SET e_symbol_scope = ?, param_pos = ? WHERE id = ? AND e_symbol_scope = 0;");
	// [Claude] macros
	result |= prepare(db, &sql->macro_find,
		"SELECT id FROM \"macros\" WHERE file_id = ? AND line = ? AND col = ? AND name = ? AND hash = ?;");
	result |= prepare(db, &sql->macro_insert,
		"INSERT INTO \"macros\" (name, file_id, line, col, flags, hash) VALUES (?,?,?,?,?,?);");
	result |= prepare(db, &sql->macro_param_insert,
		"INSERT INTO \"macro_params\" (macro_id, pos, name) VALUES (?,?,?);");
	result |= prepare(db, &sql->macro_token_insert,
		"INSERT INTO \"macro_tokens\" (macro_id, pos, text, flags, param_pos, e_subst, site_id) VALUES (?,?,?,?,?,?,?);");
	result |= prepare(db, &sql->macro_use_insert,
		"INSERT INTO \"macro_uses\" (tu_id, macro_id, file_id, begin_line, begin_col, end_line, end_col) "
		"VALUES (?,?,?,?,?,?,?);");
	result |= prepare(db, &sql->macro_arg_insert,
		"INSERT INTO \"macro_args\" (use_id, pos, text) VALUES (?,?,?);");
	// a file's uses are kept once: another TU may have them already
	result |= prepare(db, &sql->macro_uses_stored,
		"SELECT 1 FROM \"macro_uses\" WHERE file_id = ? AND tu_id != ? LIMIT 1;");

	// [Claude] 0.9.0 types
	result |= prepare(db, &sql->type_dv_find,
		"SELECT id FROM \"type_derivatives\" WHERE qualifier_flags = ? AND size_array = ?;");
	result |= prepare(db, &sql->type_dv_insert,
		"INSERT INTO \"type_derivatives\" (qualifier_flags, size_array) VALUES (?,?);");
	result |= prepare(db, &sql->dtype_find,
		"SELECT id FROM \"derived_types\" WHERE root_type_id = ? AND p_definition_id = ? AND qualifier_flags = ? "
		"AND type_chain = ?;");
	result |= prepare(db, &sql->dtype_insert,
		"INSERT INTO \"derived_types\" (root_type_id, p_definition_id, qualifier_flags, type_chain, resolved_dtype_id) "
		"VALUES (?,?,?,?,?);");
	result |= prepare(db, &sql->dtype_set_resolved,
		"UPDATE \"derived_types\" SET resolved_dtype_id = id WHERE id = ?;");
	result |= prepare(db, &sql->proto_find,
		"SELECT id FROM \"prototypes\" WHERE dtype_list = ? AND is_variadic = ?;");
	result |= prepare(db, &sql->proto_insert,
		"INSERT INTO \"prototypes\" (dtype_list, is_variadic) VALUES (?,?);");
	result |= prepare(db, &sql->proto_param_insert,
		"INSERT INTO \"proto_params\" (proto_id, param_idx, dtype_id) VALUES (?,?,?);");
	result |= prepare(db, &sql->record_find,
		"SELECT id FROM \"records\" WHERE file_id = ? AND line = ? AND col = ? AND hash = ?;");
	result |= prepare(db, &sql->record_insert,
		"INSERT INTO \"records\" (tag, file_id, line, col, hash, flags, sizeof) VALUES (?,?,?,?,?,?,?);");
	result |= prepare(db, &sql->field_insert,
		"INSERT INTO \"fields\" (record_id, field_idx, identifier, flags, byte_offset, bit_offset, bit_width, dtype_id) "
		"VALUES (?,?,?,?,?,?,?,?);");
	result |= prepare(db, &sql->typedef_find,
		"SELECT id FROM \"typedefs\" WHERE file_id = ? AND line = ? AND col = ? AND hash = ?;");
	result |= prepare(db, &sql->typedef_insert,
		"INSERT INTO \"typedefs\" (name, file_id, line, col, hash, typedef_chain, canonical_dtype_id) "
		"VALUES (?,?,?,?,?,x'',0);");
	result |= prepare(db, &sql->typedef_set,
		"UPDATE \"typedefs\" SET typedef_chain = ?, canonical_dtype_id = ? WHERE id = ?;");
	result |= prepare(db, &sql->enum_find,
		"SELECT id FROM \"enumerations\" WHERE file_id = ? AND line = ? AND col = ? AND hash = ?;");
	result |= prepare(db, &sql->enum_insert,
		"INSERT INTO \"enumerations\" (tag, file_id, line, col, hash, base_type_id) VALUES (?,?,?,?,?,?);");
	result |= prepare(db, &sql->enum_const_insert,
		"INSERT INTO \"enum_constants\" (enum_id, identifier, value) VALUES (?,?,?);");
	result |= prepare(db, &sql->tu_type_insert,
		"INSERT OR IGNORE INTO \"tu_types\" (tu_id, kind, type_id) VALUES (?,?,?);");

	return result;
}

/////////////////////////////////
void sql_finalize(struct sql_statements *sql) {

	sqlite3_stmt **stmts = (sqlite3_stmt **) sql;

	for(size_t i = 0; i < sizeof(*sql) / sizeof(sqlite3_stmt *); i++)
		sqlite3_finalize(stmts[i]);

	return;
}

/////////////////////////////////
// First free trees.id: nested set ids run across the whole database
long sql_next_node_id(sqlite3 *db) {

	sqlite3_stmt	*stmt;
	long		next = 1;

	if(prepare(db, &stmt, "SELECT COALESCE(MAX(bound_right), 0) + 1 FROM \"trees\";") != SQLITE_OK)
		return next;

	if(sqlite3_step(stmt) == SQLITE_ROW)
		next = sqlite3_column_int64(stmt, 0);
	sqlite3_finalize(stmt);

	return next;
}

/////////////////////////////////
static int blob_equal(const void *a, int a_len, GBytes *b) {

	gsize b_len = 0;
	const void *b_data = b ? g_bytes_get_data(b, &b_len) : NULL;

	if(a == NULL || b_data == NULL)
		return a == NULL && b_data == NULL;

	return (gsize) a_len == b_len && !memcmp(a, b_data, b_len);
}

/////////////////////////////////
// Whether a TU is collected and up to date: same arguments, and every file it read unchanged: no change
// recorded since the TU was collected (version), and none since the last one recorded (hash)
// Returns 1 when current; *tu_id is the existing TU's id, NONE when it isn't collected
int sql_tu_is_current(struct collector *coll, long file_id, GBytes *args_hash, long *tu_id) {

	struct sql_statements	*sql = &coll->sql;
	int			current = 0;

	*tu_id = NONE;

	sqlite3_bind_int64(sql->tu_find, 1, file_id);
	if(sqlite3_step(sql->tu_find) == SQLITE_ROW) {
		*tu_id = sqlite3_column_int64(sql->tu_find, 0);
		current = blob_equal(sqlite3_column_blob(sql->tu_find, 1), sqlite3_column_bytes(sql->tu_find, 1), args_hash);
	}
	sqlite3_reset(sql->tu_find);

	if(!current)
		return 0;

	sqlite3_bind_int64(sql->tu_files_find, 1, *tu_id);
	while(current && sqlite3_step(sql->tu_files_find) == SQLITE_ROW) {
		long		id      = sqlite3_column_int64(sql->tu_files_find, 0);
		const char	*name   = (const char *) sqlite3_column_text(sql->tu_files_find, 1);
		long		version = sqlite3_column_int64(sql->tu_files_find, 3);
		long		seen    = sqlite3_column_int64(sql->tu_files_find, 4);
		GBytes		*now    = file_current_hash(coll, id, name);

		current = seen == version &&
			  blob_equal(sqlite3_column_blob(sql->tu_files_find, 2), sqlite3_column_bytes(sql->tu_files_find, 2), now);
	}
	sqlite3_reset(sql->tu_files_find);

	return current;
}

/////////////////////////////////
// A definition another TU still defines, handed to that TU
struct moved_function {
	long	id;
	long	file_id;
	long	tu_id;
};

/////////////////////////////////
// A definition no TU defines any more, with the range of its tree
struct dead_function {
	long	tree_id;
	long	bound_right;
	// [Claude] the function's extent: its occurrences are the ones inside it
	long		file_id;
	unsigned int	begin_line, begin_col;
	unsigned int	end_line, end_col;
};

/////////////////////////////////
// Remove a TU: it no longer defines anything; a definition it collected that other TUs still define is
// handed to one of them along with the TU's skipped ranges for its file, and the rest of its definitions go
// with their trees, blocks, edges and calls
int sql_delete_tu(sqlite3 *db, long tu_id) {

	sqlite3_stmt	*kept = NULL, *move_function = NULL, *move_skipped = NULL, *dead = NULL, *drop_tree = NULL;
	sqlite3_stmt	*drop_srg_edges = NULL, *drop_occurrences = NULL;	// [Claude]
	sqlite3_stmt	*drop_file_edges = NULL, *drop_file_occurrences = NULL;	// [Claude]
	sqlite3_stmt	*move_macro_uses = NULL;				// [Claude]
	GArray		*moved = g_array_new(FALSE, FALSE, sizeof(struct moved_function));
	GArray		*gone  = g_array_new(FALSE, FALSE, sizeof(struct dead_function));
	char		*text;
	int		result;

	text = g_strdup_printf("DELETE FROM \"tu_functions\" WHERE tu_id = %ld;", tu_id);
	result = sql_exec(db, text);
	g_free(text);

	// [Claude] 0.9.0: the types it saw; the type rows stay
	text = g_strdup_printf("DELETE FROM \"tu_types\" WHERE tu_id = %ld;", tu_id);
	result |= sql_exec(db, text);
	g_free(text);

	result |= prepare(db, &kept,
		"SELECT f.id, f.file_id, MIN(u.tu_id) FROM \"functions\" f "
		"JOIN \"tu_functions\" u ON u.function_id = f.id WHERE f.tu_id = ? GROUP BY f.id;");
	result |= prepare(db, &move_function,
		"UPDATE \"functions\" SET tu_id = ? WHERE id = ?;");
	result |= prepare(db, &move_skipped,
		"UPDATE \"skipped_ranges\" SET tu_id = ?1 WHERE tu_id = ?2 AND file_id = ?3 "
		"AND NOT EXISTS (SELECT 1 FROM \"skipped_ranges\" s WHERE s.tu_id = ?1 AND s.file_id = ?3);");
	// [Claude] a file's macro uses go with its definitions, as its skipped ranges do
	result |= prepare(db, &move_macro_uses,
		"UPDATE \"macro_uses\" SET tu_id = ?1 WHERE tu_id = ?2 AND file_id = ?3 "
		"AND NOT EXISTS (SELECT 1 FROM \"macro_uses\" u WHERE u.tu_id = ?1 AND u.file_id = ?3);");
	// [Claude] extent columns added
	result |= prepare(db, &dead,
		"SELECT f.tree_id, t.bound_right, f.file_id, f.begin_line, f.begin_col, f.end_line, f.end_col "
		"FROM \"functions\" f JOIN \"trees\" t ON t.id = f.tree_id WHERE f.tu_id = ?;");
	result |= prepare(db, &drop_tree,
		"DELETE FROM \"trees\" WHERE id BETWEEN ? AND ?;");
	// [Claude] occurrences inside a function's extent, and their edges: both ends of an edge are in one
	// expression, so occ_a_id finds them all
#define IN_EXTENT "file_id = ?1 AND (line > ?2 OR (line = ?2 AND col >= ?3)) AND (line < ?4 OR (line = ?4 AND col < ?5))"
	result |= prepare(db, &drop_srg_edges,
		"DELETE FROM \"srg_edges\" WHERE occ_a_id IN (SELECT id FROM \"sym_locations\" WHERE " IN_EXTENT ");");
	result |= prepare(db, &drop_occurrences,
		"DELETE FROM \"sym_locations\" WHERE " IN_EXTENT ";");
#undef IN_EXTENT
	// [Claude] file-scope occurrences in the TU's own source file: those outside every function's extent (a
	// header's are shared by the TUs that include it and stay)
#define FILE_SCOPE "SELECT o.id FROM \"sym_locations\" o WHERE o.file_id = (SELECT file_id FROM \"translation_units\" WHERE id = ?1) " \
	"AND NOT EXISTS (SELECT 1 FROM \"functions\" f WHERE f.file_id = o.file_id " \
	"AND (o.line > f.begin_line OR (o.line = f.begin_line AND o.col >= f.begin_col)) " \
	"AND (o.line < f.end_line OR (o.line = f.end_line AND o.col < f.end_col)))"
	result |= prepare(db, &drop_file_edges,
		"DELETE FROM \"srg_edges\" WHERE occ_a_id IN (" FILE_SCOPE ");");
	result |= prepare(db, &drop_file_occurrences,
		"DELETE FROM \"sym_locations\" WHERE id IN (" FILE_SCOPE ");");
#undef FILE_SCOPE

	// read the definitions to move first, then move them: the query reads the rows being updated
	if(result == SQLITE_OK) {
		sqlite3_bind_int64(kept, 1, tu_id);
		while(sqlite3_step(kept) == SQLITE_ROW) {
			struct moved_function m = {
				.id	 = sqlite3_column_int64(kept, 0),
				.file_id = sqlite3_column_int64(kept, 1),
				.tu_id	 = sqlite3_column_int64(kept, 2)
			};
			g_array_append_val(moved, m);
		}

		for(unsigned int i = 0; i < moved->len && result == SQLITE_OK; i++) {
			struct moved_function *m = &g_array_index(moved, struct moved_function, i);

			sqlite3_bind_int64(move_function, 1, m->tu_id);
			sqlite3_bind_int64(move_function, 2, m->id);
			result = step_done(db, move_function, "a definition to another TU") ? 1 : SQLITE_OK;

			sqlite3_bind_int64(move_skipped, 1, m->tu_id);
			sqlite3_bind_int64(move_skipped, 2, tu_id);
			sqlite3_bind_int64(move_skipped, 3, m->file_id);
			if(step_done(db, move_skipped, "skipped ranges to another TU"))
				result = 1;

			// [Claude]
			sqlite3_bind_int64(move_macro_uses, 1, m->tu_id);
			sqlite3_bind_int64(move_macro_uses, 2, tu_id);
			sqlite3_bind_int64(move_macro_uses, 3, m->file_id);
			if(step_done(db, move_macro_uses, "macro uses to another TU"))
				result = 1;
		}
	}

	// what is still the TU's no other TU defines: its trees go by their ranges
	if(result == SQLITE_OK) {
		sqlite3_bind_int64(dead, 1, tu_id);
		while(sqlite3_step(dead) == SQLITE_ROW) {
			struct dead_function d = {
				.tree_id	= sqlite3_column_int64(dead, 0),
				.bound_right	= sqlite3_column_int64(dead, 1),
				.file_id	= sqlite3_column_int64(dead, 2),	// [Claude]
				.begin_line	= sqlite3_column_int(dead, 3),
				.begin_col	= sqlite3_column_int(dead, 4),
				.end_line	= sqlite3_column_int(dead, 5),
				.end_col	= sqlite3_column_int(dead, 6)
			};
			g_array_append_val(gone, d);
		}

		for(unsigned int i = 0; i < gone->len && result == SQLITE_OK; i++) {
			struct dead_function *d = &g_array_index(gone, struct dead_function, i);

			sqlite3_bind_int64(drop_tree, 1, d->tree_id);
			sqlite3_bind_int64(drop_tree, 2, d->bound_right);
			result = step_done(db, drop_tree, "removal of a tree") ? 1 : SQLITE_OK;

			// [Claude] edges first, they are found through the occurrences
			sqlite3_stmt *drops[2] = { drop_srg_edges, drop_occurrences };
			for(int j = 0; j < 2 && result == SQLITE_OK; j++) {
				sqlite3_bind_int64(drops[j], 1, d->file_id);
				sqlite3_bind_int(drops[j], 2, d->begin_line);
				sqlite3_bind_int(drops[j], 3, d->begin_col);
				sqlite3_bind_int(drops[j], 4, d->end_line);
				sqlite3_bind_int(drops[j], 5, d->end_col);
				result = step_done(db, drops[j], "removal of SRG rows") ? 1 : SQLITE_OK;
			}
		}
	}

	// [Claude] then the TU's file-scope rows, edges first
	sqlite3_stmt *file_drops[2] = { drop_file_edges, drop_file_occurrences };
	for(int j = 0; j < 2 && result == SQLITE_OK; j++) {
		sqlite3_bind_int64(file_drops[j], 1, tu_id);
		result = step_done(db, file_drops[j], "removal of file-scope SRG rows") ? 1 : SQLITE_OK;
	}

	sqlite3_finalize(kept);
	sqlite3_finalize(move_function);
	sqlite3_finalize(move_skipped);
	sqlite3_finalize(dead);
	sqlite3_finalize(drop_tree);
	sqlite3_finalize(drop_srg_edges);	// [Claude]
	sqlite3_finalize(drop_occurrences);	// [Claude]
	sqlite3_finalize(drop_file_edges);	// [Claude]
	sqlite3_finalize(drop_file_occurrences);	// [Claude]
	sqlite3_finalize(move_macro_uses);		// [Claude]
	g_array_free(moved, TRUE);
	g_array_free(gone, TRUE);

	if(result != SQLITE_OK) {
		fprintf(stderr, "sql_delete_tu() - cannot remove TU %ld: %s\n", tu_id, sqlite3_errmsg(db));
		return result;
	}

	text = g_strdup_printf(
		"DELETE FROM \"calls\" WHERE caller_id IN (SELECT id FROM \"functions\" WHERE tu_id = %ld);"
		"DELETE FROM \"cfg_edges\" WHERE function_id IN (SELECT id FROM \"functions\" WHERE tu_id = %ld);"
		"DELETE FROM \"basic_blocks\" WHERE function_id IN (SELECT id FROM \"functions\" WHERE tu_id = %ld);"
		"DELETE FROM \"functions\" WHERE tu_id = %ld;"
		"DELETE FROM \"skipped_ranges\" WHERE tu_id = %ld;"
		"DELETE FROM \"macro_args\" WHERE use_id IN (SELECT id FROM \"macro_uses\" WHERE tu_id = %ld);"	// [Claude]
		"DELETE FROM \"macro_uses\" WHERE tu_id = %ld;"							// [Claude]
		"DELETE FROM \"tu_files\" WHERE tu_id = %ld;"
		"DELETE FROM \"translation_units\" WHERE id = %ld;",
		tu_id, tu_id, tu_id, tu_id, tu_id, tu_id, tu_id, tu_id, tu_id);

	result = sql_exec(db, text);
	g_free(text);

	// [Claude]
	if(result == SQLITE_OK)
		result = sql_drop_unused_macros(db);

	return result;
}

/////////////////////////////////
// [Claude] Remove the macro definitions nothing refers to any more: no use, and no other definition's macro
// site. Dropping one can leave the definitions only it referred to unused, so it repeats until none goes.
// Definitions that refer only to each other (A's body names B, B's names A) stay.
static int sql_drop_unused_macros(sqlite3 *db) {

	int result = sql_exec(db,
		"CREATE TEMP TABLE IF NOT EXISTS \"unused_macros\" (id INTEGER PRIMARY KEY);");

	while(result == SQLITE_OK) {
		result = sql_exec(db,
			"DELETE FROM \"unused_macros\";"
			"INSERT INTO \"unused_macros\" (id) SELECT m.id FROM \"macros\" m "
			"WHERE NOT EXISTS (SELECT 1 FROM \"macro_uses\" u WHERE u.macro_id = m.id) "
			"AND NOT EXISTS (SELECT 1 FROM \"macro_tokens\" t WHERE t.site_id = m.id AND t.macro_id != m.id);");
		if(result != SQLITE_OK || sqlite3_changes(db) == 0)
			break;

		result = sql_exec(db,
			"DELETE FROM \"macro_tokens\" WHERE macro_id IN (SELECT id FROM \"unused_macros\");"
			"DELETE FROM \"macro_params\" WHERE macro_id IN (SELECT id FROM \"unused_macros\");"
			"DELETE FROM \"macros\" WHERE id IN (SELECT id FROM \"unused_macros\");");
	}

	return result;
}

/////////////////////////////////
// symbols.id of a USR, added when it is new; looked up once per run
long sql_symbol_id(struct collector *coll, enum symbol_kind kind, const char *usr, const char *name) {

	struct sql_statements	*sql = &coll->sql;
	gpointer		value;
	long			id = NONE;

	if(g_hash_table_lookup_extended(coll->symbol_ids, usr, NULL, &value))
		return GPOINTER_TO_INT(value);

	sqlite3_bind_text(sql->symbol_find, 1, usr, -1, SQLITE_TRANSIENT);
	if(sqlite3_step(sql->symbol_find) == SQLITE_ROW)
		id = sqlite3_column_int64(sql->symbol_find, 0);
	sqlite3_reset(sql->symbol_find);

	if(id == NONE) {
		sqlite3_bind_int(sql->symbol_insert, 1, kind);
		sqlite3_bind_text(sql->symbol_insert, 2, usr, -1, SQLITE_TRANSIENT);
		sqlite3_bind_text(sql->symbol_insert, 3, name ? name : "", -1, SQLITE_TRANSIENT);
		if(sqlite3_step(sql->symbol_insert) == SQLITE_DONE)
			id = sqlite3_last_insert_rowid(coll->db);
		else
			fprintf(stderr, "sql_symbol_id() - cannot add '%s': %s\n", usr, sqlite3_errmsg(coll->db));
		sqlite3_reset(sql->symbol_insert);
	}

	if(id != NONE)
		g_hash_table_insert(coll->symbol_ids, g_strdup(usr), GINT_TO_POINTER(id));

	return id;
}

/////////////////////////////////
// The stored definition with this USR in this file, NONE when there is none
long sql_find_function(struct collector *coll, const char *usr, long file_id) {

	struct sql_statements	*sql = &coll->sql;
	long			id = NONE;

	sqlite3_bind_text(sql->function_find, 1, usr, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(sql->function_find, 2, file_id);
	if(sqlite3_step(sql->function_find) == SQLITE_ROW)
		id = sqlite3_column_int64(sql->function_find, 0);
	sqlite3_reset(sql->function_find);

	return id;
}

/////////////////////////////////
// Record that the current TU defines a function
int sql_add_tu_function(struct collector *coll, long function_id) {

	struct sql_statements	*sql = &coll->sql;

	sqlite3_bind_int64(sql->tu_function_insert, 1, coll->tu_id);
	sqlite3_bind_int64(sql->tu_function_insert, 2, function_id);

	return step_done(coll->db, sql->tu_function_insert, "the function to its TU");
}

/////////////////////////////////
long sql_insert_tu(struct collector *coll, long file_id, GBytes *args_hash) {

	struct sql_statements	*sql = &coll->sql;
	gsize			hash_len = 0;
	const void		*hash = g_bytes_get_data(args_hash, &hash_len);
	long			id = NONE;

	sqlite3_bind_int64(sql->tu_insert, 1, file_id);
	sqlite3_bind_blob(sql->tu_insert, 2, hash, hash_len, SQLITE_TRANSIENT);
	if(sqlite3_step(sql->tu_insert) == SQLITE_DONE)
		id = sqlite3_last_insert_rowid(coll->db);
	else
		fprintf(stderr, "sql_insert_tu() - %s\n", sqlite3_errmsg(coll->db));
	sqlite3_reset(sql->tu_insert);

	return id;
}

/////////////////////////////////
static void bind_extent(sqlite3_stmt *stmt, int first, const struct extent *ext) {

	sqlite3_bind_int64(stmt, first,     ext->file_id);
	sqlite3_bind_int(stmt,   first + 1, ext->begin_line);
	sqlite3_bind_int(stmt,   first + 2, ext->begin_col);
	sqlite3_bind_int(stmt,   first + 3, ext->end_line);
	sqlite3_bind_int(stmt,   first + 4, ext->end_col);

	return;
}

/////////////////////////////////
static void bind_id(sqlite3_stmt *stmt, int col, long base, long idx) {

	if(idx == NONE)
		sqlite3_bind_null(stmt, col);
	else
		sqlite3_bind_int64(stmt, col, base + idx);

	return;
}

/////////////////////////////////
static int step_done(sqlite3 *db, sqlite3_stmt *stmt, const char *what) {

	int result = sqlite3_step(stmt);
	sqlite3_reset(stmt);

	if(result != SQLITE_DONE) {
		fprintf(stderr, "sql_insert_function() - cannot add %s: %s\n", what, sqlite3_errmsg(db));
		return 1;
	}

	return 0;
}

/////////////////////////////////
// A collected function: its nodes, the function row, blocks, edges and calls
int sql_insert_function(struct collector *coll, struct function_data *fd) {

	struct sql_statements	*sql = &coll->sql;
	sqlite3			*db = coll->db;
	long			base = coll->next_node_id;
	int			errors = 0;

	if(fd->nodes->len == 0)
		return 0;

	for(unsigned int i = 0; i < fd->nodes->len; i++) {
		struct node *node = &g_array_index(fd->nodes, struct node, i);

		sqlite3_bind_int64(sql->node_insert, 1, base + i);
		sqlite3_bind_int(sql->node_insert, 2, node->kind);
		bind_id(sql->node_insert, 3, base, node->op[0]);
		bind_id(sql->node_insert, 4, base, node->op[1]);
		bind_id(sql->node_insert, 5, base, node->op[2]);
		sqlite3_bind_int64(sql->node_insert, 6, base + node->bound_right);
		sqlite3_bind_int(sql->node_insert, 7, node->depth);
		bind_extent(sql->node_insert, 8, &node->ext);
		sqlite3_bind_int(sql->node_insert, 13, node->ext.flags);
		errors += step_done(db, sql->node_insert, "a node");
	}
	coll->next_node_id = base + fd->nodes->len;

	sqlite3_bind_int64(sql->function_insert, 1, coll->tu_id);
	sqlite3_bind_int64(sql->function_insert, 2, sql_symbol_id(coll, SK_function, fd->usr, fd->name));
	sqlite3_bind_int64(sql->function_insert, 3, base);
	bind_extent(sql->function_insert, 4, &fd->ext);
	if(step_done(db, sql->function_insert, "the function"))
		return 1;
	long function_id = sqlite3_last_insert_rowid(db);
	errors += sql_add_tu_function(coll, function_id);

	// the TU keeps its skipped ranges for the files it stores definitions from
	g_hash_table_add(coll->collected_files, GINT_TO_POINTER(fd->ext.file_id));

	// Block ids come from the database, in block order
	long block_ids[fd->blocks->len + 1];
	for(unsigned int i = 0; i < fd->blocks->len; i++) {
		struct block *block = &g_array_index(fd->blocks, struct block, i);
		sqlite3_stmt *stmt = sql->block_insert;

		sqlite3_bind_int64(stmt, 1, function_id);
		sqlite3_bind_int(stmt, 2, block->kind);
		sqlite3_bind_int(stmt, 3, block->branch_depth);
		sqlite3_bind_int(stmt, 4, block->loop_depth);
		bind_id(stmt, 5, base, block->first_node);
		bind_id(stmt, 6, base, block->last_node);
		errors += step_done(db, stmt, "a block");
		block_ids[i] = sqlite3_last_insert_rowid(db);
	}

	sqlite3_bind_int64(sql->function_set_blocks, 1, block_ids[fd->entry]);
	sqlite3_bind_int64(sql->function_set_blocks, 2, block_ids[fd->exit]);
	sqlite3_bind_int64(sql->function_set_blocks, 3, function_id);
	errors += step_done(db, sql->function_set_blocks, "the entry and exit blocks");

	for(unsigned int i = 0; i < fd->edges->len; i++) {
		struct edge *edge = &g_array_index(fd->edges, struct edge, i);

		sqlite3_bind_int64(sql->edge_insert, 1, function_id);
		sqlite3_bind_int(sql->edge_insert, 2, edge->flags);
		sqlite3_bind_int64(sql->edge_insert, 3, block_ids[edge->origin]);
		sqlite3_bind_int64(sql->edge_insert, 4, block_ids[edge->dest]);
		errors += step_done(db, sql->edge_insert, "an edge");
	}

	for(unsigned int i = 0; i < fd->calls->len; i++) {
		struct call_site *call = &g_array_index(fd->calls, struct call_site, i);

		if(call->block == NONE)
			continue;

		sqlite3_bind_int64(sql->call_insert, 1, base + call->node);
		sqlite3_bind_int64(sql->call_insert, 2, function_id);
		if(call->usr)
			sqlite3_bind_int64(sql->call_insert, 3, sql_symbol_id(coll, call->kind, call->usr, call->name));
		else
			sqlite3_bind_null(sql->call_insert, 3);
		errors += step_done(db, sql->call_insert, "a call");
	}

	errors += sql_insert_srg(coll, fd->occurrences, fd->srg_edges);		// [Claude]

	return errors;
}

/////////////////////////////////
// [Claude] Occurrences (struct occurrence) and SRG edges (struct srg_edge, indexes into occurrences) of a
// function or a file-scope declaration; returns the number of errors
int sql_insert_srg(struct collector *coll, GArray *occurrences, GArray *srg_edges) {

	struct sql_statements	*sql = &coll->sql;
	sqlite3			*db = coll->db;
	int			errors = 0;

	// occurrence ids come from the database; one already there (a macro body naming the symbol more than
	// once, a header's file-scope declaration another TU stored) is reused
	long *occ_ids = g_new(long, occurrences->len + 1);
	for(unsigned int i = 0; i < occurrences->len; i++) {
		struct occurrence *occ = &g_array_index(occurrences, struct occurrence, i);
		long symbol_id = sql_symbol_id(coll, occ->kind, occ->usr, occ->name);

		occ_ids[i] = NONE;

		sqlite3_bind_int(sql->symbol_scope_set, 1, occ->scope);
		sqlite3_bind_int(sql->symbol_scope_set, 2, occ->param_pos);
		sqlite3_bind_int64(sql->symbol_scope_set, 3, symbol_id);
		errors += step_done(db, sql->symbol_scope_set, "a symbol's scope");

		sqlite3_bind_int64(sql->occurrence_insert, 1, symbol_id);
		sqlite3_bind_int64(sql->occurrence_insert, 2, occ->file_id);
		sqlite3_bind_int(sql->occurrence_insert, 3, occ->line);
		sqlite3_bind_int(sql->occurrence_insert, 4, occ->col);
		if(step_done(db, sql->occurrence_insert, "an occurrence")) {
			errors++;
			continue;
		}

		if(sqlite3_changes(db)) {
			occ_ids[i] = sqlite3_last_insert_rowid(db);
			continue;
		}

		sqlite3_bind_int64(sql->occurrence_find, 1, occ->file_id);
		sqlite3_bind_int(sql->occurrence_find, 2, occ->line);
		sqlite3_bind_int(sql->occurrence_find, 3, occ->col);
		sqlite3_bind_int64(sql->occurrence_find, 4, symbol_id);
		if(sqlite3_step(sql->occurrence_find) == SQLITE_ROW)
			occ_ids[i] = sqlite3_column_int64(sql->occurrence_find, 0);
		sqlite3_reset(sql->occurrence_find);
	}

	// adirectional: stored once, lower occurrence id first; an edge collapsed onto one occurrence is dropped
	for(unsigned int i = 0; i < srg_edges->len; i++) {
		struct srg_edge *edge = &g_array_index(srg_edges, struct srg_edge, i);
		long a = occ_ids[edge->a];
		long b = occ_ids[edge->b];

		if(a == NONE || b == NONE || a == b)
			continue;

		sqlite3_bind_int64(sql->srg_edge_insert, 1, a < b ? a : b);
		sqlite3_bind_int64(sql->srg_edge_insert, 2, a < b ? b : a);
		sqlite3_bind_int(sql->srg_edge_insert, 3, edge->kind);
		sqlite3_bind_int(sql->srg_edge_insert, 4, edge->arg_pos);
		errors += step_done(db, sql->srg_edge_insert, "an SRG edge");
	}
	g_free(occ_ids);

	return errors;
}

/////////////////////////////////
// [Claude] macros.id of a stored definition, NONE when it isn't stored
long sql_find_macro(struct collector *coll, const char *name, long file_id, unsigned int line, unsigned int col,
		const void *hash, int hash_len) {

	sqlite3_stmt	*stmt = coll->sql.macro_find;
	long		id = NONE;

	sqlite3_bind_int64(stmt, 1, file_id);
	sqlite3_bind_int(stmt,   2, line);
	sqlite3_bind_int(stmt,   3, col);
	sqlite3_bind_text(stmt,  4, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_blob(stmt,  5, hash, hash_len, SQLITE_TRANSIENT);
	if(sqlite3_step(stmt) == SQLITE_ROW)
		id = sqlite3_column_int64(stmt, 0);
	sqlite3_reset(stmt);

	return id;
}

/////////////////////////////////
// [Claude] A definition's row and its parameter names (params[0] is position 1); returns its id, NONE when it
// can't be added. Its body goes in separately (sql_insert_macro_tokens), after its macro sites are resolved
long sql_insert_macro(struct collector *coll, const char *name, long file_id, unsigned int line, unsigned int col,
		int flags, const void *hash, int hash_len, const char **params, int n_params) {

	struct sql_statements	*sql = &coll->sql;
	sqlite3_stmt		*stmt = sql->macro_insert;

	sqlite3_bind_text(stmt,  1, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 2, file_id);
	sqlite3_bind_int(stmt,   3, line);
	sqlite3_bind_int(stmt,   4, col);
	sqlite3_bind_int(stmt,   5, flags);
	sqlite3_bind_blob(stmt,  6, hash, hash_len, SQLITE_TRANSIENT);
	if(step_done(coll->db, stmt, "a macro definition"))
		return NONE;

	long id = sqlite3_last_insert_rowid(coll->db);

	for(int i = 0; i < n_params; i++) {
		sqlite3_bind_int64(sql->macro_param_insert, 1, id);
		sqlite3_bind_int(sql->macro_param_insert,   2, i + 1);
		sqlite3_bind_text(sql->macro_param_insert,  3, params[i], -1, SQLITE_TRANSIENT);
		step_done(coll->db, sql->macro_param_insert, "a macro parameter");
	}

	return id;
}

/////////////////////////////////
// [Claude] A definition's body, tokens[0] at position 0; returns the number of rows that failed
int sql_insert_macro_tokens(struct collector *coll, long macro_id, const struct macro_token *tokens, int n_tokens) {

	sqlite3_stmt	*stmt = coll->sql.macro_token_insert;
	int		errors = 0;

	for(int i = 0; i < n_tokens; i++) {
		sqlite3_bind_int64(stmt, 1, macro_id);
		sqlite3_bind_int(stmt,   2, i);
		sqlite3_bind_text(stmt,  3, tokens[i].text, -1, SQLITE_TRANSIENT);
		sqlite3_bind_int(stmt,   4, tokens[i].flags);
		sqlite3_bind_int(stmt,   5, tokens[i].param_pos);
		sqlite3_bind_int(stmt,   6, tokens[i].subst);
		if(tokens[i].site_id == NONE)
			sqlite3_bind_null(stmt, 7);
		else
			sqlite3_bind_int64(stmt, 7, tokens[i].site_id);
		errors += step_done(coll->db, stmt, "a macro token");
	}

	return errors;
}

/////////////////////////////////
// [Claude] A use of a definition in the current TU and its arguments (args[0] is position 1); returns its id,
// NONE when it can't be added
long sql_insert_macro_use(struct collector *coll, long macro_id, const struct extent *ext, const char **args, int n_args) {

	struct sql_statements	*sql = &coll->sql;
	sqlite3_stmt		*stmt = sql->macro_use_insert;

	sqlite3_bind_int64(stmt, 1, coll->tu_id);
	sqlite3_bind_int64(stmt, 2, macro_id);
	bind_extent(stmt, 3, ext);
	if(step_done(coll->db, stmt, "a macro use"))
		return NONE;

	long id = sqlite3_last_insert_rowid(coll->db);

	for(int i = 0; i < n_args; i++) {
		sqlite3_bind_int64(sql->macro_arg_insert, 1, id);
		sqlite3_bind_int(sql->macro_arg_insert,   2, i + 1);
		sqlite3_bind_text(sql->macro_arg_insert,  3, args[i], -1, SQLITE_TRANSIENT);
		step_done(coll->db, sql->macro_arg_insert, "a macro argument");
	}

	return id;
}

/////////////////////////////////
// [Claude] Whether another TU has stored a file's macro uses
int sql_macro_uses_stored(struct collector *coll, long file_id) {

	sqlite3_stmt	*stmt = coll->sql.macro_uses_stored;
	int		stored;

	sqlite3_bind_int64(stmt, 1, file_id);
	sqlite3_bind_int64(stmt, 2, coll->tu_id);
	stored = sqlite3_step(stmt) == SQLITE_ROW;
	sqlite3_reset(stmt);

	return stored;
}

// [Claude] 0.9.0 TYPES ------------------------------------------------------------------------------------------

/////////////////////////////////
// A blob that may be empty: an empty blob, never NULL
static void bind_blob(sqlite3_stmt *stmt, int col, const void *data, int len) {

	if(len > 0)
		sqlite3_bind_blob(stmt, col, data, len, SQLITE_TRANSIENT);
	else
		sqlite3_bind_zeroblob(stmt, col, 0);
}

/////////////////////////////////
// The id a find statement returns, NONE when no row; the statement is reset
static long step_find(sqlite3_stmt *stmt) {

	long id = NONE;

	if(sqlite3_step(stmt) == SQLITE_ROW)
		id = sqlite3_column_int64(stmt, 0);
	sqlite3_reset(stmt);

	return id;
}

/////////////////////////////////
// An insert's new row id, NONE when it fails
static long step_insert(sqlite3 *db, sqlite3_stmt *stmt, const char *what) {

	if(step_done(db, stmt, what))
		return NONE;

	return sqlite3_last_insert_rowid(db);
}

/////////////////////////////////
long sql_type_derivative(struct collector *coll, int flags, long long size) {

	struct sql_statements *sql = &coll->sql;

	sqlite3_bind_int(sql->type_dv_find,   1, flags);
	sqlite3_bind_int64(sql->type_dv_find, 2, size);
	long id = step_find(sql->type_dv_find);
	if(id != NONE)
		return id;

	sqlite3_bind_int(sql->type_dv_insert,   1, flags);
	sqlite3_bind_int64(sql->type_dv_insert, 2, size);

	return step_insert(coll->db, sql->type_dv_insert, "a type derivative");
}

/////////////////////////////////
// A derived_types row, found or added; resolved 0 makes a new row its own resolved type
long sql_derived_type(struct collector *coll, int root, long def_id, int quals, const void *chain, int len, long resolved) {

	struct sql_statements *sql = &coll->sql;

	sqlite3_bind_int(sql->dtype_find,   1, root);
	sqlite3_bind_int64(sql->dtype_find, 2, def_id);
	sqlite3_bind_int(sql->dtype_find,   3, quals);
	bind_blob(sql->dtype_find,	    4, chain, len);
	long id = step_find(sql->dtype_find);
	if(id != NONE)
		return id;

	sqlite3_bind_int(sql->dtype_insert,   1, root);
	sqlite3_bind_int64(sql->dtype_insert, 2, def_id);
	sqlite3_bind_int(sql->dtype_insert,   3, quals);
	bind_blob(sql->dtype_insert,	      4, chain, len);
	if(resolved)
		sqlite3_bind_int64(sql->dtype_insert, 5, resolved);
	else
		sqlite3_bind_null(sql->dtype_insert, 5);
	id = step_insert(coll->db, sql->dtype_insert, "a derived type");

	if(id != NONE && resolved == 0) {
		sqlite3_bind_int64(sql->dtype_set_resolved, 1, id);
		step_done(coll->db, sql->dtype_set_resolved, "a derived type's resolved type");
	}

	return id;
}

/////////////////////////////////
// A prototype row, found or added with its parameters; list[0] is the return type
long sql_prototype(struct collector *coll, const uint32_t *list, int n, int variadic) {

	struct sql_statements *sql = &coll->sql;

	bind_blob(sql->proto_find,	 1, list, n * sizeof(uint32_t));
	sqlite3_bind_int(sql->proto_find, 2, variadic);
	long id = step_find(sql->proto_find);
	if(id != NONE)
		return id;

	bind_blob(sql->proto_insert,	   1, list, n * sizeof(uint32_t));
	sqlite3_bind_int(sql->proto_insert, 2, variadic);
	id = step_insert(coll->db, sql->proto_insert, "a prototype");
	if(id == NONE)
		return id;

	for(int i = 1; i < n && i <= 128; i++) {
		sqlite3_bind_int64(sql->proto_param_insert, 1, id);
		sqlite3_bind_int(sql->proto_param_insert,   2, i - 1);
		sqlite3_bind_int64(sql->proto_param_insert, 3, list[i]);
		step_done(coll->db, sql->proto_param_insert, "a prototype parameter");
	}

	return id;
}

/////////////////////////////////
// A record, typedef or enum by location and content hash; kind is 'R', 'T' or 'E'
long sql_find_named(struct collector *coll, int kind, long file_id, unsigned int line, unsigned int col,
		const void *hash, int hash_len) {

	struct sql_statements	*sql = &coll->sql;
	sqlite3_stmt		*stmt = kind == 'R' ? sql->record_find : kind == 'T' ? sql->typedef_find : sql->enum_find;

	sqlite3_bind_int64(stmt, 1, file_id);
	sqlite3_bind_int(stmt,   2, line);
	sqlite3_bind_int(stmt,   3, col);
	sqlite3_bind_blob(stmt,  4, hash, hash_len, SQLITE_TRANSIENT);

	return step_find(stmt);
}

/////////////////////////////////
// size < 0: no definition in the TU, sizeof is NULL
long sql_insert_record(struct collector *coll, const char *tag, long file_id, unsigned int line, unsigned int col,
		const void *hash, int hash_len, int flags, long long size) {

	sqlite3_stmt *stmt = coll->sql.record_insert;

	sqlite3_bind_text(stmt,  1, tag, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 2, file_id);
	sqlite3_bind_int(stmt,   3, line);
	sqlite3_bind_int(stmt,   4, col);
	sqlite3_bind_blob(stmt,  5, hash, hash_len, SQLITE_TRANSIENT);
	sqlite3_bind_int(stmt,   6, flags);
	if(size >= 0)
		sqlite3_bind_int64(stmt, 7, size);
	else
		sqlite3_bind_null(stmt, 7);

	return step_insert(coll->db, stmt, "a record");
}

/////////////////////////////////
// offset in bits, < 0 when unknown; bit_width < 0 when not a bit-field
int sql_insert_field(struct collector *coll, long record_id, int idx, const char *name, int flags,
		long long offset, int bit_width, long dtype_id) {

	sqlite3_stmt *stmt = coll->sql.field_insert;

	sqlite3_bind_int64(stmt, 1, record_id);
	sqlite3_bind_int(stmt,   2, idx);
	sqlite3_bind_text(stmt,  3, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int(stmt,   4, flags);
	if(offset >= 0) {
		sqlite3_bind_int64(stmt, 5, offset / 8);
		sqlite3_bind_int(stmt,   6, offset % 8);
	}
	else {
		sqlite3_bind_null(stmt, 5);
		sqlite3_bind_null(stmt, 6);
	}
	if(bit_width >= 0)
		sqlite3_bind_int(stmt, 7, bit_width);
	else
		sqlite3_bind_null(stmt, 7);
	sqlite3_bind_int64(stmt, 8, dtype_id);

	return step_done(coll->db, stmt, "a field");
}

/////////////////////////////////
// The row goes in first, with an empty chain: its chain and canonical type (sql_set_typedef) may lead back to it
long sql_insert_typedef(struct collector *coll, const char *name, long file_id, unsigned int line, unsigned int col,
		const void *hash, int hash_len) {

	sqlite3_stmt *stmt = coll->sql.typedef_insert;

	sqlite3_bind_text(stmt,  1, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 2, file_id);
	sqlite3_bind_int(stmt,   3, line);
	sqlite3_bind_int(stmt,   4, col);
	sqlite3_bind_blob(stmt,  5, hash, hash_len, SQLITE_TRANSIENT);

	return step_insert(coll->db, stmt, "a typedef");
}

/////////////////////////////////
int sql_set_typedef(struct collector *coll, long id, const void *chain, int len, long canonical) {

	sqlite3_stmt *stmt = coll->sql.typedef_set;

	bind_blob(stmt,		 1, chain, len);
	sqlite3_bind_int64(stmt, 2, canonical);
	sqlite3_bind_int64(stmt, 3, id);

	return step_done(coll->db, stmt, "a typedef's chain");
}

/////////////////////////////////
long sql_insert_enum(struct collector *coll, const char *tag, long file_id, unsigned int line, unsigned int col,
		const void *hash, int hash_len, int base_root) {

	sqlite3_stmt *stmt = coll->sql.enum_insert;

	sqlite3_bind_text(stmt,  1, tag, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 2, file_id);
	sqlite3_bind_int(stmt,   3, line);
	sqlite3_bind_int(stmt,   4, col);
	sqlite3_bind_blob(stmt,  5, hash, hash_len, SQLITE_TRANSIENT);
	sqlite3_bind_int(stmt,   6, base_root);

	return step_insert(coll->db, stmt, "an enum");
}

/////////////////////////////////
int sql_insert_enum_constant(struct collector *coll, long enum_id, const char *name, long long value) {

	sqlite3_stmt *stmt = coll->sql.enum_const_insert;

	sqlite3_bind_int64(stmt, 1, enum_id);
	sqlite3_bind_text(stmt,  2, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 3, value);

	return step_done(coll->db, stmt, "an enum constant");
}

/////////////////////////////////
// The current TU saw this record, typedef or enum row; kind is its root_types id
int sql_insert_tu_type(struct collector *coll, int kind, long type_id) {

	sqlite3_stmt *stmt = coll->sql.tu_type_insert;

	sqlite3_bind_int64(stmt, 1, coll->tu_id);
	sqlite3_bind_int(stmt,   2, kind);
	sqlite3_bind_int64(stmt, 3, type_id);

	return step_done(coll->db, stmt, "a TU's type");
}
