#include<stdio.h>
#include<glib.h>
#include<sqlite3.h>
#include<clang-c/Index.h>

#include "collector.h"

// [Claude] 0.9.0 step 7 Static link within a TG: what ld does with the TG's own objects.
//
// Each undefined symbol in module scope is bound (p_entity_id) to the definition of the same link name and type
// that exactly one TU of the TG has (a defined symbol in its TU scope). A var_ref or func_ref on a stub whose
// symbol is bound then points at the definition: op_a the definition, op_b the stub it went through. op_b is what
// makes it undoable: unlinking puts op_a back from op_b.
//
// The pass runs at the end of every run, and first undoes the previous one: every linked reference back to its
// stub, every module-scope binding cleared. A re-collected TU (sandlion -f) removes its definitions, and the
// references other TUs had linked to them go back to their stubs here before linking again; nothing dangles and
// nothing needs recording elsewhere.
// A link name more than one TU defines is left unbound and counted: weak and alias are not tokenized yet, so which
// definition ld would take is not known.
//
// [Claude] 0.9.0 5d the SQL is in db/db_link.c; link_static orders the calls in one transaction
//
// link_static ── db_begin, db_link_undo, db_link_bind_symbols, db_link_function_references,
// db_link_variable_references, db_count_multiply_defined, db_commit / db_rollback

////////////////////
// Unlink, then link the TG again. 0 on success
int link_static(struct collector *coll) {

	sqlite3	*db = coll->db;
	long	module = coll->module_scope_id;
	long	unlinked, bound, functions, variables, multiple;

	if(module == NONE || db_begin(db) != SQLITE_OK)
		return 1;

	// undo the previous link, then bind and link the references through bound stubs
	unlinked  = db_link_undo(db, module);
	bound     = db_link_bind_symbols(db, module);
	functions = db_link_function_references(db);
	variables = db_link_variable_references(db);
	multiple  = db_count_multiply_defined(db, module);

	if(unlinked < 0 || bound < 0 || functions < 0 || variables < 0 || multiple < 0) {
		db_rollback(db);
		fprintf(stderr, "static link failed\n");
		return 1;
	}
	db_commit(db);

	fprintf(stderr, "static link: %ld symbols bound, %ld function and %ld variable references linked, "
		"%ld link names defined more than once left unbound\n", bound, functions, variables, multiple);

	return 0;
}
