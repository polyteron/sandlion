// [Claude] 0.9.0 stage 2 entities: declarations, variables, function and block scopes
//
// Declarations are kept only for what is defined or referenced. A function's locals are in its function scope
// (the outermost block's, with the parameters, as C11 has it) or in a block scope; a block gets a scope only when
// it binds variables, as GCC keeps its BLOCKs. db_bind_id is the block node that bounds an automatic variable's
// lifetime (GCC's BIND_EXPR), 0 for a variable not bound to a block; e_store_class gives its storage space.
//
// decl_add ── location_resolve_id ── db_resolve_location
//         └─ db_insert_declaration
// store_class
// variable_collect
// ├── get_dtype_from_decl
// ├── cursor_get_store_class
// ├── location_resolve_id
// ├── db_lookup_shared_var_decl
// ├── decl_add
// ├── db_insert_variable
// └── db_set_declaration_definition
// shared_function_resolve_declaration [Claude] 0.9.0 step 6.1
// ├── location_resolve_id
// ├── db_lookup_shared_func_decl
// └── decl_add
// locals_collect
// ├── decl_stmt_has_variable ── visit_var_decl
// ├── db_resolve_scope
// └── variable_collect (visit_local)
// symbol_define [Claude] 0.9.0 stage 3
// ├── cursor_get_link_name
// ├── cursor_get_symbol_type
// ├── cursor_get_symbol_visibility
// ├── db_resolve_symbol
// └── db_set_entity_symbol
// references_resolve [Claude] 0.9.0 step 6.3
// ├── visit_field
// ├── get_dtype_from_cxtype
// ├── db_lookup_user_defined_type_of_dtype / db_lookup_enum_constant / db_set_reference
// └── reference_resolve_row
//     ├── row_lookup
//     ├── cursor_is_builtin
//     ├── builtin_collect
//     │   ├── row_lookup / row_record
//     │   ├── db_lookup_prototype_of_dtype / get_dtype_from_decl
//     │   └── db_lookup_builtin / db_insert_stub_function
//     └── stub_collect
// stub_collect [Claude] 0.9.0 stage 3
// ├── cursor_get_link_name, cursor_get_symbol_type, cursor_get_symbol_visibility, db_resolve_symbol
// ├── location_resolve_id, get_dtype_from_decl, db_lookup_prototype_of_dtype
// ├── db_lookup_stub
// ├── decl_add
// ├── db_insert_stub_function / db_insert_variable, db_set_entity_symbol
// └── db_set_declaration_definition

#include<stdio.h>
#include<string.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "collector.h"

////////////////////
// source_locations id of a location, by its expansion location; NONE outside any file
static long location_resolve_id(struct collector *coll, CXSourceLocation location) {

	CXFile		file;
	unsigned int	line, col, offset;

	clang_getExpansionLocation(location, &file, &line, &col, &offset);
	if(file == NULL)
		return NONE;

	return db_resolve_location(coll, cxfile_lookup_file_id(coll, file), line, col);
}

////////////////////
// A declaration of a cursor: declaration_kinds id, scope (NONE in entity space), definition (NONE for none yet);
// its location is the cursor's, its range end the end of the cursor's extent. NONE when it cannot be added
long decl_add(struct collector *coll, int kind, CXCursor cursor, long scope_id, long definition_id) {

	long loc = location_resolve_id(coll, clang_getCursorLocation(cursor));
	long end = location_resolve_id(coll, clang_getRangeEnd(clang_getCursorExtent(cursor)));

	if(loc == NONE)
		loc = 0;

	return db_insert_declaration(coll, kind, definition_id, scope_id, loc, end);
}

// [Claude] 0.9.0 5b e_store_class ids by libclang storage class: 1 register, 2 static, 3 extern; 0 (none) for the
// rest
static const int store_classes[CX_SC_Register + 1] = {
	[CX_SC_Register]	= 1,
	[CX_SC_Static]		= 2,
	[CX_SC_Extern]		= 3
};

