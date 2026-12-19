// [Claude] 0.9.0 5d collector.h: the collector's own definitions. The db layer's are in
// db/db_internal.h (included below), the consumer interface in db/sandlion.h
#pragma once
#include<sqlite3.h>
#include<glib.h>
#include<clang-c/Index.h>
#include<clang-c/CXCompilationDatabase.h>	// [Claude] 0.9.0 tg_owns_command
#include<stdint.h>			// [Claude] uint32_t type id lists

#include "db_internal.h"		// [Claude] 0.9.0 5d the db layer (db/), with db/sandlion.h
#include "store.h"			// [Claude] 0.9.0 5e the store layer (store/)

// e_file_origin
enum file_origin {
	FO_none		= 0,
	FO_native	= 1,
	FO_compiler	= 2,
	FO_system	= 3,
	FO_extern	= 4
};

// [Claude] schema version: written to meta.schema_version when a database is made, checked when one is opened;
// bump it with every change to db/sandlion.sql
#define SCHEMA_VERSION	"0.9.4"		// [Claude] 0.9.0 6 implicit_call_expr (0x75); 0.9.2 e_block_kind 9 cleanup;
					// 0.9.3 unreachable_blocks; 0.9.4 dynamic_bindings

// Node kinds, Redwood's e_tree_kind ids (db/sandlion.sql)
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
	TK_implicit_call_expr = 0x75,	// [Claude] 0.9.0 6 a call nobody wrote: callee and arguments as call's; op_a IC_* (a value)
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
	BK_return	= 8,
	BK_cleanup	= 9		// [Claude] 0.9.0 6 a cleanup run on a path leaving its block (implicit_call_expr)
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
#define FN_CONSTRUCTOR		(1 << 3)	// [Claude] 0.9.0 6 __attribute__((constructor)): the C runtime calls it at load
#define FN_DESTRUCTOR		(1 << 4)	// [Claude] 0.9.0 6 __attribute__((destructor)): the C runtime calls it at exit

// [Claude] 0.9.0 6 implicit_call_expr categories (its op_a): when and why the call is made
#define IC_CLEANUP		(1 << 0)	// __attribute__((cleanup)): on every exit from the declaring block
// reserved, not filled: calls the compiler adds in place, decided when it generates code (struct copy, zero
// initialization, stack protector, TLS access, libgcc helper, atomic library call)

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


// [Claude] 0.9.0 step 8d struct node raw: op[slot] holds a literal's value
#define OP_VALUE(slot)	(8 << (slot))

////////////////////
// Tree node, indexes are local to the function (db id = function's node base + index)
struct node {
	enum tree_kind	kind;
	long		dtype;		// [Claude] 0.9.0 step 6.2 derived_types id, NONE for none
	int		raw;		// [Claude] 0.9.0 step 6.2 bit i: op[i] is a row id, not a node index; 8d bit i + 3
					// (OP_VALUE): op[i] is a literal's value, stored as it is (-1 included)
	long		op[3];
	long		bound_right;
	int		depth;
	CXCursor	cursor;		// [Claude] 0.9.0 no location (holding: struct extent)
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
	int		unreachable;	// [Claude] 0.9.0 6 no path from the entry block reaches it (cfg.c, after pruning)
};

////////////////////
struct edge {
	long		origin, dest;
	unsigned int	flags;
};

////////////////////
// [Claude] 0.9.0 step 6.2 A local variable's initializer: the variable's declaration and its expression node
struct init_site {
	CXCursor	var;
	long		node;
};

////////////////////
// One function definition being collected
struct function_data {
	CXCursor	cursor;
	char		*name;

	GArray		*nodes;		// struct node
	GArray		*blocks;	// struct block
	GArray		*edges;		// struct edge
	GArray		*gotos;		// long, goto nodes whose label is resolved after the walk
	GArray		*inits;		// [Claude] 0.9.0 step 6.2 struct init_site, the initializers of local variables

