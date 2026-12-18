// [Claude] 0.9.0 types: Redwood's type tables (db/sandlion.sql, TYPES)
//
// get_dtype_from_cxtype() turns a clang type into a derived_types row, storing every type beneath it first: the
// derivatives of its chain, and the record, typedef, enum or prototype its root names.
// Records, typedefs and enums are keyed by content hash ([Claude] 0.9.0 step 6.2: no longer location + content
// hash; glibc's guarded copies of one typedef made one type four rows). The hash is computed before anything is
// stored, over the clang types alone. A type it refers to contributes its kind and name, never its location
// (glibc writes pid_t in several headers); held by value it also contributes its content hash. Under a pointer,
// in a function's return or parameters, or as a typedef's target, kind and name are all, so whether a TU sees
// it complete does not change the type holding it. Nothing cycles by value: the hash needs no cycle handling.
// A shared row refers to the equivalent types its storing TU saw; tu_types records which rows each TU saw.
// Cycles, through pointers, are found separately (Tarjan) for is_cyclic.
// A record without a definition in the TU is incomplete; a defined record whose fields reach an incomplete
// one is partial. Neither is upgraded later: record_completions relates them to complete records.
//
// type_id
// ├── type_decompose
// │   ├── type_decompose_link
// │   ├── type_decompose_root ── builtin_get_root
// │   ├── type_decompose_user_defined
// │   │   ├── cxtype_resolve_user_defined_type ── resolve_user_defined_type
// │   │   └── store_user_defined_type
// │   │       ├── hash_user_defined_type ── user_defined_type_walk / type_walk
// │   │       ├── resolve_type_cycle_info ── compute_type_dependencies ── user_defined_type_walk / type_walk
// │   │       ├── db_lookup_user_defined_type
// │   │       ├── user_defined_type_store_record ── record_is_partial, db_insert_record, field_store
// │   │       ├── user_defined_type_store_typedef ── db_insert_typedef, typedef_store
// │   │       ├── user_defined_type_store_enum ── type_decompose, db_insert_enum, enum_constant_store
// │   │       └── tu_types_record ── db_insert_tu_type
// │   └── type_decompose_function ── prototype_resolve_id ── get_dtype_from_cxtype, db_resolve_prototype
// └── dtype_store ── db_resolve_type_derivative, db_resolve_derived_type
// [Claude] signatures (type_signatures): user_defined_type_store_<kind> ── user_defined_type_get_signature, prototype_resolve_id ── prototype_get_signature,
// dtype_store ── dtype_get_signature; each ── checksum_add_str / checksum_add_int, db_lookup_type_signature, db_insert_type_signature
// [Claude] 0.9.0 5d walks: type_walk ── type_walk_atomic / _pointer / _array / _vector / _function / _root,
// type_walk_ref ── type_walk_ref_edges / _hash / _partial; user_defined_type_walk ── user_defined_type_walk_record /
// _typedef / _enum

#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdint.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "collector.h"

// root_types ids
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

// type_derivatives.qualifier_flags, and derived_types.qualifier_flags for the root
enum derivative_flag {
	DV_ptr		= 1 << 0,
	DV_const	= 1 << 1,
	DV_volatile	= 1 << 2,
	DV_restrict	= 1 << 3,
	DV_atomic	= 1 << 4,
	DV_vla		= 1 << 5,
	DV_vector	= 1 << 6
};

// records.flags, fields.flags
enum record_flag {
	RF_union	= 1 << 0,
	RF_anonymous	= 1 << 1,
	RF_typedef	= 1 << 2,
	RF_cyclic	= 1 << 3,
	RF_incomplete	= 1 << 4,
	RF_partial	= 1 << 5
};

#define MAX_LINKS	64

// One chain link before it has an id
struct link {
	int		flags;
	long		size;
};

// A type taken apart: root, the definition it names, the root's qualifiers, the chain outermost first
struct dtype {
	int		root;
	long		def_id;
	int		quals;
	int		n;
	struct link	links[MAX_LINKS];
	// the root's clang type, for a typedef root its typedef type
	CXType		base;
};

enum user_defined_type_kind {
	UDT_record	= 'R',
	UDT_typedef	= 'T',
	UDT_enum	= 'E'
};

// A record, typedef or enum of the current TU
struct user_defined_type {
	enum user_defined_type_kind	kind;
	CXCursor	decl;
	char		*loc;		// path:line:col of the declaration's expansion location
	long		file_id;
	unsigned int	line, col;

	// Tarjan
	int		index, low, on_stack;
	int		scc;		// component number, 0 until the component is found
	int		self_ref;	// refers to itself directly
	int		hashing;	// its hash is being computed
	int		hashed;
	int		incomplete;	// a record without a definition in the TU
	guint8		hash[20];

	long		id;		// row id, NONE until stored
};

struct type_state {
	// run-wide: ids are never removed
	GHashTable	*dv_ids;	// "flags:size" -> type_derivatives.id
	GHashTable	*dtype_ids;	// GBytes key -> derived_types.id
	GHashTable	*proto_ids;	// GBytes dtype_list+variadic -> prototypes.id

	// current TU
	GHashTable	*named;		// "kind loc" -> struct user_defined_type
	GHashTable	*by_decl;	// the declaration clang hands out (cursor data) -> struct user_defined_type, saves the path lookup
	GPtrArray	*stack;
	int		next_index;
	int		next_scc;
};

// What a walk over a definition's content does with the named types it meets
enum walk_mode {
	WM_edges,	// Tarjan: visit them
	WM_hash,	// feed the hash
	WM_reaches,	// set found when one is in component scc
	WM_partial	// set found when an incomplete record is reached without passing a complete one
};

struct walk {
	enum walk_mode	mode;
	struct type_state *ts;
	struct collector *coll;
	struct user_defined_type	*cur;
	GChecksum	*ck;
	int		scc;
	int		found;
	int		under_ptr;	// below a pointer or inside a function type
};

static int	type_decompose(struct collector *, CXType, struct dtype *);
static long	dtype_store(struct collector *, struct dtype *, long);
static void	type_walk(struct walk *, CXType);

//////////////////////////////////////////////
static void user_defined_type_free(gpointer data) {

	struct user_defined_type *udt = data;

	g_free(udt->loc);
	g_free(udt);
}

