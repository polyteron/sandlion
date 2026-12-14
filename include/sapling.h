#pragma once
#include<sqlite3.h>
#include<glib.h>
#include<clang-c/Index.h>
#include<clang-c/CXCompilationDatabase.h>	// [Claude] 0.9.0 tg_wanted
#include<stdint.h>			// [Claude] uint32_t type id lists

// [Claude] schema version: written to meta.schema_version when a database is made, checked when one is opened;
// bump it with every change to db/sapling.sql
#define SCHEMA_VERSION	"0.9.0"

// Node kinds, Redwood's e_tree_kind ids (db/sapling.sql)
enum tree_kind {
	TK_noop		= 0x00,
	TK_block	= 0x01,
	TK_decl		= 0x02,
	TK_label	= 0x03,
	TK_asm		= 0x04,
	TK_if		= 0x08,
	TK_switch	= 0x09,
	TK_case		= 0x0A,
	TK_default	= 0x0B,
	TK_case_range	= 0x0C,
	TK_while	= 0x10,
	TK_do		= 0x11,
	TK_for		= 0x12,
	TK_break	= 0x18,
	TK_continue	= 0x19,
	TK_return	= 0x1A,
	TK_goto		= 0x1B,
	TK_goto_ind	= 0x1C,
	// [Claude] 0.9.0 step 6.2 Redwood's expression kinds; TK_expr (0x1F) is gone
	TK_int_lit	= 0x20,
	TK_float_lit	= 0x21,
	TK_char_lit	= 0x22,
	TK_str_lit	= 0x23,
	TK_var_ref	= 0x28,
	TK_param_ref	= 0x29,
	TK_func_ref	= 0x2A,
	TK_const_ref	= 0x2B,
	TK_copy		= 0x30,
	TK_construct	= 0x32,
	TK_cast		= 0x38,
	TK_sizeof_type	= 0x39,
	TK_alignof	= 0x3A,
	TK_va_arg	= 0x3C,
	TK_compound_lit	= 0x3D,
	TK_add		= 0x40,		// binary: 0x40-0x49; | 0x10 compound assignment, | 0x80 pointer
	TK_sub		= 0x41,
	TK_mult		= 0x42,
	TK_div		= 0x43,
	TK_mod		= 0x44,
	TK_lshift	= 0x45,
	TK_rshift	= 0x46,
	TK_bit_and	= 0x47,
	TK_bit_or	= 0x48,
	TK_bit_xor	= 0x49,
	TK_addrof	= 0x60,
	TK_deref	= 0x61,
	TK_subscript	= 0x62,
	TK_member	= 0x63,
	TK_member_ptr	= 0x64,
	TK_diff_ptr	= 0x65,
	TK_eq		= 0x68,
	TK_ne		= 0x69,
	TK_lt		= 0x6A,
	TK_ge		= 0x6B,
	TK_gt		= 0x6C,
	TK_le		= 0x6D,
	TK_cond		= 0x70,
	TK_comma	= 0x71,
	TK_call		= 0x72,
	TK_paren	= 0x73,
	TK_sizeof_expr	= 0x74,
	TK_log_and	= 0x78,
	TK_log_or	= 0x79,
	TK_log_not	= 0x7A,
	TK_neg		= 0x7C,
	TK_pos		= 0x7D,
	TK_bit_not	= 0x7E,
	TK_inc		= 0x80,		// | 1 dec, | 2 pre, | 4 pointer
	TK_cplx_real	= 0x88,
	TK_cplx_imag	= 0x89,
	TK_conjugate	= 0x8A,
	TK_generic	= 0x90,
	TK_stmt_expr	= 0x91,
	TK_label_addr	= 0x92
};
#define TK_COMPOUND	0x10		// [Claude] 0.9.0 step 6.2 binary op -> compound assignment
#define TK_POINTER	0x80		// binary op -> pointer arithmetic

// Block kinds, e_block_kind
enum block_kind {
	BK_normal	= 0,
	BK_f_entry	= 1,
	BK_f_exit	= 2,
	BK_eval		= 3,
	BK_loop_eval	= 4,
	BK_loop_iter	= 5,
	BK_case		= 6,
	BK_default	= 7,
	BK_return	= 8
};