	long		entry, exit;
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
// [Claude] 0.9.0 step 8.2 One input of the TG's link command, in the order ld reads them (the TG list's O, L, N and
// G lines): an object, an archive or shared library placement, or a group mark (--start-group, --end-group)
enum tg_input_kind {
	TI_object	= 0,
	TI_archive	= 1,
	TI_shared	= 2,
	TI_group_start	= 3,
	TI_group_end	= 4
};

struct tg_input {
	enum tg_input_kind	kind;
	char			*object;	// TI_object: resolved object path; NULL otherwise
	struct tg_link		*link;		// TI_archive, TI_shared: the statics or needed entry; NULL otherwise
	int			whole_archive;	// TI_archive: this placement's --whole-archive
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
	GPtrArray	*statics;	// struct tg_link, the L lines in link order, once each (whole_archive: any placement's)
	GPtrArray	*needed;	// struct tg_link, the N lines in link order, once each
	GPtrArray	*inputs;	// [Claude] 0.9.0 step 8.2 struct tg_input, the link command's inputs in order
	GHashTable	*so_names;	// target output -> soname, every so of the list that has one
	GHashTable	*targets;	// every T line's output: the TGs of the build (types.db)
	// [Claude] 0.9.0 step 8 an archive the TG links (L) dissolves into it, as ld copies its members: its objects
	// are the TG's own, each remembering the archive (its L line's) it came from
	GHashTable	*member_of;	// resolved object path or source path -> archive path, for archive members
	GHashTable	*archive_ids;	// archive path -> its translation_groups id (tg_store)
	GPtrArray	*version_scripts;	// [Claude] 0.9.0 6a resolved paths, the V lines in order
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
	struct db_statements	sql;

	CXIndex			index;
	CXTranslationUnit	tu;
	long			tu_id;

	// project root: files under it are native
	char			*root;
	// collect functions from every file, not only native ones
	int			all_functions;
	// recollect TUs that are up to date
	int			force;
	// [Claude] 0.9.0 step 4b TUs removed this run (re-collected, archive members no longer pulled): the entity
	// space then needs collecting
	int			n_removed;

	// [Claude] 0.9.0 5e the store layer's caches (store/store.h): file ids by path and by CXFile, file hashes
	struct store		*store;