/////////////////////////////////
void types_init(struct collector *coll) {

	struct type_state *ts = g_new0(struct type_state, 1);

	ts->dv_ids    = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	ts->dtype_ids = g_hash_table_new_full(g_bytes_hash, g_bytes_equal, (GDestroyNotify) g_bytes_unref, NULL);
	ts->proto_ids = g_hash_table_new_full(g_bytes_hash, g_bytes_equal, (GDestroyNotify) g_bytes_unref, NULL);
	ts->named     = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, user_defined_type_free);
	ts->by_decl   = g_hash_table_new(g_direct_hash, g_direct_equal);
	ts->stack     = g_ptr_array_new();

	coll->types = ts;
}

/////////////////////////////////
// End of a TU: its named types go; after a rollback the run-wide ids are stale too
void types_tu_finish(struct collector *coll, int rolled_back) {

	struct type_state *ts = coll->types;

	g_hash_table_remove_all(ts->by_decl);
	g_hash_table_remove_all(ts->named);
	g_ptr_array_set_size(ts->stack, 0);
	ts->next_index = 0;
	ts->next_scc   = 0;

	if(rolled_back) {
		g_hash_table_remove_all(ts->dv_ids);
		g_hash_table_remove_all(ts->dtype_ids);
		g_hash_table_remove_all(ts->proto_ids);
	}
}

/////////////////////////////////
void types_free(struct collector *coll) {

	struct type_state *ts = coll->types;

	g_hash_table_destroy(ts->dv_ids);
	g_hash_table_destroy(ts->dtype_ids);
	g_hash_table_destroy(ts->proto_ids);
	g_hash_table_destroy(ts->by_decl);
	g_hash_table_destroy(ts->named);
	g_ptr_array_free(ts->stack, TRUE);
	g_free(ts);
	coll->types = NULL;
}

/////////////////////////////////
// [Claude] 0.9.0 5b root_types ids of the builtin types, by clang type kind; RT_none (0) for the rest
static const int builtin_roots[CXType_LastBuiltin + 1] = {
	[CXType_Void]		= RT_void,
	[CXType_Bool]		= RT_bool,
	[CXType_Char_U]		= RT_char,
	[CXType_Char_S]		= RT_char,
	[CXType_SChar]		= RT_schar,
	[CXType_Short]		= RT_short,
	[CXType_Int]		= RT_int,
	[CXType_Long]		= RT_long,
	[CXType_LongLong]	= RT_llong,
	[CXType_Int128]		= RT_int128,
	[CXType_UChar]		= RT_uchar,
	[CXType_UShort]		= RT_ushort,
	[CXType_UInt]		= RT_uint,
	[CXType_ULong]		= RT_ulong,
	[CXType_ULongLong]	= RT_ullong,
	[CXType_UInt128]	= RT_uint128,
	[CXType_Float]		= RT_float,
	[CXType_Double]		= RT_double,
	[CXType_LongDouble]	= RT_ldouble,
	[CXType_Float16]	= RT_float16,
	[CXType_Float128]	= RT_float128,
	[CXType_BFloat16]	= RT_bf16
};

// [Claude] 0.9.0 5b root_types ids of _Complex types, by their element type's kind
static const int complex_roots[CXType_LastBuiltin + 1] = {
	[CXType_Float]		= RT_cfloat,
	[CXType_Double]		= RT_cdouble,
	[CXType_LongDouble]	= RT_cldouble
};

// [Claude] 0.9.0 5b a builtin table's entry for a clang type kind, RT_none outside the builtin kinds
#define BUILTIN_ROOT(table, kind)	((kind) >= CXType_FirstBuiltin && (kind) <= CXType_LastBuiltin ? (table)[(kind)] : RT_none)

/////////////////////////////////
// root_types id of a builtin, RT_none when the kind isn't one
static int builtin_get_root(CXType type) {

	if(type.kind == CXType_Complex)
		return BUILTIN_ROOT(complex_roots, clang_getElementType(type).kind);

	return BUILTIN_ROOT(builtin_roots, type.kind);
}

/////////////////////////////////
static int cxtype_get_qualifiers(CXType type) {

	int quals = 0;

	if(clang_isConstQualifiedType(type))
		quals |= DV_const;

	if(clang_isVolatileQualifiedType(type))
		quals |= DV_volatile;

	if(clang_isRestrictQualifiedType(type))
		quals |= DV_restrict;

	return quals;
}

/////////////////////////////////
// The cursor that stands for a record, typedef or enum type: its definition when the TU has one
static CXCursor cxtype_get_declaration(CXType type) {

	CXCursor decl = clang_getTypeDeclaration(type);
	CXCursor def  = clang_getCursorDefinition(decl);

	return clang_Cursor_isNull(def) ? decl : def;
}

/////////////////////////////////
// A record or enum with no tag, named by a typedef (typedef struct { ... } name;): clang spells it with the
// typedef name and does not call it anonymous; its USR ends in SA@name, UA@name or EA@name
static int record_is_typedef_named(CXCursor decl) {

	char	*usr = cxstring_take(clang_getCursorUSR(decl));
	char	*last = strrchr(usr, '@');
	int	named = 0;

	if(last && last - usr >= 3 && last[-3] == '@' && last[-1] == 'A' &&
	   (last[-2] == 'S' || last[-2] == 'U' || last[-2] == 'E'))
		named = 1;
	g_free(usr);

	return named;
}

// No tag: anonymous, or named by a typedef
static int decl_is_untagged(CXCursor decl) {

	return clang_Cursor_isAnonymous(decl) || record_is_typedef_named(decl);
}

/////////////////////////////////
// The current TU's entry for a record, typedef or enum declaration, made on first sight
static struct user_defined_type * resolve_user_defined_type(struct collector *coll, enum user_defined_type_kind kind, CXCursor decl) {

	struct type_state	*ts = coll->types;
	CXFile			file = NULL;
	unsigned int		line = 0, col = 0;

	struct user_defined_type *udt = g_hash_table_lookup(ts->by_decl, (gpointer) decl.data[0]);
	if(udt && udt->kind == kind)
		return udt;

	clang_getExpansionLocation(clang_getCursorLocation(decl), &file, &line, &col, NULL);

