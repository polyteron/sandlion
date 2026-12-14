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
#include "types_schema.h"		// [Claude] 0.9.0 db/types.sql

static int prepare(sqlite3 *, sqlite3_stmt **, const char *);
static int step_done(sqlite3 *, sqlite3_stmt *, const char *);
static long step_find(sqlite3_stmt *);						// [Claude] 0.9.0
static long step_insert(sqlite3 *, sqlite3_stmt *, const char *);		// [Claude] 0.9.0
static void bind_text_or_null(sqlite3_stmt *, int, const char *);		// [Claude] 0.9.0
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
// [Claude] 0.9.0 or from the schema given (db/types.sql for types.db)
static int sql_mk_tables(sqlite3 *db, const unsigned char *schema, unsigned int schema_len) {

	char *text = g_strndup((const char *) schema, schema_len);
	int result = sql_exec(db, text);
	g_free(text);

	return result;
}

/////////////////////////////////
// Open the database, creating its tables when the file is new
// [Claude] 0.9.0 from the schema given: sql_db_open() and sql_types_db_open() below
static int db_open(sqlite3 **db, const char *filename, const unsigned char *schema, unsigned int schema_len) {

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
		result = sql_mk_tables(*db, schema, schema_len);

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
// [Claude] 0.9.0 A TG (or project) database, db/sapling.sql
int sql_db_open(sqlite3 **db, const char *filename) {

	return db_open(db, filename, sapling_sql, sapling_sql_len);
}

/////////////////////////////////
// [Claude] 0.9.0 A build's types.db, db/types.sql
int sql_types_db_open(sqlite3 **db, const char *filename) {

	return db_open(db, filename, types_sql, types_sql_len);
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
		"INSERT INTO \"translation_units\" (file_id, args_hash, translation_group_id, archive_id) VALUES (?,?,?,?);");	// [Claude] 0.9.0 TG
	result |= prepare(db, &sql->tu_files_find,
		"SELECT f.id, f.name, f.hash, f.version, t.version FROM \"tu_files\" t JOIN \"files\" f ON f.id = t.file_id "
		"WHERE t.tu_id = ?;");
	result |= prepare(db, &sql->tu_file_insert,
		"INSERT OR REPLACE INTO \"tu_files\" (tu_id, file_id, version) VALUES (?,?,?);");
	result |= prepare(db, &sql->skipped_insert,
		"INSERT INTO \"skipped_ranges\" (tu_id, file_id, begin_line, begin_col, end_line, end_col) VALUES (?,?,?,?,?,?);");
	result |= prepare(db, &sql->node_insert,
		"INSERT INTO \"trees\" (id, e_node_kind, op_a, op_b, op_c, bound_right, depth, "
		"file_id, begin_line, begin_col, end_line, end_col, flags, dtype_id) VALUES (?,?,?,?,?,?,?,?,?,?,?,?,?,?);");
	// [Claude] 0.9.0 step 6.2 literals, one row per distinct value: numeric, string, raw
	result |= prepare(db, &sql->lit_find[0], "SELECT id FROM \"numeric_literals\" WHERE value = ?;");
	result |= prepare(db, &sql->lit_insert[0], "INSERT INTO \"numeric_literals\" (value) VALUES (?);");
	result |= prepare(db, &sql->lit_find[1], "SELECT id FROM \"string_literals\" WHERE value = ?;");
	result |= prepare(db, &sql->lit_insert[1], "INSERT INTO \"string_literals\" (value) VALUES (?);");
	result |= prepare(db, &sql->lit_find[2], "SELECT id FROM \"raw_literals\" WHERE value = ?;");
	result |= prepare(db, &sql->lit_insert[2], "INSERT INTO \"raw_literals\" (value) VALUES (?);");
	// [Claude] 0.9.0 step 6.3 references
	result |= prepare(db, &sql->builtin_find,
		"SELECT id FROM \"functions\" WHERE flags & 4 AND name = ? AND prototype_id IS ? LIMIT 1;");
	result |= prepare(db, &sql->named_of_dtype,
		"SELECT p_definition_id FROM \"derived_types\" WHERE id = ? AND root_type_id IN (?, ?) AND p_definition_id != 0 "
		"AND length(type_chain) = 0;");
	result |= prepare(db, &sql->enum_const_find,
		"SELECT id FROM \"enum_constants\" WHERE enum_id = ? AND identifier = ?;");
	result |= prepare(db, &sql->ref_set, "UPDATE \"trees\" SET op_a = ? WHERE id = ?;");
	result |= prepare(db, &sql->member_set, "UPDATE \"trees\" SET op_b = ?, op_c = ? WHERE id = ?;");
	// [Claude] 0.9.0 Redwood's functions; tu_id, scope_id NULL in entity space
	result |= prepare(db, &sql->function_insert,
		"INSERT INTO \"functions\" (tu_id, prototype_id, name, scope_id, flags, tree_id) VALUES (?,?,?,?,?,?);");
	result |= prepare(db, &sql->block_insert,
		"INSERT INTO \"basic_blocks\" (function_id, e_block_kind, branch_depth, loop_depth, first_node_id, last_node_id) "
		"VALUES (?,?,?,?,?,?);");
	result |= prepare(db, &sql->edge_insert,
		"INSERT OR IGNORE INTO \"cfg_edges\" (function_id, flags, origin_id, dest_id) VALUES (?,?,?,?);");
	// [Claude] 0.9.0 entities
	result |= prepare(db, &sql->body_find,
		"SELECT function_id FROM \"function_bodies\" WHERE hash = ?;");
	result |= prepare(db, &sql->body_insert,
		"INSERT INTO \"function_bodies\" (hash, function_id) VALUES (?,?);");
	result |= prepare(db, &sql->param_insert,
		"INSERT INTO \"func_params\" (func_id, param_idx, dtype_id, identifier) VALUES (?,?,?,?);");
	result |= prepare(db, &sql->scope_find,
		"SELECT id FROM \"scopes\" WHERE parent_id IS ?1 AND e_scope_type = ?2 AND bind_id IS ?3;");
	result |= prepare(db, &sql->scope_insert,
		"INSERT INTO \"scopes\" (parent_id, e_scope_type, bind_id) VALUES (?,?,?);");
	result |= prepare(db, &sql->proto_of_dtype,
		"SELECT p_definition_id FROM \"derived_types\" WHERE id = ? AND root_type_id = 26;");
	// [Claude] 0.9.0 stage 2
	result |= prepare(db, &sql->loc_find,
		"SELECT id FROM \"source_locations\" WHERE file_id = ? AND line = ? AND col = ?;");
	result |= prepare(db, &sql->loc_insert,
		"INSERT INTO \"source_locations\" (file_id, line, col) VALUES (?,?,?);");
	result |= prepare(db, &sql->decl_insert,
		"INSERT INTO \"declarations\" (e_decl_kind, definition_id, scope_id, src_loc_id, src_range_end) VALUES (?,?,?,?,?);");
	result |= prepare(db, &sql->decl_set_definition,
		"UPDATE \"declarations\" SET definition_id = ? WHERE id = ?;");
	result |= prepare(db, &sql->function_set_declaration,
		"UPDATE \"functions\" SET declaration_id = ? WHERE id = ?;");
	result |= prepare(db, &sql->var_insert,
		"INSERT INTO \"variables\" (declaration_id, dtype_id, scope_id, identifier, bind_id, e_store_class, initializer_id) "
		"VALUES (?,?,?,?,?,?,?);");		// [Claude] 0.9.0 step 6.2 initializer_id
	// [Claude] 0.9.0 stage 3 symbols and stubs; a stub is found by its symbol, its declaration's location and its type
	result |= prepare(db, &sql->sym_find,
		"SELECT id FROM \"symbols\" WHERE name = ? AND version = '' AND scope_id = ?;");
	result |= prepare(db, &sql->sym_insert,
		"INSERT INTO \"symbols\" (name, scope_id, p_entity_id, e_type_id, e_bind_id, e_visibility_id) VALUES (?,?,?,?,?,?);");
	result |= prepare(db, &sql->function_set_symbol,
		"UPDATE \"functions\" SET symbol_id = ? WHERE id = ?;");
	result |= prepare(db, &sql->variable_set_symbol,
		"UPDATE \"variables\" SET symbol_id = ? WHERE id = ?;");
	result |= prepare(db, &sql->stub_function_find,
		"SELECT f.id FROM \"functions\" f JOIN \"declarations\" d ON d.id = f.declaration_id "
		"WHERE f.tree_id IS NULL AND f.scope_id IS NULL AND f.symbol_id = ?1 AND d.src_loc_id = ?2 AND f.prototype_id IS ?3;");
	result |= prepare(db, &sql->stub_function_insert,
		"INSERT INTO \"functions\" (prototype_id, declaration_id, symbol_id, name, flags) VALUES (?,?,?,?,?);");
	result |= prepare(db, &sql->stub_variable_find,
		"SELECT v.id FROM \"variables\" v JOIN \"declarations\" d ON d.id = v.declaration_id "
		"WHERE v.scope_id IS NULL AND v.symbol_id = ?1 AND d.src_loc_id = ?2 AND v.dtype_id = ?3;");
	// a header static variable's declaration, shared by the TUs that use it: same location, type and name
	result |= prepare(db, &sql->shared_var_decl_find,
		"SELECT d.id FROM \"declarations\" d JOIN \"variables\" v ON v.declaration_id = d.id "
		"WHERE d.e_decl_kind = 8 AND d.scope_id IS NULL AND d.src_loc_id = ? AND v.dtype_id = ? AND v.identifier = ? LIMIT 1;");
	// [Claude] 0.9.0 step 6.1 the shared declaration of a header function stored per TU: no scope, no definition
	result |= prepare(db, &sql->shared_func_decl_find,
		"SELECT d.id FROM \"declarations\" d JOIN \"functions\" f ON f.declaration_id = d.id "
		"WHERE d.e_decl_kind = 6 AND d.scope_id IS NULL AND d.definition_id IS NULL AND d.src_loc_id = ? "
		"AND f.prototype_id IS ? AND f.name = ? LIMIT 1;");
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
		"SELECT id FROM \"records\" WHERE hash = ?;");
	result |= prepare(db, &sql->record_insert,
		"INSERT INTO \"records\" (tag, file_id, line, col, hash, flags, sizeof) VALUES (?,?,?,?,?,?,?);");
	result |= prepare(db, &sql->field_insert,
		"INSERT INTO \"fields\" (record_id, field_idx, identifier, flags, byte_offset, bit_offset, bit_width, dtype_id) "
		"VALUES (?,?,?,?,?,?,?,?);");
	result |= prepare(db, &sql->typedef_find,
		"SELECT id FROM \"typedefs\" WHERE hash = ?;");
	result |= prepare(db, &sql->typedef_insert,
		"INSERT INTO \"typedefs\" (name, file_id, line, col, hash, typedef_chain, canonical_dtype_id) "
		"VALUES (?,?,?,?,?,x'',0);");
	result |= prepare(db, &sql->typedef_set,
		"UPDATE \"typedefs\" SET typedef_chain = ?, canonical_dtype_id = ? WHERE id = ?;");
	result |= prepare(db, &sql->enum_find,
		"SELECT id FROM \"enumerations\" WHERE hash = ?;");
	result |= prepare(db, &sql->enum_insert,
		"INSERT INTO \"enumerations\" (tag, file_id, line, col, hash, base_type_id) VALUES (?,?,?,?,?,?);");
	result |= prepare(db, &sql->enum_const_insert,
		"INSERT INTO \"enum_constants\" (enum_id, identifier, value) VALUES (?,?,?);");
	result |= prepare(db, &sql->tu_type_insert,
		"INSERT OR IGNORE INTO \"tu_types\" (tu_id, kind, type_id) VALUES (?,?,?);");
	// [Claude] 0.9.0 type signatures
	result |= prepare(db, &sql->sig_insert,
		"INSERT OR REPLACE INTO \"type_signatures\" (kind, type_id, signature) VALUES (?,?,?);");
	result |= prepare(db, &sql->sig_find,
		"SELECT signature FROM \"type_signatures\" WHERE kind = ? AND type_id = ?;");

	// [Claude] 0.9.0 translation groups; a TG of the build is found by v_filepath, one from outside it by cc_name
	result |= prepare(db, &sql->tg_find,
		"SELECT id FROM \"translation_groups\" WHERE v_filepath IS ?1 AND cc_name IS ?2;");
	result |= prepare(db, &sql->tg_insert,
		"INSERT INTO \"translation_groups\" (e_tg_type, cc_name, so_name, v_filepath) VALUES (?,?,?,?);");
	result |= prepare(db, &sql->tg_static_insert,
		"INSERT INTO \"tg_static\" (tg_id, seq, archive_id, whole_archive) VALUES (?,?,?,?);");
	result |= prepare(db, &sql->tg_needed_insert,
		"INSERT INTO \"tg_needed\" (tg_id, seq, needed_id) VALUES (?,?,?);");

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
// A function of the TU's own source file, with the range of its tree
struct dead_function {
	long	tree_id;
	long	bound_right;
};