////////////////////
// e_store_class of a variable: storage class, thread-local ones apart (GCC: TREE_STATIC, DECL_EXTERNAL,
// DECL_THREAD_LOCAL_P)
int cursor_get_store_class(CXCursor cursor) {

	enum CX_StorageClass sc = clang_Cursor_getStorageClass(cursor);

	if(clang_getCursorTLSKind(cursor) != CXTLS_None)
		return sc == CX_SC_Static ? 6 : sc == CX_SC_Extern ? 7 : 4;

	return sc >= 0 && sc <= CX_SC_Register ? store_classes[sc] : 0;
}

////////////////////
// A variable row and its declaration. shared: a header static variable, whose declaration is entity space
// (shared by the TUs that use it, definition_id NULL) while each TU has its own row (its own object).
// Returns the variables id, NONE when it cannot be added
// [Claude] 0.9.0 step 6.2 init_id: the initializer's tree node id, NONE for none
long variable_collect(struct collector *coll, CXCursor cursor, long scope_id, long bind, int shared, long init_id) {

	CXString	cxname = clang_getCursorSpelling(cursor);
	const char	*name = clang_getCString(cxname);
	long		dtype_id = get_dtype_from_decl(coll, cursor);
	long		decl = NONE, var;

	if(shared) {
		long loc = location_resolve_id(coll, clang_getCursorLocation(cursor));
		if(loc != NONE)
			decl = db_lookup_shared_var_decl(coll, loc, dtype_id, name);

		if(decl == NONE)
			decl = decl_add(coll, DK_variable, cursor, NONE, NONE);
	}
	else {
		decl = decl_add(coll, DK_variable, cursor, scope_id, NONE);
	}

	var = (decl == NONE) ? NONE : db_insert_variable(coll, decl, dtype_id, scope_id, name, bind, cursor_get_store_class(cursor), init_id);
	if(var != NONE && !shared)
		db_set_declaration_definition(coll, decl, var);

	clang_disposeString(cxname);

	return var;
}

////////////////////
// [Claude] 0.9.0 step 6.1 The declaration of a header function stored per TU: entity space, shared by every TU's
// copy, with no definition (each TU's row points at it), as a header static variable's; NONE when it cannot be
// added
long shared_function_resolve_declaration(struct collector *coll, CXCursor cursor, long prototype_id, const char *name) {

	long loc = location_resolve_id(coll, clang_getCursorLocation(cursor));
	long decl = NONE;

	if(loc != NONE)
		decl = db_lookup_shared_func_decl(coll, loc, prototype_id, name);

	if(decl == NONE)
		decl = decl_add(coll, DK_function, cursor, NONE, NONE);

	return decl;
}

////////////////////
static enum CXChildVisitResult visit_var_decl(CXCursor cursor, CXCursor parent, CXClientData data) {

	if(clang_getCursorKind(cursor) == CXCursor_VarDecl) {
		*(int *) data = 1;
		return CXChildVisit_Break;
	}

	return CXChildVisit_Continue;
}

