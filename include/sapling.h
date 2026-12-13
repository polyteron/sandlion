#pragma once
#include<sqlite3.h>
#include<glib.h>
#include<clang-c/Index.h>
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
	TK_expr		= 0x1F,
	TK_call		= 0x72
};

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

// Symbol kinds, e_symbol_kind
enum symbol_kind {
	SK_function	= 0,
	SK_variable	= 1,
	SK_parameter	= 2,
	SK_field	= 3,
	SK_other	= 4
};

// [Claude] Relation kinds, e_sem_rel_type
enum sem_rel {
	SR_copy		= 0,
	SR_operation	= 1,
	SR_subscript	= 2,
	SR_reference	= 3,
	SR_comparison	= 4,
	SR_argument	= 5,
	SR_return	= 6,
	SR_member	= 7
};

// [Claude] Symbol scopes, e_symbol_scope
enum symbol_scope {
	SC_unknown	= 0,
	SC_global	= 1,
	SC_file		= 2,
	SC_local	= 3,
	SC_local_static	= 4,
	SC_parameter	= 5,
	SC_field	= 6
};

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
// The callee is a function (direct call) or the variable, parameter or field a call through a pointer goes
// through; usr is NULL for a computed call, which has no callee
struct call_site {
	long			node;
	long			block;
	enum symbol_kind	kind;
	char			*usr;
	char			*name;
};

////////////////////
// [Claude] A reference to (or the declaration of) a variable, parameter, field or function, at its file
// location (where a macro argument is written, else the expansion site); usr, name, scope and param_pos are the
// referenced declaration's
struct occurrence {
	enum symbol_kind	kind;
	enum symbol_scope	scope;
	int			param_pos;	// a parameter's position, from 1; 0 otherwise
	char			*usr;
	char			*name;
	long			file_id;
	unsigned int		line, col;
};

////////////////////
// [Claude] SRG edge between two occurrences of one expression, indexes into function_data.occurrences
struct srg_edge {
	long		a, b;
	enum sem_rel	kind;
	int		arg_pos;	// argument edges: the argument's position, from 1; 0 otherwise
};

////////////////////
// One function definition being collected
struct function_data {
	CXCursor	cursor;
	char		*name;
	char		*usr;
	struct extent	ext;

	GArray		*nodes;		// struct node
	GArray		*blocks;	// struct block
	GArray		*edges;		// struct edge
	GArray		*calls;		// struct call_site
	GArray		*gotos;		// long, goto nodes whose label is resolved after the walk
	GArray		*occurrences;	// struct occurrence [Claude]
	GArray		*srg_edges;	// struct srg_edge [Claude]
	long		self_occ;	// the function's own name in occurrences, for return edges; NONE without one [Claude]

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
	sqlite3_stmt	*function_find;
	sqlite3_stmt	*symbol_find;
	sqlite3_stmt	*symbol_insert;
	sqlite3_stmt	*tu_function_insert;
	sqlite3_stmt	*function_set_blocks;
	sqlite3_stmt	*block_insert;
	sqlite3_stmt	*edge_insert;
	sqlite3_stmt	*call_insert;
	sqlite3_stmt	*occurrence_insert;	// [Claude]
	sqlite3_stmt	*occurrence_find;	// [Claude]
	sqlite3_stmt	*srg_edge_insert;	// [Claude]
	sqlite3_stmt	*symbol_scope_set;	// [Claude]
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
};

////////////////////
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

	// USR -> symbols.id, for the run
	GHashTable		*symbol_ids;
	// file ids the current TU stored definitions from: its skipped ranges are kept for these
	GHashTable		*collected_files;

	// next trees.id, nested set ids run across the database
	long			next_node_id;

	// [Claude] type tables state, types.c
	struct type_state	*types;
};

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
GArray *	cursor_children(CXCursor);					// [Claude] exported for srg.c

// expressions.c
long		add_expression(struct collector *, struct function_data *, CXCursor, int);
void		add_calls_within(struct collector *, struct function_data *, CXCursor, int);
enum symbol_kind	callee_kind(CXCursor);					// [Claude] exported for srg.c

// srg.c [Claude]
void		build_function_srg(struct collector *, struct function_data *);
int		build_file_scope_srg(struct collector *, CXCursor);

// types.c [Claude] 0.9.0
void		types_init(struct collector *);
void		types_tu_done(struct collector *, int);
void		types_free(struct collector *);
long		type_id(struct collector *, CXType);
long		type_of_decl(struct collector *, CXCursor);

// cfg.c
void		build_function_cfg(struct function_data *);

// macros.cpp [Claude]
int		collect_macros(struct collector *);

// db/sql.c
int		sql_db_open(sqlite3 **, const char *);
int		sql_prepare(sqlite3 *, struct sql_statements *);
void		sql_finalize(struct sql_statements *);
long		sql_next_node_id(sqlite3 *);
int		sql_tu_is_current(struct collector *, long, GBytes *, long *);
int		sql_delete_tu(sqlite3 *, long);
long		sql_insert_tu(struct collector *, long, GBytes *);
int		sql_insert_function(struct collector *, struct function_data *);
int		sql_insert_srg(struct collector *, GArray *, GArray *);			// [Claude]
long		sql_find_function(struct collector *, const char *, long);
long		sql_symbol_id(struct collector *, enum symbol_kind, const char *, const char *);
int		sql_add_tu_function(struct collector *, long);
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
long		sql_find_named(struct collector *, int, long, unsigned int, unsigned int, const void *, int);
long		sql_insert_record(struct collector *, const char *, long, unsigned int, unsigned int, const void *, int, int, long long);
int		sql_insert_field(struct collector *, long, int, const char *, int, long long, int, long);
long		sql_insert_typedef(struct collector *, const char *, long, unsigned int, unsigned int, const void *, int);
int		sql_set_typedef(struct collector *, long, const void *, int, long);
long		sql_insert_enum(struct collector *, const char *, long, unsigned int, unsigned int, const void *, int, int);
int		sql_insert_enum_constant(struct collector *, long, const char *, long long);
int		sql_insert_tu_type(struct collector *, int, long);
