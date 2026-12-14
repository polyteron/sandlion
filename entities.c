// [Claude] 0.9.0 stage 2 entities: declarations, variables, function and block scopes
//
// Declarations are kept only for what is defined or referenced. A function's locals are in its function scope
// (the outermost block's, with the parameters, as C11 has it) or in a block scope; a block gets a scope only when
// it binds variables, as GCC keeps its BLOCKs. bind_id is the block node that bounds an automatic variable's
// lifetime (GCC's BIND_EXPR), 0 for a variable not bound to a block; e_store_class gives its storage space.
//
// declare ── location_of ── sql_location
//         └─ sql_insert_declaration
// store_class
// collect_variable
// ├── type_of_decl
// ├── store_class
// ├── location_of
// ├── sql_find_shared_var_decl
// ├── declare
// ├── sql_insert_variable
// └── sql_set_declaration_definition
// shared_function_declaration [Claude] 0.9.0 step 6.1
// ├── location_of
// ├── sql_find_shared_func_decl
// └── declare
// collect_locals
// ├── decl_binds ── var_visitor
// ├── sql_scope
// └── collect_variable (local_visitor)
// define_symbol [Claude] 0.9.0 stage 3
// ├── link_name
// ├── symbol_type
// ├── symbol_visibility
// ├── sql_symbol
// └── sql_set_entity_symbol
// resolve_references [Claude] 0.9.0 step 6.3
// ├── field_visitor
// ├── type_id
// ├── sql_named_of_dtype / sql_enum_constant / sql_set_reference
// └── reference_row
//     ├── row_lookup
//     ├── collect_builtin
//     │   ├── row_lookup / row_record
//     │   ├── sql_prototype_of / type_of_decl
//     │   └── sql_find_builtin / sql_insert_stub_function
//     └── collect_stub
// collect_stub [Claude] 0.9.0 stage 3
// ├── link_name, symbol_type, symbol_visibility, sql_symbol
// ├── location_of, type_of_decl, sql_prototype_of
// ├── sql_find_stub
// ├── declare
// ├── sql_insert_stub_function / sql_insert_variable, sql_set_entity_symbol
// └── sql_set_declaration_definition

#include<stdio.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "sapling.h"

////////////////////
// source_locations id of a location, by its expansion location; NONE outside any file
static long location_of(struct collector *coll, CXSourceLocation location) {

	CXFile		file;
	unsigned int	line, col, offset;

	clang_getExpansionLocation(location, &file, &line, &col, &offset);
	if(file == NULL)
		return NONE;

	return sql_location(coll, file_id_for(coll, file), line, col);
}

////////////////////
// A declaration of a cursor: declaration_kinds id, scope (NONE in entity space), definition (NONE for none yet);
// its location is the cursor's, its range end the end of the cursor's extent. NONE when it cannot be added
long declare(struct collector *coll, int kind, CXCursor cursor, long scope_id, long definition_id) {

	long loc = location_of(coll, clang_getCursorLocation(cursor));
	long end = location_of(coll, clang_getRangeEnd(clang_getCursorExtent(cursor)));

	if(loc == NONE)
		loc = 0;

	return sql_insert_declaration(coll, kind, definition_id, scope_id, loc, end);
}

////////////////////
// e_store_class of a variable: storage class, thread-local ones apart (GCC: TREE_STATIC, DECL_EXTERNAL,
// DECL_THREAD_LOCAL_P)
int store_class(CXCursor cursor) {

	enum CX_StorageClass sc = clang_Cursor_getStorageClass(cursor);

	if(clang_getCursorTLSKind(cursor) != CXTLS_None)
		return sc == CX_SC_Static ? 6 : sc == CX_SC_Extern ? 7 : 4;

	switch(sc) {
		case CX_SC_Register:	return 1;
		case CX_SC_Static:	return 2;
		case CX_SC_Extern:	return 3;
		default:		return 0;
	}
}