// [Claude] 0.9.0 Redwood scope_types
enum scope_type {
	ST_dynamic	= 1,
	ST_module	= 2,
	ST_tu		= 3,
	ST_function	= 4,
	ST_block	= 5
};

// [Claude] 0.9.0 declaration_kinds
enum decl_kind {
	DK_typedef	= 1,
	DK_record	= 2,
	DK_field	= 3,
	DK_enum		= 4,
	DK_constant	= 5,
	DK_function	= 6,
	DK_param	= 7,
	DK_variable	= 8,
	DK_label	= 9
};

// [Claude] 0.9.0 functions.flags bits
#define FN_INLINE		(1 << 0)
#define FN_VARIADIC		(1 << 1)
#define FN_BUILTIN		(1 << 2)	// [Claude] 0.9.0 step 6.3 a compiler builtin: entity space, no tree, no symbol

// cfg_edges.flags bits
#define EDGE_REGULAR		(1 << 0)
#define EDGE_BRANCH		(1 << 1)
#define EDGE_LOOP		(1 << 2)
#define EDGE_REPEAT		(1 << 3)
#define EDGE_BREAK		(1 << 4)
#define EDGE_CONTINUE		(1 << 5)
#define EDGE_GOTO		(1 << 6)
#define EDGE_BACK		(1 << 7)
#define EDGE_CASE		(1 << 8)
#define EDGE_FALLTHROUGH	(1 << 9)
#define EDGE_RETURN		(1 << 10)

// trees.flags bits
#define NODE_FROM_MACRO		(1 << 0)

// [Claude] macros.flags bits
#define MACRO_FUNCTION_LIKE	(1 << 0)
#define MACRO_VARIADIC		(1 << 1)
#define MACRO_BUILTIN		(1 << 2)

// [Claude] macro_tokens.flags bits
#define MACRO_TOKEN_SPACE	(1 << 0)

// [Claude] How an argument goes into a substitution site, e_macro_subst
enum macro_subst {
	MS_none		= 0,
	MS_plain	= 1,
	MS_stringize	= 2,
	MS_paste	= 3
};

// No node, block or slot
#define NONE	-1

////////////////////
// Source extent, expansion locations; end is just past the last character
struct extent {
	long		file_id;
	unsigned int	begin_line, begin_col;
	unsigned int	end_line, end_col;
	unsigned int	flags;
};

////////////////////
// Tree node, indexes are local to the function (db id = function's node base + index)
struct node {
	enum tree_kind	kind;
	long		dtype;		// [Claude] 0.9.0 step 6.2 derived_types id, NONE for none
	int		raw;		// [Claude] 0.9.0 step 6.2 bit i: op[i] is a row id, not a node index
	long		op[3];
	long		bound_right;
	int		depth;
	struct extent	ext;
	CXCursor	cursor;
};

////////////////////
// first_node and last_node span the block's source; has_source marks a block that has source of its own
// before any statement (a case label, a loop head with no condition), so it isn't pruned as empty
struct block {
	enum block_kind	kind;
	int		branch_depth;
	int		loop_depth;
	long		first_node, last_node;
	int		has_source;
};

////////////////////
struct edge {
	long		origin, dest;
	unsigned int	flags;
};

////////////////////
// A call node and the block it is in, for the CFG ([Claude] 0.9.0: the callee went with the calls table; the
// trees will carry it)
////////////////////
// [Claude] 0.9.0 step 6.2 A local variable's initializer: the variable's declaration and its expression node
struct init_site {
	CXCursor	var;
	long		node;
};

struct call_site {
	long			node;
	long			block;
};

////////////////////
// One function definition being collected
struct function_data {
	CXCursor	cursor;
	char		*name;
	struct extent	ext;

	GArray		*nodes;		// struct node
	GArray		*blocks;	// struct block
	GArray		*edges;		// struct edge
	GArray		*calls;		// struct call_site
	GArray		*gotos;		// long, goto nodes whose label is resolved after the walk
	GArray		*inits;		// [Claude] 0.9.0 step 6.2 struct init_site, the initializers of local variables

