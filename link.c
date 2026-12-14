#include<stdio.h>
#include<glib.h>
#include<sqlite3.h>
#include<clang-c/Index.h>

#include "sapling.h"

// [Claude] 0.9.0 step 7 Static link within a TG: what ld does with the TG's own objects.
//
// Each undefined symbol in module scope is bound (p_entity_id) to the definition of the same link name and type
// that exactly one TU of the TG has (a defined symbol in its TU scope). A var_ref or func_ref on a stub whose
// symbol is bound then points at the definition: op_a the definition, op_b the stub it went through. op_b is what
// makes it undoable: unlinking puts op_a back from op_b.
//
// The pass runs at the end of every run, and first undoes the previous one: every linked reference back to its
// stub, every module-scope binding cleared. A re-collected TU (sapling -f) removes its definitions, and the
// references other TUs had linked to them go back to their stubs here before linking again; nothing dangles and
// nothing needs recording elsewhere.
// A link name more than one TU defines is left unbound and counted: weak and alias are not tokenized yet, so which
// definition ld would take is not known.
//
// static_link
// ├── sql_exec
// └── changes

////////////////////
// Run one statement on the database, the number of rows it changed; -1 when it fails
static long changes(sqlite3 *db, const char *text) {

	if(sql_exec(db, text) != SQLITE_OK)
		return -1;

	return sqlite3_changes(db);
}

////////////////////
// Unlink, then link the TG again. 0 on success
int static_link(struct collector *coll) {

	char	text[1536];
	long	module = coll->module_scope_id;
	long	unlinked, bound, functions, variables, multiple;

	if(module == NONE || sql_exec(coll->db, "BEGIN;") != SQLITE_OK)
		return 1;

	// undo the previous link: references back to their stubs, bindings cleared
	unlinked = changes(coll->db,
		"UPDATE \"trees\" SET op_a = op_b, op_b = NULL WHERE e_node_kind IN (0x28, 0x2A) AND op_b IS NOT NULL;");
	snprintf(text, sizeof(text), "UPDATE \"symbols\" SET p_entity_id = NULL WHERE scope_id = %ld;", module);
	changes(coll->db, text);

	// bind: one definition of the link name and type among the TG's TUs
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
	bound = changes(coll->db, text);

	// references through a bound stub: op_b keeps the stub, op_a takes the definition
	functions = changes(coll->db,
		"UPDATE \"trees\" SET op_b = op_a, op_a = ("
		"  SELECT s.p_entity_id FROM \"functions\" f JOIN \"symbols\" s ON s.id = f.symbol_id WHERE f.id = trees.op_a)"
		" WHERE e_node_kind = 0x2A AND op_b IS NULL AND op_a IN ("
		"  SELECT f.id FROM \"functions\" f JOIN \"symbols\" s ON s.id = f.symbol_id"
		"   WHERE f.tree_id IS NULL AND f.flags & 4 = 0 AND s.p_entity_id IS NOT NULL);");
	variables = changes(coll->db,
		"UPDATE \"trees\" SET op_b = op_a, op_a = ("
		"  SELECT s.p_entity_id FROM \"variables\" v JOIN \"symbols\" s ON s.id = v.symbol_id WHERE v.id = trees.op_a)"
		" WHERE e_node_kind = 0x28 AND op_b IS NULL AND op_a IN ("
		"  SELECT v.id FROM \"variables\" v JOIN \"symbols\" s ON s.id = v.symbol_id"
		"   WHERE v.scope_id IS NULL AND s.p_entity_id IS NOT NULL);");

	// link names more than one TU defines, left unbound
	sqlite3_stmt *stmt;
	multiple = -1;
	snprintf(text, sizeof(text),
		"SELECT COUNT(*) FROM \"symbols\" u WHERE u.scope_id = %ld AND ("
		"  SELECT COUNT(*) FROM \"symbols\" d JOIN \"scopes\" s ON s.id = d.scope_id"
		"   WHERE s.parent_id = %ld AND s.e_scope_type = 3 AND d.name = u.name AND d.version = u.version) > 1;",
		module, module);
	if(sqlite3_prepare_v2(coll->db, text, -1, &stmt, NULL) == SQLITE_OK) {
		if(sqlite3_step(stmt) == SQLITE_ROW)
			multiple = sqlite3_column_int64(stmt, 0);
		sqlite3_finalize(stmt);
	}

	if(unlinked < 0 || bound < 0 || functions < 0 || variables < 0 || multiple < 0) {
		sql_exec(coll->db, "ROLLBACK;");
		fprintf(stderr, "static link failed\n");
		return 1;
	}
	sql_exec(coll->db, "COMMIT;");

	fprintf(stderr, "static link: %ld symbols bound, %ld function and %ld variable references linked, "
		"%ld link names defined more than once left unbound\n", bound, functions, variables, multiple);

	return 0;
}
