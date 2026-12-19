// [Claude] 0.9.0 5d db_write.c (5e: was db_write.c): what the collector writes to a TG database, and the lookups it makes while writing
// (to find a row before adding it): the prepared statement set (struct db_statements), files, TUs, trees,
// entities, types and type signatures, TG rows; the build's types.db index (db_store_typespace); removing a TU
// (db_delete_tu) and the rows it left (db_collect_garbage). Was db/sql.c with db.c, db_schema.c and db_read.c

#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sqlite3.h>
#include<glib.h>

#include "collector.h"

/////////////////////////////////
// The collector's statement set (struct db_statements) on a TG database; SQLITE_OK when every statement prepared
int db_prepare(sqlite3 *db, struct db_statements *sql) {

	int result = SQLITE_OK;

	result |= db_prepare_statement(db, &sql->file_find,
		"SELECT id FROM \"files\" WHERE name = ?;");
	result |= db_prepare_statement(db, &sql->file_insert,
		"INSERT INTO \"files\" (e_origin_id, name) VALUES (?,?);");
	result |= db_prepare_statement(db, &sql->file_set_hash,
		"UPDATE \"files\" SET hash = ?1, version = version + 1 WHERE id = ?2 AND (hash IS NULL OR hash != ?1);");
	result |= db_prepare_statement(db, &sql->file_version,
		"SELECT version FROM \"files\" WHERE id = ?;");
	result |= db_prepare_statement(db, &sql->tu_find,
		"SELECT id, args_hash FROM \"translation_units\" WHERE file_id = ?;");
	result |= db_prepare_statement(db, &sql->tu_insert,
		"INSERT INTO \"translation_units\" (file_id, args_hash, translation_group_id, archive_id) VALUES (?,?,?,?);");	// [Claude] 0.9.0 TG
	result |= db_prepare_statement(db, &sql->tu_files_find,
		"SELECT f.id, f.name, f.hash, f.version, t.version FROM \"tu_files\" t JOIN \"files\" f ON f.id = t.file_id "
		"WHERE t.tu_id = ?;");
	result |= db_prepare_statement(db, &sql->tu_file_insert,
		"INSERT OR REPLACE INTO \"tu_files\" (tu_id, file_id, version) VALUES (?,?,?);");
	result |= db_prepare_statement(db, &sql->node_insert,
		"INSERT INTO \"trees\" (id, e_node_kind, op_a, op_b, op_c, bound_right, depth, dtype_id) "
		"VALUES (?,?,?,?,?,?,?,?);");		// [Claude] 0.9.0 no location columns
	// [Claude] 0.9.0 step 6.2 literals, one row per distinct value: numeric, string, raw
	result |= db_prepare_statement(db, &sql->lit_find, "SELECT id FROM \"raw_literals\" WHERE value = ?;");
	result |= db_prepare_statement(db, &sql->lit_insert, "INSERT INTO \"raw_literals\" (value) VALUES (?);");
	// [Claude] 0.9.0 step 6.3 references
	result |= db_prepare_statement(db, &sql->builtin_find,
		"SELECT id FROM \"functions\" WHERE flags & 4 AND name = ? AND prototype_id IS ? LIMIT 1;");
	result |= db_prepare_statement(db, &sql->named_of_dtype,
		"SELECT p_definition_id FROM \"derived_types\" WHERE id = ? AND root_type_id IN (?, ?) AND p_definition_id != 0 "
		"AND length(type_chain) = 0;");
	result |= db_prepare_statement(db, &sql->enum_const_find,
		"SELECT id FROM \"enum_constants\" WHERE enum_id = ? AND identifier = ?;");
	result |= db_prepare_statement(db, &sql->ref_set, "UPDATE \"trees\" SET op_a = ? WHERE id = ?;");
	result |= db_prepare_statement(db, &sql->initializer_set, "UPDATE \"variables\" SET initializer_id = ? WHERE id = ?;");	// [Claude] 8
	result |= db_prepare_statement(db, &sql->member_set, "UPDATE \"trees\" SET op_b = ?, op_c = ? WHERE id = ?;");
	// [Claude] 0.9.0 Redwood's functions; tu_id, scope_id NULL in entity space
	result |= db_prepare_statement(db, &sql->function_insert,
		"INSERT INTO \"functions\" (tu_id, prototype_id, name, scope_id, flags, tree_id) VALUES (?,?,?,?,?,?);");
	result |= db_prepare_statement(db, &sql->block_insert,
		"INSERT INTO \"basic_blocks\" (function_id, e_block_kind, branch_depth, loop_depth, first_node_id, last_node_id) "
		"VALUES (?,?,?,?,?,?);");
	result |= db_prepare_statement(db, &sql->edge_insert,
		"INSERT OR IGNORE INTO \"cfg_edges\" (function_id, flags, origin_id, dest_id) VALUES (?,?,?,?);");
	result |= db_prepare_statement(db, &sql->unreachable_insert,					// [Claude] 0.9.0 6
		"INSERT INTO \"unreachable_blocks\" (block_id) VALUES (?);");
	// [Claude] 0.9.0 entities
	result |= db_prepare_statement(db, &sql->body_find,
		"SELECT function_id FROM \"function_bodies\" WHERE hash = ?;");
	result |= db_prepare_statement(db, &sql->body_insert,
		"INSERT INTO \"function_bodies\" (hash, function_id) VALUES (?,?);");
	result |= db_prepare_statement(db, &sql->param_insert,
		"INSERT INTO \"func_params\" (func_id, param_idx, dtype_id, identifier) VALUES (?,?,?,?);");
	result |= db_prepare_statement(db, &sql->scope_find,
		"SELECT id FROM \"scopes\" WHERE parent_id IS ?1 AND e_scope_type = ?2 AND bind_id IS ?3;");
	result |= db_prepare_statement(db, &sql->scope_insert,
		"INSERT INTO \"scopes\" (parent_id, e_scope_type, bind_id) VALUES (?,?,?);");
	result |= db_prepare_statement(db, &sql->proto_of_dtype,
		"SELECT p_definition_id FROM \"derived_types\" WHERE id = ? AND root_type_id = 26;");
	// [Claude] 0.9.0 stage 2
	result |= db_prepare_statement(db, &sql->loc_find,
		"SELECT id FROM \"source_locations\" WHERE file_id = ? AND line = ? AND col = ?;");
	result |= db_prepare_statement(db, &sql->loc_insert,
		"INSERT INTO \"source_locations\" (file_id, line, col) VALUES (?,?,?);");
	result |= db_prepare_statement(db, &sql->decl_insert,
		"INSERT INTO \"declarations\" (e_decl_kind, definition_id, scope_id, src_loc_id, src_range_end) VALUES (?,?,?,?,?);");
	result |= db_prepare_statement(db, &sql->decl_set_definition,
		"UPDATE \"declarations\" SET definition_id = ? WHERE id = ?;");
	result |= db_prepare_statement(db, &sql->function_set_declaration,
		"UPDATE \"functions\" SET declaration_id = ? WHERE id = ?;");
	result |= db_prepare_statement(db, &sql->var_insert,
		"INSERT INTO \"variables\" (declaration_id, dtype_id, scope_id, identifier, bind_id, e_store_class, initializer_id) "
		"VALUES (?,?,?,?,?,?,?);");		// [Claude] 0.9.0 step 6.2 initializer_id
	// [Claude] 0.9.0 stage 3 symbols and stubs; a stub is found by its symbol, its declaration's location and its type
	result |= db_prepare_statement(db, &sql->sym_find,
		"SELECT id FROM \"symbols\" WHERE name = ? AND version = '' AND scope_id = ?;");
	result |= db_prepare_statement(db, &sql->sym_insert,
		"INSERT INTO \"symbols\" (name, scope_id, p_entity_id, e_type_id, e_bind_id, e_visibility_id) VALUES (?,?,?,?,?,?);");
	result |= db_prepare_statement(db, &sql->function_set_symbol,
		"UPDATE \"functions\" SET symbol_id = ? WHERE id = ?;");
	result |= db_prepare_statement(db, &sql->variable_set_symbol,
		"UPDATE \"variables\" SET symbol_id = ? WHERE id = ?;");
	result |= db_prepare_statement(db, &sql->stub_function_find,
		"SELECT f.id FROM \"functions\" f JOIN \"declarations\" d ON d.id = f.declaration_id "
		"WHERE f.tree_id IS NULL AND f.scope_id IS NULL AND f.symbol_id = ?1 AND d.src_loc_id = ?2 AND f.prototype_id IS ?3;");
	result |= db_prepare_statement(db, &sql->stub_function_insert,
		"INSERT INTO \"functions\" (prototype_id, declaration_id, symbol_id, name, flags) VALUES (?,?,?,?,?);");
	result |= db_prepare_statement(db, &sql->stub_variable_find,
		"SELECT v.id FROM \"variables\" v JOIN \"declarations\" d ON d.id = v.declaration_id "
		"WHERE v.scope_id IS NULL AND v.symbol_id = ?1 AND d.src_loc_id = ?2 AND v.dtype_id = ?3;");
	// a header static variable's declaration, shared by the TUs that use it: same location, type and name
	result |= db_prepare_statement(db, &sql->shared_var_decl_find,
		"SELECT d.id FROM \"declarations\" d JOIN \"variables\" v ON v.declaration_id = d.id "
		"WHERE d.e_decl_kind = 8 AND d.scope_id IS NULL AND d.src_loc_id = ? AND v.dtype_id = ? AND v.identifier = ? LIMIT 1;");
	// [Claude] 0.9.0 step 6.1 the shared declaration of a header function stored per TU: no scope, no definition
	result |= db_prepare_statement(db, &sql->shared_func_decl_find,
		"SELECT d.id FROM \"declarations\" d JOIN \"functions\" f ON f.declaration_id = d.id "
		"WHERE d.e_decl_kind = 6 AND d.scope_id IS NULL AND d.definition_id IS NULL AND d.src_loc_id = ? "
		"AND f.prototype_id IS ? AND f.name = ? LIMIT 1;");


	// [Claude] 0.9.0 types
	result |= db_prepare_statement(db, &sql->type_dv_find,
		"SELECT id FROM \"type_derivatives\" WHERE qualifier_flags = ? AND size_array = ?;");
	result |= db_prepare_statement(db, &sql->type_dv_insert,
		"INSERT INTO \"type_derivatives\" (qualifier_flags, size_array) VALUES (?,?);");
	result |= db_prepare_statement(db, &sql->dtype_find,
		"SELECT id FROM \"derived_types\" WHERE root_type_id = ? AND p_definition_id = ? AND qualifier_flags = ? "
		"AND type_chain = ?;");
	result |= db_prepare_statement(db, &sql->dtype_insert,
		"INSERT INTO \"derived_types\" (root_type_id, p_definition_id, qualifier_flags, type_chain, resolved_dtype_id) "
		"VALUES (?,?,?,?,?);");
	result |= db_prepare_statement(db, &sql->dtype_set_resolved,
		"UPDATE \"derived_types\" SET resolved_dtype_id = id WHERE id = ?;");
	result |= db_prepare_statement(db, &sql->proto_find,
		"SELECT id FROM \"prototypes\" WHERE dtype_list = ? AND is_variadic = ?;");
	result |= db_prepare_statement(db, &sql->proto_insert,
		"INSERT INTO \"prototypes\" (dtype_list, is_variadic) VALUES (?,?);");
	result |= db_prepare_statement(db, &sql->proto_param_insert,
		"INSERT INTO \"proto_params\" (proto_id, param_idx, dtype_id) VALUES (?,?,?);");
	result |= db_prepare_statement(db, &sql->record_find,
		"SELECT id FROM \"records\" WHERE hash = ?;");
	result |= db_prepare_statement(db, &sql->record_insert,
		"INSERT INTO \"records\" (tag, file_id, line, col, hash, flags, sizeof) VALUES (?,?,?,?,?,?,?);");
	result |= db_prepare_statement(db, &sql->field_insert,
		"INSERT INTO \"fields\" (record_id, field_idx, identifier, flags, byte_offset, bit_offset, bit_width, dtype_id) "
		"VALUES (?,?,?,?,?,?,?,?);");
	result |= db_prepare_statement(db, &sql->typedef_find,
		"SELECT id FROM \"typedefs\" WHERE hash = ?;");
	result |= db_prepare_statement(db, &sql->typedef_insert,
		"INSERT INTO \"typedefs\" (name, file_id, line, col, hash, typedef_chain, canonical_dtype_id) "
		"VALUES (?,?,?,?,?,x'',0);");
	result |= db_prepare_statement(db, &sql->typedef_set,
		"UPDATE \"typedefs\" SET typedef_chain = ?, canonical_dtype_id = ? WHERE id = ?;");
	result |= db_prepare_statement(db, &sql->enum_find,
		"SELECT id FROM \"enumerations\" WHERE hash = ?;");
	result |= db_prepare_statement(db, &sql->enum_insert,
		"INSERT INTO \"enumerations\" (tag, file_id, line, col, hash, base_type_id) VALUES (?,?,?,?,?,?);");
	result |= db_prepare_statement(db, &sql->enum_const_insert,
		"INSERT INTO \"enum_constants\" (enum_id, identifier, value) VALUES (?,?,?);");
	result |= db_prepare_statement(db, &sql->tu_type_insert,
		"INSERT OR IGNORE INTO \"tu_types\" (tu_id, kind, type_id) VALUES (?,?,?);");
	// [Claude] 0.9.0 type signatures
	result |= db_prepare_statement(db, &sql->sig_insert,
		"INSERT OR REPLACE INTO \"type_signatures\" (kind, type_id, signature) VALUES (?,?,?);");
	result |= db_prepare_statement(db, &sql->sig_find,
		"SELECT signature FROM \"type_signatures\" WHERE kind = ? AND type_id = ?;");

	// [Claude] 0.9.0 translation groups; a TG of the build is found by v_filepath, one from outside it by cc_name
	result |= db_prepare_statement(db, &sql->tg_find,
		"SELECT id FROM \"translation_groups\" WHERE v_filepath IS ?1 AND cc_name IS ?2;");
	result |= db_prepare_statement(db, &sql->tg_insert,
		"INSERT INTO \"translation_groups\" (e_tg_type, cc_name, so_name, v_filepath) VALUES (?,?,?,?);");
	result |= db_prepare_statement(db, &sql->tg_static_insert,
		"INSERT INTO \"tg_static\" (tg_id, seq, archive_id, whole_archive) VALUES (?,?,?,?);");
	result |= db_prepare_statement(db, &sql->tg_needed_insert,
		"INSERT INTO \"tg_needed\" (tg_id, seq, needed_id) VALUES (?,?,?);");

	return result;
}

