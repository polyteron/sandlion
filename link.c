#include<stdio.h>
#include<string.h>		// [Claude] 0.9.0 6a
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
//
// [Claude] 0.9.0 6a The dynamic scope, after the static link: what the output exports and what it imports.
// A shared library (ld -shared, bfd_link_dll) makes every global definition of its own objects dynamic
// (elflink.c elf_link_add_object_symbols: dynsym), except what its visibility forces local (hidden, internal) and
// what its version scripts hide (_bfd_elf_link_assign_sym_version: bfd_find_version_for_sym, hide); a kept one
// gets its version node. An executable exports only what -E or a shared library it links asks for: not
// modelled yet, it exports nothing here. Both import what the static link left undefined.
//
// link_dynamic ── scope_store, versions_read, db_begin, db_link_dynamic_undo, db_lookup_dynamic_definitions,
// link_assign_versions ── versions_find
// db_link_dynamic_export, db_link_dynamic_imports, db_commit / db_rollback, dynamic_symbols_free,
// link_bind_needed ── db_link_dynamic_bind
//
// [Claude] 0.9.0 6b Then the imports are bound as ld binds them at link time: against the shared libraries the
// link command names (the TG's needed libraries, N lines, in order), the first that exports a name provides it and
// its version (the version the output then requires: its verneed). A needed library outside the build has no
// database: what it provides stays unbound here (libc and the like).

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

////////////////////
// [Claude] 0.9.0 6a Free the names of an array of struct dynamic_symbol, then the array
static void dynamic_symbols_free(GArray *symbols) {

	for(guint i = 0; i < symbols->len; i++)
		g_free(g_array_index(symbols, struct dynamic_symbol, i).name);

	g_array_free(symbols, TRUE);
}

////////////////////
// [Claude] 0.9.0 6a Give each definition of a shared library its version (NULL: not exported) from the version
// nodes (NULL without a version script: every one exported, unversioned)
static void link_assign_versions(GArray *definitions, GPtrArray *nodes) {

	for(guint i = 0; i < definitions->len; i++) {
		struct dynamic_symbol	*symbol = &g_array_index(definitions, struct dynamic_symbol, i);
		struct vers_node	*node;
		int			hide = 0;

		if(nodes == NULL) {
			symbol->version = "";
			continue;
		}

		node = versions_find(nodes, symbol->name, &hide);
		if(hide)
			symbol->version = NULL;

		else
			symbol->version = node != NULL ? node->name : "";

	}
}

////////////////////
// [Claude] 0.9.0 6b Bind the dynamic scope's (dynamic) imports to the TG's needed libraries of the build, in link
// order, each from its TG database in db_dir; a library whose database has not been collected is reported and
// skipped. 0 on success
static int link_bind_needed(struct collector *coll, long dynamic, const char *db_dir) {

	struct tg_spec	*tg = coll->tg;
	long		bound = 0, missing = 0;
	int		failed = 0;

	for(guint i = 0; i < tg->needed->len && !failed; i++) {
		struct tg_link *link = g_ptr_array_index(tg->needed, i);

		if(link->path == NULL || link->path[0] == '\0')
			continue;

		char *file = g_strdup_printf("%s/%s.db", db_dir, link->path);

		if(!g_file_test(file, G_FILE_TEST_EXISTS)) {
			fprintf(stderr, "link_bind_needed() - %s: needed library not collected, its symbols left unbound\n",
				file);
			missing++;
		}
		else {
			long n = db_link_dynamic_bind(coll->db, dynamic, file, i);

			if(n < 0)
				failed = 1;

			else
				bound += n;

		}
		g_free(file);
	}

	if(!failed)
		fprintf(stderr, "dynamic bind: %ld imports bound to needed libraries of the build, %ld libraries not "
			"collected\n", bound, missing);

	return failed;
}

////////////////////
// [Claude] 0.9.0 6a Fill the dynamic scope again: exports (a shared library's), imports; [Claude] 0.9.0 6b then
// bind the imports to the needed libraries (db_dir: the TG databases, NULL without -D). 0 on success
int link_dynamic(struct collector *coll, const char *db_dir) {

	sqlite3		*db = coll->db;
	struct tg_spec	*tg = coll->tg;
	long		module = coll->module_scope_id;
	GPtrArray	*nodes = NULL;
	GArray		*definitions;
	long		removed, multiple = 0, exported = 0, imported, kept = 0;

	if(module == NONE || tg == NULL)
		return 0;

	// an archive is not linked: it has no dynamic symbols
	if(tg->kind == NULL || strcmp(tg->kind, "ar") == 0)
		return 0;

	int is_shared = strcmp(tg->kind, "so") == 0;

	if(is_shared && tg->version_scripts->len > 0) {
		nodes = versions_read(tg->version_scripts);
		if(nodes == NULL)
			return 1;

	}

	long dynamic = scope_store(coll, NONE, ST_dynamic, coll->tg_id);

	if(dynamic == NONE || db_begin(db) != SQLITE_OK) {
		if(nodes != NULL)
			g_ptr_array_free(nodes, TRUE);

		return 1;
	}

	definitions = g_array_new(FALSE, FALSE, sizeof(struct dynamic_symbol));
	removed = db_link_dynamic_undo(db, dynamic);
	if(is_shared && removed >= 0) {
		multiple = db_lookup_dynamic_definitions(db, module, definitions);
		link_assign_versions(definitions, nodes);
		exported = multiple >= 0 ? db_link_dynamic_export(db, dynamic, definitions) : -1;
	}
	imported = removed >= 0 && exported >= 0
		? db_link_dynamic_imports(db, module, dynamic, strcmp(tg->kind, "exe") == 0, &kept) : -1;

	dynamic_symbols_free(definitions);
	if(nodes != NULL)
		g_ptr_array_free(nodes, TRUE);

	if(removed < 0 || multiple < 0 || exported < 0 || imported < 0) {
		db_rollback(db);
		fprintf(stderr, "dynamic link failed\n");
		return 1;
	}
	db_commit(db);

	fprintf(stderr, "dynamic link: %ld symbols exported, %ld imported, %ld link names defined more than once not "
		"exported; --gc-sections keeps %ld functions and variables\n", exported, imported, multiple, kept);

	if(db_dir != NULL && link_bind_needed(coll, dynamic, db_dir)) {		// [Claude] 0.9.0 6b
		fprintf(stderr, "dynamic bind failed\n");
		return 1;
	}

	return 0;
}
