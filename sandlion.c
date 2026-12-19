#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<limits.h>
#include<glib.h>
#include<clang-c/Index.h>
#include<clang-c/CXCompilationDatabase.h>

#include "collector.h"

// sandlion: source structure of every TU in a compile database, for analysis viewing
//
// Usage: sandlion -b <build dir> [-d database] [-r root] [-t source file]... [-s TG list -g TG [-D db dir] [-T types.db]]
//	[-a] [-f]
//	-b		directory holding compile_commands.json
//	-d		database file, default ./sandlion.db
//	-D		[Claude] 0.9.0 step 8.2 with -s/-g, the build's TG databases: the TG's is <db dir>/<TG>.db (not -d), and
//			the archives it links are read from theirs; needed when it searches an archive of the build
//	-r		project root: files under it are native, default the build dir
//	-t		collect only this TU; repeat it for more, default every entry
//	-s		[Claude] 0.9.0 TG list made by tools/barebear_tgs.pl from a barebear spec, with -g
//	-g		[Claude] 0.9.0 collect only this TG's objects, its output as the TG list names it (one database per TG)
//	-T		[Claude] 0.9.0 the build's types.db: index the TG's types in it after the run, with -s/-g
//	-a		collect functions from every file, not only native ones
//	-f		recollect TUs that are up to date
//	-h		this help
//
// [Claude] 0.9.0 A function defined in the TU's own source file is a row in the TU's scope. One defined in a
// header is entity space: stored once (found again by its body's hash), and kept only when a kept function
// references it, directly or through another kept function, as GCC does not emit an unused static function
// [Claude] 0.9.0 step 6.1 A header function whose body references a row each TU has its own of (a file-scope static
// variable, a static function of the TU's own file), directly or through the header functions it references, is
// stored per TU instead: a row in the TU's scope, its declaration shared, as GCC emits a copy per TU

////////////////////
static const char *cxerr_str[] = { "success", "failure", "crashed", "invalid arguments", "AST read error" };

////////////////////
// Usage and help, -h to stdout, mistakes to stderr
static void print_usage(const char *name, FILE *out, int status) {

	fprintf(out,
		"Usage: %s -b <build dir> [-d database] [-r root] [-t source file]... [-s TG list -g TG [-D db dir] [-T types.db]]\n"
		"       [-a] [-f]\n"
		"  -b  directory holding compile_commands.json\n"
		"  -d  database file, default ./sandlion.db\n"
		"  -D  with -s/-g, the build's TG databases: the TG's is <db dir>/<TG>.db (not -d), and the archives it\n"
		"      links are read from theirs; needed when it searches an archive of the build\n"
		"  -r  project root: files under it are native, default the build dir\n"
		"  -t  collect only this TU; repeat it for more, default every entry\n"
		"  -s  TG list made by tools/barebear_tgs.pl from a barebear spec, with -g\n"
		"  -g  collect only this TG's objects, its output as the TG list names it\n"
		"  -T  the build's types.db: index the TG's types in it after the run, with -s/-g\n"
		"  -a  collect functions from every file, not only native ones\n"
		"  -f  recollect TUs that are up to date\n"
		"  -h  this help\n",
		name);
	exit(status);
}

////////////////////
// Resolved path, g_free() it; the path as given when it can't be resolved
static char * path_resolve(const char *dir, const char *path) {

	char *joined = g_path_is_absolute(path) ? g_strdup(path) : g_build_filename(dir, path, NULL);
	char *real = realpath(joined, NULL);

	if(real) {
		g_free(joined);
		joined = g_strdup(real);
		free(real);
	}

	return joined;
}

////////////////////
// SHA1 of the compile directory and arguments
static GBytes * args_get_hash(const char *dir, const char **args, unsigned int n_args) {

	GChecksum *checksum = g_checksum_new(G_CHECKSUM_SHA1);

	g_checksum_update(checksum, (const guchar *) dir, strlen(dir) + 1);
	for(unsigned int i = 0; i < n_args; i++)
		g_checksum_update(checksum, (const guchar *) args[i], strlen(args[i]) + 1);

	guint8	digest[20];
	gsize	digest_len = sizeof(digest);
	g_checksum_get_digest(checksum, digest, &digest_len);
	g_checksum_free(checksum);

	return g_bytes_new(digest, digest_len);
}

////////////////////
static void function_data_free(struct function_data *fd) {

	g_array_free(fd->nodes, TRUE);
	g_array_free(fd->blocks, TRUE);
	g_array_free(fd->edges, TRUE);
	g_array_free(fd->gotos, TRUE);
	g_array_free(fd->inits, TRUE);		// [Claude] 0.9.0 step 6.2
	g_free(fd->name);

	return;
}

////////////////////
// [Claude] 0.9.0 step 6.3 A written tree's references, to fill in once every row of the TU exists
// (references_resolve); base: its root's node id; shared: an entity-space tree
static void references_queue(struct collector *coll, struct function_data *fd, long base, int shared) {

	for(unsigned int i = 0; i < fd->nodes->len; i++) {
		struct node *node = &g_array_index(fd->nodes, struct node, i);

		if((node->kind >= TK_var_ref && node->kind <= TK_const_ref) || node->kind == TK_member || node->kind == TK_member_ptr) {
			struct pending_ref ref = { base + i, node->kind, clang_getCursorReferenced(node->cursor), shared };
			g_array_append_val(coll->pending_refs, ref);
		}
	}
}

////////////////////
// [Claude] 0.9.0 step 8 The last child of a cursor
static enum CXChildVisitResult visit_last_child(CXCursor cursor, CXCursor parent, CXClientData data) {

	*(CXCursor *) data = cursor;

	return CXChildVisit_Continue;
}

////////////////////
// [Claude] 0.9.0 step 8 A file-scope variable's initializer (var_id its row): a branch of trees, its root at depth 0,
// variables.initializer_id pointing at it (Redwood: global initializers are branches in trees), its references
// filled in with the TU's. Nothing for a variable without one
static void initializer_collect(struct collector *coll, CXCursor var, long var_id) {

	CXCursor last = clang_getNullCursor();

	if(var_id == NONE)
		return;

	clang_visitChildren(var, &visit_last_child, &last);
	if(clang_Cursor_isNull(last))
		return;

	enum CXCursorKind last_kind = clang_getCursorKind(last);

	if(!clang_isExpression(last_kind))
		return;

	struct function_data fd = {
		.cursor	= var,
		.name	= cxstring_take(clang_getCursorSpelling(var)),
		.nodes	= g_array_new(FALSE, FALSE, sizeof(struct node)),
		.blocks	= g_array_new(FALSE, FALSE, sizeof(struct block)),
		.edges	= g_array_new(FALSE, FALSE, sizeof(struct edge)),
		.gotos	= g_array_new(FALSE, FALSE, sizeof(long)),
		.inits	= g_array_new(FALSE, FALSE, sizeof(struct init_site)),
		.entry	= NONE,
		.exit	= NONE
	};
	long base = coll->next_node_id;

	expr_add(coll, &fd, last, 0);
	if(fd.nodes->len > 0 && initializer_store(coll, var_id, &fd) == 0)		// [Claude] 0.9.0 5e.3
		references_queue(coll, &fd, base, 0);

	function_data_free(&fd);
}