////////////////////
// A variable row and its declaration. shared: a header static variable, whose declaration is entity space
// (shared by the TUs that use it, definition_id NULL) while each TU has its own row (its own object).
// Returns the variables id, NONE when it cannot be added
// [Claude] 0.9.0 step 6.2 init_id: the initializer's tree node id, NONE for none
long collect_variable(struct collector *coll, CXCursor cursor, long scope_id, long bind, int shared, long init_id) {

	CXString	cxname = clang_getCursorSpelling(cursor);
	const char	*name = clang_getCString(cxname);
	long		dtype_id = type_of_decl(coll, cursor);
	long		decl = NONE, var;

	if(shared) {
		long loc = location_of(coll, clang_getCursorLocation(cursor));
		if(loc != NONE)
			decl = sql_find_shared_var_decl(coll, loc, dtype_id, name);
		if(decl == NONE)
			decl = declare(coll, DK_variable, cursor, NONE, NONE);
	}
	else {
		decl = declare(coll, DK_variable, cursor, scope_id, NONE);
	}

	var = (decl == NONE) ? NONE : sql_insert_variable(coll, decl, dtype_id, scope_id, name, bind, store_class(cursor), init_id);
	if(var != NONE && !shared)
		sql_set_declaration_definition(coll, decl, var);

	clang_disposeString(cxname);

	return var;
}

////////////////////
// [Claude] 0.9.0 step 6.1 The declaration of a header function stored per TU: entity space, shared by every TU's
// copy, with no definition (each TU's row points at it), as a header static variable's; NONE when it cannot be
// added
long shared_function_declaration(struct collector *coll, CXCursor cursor, long prototype_id, const char *name) {

	long loc = location_of(coll, clang_getCursorLocation(cursor));
	long decl = NONE;

	if(loc != NONE)
		decl = sql_find_shared_func_decl(coll, loc, prototype_id, name);
	if(decl == NONE)
		decl = declare(coll, DK_function, cursor, NONE, NONE);

	return decl;
}

////////////////////
static enum CXChildVisitResult var_visitor(CXCursor cursor, CXCursor parent, CXClientData data) {

	if(clang_getCursorKind(cursor) == CXCursor_VarDecl) {
		*(int *) data = 1;
		return CXChildVisit_Break;
	}

	return CXChildVisit_Continue;
}

////////////////////
// Whether a declaration statement declares a variable (it can declare only types)
static int decl_binds(CXCursor decl_stmt) {

	int binds = 0;

	clang_visitChildren(decl_stmt, &var_visitor, &binds);

	return binds;
}

////////////////////
struct local_visit {
	struct collector	*coll;
	long			scope_id;
	long			block_node;	// the binding block's tree node id
	struct function_data	*fd;		// [Claude] 0.9.0 step 6.2 its initializers (fd->inits), node ids from base
	long			base;
};

////////////////////
static enum CXChildVisitResult local_visitor(CXCursor cursor, CXCursor parent, CXClientData data) {

	struct local_visit *visit = data;

	if(clang_getCursorKind(cursor) == CXCursor_VarDecl) {
		int  sc = store_class(cursor);
		long bind = (sc == 0 || sc == 1) ? visit->block_node : 0;
		long init = NONE;

		// [Claude] 0.9.0 step 6.2 its initializer's node
		for(unsigned int i = 0; i < visit->fd->inits->len && init == NONE; i++) {
			struct init_site *site = &g_array_index(visit->fd->inits, struct init_site, i);
			if(clang_equalCursors(site->var, cursor) && site->node != NONE)
				init = visit->base + site->node;
		}
		// [Claude] 0.9.0 step 6.3 recorded for the references to fill in
		row_record(visit->coll, "U:", cursor, collect_variable(visit->coll, cursor, visit->scope_id, bind, 0, init));
	}

	return CXChildVisit_Continue;
}