	// a builtin (__builtin_va_list, __va_list_tag) has no location: its name tells them apart
	char *name = file ? NULL : cxstring_take(clang_getCursorSpelling(decl));
	char *path = file ? cxfile_get_path(file) : g_strdup_printf("<built-in>%s", name);
	g_free(name);
	// declarations made by one macro expansion share its expansion location (glibc's __SOCKADDR_ALLTYPES declares
	// struct sockaddr_at, sockaddr_ax25, ... in one): the spelling location and tag keep them apart
	CXFile		sfile = NULL;
	unsigned int	soffset = 0;

	clang_getSpellingLocation(clang_getCursorLocation(decl), &sfile, NULL, NULL, &soffset);

	char *tag  = decl_is_untagged(decl) ? g_strdup("") : cxstring_take(clang_getCursorSpelling(decl));
	char *key  = g_strdup_printf("%c %s:%u:%u %p:%u %s", kind, path, line, col, sfile, soffset, tag);
	g_free(tag);

	udt = g_hash_table_lookup(ts->named, key);
	if(udt) {
		g_hash_table_insert(ts->by_decl, (gpointer) decl.data[0], udt);
		g_free(key);
		g_free(path);
		return udt;
	}

	udt = g_new0(struct user_defined_type, 1);
	udt->kind	   = kind;
	udt->decl	   = decl;
	udt->loc	   = g_strdup_printf("%s:%u:%u", path, line, col);
	udt->file_id = cxfile_lookup_file_id(coll, file);
	udt->line	   = line;
	udt->col	   = col;
	udt->index   = -1;
	udt->id	   = NONE;
	if(kind == UDT_record)
		udt->incomplete = clang_Type_getSizeOf(clang_getCursorType(decl)) < 0;

	g_hash_table_insert(ts->named, key, udt);
	g_hash_table_insert(ts->by_decl, (gpointer) decl.data[0], udt);
	g_free(path);

	return udt;
}

/////////////////////////////////
// The named type a clang type's root refers to, NULL when it is not a record, typedef or enum
// ([Claude] 0.9.0 5d a switch)
static struct user_defined_type * cxtype_resolve_user_defined_type(struct collector *coll, CXType type) {

	switch(type.kind) {
		case CXType_Record:
			return resolve_user_defined_type(coll, UDT_record, cxtype_get_declaration(type));

		case CXType_Enum:
			return resolve_user_defined_type(coll, UDT_enum, cxtype_get_declaration(type));

		case CXType_Typedef:
			return resolve_user_defined_type(coll, UDT_typedef, clang_getTypeDeclaration(type));

		default:
			return NULL;
	}
}

/////////////////////////////////
// Content hashes and signatures: strings go in with their NUL, numbers as decimal strings ([Claude] 0.9.0 5d one
// pair for both, was hash_add_* and signature_add_*)
static void checksum_add_str(GChecksum *ck, const char *str) {

	g_checksum_update(ck, (const guchar *) str, strlen(str) + 1);
}

static void checksum_add_int(GChecksum *ck, long value) {

	char buf[32];
	snprintf(buf, sizeof(buf), "%ld", value);
	checksum_add_str(ck, buf);
}

static void compute_type_dependencies(struct walk *, struct user_defined_type *);
static void hash_user_defined_type(struct collector *, struct user_defined_type *);
static void user_defined_type_walk(struct walk *, struct user_defined_type *);

/////////////////////////////////
// [Claude] 0.9.0 5d Tarjan's edge to a user-defined type met in a walk
static void type_walk_ref_edges(struct walk *walk, struct user_defined_type *udt) {

	if(udt == walk->cur)
		udt->self_ref = 1;

	if(udt->index < 0) {
		struct user_defined_type *cur = walk->cur;

		compute_type_dependencies(walk, udt);
		walk->cur = cur;
		if(udt->low < cur->low)
			cur->low = udt->low;

	}
	else if(udt->on_stack && udt->index < walk->cur->low) {
		walk->cur->low = udt->index;
	}
}

/////////////////////////////////
// [Claude] 0.9.0 5d A user-defined type met in a hash walk. It is taken by kind and name, never by where it is
// written: the same typedef written in several headers (glibc's pid_t) is one type. An untagged type is only ever
// defined in place, so its location names it
static void type_walk_ref_hash(struct walk *walk, struct user_defined_type *udt) {

	char *name = cxstring_take(clang_getCursorSpelling(udt->decl));

	checksum_add_int(walk->ck, udt->kind);
	checksum_add_str(walk->ck, decl_is_untagged(udt->decl) ? udt->loc : name);
	g_free(name);

	// under a pointer, in a function's return or parameters, or as a typedef's target, that is all: whether this
	// TU sees it complete does not change the type holding it. By value, or untagged, its content hash follows
	if(walk->under_ptr && !decl_is_untagged(udt->decl))
		return;

	if(!udt->hashing) {
		hash_user_defined_type(walk->coll, udt);
		g_checksum_update(walk->ck, udt->hash, sizeof(udt->hash));
	}
}

/////////////////////////////////
// [Claude] 0.9.0 5d A user-defined type met looking for a gap: an incomplete record is one; a complete one is its own
// row's business; a typedef's target is looked at
static void type_walk_ref_partial(struct walk *walk, struct user_defined_type *udt) {

	if(udt->kind == UDT_record) {
		if(udt->incomplete)
			walk->found = 1;

	}
	else if(udt->kind == UDT_typedef) {
		user_defined_type_walk(walk, udt);
	}
}

/////////////////////////////////
// A user-defined type met in a walk ([Claude] 0.9.0 5d a switch: every mode has its function)
static void type_walk_ref(struct walk *walk, struct user_defined_type *udt) {

	switch(walk->mode) {
		case WM_edges:
			type_walk_ref_edges(walk, udt);
			break;

		case WM_hash:
			type_walk_ref_hash(walk, udt);
			break;

		case WM_reaches:
			if(udt->scc == walk->scc)
				walk->found = 1;

			break;

		case WM_partial:
			type_walk_ref_partial(walk, udt);
			break;
	}
}

/////////////////////////////////
// [Claude] 0.9.0 5d A pointer in a walk: what it points to is under a pointer; the pointee
static CXType type_walk_pointer(struct walk *walk, CXType type) {

	if(walk->mode == WM_hash)
		checksum_add_str(walk->ck, "*");

	walk->under_ptr = 1;

	return clang_getPointeeType(type);
}