////////////////////
// [Claude] 0.9.0 step 6.1 A function's declaration as a hash input: its expansion location and name. A callee
// counts by its declaration, not its body, as a type reached through a pointer counts by kind and name: so
// recursion needs no order. The cost, as for types: a callee whose body differs between TUs under the same
// declaration leaves its callers matching, pointing at the copy stored first
static char * callee_get_key(struct collector *coll, CXCursor cursor) {

	CXFile		file;
	unsigned int	line, col, offset;
	CXString	cxname = clang_getCursorSpelling(cursor);
	char		*key;

	clang_getExpansionLocation(clang_getCursorLocation(cursor), &file, &line, &col, &offset);
	key = g_strdup_printf("%ld:%u:%u:%s", file ? cxfile_lookup_file_id(coll, file) : NONE, line, col, clang_getCString(cxname));
	clang_disposeString(cxname);

	return key;
}

////////////////////
// [Claude] 0.9.0 SHA1 of a header function's body: its name and every node's kind, operands, bound, depth and
// extent, so a second TU that includes the header finds the stored function
// [Claude] 0.9.0 step 6.1 then each header function it references, by declaration (callee_get_key)
static GBytes * body_get_hash(struct collector *coll, struct function_data *fd, struct header_fn *hf) {

	GChecksum *checksum = g_checksum_new(G_CHECKSUM_SHA1);

	g_checksum_update(checksum, (const guchar *) fd->name, strlen(fd->name) + 1);
	for(unsigned int i = 0; i < fd->nodes->len; i++) {
		struct node	*node = &g_array_index(fd->nodes, struct node, i);
		// [Claude] 0.9.0 step 6.2 and its type and which operands are rows
		// [Claude] 0.9.0 structure only: no extents (nodes carry no location)
		long		values[8] = {
			node->kind, node->op[0], node->op[1], node->op[2], node->bound_right, node->depth,
			node->dtype, node->raw
		};
		char buf[200];
		int n = 0;

		for(int j = 0; j < 8; j++)
			n += snprintf(buf + n, sizeof(buf) - n, "%ld,", values[j]);

		g_checksum_update(checksum, (const guchar *) buf, n);
	}

	// [Claude] 0.9.0 step 6.1
	for(unsigned int i = 0; i < hf->callees->len; i++) {
		struct header_fn	*callee = g_hash_table_lookup(coll->header_fns, g_ptr_array_index(hf->callees, i));
		char			*key = callee ? callee_get_key(coll, callee->cursor) : NULL;

		if(key) {
			g_checksum_update(checksum, (const guchar *) key, strlen(key) + 1);
			g_free(key);
		}
	}

	guint8	digest[20];
	gsize	digest_len = sizeof(digest);
	g_checksum_get_digest(checksum, digest, &digest_len);
	g_checksum_free(checksum);

	return g_bytes_new(digest, digest_len);
}

////////////////////
// [Claude] 0.9.0 Whether a cursor's expansion location is in the TU's own source file: a function a macro
// defines (DEFINE_STRING_TABLE_LOOKUP) belongs to the file the macro is expanded in
static int cursor_is_in_main_file(struct collector *coll, CXCursor cursor) {

	CXFile		file;
	unsigned int	line, col, offset;

	clang_getExpansionLocation(clang_getCursorLocation(cursor), &file, &line, &col, &offset);

	return file != NULL && cxfile_lookup_file_id(coll, file) == coll->main_file_id;
}

static int cursor_is_native(struct collector *, CXCursor);
static enum CXChildVisitResult visit_reference(CXCursor, CXCursor, CXClientData);
static void function_reference_follow(struct collector *, CXCursor);		// [Claude] 0.9.0 6
static CXCursor variable_get_definition(struct collector *, CXCursor);

////////////////////
// [Claude] 0.9.0 stage 2 The cursor that stands for a file-scope variable: its definition (one with an
// initializer), or with only tentative ones (int x;) the TU's first tentative definition, which becomes its
// definition at the TU's end (C11 6.9.2; Clang's VarDecl::getActingDefinition) found by its USR in coll->tentative
// (tentative_definitions_collect); null for a variable the TU only declares extern. [Claude] 0.9.0 6b was the
// first declaration: an extern one in a header before the tentative definition (systemd's
// DLSYM_PROTOTYPE(acl_add_perm); after acl-util.h's extern) made the TU's own definition not its own
static CXCursor variable_get_definition(struct collector *coll, CXCursor var) {

	CXCursor definition = clang_getCursorDefinition(var);

	if(!clang_Cursor_isNull(definition))
		return definition;

	char		*usr = cxstring_take(clang_getCursorUSR(var));
	CXCursor	*tentative = usr ? g_hash_table_lookup(coll->tentative, usr) : NULL;

	g_free(usr);
	if(tentative == NULL)
		return clang_getNullCursor();

	return *tentative;
}

////////////////////
// [Claude] 0.9.0 6b One file-scope cursor of the TU: a tentative definition (a variable declared with no
// initializer, no storage class or static; C11 6.9.2) is recorded by USR in coll->tentative, the first one only
static enum CXChildVisitResult visit_tentative(CXCursor cursor, CXCursor parent, CXClientData data) {

	struct collector *coll = data;

	if(clang_getCursorKind(cursor) != CXCursor_VarDecl)
		return CXChildVisit_Continue;

	enum CX_StorageClass	sc = clang_Cursor_getStorageClass(cursor);
	CXCursor		init = clang_Cursor_getVarDeclInitializer(cursor);

	if((sc != CX_SC_None && sc != CX_SC_Static) || !clang_Cursor_isNull(init))
		return CXChildVisit_Continue;

	char *usr = cxstring_take(clang_getCursorUSR(cursor));

	if(usr == NULL || g_hash_table_contains(coll->tentative, usr)) {
		g_free(usr);
		return CXChildVisit_Continue;
	}
	g_hash_table_insert(coll->tentative, usr, g_memdup2(&cursor, sizeof(cursor)));

	return CXChildVisit_Continue;
}

////////////////////
// [Claude] 0.9.0 6b The TU's first tentative definition of each file-scope variable (visit_tentative), before the
// TU is visited, so that variable_get_definition does not depend on the order cursors are visited in
static void tentative_definitions_collect(struct collector *coll) {

	g_hash_table_remove_all(coll->tentative);
	clang_visitChildren(clang_getTranslationUnitCursor(coll->tu), &visit_tentative, coll);
}

