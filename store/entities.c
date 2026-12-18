// [Claude] 0.9.0 5e.2 entities.c (store layer): source locations, declarations, variables, scopes, symbols, stubs,
// builtins and the references the trees name; and the TU's rows by declaration USR (row_record, row_lookup). The
// libclang side (entities.c) reads the cursors and fills struct declaration, variable, symbol and stub
//
// location_store ── cxfile_lookup_file_id, db_lookup_location, db_insert_location
// declaration_store ── db_insert_declaration
// shared_function_declaration_store ── db_lookup_shared_func_decl, declaration_store
// variable_store
// ├── db_lookup_shared_var_decl
// ├── declaration_store
// ├── db_insert_variable
// └── db_set_declaration_definition
// scope_store ── db_lookup_scope, db_insert_scope
// symbol_store ── db_lookup_symbol, db_insert_symbol
// entity_set_symbol ── db_set_entity_symbol
// stub_store
// ├── symbol_store
// ├── db_lookup_stub
// ├── declaration_store
// ├── db_insert_stub_function / db_insert_variable, entity_set_symbol
// └── db_set_declaration_definition
// builtin_store ── db_lookup_builtin, db_insert_stub_function
// reference_store ── db_set_reference
// row_record, row_lookup

#include<stdio.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "collector.h"

////////////////////
// A source_locations id (file, line, col of an expansion location), found or added; NONE when it cannot be added.
// Was db_resolve_location
long location_store(struct collector *coll, CXFile file, unsigned int line, unsigned int col) {

	long file_id = cxfile_lookup_file_id(coll, file);
	long id = db_lookup_location(coll, file_id, line, col);

	if(id == NONE)
		id = db_insert_location(coll, file_id, line, col);

	return id;
}

////////////////////
// A declaration's row; a declaration without a location gets 0 (entities.c decl_add did this). NONE when it cannot
// be added
long declaration_store(struct collector *coll, struct declaration *decl) {

	long loc = decl->loc_id == NONE ? 0 : decl->loc_id;

	return db_insert_declaration(coll, decl->kind, decl->definition_id, decl->scope_id, loc, decl->end_id);
}

////////////////////
// [Claude] 0.9.0 step 6.1 The declaration of a header function stored per TU (prototype_id, name): entity space,
// shared by every TU's copy, with no definition (each TU's row points at it), as a header static variable's; the
// one already stored at its location, or a new one. NONE when it cannot be added. Was the store half of entities.c
// shared_function_resolve_declaration
long shared_function_declaration_store(struct collector *coll, struct declaration *decl, long prototype_id, const char *name) {

	long id = NONE;

	if(decl->loc_id != NONE)
		id = db_lookup_shared_func_decl(coll, decl->loc_id, prototype_id, name);

	if(id == NONE)
		id = declaration_store(coll, decl);

	return id;
}

////////////////////
// A variable row and its declaration. A shared one (a header static) takes the declaration already stored at its
// location for its type and name, or adds it with no definition; an own one's declaration is added and gets the
// variable as its definition. Returns the variables id, NONE when it cannot be added. Was the store half of
// entities.c variable_collect
long variable_store(struct collector *coll, struct variable *var) {

	long decl = NONE, id;

	if(var->shared && var->decl.loc_id != NONE)
		decl = db_lookup_shared_var_decl(coll, var->decl.loc_id, var->dtype_id, var->name);

	if(decl == NONE)
		decl = declaration_store(coll, &var->decl);

	if(decl == NONE)
		return NONE;

	id = db_insert_variable(coll, decl, var->dtype_id, var->scope_id, var->name, var->bind, var->store_class, var->init_id);
	if(id != NONE && !var->shared)
		db_set_declaration_definition(coll, decl, id);

	return id;
}

////////////////////
// A scope (its parent, NONE for none; scope_types id; what it binds to, NONE for nothing), found or added; NONE
// when it cannot be added. Was db_resolve_scope
long scope_store(struct collector *coll, long parent_id, int type, long bind_id) {

	long id = db_lookup_scope(coll, parent_id, type, bind_id);

	if(id == NONE)
		id = db_insert_scope(coll, parent_id, type, bind_id);

	return id;
}

