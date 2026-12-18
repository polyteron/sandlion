// [Claude] 0.9.0 5d db_link.c: the link side of the consumer interface (db/sandlion.h): binding a TG's undefined
// symbols to definitions and pointing references through bound stubs at them, and undoing that. Was the SQL of
// link.c, which now only orders these calls (link_static); a later dynamic link uses the same calls
//
// db_link_undo ── db_exec_count_changes ── db_exec
// db_link_bind_symbols ── db_exec_count_changes
// db_link_function_references ── db_exec_count_changes
// db_link_variable_references ── db_exec_count_changes
// db_count_multiply_defined ── db_prepare_statement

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