/////////////////////////////////
// Remove a TU: the functions of its own source file go with their trees, parameters, blocks and edges
// [Claude] 0.9.0: entity space stays (functions from headers, types): other TUs may use it, and nothing records
// which do; a header function's skipped ranges and macro uses were the storing TU's and go with it
int sql_delete_tu(sqlite3 *db, long tu_id) {

	sqlite3_stmt	*dead = NULL, *drop_tree = NULL;
	GArray		*gone  = g_array_new(FALSE, FALSE, sizeof(struct dead_function));
	char		*text;
	int		result;

	result = prepare(db, &dead,
		"SELECT f.tree_id, t.bound_right FROM \"functions\" f JOIN \"trees\" t ON t.id = f.tree_id WHERE f.tu_id = ?;");
	result |= prepare(db, &drop_tree,
		"DELETE FROM \"trees\" WHERE id BETWEEN ? AND ?;");

	// read the trees first, then drop them: the query reads the rows being deleted
	if(result == SQLITE_OK) {
		sqlite3_bind_int64(dead, 1, tu_id);
		while(sqlite3_step(dead) == SQLITE_ROW) {
			struct dead_function d = {
				.tree_id	= sqlite3_column_int64(dead, 0),
				.bound_right	= sqlite3_column_int64(dead, 1)
			};
			g_array_append_val(gone, d);
		}

		for(unsigned int i = 0; i < gone->len && result == SQLITE_OK; i++) {
			struct dead_function *d = &g_array_index(gone, struct dead_function, i);

			sqlite3_bind_int64(drop_tree, 1, d->tree_id);
			sqlite3_bind_int64(drop_tree, 2, d->bound_right);
			result = step_done(db, drop_tree, "removal of a tree") ? 1 : SQLITE_OK;
		}
	}

	sqlite3_finalize(dead);
	sqlite3_finalize(drop_tree);
	g_array_free(gone, TRUE);

	if(result != SQLITE_OK) {
		fprintf(stderr, "sql_delete_tu() - cannot remove TU %ld: %s\n", tu_id, sqlite3_errmsg(db));
		return result;
	}

	// [Claude] 0.9.0 stage 2: the TU's scopes (its own, its functions', their blocks') with the declarations and
	// variables in them; shared declarations (scope NULL) and source locations stay
	text = g_strdup_printf(
		"CREATE TEMP TABLE IF NOT EXISTS \"dead_scopes\" (id INTEGER PRIMARY KEY);"
		"DELETE FROM \"dead_scopes\";"
		"INSERT INTO \"dead_scopes\" (id) WITH RECURSIVE s(id) AS ("
		"SELECT id FROM \"scopes\" WHERE e_scope_type = 3 AND bind_id = %ld "
		"UNION SELECT c.id FROM \"scopes\" c JOIN s ON c.parent_id = s.id) SELECT id FROM s;"
		"DELETE FROM \"declarations\" WHERE scope_id IN (SELECT id FROM \"dead_scopes\");"
		"DELETE FROM \"symbols\" WHERE scope_id IN (SELECT id FROM \"dead_scopes\");"		// [Claude] 0.9.0 stage 3
		"DELETE FROM \"variables\" WHERE scope_id IN (SELECT id FROM \"dead_scopes\");"
		"DELETE FROM \"scopes\" WHERE id IN (SELECT id FROM \"dead_scopes\");",
		tu_id);
	result = sql_exec(db, text);
	g_free(text);
	if(result != SQLITE_OK)
		return result;

	text = g_strdup_printf(
		"DELETE FROM \"tu_types\" WHERE tu_id = %ld;"							// [Claude] 0.9.0
		"DELETE FROM \"cfg_edges\" WHERE function_id IN (SELECT id FROM \"functions\" WHERE tu_id = %ld);"
		"DELETE FROM \"basic_blocks\" WHERE function_id IN (SELECT id FROM \"functions\" WHERE tu_id = %ld);"
		"DELETE FROM \"func_params\" WHERE func_id IN (SELECT id FROM \"functions\" WHERE tu_id = %ld);"	// [Claude] 0.9.0
		"DELETE FROM \"functions\" WHERE tu_id = %ld;"
		"DELETE FROM \"scopes\" WHERE e_scope_type = 3 AND bind_id = %ld;"				// [Claude] 0.9.0
		"DELETE FROM \"skipped_ranges\" WHERE tu_id = %ld;"
		"DELETE FROM \"macro_args\" WHERE use_id IN (SELECT id FROM \"macro_uses\" WHERE tu_id = %ld);"	// [Claude]
		"DELETE FROM \"macro_uses\" WHERE tu_id = %ld;"							// [Claude]
		"DELETE FROM \"tu_files\" WHERE tu_id = %ld;"
		"DELETE FROM \"translation_units\" WHERE id = %ld;",
		tu_id, tu_id, tu_id, tu_id, tu_id, tu_id, tu_id, tu_id, tu_id, tu_id, tu_id);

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

static void bind_id(sqlite3_stmt *, int, long, long);		// [Claude] 0.9.0 step 8 defined below

/////////////////////////////////
long sql_insert_tu(struct collector *coll, long file_id, GBytes *args_hash) {

	struct sql_statements	*sql = &coll->sql;
	gsize			hash_len = 0;
	const void		*hash = g_bytes_get_data(args_hash, &hash_len);
	long			id = NONE;

	sqlite3_bind_int64(sql->tu_insert, 1, file_id);
	sqlite3_bind_blob(sql->tu_insert, 2, hash, hash_len, SQLITE_TRANSIENT);
	// [Claude] 0.9.0 the database's TG, NULL without -s/-g
	if(coll->tg_id != NONE)
		sqlite3_bind_int64(sql->tu_insert, 3, coll->tg_id);
	else
		sqlite3_bind_null(sql->tu_insert, 3);
	bind_id(sql->tu_insert, 4, 0, coll->tu_archive_id);		// [Claude] 0.9.0 step 8 NONE: the TG's own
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
// A collected function: its nodes, the function row, blocks and edges
// [Claude] 0.9.0 Redwood's row: tu_id and scope_id NONE in entity space (stored as NULL), flags FN_*, prototype_id
// NONE when the type is unsupported. Returns the function id, NONE when the row cannot be added or there is no tree
long sql_insert_function(struct collector *coll, struct function_data *fd, long scope_id, long tu_id, int flags,
	long prototype_id) {

	struct sql_statements	*sql = &coll->sql;
	sqlite3			*db = coll->db;
	long			base = coll->next_node_id;
	int			errors = 0;

	if(fd->nodes->len == 0)
		return NONE;

	for(unsigned int i = 0; i < fd->nodes->len; i++) {
		struct node *node = &g_array_index(fd->nodes, struct node, i);

		sqlite3_bind_int64(sql->node_insert, 1, base + i);
		sqlite3_bind_int(sql->node_insert, 2, node->kind);
		// [Claude] 0.9.0 step 6.2 an operand that is a row is stored as it is, a node index becomes its id
		bind_id(sql->node_insert, 3, (node->raw & 1) ? 0 : base, node->op[0]);
		bind_id(sql->node_insert, 4, (node->raw & 2) ? 0 : base, node->op[1]);
		bind_id(sql->node_insert, 5, (node->raw & 4) ? 0 : base, node->op[2]);
		sqlite3_bind_int64(sql->node_insert, 6, base + node->bound_right);
		sqlite3_bind_int(sql->node_insert, 7, node->depth);
		bind_extent(sql->node_insert, 8, &node->ext);
		sqlite3_bind_int(sql->node_insert, 13, node->ext.flags);
		bind_id(sql->node_insert, 14, 0, node->dtype);		// [Claude] 0.9.0 step 6.2
		errors += step_done(db, sql->node_insert, "a node");
	}
	coll->next_node_id = base + fd->nodes->len;

	// [Claude] 0.9.0
	bind_id(sql->function_insert, 1, 0, tu_id);
	bind_id(sql->function_insert, 2, 0, prototype_id);
	sqlite3_bind_text(sql->function_insert, 3, fd->name, -1, SQLITE_TRANSIENT);
	bind_id(sql->function_insert, 4, 0, scope_id);
	sqlite3_bind_int(sql->function_insert, 5, flags);
	sqlite3_bind_int64(sql->function_insert, 6, base);
	if(step_done(db, sql->function_insert, "the function"))
		return NONE;
	long function_id = sqlite3_last_insert_rowid(db);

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

	for(unsigned int i = 0; i < fd->edges->len; i++) {
		struct edge *edge = &g_array_index(fd->edges, struct edge, i);

		sqlite3_bind_int64(sql->edge_insert, 1, function_id);
		sqlite3_bind_int(sql->edge_insert, 2, edge->flags);
		sqlite3_bind_int64(sql->edge_insert, 3, block_ids[edge->origin]);
		sqlite3_bind_int64(sql->edge_insert, 4, block_ids[edge->dest]);
		errors += step_done(db, sql->edge_insert, "an edge");
	}

	if(errors)
		fprintf(stderr, "sql_insert_function() - %s: %d rows not added\n", fd->name, errors);

	return function_id;
}

/////////////////////////////////
// [Claude] 0.9.0 The entity-space function with this body hash, NONE when it isn't stored yet
long sql_find_body(struct collector *coll, const void *hash, int hash_len) {

	sqlite3_bind_blob(coll->sql.body_find, 1, hash, hash_len, SQLITE_TRANSIENT);

	return step_find(coll->sql.body_find);
}

/////////////////////////////////
// [Claude] 0.9.0 Record an entity-space function's body hash
int sql_insert_body(struct collector *coll, const void *hash, int hash_len, long function_id) {

	sqlite3_bind_blob(coll->sql.body_insert, 1, hash, hash_len, SQLITE_TRANSIENT);
	sqlite3_bind_int64(coll->sql.body_insert, 2, function_id);

	return step_done(coll->db, coll->sql.body_insert, "a function body");
}

/////////////////////////////////
// [Claude] 0.9.0 A parameter of a stored function: position from 0, its derived type, its name (NULL for none)
int sql_insert_param(struct collector *coll, long func_id, int idx, long dtype_id, const char *identifier) {

	sqlite3_stmt *stmt = coll->sql.param_insert;

	sqlite3_bind_int64(stmt, 1, func_id);
	sqlite3_bind_int(stmt,   2, idx);
	sqlite3_bind_int64(stmt, 3, dtype_id);
	bind_text_or_null(stmt,  4, identifier);

	return step_done(coll->db, stmt, "a parameter");
}

/////////////////////////////////
// [Claude] 0.9.0 A scope, found or added: its parent (NONE for none), scope_types id, and what it binds to (NONE
// for nothing). NONE when it cannot be added
long sql_scope(struct collector *coll, long parent_id, int type, long bind_id_) {

	struct sql_statements *sql = &coll->sql;
	long id;

	bind_id(sql->scope_find, 1, 0, parent_id);
	sqlite3_bind_int(sql->scope_find, 2, type);
	bind_id(sql->scope_find, 3, 0, bind_id_);
	if((id = step_find(sql->scope_find)) != NONE)
		return id;

	bind_id(sql->scope_insert, 1, 0, parent_id);
	sqlite3_bind_int(sql->scope_insert, 2, type);
	bind_id(sql->scope_insert, 3, 0, bind_id_);

	return step_insert(coll->db, sql->scope_insert, "a scope");
}

/////////////////////////////////
// [Claude] 0.9.0 A source_locations id, found or added; NONE when it cannot be added
long sql_location(struct collector *coll, long file_id, unsigned int line, unsigned int col) {

	struct sql_statements *sql = &coll->sql;
	long id;

	sqlite3_bind_int64(sql->loc_find, 1, file_id);
	sqlite3_bind_int(sql->loc_find, 2, line);
	sqlite3_bind_int(sql->loc_find, 3, col);
	if((id = step_find(sql->loc_find)) != NONE)
		return id;

	sqlite3_bind_int64(sql->loc_insert, 1, file_id);
	sqlite3_bind_int(sql->loc_insert, 2, line);
	sqlite3_bind_int(sql->loc_insert, 3, col);

	return step_insert(coll->db, sql->loc_insert, "a source location");
}

/////////////////////////////////
// [Claude] 0.9.0 A declaration: declaration_kinds id, definition (NONE for none yet), scope (NONE in entity space),
// its location and the end of its extent (NONE for none)
long sql_insert_declaration(struct collector *coll, int kind, long definition_id, long scope_id, long loc_id, long end_id) {

	sqlite3_stmt *stmt = coll->sql.decl_insert;

	sqlite3_bind_int(stmt, 1, kind);
	bind_id(stmt, 2, 0, definition_id);
	bind_id(stmt, 3, 0, scope_id);
	sqlite3_bind_int64(stmt, 4, loc_id);
	bind_id(stmt, 5, 0, end_id);

	return step_insert(coll->db, stmt, "a declaration");
}

/////////////////////////////////
// [Claude] 0.9.0 Point a declaration at the row it declares, once that row exists
int sql_set_declaration_definition(struct collector *coll, long decl_id, long definition_id) {

	sqlite3_bind_int64(coll->sql.decl_set_definition, 1, definition_id);
	sqlite3_bind_int64(coll->sql.decl_set_definition, 2, decl_id);

	return step_done(coll->db, coll->sql.decl_set_definition, "a declaration's definition");
}

/////////////////////////////////
// [Claude] 0.9.0 A function's declaration
int sql_set_function_declaration(struct collector *coll, long function_id, long decl_id) {

	sqlite3_bind_int64(coll->sql.function_set_declaration, 1, decl_id);
	sqlite3_bind_int64(coll->sql.function_set_declaration, 2, function_id);

	return step_done(coll->db, coll->sql.function_set_declaration, "a function's declaration");
}

/////////////////////////////////
// [Claude] 0.9.0 A variable: its declaration, type, scope, name, binding block node (0 when not bound to a block)
// and e_store_class. NONE when it cannot be added
// [Claude] 0.9.0 step 6.2 init_id: the initializer's tree node id, NONE for none
long sql_insert_variable(struct collector *coll, long decl_id, long dtype_id, long scope_id, const char *identifier,
	long bind, int store_class, long init_id) {

	sqlite3_stmt *stmt = coll->sql.var_insert;

	sqlite3_bind_int64(stmt, 1, decl_id);
	sqlite3_bind_int64(stmt, 2, dtype_id);
	bind_id(stmt, 3, 0, scope_id);				// [Claude] 0.9.0 stage 3: NONE (NULL) for a stub
	sqlite3_bind_text(stmt, 4, identifier, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 5, bind);
	sqlite3_bind_int(stmt, 6, store_class);
	bind_id(stmt, 7, 0, init_id);		// [Claude] 0.9.0 step 6.2

	return step_insert(coll->db, stmt, "a variable");
}

/////////////////////////////////
// [Claude] 0.9.0 step 6.3 The record ('R') or enumeration ('E') a derived type names directly (no pointer or array
// between), NONE when it names none
long sql_named_of_dtype(struct collector *coll, long dtype_id, int kind) {

	sqlite3_stmt *stmt = coll->sql.named_of_dtype;

	sqlite3_bind_int64(stmt, 1, dtype_id);
	sqlite3_bind_int(stmt, 2, kind == 'R' ? 23 : 25);
	sqlite3_bind_int(stmt, 3, kind == 'R' ? 24 : 25);

	return step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 step 6.3 An enumeration's constant by name, NONE when it has none of that name
long sql_enum_constant(struct collector *coll, long enum_id, const char *name) {

	sqlite3_stmt *stmt = coll->sql.enum_const_find;

	sqlite3_bind_int64(stmt, 1, enum_id);
	sqlite3_bind_text(stmt, 2, name, -1, SQLITE_TRANSIENT);

	return step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 step 6.3 A tree node's reference: member 0, op_a = a; member 1, op_b = a and op_c = b. NONE
// leaves it NULL
void sql_set_reference(struct collector *coll, long node, int member, long a, long b) {

	sqlite3_stmt *stmt = member ? coll->sql.member_set : coll->sql.ref_set;

	if(a == NONE)
		return;

	sqlite3_bind_int64(stmt, 1, a);
	if(member) {
		sqlite3_bind_int64(stmt, 2, b);
		sqlite3_bind_int64(stmt, 3, node);
	}
	else
		sqlite3_bind_int64(stmt, 2, node);

	if(sqlite3_step(stmt) != SQLITE_DONE)
		fprintf(stderr, "sql_set_reference() - cannot set node %ld: %s\n", node, sqlite3_errmsg(coll->db));
	sqlite3_reset(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 step 6.2 A literal's row, found or added: table 0 numeric_literals (value), 1 string_literals (text),
// 2 raw_literals (text's len bytes). NONE when it cannot be added
long sql_literal(struct collector *coll, int table, long long value, const char *text, int len) {

	sqlite3_stmt	*find = coll->sql.lit_find[table];
	sqlite3_stmt	*insert = coll->sql.lit_insert[table];
	long		id;

	for(int pass = 0; pass < 2; pass++) {
		sqlite3_stmt *stmt = pass ? insert : find;

		if(table == 0)
			sqlite3_bind_int64(stmt, 1, value);
		else if(table == 1)
			sqlite3_bind_text(stmt, 1, text ? text : "", -1, SQLITE_TRANSIENT);
		else
			sqlite3_bind_blob(stmt, 1, text ? text : "", len, SQLITE_TRANSIENT);

		if(!pass && (id = step_find(stmt)) != NONE)
			return id;
	}

	return step_insert(coll->db, insert, "a literal");
}

/////////////////////////////////
// [Claude] 0.9.0 stage 3 A symbol, found or added by its link name in a scope (version ''): p_entity_id NONE for an
// undefined one, e_sym_type, e_sym_binding and e_sym_visibility ids. NONE when it cannot be added
long sql_symbol(struct collector *coll, const char *name, long scope_id, long entity_id, int type, int bind, int visibility) {

	struct sql_statements *sql = &coll->sql;
	long id;

	sqlite3_bind_text(sql->sym_find, 1, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(sql->sym_find, 2, scope_id);
	if((id = step_find(sql->sym_find)) != NONE)
		return id;

	sqlite3_bind_text(sql->sym_insert, 1, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(sql->sym_insert, 2, scope_id);
	bind_id(sql->sym_insert, 3, 0, entity_id);
	sqlite3_bind_int(sql->sym_insert, 4, type);
	sqlite3_bind_int(sql->sym_insert, 5, bind);
	sqlite3_bind_int(sql->sym_insert, 6, visibility);

	return step_insert(coll->db, sql->sym_insert, "a symbol");
}

/////////////////////////////////
// [Claude] 0.9.0 stage 3 An entity's symbol: decl_kind DK_function sets functions.symbol_id, else variables'
int sql_set_entity_symbol(struct collector *coll, int decl_kind, long entity_id, long symbol_id) {

	sqlite3_stmt *stmt = decl_kind == DK_function ? coll->sql.function_set_symbol : coll->sql.variable_set_symbol;

	sqlite3_bind_int64(stmt, 1, symbol_id);
	sqlite3_bind_int64(stmt, 2, entity_id);

	return step_done(coll->db, stmt, "an entity's symbol");
}

/////////////////////////////////
// [Claude] 0.9.0 stage 3 A stored stub: decl_kind DK_function or DK_variable, its symbol, its declaration's location,
// and its type (prototypes id for a function, NONE when unsupported; derived_types id for a variable)
long sql_find_stub(struct collector *coll, int decl_kind, long symbol_id, long loc_id, long type_id) {

	sqlite3_stmt *stmt = decl_kind == DK_function ? coll->sql.stub_function_find : coll->sql.stub_variable_find;

	sqlite3_bind_int64(stmt, 1, symbol_id);
	sqlite3_bind_int64(stmt, 2, loc_id);
	bind_id(stmt, 3, 0, type_id);

	return step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 stage 3 A function stub: no scope, no tree
long sql_insert_stub_function(struct collector *coll, long prototype_id, long decl_id, long symbol_id, const char *name,
	int flags) {

	sqlite3_stmt *stmt = coll->sql.stub_function_insert;

	bind_id(stmt, 1, 0, prototype_id);
	bind_id(stmt, 2, 0, decl_id);		// [Claude] 0.9.0 step 6.3 NONE (NULL) for a builtin
	bind_id(stmt, 3, 0, symbol_id);
	sqlite3_bind_text(stmt, 4, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int(stmt, 5, flags);

	return step_insert(coll->db, stmt, "a function stub");
}

/////////////////////////////////
// [Claude] 0.9.0 step 6.3 A builtin's row by name and prototype (NONE for none), NONE when not stored yet
long sql_find_builtin(struct collector *coll, const char *name, long prototype_id) {

	sqlite3_stmt *stmt = coll->sql.builtin_find;

	sqlite3_bind_text(stmt, 1, name, -1, SQLITE_TRANSIENT);
	if(prototype_id == NONE)
		sqlite3_bind_null(stmt, 2);
	else
		sqlite3_bind_int64(stmt, 2, prototype_id);

	return step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 A header static variable's shared declaration another TU stored: same location, type and name
long sql_find_shared_var_decl(struct collector *coll, long loc_id, long dtype_id, const char *identifier) {

	sqlite3_stmt *stmt = coll->sql.shared_var_decl_find;

	sqlite3_bind_int64(stmt, 1, loc_id);
	sqlite3_bind_int64(stmt, 2, dtype_id);
	sqlite3_bind_text(stmt, 3, identifier, -1, SQLITE_TRANSIENT);

	return step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 step 6.1 The shared declaration (no scope, no definition) of a header function stored per TU, by
// its location, prototype (NONE for none) and name; NONE when no TU stored one yet
long sql_find_shared_func_decl(struct collector *coll, long loc_id, long prototype_id, const char *name) {

	sqlite3_stmt *stmt = coll->sql.shared_func_decl_find;

	sqlite3_bind_int64(stmt, 1, loc_id);
	if(prototype_id == NONE)
		sqlite3_bind_null(stmt, 2);
	else
		sqlite3_bind_int64(stmt, 2, prototype_id);
	sqlite3_bind_text(stmt, 3, name, -1, SQLITE_TRANSIENT);

	return step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 The prototypes id of a function's derived type (root 26), NONE for another or no type
long sql_prototype_of(struct collector *coll, long dtype_id) {

	if(dtype_id <= 0)
		return NONE;

	sqlite3_bind_int64(coll->sql.proto_of_dtype, 1, dtype_id);

	return step_find(coll->sql.proto_of_dtype);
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
// [Claude] 0.9.0 A text parameter, NULL for a NULL string
static void bind_text_or_null(sqlite3_stmt *stmt, int col, const char *text) {

	if(text)
		sqlite3_bind_text(stmt, col, text, -1, SQLITE_TRANSIENT);
	else
		sqlite3_bind_null(stmt, col);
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
// A record, typedef or enum by content hash; kind is 'R', 'T' or 'E'
// [Claude] 0.9.0 step 6.2 not by location as well: name and content are the type
long sql_find_named(struct collector *coll, int kind, const void *hash, int hash_len) {

	struct sql_statements	*sql = &coll->sql;
	sqlite3_stmt		*stmt = kind == 'R' ? sql->record_find : kind == 'T' ? sql->typedef_find : sql->enum_find;

	sqlite3_bind_blob(stmt,  1, hash, hash_len, SQLITE_TRANSIENT);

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

/////////////////////////////////
// [Claude] 0.9.0 A type row's signature; kind is the table's, by root_types id (0 derived_types)
int sql_insert_type_signature(struct collector *coll, int kind, long type_id, int64_t signature) {

	sqlite3_stmt *stmt = coll->sql.sig_insert;

	sqlite3_bind_int(stmt,   1, kind);
	sqlite3_bind_int64(stmt, 2, type_id);
	sqlite3_bind_int64(stmt, 3, signature);

	return step_done(coll->db, stmt, "a type signature");
}

/////////////////////////////////
// [Claude] 0.9.0 A type row's signature, 0 when it has none
int64_t sql_type_signature(struct collector *coll, int kind, long type_id) {

	sqlite3_stmt	*stmt = coll->sql.sig_find;
	int64_t		signature = 0;

	sqlite3_bind_int(stmt,   1, kind);
	sqlite3_bind_int64(stmt, 2, type_id);
	if(sqlite3_step(stmt) == SQLITE_ROW)
		signature = sqlite3_column_int64(stmt, 0);
	sqlite3_reset(stmt);

	return signature;
}

/////////////////////////////////
// [Claude] 0.9.0 The TG the database holds, meta translation_group: recorded by the first run, and every later
// run must name the same TG. 0 when it does, 1 otherwise
int sql_meta_tg(struct collector *coll, const char *path) {

	sqlite3_stmt	*stmt;
	int		result = 1;

	if(sqlite3_prepare_v2(coll->db, "SELECT value FROM \"meta\" WHERE key = 'translation_group';", -1, &stmt, NULL) != SQLITE_OK) {
		fprintf(stderr, "sql_meta_tg() - %s\n", sqlite3_errmsg(coll->db));
		return 1;
	}

	if(sqlite3_step(stmt) == SQLITE_ROW) {
		const char *have = (const char *) sqlite3_column_text(stmt, 0);

		if(have && strcmp(have, path) == 0)
			result = 0;
		else
			fprintf(stderr, "sql_meta_tg() - the database holds TG '%s', not '%s'\n", have ? have : "(null)", path);
		sqlite3_finalize(stmt);

		return result;
	}
	sqlite3_finalize(stmt);

	if(sqlite3_prepare_v2(coll->db, "INSERT INTO \"meta\" (key, value) VALUES ('translation_group', ?);", -1, &stmt, NULL) != SQLITE_OK) {
		fprintf(stderr, "sql_meta_tg() - %s\n", sqlite3_errmsg(coll->db));
		return 1;
	}
	sqlite3_bind_text(stmt, 1, path, -1, SQLITE_TRANSIENT);
	result = (sqlite3_step(stmt) == SQLITE_DONE) ? 0 : 1;
	if(result)
		fprintf(stderr, "sql_meta_tg() - %s\n", sqlite3_errmsg(coll->db));
	sqlite3_finalize(stmt);

	return result;
}

/////////////////////////////////
// [Claude] 0.9.0 A translation_groups row, found or inserted: a TG of the build by v_filepath (cc_name NULL),
// a library from outside it by cc_name (v_filepath NULL). An existing row is kept as it is
long sql_tg_row(struct collector *coll, const char *type, const char *cc_name, const char *so_name, const char *v_filepath) {

	struct sql_statements	*sql = &coll->sql;
	long			id;

	bind_text_or_null(sql->tg_find, 1, v_filepath);
	bind_text_or_null(sql->tg_find, 2, cc_name);
	if((id = step_find(sql->tg_find)) != NONE)
		return id;

	sqlite3_bind_text(sql->tg_insert, 1, type, -1, SQLITE_TRANSIENT);
	bind_text_or_null(sql->tg_insert, 2, cc_name);
	bind_text_or_null(sql->tg_insert, 3, so_name);
	bind_text_or_null(sql->tg_insert, 4, v_filepath);

	return step_insert(coll->db, sql->tg_insert, "a translation group");
}

/////////////////////////////////
// [Claude] 0.9.0 Drop a TG's static and needed rows, before they are written again
int sql_clear_tg_links(struct collector *coll, long tg_id) {

	char text[160];

	snprintf(text, sizeof(text),
		"DELETE FROM \"tg_static\" WHERE tg_id = %ld; DELETE FROM \"tg_needed\" WHERE tg_id = %ld;", tg_id, tg_id);

	return sql_exec(coll->db, text) != SQLITE_OK;
}

/////////////////////////////////
// [Claude] 0.9.0 A static archive the TG links, at link position seq
int sql_insert_tg_static(struct collector *coll, long tg_id, int seq, long archive_id, int whole_archive) {

	sqlite3_stmt *stmt = coll->sql.tg_static_insert;

	sqlite3_bind_int64(stmt, 1, tg_id);
	sqlite3_bind_int(stmt,   2, seq);
	sqlite3_bind_int64(stmt, 3, archive_id);
	sqlite3_bind_int(stmt,   4, whole_archive);

	return step_done(coll->db, stmt, "a static archive of a TG");
}

/////////////////////////////////
// [Claude] 0.9.0 A shared library the TG needs (DT_NEEDED), at link position seq
int sql_insert_tg_needed(struct collector *coll, long tg_id, int seq, long needed_id) {

	sqlite3_stmt *stmt = coll->sql.tg_needed_insert;

	sqlite3_bind_int64(stmt, 1, tg_id);
	sqlite3_bind_int(stmt,   2, seq);
	sqlite3_bind_int64(stmt, 3, needed_id);

	return step_done(coll->db, stmt, "a needed library of a TG");
}

/////////////////////////////////
// [Claude] 0.9.0 A composition signature from types.db (db): the first 8 bytes of the SHA1, big-endian (sig_done,
// types.c), over distinct type signatures in ascending order, each as 8 bytes big-endian; those of one TG
// (tg_id), or of the whole build (tg_id NONE). 0 on success, the signature in *sig
static int composition_signature(sqlite3 *db, long tg_id, int64_t *sig) {

	sqlite3_stmt	*stmt;
	GChecksum	*ck = g_checksum_new(G_CHECKSUM_SHA1);
	int		result;

	if(prepare(db, &stmt, (tg_id == NONE)
		? "SELECT DISTINCT signature FROM \"type_index\" ORDER BY signature;"
		: "SELECT DISTINCT signature FROM \"type_index\" WHERE tg_id = ? ORDER BY signature;") != SQLITE_OK) {
		g_checksum_free(ck);
		return 1;
	}
	if(tg_id != NONE)
		sqlite3_bind_int64(stmt, 1, tg_id);

	while((result = sqlite3_step(stmt)) == SQLITE_ROW) {
		uint64_t	v = (uint64_t) sqlite3_column_int64(stmt, 0);
		guint8		bytes[8];

		for(int i = 0; i < 8; i++)
			bytes[i] = (guint8) (v >> (56 - 8 * i));
		g_checksum_update(ck, bytes, sizeof(bytes));
	}
	sqlite3_finalize(stmt);

	if(result != SQLITE_DONE) {
		fprintf(stderr, "sql_typespace_store() - cannot read the type index: %s\n", sqlite3_errmsg(db));
		g_checksum_free(ck);
		return 1;
	}
	*sig = sig_done(ck);

	return 0;
}

/////////////////////////////////
// [Claude] 0.9.0 A composition signature written to types.db (db): the TG's (build_tgs, tg_id) or the
// typespace's (tg_id NONE). 0 on success
static int store_signature(sqlite3 *db, long tg_id) {

	sqlite3_stmt	*stmt;
	int64_t		sig;
	int		result;

	if(composition_signature(db, tg_id, &sig))
		return 1;

	if(prepare(db, &stmt, (tg_id == NONE)
		? "UPDATE \"typespace\" SET signature = ?;"
		: "UPDATE \"build_tgs\" SET signature = ? WHERE id = ?;") != SQLITE_OK)
		return 1;
	sqlite3_bind_int64(stmt, 1, sig);
	if(tg_id != NONE)
		sqlite3_bind_int64(stmt, 2, tg_id);
	result = sqlite3_step(stmt);
	sqlite3_finalize(stmt);

	if(result != SQLITE_DONE) {
		fprintf(stderr, "sql_typespace_store() - cannot write a composition signature: %s\n", sqlite3_errmsg(db));
		return 1;
	}

	return 0;
}

/////////////////////////////////
// [Claude] 0.9.0 The body of sql_typespace_store(), inside its transaction; the TG database is attached as tg.
// 0 on success
static int typespace_fill(sqlite3 *db, struct tg_spec *tg) {

	sqlite3_stmt	*stmt;
	GHashTableIter	iter;
	gpointer	target;
	long		tg_id;
	int		result, complete = 1;
	char		text[256];

	// The build: recorded by the first TG indexed, every later TG must be of the same build
	if(prepare(db, &stmt, "SELECT base FROM \"typespace\";") != SQLITE_OK)
		return 1;
	if(sqlite3_step(stmt) == SQLITE_ROW) {
		const char *have = (const char *) sqlite3_column_text(stmt, 0);

		result = (have == NULL || strcmp(have, tg->base) != 0);
		if(result)
			fprintf(stderr, "sql_typespace_store() - types.db holds the build at '%s', not '%s'\n",
				have ? have : "(null)", tg->base);
		sqlite3_finalize(stmt);
		if(result)
			return 1;
	}
	else {
		sqlite3_finalize(stmt);
		if(prepare(db, &stmt, "INSERT INTO \"typespace\" (base, signature) VALUES (?, NULL);") != SQLITE_OK)
			return 1;
		sqlite3_bind_text(stmt, 1, tg->base, -1, SQLITE_TRANSIENT);
		result = sqlite3_step(stmt);
		sqlite3_finalize(stmt);
		if(result != SQLITE_DONE) {
			fprintf(stderr, "sql_typespace_store() - cannot record the build: %s\n", sqlite3_errmsg(db));
			return 1;
		}
	}

	// The TG's id, its row added the first time
	if(prepare(db, &stmt, "INSERT OR IGNORE INTO \"build_tgs\" (v_filepath) VALUES (?);") != SQLITE_OK)
		return 1;
	sqlite3_bind_text(stmt, 1, tg->path, -1, SQLITE_TRANSIENT);
	result = sqlite3_step(stmt);
	sqlite3_finalize(stmt);
	if(result != SQLITE_DONE) {
		fprintf(stderr, "sql_typespace_store() - cannot add TG '%s': %s\n", tg->path, sqlite3_errmsg(db));
		return 1;
	}
	if(prepare(db, &stmt, "SELECT id FROM \"build_tgs\" WHERE v_filepath = ?;") != SQLITE_OK)
		return 1;
	sqlite3_bind_text(stmt, 1, tg->path, -1, SQLITE_TRANSIENT);
	tg_id = step_find(stmt);
	sqlite3_finalize(stmt);
	if(tg_id == NONE)
		return 1;

	// The TG's rows, replaced, and its composition signature; the typespace has changed, so its signature no
	// longer holds
	snprintf(text, sizeof(text),
		"DELETE FROM \"type_index\" WHERE tg_id = %ld;"
		"INSERT INTO \"type_index\" (signature, tg_id, kind, type_id)"
		" SELECT signature, %ld, kind, type_id FROM tg.\"type_signatures\";"
		"UPDATE \"typespace\" SET signature = NULL;", tg_id, tg_id);
	if(sql_exec(db, text) != SQLITE_OK || store_signature(db, tg_id))
		return 1;

	// Complete when every TG of the list (its T lines) is indexed
	if(prepare(db, &stmt, "SELECT 1 FROM \"build_tgs\" WHERE v_filepath = ?;") != SQLITE_OK)
		return 1;
	g_hash_table_iter_init(&iter, tg->targets);
	while(complete && g_hash_table_iter_next(&iter, &target, NULL)) {
		sqlite3_bind_text(stmt, 1, (const char *) target, -1, SQLITE_TRANSIENT);
		complete = (step_find(stmt) != NONE);
	}
	sqlite3_finalize(stmt);

	return complete ? store_signature(db, NONE) : 0;
}

/////////////////////////////////
// [Claude] 0.9.0 Index a TG in its build's types.db (db, open; tg_db the TG database file, closed by now): the TG's
// rows replaced by its type_signatures and the typespace signature cleared, then computed when every TG of the
// list is indexed. One transaction; other TG runs of the build may hold types.db, so it waits for them.
// 0 on success, 1 otherwise
int sql_typespace_store(sqlite3 *db, const char *tg_db, struct tg_spec *tg) {

	sqlite3_stmt	*stmt;
	int		result;

	sqlite3_busy_timeout(db, 600000);

	// outside the transaction, as ATTACH must be
	if(prepare(db, &stmt, "ATTACH DATABASE ? AS tg;") != SQLITE_OK)
		return 1;
	sqlite3_bind_text(stmt, 1, tg_db, -1, SQLITE_TRANSIENT);
	result = sqlite3_step(stmt);
	sqlite3_finalize(stmt);
	if(result != SQLITE_DONE) {
		fprintf(stderr, "sql_typespace_store() - cannot attach '%s': %s\n", tg_db, sqlite3_errmsg(db));
		return 1;
	}

	if(sql_exec(db, "BEGIN IMMEDIATE;") != SQLITE_OK)
		result = 1;
	else if((result = typespace_fill(db, tg)) == 0)
		result = (sql_exec(db, "COMMIT;") != SQLITE_OK);
	else
		sql_exec(db, "ROLLBACK;");

	sql_exec(db, "DETACH DATABASE tg;");

	return result;
}