////////////////////
// [Claude] 0.9.0 stage 3 A symbol, found by its link name in its scope or added; NONE when it cannot be added. Was
// db_resolve_symbol
long symbol_store(struct collector *coll, struct symbol *sym) {

	long id = db_lookup_symbol(coll, sym->name, sym->scope_id);

	if(id == NONE)
		id = db_insert_symbol(coll, sym->name, sym->scope_id, sym->entity_id, sym->type, sym->bind, sym->visibility);

	return id;
}

////////////////////
// [Claude] 0.9.0 stage 3 A function's or variable's symbol (kind DK_function or DK_variable)
void entity_set_symbol(struct collector *coll, int kind, long entity_id, long symbol_id) {

	db_set_entity_symbol(coll, kind, entity_id, symbol_id);
}

////////////////////
// [Claude] 0.9.0 stage 3 A stub: the one already stored for its symbol, declaration location and type, or a new one
// with its declaration (entity space, the stub its definition) and, for a variable, its symbol set (a function's
// is in its row). NONE when its symbol or location is missing or it cannot be added. Was the store half of
// entities.c stub_collect
long stub_store(struct collector *coll, struct stub *stub) {

	long symbol = symbol_store(coll, &stub->symbol);

	if(symbol == NONE || stub->decl.loc_id == NONE)
		return NONE;

	long found = db_lookup_stub(coll, stub->decl.kind, symbol, stub->decl.loc_id, stub->type_id);

	if(found != NONE)
		return found;

	long decl = declaration_store(coll, &stub->decl);
	long id = NONE;

	if(decl != NONE && stub->decl.kind == DK_function) {
		id = db_insert_stub_function(coll, stub->type_id, decl, symbol, stub->name, stub->flags);
	}
	else if(decl != NONE) {
		id = db_insert_variable(coll, decl, stub->dtype_id, NONE, stub->name, 0, stub->store_class, NONE);
		if(id != NONE)
			entity_set_symbol(coll, DK_variable, id, symbol);

	}
	if(id != NONE)
		db_set_declaration_definition(coll, decl, id);

	return id;
}

////////////////////
// [Claude] 0.9.0 step 6.3 A compiler builtin's row, one per name and prototype (flags FN_BUILTIN and FN_VARIADIC),
// found or added: no tree, no symbol, no declaration. NONE when it cannot be added. Was the store half of
// entities.c builtin_collect
long builtin_store(struct collector *coll, const char *name, long prototype_id, int flags) {

	long id = db_lookup_builtin(coll, name, prototype_id);

	if(id == NONE)
		id = db_insert_stub_function(coll, prototype_id, NONE, NONE, name, flags);

	return id;
}

////////////////////
// [Claude] 0.9.0 step 6.3 A reference node's row: member 0 op_a (the function, variable, parameter or enum constant),
// member 1 op_b and op_c (the record and the field's index)
void reference_store(struct collector *coll, long node, int member, long value_a, long value_b) {

	db_set_reference(coll, node, member, value_a, value_b);
}

////////////////////
// [Claude] 0.9.0 step 6.3 A row of the TU by its declaration's USR under a prefix ("U:" a function, variable or
// parameter, "S:" a stub, "B:" a builtin); nothing for NONE or a declaration without a USR
void row_record(struct collector *coll, const char *prefix, CXCursor cursor, long id) {

	CXString	cxusr = clang_getCursorUSR(cursor);
	const char	*usr = clang_getCString(cxusr);

	if(id != NONE && usr && *usr)
		g_hash_table_replace(coll->store->rows, g_strconcat(prefix, usr, NULL), GSIZE_TO_POINTER((gsize) id));

	clang_disposeString(cxusr);
}

////////////////////
// [Claude] 0.9.0 step 6.3 The row recorded for a declaration under a prefix, NONE when there is none
long row_lookup(struct collector *coll, const char *prefix, CXCursor cursor) {

	CXString	cxusr = clang_getCursorUSR(cursor);
	char		*key = g_strconcat(prefix, clang_getCString(cxusr), NULL);
	gpointer	value;
	long		id = NONE;

	if(g_hash_table_lookup_extended(coll->store->rows, key, NULL, &value))
		id = (long) GPOINTER_TO_SIZE(value);

	g_free(key);
	clang_disposeString(cxusr);

	return id;
}
