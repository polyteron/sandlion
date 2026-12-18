// [Claude] 0.9.0 stage 2 entities: declarations, variables, function and block scopes
//
// Declarations are kept only for what is defined or referenced. A function's locals are in its function scope
// (the outermost block's, with the parameters, as C11 has it) or in a block scope; a block gets a scope only when
// it binds variables, as GCC keeps its BLOCKs. db_bind_id is the block node that bounds an automatic variable's
// lifetime (GCC's BIND_EXPR), 0 for a variable not bound to a block; e_store_class gives its storage space.
//
// [Claude] 0.9.0 5e.2 entities.c reads the cursors; the rows are stored by the store layer (store/entities.c)
//
// decl_add
// ├── decl_read ── location_resolve_id ── location_store
// └── declaration_store
// store_class
// variable_collect
// ├── get_dtype_from_decl
// ├── decl_read
// ├── cursor_get_store_class
// └── variable_store
// shared_function_resolve_declaration [Claude] 0.9.0 step 6.1
// ├── decl_read
// └── shared_function_declaration_store
// locals_collect
// ├── decl_stmt_has_variable ── visit_var_decl
// ├── scope_store
// └── variable_collect, row_record (visit_local)
// symbol_define [Claude] 0.9.0 stage 3
// ├── cursor_get_link_name
// ├── cursor_get_symbol_type
// ├── cursor_get_symbol_visibility
// ├── symbol_store
// └── entity_set_symbol
// references_resolve [Claude] 0.9.0 step 6.3
// ├── visit_field
// ├── get_dtype_from_cxtype
// ├── user_defined_type_lookup_of_dtype / enum_constant_lookup / reference_store
// └── reference_resolve_row
//     ├── row_lookup
//     ├── cursor_is_builtin
//     ├── builtin_collect
//     │   ├── row_lookup / row_record
//     │   ├── prototype_lookup_of_dtype / get_dtype_from_decl
//     │   └── builtin_store
//     └── stub_collect
// stub_collect [Claude] 0.9.0 stage 3
// ├── cursor_is_builtin, row_lookup
// ├── cursor_get_link_name, cursor_get_symbol_type, cursor_get_symbol_visibility, cursor_get_store_class
// ├── decl_read, get_dtype_from_decl, prototype_lookup_of_dtype
// ├── stub_store
// └── row_record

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

	return location_store(coll, file, line, col);		// [Claude] 0.9.0 5e.2 store/entities.c
}

////////////////////
// [Claude] 0.9.0 5e.2 A declaration of a cursor, read for the store layer: declaration_kinds id, scope (NONE in entity
// space), definition (NONE for none yet); its location is the cursor's, its range end the end of the cursor's
// extent
static struct declaration decl_read(struct collector *coll, int kind, CXCursor cursor, long scope_id, long definition_id) {

	struct declaration decl = {
		.kind		= kind,
		.scope_id	= scope_id,
		.definition_id	= definition_id
	};

	decl.loc_id = location_resolve_id(coll, clang_getCursorLocation(cursor));
	decl.end_id = location_resolve_id(coll, clang_getRangeEnd(clang_getCursorExtent(cursor)));

	return decl;
}