	long		entry, exit;
};

////////////////////
// [Claude] A macro body token for sql_insert_macro_tokens: a substitution site has param_pos (from 1) and its
// kind, a macro site the definition it resolved to (site_id), NONE otherwise
struct macro_token {
	const char		*text;
	int			flags;
	int			param_pos;
	enum macro_subst	subst;
	long			site_id;
};

////////////////////
// Prepared statements, db/sql.c
struct sql_statements {
	sqlite3_stmt	*file_find;
	sqlite3_stmt	*file_insert;
	sqlite3_stmt	*file_set_hash;
	sqlite3_stmt	*file_version;
	sqlite3_stmt	*tu_find;
	sqlite3_stmt	*tu_insert;
	sqlite3_stmt	*tu_files_find;
	sqlite3_stmt	*tu_file_insert;
	sqlite3_stmt	*skipped_insert;
	sqlite3_stmt	*node_insert;
	sqlite3_stmt	*function_insert;
	sqlite3_stmt	*block_insert;
	sqlite3_stmt	*edge_insert;
	sqlite3_stmt	*body_find;		// [Claude] 0.9.0 entities
	sqlite3_stmt	*body_insert;
	sqlite3_stmt	*param_insert;
	sqlite3_stmt	*scope_find;
	sqlite3_stmt	*scope_insert;
	sqlite3_stmt	*proto_of_dtype;
	sqlite3_stmt	*loc_find;		// [Claude] 0.9.0 stage 2
	sqlite3_stmt	*loc_insert;
	sqlite3_stmt	*decl_insert;
	sqlite3_stmt	*decl_set_definition;
	sqlite3_stmt	*function_set_declaration;
	sqlite3_stmt	*var_insert;
	sqlite3_stmt	*shared_var_decl_find;
	sqlite3_stmt	*shared_func_decl_find;		// [Claude] 0.9.0 step 6.1
	sqlite3_stmt	*lit_find[3];			// [Claude] 0.9.0 step 6.2 numeric, string, raw
	sqlite3_stmt	*lit_insert[3];
	sqlite3_stmt	*named_of_dtype;		// [Claude] 0.9.0 step 6.3
	sqlite3_stmt	*builtin_find;
	sqlite3_stmt	*enum_const_find;
	sqlite3_stmt	*ref_set;
	sqlite3_stmt	*member_set;
	sqlite3_stmt	*sym_find;		// [Claude] 0.9.0 stage 3
	sqlite3_stmt	*sym_insert;
	sqlite3_stmt	*function_set_symbol;
	sqlite3_stmt	*variable_set_symbol;
	sqlite3_stmt	*stub_function_find;
	sqlite3_stmt	*stub_function_insert;
	sqlite3_stmt	*stub_variable_find;
	sqlite3_stmt	*macro_find;		// [Claude] macros
	sqlite3_stmt	*macro_insert;
	sqlite3_stmt	*macro_param_insert;
	sqlite3_stmt	*macro_token_insert;
	sqlite3_stmt	*macro_use_insert;
	sqlite3_stmt	*macro_arg_insert;
	sqlite3_stmt	*macro_uses_stored;
	sqlite3_stmt	*type_dv_find;		// [Claude] 0.9.0 types
	sqlite3_stmt	*type_dv_insert;
	sqlite3_stmt	*dtype_find;
	sqlite3_stmt	*dtype_insert;
	sqlite3_stmt	*dtype_set_resolved;
	sqlite3_stmt	*proto_find;
	sqlite3_stmt	*proto_insert;
	sqlite3_stmt	*proto_param_insert;
	sqlite3_stmt	*record_find;
	sqlite3_stmt	*record_insert;
	sqlite3_stmt	*field_insert;
	sqlite3_stmt	*typedef_find;
	sqlite3_stmt	*typedef_insert;
	sqlite3_stmt	*typedef_set;
	sqlite3_stmt	*enum_find;
	sqlite3_stmt	*enum_insert;
	sqlite3_stmt	*enum_const_insert;
	sqlite3_stmt	*tu_type_insert;
	sqlite3_stmt	*sig_insert;		// [Claude] 0.9.0 type signatures
	sqlite3_stmt	*sig_find;
	// [Claude] 0.9.0 translation groups
	sqlite3_stmt	*tg_find;
	sqlite3_stmt	*tg_insert;
	sqlite3_stmt	*tg_static_insert;
	sqlite3_stmt	*tg_needed_insert;
};