////////////////////
// [Claude] 0.9.0 6 Whether a file-scope definition is the TU's own: in its own source file, or with external linkage in
// a file it includes (a generated .inc, gperf output): the object defines it, whichever file it is written in. An
// inline function's definition outside the TU's file is not: an inline definition emits no symbol (C99 6.7.4), and
// a header's inline functions are collected as header functions. A variable is the TU's own at its definition only
// (variable_get_definition)
static int cursor_is_own(struct collector *coll, CXCursor cursor) {

	if(cursor_is_in_main_file(coll, cursor))
		return 1;

	if(clang_getCursorLinkage(cursor) != CXLinkage_External)
		return 0;

	enum CXCursorKind kind = clang_getCursorKind(cursor);

	if(kind == CXCursor_FunctionDecl) {
		int inlined = clang_Cursor_isFunctionInlined(cursor);

		return clang_isCursorDefinition(cursor) && !inlined;
	}
	if(kind == CXCursor_VarDecl) {
		CXCursor definition = variable_get_definition(coll, cursor);

		return clang_equalCursors(cursor, definition);
	}

	return 0;
}

////////////////////
// [Claude] 0.9.0 stage 2 A header's static variable a kept body or initializer references: one row in the TU's
// scope (each TU has its own object), its declaration shared; once per TU. Its initializer's references are
// followed
static void header_variable_keep(struct collector *coll, CXCursor var) {

	CXCursor		parent = clang_getCursorSemanticParent(var);
	enum CXCursorKind	parent_kind = clang_getCursorKind(parent);

	if(parent_kind != CXCursor_TranslationUnit || clang_getCursorLinkage(var) != CXLinkage_Internal)
		return;

	CXCursor definition = variable_get_definition(coll, var);
	if(clang_Cursor_isNull(definition) || cursor_is_in_main_file(coll, definition) || !cursor_is_native(coll, definition))
		return;

	CXString	cxusr = clang_getCursorUSR(definition);
	const char	*usr = clang_getCString(cxusr);

	if(usr && *usr && !g_hash_table_contains(coll->queued, usr)) {
		g_hash_table_add(coll->queued, g_strdup(usr));
		long id = variable_collect(coll, definition, coll->tu_scope_id, 0, 1, NONE);
		row_record(coll, "U:", definition, id);				// [Claude] 0.9.0 step 6.3
		initializer_collect(coll, definition, id);			// [Claude] 0.9.0 step 8

		// [Claude] 0.9.0 step 6.1 its initializer's references are the variable's, not the function's being visited
		struct header_fn *visiting = coll->visiting;
		coll->visiting = NULL;
		clang_visitChildren(definition, &visit_reference, coll);
		coll->visiting = visiting;
	}
	clang_disposeString(cxusr);

	return;
}

////////////////////
// [Claude] 0.9.0 6 Queue a header function's definition (its USR usr) to be kept, once per TU; was visit_reference's
static void header_function_queue(struct collector *coll, CXCursor definition, const char *usr) {

	if(usr == NULL || *usr == '\0' || g_hash_table_contains(coll->queued, usr))
		return;

	g_hash_table_add(coll->queued, g_strdup(usr));
	g_array_append_val(coll->pending, definition);
}

////////////////////
// [Claude] 0.9.0 6 Whether a file-scope static definition is marked used (or retain): the compiler emits it, and
// what it references, though nothing references it (systemd's BUS_ERROR_MAP_ELF_USE: a header's static pointer to
// an error map); cursor_has_attribute reads attributes libclang does not expose
static int cursor_is_marked_used(CXCursor cursor) {

	enum CXCursorKind	kind = clang_getCursorKind(cursor);
	CXCursor		parent = clang_getCursorSemanticParent(cursor);
	enum CXCursorKind	parent_kind = clang_getCursorKind(parent);
	int			is_function = kind == CXCursor_FunctionDecl;

	if(!is_function && kind != CXCursor_VarDecl)
		return 0;

	if(parent_kind != CXCursor_TranslationUnit || clang_getCursorLinkage(cursor) != CXLinkage_Internal)
		return 0;

	if(!clang_isCursorDefinition(cursor))
		return 0;

	return cursor_has_attribute(cursor, emit_attributes);
}

////////////////////
// [Claude] 0.9.0 6 The cleanup function of a variable declared with __attribute__((cleanup(...))) (systemd's
// _cleanup_free_: freep), its definition when the TU has one; a null cursor for none. libclang gives the attribute
// without its argument, so the name is read from the printed declaration (cursor_get_attribute_argument) and found
// among the TU's file-scope function declarations (coll->tu_functions, visit_tu_cursor)
CXCursor variable_get_cleanup_function(struct collector *coll, CXCursor var) {

	char		*name = cursor_get_attribute_argument(var, cleanup_attributes);
	CXCursor	*decl = name ? g_hash_table_lookup(coll->tu_functions, name) : NULL;
	CXCursor	definition = clang_getNullCursor();

	g_free(name);
	if(decl == NULL)
		return definition;

	definition = clang_getCursorDefinition(*decl);
	if(clang_Cursor_isNull(definition))
		return *decl;

	return definition;
}

////////////////////
// [Claude] 0.9.0 A function referenced in a kept body or initializer: when its definition is in a header (and
// native, or -a) and not yet queued in this TU, it is queued to be kept
static enum CXChildVisitResult visit_reference(CXCursor cursor, CXCursor parent, CXClientData data) {

	struct collector *coll = data;

	// [Claude] 0.9.0 6 a local variable with a cleanup function: the compiler calls that function on every exit from
	// the variable's block (implicit_call_expr), so it is referenced as a written call's function is
	if(clang_getCursorKind(cursor) == CXCursor_VarDecl) {
		CXCursor cleanup = variable_get_cleanup_function(coll, cursor);

		if(!clang_Cursor_isNull(cleanup))
			function_reference_follow(coll, cleanup);

		return CXChildVisit_Recurse;
	}
	if(clang_getCursorKind(cursor) != CXCursor_DeclRefExpr)
		return CXChildVisit_Recurse;

	CXCursor referenced = clang_getCursorReferenced(cursor);
	if(clang_getCursorKind(referenced) == CXCursor_VarDecl) {
		// [Claude] 0.9.0 step 6.1 a file-scope static variable: each TU has its own, so a header function
		// referencing it is stored per TU
		CXCursor		parent = clang_getCursorSemanticParent(referenced);
		enum CXCursorKind	parent_kind = clang_getCursorKind(parent);

		if(coll->visiting && clang_getCursorLinkage(referenced) == CXLinkage_Internal &&
		   parent_kind == CXCursor_TranslationUnit)
			coll->visiting->per_tu = 1;

		header_variable_keep(coll, referenced);		// [Claude] 0.9.0 stage 2

		// [Claude] 0.9.0 step 8.2 no stub here: an extern variable's stub is made when a written expression
		// references it (references_resolve); this visit also sees references no expression keeps (typeof)
		return CXChildVisit_Continue;
	}
	if(clang_getCursorKind(referenced) == CXCursor_FunctionDecl)
		function_reference_follow(coll, referenced);		// [Claude] 0.9.0 6