////////////////////
// The locals of a stored function, from its tree (nodes in pre-order, a node's subtree runs to its bound_right).
// A declaration belongs to its nearest enclosing block or for (a for's init declaration binds in the for); the
// body's own block is the function scope. base is the function's tree_id: a node's id is base + its index
void collect_locals(struct collector *coll, struct function_data *fd, long function_scope, long base) {

	unsigned int	n = fd->nodes->len;
	long		*owner = g_new(long, n);		// decl node -> its container, NONE for other nodes
	int		*binds = g_new0(int, n);		// container binds variables
	long		*scope = g_new(long, n);		// container's scope, its own or the nearest one around it
	long		*stack = g_new(long, n + 1);
	int		top = 0;

#define NODE(i)	g_array_index(fd->nodes, struct node, (i))
#define CONTAINER(i)	(NODE(i).kind == TK_block || NODE(i).kind == TK_for)

	// which containers bind variables, and each declaration's container
	for(unsigned int i = 0; i < n; i++) {
		while(top > 0 && NODE(stack[top - 1]).bound_right < (long) i)
			top--;

		owner[i] = NONE;
		if(NODE(i).kind == TK_decl && top > 0 && decl_binds(NODE(i).cursor)) {
			owner[i] = stack[top - 1];
			binds[owner[i]] = 1;
		}
		if(CONTAINER(i))
			stack[top++] = i;
	}

	// a scope for each container that binds, under the nearest one around it; the body's block is the function's
	top = 0;
	for(unsigned int i = 0; i < n; i++) {
		while(top > 0 && NODE(stack[top - 1]).bound_right < (long) i)
			top--;

		if(!CONTAINER(i))
			continue;

		long outer = top > 0 ? scope[stack[top - 1]] : function_scope;

		if(i == 0)
			scope[i] = function_scope;
		else if(binds[i])
			scope[i] = sql_scope(coll, outer, ST_block, base + i);
		else
			scope[i] = outer;
		stack[top++] = i;
	}

	// the variables
	for(unsigned int i = 0; i < n; i++) {
		if(owner[i] == NONE || scope[owner[i]] == NONE)
			continue;

		struct local_visit visit = { coll, scope[owner[i]], base + owner[i], fd, base };
		clang_visitChildren(NODE(i).cursor, &local_visitor, &visit);
	}

#undef CONTAINER
#undef NODE

	g_free(owner);
	g_free(binds);
	g_free(scope);
	g_free(stack);

	return;
}

////////////////////
// [Claude] 0.9.0 stage 3 The link name of a function or variable, g_free() it: the name the linker sees, an asm
// label applied (libclang marks a label that skips the platform's prefix with a leading \\1, dropped here)
static char * link_name(CXCursor cursor) {

	CXString	cxname = clang_Cursor_getMangling(cursor);
	const char	*name = clang_getCString(cxname);
	char		*copy;

	if(name == NULL || *name == '\0') {
		clang_disposeString(cxname);
		cxname = clang_getCursorSpelling(cursor);
		name = clang_getCString(cxname);
	}
	copy = g_strdup(name[0] == '\1' ? name + 1 : name);
	clang_disposeString(cxname);

	return copy;
}

////////////////////
// [Claude] 0.9.0 stage 3 e_sym_type: FUNC for a function, TLS for a thread-local variable, OBJECT otherwise
static int symbol_type(CXCursor cursor) {

	if(clang_getCursorKind(cursor) == CXCursor_FunctionDecl)
		return 2;
	if(clang_getCursorTLSKind(cursor) != CXTLS_None)
		return 6;

	return 1;
}

////////////////////
// [Claude] 0.9.0 stage 3 e_sym_visibility of a declaration's visibility attribute
static int symbol_visibility(CXCursor cursor) {

	switch(clang_getCursorVisibility(cursor)) {
		case CXVisibility_Hidden:	return 2;
		case CXVisibility_Protected:	return 3;
		default:			return 0;
	}
}

////////////////////
// [Claude] 0.9.0 stage 3 The symbol of a function or variable the TU defines, when it has external linkage: in the
// TU's scope (an object file's .symtab), bound to its row
void define_symbol(struct collector *coll, CXCursor cursor, long entity_id) {

	if(entity_id == NONE || clang_getCursorLinkage(cursor) != CXLinkage_External)
		return;

	int	kind = clang_getCursorKind(cursor) == CXCursor_FunctionDecl ? DK_function : DK_variable;
	char	*name = link_name(cursor);
	long	symbol = sql_symbol(coll, name, coll->tu_scope_id, entity_id, symbol_type(cursor), 1, symbol_visibility(cursor));

	if(symbol != NONE)
		sql_set_entity_symbol(coll, kind, entity_id, symbol);
	g_free(name);

	return;
}