	// [Claude] 0.9.0 the database's module scope, the current TU's scope
	long			module_scope_id;
	long			tu_scope_id;
	// [Claude] 0.9.0 the current TU's own source file
	long			main_file_id;
	// [Claude] 0.9.0 header functions referenced by kept bodies, waiting to be collected (CXCursor), and the USRs
	// queued in the current TU
	GArray			*pending;
	GHashTable		*queued;
	// [Claude] 0.9.0 6 the TU's file-scope function declarations by name (CXCursor *), for cleanup functions
	GHashTable		*tu_functions;
	// [Claude] 0.9.0 6b the TU's first tentative definition of each file-scope variable by USR (CXCursor *)
	GHashTable		*tentative;
	// [Claude] 0.9.0 step 6.1 the pending header functions by USR (struct header_fn), and the one whose
	// references visit_reference is recording (NULL while it follows an own function or a variable)
	GHashTable		*header_fns;
	struct header_fn	*visiting;
	// [Claude] 0.9.0 step 6.3 the references of the trees written, filled in once every row exists
	// (references_resolve); [Claude] 0.9.0 5e.2 the TU's rows by USR are the store layer's (struct store rows)
	GArray			*pending_refs;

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
int		tg_owns_command(struct tg_spec *, CXCompileCommand, const char *, const char *, long *);	// [Claude] 8 archive
long		tg_store(struct collector *);

// cursors.c [Claude] 0.9.0 5d
char *		cxstring_take(CXString);
GArray *	cursor_get_children(CXCursor);
int		cursor_has_attribute(CXCursor, const char *const *);		// [Claude] 0.9.0 6
char *		cursor_get_attribute_argument(CXCursor, const char *const *);	// [Claude] 0.9.0 6
extern const char *const emit_attributes[];
extern const char *const cleanup_attributes[];
extern const char *const constructor_attributes[];
extern const char *const destructor_attributes[];

// macros.c [Claude] 0.9.0 5d
unsigned int	macro_get_expansion_offset(CXSourceLocation);

// files.c
char *		cxfile_get_path(CXFile);
int		path_is_native(struct collector *, const char *);
enum file_origin	file_get_origin(struct collector *, CXFile, const char *);	// [Claude] 0.9.0 5e store/files.c uses it

int		inclusions_collect(struct collector *);		// [Claude] 0.9.0 from preprocessor.c (holding)

// sandlion.c [Claude] 0.9.0 6
CXCursor	variable_get_cleanup_function(struct collector *, CXCursor);

// statements.c
void		function_process_body(struct collector *, struct function_data *);
long		tree_add_node(struct function_data *, struct collector *, enum tree_kind, CXCursor, int);
long		stmt_add(struct collector *, struct function_data *, CXCursor, int);	// [Claude] 0.9.0 6.2

// expressions.c
// [Claude] 0.9.0 step 6.2 expression trees; add_calls_within is gone, calls are nodes of the expressions
long		expr_add(struct collector *, struct function_data *, CXCursor, int);
void		expr_add_children(struct collector *, struct function_data *, CXCursor, int);
long		expr_add_cleanup_call(struct collector *, struct function_data *, CXCursor, CXCursor, int);	// [Claude] 0.9.0 6

// types.c [Claude] 0.9.0
void		types_init(struct collector *);
void		types_tu_finish(struct collector *);
void		types_free(struct collector *);
long		get_dtype_from_cxtype(struct collector *, CXType);
long		get_dtype_from_decl(struct collector *, CXCursor);

// cfg.c
void		cfg_build_function(struct function_data *);

// entities.c [Claude] 0.9.0 stage 2
long		decl_add(struct collector *, int, CXCursor, long, long);
int		cursor_get_store_class(CXCursor);
long		variable_collect(struct collector *, CXCursor, long, long, int, long);	// [Claude] 6.2 initializer
long		shared_function_resolve_declaration(struct collector *, CXCursor, long, const char *);	// [Claude] 0.9.0 6.1
void		locals_collect(struct collector *, struct function_data *, long, long);
void		symbol_define(struct collector *, CXCursor, long);			// [Claude] 0.9.0 stage 3
long		stub_collect(struct collector *, CXCursor);		// [Claude] 0.9.0 step 6.3 its id
int		cursor_is_builtin(CXCursor);					// [Claude] 0.9.0 step 8
void		references_resolve(struct collector *);				// [Claude] 0.9.0 stage 3

// link.c [Claude] 0.9.0 step 7
int		link_static(struct collector *);
int		link_dynamic(struct collector *, const char *);	// [Claude] 0.9.0 6a, 6b

// versions.c [Claude] 0.9.0 6a version scripts, as ld reads and matches them
enum vers_lang {
	VL_C	= 1,
	VL_CXX	= 2,
	VL_JAVA	= 4
};

// a pattern: literal (a name, ld's htab) or a glob, and its language (extern "C++" { ... })
struct vers_expr {
	char	*pattern;
	int	literal;
	int	lang;
};

// a head's literal patterns, and its globs in ld's list order (head->remaining)
struct vers_head {
	GPtrArray	*literals;
	GPtrArray	*remaining;
};

// a version node: its name ("" for the anonymous one), heads, the nodes it depends on (char *) and its index
// (vernum, 0 for the anonymous one)
struct vers_node {
	char		*name;
	struct vers_head globals;
	struct vers_head locals;
	GPtrArray	*deps;
	int		vernum;
};

GPtrArray *	versions_read(GPtrArray *);
struct vers_expr * versions_match(struct vers_head *, struct vers_expr *, const char *);
struct vers_node * versions_find(GPtrArray *, const char *, int *);
void		versions_free_node(gpointer);

// archives.c [Claude] 0.9.0 step 8.2
GHashTable *	archives_pull_members(struct tg_spec *, sqlite3 *, const char *);
int		archive_is_whole(struct tg_spec *, long);