/////////////////////////////////
// [Claude] 0.9.0 5d An array in a walk, with its size (a negative kind for one without); the element type
static CXType type_walk_array(struct walk *walk, CXType type) {

	if(walk->mode == WM_hash) {
		long size = type.kind == CXType_ConstantArray ? clang_getArraySize(type) : -(long) type.kind;

		checksum_add_str(walk->ck, "[]");
		checksum_add_int(walk->ck, size);
	}

	return clang_getArrayElementType(type);
}

/////////////////////////////////
// [Claude] 0.9.0 5d A vector in a walk, with its element count; the element type
static CXType type_walk_vector(struct walk *walk, CXType type) {

	if(walk->mode == WM_hash) {
		checksum_add_str(walk->ck, "vector");
		checksum_add_int(walk->ck, clang_getNumElements(type));
	}

	return clang_getElementType(type);
}

/////////////////////////////////
// [Claude] 0.9.0 5d _Atomic in a walk; the value type
static CXType type_walk_atomic(struct walk *walk, CXType type) {

	if(walk->mode == WM_hash)
		checksum_add_str(walk->ck, "atomic");

	return clang_Type_getValueType(type);
}

/////////////////////////////////
// [Claude] 0.9.0 5d A function type in a walk: its return and parameters, which don't shape a layout
static void type_walk_function(struct walk *walk, CXType type) {

	int n = clang_getNumArgTypes(type);

	if(walk->mode == WM_hash) {
		checksum_add_str(walk->ck, "()");
		checksum_add_int(walk->ck, n);
		checksum_add_int(walk->ck, clang_isFunctionTypeVariadic(type));
	}
	walk->under_ptr = 1;
	type_walk(walk, clang_getResultType(type));
	for(int i = 0; i < n; i++)
		type_walk(walk, clang_getArgType(type, i));

}

/////////////////////////////////
// [Claude] 0.9.0 5d Anything else in a walk: a builtin's root is hashed (a negative kind for one without), 1 then;
// sugar that is no builtin is replaced by its canonical type, 0 then
static int type_walk_root(struct walk *walk, CXType *type) {

	int root = builtin_get_root(*type);

	if(root == RT_none) {
		CXType canon = clang_getCanonicalType(*type);

		if(canon.kind != type->kind) {
			*type = canon;
			return 0;
		}
	}
	if(walk->mode == WM_hash) {
		checksum_add_str(walk->ck, "root");
		checksum_add_int(walk->ck, root != RT_none ? root : -(long) type->kind);
	}

	return 1;
}

/////////////////////////////////
// A type's structure: chain links, root, and the user-defined types or prototype it refers to ([Claude] 0.9.0 5d a
// switch: every kind has its function)
static void type_walk(struct walk *walk, CXType type) {

	int under_ptr = walk->under_ptr;

	for(int depth = 0; depth < 4 * MAX_LINKS; depth++) {
		if(walk->mode == WM_hash)
			checksum_add_int(walk->ck, cxtype_get_qualifiers(type));

		switch(type.kind) {
			case CXType_Elaborated:
				type = clang_Type_getNamedType(type);
				break;

			case CXType_Attributed:
			case CXType_BTFTagAttributed:
				type = clang_Type_getModifiedType(type);
				break;

			case CXType_Atomic:
				type = type_walk_atomic(walk, type);
				break;

			case CXType_Pointer:
				type = type_walk_pointer(walk, type);
				break;

			case CXType_ConstantArray:
			case CXType_IncompleteArray:
			case CXType_VariableArray:
				type = type_walk_array(walk, type);
				break;

			case CXType_Vector:
			case CXType_ExtVector:
				type = type_walk_vector(walk, type);
				break;

			case CXType_Record:
			case CXType_Enum:
			case CXType_Typedef:
				type_walk_ref(walk, cxtype_resolve_user_defined_type(walk->coll, type));
				walk->under_ptr = under_ptr;
				return;

			case CXType_FunctionProto:
			case CXType_FunctionNoProto:
				type_walk_function(walk, type);
				walk->under_ptr = under_ptr;
				return;

			default:
				if(type_walk_root(walk, &type)) {
					walk->under_ptr = under_ptr;
					return;
				}
				break;
		}
	}
	walk->under_ptr = under_ptr;
}

/////////////////////////////////
// An anonymous struct or union member; clang spells it with the path its TU included the header by
// ("union s::(anonymous at sub/../h.h:1:19)"), so its name is taken as empty
static int field_is_anonymous_member(CXCursor field) {

	CXType type = clang_getCursorType(field);

	if(type.kind == CXType_Elaborated)
		type = clang_Type_getNamedType(type);

	if(type.kind != CXType_Record)
		return 0;

	CXCursor decl = cxtype_get_declaration(type);

	return clang_Cursor_isAnonymousRecordDecl(decl);
}

/////////////////////////////////
static enum CXVisitorResult type_walk_field(CXCursor field, CXClientData data) {

	struct walk *walk = data;

	if(walk->mode == WM_hash) {
		char *name = field_is_anonymous_member(field) ? g_strdup("") : cxstring_take(clang_getCursorSpelling(field));
		checksum_add_str(walk->ck, name);
		g_free(name);
		checksum_add_int(walk->ck, clang_Cursor_getOffsetOfField(field));
		checksum_add_int(walk->ck, clang_Cursor_isBitField(field) ? clang_getFieldDeclBitWidth(field) : -1);
	}
	type_walk(walk, clang_getCursorType(field));

	return CXVisit_Continue;
}

/////////////////////////////////
static enum CXChildVisitResult type_walk_constant(CXCursor cursor, CXCursor parent, CXClientData data) {

	struct walk *walk = data;

	if(clang_getCursorKind(cursor) == CXCursor_EnumConstantDecl) {
		char *name = cxstring_take(clang_getCursorSpelling(cursor));
		checksum_add_str(walk->ck, name);
		g_free(name);
		checksum_add_int(walk->ck, clang_getEnumConstantDeclValue(cursor));
	}

	return CXChildVisit_Continue;
}