////////////////////
////////////////////
// [Claude] 0.9.0 A static archive or needed shared library of the TG, an L or N line of the TG list: path is a
// target of the build (its output, relative to the build base), cc_name a library from outside the build (-lz: z);
// the other is NULL
struct tg_link {
	char		*path;
	char		*cc_name;
	int		whole_archive;
};

////////////////////
// [Claude] 0.9.0 The TG a run collects (-g), read from a TG list made by tools/barebear_tgs.pl (-s), tgs.c
struct tg_spec {
	char		*base;		// build base directory, resolved
	char		*path;		// the TG's output, relative to base
	char		*kind;		// ar, so or exe
	char		*so_name;	// NULL when it has none
	GHashTable	*objects;	// resolved object path -> resolved source path, the TG's O lines
	GHashTable	*sources;	// resolved source paths of the O lines
	GPtrArray	*statics;	// struct tg_link, the L lines in link order
	GPtrArray	*needed;	// struct tg_link, the N lines in link order
	GHashTable	*so_names;	// target output -> soname, every so of the list that has one
	GHashTable	*targets;	// every T line's output: the TGs of the build (types.db)
	// [Claude] 0.9.0 step 8 an archive the TG links (L) dissolves into it, as ld copies its members: its objects
	// are the TG's own, each remembering the archive (its L line's) it came from
	GHashTable	*member_of;	// resolved object path or source path -> archive path, for archive members
	GHashTable	*archive_ids;	// archive path -> its translation_groups id (tg_store)
};

////////////////////
// [Claude] 0.9.0 step 6.3 A reference in a written tree: its node id, kind, and the declaration it names. shared:
// the tree is entity space, so an external function or variable is its stub even where this TU defines it
struct pending_ref {
	long		node;
	int		kind;
	CXCursor	target;
	int		shared;
};

////////////////////
// [Claude] 0.9.0 step 6.1 A header function a kept body references, before it is stored. per_tu: its body
// references a row each TU has its own of (a file-scope static variable, a static function of the TU's own
// file), directly or through the header functions it references; it is then stored per TU, as GCC emits a copy
// per TU. Otherwise it is entity space, stored once, found again by its body hash with its callees'
// declarations (callee_keys)
struct header_fn {
	CXCursor	cursor;		// the definition
	GPtrArray	*callees;	// USRs of the header functions its body references, first reference order
	int		per_tu;
};

// Collector state for one run
struct collector {
	sqlite3			*db;
	struct sql_statements	sql;

	CXIndex			index;
	CXTranslationUnit	tu;
	long			tu_id;

	// project root: files under it are native
	char			*root;
	// collect functions from every file, not only native ones
	int			all_functions;
	// recollect TUs that are up to date
	int			force;

	// resolved path -> file id, and file id -> current hash (GBytes)
	GHashTable		*file_ids;
	GHashTable		*file_hashes;

	// [Claude] 0.9.0 the database's module scope, the current TU's scope
	long			module_scope_id;
	long			tu_scope_id;
	// [Claude] 0.9.0 the current TU's own source file
	long			main_file_id;
	// [Claude] 0.9.0 header functions referenced by kept bodies, waiting to be collected (CXCursor), and the USRs
	// queued in the current TU
	GArray			*pending;
	GHashTable		*queued;
	// [Claude] 0.9.0 step 6.1 the pending header functions by USR (struct header_fn), and the one whose
	// references reference_visitor is recording (NULL while it follows an own function or a variable)
	GHashTable		*header_fns;
	struct header_fn	*visiting;
	// [Claude] 0.9.0 step 6.3 the TU's rows by USR ("U:" a function, variable or parameter, "S:" a stub), and the
	// references of the trees written, filled in once every row exists (resolve_references)
	GHashTable		*rows;
	GArray			*pending_refs;
	// file ids the current TU stored definitions from: its skipped ranges are kept for these
	GHashTable		*collected_files;