////////////////////
// [Claude] 0.9.0 stage 3 A stub for an extern the TU references but does not define: a function or variable with no
// authority and no body, entity space, one per (declaration, symbol), shared by every TU that references it. Its
// symbol is undefined, in module scope, shared by the TG's TUs. The declaration is the first one the TU saw.
// Once per TU; none for a compiler builtin
// [Claude] 0.9.0 step 6.3 returns the stub's id (NONE for a builtin or one that cannot be added), recorded as
// "S:" for the references to fill in
long collect_stub(struct collector *coll, CXCursor cursor) {

	CXCursor	canonical = clang_getCanonicalCursor(cursor);
	CXString	cxusr = clang_getCursorUSR(canonical);
	char		*key = g_strconcat("stub:", clang_getCString(cxusr), NULL);

	clang_disposeString(cxusr);

	// [Claude] a compiler builtin (__builtin_fabs, __builtin_va_start) is no symbol: the compiler expands it, and its
	// implicit declaration sits at each TU's first use
	CXString cxspell = clang_getCursorSpelling(canonical);
	int builtin = g_str_has_prefix(clang_getCString(cxspell), "__builtin_");
	clang_disposeString(cxspell);
	if(builtin) {
		g_free(key);
		return NONE;
	}

	if(g_hash_table_contains(coll->queued, key)) {
		g_free(key);
		return row_lookup(coll, "S:", canonical);
	}
	g_hash_table_add(coll->queued, key);

	int		kind = clang_getCursorKind(canonical) == CXCursor_FunctionDecl ? DK_function : DK_variable;
	char		*lname = link_name(canonical);
	long		symbol = sql_symbol(coll, lname, coll->module_scope_id, NONE, symbol_type(canonical), 1,
				symbol_visibility(canonical));
	long		loc = location_of(coll, clang_getCursorLocation(canonical));
	long		dtype_id = type_of_decl(coll, canonical);
	long		type_id = kind == DK_function ? sql_prototype_of(coll, dtype_id) : dtype_id;
	CXString	cxname = clang_getCursorSpelling(canonical);

	g_free(lname);
	long found = (symbol == NONE || loc == NONE) ? NONE : sql_find_stub(coll, kind, symbol, loc, type_id);
	if(symbol == NONE || loc == NONE || found != NONE) {
		row_record(coll, "S:", canonical, found);
		clang_disposeString(cxname);
		return found;
	}

	long decl = declare(coll, kind, canonical, NONE, NONE);
	long stub = NONE;

	if(decl != NONE && kind == DK_function) {
		int flags = clang_isFunctionTypeVariadic(clang_getCursorType(canonical)) ? FN_VARIADIC : 0;
		stub = sql_insert_stub_function(coll, type_id, decl, symbol, clang_getCString(cxname), flags);
	}
	else if(decl != NONE) {
		stub = sql_insert_variable(coll, decl, dtype_id, NONE, clang_getCString(cxname), 0, store_class(canonical), NONE);
		if(stub != NONE)
			sql_set_entity_symbol(coll, DK_variable, stub, symbol);
	}
	if(stub != NONE)
		sql_set_declaration_definition(coll, decl, stub);
	row_record(coll, "S:", canonical, stub);

	clang_disposeString(cxname);

	return stub;
}

////////////////////
// [Claude] 0.9.0 step 6.3 A row of the TU by its declaration's USR under a prefix ("U:" a function, variable or
// parameter, "S:" a stub); nothing for NONE or a declaration without a USR
void row_record(struct collector *coll, const char *prefix, CXCursor cursor, long id) {

	CXString	cxusr = clang_getCursorUSR(cursor);
	const char	*usr = clang_getCString(cxusr);

	if(id != NONE && usr && *usr)
		g_hash_table_replace(coll->rows, g_strconcat(prefix, usr, NULL), GSIZE_TO_POINTER((gsize) id));
	clang_disposeString(cxusr);
}

////////////////////
// [Claude] 0.9.0 step 6.3 The row recorded for a declaration under a prefix, NONE when there is none
long row_lookup(struct collector *coll, const char *prefix, CXCursor cursor) {

	CXString	cxusr = clang_getCursorUSR(cursor);
	char		*key = g_strconcat(prefix, clang_getCString(cxusr), NULL);
	gpointer	value;
	long		id = NONE;

	if(g_hash_table_lookup_extended(coll->rows, key, NULL, &value))
		id = (long) GPOINTER_TO_SIZE(value);
	g_free(key);
	clang_disposeString(cxusr);

	return id;
}

////////////////////
// [Claude] 0.9.0 step 6.3 A field's index in its record: its place among the fields clang_Type_visitFields gives,
// the implicit field of an anonymous struct or union member counted, as types.c numbers them (store_field)
struct field_count {
	CXCursor	field;
	int		idx;
	int		found;
};

static enum CXVisitorResult field_visitor(CXCursor cursor, CXClientData data) {

	struct field_count *fc = data;

	if(clang_equalCursors(cursor, fc->field)) {
		fc->found = 1;
		return CXVisit_Break;
	}
	fc->idx++;

	return CXVisit_Continue;
}