/////////////////////////////////
// [Claude] 0.9.0 5d A record's content in a walk: union or not and its size for the hash, then its fields; an
// incomplete record has no fields to visit
static void user_defined_type_walk_record(struct walk *walk, struct user_defined_type *udt) {

	CXType	type = clang_getCursorType(udt->decl);
	long	size = clang_Type_getSizeOf(type);

	if(walk->mode == WM_hash) {
		checksum_add_int(walk->ck, clang_getCursorKind(udt->decl) == CXCursor_UnionDecl);
		checksum_add_int(walk->ck, size);
	}
	if(size >= 0)
		clang_Type_visitFields(type, type_walk_field, walk);

}

/////////////////////////////////
// [Claude] 0.9.0 5d A typedef's content in a walk: a typedef names its target, it does not hold it, so for the hash
// the target is taken by name
static void user_defined_type_walk_typedef(struct walk *walk, struct user_defined_type *udt) {

	int under_ptr = walk->under_ptr;

	if(walk->mode == WM_hash)
		walk->under_ptr = 1;

	type_walk(walk, clang_getTypedefDeclUnderlyingType(udt->decl));
	walk->under_ptr = under_ptr;
}

/////////////////////////////////
// [Claude] 0.9.0 5d An enum's content in a walk: its base and constants, for the hash only
static void user_defined_type_walk_enum(struct walk *walk, struct user_defined_type *udt) {

	if(walk->mode != WM_hash)
		return;

	type_walk(walk, clang_getEnumDeclIntegerType(udt->decl));
	clang_visitChildren(udt->decl, type_walk_constant, walk);
}

/////////////////////////////////
// A named type's content: a record's fields, a typedef's underlying type, an enum's base and constants
// ([Claude] 0.9.0 5d a switch: every kind has its function)
static void user_defined_type_walk(struct walk *walk, struct user_defined_type *udt) {

	if(walk->mode == WM_hash) {
		char *name = cxstring_take(clang_getCursorSpelling(udt->decl));
		checksum_add_int(walk->ck, udt->kind);
		checksum_add_str(walk->ck, decl_is_untagged(udt->decl) ? "" : name);
		g_free(name);
	}

	switch(udt->kind) {
		case UDT_record:
			user_defined_type_walk_record(walk, udt);
			break;

		case UDT_typedef:
			user_defined_type_walk_typedef(walk, udt);
			break;

		case UDT_enum:
			user_defined_type_walk_enum(walk, udt);
			break;
	}
}

/////////////////////////////////
// Tarjan's strongly connected components over the named types, through pointers too: the cycles, for
// is_cyclic. The hash doesn't need them: it doesn't follow pointers, and by value nothing can cycle
static void compute_type_dependencies(struct walk *walk, struct user_defined_type *udt) {

	struct type_state *ts = walk->ts;

	udt->index    = udt->low = ts->next_index++;
	udt->on_stack = 1;
	g_ptr_array_add(ts->stack, udt);

	walk->cur = udt;
	user_defined_type_walk(walk, udt);

	if(udt->low != udt->index)
		return;

	// n is the root of a component: pop it
	int		scc = ++ts->next_scc;
	GPtrArray	*members = g_ptr_array_new();
	struct user_defined_type	*member;

	do {
		member = g_ptr_array_steal_index(ts->stack, ts->stack->len - 1);
		member->on_stack = 0;
		member->scc	    = scc;
		g_ptr_array_add(members, member);
	} while(member != udt);

	// a component of more than one, or one that refers to itself, is a cycle
	if(members->len > 1 || udt->self_ref) {
		for(unsigned int i = 0; i < members->len; i++)
			((struct user_defined_type *) g_ptr_array_index(members, i))->self_ref = 1;
	}

	g_ptr_array_free(members, TRUE);
}

/////////////////////////////////
// A named type's content hash; the types it holds by value are hashed first
static void hash_user_defined_type(struct collector *coll, struct user_defined_type *udt) {

	if(udt->hashed)
		return;

	struct walk walk = { .mode = WM_hash, .ts = coll->types, .coll = coll, .cur = udt };

	udt->hashing = 1;
	walk.ck = g_checksum_new(G_CHECKSUM_SHA1);
	user_defined_type_walk(&walk, udt);

	gsize len = sizeof(udt->hash);
	g_checksum_get_digest(walk.ck, udt->hash, &len);
	g_checksum_free(walk.ck);
	udt->hashing = 0;
	udt->hashed  = 1;
}

/////////////////////////////////
// A named type's cycle component, for is_cyclic
static void resolve_type_cycle_info(struct collector *coll, struct user_defined_type *udt) {

	if(udt->index >= 0)
		return;

	struct walk walk = { .mode = WM_edges, .ts = coll->types, .coll = coll };
	compute_type_dependencies(&walk, udt);
}

/////////////////////////////////
// Does a complete record refer to an incomplete one, through its fields' pointers, arrays, typedefs and
// function types; a complete record it refers to is not followed
static int record_is_partial(struct collector *coll, struct user_defined_type *udt) {

	struct walk walk = { .mode = WM_partial, .ts = coll->types, .coll = coll, .cur = udt };
	user_defined_type_walk(&walk, udt);

	return walk.found;
}

/////////////////////////////////
// Does a type lead back to a member of component scc
static int type_has_cycle(struct collector *coll, CXType type, int scc) {

	struct walk walk = { .mode = WM_reaches, .ts = coll->types, .coll = coll, .scc = scc };
	type_walk(&walk, type);

	return walk.found;
}

/////////////////////////////////
struct field_ctx {
	struct collector	*coll;
	struct user_defined_type		*rec;
	int			idx;
};

/////////////////////////////////
static enum CXVisitorResult field_store(CXCursor field, CXClientData data) {

	struct field_ctx	*fc = data;
	long			offset = clang_Cursor_getOffsetOfField(field);
	int			flags = 0;

	if(field_is_anonymous_member(field))
		flags |= RF_anonymous;

	CXType field_type = clang_getCursorType(field);

	if(fc->rec->self_ref && type_has_cycle(fc->coll, field_type, fc->rec->scc))
		flags |= RF_cyclic;

	char *name = cxstring_take(clang_getCursorSpelling(field));

	db_insert_field(fc->coll, fc->rec->id, fc->idx++, (flags & RF_anonymous) ? "" : name,
		flags, offset, clang_Cursor_isBitField(field) ? clang_getFieldDeclBitWidth(field) : -1,
		get_dtype_from_cxtype(fc->coll, clang_getCursorType(field)));
	g_free(name);