	// next trees.id, nested set ids run across the database
	long			next_node_id;

	// [Claude] type tables state, types.c
	struct type_state	*types;

	// [Claude] 0.9.0 the TG collected (-s/-g) and its translation_groups id; NULL and NONE without
	struct tg_spec		*tg;
	long			tg_id;
	long			tu_archive_id;	// [Claude] 0.9.0 step 8 the archive the TU being collected came from, NONE
};

// tgs.c [Claude] 0.9.0
struct tg_spec *	tg_read(const char *, const char *);
void		tg_free(struct tg_spec *);
int		tg_wanted(struct tg_spec *, CXCompileCommand, const char *, const char *, long *);	// [Claude] 8 archive
long		tg_store(struct collector *);

// files.c
long		file_id_for(struct collector *, CXFile);
long		file_id_for_path(struct collector *, const char *);
GBytes *	file_current_hash(struct collector *, long, const char *);
char *		cxfile_path(CXFile);
int		path_is_native(struct collector *, const char *);

// locations.c
void		get_extent(struct collector *, CXSourceRange, struct extent *);
void		get_cursor_extent(struct collector *, CXCursor, struct extent *);

// preprocessor.c
int		collect_inclusions(struct collector *);
int		collect_skipped_ranges(struct collector *);

// statements.c
void		build_function_tree(struct collector *, struct function_data *);
long		add_node(struct function_data *, struct collector *, enum tree_kind, CXCursor, int);
long		build_statement(struct collector *, struct function_data *, CXCursor, int);	// [Claude] 0.9.0 6.2

// expressions.c
// [Claude] 0.9.0 step 6.2 expression trees; add_calls_within is gone, calls are nodes of the expressions
long		add_expression(struct collector *, struct function_data *, CXCursor, int);
void		add_expressions_within(struct collector *, struct function_data *, CXCursor, int);

// types.c [Claude] 0.9.0
void		types_init(struct collector *);
void		types_tu_done(struct collector *, int);
void		types_free(struct collector *);
long		type_id(struct collector *, CXType);
long		type_of_decl(struct collector *, CXCursor);
int64_t		sig_done(GChecksum *);		// [Claude] 0.9.0 also the typespace signature, db/sql.c

// cfg.c
void		build_function_cfg(struct function_data *);

// macros.cpp [Claude]
int		collect_macros(struct collector *);

// db/sql.c
int		sql_db_open(sqlite3 **, const char *);
int		sql_types_db_open(sqlite3 **, const char *);				// [Claude] 0.9.0
int		sql_typespace_store(sqlite3 *, const char *, struct tg_spec *);		// [Claude] 0.9.0
int		sql_prepare(sqlite3 *, struct sql_statements *);
void		sql_finalize(struct sql_statements *);
long		sql_next_node_id(sqlite3 *);
int		sql_tu_is_current(struct collector *, long, GBytes *, long *);
int		sql_delete_tu(sqlite3 *, long);
long		sql_insert_tu(struct collector *, long, GBytes *);
long		sql_insert_function(struct collector *, struct function_data *, long, long, int, long);	// [Claude] 0.9.0
long		sql_find_body(struct collector *, const void *, int);				// [Claude] 0.9.0
int		sql_insert_body(struct collector *, const void *, int, long);			// [Claude] 0.9.0
int		sql_insert_param(struct collector *, long, int, long, const char *);		// [Claude] 0.9.0
long		sql_scope(struct collector *, long, int, long);					// [Claude] 0.9.0
long		sql_prototype_of(struct collector *, long);					// [Claude] 0.9.0
// [Claude] 0.9.0 stage 2
long		sql_location(struct collector *, long, unsigned int, unsigned int);
long		sql_insert_declaration(struct collector *, int, long, long, long, long);
int		sql_set_declaration_definition(struct collector *, long, long);
int		sql_set_function_declaration(struct collector *, long, long);
long		sql_insert_variable(struct collector *, long, long, long, const char *, long, int, long);	// [Claude] 6.2 initializer
long		sql_literal(struct collector *, int, long long, const char *, int);		// [Claude] 0.9.0 step 6.2
long		sql_named_of_dtype(struct collector *, long, int);			// [Claude] 0.9.0 step 6.3
long		sql_enum_constant(struct collector *, long, const char *);
void		sql_set_reference(struct collector *, long, int, long, long);
long		sql_find_shared_var_decl(struct collector *, long, long, const char *);
long		sql_find_shared_func_decl(struct collector *, long, long, const char *);	// [Claude] 0.9.0 6.1
// [Claude] 0.9.0 stage 3
long		sql_symbol(struct collector *, const char *, long, long, int, int, int);
int		sql_set_entity_symbol(struct collector *, int, long, long);
long		sql_find_stub(struct collector *, int, long, long, long);
long		sql_insert_stub_function(struct collector *, long, long, long, const char *, int);
long		sql_find_builtin(struct collector *, const char *, long);		// [Claude] 0.9.0 step 6.3