	return CXChildVisit_Continue;
}

////////////////////
// [Claude] 0.9.0 6 A function a kept body references (referenced, its declaration; written or a cleanup): a header
// function's definition is queued to be kept, as visit_reference did inline
static void function_reference_follow(struct collector *coll, CXCursor referenced) {

	CXCursor definition = clang_getCursorDefinition(referenced);

	// [Claude] 0.9.0 step 8.2 an extern function this TU does not define: its stub is made when a written
	// expression references it (references_resolve), not here, where references no expression keeps (inside
	// typeof, as systemd's DLSYM_ARG has them) are seen too
	if(clang_Cursor_isNull(definition))
		return;

	// [Claude] 0.9.0 step 6.1 a static function of the TU's own file is the TU's row: a header function
	// referencing it is stored per TU ([Claude] 0.9.0 6 an own definition in an included file is the TU's row too)
	if(cursor_is_own(coll, definition)) {
		if(coll->visiting && clang_getCursorLinkage(definition) == CXLinkage_Internal)
			coll->visiting->per_tu = 1;

		return;
	}
	if(!cursor_is_native(coll, definition))
		return;

	CXString	cxusr = clang_getCursorUSR(definition);
	const char	*usr = clang_getCString(cxusr);

	header_function_queue(coll, definition, usr);		// [Claude] 0.9.0 6

	// [Claude] 0.9.0 step 6.1 the header functions a header function references, once each
	if(usr && *usr && coll->visiting) {
		GPtrArray *callees = coll->visiting->callees;
		guint at;

		if(!g_ptr_array_find_with_equal_func(callees, usr, g_str_equal, &at))
			g_ptr_array_add(callees, g_strdup(usr));
	}
	clang_disposeString(cxusr);

	return;
}

////////////////////
// One function definition: tree, CFG, database rows
// [Claude] 0.9.0 own (the TU's own source file): a row in the TU's scope; otherwise entity space, stored once.
// The functions its body references are queued to be kept
// [Claude] 0.9.0 step 6.1 hf: a header function (own 0), whose references are already followed; per TU, a row in
// the TU's scope with a shared declaration, otherwise entity space found again by body_get_hash
static int function_collect(struct collector *coll, CXCursor cursor, int own, struct header_fn *hf) {

	struct function_data fd = {
		.cursor	= cursor,
		.name	= cxstring_take(clang_getCursorSpelling(cursor)),
		.nodes	= g_array_new(FALSE, FALSE, sizeof(struct node)),
		.blocks	= g_array_new(FALSE, FALSE, sizeof(struct block)),
		.edges	= g_array_new(FALSE, FALSE, sizeof(struct edge)),
		.gotos	= g_array_new(FALSE, FALSE, sizeof(long)),
		.inits	= g_array_new(FALSE, FALSE, sizeof(struct init_site)),	// [Claude] 0.9.0 step 6.2
		.entry	= NONE,
		.exit	= NONE
	};
	GBytes	*body = NULL;
	long	function_id = NONE;
	int	flags = 0;

	long prototype_id = prototype_lookup_of_dtype(coll, get_dtype_from_decl(coll, cursor));
	if(clang_Cursor_isFunctionInlined(cursor))
		flags |= FN_INLINE;

	if(clang_isFunctionTypeVariadic(clang_getCursorType(cursor)))
		flags |= FN_VARIADIC;

	// [Claude] 0.9.0 6 called by the C runtime, at load or at exit: no call site in any tree
	if(cursor_has_attribute(cursor, constructor_attributes))
		flags |= FN_CONSTRUCTOR;

	if(cursor_has_attribute(cursor, destructor_attributes))
		flags |= FN_DESTRUCTOR;

	function_process_body(coll, &fd);

	// a header's function another TU stored already: not stored again ([Claude] 0.9.0 step 6.1: its references
	// were followed before, referenced_functions_collect)
	int in_tu = own || hf->per_tu;		// [Claude] 0.9.0 step 6.1 a row in the TU's scope
	if(!in_tu) {
		body = body_get_hash(coll, &fd, hf);
		long found = function_lookup_body(coll, body);		// [Claude] 0.9.0 5e.3
		if(found != NONE) {
			row_record(coll, "U:", cursor, found);		// [Claude] 0.9.0 step 6.3
			g_bytes_unref(body);
			function_data_free(&fd);
			return 0;
		}
	}

	cfg_build_function(&fd);
	long base = coll->next_node_id;			// [Claude] 0.9.0 stage 2: the function's tree_id
	function_id = function_store(coll, &fd, in_tu, flags, prototype_id, body);	// [Claude] 0.9.0 5e.3 with its body hash

	// [Claude] 0.9.0 step 6.3 the function's row, and its tree's references to fill in once every row of the TU
	// exists (it may call one defined later, or itself)
	row_record(coll, "U:", cursor, function_id);
	if(function_id != NONE)
		references_queue(coll, &fd, base, !in_tu);

	// [Claude] 0.9.0 stage 2 its scope (parameters and the body's outermost locals, C11) and declaration
	long function_scope = NONE;
	if(function_id != NONE) {
		long decl;

		function_scope = scope_store(coll, in_tu ? coll->tu_scope_id : NONE, ST_function, function_id);
		// [Claude] 0.9.0 step 6.1 a header function stored per TU: its declaration is shared, as a header
		// static variable's
		if(own)
			decl = decl_add(coll, DK_function, cursor, coll->tu_scope_id, function_id);
		else if(in_tu)
			decl = shared_function_resolve_declaration(coll, cursor, prototype_id, fd.name);
		else
			decl = decl_add(coll, DK_function, cursor, NONE, function_id);

		if(decl != NONE)
			function_set_declaration(coll, function_id, decl);		// [Claude] 0.9.0 5e.3
	}

	// parameters, from 0
	int n_params = clang_Cursor_getNumArguments(cursor);
	for(int i = 0; i < n_params && function_id != NONE; i++) {
		CXCursor	param = clang_Cursor_getArgument(cursor, i);
		char		*name = cxstring_take(clang_getCursorSpelling(param));

		param_store(coll, function_id, i, get_dtype_from_decl(coll, param), *name ? name : NULL);	// [Claude] 0.9.0 5e.3
		row_record(coll, "U:", param, function_id * 128 + i);			// [Claude] 0.9.0 step 6.3
		decl_add(coll, DK_param, param, function_scope, function_id * 128 + i);	// [Claude] 0.9.0 stage 2
		g_free(name);
	}

	if(function_id != NONE && function_scope != NONE)
		locals_collect(coll, &fd, function_scope, base);			// [Claude] 0.9.0 stage 2

	if(own) {
		symbol_define(coll, cursor, function_id);				// [Claude] 0.9.0 stage 3
		clang_visitChildren(cursor, &visit_reference, coll);
	}

	if(body)
		g_bytes_unref(body);

	function_data_free(&fd);

	return function_id == NONE;
}