	return CXVisit_Continue;
}

/////////////////////////////////
static enum CXChildVisitResult enum_constant_store(CXCursor cursor, CXCursor parent, CXClientData data) {

	struct field_ctx *fc = data;

	if(clang_getCursorKind(cursor) == CXCursor_EnumConstantDecl) {
		char *name = cxstring_take(clang_getCursorSpelling(cursor));
		db_insert_enum_constant(fc->coll, fc->rec->id, name, clang_getEnumConstantDeclValue(cursor));
		g_free(name);
	}

	return CXChildVisit_Continue;
}

/////////////////////////////////
// A typedef's chain and canonical type: unwind one typedef layer at a time, keeping the outer links
static void typedef_store(struct collector *coll, struct user_defined_type *udt) {

	CXType		underlying = clang_getTypedefDeclUnderlyingType(udt->decl);
	long		resolved   = get_dtype_from_cxtype(coll, clang_getCanonicalType(underlying));
	struct dtype	dtype;
	GArray		*chain = g_array_new(FALSE, FALSE, sizeof(uint32_t));

	if(type_decompose(coll, underlying, &dtype) || resolved == 0) {
		g_array_free(chain, TRUE);
		return;
	}

	while(dtype.root == RT_typedef) {
		uint32_t step = dtype_store(coll, &dtype, resolved);
		g_array_append_val(chain, step);

		struct dtype inner;
		if(type_decompose(coll, clang_getTypedefDeclUnderlyingType(clang_getTypeDeclaration(dtype.base)), &inner))
			break;

		if(dtype.n + inner.n > MAX_LINKS)
			break;

		// the layer's qualifiers go on the underlying type's outermost level
		if(inner.n > 0)
			inner.links[0].flags |= dtype.quals;
		else
			inner.quals |= dtype.quals;

		memmove(inner.links + dtype.n, inner.links, inner.n * sizeof(struct link));
		memcpy(inner.links, dtype.links, dtype.n * sizeof(struct link));
		inner.n += dtype.n;
		dtype = inner;
	}

	long canonical = dtype_store(coll, &dtype, resolved);
	db_set_typedef(coll, udt->id, chain->data, chain->len * sizeof(uint32_t), canonical);
	g_array_free(chain, TRUE);
}

/////////////////////////////////
// root_types id of a named type: the type_signatures and tu_types kind of its row
static int root_of_user_defined_type(struct user_defined_type *udt) {

	if(udt->kind == UDT_typedef)
		return RT_typedef;

	if(udt->kind == UDT_enum)
		return RT_enum;

	if(clang_getCursorKind(udt->decl) == CXCursor_UnionDecl)
		return RT_union;

	return RT_struct;
}

/////////////////////////////////
// [Claude] A new typedef, record or enum row's signature: kind, content hash ([Claude] 0.9.0 step 6.2: no location,
// as the row). Stored before the row's content, which may refer back to it
static void user_defined_type_get_signature(struct collector *coll, struct user_defined_type *udt) {

	GChecksum *ck = g_checksum_new(G_CHECKSUM_SHA1);

	checksum_add_str(ck, "N");
	checksum_add_int(ck, root_of_user_defined_type(udt));
	g_checksum_update(ck, udt->hash, sizeof(udt->hash));

	db_insert_type_signature(coll, root_of_user_defined_type(udt), udt->id, signature_finish(ck));
}

/////////////////////////////////
// The TU saw this row: a shared row may hold another TU's choice among equivalent types (same name and
// hash, written elsewhere), and tu_types says which one this TU used. Returns the row id
static long tu_types_record(struct collector *coll, struct user_defined_type *udt) {

	if(udt->id == NONE)
		return NONE;

	db_insert_tu_type(coll, root_of_user_defined_type(udt), udt->id);

	return udt->id;
}

/////////////////////////////////
// [Claude] 0.9.0 5d A new record's row (label: its name, "" when untagged), then its fields when it is complete
static void user_defined_type_store_record(struct collector *coll, struct user_defined_type *udt, const char *label) {

	CXType			type = clang_getCursorType(udt->decl);
	long			size = clang_Type_getSizeOf(type);
	struct field_ctx	fc = { .coll = coll, .rec = udt };
	int			flags = (clang_getCursorKind(udt->decl) == CXCursor_UnionDecl ? RF_union : 0) |
					(decl_is_untagged(udt->decl) ? RF_anonymous : 0) |
					(record_is_typedef_named(udt->decl) ? RF_typedef : 0) |
					(udt->self_ref ? RF_cyclic : 0) |
					(size < 0 ? RF_incomplete : (record_is_partial(coll, udt) ? RF_partial : 0));

	udt->id = db_insert_record(coll, label, udt->file_id, udt->line, udt->col, udt->hash, sizeof(udt->hash), flags, size);
	if(udt->id != NONE)
		user_defined_type_get_signature(coll, udt);		// [Claude]

	if(udt->id != NONE && size >= 0)
		clang_Type_visitFields(type, field_store, &fc);

}

/////////////////////////////////
// [Claude] 0.9.0 5d A new typedef's row (label: its name), then its target
static void user_defined_type_store_typedef(struct collector *coll, struct user_defined_type *udt, const char *label) {

	udt->id = db_insert_typedef(coll, label, udt->file_id, udt->line, udt->col, udt->hash, sizeof(udt->hash));
	if(udt->id == NONE)
		return;

	user_defined_type_get_signature(coll, udt);		// [Claude]
	typedef_store(coll, udt);
}

/////////////////////////////////
// [Claude] 0.9.0 5d A new enum's row (label: its name, "" when untagged) with its base's root, then its constants
static void user_defined_type_store_enum(struct collector *coll, struct user_defined_type *udt, const char *label) {

	struct field_ctx	fc = { .coll = coll, .rec = udt };
	CXType			integer = clang_getCanonicalType(clang_getEnumDeclIntegerType(udt->decl));
	struct dtype		base;
	int			root = type_decompose(coll, integer, &base) ? RT_int : base.root;

	udt->id = db_insert_enum(coll, label, udt->file_id, udt->line, udt->col, udt->hash, sizeof(udt->hash), root);
	if(udt->id == NONE)
		return;

	user_defined_type_get_signature(coll, udt);		// [Claude]
	clang_visitChildren(udt->decl, enum_constant_store, &fc);
}

