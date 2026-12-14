#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<limits.h>
#include<glib.h>
#include<clang-c/Index.h>
#include<clang-c/CXCompilationDatabase.h>

#include "sapling.h"

// sapling: source structure of every TU in a compile database, for analysis viewing
//
// Usage: sapling -b <build dir> [-d database] [-r root] [-t source file]... [-s TG list -g TG [-T types.db]] [-a] [-f]
//	-b		directory holding compile_commands.json
//	-d		database file, default ./sapling.db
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
static void usage(const char *name, FILE *out, int status) {

	fprintf(out,
		"Usage: %s -b <build dir> [-d database] [-r root] [-t source file]... [-s TG list -g TG [-T types.db]] [-a] [-f]\n"
		"  -b  directory holding compile_commands.json\n"
		"  -d  database file, default ./sapling.db\n"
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
static char * resolve_path(const char *dir, const char *path) {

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
static GBytes * hash_arguments(const char *dir, const char **args, unsigned int n_args) {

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
static char * cx_strdup(CXString cxstring) {

	char *copy = g_strdup(clang_getCString(cxstring));
	clang_disposeString(cxstring);

	return copy;
}

////////////////////
static void free_function_data(struct function_data *fd) {

	g_array_free(fd->nodes, TRUE);
	g_array_free(fd->blocks, TRUE);
	g_array_free(fd->edges, TRUE);
	g_array_free(fd->calls, TRUE);
	g_array_free(fd->gotos, TRUE);
	g_array_free(fd->inits, TRUE);		// [Claude] 0.9.0 step 6.2
	g_free(fd->name);

	return;
}

////////////////////
// [Claude] 0.9.0 step 6.1 A function's declaration as a hash input: its expansion location and name. A callee
// counts by its declaration, not its body, as a type reached through a pointer counts by kind and name: so
// recursion needs no order. The cost, as for types: a callee whose body differs between TUs under the same
// declaration leaves its callers matching, pointing at the copy stored first
static char * callee_key(struct collector *coll, CXCursor cursor) {

	CXFile		file;
	unsigned int	line, col, offset;
	CXString	cxname = clang_getCursorSpelling(cursor);
	char		*key;

	clang_getExpansionLocation(clang_getCursorLocation(cursor), &file, &line, &col, &offset);
	key = g_strdup_printf("%ld:%u:%u:%s", file ? file_id_for(coll, file) : NONE, line, col, clang_getCString(cxname));
	clang_disposeString(cxname);

	return key;
}

////////////////////
// [Claude] 0.9.0 SHA1 of a header function's body: its name and every node's kind, operands, bound, depth and
// extent, so a second TU that includes the header finds the stored function
// [Claude] 0.9.0 step 6.1 then each header function it references, by declaration (callee_key)
static GBytes * hash_body(struct collector *coll, struct function_data *fd, struct header_fn *hf) {

	GChecksum *checksum = g_checksum_new(G_CHECKSUM_SHA1);

	g_checksum_update(checksum, (const guchar *) fd->name, strlen(fd->name) + 1);
	for(unsigned int i = 0; i < fd->nodes->len; i++) {
		struct node	*node = &g_array_index(fd->nodes, struct node, i);
		// [Claude] 0.9.0 step 6.2 and its type and which operands are rows
		long		v[14] = {
			node->kind, node->op[0], node->op[1], node->op[2], node->bound_right, node->depth,
			node->ext.file_id, node->ext.begin_line, node->ext.begin_col,
			node->ext.end_line, node->ext.end_col, node->ext.flags, node->dtype, node->raw
		};
		char buf[320];
		int n = 0;

		for(int j = 0; j < 14; j++)
			n += snprintf(buf + n, sizeof(buf) - n, "%ld,", v[j]);
		g_checksum_update(checksum, (const guchar *) buf, n);
	}

	// [Claude] 0.9.0 step 6.1
	for(unsigned int i = 0; i < hf->callees->len; i++) {
		struct header_fn	*callee = g_hash_table_lookup(coll->header_fns, g_ptr_array_index(hf->callees, i));
		char			*key = callee ? callee_key(coll, callee->cursor) : NULL;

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
static int in_main_file(struct collector *coll, CXCursor cursor) {

	CXFile		file;
	unsigned int	line, col, offset;

	clang_getExpansionLocation(clang_getCursorLocation(cursor), &file, &line, &col, &offset);

	return file != NULL && file_id_for(coll, file) == coll->main_file_id;
}

static int cursor_is_native(struct collector *, CXCursor);
static enum CXChildVisitResult reference_visitor(CXCursor, CXCursor, CXClientData);
static CXCursor variable_definition(CXCursor);

////////////////////
// [Claude] 0.9.0 stage 2 The cursor that stands for a file-scope variable: its definition, or with only tentative
// ones (int x;) the first declaration; null for an extern declaration without a definition
static CXCursor variable_definition(CXCursor var) {

	CXCursor definition = clang_getCursorDefinition(var);

	if(!clang_Cursor_isNull(definition))
		return definition;
	if(clang_Cursor_getStorageClass(var) == CX_SC_Extern)
		return clang_getNullCursor();

	return clang_getCanonicalCursor(var);
}

////////////////////
// [Claude] 0.9.0 stage 2 A header's static variable a kept body or initializer references: one row in the TU's
// scope (each TU has its own object), its declaration shared; once per TU. Its initializer's references are
// followed
static void keep_header_variable(struct collector *coll, CXCursor var) {

	if(clang_getCursorKind(clang_getCursorSemanticParent(var)) != CXCursor_TranslationUnit ||
	   clang_getCursorLinkage(var) != CXLinkage_Internal)
		return;

	CXCursor definition = variable_definition(var);
	if(clang_Cursor_isNull(definition) || in_main_file(coll, definition) || !cursor_is_native(coll, definition))
		return;

	CXString	cxusr = clang_getCursorUSR(definition);
	const char	*usr = clang_getCString(cxusr);

	if(usr && *usr && !g_hash_table_contains(coll->queued, usr)) {
		g_hash_table_add(coll->queued, g_strdup(usr));
		row_record(coll, "U:", definition, collect_variable(coll, definition, coll->tu_scope_id, 0, 1, NONE));	// [Claude] 6.3

		// [Claude] 0.9.0 step 6.1 its initializer's references are the variable's, not the function's being visited
		struct header_fn *visiting = coll->visiting;
		coll->visiting = NULL;
		clang_visitChildren(definition, &reference_visitor, coll);
		coll->visiting = visiting;
	}
	clang_disposeString(cxusr);

	return;
}

////////////////////
// [Claude] 0.9.0 A function referenced in a kept body or initializer: when its definition is in a header (and
// native, or -a) and not yet queued in this TU, it is queued to be kept
static enum CXChildVisitResult reference_visitor(CXCursor cursor, CXCursor parent, CXClientData data) {

	struct collector *coll = data;

	if(clang_getCursorKind(cursor) != CXCursor_DeclRefExpr)
		return CXChildVisit_Recurse;

	CXCursor referenced = clang_getCursorReferenced(cursor);
	if(clang_getCursorKind(referenced) == CXCursor_VarDecl) {
		// [Claude] 0.9.0 step 6.1 a file-scope static variable: each TU has its own, so a header function
		// referencing it is stored per TU
		if(coll->visiting && clang_getCursorLinkage(referenced) == CXLinkage_Internal &&
		   clang_getCursorKind(clang_getCursorSemanticParent(referenced)) == CXCursor_TranslationUnit)
			coll->visiting->per_tu = 1;

		keep_header_variable(coll, referenced);		// [Claude] 0.9.0 stage 2

		// [Claude] 0.9.0 stage 3 an extern variable this TU does not define
		if(clang_getCursorLinkage(referenced) == CXLinkage_External) {
			CXCursor def = variable_definition(referenced);
			if(clang_Cursor_isNull(def) || !in_main_file(coll, def))
				collect_stub(coll, referenced);
		}
		return CXChildVisit_Continue;
	}
	if(clang_getCursorKind(referenced) != CXCursor_FunctionDecl)
		return CXChildVisit_Continue;

	CXCursor definition = clang_getCursorDefinition(referenced);

	// [Claude] 0.9.0 stage 3 an extern function this TU does not define
	if(clang_Cursor_isNull(definition)) {
		if(clang_getCursorLinkage(referenced) == CXLinkage_External)
			collect_stub(coll, referenced);
		return CXChildVisit_Continue;
	}
	// [Claude] 0.9.0 step 6.1 a static function of the TU's own file is the TU's row: a header function
	// referencing it is stored per TU
	if(in_main_file(coll, definition)) {
		if(coll->visiting && clang_getCursorLinkage(definition) == CXLinkage_Internal)
			coll->visiting->per_tu = 1;
		return CXChildVisit_Continue;
	}
	if(!cursor_is_native(coll, definition))
		return CXChildVisit_Continue;

	CXString	cxusr = clang_getCursorUSR(definition);
	const char	*usr = clang_getCString(cxusr);

	if(usr && *usr && !g_hash_table_contains(coll->queued, usr)) {
		g_hash_table_add(coll->queued, g_strdup(usr));
		g_array_append_val(coll->pending, definition);
	}
	// [Claude] 0.9.0 step 6.1 the header functions a header function references, once each
	if(usr && *usr && coll->visiting) {
		GPtrArray *callees = coll->visiting->callees;
		guint at;

		if(!g_ptr_array_find_with_equal_func(callees, usr, g_str_equal, &at))
			g_ptr_array_add(callees, g_strdup(usr));
	}
	clang_disposeString(cxusr);

	return CXChildVisit_Continue;
}

////////////////////
// One function definition: tree, CFG, database rows
// [Claude] 0.9.0 own (the TU's own source file): a row in the TU's scope; otherwise entity space, stored once.
// The functions its body references are queued to be kept
// [Claude] 0.9.0 step 6.1 hf: a header function (own 0), whose references are already followed; per TU, a row in
// the TU's scope with a shared declaration, otherwise entity space found again by hash_body
static int collect_function(struct collector *coll, CXCursor cursor, int own, struct header_fn *hf) {

	struct function_data fd = {
		.cursor	= cursor,
		.name	= cx_strdup(clang_getCursorSpelling(cursor)),
		.nodes	= g_array_new(FALSE, FALSE, sizeof(struct node)),
		.blocks	= g_array_new(FALSE, FALSE, sizeof(struct block)),
		.edges	= g_array_new(FALSE, FALSE, sizeof(struct edge)),
		.calls	= g_array_new(FALSE, FALSE, sizeof(struct call_site)),
		.gotos	= g_array_new(FALSE, FALSE, sizeof(long)),
		.inits	= g_array_new(FALSE, FALSE, sizeof(struct init_site)),	// [Claude] 0.9.0 step 6.2
		.entry	= NONE,
		.exit	= NONE
	};
	GBytes	*body = NULL;
	long	function_id = NONE;
	int	flags = 0;

	get_cursor_extent(coll, cursor, &fd.ext);
	long prototype_id = sql_prototype_of(coll, type_of_decl(coll, cursor));
	if(clang_Cursor_isFunctionInlined(cursor))
		flags |= FN_INLINE;
	if(clang_isFunctionTypeVariadic(clang_getCursorType(cursor)))
		flags |= FN_VARIADIC;

	build_function_tree(coll, &fd);

	// a header's function another TU stored already: not stored again ([Claude] 0.9.0 step 6.1: its references
	// were followed before, collect_referenced)
	int in_tu = own || hf->per_tu;		// [Claude] 0.9.0 step 6.1 a row in the TU's scope
	if(!in_tu) {
		body = hash_body(coll, &fd, hf);
		gsize len;
		const void *hash = g_bytes_get_data(body, &len);
		long found = sql_find_body(coll, hash, len);
		if(found != NONE) {
			row_record(coll, "U:", cursor, found);		// [Claude] 0.9.0 step 6.3
			g_bytes_unref(body);
			free_function_data(&fd);
			return 0;
		}
	}

	build_function_cfg(&fd);
	long base = coll->next_node_id;			// [Claude] 0.9.0 stage 2: the function's tree_id
	if(in_tu)
		function_id = sql_insert_function(coll, &fd, coll->tu_scope_id, coll->tu_id, flags, prototype_id);
	else
		function_id = sql_insert_function(coll, &fd, NONE, NONE, flags, prototype_id);

	// [Claude] 0.9.0 step 6.3 the function's row, and its tree's references to fill in once every row of the TU
	// exists (it may call one defined later, or itself)
	row_record(coll, "U:", cursor, function_id);
	for(unsigned int i = 0; i < fd.nodes->len && function_id != NONE; i++) {
		struct node *node = &g_array_index(fd.nodes, struct node, i);

		if((node->kind >= TK_var_ref && node->kind <= TK_const_ref) || node->kind == TK_member || node->kind == TK_member_ptr) {
			struct pending_ref ref = { base + i, node->kind, clang_getCursorReferenced(node->cursor), !in_tu };
			g_array_append_val(coll->pending_refs, ref);
		}
	}

	if(function_id != NONE && body) {
		gsize len;
		const void *hash = g_bytes_get_data(body, &len);
		sql_insert_body(coll, hash, len, function_id);
	}

	// [Claude] 0.9.0 stage 2 its scope (parameters and the body's outermost locals, C11) and declaration
	long function_scope = NONE;
	if(function_id != NONE) {
		long decl;

		function_scope = sql_scope(coll, in_tu ? coll->tu_scope_id : NONE, ST_function, function_id);
		// [Claude] 0.9.0 step 6.1 a header function stored per TU: its declaration is shared, as a header
		// static variable's
		if(own)
			decl = declare(coll, DK_function, cursor, coll->tu_scope_id, function_id);
		else if(in_tu)
			decl = shared_function_declaration(coll, cursor, prototype_id, fd.name);
		else
			decl = declare(coll, DK_function, cursor, NONE, function_id);
		if(decl != NONE)
			sql_set_function_declaration(coll, function_id, decl);
	}

	// parameters, from 0
	int n_params = clang_Cursor_getNumArguments(cursor);
	for(int i = 0; i < n_params && function_id != NONE; i++) {
		CXCursor	param = clang_Cursor_getArgument(cursor, i);
		char		*name = cx_strdup(clang_getCursorSpelling(param));

		sql_insert_param(coll, function_id, i, type_of_decl(coll, param), *name ? name : NULL);
		row_record(coll, "U:", param, function_id * 128 + i);			// [Claude] 0.9.0 step 6.3
		declare(coll, DK_param, param, function_scope, function_id * 128 + i);	// [Claude] 0.9.0 stage 2
		g_free(name);
	}

	if(function_id != NONE && function_scope != NONE)
		collect_locals(coll, &fd, function_scope, base);			// [Claude] 0.9.0 stage 2
	if(own) {
		define_symbol(coll, cursor, function_id);				// [Claude] 0.9.0 stage 3
		clang_visitChildren(cursor, &reference_visitor, coll);
	}

	if(body)
		g_bytes_unref(body);
	free_function_data(&fd);

	return function_id == NONE;
}

////////////////////
// [Claude] the native-file test, moved out of tu_visitor so file-scope declarations share it
// Whether a top-level cursor is from a native file (always, with -a)
static int cursor_is_native(struct collector *coll, CXCursor cursor) {

	CXFile		file;
	unsigned int	line, col, offset;

	if(coll->all_functions)
		return 1;

	clang_getExpansionLocation(clang_getCursorLocation(cursor), &file, &line, &col, &offset);
	if(file == NULL)
		return 0;

	char *path = cxfile_path(file);
	int native = path_is_native(coll, path);
	g_free(path);

	return native;
}

////////////////////
// Function definitions at the top level of the TU, from native files unless -a
// [Claude] 0.9.0 the TU's own source file's are collected here; a header's are only kept when referenced
// (collect_referenced). Variables of the own file are followed for the functions their initializers reference
static enum CXChildVisitResult tu_visitor(CXCursor cursor, CXCursor parent, CXClientData data) {

	struct collector	*coll = data;
	enum CXCursorKind	kind = clang_getCursorKind(cursor);

	if(!in_main_file(coll, cursor) || !cursor_is_native(coll, cursor))
		return CXChildVisit_Continue;

	if(kind == CXCursor_VarDecl) {
		// [Claude] 0.9.0 stage 2 a file-scope variable defined here: a row in the TU's scope, once
		if(clang_equalCursors(cursor, variable_definition(cursor))) {
			long id = collect_variable(coll, cursor, coll->tu_scope_id, 0, 0, NONE);
			define_symbol(coll, cursor, id);				// [Claude] 0.9.0 stage 3
			row_record(coll, "U:", cursor, id);				// [Claude] 0.9.0 step 6.3
		}
		clang_visitChildren(cursor, &reference_visitor, coll);
	}
	else if(kind == CXCursor_FunctionDecl && clang_isCursorDefinition(cursor))
		collect_function(coll, cursor, 1, NULL);

	return CXChildVisit_Continue;
}

////////////////////
// [Claude] 0.9.0 step 6.1 A pending header function's entry, freed with header_fns
static void free_header_fn(gpointer data) {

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
static void collect_referenced(struct collector *coll) {

	for(unsigned int i = 0; i < coll->pending->len; i++) {
		CXCursor		definition = g_array_index(coll->pending, CXCursor, i);
		CXString		cxusr = clang_getCursorUSR(definition);
		struct header_fn	*hf = g_new0(struct header_fn, 1);

		hf->cursor  = definition;
		hf->callees = g_ptr_array_new_with_free_func(g_free);
		g_hash_table_replace(coll->header_fns, g_strdup(clang_getCString(cxusr)), hf);
		clang_disposeString(cxusr);

		coll->visiting = hf;
		clang_visitChildren(definition, &reference_visitor, coll);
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

		collect_function(coll, definition, 0, g_hash_table_lookup(coll->header_fns, clang_getCString(cxusr)));
		clang_disposeString(cxusr);
	}
	g_array_set_size(coll->pending, 0);
	g_hash_table_remove_all(coll->header_fns);

	return;
}

////////////////////
// Errors from parsing, printed; returns the number of errors
static int report_diagnostics(CXTranslationUnit tu, const char *source) {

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
// One compile command: parse, then replace whatever was collected for the TU before
// Returns 0 collected, 1 up to date, -1 failed
static int collect_tu(struct collector *coll, const char *dir, const char *source, const char **args, unsigned int n_args) {

	GBytes	*args_hash = hash_arguments(dir, args, n_args);
	long	file_id = file_id_for_path(coll, source);
	long	old_tu = NONE;
	int	status = 0;

	if(sql_tu_is_current(coll, file_id, args_hash, &old_tu) && !coll->force) {
		g_bytes_unref(args_hash);
		return 1;
	}

	char cwd[PATH_MAX];
	if(getcwd(cwd, sizeof(cwd)) == NULL || chdir(dir)) {
		fprintf(stderr, "collect_tu() - cannot change to directory '%s': %m\n", dir);
		g_bytes_unref(args_hash);
		return -1;
	}

	unsigned int flags = CXTranslationUnit_DetailedPreprocessingRecord | CXTranslationUnit_KeepGoing;
	enum CXErrorCode result = clang_parseTranslationUnit2FullArgv(coll->index, NULL, args, n_args, NULL, 0, flags, &coll->tu);

	if(chdir(cwd))
		fprintf(stderr, "collect_tu() - cannot change back to '%s': %m\n", cwd);

	if(result != CXError_Success) {
		fprintf(stderr, "%s: cannot parse: %s\n", source, cxerr_str[result <= CXError_ASTReadError ? result : CXError_Failure]);
		g_bytes_unref(args_hash);
		return -1;
	}

	report_diagnostics(coll->tu, source);

	sql_exec(coll->db, "BEGIN;");

	if(old_tu != NONE)
		sql_delete_tu(coll->db, old_tu);

	coll->tu_id = sql_insert_tu(coll, file_id, args_hash);
	if(coll->tu_id == NONE) {
		status = -1;
	}
	else {
		g_hash_table_remove_all(coll->collected_files);
		g_hash_table_remove_all(coll->queued);			// [Claude] 0.9.0
		g_hash_table_remove_all(coll->rows);			// [Claude] 0.9.0 step 6.3
		g_array_set_size(coll->pending_refs, 0);
		coll->main_file_id = file_id;
		coll->tu_scope_id = sql_scope(coll, coll->module_scope_id, ST_tu, coll->tu_id);
		collect_inclusions(coll);
		clang_visitChildren(clang_getTranslationUnitCursor(coll->tu), &tu_visitor, coll);
		collect_referenced(coll);				// [Claude] 0.9.0
		resolve_references(coll);				// [Claude] 0.9.0 step 6.3
		collect_skipped_ranges(coll);
		collect_macros(coll);		// [Claude]
	}

	sql_exec(coll->db, status ? "ROLLBACK;" : "COMMIT;");
	types_tu_done(coll, status);		// [Claude] 0.9.0

	clang_disposeTranslationUnit(coll->tu);
	coll->tu = NULL;
	g_bytes_unref(args_hash);

	return status;
}

////////////////////////////////////////
int main(int argc,char **argv) {

	const char	*db_file = "sapling.db";
	const char	*root = NULL;
	const char	*build_dir = NULL;
	const char	*tg_list = NULL, *tg_path = NULL;	// [Claude] 0.9.0 -s, -g
	const char	*types_db = NULL;			// [Claude] 0.9.0 -T
	int		all_functions = 0, force = 0;
	int		opt;

	// Source files named with -t, resolved
	GHashTable *wanted = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

	while((opt = getopt(argc, argv, "b:d:r:t:s:g:T:afh")) != -1) {
		switch(opt) {
			case 'b':	build_dir = optarg;					break;
			case 'd':	db_file = optarg;					break;
			case 'r':	root = optarg;						break;
			case 't':	g_hash_table_add(wanted, resolve_path(".", optarg));	break;
			case 's':	tg_list = optarg;					break;	// [Claude] 0.9.0
			case 'g':	tg_path = optarg;					break;	// [Claude] 0.9.0
			case 'T':	types_db = optarg;					break;	// [Claude] 0.9.0
			case 'a':	all_functions = 1;					break;
			case 'f':	force = 1;						break;
			case 'h':	usage(argv[0], stdout, 0);				break;
			default:	usage(argv[0], stderr, 1);
		}
	}
	if(build_dir == NULL || optind < argc || (tg_list == NULL) != (tg_path == NULL) || (types_db && tg_list == NULL))
		usage(argv[0], stderr, 1);

	struct collector coll = {
		.root		 = resolve_path(".", root ? root : build_dir),
		.all_functions	 = all_functions,
		.force		 = force,
		.file_ids	 = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL),
		.file_hashes	 = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, (GDestroyNotify) g_bytes_unref),
		.pending	 = g_array_new(FALSE, FALSE, sizeof(CXCursor)),			// [Claude] 0.9.0
		.queued		 = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL),
		.header_fns	 = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_header_fn),	// [Claude] 0.9.0 6.1
		.rows		 = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL),		// [Claude] 0.9.0 6.3
		.pending_refs	 = g_array_new(FALSE, FALSE, sizeof(struct pending_ref)),
		.collected_files = g_hash_table_new(g_direct_hash, g_direct_equal),
		.tu_id		= NONE,
		.tg_id		= NONE,		// [Claude] 0.9.0
		.tu_archive_id	= NONE		// [Claude] 0.9.0 step 8
	};
	types_init(&coll);			// [Claude] 0.9.0

	CXCompilationDatabase_Error	db_error;
	CXCompilationDatabase		cdb = clang_CompilationDatabase_fromDirectory(build_dir, &db_error);

	if(db_error != CXCompilationDatabase_NoError) {
		fprintf(stderr, "Cannot load compile_commands.json from '%s'\n", build_dir);
		return 1;
	}

	if(sql_db_open(&coll.db, db_file) != SQLITE_OK)
		return 1;
	if(sql_prepare(coll.db, &coll.sql) != SQLITE_OK)
		return 1;

	// [Claude] 0.9.0 the TG's rows go in before its TUs, which point at it
	if(tg_list) {
		if((coll.tg = tg_read(tg_list, tg_path)) == NULL)
			return 1;
		if((coll.tg_id = tg_store(&coll)) == NONE)
			return 1;
	}
	coll.module_scope_id = sql_scope(&coll, NONE, ST_module, coll.tg_id);	// [Claude] 0.9.0

	coll.next_node_id = sql_next_node_id(coll.db);
	coll.index = clang_createIndex(0, 0);

	CXCompileCommands	commands = clang_CompilationDatabase_getAllCompileCommands(cdb);
	unsigned int		n_commands = clang_CompileCommands_getSize(commands);
	GHashTable		*done = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	int			n_collected = 0, n_current = 0, n_failed = 0;

	for(unsigned int i = 0; i < n_commands; i++) {
		CXCompileCommand command = clang_CompileCommands_getCommand(commands, i);

		char *dir    = cx_strdup(clang_CompileCommand_getDirectory(command));
		char *file   = cx_strdup(clang_CompileCommand_getFilename(command));
		char *source = resolve_path(dir, file);

		// A file compiled more than once: the first entry wins
		// [Claude] 0.9.0 with -g, only the entries that build the TG's objects
		if((g_hash_table_size(wanted) && !g_hash_table_contains(wanted, source)) || g_hash_table_contains(done, source)
		   || (coll.tg && !tg_wanted(coll.tg, command, dir, source, &coll.tu_archive_id))) {
			g_free(dir);
			g_free(file);
			g_free(source);
			continue;
		}

		unsigned int n_args = clang_CompileCommand_getNumArgs(command);
		char *args[n_args + 1];
		for(unsigned int a = 0; a < n_args; a++)
			args[a] = cx_strdup(clang_CompileCommand_getArg(command, a));
		args[n_args] = NULL;

		fprintf(stderr, "[%u/%u] %s\n", i + 1, n_commands, source);
		int status = collect_tu(&coll, dir, source, (const char **) args, n_args);
		if(status == 0)
			n_collected++;
		else if(status == 1)
			n_current++;
		else
			n_failed++;

		for(unsigned int a = 0; a < n_args; a++)
			g_free(args[a]);
		g_hash_table_add(done, source);
		g_free(dir);
		g_free(file);
	}

	fprintf(stderr, "%d collected, %d up to date, %d failed\n", n_collected, n_current, n_failed);

	// [Claude] 0.9.0 step 7 every run ends linked: the previous link undone, the TG linked again
	if(static_link(&coll))
		n_failed++;

	clang_CompileCommands_dispose(commands);
	clang_CompilationDatabase_dispose(cdb);
	clang_disposeIndex(coll.index);

	sql_finalize(&coll.sql);
	sqlite3_close(coll.db);

	// [Claude] 0.9.0 The TG database is closed before types.db is written. A run with failed TUs leaves types.db
	// as it was: its type space is short of those TUs
	if(types_db && n_failed == 0) {
		sqlite3 *tdb;

		if(sql_types_db_open(&tdb, types_db) != SQLITE_OK)
			n_failed++;
		else {
			if(sql_typespace_store(tdb, db_file, coll.tg))
				n_failed++;
			sqlite3_close(tdb);
		}
	}
	else if(types_db)
		fprintf(stderr, "%s not updated: %d TUs failed\n", types_db, n_failed);

	g_hash_table_destroy(done);
	g_hash_table_destroy(wanted);
	g_hash_table_destroy(coll.file_ids);
	g_hash_table_destroy(coll.file_hashes);
	g_array_free(coll.pending, TRUE);		// [Claude] 0.9.0
	g_hash_table_destroy(coll.queued);
	g_hash_table_destroy(coll.header_fns);		// [Claude] 0.9.0 step 6.1
	g_hash_table_destroy(coll.rows);		// [Claude] 0.9.0 step 6.3
	g_array_free(coll.pending_refs, TRUE);
	g_hash_table_destroy(coll.collected_files);
	types_free(&coll);			// [Claude] 0.9.0
	tg_free(coll.tg);			// [Claude] 0.9.0
	g_free(coll.root);

	return n_failed ? 1 : 0;
}