////////////////////
// [Claude] the native-file test, moved out of visit_tu_cursor so file-scope declarations share it
// Whether a top-level cursor is from a native file (always, with -a)
static int cursor_is_native(struct collector *coll, CXCursor cursor) {

	CXFile		file;
	unsigned int	line, col, offset;

	if(coll->all_functions)
		return 1;

	clang_getExpansionLocation(clang_getCursorLocation(cursor), &file, &line, &col, &offset);
	if(file == NULL)
		return 0;

	char *path = cxfile_get_path(file);
	int native = path_is_native(coll, path);
	g_free(path);

	return native;
}

////////////////////
// Function definitions at the top level of the TU, from native files unless -a
// [Claude] 0.9.0 the TU's own source file's are collected here; a header's are only kept when referenced
// (referenced_functions_collect). Variables of the own file are followed for the functions their initializers reference
////////////////////
// [Claude] 0.9.0 6 Keep a header's static definition nothing references (cursor_is_marked_used): a variable as
// header_variable_keep keeps a referenced one, a function queued as a referenced one is
static void header_definition_keep(struct collector *coll, CXCursor cursor) {

	if(clang_getCursorKind(cursor) == CXCursor_VarDecl) {
		header_variable_keep(coll, cursor);
		return;
	}

	char *usr = cxstring_take(clang_getCursorUSR(cursor));

	header_function_queue(coll, cursor, usr);
	g_free(usr);
}

static enum CXChildVisitResult visit_tu_cursor(CXCursor cursor, CXCursor parent, CXClientData data) {

	struct collector	*coll = data;
	enum CXCursorKind	kind = clang_getCursorKind(cursor);

	// [Claude] 0.9.0 6 every file-scope function declaration by name, for the cleanup functions variables name
	// (variable_get_cleanup_function); C declares a function before its use, so each is here before it is needed
	if(kind == CXCursor_FunctionDecl) {
		char		*name = cxstring_take(clang_getCursorSpelling(cursor));
		CXCursor	*copy = g_memdup2(&cursor, sizeof(cursor));

		g_hash_table_replace(coll->tu_functions, name, copy);
	}

	// [Claude] 0.9.0 6 the TU's own: its file's, and external definitions in files it includes
	int own = cursor_is_own(coll, cursor);
	int native = cursor_is_native(coll, cursor);

	// [Claude] 0.9.0 6 a header's static definition marked used is kept as if referenced
	if(!own && native && cursor_is_marked_used(cursor))
		header_definition_keep(coll, cursor);

	if(!own || !native)
		return CXChildVisit_Continue;

	if(kind == CXCursor_VarDecl) {
		// [Claude] 0.9.0 stage 2 a file-scope variable defined here: a row in the TU's scope, once
		if(clang_equalCursors(cursor, variable_get_definition(coll, cursor))) {
			long id = variable_collect(coll, cursor, coll->tu_scope_id, 0, 0, NONE);
			symbol_define(coll, cursor, id);				// [Claude] 0.9.0 stage 3
			row_record(coll, "U:", cursor, id);				// [Claude] 0.9.0 step 6.3
			initializer_collect(coll, cursor, id);				// [Claude] 0.9.0 step 8
		}
		clang_visitChildren(cursor, &visit_reference, coll);
	}
	else if(kind == CXCursor_FunctionDecl && clang_isCursorDefinition(cursor))
		function_collect(coll, cursor, 1, NULL);

	return CXChildVisit_Continue;
}

////////////////////
// [Claude] 0.9.0 step 6.1 A pending header function's entry, freed with header_fns
static void header_function_free(gpointer data) {

	struct header_fn *hf = data;

	g_ptr_array_free(hf->callees, TRUE);
	g_free(hf);
}

////////////////////
// [Claude] 0.9.0 The header functions kept bodies reference, until none is left: each one collected can queue more
// [Claude] 0.9.0 step 6.1 in three passes, so every header function's per-TU status is known before any is stored:
//	1 follow each pending function's references (which queues more), recording the header functions it
//	  references and whether it references a TU's own row
//	2 per TU spreads to every header function that references one per TU, until nothing changes (recursion
//	  needs nothing more)
//	3 store each one, per TU or once
static void referenced_functions_collect(struct collector *coll) {

	for(unsigned int i = 0; i < coll->pending->len; i++) {
		CXCursor		definition = g_array_index(coll->pending, CXCursor, i);
		CXString		cxusr = clang_getCursorUSR(definition);
		struct header_fn	*hf = g_new0(struct header_fn, 1);

		hf->cursor  = definition;
		hf->callees = g_ptr_array_new_with_free_func(g_free);
		g_hash_table_replace(coll->header_fns, g_strdup(clang_getCString(cxusr)), hf);
		clang_disposeString(cxusr);

		coll->visiting = hf;
		clang_visitChildren(definition, &visit_reference, coll);
		coll->visiting = NULL;
	}

	for(int changed = 1; changed; ) {
		GHashTableIter	iter;
		gpointer	value;

		changed = 0;
		g_hash_table_iter_init(&iter, coll->header_fns);
		while(g_hash_table_iter_next(&iter, NULL, &value)) {
			struct header_fn *hf = value;

			for(unsigned int i = 0; i < hf->callees->len && !hf->per_tu; i++) {
				struct header_fn *callee = g_hash_table_lookup(coll->header_fns, g_ptr_array_index(hf->callees, i));
				if(callee && callee->per_tu) {
					hf->per_tu = 1;
					changed = 1;
				}
			}
		}
	}

	for(unsigned int i = 0; i < coll->pending->len; i++) {
		CXCursor	definition = g_array_index(coll->pending, CXCursor, i);
		CXString	cxusr = clang_getCursorUSR(definition);

		function_collect(coll, definition, 0, g_hash_table_lookup(coll->header_fns, clang_getCString(cxusr)));
		clang_disposeString(cxusr);
	}
	g_array_set_size(coll->pending, 0);
	g_hash_table_remove_all(coll->header_fns);

	return;
}

////////////////////
// Errors from parsing, printed; returns the number of errors
static int diagnostics_report(CXTranslationUnit tu, const char *source) {

	int n_errors = 0;

	for(unsigned int i = 0; i < clang_getNumDiagnostics(tu); i++) {
		CXDiagnostic diag = clang_getDiagnostic(tu, i);

		if(clang_getDiagnosticSeverity(diag) >= CXDiagnostic_Error) {
			CXString text = clang_formatDiagnostic(diag, clang_defaultDiagnosticDisplayOptions());
			fprintf(stderr, "%s\n", clang_getCString(text));
			clang_disposeString(text);
			n_errors++;
		}
		clang_disposeDiagnostic(diag);
	}

	if(n_errors)
		fprintf(stderr, "%s: %d error%s while parsing, results may be incomplete\n", source, n_errors, n_errors == 1 ? "" : "s");

	return n_errors;
}