/////////////////////////////////
// A named type's row, and its content when the row is new; returns its id ([Claude] 0.9.0 5d a switch: every kind
// has its function)
static long store_user_defined_type(struct collector *coll, struct user_defined_type *udt) {

	if(udt->id != NONE)
		return udt->id;

	hash_user_defined_type(coll, udt);

	udt->id = db_lookup_user_defined_type(coll, udt->kind, udt->hash, sizeof(udt->hash));	// [Claude] 0.9.0 step 6.2 by content
	if(udt->id != NONE)
		return tu_types_record(coll, udt);

	resolve_type_cycle_info(coll, udt);

	char		*name = cxstring_take(clang_getCursorSpelling(udt->decl));
	const char	*label = decl_is_untagged(udt->decl) ? "" : name;

	switch(udt->kind) {
		case UDT_record:
			user_defined_type_store_record(coll, udt, label);
			break;

		case UDT_typedef:
			user_defined_type_store_typedef(coll, udt, label);
			break;

		case UDT_enum:
			user_defined_type_store_enum(coll, udt, label);
			break;
	}

	g_free(name);

	return tu_types_record(coll, udt);
}

/////////////////////////////////
// [Claude] A new prototype row's signature: is_variadic, then the signature of each type of its dtype_list
static void prototype_get_signature(struct collector *coll, long proto, const uint32_t *list, int n, int variadic) {

	GChecksum *ck = g_checksum_new(G_CHECKSUM_SHA1);

	checksum_add_str(ck, "P");
	checksum_add_int(ck, variadic);
	for(int i = 0; i < n; i++)
		checksum_add_int(ck, list[i] ? db_lookup_type_signature(coll, 0, list[i]) : 0);

	db_insert_type_signature(coll, RT_function, proto, signature_finish(ck));
}

/////////////////////////////////
// A function type's prototype row: dtype_list is the return type, then the parameters
static long prototype_resolve_id(struct collector *coll, CXType type) {

	struct type_state	*ts = coll->types;
	int			n = clang_getNumArgTypes(type);
	int			variadic = clang_isFunctionTypeVariadic(type) ? 1 : 0;
	GArray			*list = g_array_new(FALSE, FALSE, sizeof(uint32_t));
	uint32_t		id;

	if(n < 0)
		n = 0;

	id = get_dtype_from_cxtype(coll, clang_getResultType(type));
	g_array_append_val(list, id);
	for(int i = 0; i < n; i++) {
		id = get_dtype_from_cxtype(coll, clang_getArgType(type, i));
		g_array_append_val(list, id);
	}

	gsize	len = list->len * sizeof(uint32_t);
	guint8	*key = g_malloc(len + 1);

	memcpy(key, list->data, len);
	key[len] = variadic;

	GBytes		*bkey = g_bytes_new_take(key, len + 1);
	gpointer	value;
	long		proto = NONE;

	if(g_hash_table_lookup_extended(ts->proto_ids, bkey, NULL, &value)) {
		proto = GPOINTER_TO_SIZE(value);
		g_bytes_unref(bkey);
	}
	else {
		proto = db_resolve_prototype(coll, (const uint32_t *) list->data, list->len, variadic);
		if(proto != NONE) {
			g_hash_table_insert(ts->proto_ids, bkey, GSIZE_TO_POINTER(proto));
			prototype_get_signature(coll, proto, (const uint32_t *) list->data, list->len, variadic);	// [Claude]
		}
		else
			g_bytes_unref(bkey);
	}
	g_array_free(list, TRUE);

	return proto == NONE ? 0 : proto;
}

/////////////////////////////////
// [Claude] 0.9.0 5d A pointer, array or vector: a chain link with the qualifiers on it (quals); *type becomes what it
// leads to. Non-zero when the chain is too long
static int type_decompose_link(struct dtype *dtype, CXType *type, int quals) {

	enum CXTypeKind kind = type->kind;

	if(dtype->n == MAX_LINKS)
		return -1;

	struct link *link = &dtype->links[dtype->n++];

	link->flags = quals;
	link->size  = 0;

	if(kind == CXType_Pointer) {
		link->flags |= DV_ptr;
		*type = clang_getPointeeType(*type);
	}
	else if(kind == CXType_Vector || kind == CXType_ExtVector) {
		link->flags |= DV_vector;
		link->size   = clang_getNumElements(*type);
		*type = clang_getElementType(*type);
	}
	else {
		if(kind == CXType_ConstantArray)
			link->size = clang_getArraySize(*type);

		if(kind == CXType_VariableArray)
			link->flags |= DV_vla;

		*type = clang_getArrayElementType(*type);
	}

	return 0;
}

/////////////////////////////////
// [Claude] 0.9.0 5d A record, enum or typedef root with its qualifiers (quals), the type stored. Non-zero when it
// could not be stored
static int type_decompose_user_defined(struct collector *coll, CXType type, int quals, struct dtype *dtype) {

	struct user_defined_type *udt = cxtype_resolve_user_defined_type(coll, type);

	dtype->root   = root_of_user_defined_type(udt);
	dtype->quals  = quals;
	dtype->base   = type;
	dtype->def_id = store_user_defined_type(coll, udt);

	return dtype->def_id == NONE ? -1 : 0;
}

/////////////////////////////////
// [Claude] 0.9.0 5d A function type root with its qualifiers (quals), its prototype stored. Non-zero when it could
// not be stored
static int type_decompose_function(struct collector *coll, CXType type, int quals, struct dtype *dtype) {

	dtype->root   = RT_function;
	dtype->quals  = quals;
	dtype->base   = type;
	dtype->def_id = prototype_resolve_id(coll, type);

	return dtype->def_id == 0 ? -1 : 0;
}

/////////////////////////////////
// [Claude] 0.9.0 5d Anything else: a builtin root with its qualifiers (quals), 0; sugar that is no builtin, *type
// becomes its canonical type, 1; unsupported, -1
static int type_decompose_root(CXType *type, int quals, struct dtype *dtype) {

	dtype->root = builtin_get_root(*type);
	if(dtype->root == RT_none) {
		CXType canon = clang_getCanonicalType(*type);

		if(canon.kind == type->kind)
			return -1;

		*type = canon;
		return 1;
	}
	dtype->quals = quals;
	dtype->base  = *type;

	return 0;
}

