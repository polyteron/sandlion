// [Claude] 0.9.0 5d db_link.c: the link side of the consumer interface (db/sandlion.h): binding a TG's undefined
// symbols to definitions and pointing references through bound stubs at them, and undoing that. Was the SQL of
// link.c, which now only orders these calls (link_static); a later dynamic link uses the same calls
//
// db_link_undo ── db_exec_count_changes ── db_exec
// db_link_bind_symbols ── db_exec_count_changes
// db_link_function_references ── db_exec_count_changes
// db_link_variable_references ── db_exec_count_changes
// db_count_multiply_defined ── db_prepare_statement
// [Claude] 0.9.0 6a the dynamic scope:
// db_link_dynamic_undo ── db_exec_count_changes
// db_lookup_dynamic_definitions ── db_prepare_statement
// db_link_dynamic_export ── db_prepare_statement
// db_link_dynamic_bind ── db_exec, db_exec_count_changes			[Claude] 0.9.0 6b
// db_link_dynamic_imports ── db_link_gc_mark ── db_exec_count_changes
//                         `- db_exec_count_changes

#include<stdio.h>
#include<sqlite3.h>
#include<glib.h>

#include "collector.h"

////////////////////
// Run one statement on the database, the number of rows it changed; -1 when it fails
static long db_exec_count_changes(sqlite3 *db, const char *text) {

	if(db_exec(db, text) != SQLITE_OK)
		return -1;

	return sqlite3_changes(db);
}

////////////////////
// Undo the previous link of the module scope (module, a scopes id): every linked reference back to its stub (op_a
// from op_b), every module-scope binding cleared. The number of references unlinked, -1 on failure
long db_link_undo(sqlite3 *db, long module) {

	char text[256];
	long unlinked;

	unlinked = db_exec_count_changes(db,
		"UPDATE \"trees\" SET op_a = op_b, op_b = NULL WHERE e_node_kind IN (0x28, 0x2A) AND op_b IS NOT NULL;");
	snprintf(text, sizeof(text), "UPDATE \"symbols\" SET p_entity_id = NULL WHERE scope_id = %ld;", module);
	if(db_exec_count_changes(db, text) < 0)
		return -1;

	return unlinked;
}

////////////////////
// Bind each undefined symbol of the module scope (module) to the one definition of the same link name and type
// among the TUs' scopes under it. The number bound, -1 on failure
long db_link_bind_symbols(sqlite3 *db, long module) {

	char text[1536];

	snprintf(text, sizeof(text),
		"UPDATE \"symbols\" AS u SET p_entity_id = ("
		"  SELECT d.p_entity_id FROM \"symbols\" d JOIN \"scopes\" s ON s.id = d.scope_id"
		"   WHERE s.parent_id = %ld AND s.e_scope_type = 3 AND d.name = u.name AND d.version = u.version"
		"     AND d.e_type_id = u.e_type_id)"
		" WHERE u.scope_id = %ld AND ("
		"  SELECT COUNT(*) FROM \"symbols\" d JOIN \"scopes\" s ON s.id = d.scope_id"
		"   WHERE s.parent_id = %ld AND s.e_scope_type = 3 AND d.name = u.name AND d.version = u.version) = 1"
		"   AND EXISTS (SELECT 1 FROM \"symbols\" d JOIN \"scopes\" s ON s.id = d.scope_id"
		"   WHERE s.parent_id = %ld AND s.e_scope_type = 3 AND d.name = u.name AND d.version = u.version"
		"     AND d.e_type_id = u.e_type_id);", module, module, module, module);

	return db_exec_count_changes(db, text);
}

////////////////////
// func_ref nodes on a stub whose symbol is bound: op_b keeps the stub, op_a takes the definition. The number
// linked, -1 on failure
long db_link_function_references(sqlite3 *db) {

	return db_exec_count_changes(db,
		"UPDATE \"trees\" SET op_b = op_a, op_a = ("
		"  SELECT s.p_entity_id FROM \"functions\" f JOIN \"symbols\" s ON s.id = f.symbol_id WHERE f.id = trees.op_a)"
		" WHERE e_node_kind = 0x2A AND op_b IS NULL AND op_a IN ("
		"  SELECT f.id FROM \"functions\" f JOIN \"symbols\" s ON s.id = f.symbol_id"
		"   WHERE f.tree_id IS NULL AND f.flags & 4 = 0 AND s.p_entity_id IS NOT NULL);");
}