////////////////////
// A declaration of a cursor (decl_read), stored. NONE when it cannot be added
long decl_add(struct collector *coll, int kind, CXCursor cursor, long scope_id, long definition_id) {

	struct declaration decl = decl_read(coll, kind, cursor, scope_id, definition_id);

	return declaration_store(coll, &decl);		// [Claude] 0.9.0 5e.2 store/entities.c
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
// [Claude] 0.9.0 5e.2 read here, stored by variable_store (store/entities.c)
long variable_collect(struct collector *coll, CXCursor cursor, long scope_id, long bind, int shared, long init_id) {

	CXString	cxname = clang_getCursorSpelling(cursor);
	struct variable	var = {
		.scope_id	= scope_id,
		.name		= clang_getCString(cxname),
		.bind		= bind,
		.init_id	= init_id,
		.shared		= shared
	};

	var.dtype_id	= get_dtype_from_decl(coll, cursor);
	var.decl	= decl_read(coll, DK_variable, cursor, shared ? NONE : scope_id, NONE);
	var.store_class	= cursor_get_store_class(cursor);

	long id = variable_store(coll, &var);

	clang_disposeString(cxname);

	return id;
}

////////////////////
// [Claude] 0.9.0 step 6.1 The declaration of a header function stored per TU: entity space, shared by every TU's
// copy, with no definition (each TU's row points at it), as a header static variable's; NONE when it cannot be
// added. [Claude] 0.9.0 5e.2 stored by shared_function_declaration_store
long shared_function_resolve_declaration(struct collector *coll, CXCursor cursor, long prototype_id, const char *name) {

	struct declaration decl = decl_read(coll, DK_function, cursor, NONE, NONE);

	return shared_function_declaration_store(coll, &decl, prototype_id, name);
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
			scope[i] = scope_store(coll, outer, ST_block, base + i);		// [Claude] 0.9.0 5e.2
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
// TU's scope (an object file's .symtab), bound to its row. [Claude] 0.9.0 5e.2 stored by symbol_store
void symbol_define(struct collector *coll, CXCursor cursor, long entity_id) {

	if(entity_id == NONE || clang_getCursorLinkage(cursor) != CXLinkage_External)
		return;

	int		kind = clang_getCursorKind(cursor) == CXCursor_FunctionDecl ? DK_function : DK_variable;
	char		*name = cursor_get_link_name(cursor);
	struct symbol	sym = {
		.name		= name,
		.scope_id	= coll->tu_scope_id,
		.entity_id	= entity_id,
		.type		= cursor_get_symbol_type(cursor),
		.bind		= 1,
		.visibility	= cursor_get_symbol_visibility(cursor)
	};
	long		symbol = symbol_store(coll, &sym);

	if(symbol != NONE)
		entity_set_symbol(coll, kind, entity_id, symbol);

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
	if(cursor_is_builtin(cursor)) {		// [Claude] 0.9.0 6 the declaration referred to, not canonical
		g_free(key);
		return NONE;
	}

	if(g_hash_table_contains(coll->queued, key)) {
		g_free(key);
		return row_lookup(coll, "S:", canonical);
	}
	g_hash_table_add(coll->queued, key);

	// [Claude] 0.9.0 5e.2 read here in the order it was (symbol, location, type), stored by stub_store
	int		kind = clang_getCursorKind(canonical) == CXCursor_FunctionDecl ? DK_function : DK_variable;
	// [Claude] 0.9.0 6 the link name from the declaration referred to: a library function's canonical declaration
	// is clang's implicit one, without the header's asm label (fopen -> fopen64, sscanf -> __isoc99_sscanf)
	char		*lname = cursor_get_link_name(cursor);
	CXString	cxname = clang_getCursorSpelling(canonical);
	struct stub	stub = {
		.symbol		= {
			.name		= lname,
			.scope_id	= coll->module_scope_id,
			.entity_id	= NONE,
			.type		= cursor_get_symbol_type(canonical),
			.bind		= 1,
			.visibility	= cursor_get_symbol_visibility(canonical)
		},
		.name		= clang_getCString(cxname),
		.store_class	= cursor_get_store_class(canonical)
	};

	stub.decl	= decl_read(coll, kind, canonical, NONE, NONE);
	stub.dtype_id	= get_dtype_from_decl(coll, canonical);
	stub.type_id	= kind == DK_function ? prototype_lookup_of_dtype(coll, stub.dtype_id) : stub.dtype_id;
	stub.flags	= clang_isFunctionTypeVariadic(clang_getCursorType(canonical)) ? FN_VARIADIC : 0;

	long id = stub_store(coll, &stub);

	row_record(coll, "S:", canonical, id);
	g_free(lname);
	clang_disposeString(cxname);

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
// [Claude] 0.9.0 step 8, 6 Whether a function declaration is a compiler builtin: a __builtin_ name, or a declaration
// nobody wrote. Clang declares a builtin implicitly when it first meets the name, its extent the name alone, where
// a written declaration's runs from its type. (An undeclared function is an error in C99 and later, so only builtins
// are declared implicitly.) A library builtin (strlen, malloc, memcpy) is then redeclared by its header, so its
// canonical declaration is the implicit one: decl must be the declaration a use refers to, the header's when there
// is one. Only a builtin used without any declaration (__atomic_thread_fence, __sync_synchronize) refers to the
// implicit one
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
	long		prototype_id = prototype_lookup_of_dtype(coll, get_dtype_from_decl(coll, canonical));
	int		flags = FN_BUILTIN | (clang_isFunctionTypeVariadic(clang_getCursorType(canonical)) ? FN_VARIADIC : 0);

	id = builtin_store(coll, name, prototype_id, flags);		// [Claude] 0.9.0 5e.2 store/entities.c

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

	// a compiler builtin, which stub_collect leaves out ([Claude] 0.9.0 6 by the declaration referred to, not the
	// canonical one: see cursor_is_builtin)
	if(kind == CXCursor_FunctionDecl && cursor_is_builtin(target))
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
			record_id = user_defined_type_lookup_of_dtype(coll, get_dtype_from_cxtype(coll, clang_getCursorType(record)), 'R');
			if(fc.found && record_id != NONE)
				reference_store(coll, ref->node, 1, record_id, fc.idx);
		}
		else if(kind == CXCursor_EnumConstantDecl) {
			CXCursor	en = clang_getCursorSemanticParent(ref->target);
			long		enum_id = user_defined_type_lookup_of_dtype(coll, get_dtype_from_cxtype(coll, clang_getCursorType(en)), 'E');
			CXString	cxname = clang_getCursorSpelling(ref->target);

			if(enum_id != NONE)
				reference_store(coll, ref->node, 0, enum_constant_lookup(coll, enum_id, clang_getCString(cxname)), NONE);

			clang_disposeString(cxname);
		}
		else if(kind == CXCursor_VarDecl || kind == CXCursor_FunctionDecl || kind == CXCursor_ParmDecl) {
			reference_store(coll, ref->node, 0, reference_resolve_row(coll, ref->target, ref->shared), NONE);
		}
	}
	g_array_set_size(coll->pending_refs, 0);

	return;
}