/////////////////////////////////
// Take a clang type apart: chain links outermost first, then the root with its qualifiers and definition.
// The root's definition is stored here; the chain is stored by dtype_store. Non-zero when unsupported
// ([Claude] 0.9.0 5d a switch: links and roots have their functions)
static int type_decompose(struct collector *coll, CXType type, struct dtype *dtype) {

	int pending = 0;
	int status;

	memset(dtype, 0, sizeof(*dtype));

	for(int depth = 0; depth < 4 * MAX_LINKS; depth++) {
		int quals = pending | cxtype_get_qualifiers(type);

		// sugar carries the qualifiers to the type it leads to; a link takes them
		pending = quals;
		switch(type.kind) {
			case CXType_Elaborated:
				type = clang_Type_getNamedType(type);
				break;

			case CXType_Attributed:
			case CXType_BTFTagAttributed:
				type = clang_Type_getModifiedType(type);
				break;

			case CXType_Atomic:
				pending |= DV_atomic;
				type = clang_Type_getValueType(type);
				break;

			case CXType_Pointer:
			case CXType_ConstantArray:
			case CXType_IncompleteArray:
			case CXType_VariableArray:
			case CXType_Vector:
			case CXType_ExtVector:
				if(type_decompose_link(dtype, &type, quals))
					return -1;

				pending = 0;
				break;

			case CXType_Record:
			case CXType_Enum:
			case CXType_Typedef:
				return type_decompose_user_defined(coll, type, quals, dtype);

			case CXType_FunctionProto:
			case CXType_FunctionNoProto:
				return type_decompose_function(coll, type, quals, dtype);

			default:
				status = type_decompose_root(&type, quals, dtype);
				if(status <= 0)
					return status;

				break;
		}
	}

	return -1;
}

/////////////////////////////////
static long dtype_lookup_id(struct collector *coll, struct link *link) {

	struct type_state	*ts = coll->types;
	char			*key = g_strdup_printf("%d:%ld", link->flags, link->size);
	gpointer		value;

	if(g_hash_table_lookup_extended(ts->dv_ids, key, NULL, &value)) {
		g_free(key);
		return GPOINTER_TO_SIZE(value);
	}

	long id = db_resolve_type_derivative(coll, link->flags, link->size);
	if(id != NONE)
		g_hash_table_insert(ts->dv_ids, key, GSIZE_TO_POINTER(id));
	else
		g_free(key);

	return id;
}

/////////////////////////////////
// [Claude] A new derived_types row's signature: root, the root's qualifiers, the signature of the definition the
// root names (0 for none), then each chain link's qualifier_flags and size_array
static void dtype_get_signature(struct collector *coll, long id, struct dtype *dtype) {

	GChecksum *ck = g_checksum_new(G_CHECKSUM_SHA1);

	checksum_add_str(ck, "D");
	checksum_add_int(ck, dtype->root);
	checksum_add_int(ck, dtype->quals);
	checksum_add_int(ck, dtype->def_id ? db_lookup_type_signature(coll, dtype->root, dtype->def_id) : 0);
	for(int i = 0; i < dtype->n; i++) {
		checksum_add_int(ck, dtype->links[i].flags);
		checksum_add_int(ck, dtype->links[i].size);
	}

	db_insert_type_signature(coll, 0, id, signature_finish(ck));
}

/////////////////////////////////
// The derived_types row of a taken-apart type; resolved is the fully resolved type's id, 0 for this row itself
static long dtype_store(struct collector *coll, struct dtype *dtype, long resolved) {

	struct type_state	*ts = coll->types;
	uint32_t		chain[MAX_LINKS];

	for(int i = 0; i < dtype->n; i++) {
		long id = dtype_lookup_id(coll, &dtype->links[i]);
		if(id == NONE)
			return 0;

		chain[i] = id;
	}

	// root, definition, qualifiers, chain
	gsize	len = 3 * sizeof(int64_t) + dtype->n * sizeof(uint32_t);
	guint8	*key = g_malloc(len);
	int64_t	head[3] = { dtype->root, dtype->def_id, dtype->quals };

	memcpy(key, head, sizeof(head));
	memcpy(key + sizeof(head), chain, dtype->n * sizeof(uint32_t));

	GBytes		*bkey = g_bytes_new_take(key, len);
	gpointer	value;

	if(g_hash_table_lookup_extended(ts->dtype_ids, bkey, NULL, &value)) {
		g_bytes_unref(bkey);
		return GPOINTER_TO_SIZE(value);
	}

	long id = db_resolve_derived_type(coll, dtype->root, dtype->def_id, dtype->quals, chain, dtype->n * sizeof(uint32_t), resolved);
	if(id != NONE) {
		g_hash_table_insert(ts->dtype_ids, bkey, GSIZE_TO_POINTER(id));
		dtype_get_signature(coll, id, dtype);		// [Claude]
		return id;
	}
	g_bytes_unref(bkey);

	return 0;
}

/////////////////////////////////
// derived_types id of a clang type, storing whatever it is built from; 0 when the type is unsupported
long get_dtype_from_cxtype(struct collector *coll, CXType type) {

	struct dtype dtype, canon;

	if(type.kind == CXType_Invalid || type_decompose(coll, type, &dtype))
		return 0;

	// the fully resolved type: this one, when nothing in it is a typedef
	if(type_decompose(coll, clang_getCanonicalType(type), &canon))
		return dtype_store(coll, &dtype, 0);

	int same = canon.root == dtype.root && canon.def_id == dtype.def_id && canon.quals == dtype.quals && canon.n == dtype.n &&
		   memcmp(canon.links, dtype.links, dtype.n * sizeof(struct link)) == 0;

	if(same)
		return dtype_store(coll, &dtype, 0);

	long resolved = dtype_store(coll, &canon, 0);

	return dtype_store(coll, &dtype, resolved);
}

/////////////////////////////////
// The type of a referenced or defined declaration; an enum constant stands for its enum
long get_dtype_from_decl(struct collector *coll, CXCursor decl) {

	if(clang_getCursorKind(decl) == CXCursor_EnumConstantDecl)
		decl = clang_getCursorSemanticParent(decl);

	return get_dtype_from_cxtype(coll, clang_getCursorType(decl));
}