////////////////////
// Whether a declaration statement declares a variable (it can declare only types)
static int decl_stmt_has_variable(CXCursor decl_stmt) {

	int binds = 0;

	clang_visitChildren(decl_stmt, &visit_var_decl, &binds);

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
static enum CXChildVisitResult visit_local(CXCursor cursor, CXCursor parent, CXClientData data) {

	struct local_visit *visit = data;

	if(clang_getCursorKind(cursor) == CXCursor_VarDecl) {
		int  sc = cursor_get_store_class(cursor);
		long bind = (sc == 0 || sc == 1) ? visit->block_node : 0;
		long init = NONE;

		// [Claude] 0.9.0 step 6.2 its initializer's node
		for(unsigned int i = 0; i < visit->fd->inits->len && init == NONE; i++) {
			struct init_site *site = &g_array_index(visit->fd->inits, struct init_site, i);
			if(clang_equalCursors(site->var, cursor) && site->node != NONE)
				init = visit->base + site->node;
		}
		// [Claude] 0.9.0 step 6.3 recorded for the references to fill in
		row_record(visit->coll, "U:", cursor, variable_collect(visit->coll, cursor, visit->scope_id, bind, 0, init));
	}

	return CXChildVisit_Continue;
}

////////////////////
// The locals of a stored function, from its tree (nodes in pre-order, a node's subtree runs to its bound_right).
// A declaration belongs to its nearest enclosing block or for (a for's init declaration binds in the for); the
// body's own block is the function scope. base is the function's tree_id: a node's id is base + its index
void locals_collect(struct collector *coll, struct function_data *fd, long function_scope, long base) {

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
		if(NODE(i).kind == TK_decl && top > 0 && decl_stmt_has_variable(NODE(i).cursor)) {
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
			scope[i] = db_resolve_scope(coll, outer, ST_block, base + i);
		else
			scope[i] = outer;

		stack[top++] = i;
	}

	// the variables
	for(unsigned int i = 0; i < n; i++) {
		if(owner[i] == NONE || scope[owner[i]] == NONE)
			continue;

		struct local_visit visit = { coll, scope[owner[i]], base + owner[i], fd, base };
		clang_visitChildren(NODE(i).cursor, &visit_local, &visit);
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
static char * cursor_get_link_name(CXCursor cursor) {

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
static int cursor_get_symbol_type(CXCursor cursor) {

	if(clang_getCursorKind(cursor) == CXCursor_FunctionDecl)
		return 2;

	if(clang_getCursorTLSKind(cursor) != CXTLS_None)
		return 6;

	return 1;
}

// [Claude] 0.9.0 5b e_sym_visibility ids by libclang visibility: 2 hidden, 3 protected; 0 (default) for the rest
static const int symbol_visibilities[CXVisibility_Default + 1] = {
	[CXVisibility_Hidden]		= 2,
	[CXVisibility_Protected]	= 3
};

////////////////////
// [Claude] 0.9.0 stage 3 e_sym_visibility of a declaration's visibility attribute
static int cursor_get_symbol_visibility(CXCursor cursor) {

	enum CXVisibilityKind visibility = clang_getCursorVisibility(cursor);

	return visibility >= 0 && visibility <= CXVisibility_Default ? symbol_visibilities[visibility] : 0;
}

////////////////////
// [Claude] 0.9.0 stage 3 The symbol of a function or variable the TU defines, when it has external linkage: in the
// TU's scope (an object file's .symtab), bound to its row
void symbol_define(struct collector *coll, CXCursor cursor, long entity_id) {

	if(entity_id == NONE || clang_getCursorLinkage(cursor) != CXLinkage_External)
		return;

	int	kind = clang_getCursorKind(cursor) == CXCursor_FunctionDecl ? DK_function : DK_variable;
	char	*name = cursor_get_link_name(cursor);
	long	symbol = db_resolve_symbol(coll, name, coll->tu_scope_id, entity_id, cursor_get_symbol_type(cursor), 1, cursor_get_symbol_visibility(cursor));

	if(symbol != NONE)
		db_set_entity_symbol(coll, kind, entity_id, symbol);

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
long stub_collect(struct collector *coll, CXCursor cursor) {

	CXCursor	canonical = clang_getCanonicalCursor(cursor);
	CXString	cxusr = clang_getCursorUSR(canonical);
	char		*key = g_strconcat("stub:", clang_getCString(cxusr), NULL);

	clang_disposeString(cxusr);

	// [Claude] a compiler builtin (__builtin_fabs, __builtin_va_start) is no symbol: the compiler expands it, and its
	// implicit declaration sits at each TU's first use ([Claude] 0.9.0 step 8: cursor_is_builtin, __atomic_*, __sync_* too)
	if(cursor_is_builtin(canonical)) {
		g_free(key);
		return NONE;
	}

	if(g_hash_table_contains(coll->queued, key)) {
		g_free(key);
		return row_lookup(coll, "S:", canonical);
	}
	g_hash_table_add(coll->queued, key);

	int		kind = clang_getCursorKind(canonical) == CXCursor_FunctionDecl ? DK_function : DK_variable;
	char		*lname = cursor_get_link_name(canonical);
	long		symbol = db_resolve_symbol(coll, lname, coll->module_scope_id, NONE, cursor_get_symbol_type(canonical), 1,
				cursor_get_symbol_visibility(canonical));
	long		loc = location_resolve_id(coll, clang_getCursorLocation(canonical));
	long		dtype_id = get_dtype_from_decl(coll, canonical);
	long		type_id = kind == DK_function ? db_lookup_prototype_of_dtype(coll, dtype_id) : dtype_id;
	CXString	cxname = clang_getCursorSpelling(canonical);

	g_free(lname);
	long found = (symbol == NONE || loc == NONE) ? NONE : db_lookup_stub(coll, kind, symbol, loc, type_id);
	if(symbol == NONE || loc == NONE || found != NONE) {
		row_record(coll, "S:", canonical, found);
		clang_disposeString(cxname);
		return found;
	}

	long decl = decl_add(coll, kind, canonical, NONE, NONE);
	long stub = NONE;

	if(decl != NONE && kind == DK_function) {
		int flags = clang_isFunctionTypeVariadic(clang_getCursorType(canonical)) ? FN_VARIADIC : 0;
		stub = db_insert_stub_function(coll, type_id, decl, symbol, clang_getCString(cxname), flags);
	}
	else if(decl != NONE) {
		stub = db_insert_variable(coll, decl, dtype_id, NONE, clang_getCString(cxname), 0, cursor_get_store_class(canonical), NONE);
		if(stub != NONE)
			db_set_entity_symbol(coll, DK_variable, stub, symbol);
	}
	if(stub != NONE)
		db_set_declaration_definition(coll, decl, stub);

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
// the implicit field of an anonymous struct or union member counted, as types.c numbers them (field_store)
struct field_count {
	CXCursor	field;
	int		idx;
	int		found;
};

static enum CXVisitorResult visit_field(CXCursor cursor, CXClientData data) {

	struct field_count *fc = data;

	if(clang_equalCursors(cursor, fc->field)) {
		fc->found = 1;
		return CXVisit_Break;
	}
	fc->idx++;

	return CXVisit_Continue;
}

////////////////////
// [Claude] 0.9.0 step 8 Whether a function declaration is a compiler builtin: a __builtin_ name, or a declaration
// nobody wrote. Clang declares a builtin implicitly at its first use (__atomic_thread_fence, __sync_synchronize):
// that declaration's extent is the name alone, where any written declaration's runs from its type. (An undeclared
// function is an error in C99 and later, so nothing else is declared implicitly.)
int cursor_is_builtin(CXCursor decl) {

	CXString	cxname = clang_getCursorSpelling(decl);
	const char	*name = clang_getCString(cxname);
	size_t		len = strlen(name);
	int		builtin = g_str_has_prefix(name, "__builtin_");
	CXSourceRange	extent = clang_getCursorExtent(decl);
	unsigned int	start, end, at;

	clang_disposeString(cxname);
	if(builtin || clang_getCursorKind(decl) != CXCursor_FunctionDecl)
		return builtin;

	clang_getSpellingLocation(clang_getRangeStart(extent), NULL, NULL, NULL, &start);
	clang_getSpellingLocation(clang_getRangeEnd(extent), NULL, NULL, NULL, &end);
	clang_getSpellingLocation(clang_getCursorLocation(decl), NULL, NULL, NULL, &at);

	return len > 0 && start == at && end - start == len;
}

////////////////////
// [Claude] 0.9.0 step 6.3 A compiler builtin's row (__builtin_expect, __builtin___memcpy_chk): a function as GCC has
// it (a FUNCTION_DECL of a builtin class), entity space, one per name and prototype, flagged FN_BUILTIN, with no
// tree, no symbol (the compiler expands it, nothing links to it) and no declaration (it is written nowhere).
// Recorded as "B:"
static long builtin_collect(struct collector *coll, CXCursor cursor) {

	CXCursor	canonical = clang_getCanonicalCursor(cursor);
	long		id = row_lookup(coll, "B:", canonical);

	if(id != NONE)
		return id;

	CXString	cxname = clang_getCursorSpelling(canonical);
	const char	*name = clang_getCString(cxname);
	long		prototype_id = db_lookup_prototype_of_dtype(coll, get_dtype_from_decl(coll, canonical));
	int		flags = FN_BUILTIN | (clang_isFunctionTypeVariadic(clang_getCursorType(canonical)) ? FN_VARIADIC : 0);

	id = db_lookup_builtin(coll, name, prototype_id);
	if(id == NONE)
		id = db_insert_stub_function(coll, prototype_id, NONE, NONE, name, flags);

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
static long reference_resolve_row(struct collector *coll, CXCursor target, int shared) {

	enum CXCursorKind	kind = clang_getCursorKind(target);
	int			external = clang_getCursorLinkage(target) == CXLinkage_External;
	long			id;

	if(kind == CXCursor_ParmDecl)
		return row_lookup(coll, "U:", target);

	// a compiler builtin, which stub_collect leaves out
	CXCursor canonical = clang_getCanonicalCursor(target);

	if(kind == CXCursor_FunctionDecl && cursor_is_builtin(canonical))
		return builtin_collect(coll, target);

	// a local, or one of the TU's: the row recorded for it
	if(!external || !shared) {
		id = row_lookup(coll, "U:", target);
		if(id != NONE || !external)
			return id;
	}

	// an external one the TU only declares, or used from an entity-space tree
	return stub_collect(coll, target);
}

////////////////////
// [Claude] 0.9.0 step 6.3 Fill in the references of the trees written in this TU: var_ref, param_ref, func_ref,
// const_ref op_a; member and member_ptr op_b (the record) and op_c (the field's index)
void references_resolve(struct collector *coll) {

	for(unsigned int i = 0; i < coll->pending_refs->len; i++) {
		struct pending_ref	*ref = &g_array_index(coll->pending_refs, struct pending_ref, i);
		enum CXCursorKind	kind = clang_getCursorKind(ref->target);

		if(ref->kind == TK_member || ref->kind == TK_member_ptr) {
			CXCursor		record = clang_getCursorSemanticParent(ref->target);
			struct field_count	fc = { ref->target, 0, 0 };
			long			record_id;

			if(kind != CXCursor_FieldDecl)
				continue;

			clang_Type_visitFields(clang_getCursorType(record), &visit_field, &fc);
			record_id = db_lookup_user_defined_type_of_dtype(coll, get_dtype_from_cxtype(coll, clang_getCursorType(record)), 'R');
			if(fc.found && record_id != NONE)
				db_set_reference(coll, ref->node, 1, record_id, fc.idx);
		}
		else if(kind == CXCursor_EnumConstantDecl) {
			CXCursor	en = clang_getCursorSemanticParent(ref->target);
			long		enum_id = db_lookup_user_defined_type_of_dtype(coll, get_dtype_from_cxtype(coll, clang_getCursorType(en)), 'E');
			CXString	cxname = clang_getCursorSpelling(ref->target);

			if(enum_id != NONE)
				db_set_reference(coll, ref->node, 0, db_lookup_enum_constant(coll, enum_id, clang_getCString(cxname)), NONE);

			clang_disposeString(cxname);
		}
		else if(kind == CXCursor_VarDecl || kind == CXCursor_FunctionDecl || kind == CXCursor_ParmDecl) {
			db_set_reference(coll, ref->node, 0, reference_resolve_row(coll, ref->target, ref->shared), NONE);
		}
	}
	g_array_set_size(coll->pending_refs, 0);

	return;
}
