// [Claude] 0.9.0 holding: db/sql.c's macro statements and functions, taken out of the Redwood copy, kept for reuse
// (macros.cpp); the prepared statements were in sql_prepare_statements, the members in struct sql_statements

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

// the prepared statements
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
	result |= prepare(db, &sql->skipped_insert,
		"INSERT INTO \"skipped_ranges\" (tu_id, file_id, begin_line, begin_col, end_line, end_col) VALUES (?,?,?,?,?,?);");

/////////////////////////////////
static void bind_extent(sqlite3_stmt *stmt, int first, const struct extent *ext) {

	sqlite3_bind_int64(stmt, first,     ext->file_id);
	sqlite3_bind_int(stmt,   first + 1, ext->begin_line);
	sqlite3_bind_int(stmt,   first + 2, ext->begin_col);
	sqlite3_bind_int(stmt,   first + 3, ext->end_line);
	sqlite3_bind_int(stmt,   first + 4, ext->end_col);

	return;
}