/////////////////////////////////
// Finalize every statement of the set
void db_finalize(struct db_statements *sql) {

	sqlite3_stmt **stmts = (sqlite3_stmt **) sql;

	for(size_t i = 0; i < sizeof(*sql) / sizeof(sqlite3_stmt *); i++)
		sqlite3_finalize(stmts[i]);

	return;
}

/////////////////////////////////
// [Claude] 0.9.0 5d from files.c (db_resolve_file_id): a file's row id, NONE when it has none
long db_lookup_file(struct collector *coll, const char *path) {

	struct db_statements	*sql = &coll->sql;
	long			id = NONE;

	sqlite3_bind_text(sql->file_find, 1, path, -1, SQLITE_TRANSIENT);
	if(sqlite3_step(sql->file_find) == SQLITE_ROW)
		id = sqlite3_column_int64(sql->file_find, 0);

	sqlite3_reset(sql->file_find);

	return id;
}

/////////////////////////////////
// [Claude] 0.9.0 5d from files.c (db_resolve_file_id): a file's new row (origin: enum file_origin); its id, NONE when
// it cannot be added
long db_insert_file(struct collector *coll, int origin, const char *path) {

	struct db_statements	*sql = &coll->sql;
	long			id = NONE;

	sqlite3_bind_int(sql->file_insert, 1, origin);
	sqlite3_bind_text(sql->file_insert, 2, path, -1, SQLITE_TRANSIENT);
	if(sqlite3_step(sql->file_insert) != SQLITE_DONE)
		fprintf(stderr, "db_insert_file() - cannot add file '%s': %s\n", path, sqlite3_errmsg(coll->db));
	else
		id = sqlite3_last_insert_rowid(coll->db);

	sqlite3_reset(sql->file_insert);

	return id;
}

/////////////////////////////////
// [Claude] 0.9.0 5d from files.c (visit_inclusion): a file's current hash; a hash it did not have before gives the
// file a new version
void db_set_file_hash(struct collector *coll, long file_id, const void *hash, int len) {

	struct db_statements *sql = &coll->sql;

	sqlite3_bind_blob(sql->file_set_hash, 1, hash, len, SQLITE_TRANSIENT);
	sqlite3_bind_int64(sql->file_set_hash, 2, file_id);
	sqlite3_step(sql->file_set_hash);
	sqlite3_reset(sql->file_set_hash);
}

/////////////////////////////////
// [Claude] 0.9.0 5d from files.c (visit_inclusion): a file's version, 0 when it has no row
long db_lookup_file_version(struct collector *coll, long file_id) {

	struct db_statements	*sql = &coll->sql;
	long			version = 0;

	sqlite3_bind_int64(sql->file_version, 1, file_id);
	if(sqlite3_step(sql->file_version) == SQLITE_ROW)
		version = sqlite3_column_int64(sql->file_version, 0);

	sqlite3_reset(sql->file_version);

	return version;
}

/////////////////////////////////
// [Claude] 0.9.0 5d from files.c (visit_inclusion): a file the TU reads, at the version it read (path for the error
// message); 0 on success
int db_insert_tu_file(struct collector *coll, long tu_id, long file_id, long version, const char *path) {

	struct db_statements	*sql = &coll->sql;
	int			failed = 0;

	sqlite3_bind_int64(sql->tu_file_insert, 1, tu_id);
	sqlite3_bind_int64(sql->tu_file_insert, 2, file_id);
	sqlite3_bind_int64(sql->tu_file_insert, 3, version);
	if(sqlite3_step(sql->tu_file_insert) != SQLITE_DONE) {
		fprintf(stderr, "db_insert_tu_file() - cannot add '%s' to the TU: %s\n", path, sqlite3_errmsg(coll->db));
		failed = 1;
	}
	sqlite3_reset(sql->tu_file_insert);

	return failed;
}

/////////////////////////////////
// First free trees.id: nested set ids run across the whole database
long db_get_next_node_id(sqlite3 *db) {

	sqlite3_stmt	*stmt;
	long		next = 1;

	if(db_prepare_statement(db, &stmt, "SELECT COALESCE(MAX(bound_right), 0) + 1 FROM \"trees\";") != SQLITE_OK)
		return next;

	if(sqlite3_step(stmt) == SQLITE_ROW)
		next = sqlite3_column_int64(stmt, 0);

	sqlite3_finalize(stmt);

	return next;
}