////////////////////
// [Claude] 0.9.0 perf: the compile arguments without warning options (-W...), into kept; returns their count.
// Clang works out a "did you mean" for every warning option it does not know, and warnings are not collected.
// -Wp, -Wl, and -Wa, pass options on to the preprocessor, linker and assembler and are kept. The arguments
// hash for TU currency is still taken over all of them
static unsigned int args_drop_warnings(const char **args, unsigned int n_args, const char **kept) {

	unsigned int n_kept = 0;

	for(unsigned int i = 0; i < n_args; i++) {
		const char *arg = args[i];
		int is_warning = !strncmp(arg, "-W", 2) && strncmp(arg, "-Wp,", 4) && strncmp(arg, "-Wl,", 4) && strncmp(arg, "-Wa,", 4);

		if(!is_warning)
			kept[n_kept++] = arg;

	}

	return n_kept;
}

////////////////////
// One compile command: parse, then replace whatever was collected for the TU before
// Returns 0 collected, 1 up to date, -1 failed
static int tu_collect(struct collector *coll, const char *dir, const char *source, const char **args, unsigned int n_args) {

	GBytes	*args_hash = args_get_hash(dir, args, n_args);
	long	file_id = path_lookup_file_id(coll, source);
	long	old_tu = NONE;
	int	status = 0;

	if(tu_is_current(coll, file_id, args_hash, &old_tu) && !coll->force) {		// [Claude] 0.9.0 5d files.c
		g_bytes_unref(args_hash);
		return 1;
	}

	char cwd[PATH_MAX];
	if(getcwd(cwd, sizeof(cwd)) == NULL || chdir(dir)) {
		fprintf(stderr, "tu_collect() - cannot change to directory '%s': %m\n", dir);
		g_bytes_unref(args_hash);
		return -1;
	}

	// [Claude] 0.9.0 perf: no DetailedPreprocessingRecord, nothing uses the macro and inclusion cursors since
	// macros went to holding (clang_getInclusions does not need the record)
	unsigned int flags = CXTranslationUnit_KeepGoing;
	const char **parse_args = g_new(const char *, n_args);
	unsigned int n_parse = args_drop_warnings(args, n_args, parse_args);
	enum CXErrorCode result = clang_parseTranslationUnit2FullArgv(coll->index, NULL, parse_args, n_parse, NULL, 0, flags, &coll->tu);
	g_free(parse_args);

	if(chdir(cwd))
		fprintf(stderr, "tu_collect() - cannot change back to '%s': %m\n", cwd);

	if(result != CXError_Success) {
		fprintf(stderr, "%s: cannot parse: %s\n", source, cxerr_str[result <= CXError_ASTReadError ? result : CXError_Failure]);
		g_bytes_unref(args_hash);
		return -1;
	}

	diagnostics_report(coll->tu, source);

	db_begin(coll->db);		// [Claude] 0.9.0 5d

	if(old_tu != NONE) {
		tu_remove(coll, old_tu);			// [Claude] 0.9.0 5e.3
		coll->n_removed++;				// [Claude] 0.9.0 step 4b
	}

	coll->tu_id = tu_store(coll, file_id, args_hash);		// [Claude] 0.9.0 5e.3
	if(coll->tu_id == NONE) {
		status = -1;
	}
	else {
		g_hash_table_remove_all(coll->queued);			// [Claude] 0.9.0
		g_hash_table_remove_all(coll->tu_functions);		// [Claude] 0.9.0 6
		store_tu_start(coll);				// [Claude] 0.9.0 5e.2 the TU's rows (store/store.c)
		g_array_set_size(coll->pending_refs, 0);
		coll->main_file_id = file_id;
		coll->tu_scope_id = scope_store(coll, coll->module_scope_id, ST_tu, coll->tu_id);
		inclusions_collect(coll);
		tentative_definitions_collect(coll);			// [Claude] 0.9.0 6b
		clang_visitChildren(clang_getTranslationUnitCursor(coll->tu), &visit_tu_cursor, coll);
		referenced_functions_collect(coll);				// [Claude] 0.9.0
		references_resolve(coll);				// [Claude] 0.9.0 step 6.3
		// [Claude] 0.9.0 skipped ranges and macros are in holding (preprocessor.c, macros.cpp)
	}

	// [Claude] 0.9.0 5d db_rollback / db_commit
	if(status)
		db_rollback(coll->db);
	else
		db_commit(coll->db);

	types_tu_finish(coll);		// [Claude] 0.9.0

	store_tu_finish(coll, status);		// [Claude] 0.9.0 5e what the store keeps for the TU (its CXFiles go with it)
	clang_disposeTranslationUnit(coll->tu);
	coll->tu = NULL;
	g_bytes_unref(args_hash);

	return status;
}

////////////////////
// [Claude] 0.9.0 step 8.2 What a run did with its compile commands
struct collect_counts {
	int	collected;
	int	current;
	int	failed;
};

// [Claude] 0.9.0 step 8.2 The compile commands a pass collects
enum collect_pass {
	CP_own		= 1,	// the TG's own objects and the members of its --whole-archive archives; every one without -g
	CP_pulled	= 2	// the members ld pulls from the archives it searches (archives_pull_members)
};

////////////////////
// [Claude] 0.9.0 step 8.2 from main: collect the compile commands of one pass. wanted: the -t sources (all when
// empty); done: the sources already seen (a file compiled more than once: the first entry wins); pulled: the
// CP_pulled members' sources
static void commands_collect(struct collector *coll, CXCompileCommands commands, GHashTable *wanted, GHashTable *done,
	enum collect_pass pass, GHashTable *pulled, struct collect_counts *counts) {

	unsigned int n_commands = clang_CompileCommands_getSize(commands);

	for(unsigned int i = 0; i < n_commands; i++) {
		CXCompileCommand command = clang_CompileCommands_getCommand(commands, i);

		char *dir    = cxstring_take(clang_CompileCommand_getDirectory(command));
		char *file   = cxstring_take(clang_CompileCommand_getFilename(command));
		char *source = path_resolve(dir, file);
		int  skip    = (g_hash_table_size(wanted) && !g_hash_table_contains(wanted, source))
			       || g_hash_table_contains(done, source);

		// with -g, only the entries that build the TG's objects, and of those the pass's own
		if(!skip && coll->tg) {
			skip = !tg_owns_command(coll->tg, command, dir, source, &coll->tu_archive_id);
			if(!skip) {
				int is_searched = coll->tu_archive_id != NONE && !archive_is_whole(coll->tg, coll->tu_archive_id);

				if(pass == CP_own)
					skip = is_searched;
				else
					skip = !is_searched || !g_hash_table_contains(pulled, source);

			}
		}
		else if(!skip && pass == CP_pulled) {
			skip = 1;
		}

		if(skip) {
			g_free(dir);
			g_free(file);
			g_free(source);
			continue;
		}

		unsigned int n_args = clang_CompileCommand_getNumArgs(command);
		char *args[n_args + 1];
		for(unsigned int j = 0; j < n_args; j++)
			args[j] = cxstring_take(clang_CompileCommand_getArg(command, j));

		args[n_args] = NULL;

		fprintf(stderr, "[%u/%u] %s\n", i + 1, n_commands, source);
		int status = tu_collect(coll, dir, source, (const char **) args, n_args);
		if(status == 0)
			counts->collected++;
		else if(status == 1)
			counts->current++;
		else
			counts->failed++;

		for(unsigned int j = 0; j < n_args; j++)
			g_free(args[j]);

		g_hash_table_add(done, source);
		g_free(dir);
		g_free(file);
	}
}