// entities.c [Claude] 0.9.0 stage 2
long		declare(struct collector *, int, CXCursor, long, long);
int		store_class(CXCursor);
long		collect_variable(struct collector *, CXCursor, long, long, int, long);	// [Claude] 6.2 initializer
long		shared_function_declaration(struct collector *, CXCursor, long, const char *);	// [Claude] 0.9.0 6.1
void		collect_locals(struct collector *, struct function_data *, long, long);
void		define_symbol(struct collector *, CXCursor, long);			// [Claude] 0.9.0 stage 3
long		collect_stub(struct collector *, CXCursor);		// [Claude] 0.9.0 step 6.3 its id

// link.c [Claude] 0.9.0 step 7
int		static_link(struct collector *);
void		row_record(struct collector *, const char *, CXCursor, long);	// [Claude] 0.9.0 step 6.3
long		row_lookup(struct collector *, const char *, CXCursor);
void		resolve_references(struct collector *);				// [Claude] 0.9.0 stage 3
int		sql_exec(sqlite3 *, const char *);
long		sql_find_macro(struct collector *, const char *, long, unsigned int, unsigned int, const void *, int);	// [Claude]
long		sql_insert_macro(struct collector *, const char *, long, unsigned int, unsigned int, int, const void *, int,
			const char **, int);									// [Claude]
int		sql_insert_macro_tokens(struct collector *, long, const struct macro_token *, int);		// [Claude]
long		sql_insert_macro_use(struct collector *, long, const struct extent *, const char **, int);	// [Claude]
int		sql_macro_uses_stored(struct collector *, long);						// [Claude]
// [Claude] 0.9.0 types
long		sql_type_derivative(struct collector *, int, long long);
long		sql_derived_type(struct collector *, int, long, int, const void *, int, long);
long		sql_prototype(struct collector *, const uint32_t *, int, int);
long		sql_find_named(struct collector *, int, const void *, int);		// [Claude] 0.9.0 step 6.2 by content
long		sql_insert_record(struct collector *, const char *, long, unsigned int, unsigned int, const void *, int, int, long long);
int		sql_insert_field(struct collector *, long, int, const char *, int, long long, int, long);
long		sql_insert_typedef(struct collector *, const char *, long, unsigned int, unsigned int, const void *, int);
int		sql_set_typedef(struct collector *, long, const void *, int, long);
long		sql_insert_enum(struct collector *, const char *, long, unsigned int, unsigned int, const void *, int, int);
int		sql_insert_enum_constant(struct collector *, long, const char *, long long);
int		sql_insert_tu_type(struct collector *, int, long);
int		sql_insert_type_signature(struct collector *, int, long, int64_t);	// [Claude] 0.9.0
int64_t		sql_type_signature(struct collector *, int, long);			// [Claude] 0.9.0
// [Claude] 0.9.0 translation groups
int		sql_meta_tg(struct collector *, const char *);
long		sql_tg_row(struct collector *, const char *, const char *, const char *, const char *);
int		sql_clear_tg_links(struct collector *, long);
int		sql_insert_tg_static(struct collector *, long, int, long, int);
int		sql_insert_tg_needed(struct collector *, long, int, long);
