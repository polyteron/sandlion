// [Claude] 0.9.0 5e store.h: the store layer, between the libclang code and the db layer. The libclang code hands
// it what it read; the store layer decides whether a row already exists (its caches, then the database), adds it
// when it does not, and returns the id. The libclang code calls no db_* function and keeps no id cache
#pragma once
#include<stdint.h>
#include<glib.h>
#include<clang-c/Index.h>

struct collector;
struct function_data;

// [Claude] 0.9.0 5e.4 (from types.c) root_types ids
enum root_type {
	RT_none		= 0,
	RT_void		= 1,
	RT_bool		= 2,
	RT_char		= 4,
	RT_schar	= 5,
	RT_short	= 6,
	RT_int		= 7,
	RT_long		= 8,
	RT_llong	= 9,
	RT_int128	= 10,
	RT_uchar	= 11,
	RT_ushort	= 12,
	RT_uint		= 13,
	RT_ulong	= 14,
	RT_ullong	= 15,
	RT_float	= 16,
	RT_double	= 17,
	RT_ldouble	= 18,
	RT_cfloat	= 19,
	RT_cdouble	= 20,
	RT_cldouble	= 21,
	RT_typedef	= 22,
	RT_struct	= 23,
	RT_union	= 24,
	RT_enum		= 25,
	RT_function	= 26,
	RT_uint128	= 31,
	RT_float16	= 32,
	RT_float128	= 33,
	RT_bf16		= 34
};


////////////////////
// The store layer's state for one run (struct collector's store)
struct store {
	GHashTable	*file_ids;	// resolved path -> files.id
	GHashTable	*file_hashes;	// files.id -> the file's current content hash (GBytes), hashed once per run
	GHashTable	*tu_file_ids;	// CXFile -> files.id, the current TU only (a CXFile belongs to its TU)
	// [Claude] 0.9.0 5e.2 the TU's rows by declaration USR: "U:" + USR a function, variable or parameter of the TU,
	// "S:" a stub, "B:" a builtin (was struct collector's rows)
	GHashTable	*rows;
	// [Claude] 0.9.0 5e.4 type rows, run-wide (dropped after a rollback); were types.c's struct type_state
	GHashTable	*dv_ids;	// "flags:size" -> type_derivatives.id
	GHashTable	*dtype_ids;	// GBytes key (root, definition, qualifiers, chain) -> derived_types.id
	GHashTable	*proto_ids;	// GBytes dtype_list + variadic -> prototypes.id
};

////////////////////
// [Claude] 0.9.0 5e.4 A chain link of a derived type (type_derivatives): qualifier_flags and size_array (was types.c's)
struct link {
	int		flags;
	long		size;
};

////////////////////
// [Claude] 0.9.0 5e.4 A user-defined type's row to store (record_store, typedef_store, enum_store)
struct type_row {
	int		root;		// root_types id: the row's type_signatures and tu_types kind
	const char	*label;		// its name, "" when untagged
	long		file_id;
	unsigned int	line;
	unsigned int	col;
	const void	*hash;		// its content hash
	int		hash_len;
};

////////////////////
// [Claude] 0.9.0 5e.2 A declaration to store: declaration_kinds id, scope (NONE in entity space), definition (NONE
// for none yet), the source_locations of its location and of its range's end (NONE for none)
struct declaration {
	int		kind;
	long		scope_id;
	long		definition_id;
	long		loc_id;
	long		end_id;
};

////////////////////
// [Claude] 0.9.0 5e.2 A variable to store (variable_store). shared: a header static variable, whose declaration is
// entity space (decl.scope_id NONE, shared by the TUs that use it) while each TU has its own row
struct variable {
	struct declaration	decl;
	long			scope_id;	// the variable's scope (variables.scope_id)
	const char		*name;
	long			dtype_id;
	long			bind;		// the block node bounding its lifetime, 0 for none
	int			store_class;	// e_store_class
	long			init_id;	// its initializer's tree node, NONE for none
	int			shared;
};

////////////////////
// [Claude] 0.9.0 5e.2 A symbol to store (symbol_store): link name, scope, the row it is bound to (NONE for an
// undefined one), e_sym_type, e_sym_binding and e_sym_visibility ids
struct symbol {
	const char	*name;
	long		scope_id;
	long		entity_id;
	int		type;
	int		bind;
	int		visibility;
};

////////////////////
// [Claude] 0.9.0 5e.2 A stub to store (stub_store): an extern the TU references but does not define. decl.kind
// DK_function or DK_variable; type_id the prototype for a function, the dtype for a variable
struct stub {
	struct declaration	decl;
	struct symbol		symbol;
	const char		*name;
	long			dtype_id;
	long			type_id;
	int			flags;		// FN_* (a function's)
	int			store_class;	// e_store_class (a variable's)
};

// store.c
struct store *	store_new(void);
void		store_free(struct store *);
void		store_tu_start(struct collector *);
void		store_tu_finish(struct collector *, int);

// files.c
long		cxfile_lookup_file_id(struct collector *, CXFile);
long		path_lookup_file_id(struct collector *, const char *);
GBytes *	file_get_current_hash(struct collector *, long, const char *);
int		tu_is_current(struct collector *, long, GBytes *, long *);
void		tu_file_store(struct collector *, CXFile);

// literals.c
long		literal_store(struct collector *, const void *, int);

// entities.c [Claude] 0.9.0 5e.2
long		location_store(struct collector *, CXFile, unsigned int, unsigned int);
long		declaration_store(struct collector *, struct declaration *);
long		shared_function_declaration_store(struct collector *, struct declaration *, long, const char *);
long		variable_store(struct collector *, struct variable *);
long		scope_store(struct collector *, long, int, long);
long		symbol_store(struct collector *, struct symbol *);
void		entity_set_symbol(struct collector *, int, long, long);
long		stub_store(struct collector *, struct stub *);
long		builtin_store(struct collector *, const char *, long, int);
void		reference_store(struct collector *, long, int, long, long);
void		row_record(struct collector *, const char *, CXCursor, long);
long		row_lookup(struct collector *, const char *, CXCursor);

// functions.c [Claude] 0.9.0 5e.3
long		tu_store(struct collector *, long, GBytes *);
int		tu_remove(struct collector *, long);
long		function_lookup_body(struct collector *, GBytes *);
long		function_store(struct collector *, struct function_data *, int, int, long, GBytes *);
void		function_set_declaration(struct collector *, long, long);
void		param_store(struct collector *, long, int, long, const char *);
int		initializer_store(struct collector *, long, struct function_data *);

// types.c [Claude] 0.9.0 5e.2, 5e.4
long		derived_type_store(struct collector *, int, long, int, const struct link *, int, long);
long		prototype_store(struct collector *, const uint32_t *, int, int);
long		user_defined_type_lookup(struct collector *, int, const void *, int);
long		record_store(struct collector *, struct type_row *, int, long);
long		typedef_store(struct collector *, struct type_row *);
long		enum_store(struct collector *, struct type_row *, int);
void		field_store(struct collector *, long, int, const char *, int, long, int, long);
void		enum_constant_store(struct collector *, long, const char *, long);
void		typedef_set_chain(struct collector *, long, const uint32_t *, int, long);
void		tu_type_store(struct collector *, int, long);
long		prototype_lookup_of_dtype(struct collector *, long);
long		user_defined_type_lookup_of_dtype(struct collector *, long, int);
long		enum_constant_lookup(struct collector *, long, const char *);