////////////////////
// [Claude] 0.9.0 step 8.2 from main: remove the archive members collected before that the TG no longer pulls (its
// own objects changed); members of --whole-archive archives stay. 0 on success
static int archive_members_drop_unpulled(struct collector *coll, GHashTable *pulled) {

	GHashTableIter	iter;
	gpointer	id;
	int		n_dropped = 0, failed = 0;

	db_begin(coll->db);		// [Claude] 0.9.0 5d
	g_hash_table_iter_init(&iter, coll->tg->archive_ids);
	while(!failed && g_hash_table_iter_next(&iter, NULL, &id)) {
		long		archive_id = (long) GPOINTER_TO_SIZE(id);
		GPtrArray	*members = g_ptr_array_new_with_free_func(archive_member_free);

		if(archive_is_whole(coll->tg, archive_id)) {
			g_ptr_array_free(members, TRUE);
			continue;
		}

		failed = db_lookup_archive_members(coll->db, archive_id, members) != SQLITE_OK;
		for(guint i = 0; i < members->len && !failed; i++) {
			struct archive_member *member = g_ptr_array_index(members, i);

			if(g_hash_table_contains(pulled, member->source))
				continue;

			failed = tu_remove(coll, member->tu_id) != SQLITE_OK;		// [Claude] 0.9.0 5e.3
			n_dropped++;
			coll->n_removed++;				// [Claude] 0.9.0 step 4b
		}
		g_ptr_array_free(members, TRUE);
	}
	// [Claude] 0.9.0 5d db_rollback / db_commit
	if(failed)
		db_rollback(coll->db);
	else
		db_commit(coll->db);

	if(n_dropped && !failed)
		fprintf(stderr, "%d archive members no longer pulled, removed\n", n_dropped);

	return failed;
}

////////////////////
// [Claude] 0.9.0 step 8.2 Whether the TG searches an archive of the build (an L line without --whole-archive
// naming a T of the list): its members are pulled, which needs the archive's database (-D)
static int tg_has_searched_archives(struct tg_spec *tg) {

	for(guint i = 0; i < tg->statics->len; i++) {
		struct tg_link *link = g_ptr_array_index(tg->statics, i);

		if(link->path && !link->whole_archive && g_hash_table_contains(tg->archive_ids, link->path))
			return 1;

	}

	return 0;
}

////////////////////
// [Claude] 0.9.0 What the command line asks of a run (main's options)
struct run_options {
	const char	*build_dir;
	const char	*db_file;	// the TG's database (-d, or <db dir>/<TG>.db with -D)
	const char	*tg_list;	// -s
	const char	*tg_path;	// -g
	const char	*types_db;	// -T
	const char	*db_dir;	// -D
	GHashTable	*wanted;	// -t source files, resolved
};

////////////////////
// [Claude] 0.9.0 Create the directory a file goes in, and the ones above it; 0 on success
static int path_create_parent(const char *path) {

	char	*parent = g_path_get_dirname(path);
	int	failed = g_mkdir_with_parents(parent, 0755) != 0;

	if(failed)
		fprintf(stderr, "cannot create '%s': %m\n", parent);

	g_free(parent);

	return failed;
}

////////////////////
// [Claude] 0.9.0 Free what a collector holds, whatever stage the run stopped at: the TG database finalized and closed
// when it is still open, the index disposed when it was made
static void collector_free(struct collector *coll) {

	if(coll->db) {
		db_finalize(&coll->sql);
		db_close(coll->db);
		coll->db = NULL;
	}
	if(coll->index)
		clang_disposeIndex(coll->index);

	store_free(coll->store);		// [Claude] 0.9.0 5e
	g_array_free(coll->pending, TRUE);		// [Claude] 0.9.0
	g_hash_table_destroy(coll->queued);
	g_hash_table_destroy(coll->tu_functions);		// [Claude] 0.9.0 6
	g_hash_table_destroy(coll->tentative);		// [Claude] 0.9.0 6b
	g_hash_table_destroy(coll->header_fns);		// [Claude] 0.9.0 step 6.1
	g_array_free(coll->pending_refs, TRUE);
	types_free(coll);			// [Claude] 0.9.0
	tg_free(coll->tg);			// [Claude] 0.9.0
	g_free(coll->root);
}

////////////////////
// [Claude] 0.9.0 Open the TG's database and prepare its statements, store the TG's rows (before its TUs, which
// point at them), and make the module scope and the index. 0 on success; what was opened is collector_free's
static int collector_open(struct collector *coll, struct run_options *opts) {

	if(db_open(&coll->db, opts->db_file) != SQLITE_OK)
		return 1;

	if(db_prepare(coll->db, &coll->sql) != SQLITE_OK)
		return 1;

	if(opts->tg_list) {
		coll->tg = tg_read(opts->tg_list, opts->tg_path);
		if(coll->tg == NULL)
			return 1;

		coll->tg_id = tg_store(coll);
		if(coll->tg_id == NONE)
			return 1;

		// [Claude] 0.9.0 step 8.2
		if(opts->db_dir == NULL && tg_has_searched_archives(coll->tg)) {
			fprintf(stderr, "%s searches archives of the build: their databases are needed (-D)\n", opts->tg_path);
			return 1;
		}
	}
	coll->module_scope_id = scope_store(coll, NONE, ST_module, coll->tg_id);	// [Claude] 0.9.0

	coll->next_node_id = db_get_next_node_id(coll->db);
	coll->index = clang_createIndex(0, 0);

	return 0;
}