/////////////////////////////////
// [Claude] 0.9.0 5d from db_tu_is_current (now tu_is_current, files.c): the TU collected from a source file (file_id),
// NONE when there is none; *args_hash its arguments' hash, a new GBytes, NULL when it has none
long db_lookup_tu(struct collector *coll, long file_id, GBytes **args_hash) {

	struct db_statements	*sql = &coll->sql;
	long			tu_id = NONE;

	*args_hash = NULL;
	sqlite3_bind_int64(sql->tu_find, 1, file_id);
	if(sqlite3_step(sql->tu_find) == SQLITE_ROW) {
		const void	*hash = sqlite3_column_blob(sql->tu_find, 1);
		int		len = sqlite3_column_bytes(sql->tu_find, 1);

		tu_id = sqlite3_column_int64(sql->tu_find, 0);
		if(hash)
			*args_hash = g_bytes_new(hash, len);

	}
	sqlite3_reset(sql->tu_find);

	return tu_id;
}

/////////////////////////////////
// [Claude] 0.9.0 5d from db_tu_is_current: each file a TU read, handed to visit as a struct tu_file (valid during the
// call) until visit returns 0
void db_visit_tu_files(struct collector *coll, long tu_id, int (*visit)(struct tu_file *, void *), void *data) {

	struct db_statements	*sql = &coll->sql;
	int			more = 1;

	sqlite3_bind_int64(sql->tu_files_find, 1, tu_id);
	while(more && sqlite3_step(sql->tu_files_find) == SQLITE_ROW) {
		struct tu_file file = {
			.file_id	= sqlite3_column_int64(sql->tu_files_find, 0),
			.name		= (const char *) sqlite3_column_text(sql->tu_files_find, 1),
			.hash		= sqlite3_column_blob(sql->tu_files_find, 2),
			.hash_len	= sqlite3_column_bytes(sql->tu_files_find, 2),
			.version	= sqlite3_column_int64(sql->tu_files_find, 3),
			.seen		= sqlite3_column_int64(sql->tu_files_find, 4)
		};

		more = visit(&file, data);
	}
	sqlite3_reset(sql->tu_files_find);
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
// which do
int db_delete_tu(sqlite3 *db, long tu_id) {

	sqlite3_stmt	*dead = NULL, *drop_tree = NULL;
	GArray		*gone  = g_array_new(FALSE, FALSE, sizeof(struct dead_function));
	char		*text;
	int		result;

	result = db_prepare_statement(db, &dead,
		"SELECT f.tree_id, t.bound_right FROM \"functions\" f JOIN \"trees\" t ON t.id = f.tree_id WHERE f.tu_id = ?;");
	result |= db_prepare_statement(db, &drop_tree,
		"DELETE FROM \"trees\" WHERE id BETWEEN ? AND ?;");

	// read the trees first, then drop them: the query reads the rows being deleted
	if(result == SQLITE_OK) {
		sqlite3_bind_int64(dead, 1, tu_id);
		while(sqlite3_step(dead) == SQLITE_ROW) {
			struct dead_function dead_fn = {
				.tree_id	= sqlite3_column_int64(dead, 0),
				.bound_right	= sqlite3_column_int64(dead, 1)
			};
			g_array_append_val(gone, dead_fn);
		}

		for(unsigned int i = 0; i < gone->len && result == SQLITE_OK; i++) {
			struct dead_function *dead_fn = &g_array_index(gone, struct dead_function, i);

			sqlite3_bind_int64(drop_tree, 1, dead_fn->tree_id);
			sqlite3_bind_int64(drop_tree, 2, dead_fn->bound_right);
			result = db_step_done(db, drop_tree, "removal of a tree") ? 1 : SQLITE_OK;
		}
	}

	sqlite3_finalize(dead);
	sqlite3_finalize(drop_tree);
	g_array_free(gone, TRUE);

	if(result != SQLITE_OK) {
		fprintf(stderr, "db_delete_tu() - cannot remove TU %ld: %s\n", tu_id, sqlite3_errmsg(db));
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
		// [Claude] 0.9.0 step 4b the initializers of the TU's variables (a file-scope one's is a tree of its own,
		// a local's lies in its function's tree, removed below either way)
		"DELETE FROM \"trees\" WHERE id IN (SELECT n.id FROM \"variables\" v JOIN \"trees\" r ON r.id = v.initializer_id "
		"JOIN \"trees\" n ON n.id BETWEEN r.id AND r.bound_right WHERE v.scope_id IN (SELECT id FROM \"dead_scopes\"));"
		"DELETE FROM \"declarations\" WHERE scope_id IN (SELECT id FROM \"dead_scopes\");"
		"DELETE FROM \"symbols\" WHERE scope_id IN (SELECT id FROM \"dead_scopes\");"		// [Claude] 0.9.0 stage 3
		"DELETE FROM \"variables\" WHERE scope_id IN (SELECT id FROM \"dead_scopes\");"
		"DELETE FROM \"scopes\" WHERE id IN (SELECT id FROM \"dead_scopes\");",
		tu_id);
	result = db_exec(db, text);
	g_free(text);
	if(result != SQLITE_OK)
		return result;

	text = g_strdup_printf(
		"DELETE FROM \"tu_types\" WHERE tu_id = %ld;"							// [Claude] 0.9.0
		"DELETE FROM \"cfg_edges\" WHERE function_id IN (SELECT id FROM \"functions\" WHERE tu_id = %ld);"
		"DELETE FROM \"unreachable_blocks\" WHERE block_id IN (SELECT b.id FROM \"basic_blocks\" b"		// [Claude] 0.9.0 6
		"  JOIN \"functions\" f ON f.id = b.function_id WHERE f.tu_id = %ld);"
		"DELETE FROM \"basic_blocks\" WHERE function_id IN (SELECT id FROM \"functions\" WHERE tu_id = %ld);"
		"DELETE FROM \"func_params\" WHERE func_id IN (SELECT id FROM \"functions\" WHERE tu_id = %ld);"	// [Claude] 0.9.0
		"DELETE FROM \"functions\" WHERE tu_id = %ld;"
		"DELETE FROM \"scopes\" WHERE e_scope_type = 3 AND bind_id = %ld;"				// [Claude] 0.9.0
		"DELETE FROM \"tu_files\" WHERE tu_id = %ld;"
		"DELETE FROM \"translation_units\" WHERE id = %ld;",
		tu_id, tu_id, tu_id, tu_id, tu_id, tu_id, tu_id, tu_id, tu_id);		// [Claude] 0.9.0 6 one more: unreachable_blocks
	// [Claude] 0.9.0 skipped ranges, macro uses and the unused-macro collection are in holding (holding/db/sql_macros.c)

	result = db_exec(db, text);
	g_free(text);

	return result;
}



/////////////////////////////////
long db_insert_tu(struct collector *coll, long file_id, GBytes *args_hash) {

	struct db_statements	*sql = &coll->sql;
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

	db_bind_id(sql->tu_insert, 4, 0, coll->tu_archive_id);		// [Claude] 0.9.0 step 8 NONE: the TG's own
	if(sqlite3_step(sql->tu_insert) == SQLITE_DONE)
		id = sqlite3_last_insert_rowid(coll->db);
	else
		fprintf(stderr, "db_insert_tu() - %s\n", sqlite3_errmsg(coll->db));

	sqlite3_reset(sql->tu_insert);

	return id;
}

/////////////////////////////////
// A collected function: its nodes, the function row, blocks and edges
// [Claude] 0.9.0 Redwood's row: tu_id and scope_id NONE in entity space (stored as NULL), flags FN_*, prototype_id
// NONE when the type is unsupported. Returns the function id, NONE when the row cannot be added or there is no tree
// [Claude] 0.9.0 step 8 A tree's nodes, ids from coll->next_node_id on (its base, the root's id); the number of rows
// not added. Functions' trees and file-scope initializers' branches both
int db_insert_nodes(struct collector *coll, struct function_data *fd) {

	struct db_statements	*sql = &coll->sql;
	sqlite3			*db = coll->db;
	long			base = coll->next_node_id;
	int			errors = 0;

	for(unsigned int i = 0; i < fd->nodes->len; i++) {
		struct node *node = &g_array_index(fd->nodes, struct node, i);

		sqlite3_bind_int64(sql->node_insert, 1, base + i);
		sqlite3_bind_int(sql->node_insert, 2, node->kind);
		// [Claude] 0.9.0 step 6.2 an operand that is a row is stored as it is, a node index becomes its id; 8d a
		// literal's value is stored as it is, whatever it is
		for(int slot = 0; slot < 3; slot++) {
			if(node->raw & OP_VALUE(slot))
				sqlite3_bind_int64(sql->node_insert, 3 + slot, node->op[slot]);
			else
				db_bind_id(sql->node_insert, 3 + slot, (node->raw & (1 << slot)) ? 0 : base, node->op[slot]);

		}
		sqlite3_bind_int64(sql->node_insert, 6, base + node->bound_right);
		sqlite3_bind_int(sql->node_insert, 7, node->depth);
		db_bind_id(sql->node_insert, 8, 0, node->dtype);		// [Claude] 0.9.0 step 6.2
		errors += db_step_done(db, sql->node_insert, "a node");
	}
	coll->next_node_id = base + fd->nodes->len;

	return errors;
}

/////////////////////////////////
long db_insert_function(struct collector *coll, struct function_data *fd, long scope_id, long tu_id, int flags,
	long prototype_id) {

	struct db_statements	*sql = &coll->sql;
	sqlite3			*db = coll->db;
	long			base = coll->next_node_id;
	int			errors = 0;

	if(fd->nodes->len == 0)
		return NONE;

	errors += db_insert_nodes(coll, fd);		// [Claude] 0.9.0 step 8

	// [Claude] 0.9.0
	db_bind_id(sql->function_insert, 1, 0, tu_id);
	db_bind_id(sql->function_insert, 2, 0, prototype_id);
	sqlite3_bind_text(sql->function_insert, 3, fd->name, -1, SQLITE_TRANSIENT);
	db_bind_id(sql->function_insert, 4, 0, scope_id);
	sqlite3_bind_int(sql->function_insert, 5, flags);
	sqlite3_bind_int64(sql->function_insert, 6, base);
	if(db_step_done(db, sql->function_insert, "the function"))
		return NONE;

	long function_id = sqlite3_last_insert_rowid(db);


	// Block ids come from the database, in block order
	long block_ids[fd->blocks->len + 1];
	for(unsigned int i = 0; i < fd->blocks->len; i++) {
		struct block *block = &g_array_index(fd->blocks, struct block, i);
		sqlite3_stmt *stmt = sql->block_insert;

		sqlite3_bind_int64(stmt, 1, function_id);
		sqlite3_bind_int(stmt, 2, block->kind);
		sqlite3_bind_int(stmt, 3, block->branch_depth);
		sqlite3_bind_int(stmt, 4, block->loop_depth);
		db_bind_id(stmt, 5, base, block->first_node);
		db_bind_id(stmt, 6, base, block->last_node);
		errors += db_step_done(db, stmt, "a block");
		block_ids[i] = sqlite3_last_insert_rowid(db);

		// [Claude] 0.9.0 6 listed when no path from the entry block reaches it
		if(block->unreachable) {
			sqlite3_bind_int64(sql->unreachable_insert, 1, block_ids[i]);
			errors += db_step_done(db, sql->unreachable_insert, "an unreachable block");
		}
	}

	for(unsigned int i = 0; i < fd->edges->len; i++) {
		struct edge *edge = &g_array_index(fd->edges, struct edge, i);

		sqlite3_bind_int64(sql->edge_insert, 1, function_id);
		sqlite3_bind_int(sql->edge_insert, 2, edge->flags);
		sqlite3_bind_int64(sql->edge_insert, 3, block_ids[edge->origin]);
		sqlite3_bind_int64(sql->edge_insert, 4, block_ids[edge->dest]);
		errors += db_step_done(db, sql->edge_insert, "an edge");
	}

	if(errors)
		fprintf(stderr, "db_insert_function() - %s: %d rows not added\n", fd->name, errors);

	return function_id;
}

/////////////////////////////////
// [Claude] 0.9.0 The entity-space function with this body hash, NONE when it isn't stored yet
long db_lookup_body(struct collector *coll, const void *hash, int hash_len) {

	sqlite3_bind_blob(coll->sql.body_find, 1, hash, hash_len, SQLITE_TRANSIENT);

	return db_step_find(coll->sql.body_find);
}

/////////////////////////////////
// [Claude] 0.9.0 Record an entity-space function's body hash
int db_insert_body(struct collector *coll, const void *hash, int hash_len, long function_id) {

	sqlite3_bind_blob(coll->sql.body_insert, 1, hash, hash_len, SQLITE_TRANSIENT);
	sqlite3_bind_int64(coll->sql.body_insert, 2, function_id);

	return db_step_done(coll->db, coll->sql.body_insert, "a function body");
}

/////////////////////////////////
// [Claude] 0.9.0 A parameter of a stored function: position from 0, its derived type, its name (NULL for none)
int db_insert_param(struct collector *coll, long func_id, int idx, long dtype_id, const char *identifier) {

	sqlite3_stmt *stmt = coll->sql.param_insert;

	sqlite3_bind_int64(stmt, 1, func_id);
	sqlite3_bind_int(stmt,   2, idx);
	sqlite3_bind_int64(stmt, 3, dtype_id);
	db_bind_text_or_null(stmt,  4, identifier);

	return db_step_done(coll->db, stmt, "a parameter");
}

/////////////////////////////////
// [Claude] 0.9.0 A scope by its parent (NONE for none), scope_types id, and what it binds to (NONE for nothing);
// NONE when it has none. [Claude] 0.9.0 5e db_resolve_scope's find half; store/entities.c chooses
long db_lookup_scope(struct collector *coll, long parent_id, int type, long bind_id_) {

	struct db_statements *sql = &coll->sql;

	db_bind_id(sql->scope_find, 1, 0, parent_id);
	sqlite3_bind_int(sql->scope_find, 2, type);
	db_bind_id(sql->scope_find, 3, 0, bind_id_);

	return db_step_find(sql->scope_find);
}

/////////////////////////////////
// [Claude] 0.9.0 5e A scope's new row (as db_lookup_scope); NONE when it cannot be added. db_resolve_scope's insert
// half
long db_insert_scope(struct collector *coll, long parent_id, int type, long bind_id_) {

	struct db_statements *sql = &coll->sql;

	db_bind_id(sql->scope_insert, 1, 0, parent_id);
	sqlite3_bind_int(sql->scope_insert, 2, type);
	db_bind_id(sql->scope_insert, 3, 0, bind_id_);

	return db_step_insert(coll->db, sql->scope_insert, "a scope");
}

/////////////////////////////////
// [Claude] 0.9.0 A source_locations id, NONE when it has none. [Claude] 0.9.0 5e db_resolve_location's find half
long db_lookup_location(struct collector *coll, long file_id, unsigned int line, unsigned int col) {

	struct db_statements *sql = &coll->sql;

	sqlite3_bind_int64(sql->loc_find, 1, file_id);
	sqlite3_bind_int(sql->loc_find, 2, line);
	sqlite3_bind_int(sql->loc_find, 3, col);

	return db_step_find(sql->loc_find);
}

/////////////////////////////////
// [Claude] 0.9.0 5e A source location's new row; NONE when it cannot be added. db_resolve_location's insert half
long db_insert_location(struct collector *coll, long file_id, unsigned int line, unsigned int col) {

	struct db_statements *sql = &coll->sql;

	sqlite3_bind_int64(sql->loc_insert, 1, file_id);
	sqlite3_bind_int(sql->loc_insert, 2, line);
	sqlite3_bind_int(sql->loc_insert, 3, col);

	return db_step_insert(coll->db, sql->loc_insert, "a source location");
}

/////////////////////////////////
// [Claude] 0.9.0 A declaration: declaration_kinds id, definition (NONE for none yet), scope (NONE in entity space),
// its location and the end of its extent (NONE for none)
long db_insert_declaration(struct collector *coll, int kind, long definition_id, long scope_id, long loc_id, long end_id) {

	sqlite3_stmt *stmt = coll->sql.decl_insert;

	sqlite3_bind_int(stmt, 1, kind);
	db_bind_id(stmt, 2, 0, definition_id);
	db_bind_id(stmt, 3, 0, scope_id);
	sqlite3_bind_int64(stmt, 4, loc_id);
	db_bind_id(stmt, 5, 0, end_id);

	return db_step_insert(coll->db, stmt, "a declaration");
}

/////////////////////////////////
// [Claude] 0.9.0 Point a declaration at the row it declares, once that row exists
int db_set_declaration_definition(struct collector *coll, long decl_id, long definition_id) {

	sqlite3_bind_int64(coll->sql.decl_set_definition, 1, definition_id);
	sqlite3_bind_int64(coll->sql.decl_set_definition, 2, decl_id);

	return db_step_done(coll->db, coll->sql.decl_set_definition, "a declaration's definition");
}

/////////////////////////////////
// [Claude] 0.9.0 A function's declaration
int db_set_function_declaration(struct collector *coll, long function_id, long decl_id) {

	sqlite3_bind_int64(coll->sql.function_set_declaration, 1, decl_id);
	sqlite3_bind_int64(coll->sql.function_set_declaration, 2, function_id);

	return db_step_done(coll->db, coll->sql.function_set_declaration, "a function's declaration");
}

/////////////////////////////////
// [Claude] 0.9.0 A variable: its declaration, type, scope, name, binding block node (0 when not bound to a block)
// and e_store_class. NONE when it cannot be added
// [Claude] 0.9.0 step 6.2 init_id: the initializer's tree node id, NONE for none
long db_insert_variable(struct collector *coll, long decl_id, long dtype_id, long scope_id, const char *identifier,
	long bind, int store_class, long init_id) {

	sqlite3_stmt *stmt = coll->sql.var_insert;

	sqlite3_bind_int64(stmt, 1, decl_id);
	sqlite3_bind_int64(stmt, 2, dtype_id);
	db_bind_id(stmt, 3, 0, scope_id);				// [Claude] 0.9.0 stage 3: NONE (NULL) for a stub
	sqlite3_bind_text(stmt, 4, identifier, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 5, bind);
	sqlite3_bind_int(stmt, 6, store_class);
	db_bind_id(stmt, 7, 0, init_id);		// [Claude] 0.9.0 step 6.2

	return db_step_insert(coll->db, stmt, "a variable");
}

/////////////////////////////////
// [Claude] 0.9.0 step 6.3 The record ('R') or enumeration ('E') a derived type names directly (no pointer or array
// between), NONE when it names none
long db_lookup_user_defined_type_of_dtype(struct collector *coll, long dtype_id, int kind) {

	sqlite3_stmt *stmt = coll->sql.named_of_dtype;

	sqlite3_bind_int64(stmt, 1, dtype_id);
	sqlite3_bind_int(stmt, 2, kind == 'R' ? 23 : 25);
	sqlite3_bind_int(stmt, 3, kind == 'R' ? 24 : 25);

	return db_step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 step 6.3 An enumeration's constant by name, NONE when it has none of that name
long db_lookup_enum_constant(struct collector *coll, long enum_id, const char *name) {

	sqlite3_stmt *stmt = coll->sql.enum_const_find;

	sqlite3_bind_int64(stmt, 1, enum_id);
	sqlite3_bind_text(stmt, 2, name, -1, SQLITE_TRANSIENT);

	return db_step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 step 6.3 A tree node's reference: member 0, op_a = a; member 1, op_b = a and op_c = b. NONE
// leaves it NULL
void db_set_reference(struct collector *coll, long node, int member, long value_a, long value_b) {

	sqlite3_stmt *stmt = member ? coll->sql.member_set : coll->sql.ref_set;

	if(value_a == NONE)
		return;

	sqlite3_bind_int64(stmt, 1, value_a);
	if(member) {
		sqlite3_bind_int64(stmt, 2, value_b);
		sqlite3_bind_int64(stmt, 3, node);
	}
	else
		sqlite3_bind_int64(stmt, 2, node);

	if(sqlite3_step(stmt) != SQLITE_DONE)
		fprintf(stderr, "db_set_reference() - cannot set node %ld: %s\n", node, sqlite3_errmsg(coll->db));

	sqlite3_reset(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 step 8 A variable's initializer: its tree branch's root node
void db_set_initializer(struct collector *coll, long var_id, long node_id) {

	sqlite3_stmt *stmt = coll->sql.initializer_set;

	sqlite3_bind_int64(stmt, 1, node_id);
	sqlite3_bind_int64(stmt, 2, var_id);
	if(sqlite3_step(stmt) != SQLITE_DONE)
		fprintf(stderr, "db_set_initializer() - %s\n", sqlite3_errmsg(coll->db));

	sqlite3_reset(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 5e A literal's row by its bytes (raw_literals), NONE when it has none. Was db_resolve_literal's find
// half; store/literals.c decides between this and db_insert_literal
long db_lookup_literal(struct collector *coll, const void *bytes, int len) {

	sqlite3_bind_blob(coll->sql.lit_find, 1, bytes ? bytes : "", len, SQLITE_TRANSIENT);

	return db_step_find(coll->sql.lit_find);
}

/////////////////////////////////
// [Claude] 0.9.0 5e A literal's new row; its id, NONE when it cannot be added. Was db_resolve_literal's insert half
long db_insert_literal(struct collector *coll, const void *bytes, int len) {

	sqlite3_bind_blob(coll->sql.lit_insert, 1, bytes ? bytes : "", len, SQLITE_TRANSIENT);

	return db_step_insert(coll->db, coll->sql.lit_insert, "a literal");
}

/////////////////////////////////
// [Claude] 0.9.0 stage 3 A symbol by its link name in a scope (version ''), NONE when it has none. [Claude] 0.9.0 5e
// db_resolve_symbol's find half
long db_lookup_symbol(struct collector *coll, const char *name, long scope_id) {

	struct db_statements *sql = &coll->sql;

	sqlite3_bind_text(sql->sym_find, 1, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(sql->sym_find, 2, scope_id);

	return db_step_find(sql->sym_find);
}

/////////////////////////////////
// [Claude] 0.9.0 5e A symbol's new row: p_entity_id NONE for an undefined one, e_sym_type, e_sym_binding and
// e_sym_visibility ids. NONE when it cannot be added. db_resolve_symbol's insert half
long db_insert_symbol(struct collector *coll, const char *name, long scope_id, long entity_id, int type, int bind, int visibility) {

	struct db_statements *sql = &coll->sql;

	sqlite3_bind_text(sql->sym_insert, 1, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(sql->sym_insert, 2, scope_id);
	db_bind_id(sql->sym_insert, 3, 0, entity_id);
	sqlite3_bind_int(sql->sym_insert, 4, type);
	sqlite3_bind_int(sql->sym_insert, 5, bind);
	sqlite3_bind_int(sql->sym_insert, 6, visibility);

	return db_step_insert(coll->db, sql->sym_insert, "a symbol");
}

/////////////////////////////////
// [Claude] 0.9.0 stage 3 An entity's symbol: decl_kind DK_function sets functions.symbol_id, else variables'
int db_set_entity_symbol(struct collector *coll, int decl_kind, long entity_id, long symbol_id) {

	sqlite3_stmt *stmt = decl_kind == DK_function ? coll->sql.function_set_symbol : coll->sql.variable_set_symbol;

	sqlite3_bind_int64(stmt, 1, symbol_id);
	sqlite3_bind_int64(stmt, 2, entity_id);

	return db_step_done(coll->db, stmt, "an entity's symbol");
}

/////////////////////////////////
// [Claude] 0.9.0 stage 3 A stored stub: decl_kind DK_function or DK_variable, its symbol, its declaration's location,
// and its type (prototypes id for a function, NONE when unsupported; derived_types id for a variable)
long db_lookup_stub(struct collector *coll, int decl_kind, long symbol_id, long loc_id, long type_id) {

	sqlite3_stmt *stmt = decl_kind == DK_function ? coll->sql.stub_function_find : coll->sql.stub_variable_find;

	sqlite3_bind_int64(stmt, 1, symbol_id);
	sqlite3_bind_int64(stmt, 2, loc_id);
	db_bind_id(stmt, 3, 0, type_id);

	return db_step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 stage 3 A function stub: no scope, no tree
long db_insert_stub_function(struct collector *coll, long prototype_id, long decl_id, long symbol_id, const char *name,
	int flags) {

	sqlite3_stmt *stmt = coll->sql.stub_function_insert;

	db_bind_id(stmt, 1, 0, prototype_id);
	db_bind_id(stmt, 2, 0, decl_id);		// [Claude] 0.9.0 step 6.3 NONE (NULL) for a builtin
	db_bind_id(stmt, 3, 0, symbol_id);
	sqlite3_bind_text(stmt, 4, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int(stmt, 5, flags);

	return db_step_insert(coll->db, stmt, "a function stub");
}

/////////////////////////////////
// [Claude] 0.9.0 step 6.3 A builtin's row by name and prototype (NONE for none), NONE when not stored yet
long db_lookup_builtin(struct collector *coll, const char *name, long prototype_id) {

	sqlite3_stmt *stmt = coll->sql.builtin_find;

	sqlite3_bind_text(stmt, 1, name, -1, SQLITE_TRANSIENT);
	if(prototype_id == NONE)
		sqlite3_bind_null(stmt, 2);
	else
		sqlite3_bind_int64(stmt, 2, prototype_id);

	return db_step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 A header static variable's shared declaration another TU stored: same location, type and name
long db_lookup_shared_var_decl(struct collector *coll, long loc_id, long dtype_id, const char *identifier) {

	sqlite3_stmt *stmt = coll->sql.shared_var_decl_find;

	sqlite3_bind_int64(stmt, 1, loc_id);
	sqlite3_bind_int64(stmt, 2, dtype_id);
	sqlite3_bind_text(stmt, 3, identifier, -1, SQLITE_TRANSIENT);

	return db_step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 step 6.1 The shared declaration (no scope, no definition) of a header function stored per TU, by
// its location, prototype (NONE for none) and name; NONE when no TU stored one yet
long db_lookup_shared_func_decl(struct collector *coll, long loc_id, long prototype_id, const char *name) {

	sqlite3_stmt *stmt = coll->sql.shared_func_decl_find;

	sqlite3_bind_int64(stmt, 1, loc_id);
	if(prototype_id == NONE)
		sqlite3_bind_null(stmt, 2);
	else
		sqlite3_bind_int64(stmt, 2, prototype_id);

	sqlite3_bind_text(stmt, 3, name, -1, SQLITE_TRANSIENT);

	return db_step_find(stmt);
}

/////////////////////////////////
// [Claude] 0.9.0 The prototypes id of a function's derived type (root 26), NONE for another or no type
long db_lookup_prototype_of_dtype(struct collector *coll, long dtype_id) {

	if(dtype_id <= 0)
		return NONE;

	sqlite3_bind_int64(coll->sql.proto_of_dtype, 1, dtype_id);

	return db_step_find(coll->sql.proto_of_dtype);
}


// [Claude] 0.9.0 TYPES ------------------------------------------------------------------------------------------

/////////////////////////////////
// [Claude] 0.9.0 5e.4 A type_derivatives row by qualifier flags and array size, NONE when it has none
long db_lookup_type_derivative(struct collector *coll, int flags, long size) {

	struct db_statements *sql = &coll->sql;

	sqlite3_bind_int(sql->type_dv_find,   1, flags);
	sqlite3_bind_int64(sql->type_dv_find, 2, size);

	return db_step_find(sql->type_dv_find);
}

/////////////////////////////////
// [Claude] 0.9.0 5e.4 A type_derivatives row added; NONE when it cannot be
long db_insert_type_derivative(struct collector *coll, int flags, long size) {

	struct db_statements *sql = &coll->sql;

	sqlite3_bind_int(sql->type_dv_insert,   1, flags);
	sqlite3_bind_int64(sql->type_dv_insert, 2, size);

	return db_step_insert(coll->db, sql->type_dv_insert, "a type derivative");
}

/////////////////////////////////
// [Claude] 0.9.0 5e.4 A derived_types row by root, definition, qualifiers and chain (len bytes), NONE when it has none
long db_lookup_derived_type(struct collector *coll, int root, long def_id, int quals, const void *chain, int len) {

	struct db_statements *sql = &coll->sql;

	sqlite3_bind_int(sql->dtype_find,   1, root);
	sqlite3_bind_int64(sql->dtype_find, 2, def_id);
	sqlite3_bind_int(sql->dtype_find,   3, quals);
	db_bind_blob(sql->dtype_find,	    4, chain, len);

	return db_step_find(sql->dtype_find);
}

/////////////////////////////////
// [Claude] 0.9.0 5e.4 A derived_types row added: resolved its resolved type's id, 0 for none yet (NULL; the row is its
// own, db_set_derived_type_resolved). NONE when it cannot be added
long db_insert_derived_type(struct collector *coll, int root, long def_id, int quals, const void *chain, int len, long resolved) {

	struct db_statements *sql = &coll->sql;

	sqlite3_bind_int(sql->dtype_insert,   1, root);
	sqlite3_bind_int64(sql->dtype_insert, 2, def_id);
	sqlite3_bind_int(sql->dtype_insert,   3, quals);
	db_bind_blob(sql->dtype_insert,	      4, chain, len);
	if(resolved)
		sqlite3_bind_int64(sql->dtype_insert, 5, resolved);
	else
		sqlite3_bind_null(sql->dtype_insert, 5);

	return db_step_insert(coll->db, sql->dtype_insert, "a derived type");
}

/////////////////////////////////
// [Claude] 0.9.0 5e.4 A derived_types row its own resolved type
void db_set_derived_type_resolved(struct collector *coll, long id) {

	sqlite3_bind_int64(coll->sql.dtype_set_resolved, 1, id);
	db_step_done(coll->db, coll->sql.dtype_set_resolved, "a derived type's resolved type");
}

/////////////////////////////////
// [Claude] 0.9.0 5e.4 A prototype row by its dtype_list (n ids, list[0] the return type) and variadic, NONE when it
// has none
long db_lookup_prototype(struct collector *coll, const uint32_t *list, int n, int variadic) {

	struct db_statements *sql = &coll->sql;

	db_bind_blob(sql->proto_find,	 1, list, n * sizeof(uint32_t));
	sqlite3_bind_int(sql->proto_find, 2, variadic);

	return db_step_find(sql->proto_find);
}

/////////////////////////////////
// [Claude] 0.9.0 5e.4 A prototype row added (its parameters by db_insert_proto_param); NONE when it cannot be
long db_insert_prototype(struct collector *coll, const uint32_t *list, int n, int variadic) {

	struct db_statements *sql = &coll->sql;

	db_bind_blob(sql->proto_insert,	   1, list, n * sizeof(uint32_t));
	sqlite3_bind_int(sql->proto_insert, 2, variadic);

	return db_step_insert(coll->db, sql->proto_insert, "a prototype");
}

/////////////////////////////////
// [Claude] 0.9.0 5e.4 A prototype's parameter: position from 0, its dtype
void db_insert_proto_param(struct collector *coll, long proto_id, int idx, long dtype_id) {

	struct db_statements *sql = &coll->sql;

	sqlite3_bind_int64(sql->proto_param_insert, 1, proto_id);
	sqlite3_bind_int(sql->proto_param_insert,   2, idx);
	sqlite3_bind_int64(sql->proto_param_insert, 3, dtype_id);
	db_step_done(coll->db, sql->proto_param_insert, "a prototype parameter");
}

/////////////////////////////////
// A record, typedef or enum by content hash; kind is 'R', 'T' or 'E'
// [Claude] 0.9.0 step 6.2 not by location as well: name and content are the type
long db_lookup_user_defined_type(struct collector *coll, int kind, const void *hash, int hash_len) {

	struct db_statements	*sql = &coll->sql;
	sqlite3_stmt		*stmt = kind == 'R' ? sql->record_find : kind == 'T' ? sql->typedef_find : sql->enum_find;

	sqlite3_bind_blob(stmt,  1, hash, hash_len, SQLITE_TRANSIENT);

	return db_step_find(stmt);
}

/////////////////////////////////
// size < 0: no definition in the TU, sizeof is NULL
long db_insert_record(struct collector *coll, const char *tag, long file_id, unsigned int line, unsigned int col,
		const void *hash, int hash_len, int flags, long size) {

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

	return db_step_insert(coll->db, stmt, "a record");
}

/////////////////////////////////
// offset in bits, < 0 when unknown; bit_width < 0 when not a bit-field
int db_insert_field(struct collector *coll, long record_id, int idx, const char *name, int flags,
		long offset, int bit_width, long dtype_id) {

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

	return db_step_done(coll->db, stmt, "a field");
}

/////////////////////////////////
// The row goes in first, with an empty chain: its chain and canonical type (db_set_typedef) may lead back to it
long db_insert_typedef(struct collector *coll, const char *name, long file_id, unsigned int line, unsigned int col,
		const void *hash, int hash_len) {

	sqlite3_stmt *stmt = coll->sql.typedef_insert;

	sqlite3_bind_text(stmt,  1, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 2, file_id);
	sqlite3_bind_int(stmt,   3, line);
	sqlite3_bind_int(stmt,   4, col);
	sqlite3_bind_blob(stmt,  5, hash, hash_len, SQLITE_TRANSIENT);

	return db_step_insert(coll->db, stmt, "a typedef");
}

/////////////////////////////////
int db_set_typedef(struct collector *coll, long id, const void *chain, int len, long canonical) {

	sqlite3_stmt *stmt = coll->sql.typedef_set;

	db_bind_blob(stmt,		 1, chain, len);
	sqlite3_bind_int64(stmt, 2, canonical);
	sqlite3_bind_int64(stmt, 3, id);

	return db_step_done(coll->db, stmt, "a typedef's chain");
}

/////////////////////////////////
long db_insert_enum(struct collector *coll, const char *tag, long file_id, unsigned int line, unsigned int col,
		const void *hash, int hash_len, int base_root) {

	sqlite3_stmt *stmt = coll->sql.enum_insert;

	sqlite3_bind_text(stmt,  1, tag, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 2, file_id);
	sqlite3_bind_int(stmt,   3, line);
	sqlite3_bind_int(stmt,   4, col);
	sqlite3_bind_blob(stmt,  5, hash, hash_len, SQLITE_TRANSIENT);
	sqlite3_bind_int(stmt,   6, base_root);

	return db_step_insert(coll->db, stmt, "an enum");
}

/////////////////////////////////
int db_insert_enum_constant(struct collector *coll, long enum_id, const char *name, long value) {

	sqlite3_stmt *stmt = coll->sql.enum_const_insert;

	sqlite3_bind_int64(stmt, 1, enum_id);
	sqlite3_bind_text(stmt,  2, name, -1, SQLITE_TRANSIENT);
	sqlite3_bind_int64(stmt, 3, value);

	return db_step_done(coll->db, stmt, "an enum constant");
}

/////////////////////////////////
// The current TU saw this record, typedef or enum row; kind is its root_types id
int db_insert_tu_type(struct collector *coll, int kind, long type_id) {

	sqlite3_stmt *stmt = coll->sql.tu_type_insert;

	sqlite3_bind_int64(stmt, 1, coll->tu_id);
	sqlite3_bind_int(stmt,   2, kind);
	sqlite3_bind_int64(stmt, 3, type_id);

	return db_step_done(coll->db, stmt, "a TU's type");
}

/////////////////////////////////
// [Claude] 0.9.0 A type row's signature; kind is the table's, by root_types id (0 derived_types)
int db_insert_type_signature(struct collector *coll, int kind, long type_id, int64_t signature) {

	sqlite3_stmt *stmt = coll->sql.sig_insert;

	sqlite3_bind_int(stmt,   1, kind);
	sqlite3_bind_int64(stmt, 2, type_id);
	sqlite3_bind_int64(stmt, 3, signature);

	return db_step_done(coll->db, stmt, "a type signature");
}

/////////////////////////////////
// [Claude] 0.9.0 A type row's signature, 0 when it has none
int64_t db_lookup_type_signature(struct collector *coll, int kind, long type_id) {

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
int db_set_meta_tg(struct collector *coll, const char *path) {

	sqlite3_stmt	*stmt;
	int		result = 1;

	if(sqlite3_prepare_v2(coll->db, "SELECT value FROM \"meta\" WHERE key = 'translation_group';", -1, &stmt, NULL) != SQLITE_OK) {
		fprintf(stderr, "db_set_meta_tg() - %s\n", sqlite3_errmsg(coll->db));
		return 1;
	}

	if(sqlite3_step(stmt) == SQLITE_ROW) {
		const char *have = (const char *) sqlite3_column_text(stmt, 0);

		if(have && strcmp(have, path) == 0)
			result = 0;
		else
			fprintf(stderr, "db_set_meta_tg() - the database holds TG '%s', not '%s'\n", have ? have : "(null)", path);

		sqlite3_finalize(stmt);

		return result;
	}
	sqlite3_finalize(stmt);

	if(sqlite3_prepare_v2(coll->db, "INSERT INTO \"meta\" (key, value) VALUES ('translation_group', ?);", -1, &stmt, NULL) != SQLITE_OK) {
		fprintf(stderr, "db_set_meta_tg() - %s\n", sqlite3_errmsg(coll->db));
		return 1;
	}
	sqlite3_bind_text(stmt, 1, path, -1, SQLITE_TRANSIENT);
	result = (sqlite3_step(stmt) == SQLITE_DONE) ? 0 : 1;
	if(result)
		fprintf(stderr, "db_set_meta_tg() - %s\n", sqlite3_errmsg(coll->db));

	sqlite3_finalize(stmt);

	return result;
}

/////////////////////////////////
// [Claude] 0.9.0 A translation_groups row, found or inserted: a TG of the build by v_filepath (cc_name NULL),
// a library from outside it by cc_name (v_filepath NULL). An existing row is kept as it is
long db_resolve_tg_row(struct collector *coll, const char *type, const char *cc_name, const char *so_name, const char *v_filepath) {

	struct db_statements	*sql = &coll->sql;
	long			id;

	db_bind_text_or_null(sql->tg_find, 1, v_filepath);
	db_bind_text_or_null(sql->tg_find, 2, cc_name);
	if((id = db_step_find(sql->tg_find)) != NONE)
		return id;

	sqlite3_bind_text(sql->tg_insert, 1, type, -1, SQLITE_TRANSIENT);
	db_bind_text_or_null(sql->tg_insert, 2, cc_name);
	db_bind_text_or_null(sql->tg_insert, 3, so_name);
	db_bind_text_or_null(sql->tg_insert, 4, v_filepath);

	return db_step_insert(coll->db, sql->tg_insert, "a translation group");
}

/////////////////////////////////
// [Claude] 0.9.0 Drop a TG's static and needed rows, before they are written again
int db_clear_tg_links(struct collector *coll, long tg_id) {

	char text[160];

	snprintf(text, sizeof(text),
		"DELETE FROM \"tg_static\" WHERE tg_id = %ld; DELETE FROM \"tg_needed\" WHERE tg_id = %ld;", tg_id, tg_id);

	return db_exec(coll->db, text) != SQLITE_OK;
}

/////////////////////////////////
// [Claude] 0.9.0 A static archive the TG links, at link position seq
int db_insert_tg_static(struct collector *coll, long tg_id, int seq, long archive_id, int whole_archive) {

	sqlite3_stmt *stmt = coll->sql.tg_static_insert;

	sqlite3_bind_int64(stmt, 1, tg_id);
	sqlite3_bind_int(stmt,   2, seq);
	sqlite3_bind_int64(stmt, 3, archive_id);
	sqlite3_bind_int(stmt,   4, whole_archive);

	return db_step_done(coll->db, stmt, "a static archive of a TG");
}

/////////////////////////////////
// [Claude] 0.9.0 A shared library the TG needs (DT_NEEDED), at link position seq
int db_insert_tg_needed(struct collector *coll, long tg_id, int seq, long needed_id) {

	sqlite3_stmt *stmt = coll->sql.tg_needed_insert;

	sqlite3_bind_int64(stmt, 1, tg_id);
	sqlite3_bind_int(stmt,   2, seq);
	sqlite3_bind_int64(stmt, 3, needed_id);

	return db_step_done(coll->db, stmt, "a needed library of a TG");
}

/////////////////////////////////
// [Claude] 0.9.0 A composition signature from types.db (db): the first 8 bytes of the SHA1, big-endian (sig_done,
// types.c), over distinct type signatures in ascending order, each as 8 bytes big-endian; those of one TG
// (tg_id), or of the whole build (tg_id NONE). 0 on success, the signature in *sig
static int typespace_get_composition_signature(sqlite3 *db, long tg_id, int64_t *sig) {

	sqlite3_stmt	*stmt;
	GChecksum	*ck = g_checksum_new(G_CHECKSUM_SHA1);
	int		result;

	if(db_prepare_statement(db, &stmt, (tg_id == NONE)
		? "SELECT DISTINCT signature FROM \"type_index\" ORDER BY signature;"
		: "SELECT DISTINCT signature FROM \"type_index\" WHERE tg_id = ? ORDER BY signature;") != SQLITE_OK) {
		g_checksum_free(ck);
		return 1;
	}
	if(tg_id != NONE)
		sqlite3_bind_int64(stmt, 1, tg_id);

	while((result = sqlite3_step(stmt)) == SQLITE_ROW) {
		uint64_t	value = (uint64_t) sqlite3_column_int64(stmt, 0);
		guint8		bytes[8];

		for(int i = 0; i < 8; i++)
			bytes[i] = (guint8) (value >> (56 - 8 * i));

		g_checksum_update(ck, bytes, sizeof(bytes));
	}
	sqlite3_finalize(stmt);

	if(result != SQLITE_DONE) {
		fprintf(stderr, "db_store_typespace() - cannot read the type index: %s\n", sqlite3_errmsg(db));
		g_checksum_free(ck);
		return 1;
	}
	*sig = signature_finish(ck);

	return 0;
}

/////////////////////////////////
// [Claude] 0.9.0 A composition signature written to types.db (db): the TG's (build_tgs, tg_id) or the
// typespace's (tg_id NONE). 0 on success
static int typespace_store_signature(sqlite3 *db, long tg_id) {

	sqlite3_stmt	*stmt;
	int64_t		sig;
	int		result;

	if(typespace_get_composition_signature(db, tg_id, &sig))
		return 1;

	if(db_prepare_statement(db, &stmt, (tg_id == NONE)
		? "UPDATE \"typespace\" SET signature = ?;"
		: "UPDATE \"build_tgs\" SET signature = ? WHERE id = ?;") != SQLITE_OK)
		return 1;
	sqlite3_bind_int64(stmt, 1, sig);
	if(tg_id != NONE)
		sqlite3_bind_int64(stmt, 2, tg_id);

	result = sqlite3_step(stmt);
	sqlite3_finalize(stmt);

	if(result != SQLITE_DONE) {
		fprintf(stderr, "db_store_typespace() - cannot write a composition signature: %s\n", sqlite3_errmsg(db));
		return 1;
	}

	return 0;
}

/////////////////////////////////
// [Claude] 0.9.0 The body of db_store_typespace(), inside its transaction; the TG database is attached as tg.
// 0 on success
static int typespace_fill(sqlite3 *db, struct tg_spec *tg) {

	sqlite3_stmt	*stmt;
	GHashTableIter	iter;
	gpointer	target;
	long		tg_id;
	int		result, complete = 1;
	char		text[256];

	// The build: recorded by the first TG indexed, every later TG must be of the same build
	if(db_prepare_statement(db, &stmt, "SELECT base FROM \"typespace\";") != SQLITE_OK)
		return 1;

	if(sqlite3_step(stmt) == SQLITE_ROW) {
		const char *have = (const char *) sqlite3_column_text(stmt, 0);

		result = (have == NULL || strcmp(have, tg->base) != 0);
		if(result)
			fprintf(stderr, "db_store_typespace() - types.db holds the build at '%s', not '%s'\n",
				have ? have : "(null)", tg->base);

		sqlite3_finalize(stmt);
		if(result)
			return 1;
	}
	else {
		sqlite3_finalize(stmt);
		if(db_prepare_statement(db, &stmt, "INSERT INTO \"typespace\" (base, signature) VALUES (?, NULL);") != SQLITE_OK)
			return 1;

		sqlite3_bind_text(stmt, 1, tg->base, -1, SQLITE_TRANSIENT);
		result = sqlite3_step(stmt);
		sqlite3_finalize(stmt);
		if(result != SQLITE_DONE) {
			fprintf(stderr, "db_store_typespace() - cannot record the build: %s\n", sqlite3_errmsg(db));
			return 1;
		}
	}

	// The TG's id, its row added the first time
	if(db_prepare_statement(db, &stmt, "INSERT OR IGNORE INTO \"build_tgs\" (v_filepath) VALUES (?);") != SQLITE_OK)
		return 1;

	sqlite3_bind_text(stmt, 1, tg->path, -1, SQLITE_TRANSIENT);
	result = sqlite3_step(stmt);
	sqlite3_finalize(stmt);
	if(result != SQLITE_DONE) {
		fprintf(stderr, "db_store_typespace() - cannot add TG '%s': %s\n", tg->path, sqlite3_errmsg(db));
		return 1;
	}
	if(db_prepare_statement(db, &stmt, "SELECT id FROM \"build_tgs\" WHERE v_filepath = ?;") != SQLITE_OK)
		return 1;

	sqlite3_bind_text(stmt, 1, tg->path, -1, SQLITE_TRANSIENT);
	tg_id = db_step_find(stmt);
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
	if(db_exec(db, text) != SQLITE_OK || typespace_store_signature(db, tg_id))
		return 1;

	// Complete when every TG of the list (its T lines) is indexed
	if(db_prepare_statement(db, &stmt, "SELECT 1 FROM \"build_tgs\" WHERE v_filepath = ?;") != SQLITE_OK)
		return 1;

	g_hash_table_iter_init(&iter, tg->targets);
	while(complete && g_hash_table_iter_next(&iter, &target, NULL)) {
		sqlite3_bind_text(stmt, 1, (const char *) target, -1, SQLITE_TRANSIENT);
		complete = (db_step_find(stmt) != NONE);
	}
	sqlite3_finalize(stmt);

	return complete ? typespace_store_signature(db, NONE) : 0;
}

/////////////////////////////////
// [Claude] 0.9.0 Index a TG in its build's types.db (db, open; tg_db the TG database file, closed by now): the TG's
// rows replaced by its type_signatures and the typespace signature cleared, then computed when every TG of the
// list is indexed. One transaction; other TG runs of the build may hold types.db, so it waits for them.
// 0 on success, 1 otherwise
int db_store_typespace(sqlite3 *db, const char *tg_db, struct tg_spec *tg) {

	sqlite3_stmt	*stmt;
	int		result;

	sqlite3_busy_timeout(db, 600000);

	// outside the transaction, as ATTACH must be
	if(db_prepare_statement(db, &stmt, "ATTACH DATABASE ? AS tg;") != SQLITE_OK)
		return 1;

	sqlite3_bind_text(stmt, 1, tg_db, -1, SQLITE_TRANSIENT);
	result = sqlite3_step(stmt);
	sqlite3_finalize(stmt);
	if(result != SQLITE_DONE) {
		fprintf(stderr, "db_store_typespace() - cannot attach '%s': %s\n", tg_db, sqlite3_errmsg(db));
		return 1;
	}

	if(db_exec(db, "BEGIN IMMEDIATE;") != SQLITE_OK)
		result = 1;
	else if((result = typespace_fill(db, tg)) == 0)
		result = (db_exec(db, "COMMIT;") != SQLITE_OK);
	else
		db_exec(db, "ROLLBACK;");

	db_exec(db, "DETACH DATABASE tg;");

	return result;
}

/////////////////////////////////
// [Claude] 0.9.0 step 4b One statement of the garbage collection, its changed rows added to *count; the result
static int db_gc_step(sqlite3 *db, const char *text, long *count) {

	int result = db_exec(db, text);

	if(result == SQLITE_OK && count)
		*count += sqlite3_changes(db);

	return result;
}

/////////////////////////////////
// [Claude] 0.9.0 step 4b Entity-space garbage collection: remove the shared rows no TU of the database uses any
// more, after TUs were removed (re-collected, or archive members no longer pulled). Mark and sweep: the marks start
// at the TUs' own rows (functions with a tu_id, the initializers of variables in a TU scope) and follow func_ref and
// var_ref through the trees, into the shared header functions they reach, transitively; a linked reference is
// followed to its stub (op_b), the definition (op_a) being a TU's own. Swept:
//	functions with no tu_id that are not marked (shared header functions, stubs, builtins), with their trees,
//		CFGs, parameters, function and block scopes (locals, their declarations) and function_bodies rows
//	variables with no scope (stubs) that are not marked
//	module-scope symbols no function or variable has
//	shared declarations (no scope) no function or variable has
//	source locations no declaration has
//	raw literals no literal node has
// Types are not collected here: within a TG database they stay (a typespace is collected across TGs). Run before
// the static link: a removed TU's definitions are still op_a of linked references until it unlinks them.
// SQLITE_OK or the error; the counts go to stderr
int db_collect_garbage(sqlite3 *db) {

	long	n_functions = 0, n_variables = 0, n_symbols = 0, n_declarations = 0, n_locations = 0, n_literals = 0;
	int	result;

	result = db_exec(db,
		"CREATE TEMP TABLE IF NOT EXISTS \"gc_bodies\" (lo INTEGER PRIMARY KEY, hi INTEGER);"
		"CREATE TEMP TABLE IF NOT EXISTS \"gc_live_functions\" (id INTEGER PRIMARY KEY);"
		"CREATE TEMP TABLE IF NOT EXISTS \"gc_live_variables\" (id INTEGER PRIMARY KEY);"
		"CREATE TEMP TABLE IF NOT EXISTS \"gc_dead_functions\" (id INTEGER PRIMARY KEY, tree_id INTEGER);"
		"CREATE TEMP TABLE IF NOT EXISTS \"gc_dead_scopes\" (id INTEGER PRIMARY KEY);"
		"DELETE FROM \"gc_bodies\"; DELETE FROM \"gc_live_functions\"; DELETE FROM \"gc_live_variables\";"
		"DELETE FROM \"gc_dead_functions\"; DELETE FROM \"gc_dead_scopes\";");
	if(result == SQLITE_OK)
		result = db_exec(db, "BEGIN;");

	if(result != SQLITE_OK)
		return result;

	// mark: the tree ranges (root id, bound_right) the TUs' code reaches; 0x2A func_ref, 0x28 var_ref, scope
	// type 3 tu. [Claude] 0.9.0 perf: +n.e_node_kind, each range read by its ids, not through a temporary index on
	// the kind
	result = db_exec(db,
		"INSERT INTO \"gc_bodies\" (lo, hi) "
		"WITH RECURSIVE bodies(lo, hi) AS ("
		"  SELECT f.tree_id, t.bound_right FROM \"functions\" f JOIN \"trees\" t ON t.id = f.tree_id WHERE f.tu_id IS NOT NULL"
		"  UNION"
		"  SELECT v.initializer_id, t.bound_right FROM \"variables\" v JOIN \"scopes\" sc ON sc.id = v.scope_id"
		"    JOIN \"trees\" t ON t.id = v.initializer_id WHERE sc.e_scope_type = 3"
		"  UNION"
		"  SELECT g.tree_id, gt.bound_right FROM bodies b JOIN \"trees\" n ON n.id BETWEEN b.lo AND b.hi"
		"    JOIN \"functions\" g ON g.id = COALESCE(n.op_b, n.op_a) JOIN \"trees\" gt ON gt.id = g.tree_id"
		"    WHERE +n.e_node_kind = 0x2A AND g.tu_id IS NULL"
		") SELECT lo, hi FROM bodies;"
		"INSERT OR IGNORE INTO \"gc_live_functions\" (id) SELECT COALESCE(n.op_b, n.op_a) FROM \"gc_bodies\" b"
		"  JOIN \"trees\" n ON n.id BETWEEN b.lo AND b.hi WHERE +n.e_node_kind = 0x2A;"
		"INSERT OR IGNORE INTO \"gc_live_variables\" (id) SELECT COALESCE(n.op_b, n.op_a) FROM \"gc_bodies\" b"
		"  JOIN \"trees\" n ON n.id BETWEEN b.lo AND b.hi WHERE +n.e_node_kind = 0x28;");

	// sweep the shared functions not marked, with everything that is theirs; scope types 4 function (a shared
	// function's has no parent), 5 block
	if(result == SQLITE_OK)
		result = db_exec(db,
			"INSERT INTO \"gc_dead_functions\" (id, tree_id) SELECT id, tree_id FROM \"functions\""
			"  WHERE tu_id IS NULL AND id NOT IN (SELECT id FROM \"gc_live_functions\");"
			"INSERT INTO \"gc_dead_scopes\" (id) WITH RECURSIVE s(id) AS ("
			"  SELECT id FROM \"scopes\" WHERE e_scope_type = 4 AND bind_id IN (SELECT id FROM \"gc_dead_functions\")"
			"  UNION SELECT c.id FROM \"scopes\" c JOIN s ON c.parent_id = s.id) SELECT id FROM s;"
			"DELETE FROM \"trees\" WHERE id IN (SELECT n.id FROM \"gc_dead_functions\" f JOIN \"trees\" r ON r.id = f.tree_id"
			"  JOIN \"trees\" n ON n.id BETWEEN r.id AND r.bound_right);"
			"DELETE FROM \"declarations\" WHERE scope_id IN (SELECT id FROM \"gc_dead_scopes\");"
			"DELETE FROM \"variables\" WHERE scope_id IN (SELECT id FROM \"gc_dead_scopes\");"
			"DELETE FROM \"scopes\" WHERE id IN (SELECT id FROM \"gc_dead_scopes\");"
			"DELETE FROM \"cfg_edges\" WHERE function_id IN (SELECT id FROM \"gc_dead_functions\");"
			"DELETE FROM \"unreachable_blocks\" WHERE block_id IN (SELECT id FROM \"basic_blocks\""	// [Claude] 0.9.0 6
			"  WHERE function_id IN (SELECT id FROM \"gc_dead_functions\"));"
			"DELETE FROM \"basic_blocks\" WHERE function_id IN (SELECT id FROM \"gc_dead_functions\");"
			"DELETE FROM \"func_params\" WHERE func_id IN (SELECT id FROM \"gc_dead_functions\");"
			"DELETE FROM \"function_bodies\" WHERE function_id IN (SELECT id FROM \"gc_dead_functions\");");

	if(result == SQLITE_OK)
		result = db_gc_step(db, "DELETE FROM \"functions\" WHERE id IN (SELECT id FROM \"gc_dead_functions\");", &n_functions);

	// stub variables not marked
	if(result == SQLITE_OK)
		result = db_gc_step(db,
			"DELETE FROM \"variables\" WHERE scope_id IS NULL AND id NOT IN (SELECT id FROM \"gc_live_variables\");",
			&n_variables);

	// module-scope (2) symbols, shared declarations, locations, raw literals nothing has any more: str_lit points
	// into raw_literals (int_lit, float_lit, char_lit hold their value; none wider is written yet)
	if(result == SQLITE_OK)
		result = db_gc_step(db,
			"DELETE FROM \"symbols\" WHERE scope_id IN (SELECT id FROM \"scopes\" WHERE e_scope_type = 2)"
			"  AND id NOT IN (SELECT symbol_id FROM \"functions\" WHERE symbol_id IS NOT NULL"
			"                 UNION SELECT symbol_id FROM \"variables\" WHERE symbol_id IS NOT NULL);",
			&n_symbols);

	if(result == SQLITE_OK)
		result = db_gc_step(db,
			"DELETE FROM \"declarations\" WHERE scope_id IS NULL"
			"  AND id NOT IN (SELECT declaration_id FROM \"functions\" WHERE declaration_id IS NOT NULL"
			"                 UNION SELECT declaration_id FROM \"variables\");",
			&n_declarations);

	if(result == SQLITE_OK)
		result = db_gc_step(db,
			"DELETE FROM \"source_locations\" WHERE id != 0"
			"  AND id NOT IN (SELECT src_loc_id FROM \"declarations\""
			"                 UNION SELECT src_range_end FROM \"declarations\" WHERE src_range_end IS NOT NULL);",
			&n_locations);

	if(result == SQLITE_OK)
		result = db_gc_step(db,
			"DELETE FROM \"raw_literals\" WHERE id NOT IN"
			"  (SELECT op_a FROM \"trees\" WHERE e_node_kind = 0x23 AND op_a IS NOT NULL);",
			&n_literals);

	db_exec(db, result == SQLITE_OK ? "COMMIT;" : "ROLLBACK;");

	if(result == SQLITE_OK)
		fprintf(stderr, "garbage collected: %ld functions, %ld variables, %ld symbols, %ld declarations, "
			"%ld source locations, %ld literals\n", n_functions, n_variables, n_symbols, n_declarations,
			n_locations, n_literals);

	return result;
}