////////////////////
// var_ref nodes on a stub whose symbol is bound, as db_link_function_references. The number linked, -1 on failure
long db_link_variable_references(sqlite3 *db) {

	return db_exec_count_changes(db,
		"UPDATE \"trees\" SET op_b = op_a, op_a = ("
		"  SELECT s.p_entity_id FROM \"variables\" v JOIN \"symbols\" s ON s.id = v.symbol_id WHERE v.id = trees.op_a)"
		" WHERE e_node_kind = 0x28 AND op_b IS NULL AND op_a IN ("
		"  SELECT v.id FROM \"variables\" v JOIN \"symbols\" s ON s.id = v.symbol_id"
		"   WHERE v.scope_id IS NULL AND s.p_entity_id IS NOT NULL);");
}

////////////////////
// The undefined symbols of the module scope (module) whose link name more than one TU defines (left unbound), -1 on
// failure
long db_count_multiply_defined(sqlite3 *db, long module) {

	sqlite3_stmt	*stmt;
	char		text[512];
	long		multiple = -1;

	snprintf(text, sizeof(text),
		"SELECT COUNT(*) FROM \"symbols\" u WHERE u.scope_id = %ld AND ("
		"  SELECT COUNT(*) FROM \"symbols\" d JOIN \"scopes\" s ON s.id = d.scope_id"
		"   WHERE s.parent_id = %ld AND s.e_scope_type = 3 AND d.name = u.name AND d.version = u.version) > 1;",
		module, module);
	if(db_prepare_statement(db, &stmt, text) != SQLITE_OK)
		return -1;

	if(sqlite3_step(stmt) == SQLITE_ROW)
		multiple = sqlite3_column_int64(stmt, 0);

	sqlite3_finalize(stmt);

	return multiple;
}

////////////////////
// [Claude] 0.9.0 6a Undo the previous dynamic link: every symbol of the dynamic scope (dynamic, a scopes id) removed.
// The number removed, -1 on failure
long db_link_dynamic_undo(sqlite3 *db, long dynamic) {

	char text[128];

	// [Claude] 0.9.0 6b the bindings of its imports first
	snprintf(text, sizeof(text), "DELETE FROM \"dynamic_bindings\";"
		"DELETE FROM \"symbols\" WHERE scope_id = %ld;", dynamic);

	return db_exec_count_changes(db, text);
}

////////////////////
// [Claude] 0.9.0 6a The definitions an output can export: the symbols the TUs' scopes under the module scope
// (module) define with default or protected visibility (a hidden one stays in the output, ld forces it local), one
// per link name, the names more than one TU defines left out (which one ld takes is not modelled). Appended to
// definitions (struct dynamic_symbol, version NULL). The number of names defined more than once, -1 on failure
long db_lookup_dynamic_definitions(sqlite3 *db, long module, GArray *definitions) {

	sqlite3_stmt	*stmt;
	char		text[1024];
	long		multiple = 0;

	snprintf(text, sizeof(text),
		"SELECT d.name, MIN(d.p_entity_id), MIN(d.e_type_id), MIN(d.e_bind_id), MIN(d.e_visibility_id), COUNT(*)"
		" FROM \"symbols\" d JOIN \"scopes\" s ON s.id = d.scope_id"
		" WHERE s.parent_id = %ld AND s.e_scope_type = 3 AND d.version = ''"
		" GROUP BY d.name HAVING MIN(d.e_visibility_id) IN (0, 3) AND MAX(d.e_visibility_id) IN (0, 3)"
		" ORDER BY d.name;", module);
	if(db_prepare_statement(db, &stmt, text) != SQLITE_OK)
		return -1;

	while(sqlite3_step(stmt) == SQLITE_ROW) {
		if(sqlite3_column_int(stmt, 5) > 1) {
			multiple++;
			continue;
		}

		struct dynamic_symbol symbol = {
			.name		= g_strdup((const char *) sqlite3_column_text(stmt, 0)),
			.entity_id	= sqlite3_column_int64(stmt, 1),
			.type		= sqlite3_column_int(stmt, 2),
			.bind		= sqlite3_column_int(stmt, 3),
			.visibility	= sqlite3_column_int(stmt, 4)
		};

		g_array_append_val(definitions, symbol);
	}
	sqlite3_finalize(stmt);

	return multiple;
}