////////////////////
// [Claude] 0.9.0 Collect the compile database's commands: the TG's own objects and whole archives first; then, from
// their symbols and the searched archives' databases, the members ld pulls (step 8.2). Then the garbage
// collection (step 4b: the shared rows removed TUs left, before the link undoes their references) and the static
// link (step 7: every run ends linked). The number of failures
static int collector_run(struct collector *coll, struct run_options *opts, CXCompilationDatabase cdb) {

	CXCompileCommands	commands = clang_CompilationDatabase_getAllCompileCommands(cdb);
	GHashTable		*done = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	struct collect_counts	counts = { 0, 0, 0 };

	commands_collect(coll, commands, opts->wanted, done, CP_own, NULL, &counts);
	if(coll->tg && opts->db_dir && tg_has_searched_archives(coll->tg)) {
		GHashTable *pulled = archives_pull_members(coll->tg, coll->db, opts->db_dir);

		if(pulled == NULL) {
			counts.failed++;
		}
		else {
			fprintf(stderr, "%u archive members pulled\n", g_hash_table_size(pulled));
			if(archive_members_drop_unpulled(coll, pulled))
				counts.failed++;

			commands_collect(coll, commands, opts->wanted, done, CP_pulled, pulled, &counts);
			g_hash_table_destroy(pulled);
		}
	}

	int n_failed = counts.failed;
	fprintf(stderr, "%d collected, %d up to date, %d failed\n", counts.collected, counts.current, counts.failed);

	if(coll->n_removed && db_collect_garbage(coll->db) != SQLITE_OK)
		n_failed++;

	if(link_static(coll))
		n_failed++;

	if(link_dynamic(coll, opts->db_dir))		// [Claude] 0.9.0 6a, 6b
		n_failed++;

	clang_CompileCommands_dispose(commands);
	g_hash_table_destroy(done);

	return n_failed;
}

////////////////////
// [Claude] 0.9.0 Index the TG (its database file db_file, closed by now) in the build's types.db; a run with failed
// TUs (n_failed) leaves types.db as it was: its type space is short of those TUs. The number of failures
static int typespace_update(struct collector *coll, struct run_options *opts, int n_failed) {

	sqlite3	*tdb;
	int	failed = 0;

	if(n_failed) {
		fprintf(stderr, "%s not updated: %d TUs failed\n", opts->types_db, n_failed);
		return 0;
	}
	if(db_open_types(&tdb, opts->types_db) != SQLITE_OK)
		return 1;

	if(db_store_typespace(tdb, opts->db_file, coll->tg))
		failed = 1;

	db_close(tdb);		// [Claude] 0.9.0 5d

	return failed;
}

////////////////////
// [Claude] 0.9.0 The whole run on a collector: the compile database, the TG database (collector_open), the
// collection (collector_run), then, with the TG database closed, types.db. The exit status: 0 when nothing failed
static int build_collect(struct collector *coll, struct run_options *opts) {

	CXCompilationDatabase_Error	db_error;
	CXCompilationDatabase		cdb = clang_CompilationDatabase_fromDirectory(opts->build_dir, &db_error);
	int				n_failed;

	if(db_error != CXCompilationDatabase_NoError) {
		fprintf(stderr, "Cannot load compile_commands.json from '%s'\n", opts->build_dir);
		if(cdb)
			clang_CompilationDatabase_dispose(cdb);

		return 1;
	}
	if(collector_open(coll, opts)) {
		clang_CompilationDatabase_dispose(cdb);
		return 1;
	}

	n_failed = collector_run(coll, opts, cdb);
	clang_CompilationDatabase_dispose(cdb);

	// the TG database is closed before types.db is written
	db_finalize(&coll->sql);
	db_close(coll->db);		// [Claude] 0.9.0 5d
	coll->db = NULL;

	if(opts->types_db)
		n_failed += typespace_update(coll, opts, n_failed);

	return n_failed ? 1 : 0;
}

////////////////////////////////////////
int main(int argc,char **argv) {

	const char	*db_file = "sandlion.db";
	const char	*root = NULL;
	const char	*build_dir = NULL;
	const char	*tg_list = NULL, *tg_path = NULL;	// [Claude] 0.9.0 -s, -g
	const char	*types_db = NULL;			// [Claude] 0.9.0 -T
	const char	*db_dir = NULL;				// [Claude] 0.9.0 step 8.2 -D
	char		*tg_db_file = NULL;			// [Claude] 0.9.0 step 8.2 <db dir>/<TG>.db
	int		all_functions = 0, force = 0;
	int		opt;
	int		status = 1;		// [Claude] 0.9.0 the exit status

	// Source files named with -t, resolved
	GHashTable *wanted = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

	while((opt = getopt(argc, argv, "b:d:D:r:t:s:g:T:afh")) != -1) {
		switch(opt) {
			case 'b':
				build_dir = optarg;
				break;

			case 'd':
				db_file = optarg;
				break;

			case 'r':
				root = optarg;
				break;

			case 't':
				g_hash_table_add(wanted, path_resolve(".", optarg));
				break;

			case 's':
				tg_list = optarg;		// [Claude] 0.9.0
				break;

			case 'g':
				tg_path = optarg;		// [Claude] 0.9.0
				break;

			case 'T':
				types_db = optarg;		// [Claude] 0.9.0
				break;

			case 'D':
				db_dir = optarg;		// [Claude] 0.9.0 8.2
				break;

			case 'a':
				all_functions = 1;
				break;

			case 'f':
				force = 1;
				break;

			case 'h':
				print_usage(argv[0], stdout, 0);
				break;

			default:
				print_usage(argv[0], stderr, 1);
				break;
		}
	}
	if(build_dir == NULL || optind < argc || (tg_list == NULL) != (tg_path == NULL) || (types_db && tg_list == NULL)
	   || (db_dir && tg_list == NULL))
		print_usage(argv[0], stderr, 1);

	// [Claude] 0.9.0 step 8.2 the TG's database in the build's database directory, named by the TG's output
	if(db_dir)
		tg_db_file = g_strdup_printf("%s/%s.db", db_dir, tg_path);

	// [Claude] 0.9.0 one way out: the collector is freed and the options' tables after it, whatever failed
	if(tg_db_file == NULL || path_create_parent(tg_db_file) == 0) {
		struct run_options opts = {
			.build_dir	= build_dir,
			.db_file	= tg_db_file ? tg_db_file : db_file,
			.tg_list	= tg_list,
			.tg_path	= tg_path,
			.types_db	= types_db,
			.db_dir		= db_dir,
			.wanted		= wanted
		};
		struct collector coll = {
			.root		 = path_resolve(".", root ? root : build_dir),
			.all_functions	 = all_functions,
			.force		 = force,
			.store		 = store_new(),			// [Claude] 0.9.0 5e the store layer's caches
			.pending	 = g_array_new(FALSE, FALSE, sizeof(CXCursor)),			// [Claude] 0.9.0
			.queued		 = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL),
			.tu_functions	 = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free),	// [Claude] 0.9.0 6
			.tentative	 = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free),	// [Claude] 0.9.0 6b
			.header_fns	 = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, header_function_free),	// [Claude] 0.9.0 6.1
			.pending_refs	 = g_array_new(FALSE, FALSE, sizeof(struct pending_ref)),
			.tu_id		= NONE,
			.tg_id		= NONE,		// [Claude] 0.9.0
			.tu_archive_id	= NONE		// [Claude] 0.9.0 step 8
		};

		types_init(&coll);			// [Claude] 0.9.0
		status = build_collect(&coll, &opts);
		collector_free(&coll);
	}

	g_hash_table_destroy(wanted);
	g_free(tg_db_file);			// [Claude] 0.9.0 step 8.2

	return status;
}