////////////////////
// [Claude] 0.9.0 step 6.3 A compiler builtin's row (__builtin_expect, __builtin___memcpy_chk): a function as GCC has
// it (a FUNCTION_DECL of a builtin class), entity space, one per name and prototype, flagged FN_BUILTIN, with no
// tree, no symbol (the compiler expands it, nothing links to it) and no declaration (it is written nowhere).
// Recorded as "B:"
static long collect_builtin(struct collector *coll, CXCursor cursor) {

	CXCursor	canonical = clang_getCanonicalCursor(cursor);
	long		id = row_lookup(coll, "B:", canonical);

	if(id != NONE)
		return id;

	CXString	cxname = clang_getCursorSpelling(canonical);
	const char	*name = clang_getCString(cxname);
	long		prototype_id = sql_prototype_of(coll, type_of_decl(coll, canonical));
	int		flags = FN_BUILTIN | (clang_isFunctionTypeVariadic(clang_getCursorType(canonical)) ? FN_VARIADIC : 0);

	id = sql_find_builtin(coll, name, prototype_id);
	if(id == NONE)
		id = sql_insert_stub_function(coll, prototype_id, NONE, NONE, name, flags);
	row_record(coll, "B:", canonical, id);
	clang_disposeString(cxname);

	return id;
}

////////////////////
// [Claude] 0.9.0 step 6.3 The row a function or variable reference names. In the TU's own trees: the TU's row (its
// own definitions, header static variables, header functions, locals, parameters), a stub for what it only
// declares. In entity-space trees (shared): an external function or variable is always its stub, so the body is
// the same for every TU; static link moves it to the definition. NONE for a builtin, or a function or variable
// with no row (a non-native header's internal one)
static long reference_row(struct collector *coll, CXCursor target, int shared) {

	enum CXCursorKind	kind = clang_getCursorKind(target);
	int			external = clang_getCursorLinkage(target) == CXLinkage_External;
	long			id;

	if(kind == CXCursor_ParmDecl)
		return row_lookup(coll, "U:", target);

	// a compiler builtin, which collect_stub leaves out
	if(kind == CXCursor_FunctionDecl) {
		CXString	cxname = clang_getCursorSpelling(target);
		int		builtin = g_str_has_prefix(clang_getCString(cxname), "__builtin_");

		clang_disposeString(cxname);
		if(builtin)
			return collect_builtin(coll, target);
	}

	// a local, or one of the TU's: the row recorded for it
	if(!external || !shared) {
		id = row_lookup(coll, "U:", target);
		if(id != NONE || !external)
			return id;
	}

	// an external one the TU only declares, or used from an entity-space tree
	return collect_stub(coll, target);
}

////////////////////
// [Claude] 0.9.0 step 6.3 Fill in the references of the trees written in this TU: var_ref, param_ref, func_ref,
// const_ref op_a; member and member_ptr op_b (the record) and op_c (the field's index)
void resolve_references(struct collector *coll) {

	for(unsigned int i = 0; i < coll->pending_refs->len; i++) {
		struct pending_ref	*ref = &g_array_index(coll->pending_refs, struct pending_ref, i);
		enum CXCursorKind	kind = clang_getCursorKind(ref->target);

		if(ref->kind == TK_member || ref->kind == TK_member_ptr) {
			CXCursor		record = clang_getCursorSemanticParent(ref->target);
			struct field_count	fc = { ref->target, 0, 0 };
			long			record_id;

			if(kind != CXCursor_FieldDecl)
				continue;
			clang_Type_visitFields(clang_getCursorType(record), &field_visitor, &fc);
			record_id = sql_named_of_dtype(coll, type_id(coll, clang_getCursorType(record)), 'R');
			if(fc.found && record_id != NONE)
				sql_set_reference(coll, ref->node, 1, record_id, fc.idx);
		}
		else if(kind == CXCursor_EnumConstantDecl) {
			CXCursor	en = clang_getCursorSemanticParent(ref->target);
			long		enum_id = sql_named_of_dtype(coll, type_id(coll, clang_getCursorType(en)), 'E');
			CXString	cxname = clang_getCursorSpelling(ref->target);

			if(enum_id != NONE)
				sql_set_reference(coll, ref->node, 0, sql_enum_constant(coll, enum_id, clang_getCString(cxname)), NONE);
			clang_disposeString(cxname);
		}
		else if(kind == CXCursor_VarDecl || kind == CXCursor_FunctionDecl || kind == CXCursor_ParmDecl) {
			sql_set_reference(coll, ref->node, 0, reference_row(coll, ref->target, ref->shared), NONE);
		}
	}
	g_array_set_size(coll->pending_refs, 0);

	return;
}