////////////////////
// [Claude] 0.9.0 6a Export the definitions (struct dynamic_symbol) that have a version (version "" without a version
// script; NULL: not exported) into the dynamic scope. The number exported, -1 on failure
long db_link_dynamic_export(sqlite3 *db, long dynamic, GArray *definitions) {

	sqlite3_stmt	*stmt;
	long		exported = 0;
	int		errors = 0;

	if(db_prepare_statement(db, &stmt,
		"INSERT INTO \"symbols\" (name, version, scope_id, p_entity_id, e_type_id, e_bind_id, e_visibility_id)"
		" VALUES (?,?,?,?,?,?,?);") != SQLITE_OK)
		return -1;

	for(guint i = 0; i < definitions->len; i++) {
		struct dynamic_symbol *symbol = &g_array_index(definitions, struct dynamic_symbol, i);

		if(symbol->version == NULL)
			continue;

		sqlite3_bind_text(stmt, 1, symbol->name, -1, SQLITE_STATIC);
		sqlite3_bind_text(stmt, 2, symbol->version, -1, SQLITE_STATIC);
		sqlite3_bind_int64(stmt, 3, dynamic);
		sqlite3_bind_int64(stmt, 4, symbol->entity_id);
		sqlite3_bind_int(stmt, 5, symbol->type);
		sqlite3_bind_int(stmt, 6, symbol->bind);
		sqlite3_bind_int(stmt, 7, symbol->visibility);
		if(db_step_done(db, stmt, "an exported symbol"))
			errors++;

		else
			exported++;

	}
	sqlite3_finalize(stmt);

	return errors ? -1 : exported;
}

////////////////////
// [Claude] 0.9.0 6a ld --gc-sections, at the granularity the build compiles at (-ffunction-sections
// -fdata-sections: each function and variable its own section): what the output keeps, into the temporary table
// gc_kept (kind 1 a functions row, 2 a variables row). Roots as bfd_elf_gc_sections (elflink.c): a shared
// library's exported symbols (bfd_elf_gc_mark_dynamic_ref_symbol, the dynamic scope's definitions), the
// constructors and destructors the linker script KEEPs in .init_array/.fini_array, an executable's main (reached
// from the entry symbol through the C runtime, outside the build). From a kept one, every func_ref and var_ref in
// its tree (a function's body, a variable's initializer) keeps its target (op_a: the definition once bound, else the
// stub). Not modelled: SHF_GNU_RETAIN (retain), note sections, named sections kept through __start_/__stop_. The
// number kept, -1 on failure
static long db_link_gc_mark(sqlite3 *db, long dynamic, int is_executable) {

	char text[2048];

	snprintf(text, sizeof(text),
		"DROP TABLE IF EXISTS temp.gc_kept;"
		"CREATE TEMP TABLE gc_kept (kind INTEGER, id INTEGER, PRIMARY KEY (kind, id)) WITHOUT ROWID;"
		"INSERT INTO gc_kept (kind, id)"
		" WITH RECURSIVE kept (kind, id) AS ("
		"  SELECT CASE WHEN e_type_id = 2 THEN 1 ELSE 2 END, p_entity_id FROM \"symbols\""
		"   WHERE scope_id = %ld AND p_entity_id IS NOT NULL"
		"  UNION SELECT 1, id FROM \"functions\" WHERE tu_id IS NOT NULL AND flags & %d"
		"  UNION SELECT 1, id FROM \"functions\" WHERE %d AND tu_id IS NOT NULL AND name = 'main'"
		"  UNION SELECT CASE n.e_node_kind WHEN %d THEN 1 ELSE 2 END, n.op_a"
		"   FROM kept k"
		"   JOIN \"trees\" t ON t.id = CASE k.kind WHEN 1 THEN (SELECT tree_id FROM \"functions\" WHERE id = k.id)"
		"    ELSE (SELECT initializer_id FROM \"variables\" WHERE id = k.id) END"
		"   JOIN \"trees\" n ON n.id BETWEEN t.id AND t.bound_right"
		"   WHERE n.e_node_kind IN (%d, %d) AND n.op_a IS NOT NULL"
		" ) SELECT kind, id FROM kept;",
		dynamic, FN_CONSTRUCTOR | FN_DESTRUCTOR, is_executable, TK_func_ref, TK_func_ref, TK_var_ref);

	return db_exec_count_changes(db, text);
}

////////////////////
// [Claude] 0.9.0 6a Import into the dynamic scope (dynamic) what the static link left undefined and the output
// still references: the module scope's (module) unbound symbols no TU defines, whose stub (the functions or variables row the symbol stands for) code kept by
// --gc-sections reaches (db_link_gc_mark: a reference only dropped code makes is not imported, as ld does not);
// without a definition (p_entity_id NULL) and without a version until it is bound. The number imported, -1 on
// failure; kept: the number of functions and variables --gc-sections keeps
long db_link_dynamic_imports(sqlite3 *db, long module, long dynamic, int is_executable, long *kept) {

	char text[2048];

	*kept = db_link_gc_mark(db, dynamic, is_executable);
	if(*kept < 0)
		return -1;

	snprintf(text, sizeof(text),
		"INSERT OR IGNORE INTO \"symbols\" (name, version, scope_id, p_entity_id, e_type_id, e_bind_id, e_visibility_id)"
		" SELECT u.name, '', %ld, NULL, MIN(u.e_type_id), MIN(u.e_bind_id), MIN(u.e_visibility_id)"
		" FROM \"symbols\" u WHERE u.scope_id = %ld AND u.p_entity_id IS NULL"
		// [Claude] 0.9.0 6b no visibility test: libclang gives a declaration -fvisibility=hidden's visibility, but
		// the compiler applies it to definitions only (an undefined reference in the object stays default)
		"   AND NOT EXISTS (SELECT 1 FROM \"symbols\" d JOIN \"scopes\" s ON s.id = d.scope_id"
		"    WHERE s.parent_id = %ld AND s.e_scope_type = 3 AND d.name = u.name)"
		"   AND (EXISTS (SELECT 1 FROM \"functions\" f JOIN gc_kept g ON g.kind = 1 AND g.id = f.id"
		"         WHERE f.symbol_id = u.id)"
		"    OR EXISTS (SELECT 1 FROM \"variables\" v JOIN gc_kept g ON g.kind = 2 AND g.id = v.id"
		"         WHERE v.symbol_id = u.id))"
		" GROUP BY u.name;"
		"DROP TABLE temp.gc_kept;", dynamic, module, module);

	return db_exec_count_changes(db, text);
}

////////////////////
// [Claude] 0.9.0 6b Bind the dynamic scope's (dynamic) imports still unbound to the exports of one needed library
// (file, its TG database; seq, its place among the TG's needed libraries): an import takes the first library in
// link order that exports its name (ld: a shared library's definition resolves an undefined symbol, the first one
// met on the command line), and that export's version. Out of any transaction: a database cannot be attached in
// one. The number bound, -1 on failure
long db_link_dynamic_bind(sqlite3 *db, long dynamic, const char *file, int seq) {

	char	*text;
	long	bound;

	text = sqlite3_mprintf("ATTACH DATABASE %Q AS needed;", file);
	if(db_exec(db, text) != SQLITE_OK) {
		sqlite3_free(text);
		return -1;
	}
	sqlite3_free(text);

	text = sqlite3_mprintf(
		"BEGIN;"
		"INSERT INTO \"dynamic_bindings\" (symbol_id, needed_seq, provider_symbol_id)"
		" SELECT i.id, %d, MIN(p.id) FROM \"symbols\" i"
		" JOIN needed.\"symbols\" p ON p.name = i.name AND p.p_entity_id IS NOT NULL"
		" JOIN needed.\"scopes\" ps ON ps.id = p.scope_id AND ps.e_scope_type = 1"
		" WHERE i.scope_id = %ld AND i.p_entity_id IS NULL"
		"  AND NOT EXISTS (SELECT 1 FROM \"dynamic_bindings\" b WHERE b.symbol_id = i.id)"
		" GROUP BY i.id;"
		"UPDATE \"symbols\" SET version = (SELECT p.version FROM \"dynamic_bindings\" b"
		"  JOIN needed.\"symbols\" p ON p.id = b.provider_symbol_id WHERE b.symbol_id = \"symbols\".id)"
		" WHERE id IN (SELECT symbol_id FROM \"dynamic_bindings\" WHERE needed_seq = %d);"
		"COMMIT;", seq, dynamic, seq);
	bound = db_exec(db, text) == SQLITE_OK ? sqlite3_changes(db) : -1;
	sqlite3_free(text);
	if(bound < 0)
		db_exec(db, "ROLLBACK;");

	db_exec(db, "DETACH DATABASE needed;");

	return bound;
}
