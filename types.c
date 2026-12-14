// [Claude] 0.9.0 types: Redwood's type tables (db/sapling.sql, TYPES)
//
// type_id() turns a clang type into a derived_types row, storing every type beneath it first: the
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
// ├── peel_type
// │   ├── root_of_builtin
// │   ├── named_for
// │   ├── store_named
// │   │   ├── named_hash ── walk_named / walk_type
// │   │   ├── named_scc ── tarjan ── walk_named / walk_type
// │   │   ├── record_partial ── walk_named / walk_type
// │   │   ├── sql_find_named / sql_insert_record / sql_insert_typedef / sql_insert_enum
// │   │   ├── tu_saw ── sql_insert_tu_type
// │   │   ├── store_fields ── type_id
// │   │   ├── store_typedef ── peel_type, store_dtype, type_id
// │   │   └── store_constants
// │   └── prototype_id ── type_id, sql_prototype
// └── store_dtype ── sql_type_derivative, sql_derived_type
// [Claude] signatures (type_signatures): store_named ── named_signature, prototype_id ── proto_signature,
// store_dtype ── dtype_signature; each ── sig_str / sig_int, sql_type_signature, sql_insert_type_signature

#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<stdint.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "sapling.h"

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
	long long	size;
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

enum named_kind {
	NK_record	= 'R',
	NK_typedef	= 'T',
	NK_enum		= 'E'
};

// A record, typedef or enum of the current TU
struct named {
	enum named_kind	kind;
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
	GHashTable	*named;		// "kind loc" -> struct named
	GHashTable	*by_decl;	// the declaration clang hands out (cursor data) -> struct named, saves the path lookup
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
	struct named	*cur;
	GChecksum	*ck;
	int		scc;
	int		found;
	int		under_ptr;	// below a pointer or inside a function type
};

static int	peel_type(struct collector *, CXType, struct dtype *);
static long	store_dtype(struct collector *, struct dtype *, long);
static void	walk_type(struct walk *, CXType);

/////////////////////////////////
static char * cx_take(CXString s) {

	const char *c = clang_getCString(s);
	char *copy = g_strdup(c ? c : "");
	clang_disposeString(s);

	return copy;
}

/////////////////////////////////
static void free_named(gpointer p) {

	struct named *n = p;

	g_free(n->loc);
	g_free(n);
}

/////////////////////////////////
void types_init(struct collector *coll) {

	struct type_state *ts = g_new0(struct type_state, 1);

	ts->dv_ids    = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	ts->dtype_ids = g_hash_table_new_full(g_bytes_hash, g_bytes_equal, (GDestroyNotify) g_bytes_unref, NULL);
	ts->proto_ids = g_hash_table_new_full(g_bytes_hash, g_bytes_equal, (GDestroyNotify) g_bytes_unref, NULL);
	ts->named     = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_named);
	ts->by_decl   = g_hash_table_new(g_direct_hash, g_direct_equal);
	ts->stack     = g_ptr_array_new();

	coll->types = ts;
}

/////////////////////////////////
// End of a TU: its named types go; after a rollback the run-wide ids are stale too
void types_tu_done(struct collector *coll, int rolled_back) {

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
// root_types id of a builtin, RT_none when the kind isn't one
static int root_of_builtin(CXType t) {

	switch(t.kind) {
		case CXType_Void:	return RT_void;
		case CXType_Bool:	return RT_bool;
		case CXType_Char_U:
		case CXType_Char_S:	return RT_char;
		case CXType_SChar:	return RT_schar;
		case CXType_Short:	return RT_short;
		case CXType_Int:	return RT_int;
		case CXType_Long:	return RT_long;
		case CXType_LongLong:	return RT_llong;
		case CXType_Int128:	return RT_int128;
		case CXType_UChar:	return RT_uchar;
		case CXType_UShort:	return RT_ushort;
		case CXType_UInt:	return RT_uint;
		case CXType_ULong:	return RT_ulong;
		case CXType_ULongLong:	return RT_ullong;
		case CXType_UInt128:	return RT_uint128;
		case CXType_Float:	return RT_float;
		case CXType_Double:	return RT_double;
		case CXType_LongDouble:	return RT_ldouble;
		case CXType_Float16:	return RT_float16;
		case CXType_Float128:	return RT_float128;
		case CXType_BFloat16:	return RT_bf16;
		case CXType_Complex:
			switch(clang_getElementType(t).kind) {
				case CXType_Float:	return RT_cfloat;
				case CXType_Double:	return RT_cdouble;
				case CXType_LongDouble:	return RT_cldouble;
				default:		return RT_none;
			}
		default:		return RT_none;
	}
}

/////////////////////////////////
static int type_quals(CXType t) {

	return (clang_isConstQualifiedType(t)	 ? DV_const	: 0) |
	       (clang_isVolatileQualifiedType(t) ? DV_volatile	: 0) |
	       (clang_isRestrictQualifiedType(t) ? DV_restrict	: 0);
}

/////////////////////////////////
// The cursor that stands for a record, typedef or enum type: its definition when the TU has one
static CXCursor type_decl(CXType t) {

	CXCursor decl = clang_getTypeDeclaration(t);
	CXCursor def  = clang_getCursorDefinition(decl);

	return clang_Cursor_isNull(def) ? decl : def;
}

/////////////////////////////////
// A record or enum with no tag, named by a typedef (typedef struct { ... } name;): clang spells it with the
// typedef name and does not call it anonymous; its USR ends in SA@name, UA@name or EA@name
static int typedef_named(CXCursor decl) {

	char	*usr = cx_take(clang_getCursorUSR(decl));
	char	*last = strrchr(usr, '@');
	int	named = 0;

	if(last && last - usr >= 3 && last[-3] == '@' && last[-1] == 'A' &&
	   (last[-2] == 'S' || last[-2] == 'U' || last[-2] == 'E'))
		named = 1;
	g_free(usr);

	return named;
}

// No tag: anonymous, or named by a typedef
static int untagged(CXCursor decl) {

	return clang_Cursor_isAnonymous(decl) || typedef_named(decl);
}

/////////////////////////////////
// The current TU's entry for a record, typedef or enum declaration, made on first sight
static struct named * named_for(struct collector *coll, enum named_kind kind, CXCursor decl) {

	struct type_state	*ts = coll->types;
	CXFile			file = NULL;
	unsigned int		line = 0, col = 0;

	struct named *n = g_hash_table_lookup(ts->by_decl, (gpointer) decl.data[0]);
	if(n && n->kind == kind)
		return n;

	clang_getExpansionLocation(clang_getCursorLocation(decl), &file, &line, &col, NULL);

	// a builtin (__builtin_va_list, __va_list_tag) has no location: its name tells them apart
	char *name = file ? NULL : cx_take(clang_getCursorSpelling(decl));
	char *path = file ? cxfile_path(file) : g_strdup_printf("<built-in>%s", name);
	g_free(name);
	// declarations made by one macro expansion share its expansion location (glibc's __SOCKADDR_ALLTYPES declares
	// struct sockaddr_at, sockaddr_ax25, ... in one): the spelling location and tag keep them apart
	CXFile		sfile = NULL;
	unsigned int	soffset = 0;

	clang_getSpellingLocation(clang_getCursorLocation(decl), &sfile, NULL, NULL, &soffset);

	char *tag  = untagged(decl) ? g_strdup("") : cx_take(clang_getCursorSpelling(decl));
	char *key  = g_strdup_printf("%c %s:%u:%u %p:%u %s", kind, path, line, col, sfile, soffset, tag);
	g_free(tag);

	n = g_hash_table_lookup(ts->named, key);
	if(n) {
		g_hash_table_insert(ts->by_decl, (gpointer) decl.data[0], n);
		g_free(key);
		g_free(path);
		return n;
	}

	n = g_new0(struct named, 1);
	n->kind	   = kind;
	n->decl	   = decl;
	n->loc	   = g_strdup_printf("%s:%u:%u", path, line, col);
	n->file_id = file_id_for(coll, file);
	n->line	   = line;
	n->col	   = col;
	n->index   = -1;
	n->id	   = NONE;
	if(kind == NK_record)
		n->incomplete = clang_Type_getSizeOf(clang_getCursorType(decl)) < 0;
	g_hash_table_insert(ts->named, key, n);
	g_hash_table_insert(ts->by_decl, (gpointer) decl.data[0], n);
	g_free(path);

	return n;
}

/////////////////////////////////
// The named type a clang type's root refers to, NULL when it is not a record, typedef or enum
static struct named * named_of_type(struct collector *coll, CXType t) {

	switch(t.kind) {
		case CXType_Record:	return named_for(coll, NK_record, type_decl(t));
		case CXType_Enum:	return named_for(coll, NK_enum, type_decl(t));
		case CXType_Typedef:	return named_for(coll, NK_typedef, clang_getTypeDeclaration(t));
		default:		return NULL;
	}
}

/////////////////////////////////
static void hash_str(struct walk *w, const char *s) {

	g_checksum_update(w->ck, (const guchar *) s, strlen(s) + 1);
}

/////////////////////////////////
static void hash_int(struct walk *w, long long v) {

	char buf[32];
	snprintf(buf, sizeof(buf), "%lld", v);
	hash_str(w, buf);
}

static void tarjan(struct walk *, struct named *);
static void named_hash(struct collector *, struct named *);
static void walk_named(struct walk *, struct named *);

/////////////////////////////////
// A named type met in a walk
static void walk_ref(struct walk *w, struct named *n) {

	switch(w->mode) {
		case WM_edges:
			if(n == w->cur)
				n->self_ref = 1;
			if(n->index < 0) {
				struct named *cur = w->cur;
				tarjan(w, n);
				w->cur = cur;
				if(n->low < cur->low)
					cur->low = n->low;
			}
			else if(n->on_stack && n->index < w->cur->low) {
				w->cur->low = n->index;
			}
			break;

		case WM_hash:
			// A type is taken by kind and name, never by where it is written: the same typedef written in
			// several headers (glibc's pid_t) is one type. An untagged type is only ever defined in place, so
			// its location names it
			{
				char *name = cx_take(clang_getCursorSpelling(n->decl));
				hash_int(w, n->kind);
				hash_str(w, untagged(n->decl) ? n->loc : name);
				g_free(name);
			}
			// under a pointer, in a function's return or parameters, or as a typedef's target, that is all:
			// whether this TU sees it complete does not change the type holding it. By value, or untagged,
			// its content hash follows
			if(w->under_ptr && !untagged(n->decl))
				break;
			if(!n->hashing) {
				named_hash(w->coll, n);
				g_checksum_update(w->ck, n->hash, sizeof(n->hash));
			}
			break;

		case WM_reaches:
			if(n->scc == w->scc)
				w->found = 1;
			break;

		case WM_partial:
			// an incomplete record is a gap; a complete one is its own row's business
			if(n->kind == NK_record) {
				if(n->incomplete)
					w->found = 1;
			}
			else if(n->kind == NK_typedef) {
				walk_named(w, n);
			}
			break;
	}
}

/////////////////////////////////
// A type's structure: chain links, root, and the named types or prototype it refers to
static void walk_type(struct walk *w, CXType t) {

	int under_ptr = w->under_ptr;

	for(int depth = 0; depth < 4 * MAX_LINKS; depth++) {
		int quals = type_quals(t);

		if(w->mode == WM_hash)
			hash_int(w, quals);

		switch(t.kind) {
			case CXType_Elaborated:		t = clang_Type_getNamedType(t);		continue;
			case CXType_Attributed:
			case CXType_BTFTagAttributed:	t = clang_Type_getModifiedType(t);	continue;
			case CXType_Atomic:
				if(w->mode == WM_hash)
					hash_str(w, "atomic");
				t = clang_Type_getValueType(t);
				continue;
			case CXType_Pointer:
				if(w->mode == WM_hash)
					hash_str(w, "*");
				w->under_ptr = 1;
				t = clang_getPointeeType(t);
				continue;
			case CXType_ConstantArray:
			case CXType_IncompleteArray:
			case CXType_VariableArray:
				if(w->mode == WM_hash) {
					hash_str(w, "[]");
					hash_int(w, t.kind == CXType_ConstantArray ? clang_getArraySize(t) : -(long long) t.kind);
				}
				t = clang_getArrayElementType(t);
				continue;
			case CXType_Vector:
			case CXType_ExtVector:
				if(w->mode == WM_hash) {
					hash_str(w, "vector");
					hash_int(w, clang_getNumElements(t));
				}
				t = clang_getElementType(t);
				continue;
			case CXType_Record:
			case CXType_Enum:
			case CXType_Typedef:
				walk_ref(w, named_of_type(w->coll, t));
				w->under_ptr = under_ptr;
				return;
			case CXType_FunctionProto:
			case CXType_FunctionNoProto: {
				int n = clang_getNumArgTypes(t);

				if(w->mode == WM_hash) {
					hash_str(w, "()");
					hash_int(w, n);
					hash_int(w, clang_isFunctionTypeVariadic(t));
				}
				// a function's return and parameters don't shape a layout
				w->under_ptr = 1;
				walk_type(w, clang_getResultType(t));
				for(int i = 0; i < n; i++)
					walk_type(w, clang_getArgType(t, i));
				w->under_ptr = under_ptr;
				return;
			}
			default: {
				int root = root_of_builtin(t);

				if(root == RT_none) {
					CXType c = clang_getCanonicalType(t);
					if(c.kind != t.kind) {
						t = c;
						continue;
					}
				}
				if(w->mode == WM_hash) {
					hash_str(w, "root");
					hash_int(w, root != RT_none ? root : -(long long) t.kind);
				}
				w->under_ptr = under_ptr;
				return;
			}
		}
	}
	w->under_ptr = under_ptr;
}

/////////////////////////////////
// An anonymous struct or union member; clang spells it with the path its TU included the header by
// ("union s::(anonymous at sub/../h.h:1:19)"), so its name is taken as empty
static int anonymous_member(CXCursor field) {

	CXType t = clang_getCursorType(field);

	if(t.kind == CXType_Elaborated)
		t = clang_Type_getNamedType(t);

	return t.kind == CXType_Record && clang_Cursor_isAnonymousRecordDecl(type_decl(t));
}

/////////////////////////////////
static enum CXVisitorResult walk_field(CXCursor field, CXClientData data) {

	struct walk *w = data;

	if(w->mode == WM_hash) {
		char *name = anonymous_member(field) ? g_strdup("") : cx_take(clang_getCursorSpelling(field));
		hash_str(w, name);
		g_free(name);
		hash_int(w, clang_Cursor_getOffsetOfField(field));
		hash_int(w, clang_Cursor_isBitField(field) ? clang_getFieldDeclBitWidth(field) : -1);
	}
	walk_type(w, clang_getCursorType(field));

	return CXVisit_Continue;
}

/////////////////////////////////
static enum CXChildVisitResult walk_constant(CXCursor cursor, CXCursor parent, CXClientData data) {

	struct walk *w = data;

	if(clang_getCursorKind(cursor) == CXCursor_EnumConstantDecl) {
		char *name = cx_take(clang_getCursorSpelling(cursor));
		hash_str(w, name);
		g_free(name);
		hash_int(w, clang_getEnumConstantDeclValue(cursor));
	}

	return CXChildVisit_Continue;
}

/////////////////////////////////
// A named type's content: a record's fields, a typedef's underlying type, an enum's base and constants
static void walk_named(struct walk *w, struct named *n) {

	if(w->mode == WM_hash) {
		char *name = cx_take(clang_getCursorSpelling(n->decl));
		hash_int(w, n->kind);
		hash_str(w, untagged(n->decl) ? "" : name);
		g_free(name);
	}

	switch(n->kind) {
		case NK_record: {
			CXType		t = clang_getCursorType(n->decl);
			long long	size = clang_Type_getSizeOf(t);

			if(w->mode == WM_hash) {
				hash_int(w, clang_getCursorKind(n->decl) == CXCursor_UnionDecl);
				hash_int(w, size);
			}
			// an incomplete record has no fields to visit
			if(size >= 0)
				clang_Type_visitFields(t, walk_field, w);
			break;
		}
		case NK_typedef:
			// a typedef names its target, it does not hold it: for the hash, the target is taken by name
		{
			int under_ptr = w->under_ptr;

			if(w->mode == WM_hash)
				w->under_ptr = 1;
			walk_type(w, clang_getTypedefDeclUnderlyingType(n->decl));
			w->under_ptr = under_ptr;
			break;
		}
		case NK_enum:
			if(w->mode == WM_hash) {
				walk_type(w, clang_getEnumDeclIntegerType(n->decl));
				clang_visitChildren(n->decl, walk_constant, w);
			}
			break;
	}
}

/////////////////////////////////
// Tarjan's strongly connected components over the named types, through pointers too: the cycles, for
// is_cyclic. The hash doesn't need them: it doesn't follow pointers, and by value nothing can cycle
static void tarjan(struct walk *w, struct named *n) {

	struct type_state *ts = w->ts;

	n->index    = n->low = ts->next_index++;
	n->on_stack = 1;
	g_ptr_array_add(ts->stack, n);

	w->cur = n;
	walk_named(w, n);

	if(n->low != n->index)
		return;

	// n is the root of a component: pop it
	int		scc = ++ts->next_scc;
	GPtrArray	*members = g_ptr_array_new();
	struct named	*m;

	do {
		m = g_ptr_array_steal_index(ts->stack, ts->stack->len - 1);
		m->on_stack = 0;
		m->scc	    = scc;
		g_ptr_array_add(members, m);
	} while(m != n);

	// a component of more than one, or one that refers to itself, is a cycle
	if(members->len > 1 || n->self_ref) {
		for(unsigned int i = 0; i < members->len; i++)
			((struct named *) g_ptr_array_index(members, i))->self_ref = 1;
	}

	g_ptr_array_free(members, TRUE);
}

/////////////////////////////////
// A named type's content hash; the types it holds by value are hashed first
static void named_hash(struct collector *coll, struct named *n) {

	if(n->hashed)
		return;

	struct walk w = { .mode = WM_hash, .ts = coll->types, .coll = coll, .cur = n };

	n->hashing = 1;
	w.ck = g_checksum_new(G_CHECKSUM_SHA1);
	walk_named(&w, n);

	gsize len = sizeof(n->hash);
	g_checksum_get_digest(w.ck, n->hash, &len);
	g_checksum_free(w.ck);
	n->hashing = 0;
	n->hashed  = 1;
}

/////////////////////////////////
// A named type's cycle component, for is_cyclic
static void named_scc(struct collector *coll, struct named *n) {

	if(n->index >= 0)
		return;

	struct walk w = { .mode = WM_edges, .ts = coll->types, .coll = coll };
	tarjan(&w, n);
}

/////////////////////////////////
// Does a complete record refer to an incomplete one, through its fields' pointers, arrays, typedefs and
// function types; a complete record it refers to is not followed
static int record_partial(struct collector *coll, struct named *n) {

	struct walk w = { .mode = WM_partial, .ts = coll->types, .coll = coll, .cur = n };
	walk_named(&w, n);

	return w.found;
}

/////////////////////////////////
// Does a type lead back to a member of component scc
static int type_reaches(struct collector *coll, CXType t, int scc) {

	struct walk w = { .mode = WM_reaches, .ts = coll->types, .coll = coll, .scc = scc };
	walk_type(&w, t);

	return w.found;
}

/////////////////////////////////
struct field_ctx {
	struct collector	*coll;
	struct named		*rec;
	int			idx;
};

/////////////////////////////////
static enum CXVisitorResult store_field(CXCursor field, CXClientData data) {

	struct field_ctx	*fc = data;
	long long		offset = clang_Cursor_getOffsetOfField(field);
	int			flags = 0;

	if(anonymous_member(field))
		flags |= RF_anonymous;
	if(fc->rec->self_ref && type_reaches(fc->coll, clang_getCursorType(field), fc->rec->scc))
		flags |= RF_cyclic;

	char *name = cx_take(clang_getCursorSpelling(field));

	sql_insert_field(fc->coll, fc->rec->id, fc->idx++, (flags & RF_anonymous) ? "" : name,
		flags, offset, clang_Cursor_isBitField(field) ? clang_getFieldDeclBitWidth(field) : -1,
		type_id(fc->coll, clang_getCursorType(field)));
	g_free(name);

	return CXVisit_Continue;
}

/////////////////////////////////
static enum CXChildVisitResult store_constant(CXCursor cursor, CXCursor parent, CXClientData data) {

	struct field_ctx *fc = data;

	if(clang_getCursorKind(cursor) == CXCursor_EnumConstantDecl) {
		char *name = cx_take(clang_getCursorSpelling(cursor));
		sql_insert_enum_constant(fc->coll, fc->rec->id, name, clang_getEnumConstantDeclValue(cursor));
		g_free(name);
	}

	return CXChildVisit_Continue;
}

/////////////////////////////////
// A typedef's chain and canonical type: unwind one typedef layer at a time, keeping the outer links
static void store_typedef(struct collector *coll, struct named *n) {

	CXType		underlying = clang_getTypedefDeclUnderlyingType(n->decl);
	long		resolved   = type_id(coll, clang_getCanonicalType(underlying));
	struct dtype	d;
	GArray		*chain = g_array_new(FALSE, FALSE, sizeof(uint32_t));

	if(peel_type(coll, underlying, &d) || resolved == 0) {
		g_array_free(chain, TRUE);
		return;
	}

	while(d.root == RT_typedef) {
		uint32_t step = store_dtype(coll, &d, resolved);
		g_array_append_val(chain, step);

		struct dtype inner;
		if(peel_type(coll, clang_getTypedefDeclUnderlyingType(clang_getTypeDeclaration(d.base)), &inner))
			break;
		if(d.n + inner.n > MAX_LINKS)
			break;

		// the layer's qualifiers go on the underlying type's outermost level
		if(inner.n > 0)
			inner.links[0].flags |= d.quals;
		else
			inner.quals |= d.quals;

		memmove(inner.links + d.n, inner.links, inner.n * sizeof(struct link));
		memcpy(inner.links, d.links, d.n * sizeof(struct link));
		inner.n += d.n;
		d = inner;
	}

	long canonical = store_dtype(coll, &d, resolved);
	sql_set_typedef(coll, n->id, chain->data, chain->len * sizeof(uint32_t), canonical);
	g_array_free(chain, TRUE);
}

/////////////////////////////////
// [Claude] signatures: strings go in with their NUL, numbers as decimal strings (as the content hash does)
static void sig_str(GChecksum *ck, const char *s) {

	g_checksum_update(ck, (const guchar *) s, strlen(s) + 1);
}

static void sig_int(GChecksum *ck, long long v) {

	char buf[32];
	snprintf(buf, sizeof(buf), "%lld", v);
	sig_str(ck, buf);
}

/////////////////////////////////
// [Claude] The signature: the first 8 bytes of the SHA1, big-endian; frees the checksum
// [Claude] 0.9.0 not static: db/sql.c makes the typespace signature with it
int64_t sig_done(GChecksum *ck) {

	guint8		digest[20];
	gsize		len = sizeof(digest);
	uint64_t	v = 0;

	g_checksum_get_digest(ck, digest, &len);
	g_checksum_free(ck);
	for(int i = 0; i < 8; i++)
		v = (v << 8) | digest[i];

	return (int64_t) v;
}

/////////////////////////////////
// root_types id of a named type: the type_signatures and tu_types kind of its row
static int named_root(struct named *n) {

	return n->kind == NK_typedef ? RT_typedef :
	       n->kind == NK_enum    ? RT_enum :
	       clang_getCursorKind(n->decl) == CXCursor_UnionDecl ? RT_union : RT_struct;
}

/////////////////////////////////
// [Claude] A new typedef, record or enum row's signature: kind, content hash ([Claude] 0.9.0 step 6.2: no location,
// as the row). Stored before the row's content, which may refer back to it
static void named_signature(struct collector *coll, struct named *n) {

	GChecksum *ck = g_checksum_new(G_CHECKSUM_SHA1);

	sig_str(ck, "N");
	sig_int(ck, named_root(n));
	g_checksum_update(ck, n->hash, sizeof(n->hash));

	sql_insert_type_signature(coll, named_root(n), n->id, sig_done(ck));
}

/////////////////////////////////
// The TU saw this row: a shared row may hold another TU's choice among equivalent types (same name and
// hash, written elsewhere), and tu_types says which one this TU used. Returns the row id
static long tu_saw(struct collector *coll, struct named *n) {

	if(n->id == NONE)
		return NONE;

	sql_insert_tu_type(coll, named_root(n), n->id);

	return n->id;
}

/////////////////////////////////
// A named type's row, and its content when the row is new; returns its id
static long store_named(struct collector *coll, struct named *n) {

	if(n->id != NONE)
		return n->id;

	named_hash(coll, n);

	n->id = sql_find_named(coll, n->kind, n->hash, sizeof(n->hash));	// [Claude] 0.9.0 step 6.2 by content
	if(n->id != NONE)
		return tu_saw(coll, n);

	named_scc(coll, n);

	char			*name = cx_take(clang_getCursorSpelling(n->decl));
	const char		*label = untagged(n->decl) ? "" : name;
	struct field_ctx	fc = { .coll = coll, .rec = n };

	switch(n->kind) {
		case NK_record: {
			CXType		t = clang_getCursorType(n->decl);
			long long	size = clang_Type_getSizeOf(t);
			int		flags = (clang_getCursorKind(n->decl) == CXCursor_UnionDecl ? RF_union : 0) |
					(untagged(n->decl) ? RF_anonymous : 0) |
					(typedef_named(n->decl) ? RF_typedef : 0) |
					(n->self_ref ? RF_cyclic : 0) |
					(size < 0 ? RF_incomplete : (record_partial(coll, n) ? RF_partial : 0));

			n->id = sql_insert_record(coll, label, n->file_id, n->line, n->col, n->hash, sizeof(n->hash), flags, size);
			if(n->id != NONE)
				named_signature(coll, n);		// [Claude]
			if(n->id != NONE && size >= 0)
				clang_Type_visitFields(t, store_field, &fc);
			break;
		}
		case NK_typedef:
			n->id = sql_insert_typedef(coll, label, n->file_id, n->line, n->col, n->hash, sizeof(n->hash));
			if(n->id != NONE) {
				named_signature(coll, n);		// [Claude]
				store_typedef(coll, n);
			}
			break;
		case NK_enum: {
			struct dtype base;
			int root = peel_type(coll, clang_getCanonicalType(clang_getEnumDeclIntegerType(n->decl)), &base) ? RT_int : base.root;

			n->id = sql_insert_enum(coll, label, n->file_id, n->line, n->col, n->hash, sizeof(n->hash), root);
			if(n->id != NONE) {
				named_signature(coll, n);		// [Claude]
				clang_visitChildren(n->decl, store_constant, &fc);
			}
			break;
		}
	}
	g_free(name);

	return tu_saw(coll, n);
}

/////////////////////////////////
// [Claude] A new prototype row's signature: is_variadic, then the signature of each type of its dtype_list
static void proto_signature(struct collector *coll, long proto, const uint32_t *list, int n, int variadic) {

	GChecksum *ck = g_checksum_new(G_CHECKSUM_SHA1);

	sig_str(ck, "P");
	sig_int(ck, variadic);
	for(int i = 0; i < n; i++)
		sig_int(ck, list[i] ? sql_type_signature(coll, 0, list[i]) : 0);

	sql_insert_type_signature(coll, RT_function, proto, sig_done(ck));
}

/////////////////////////////////
// A function type's prototype row: dtype_list is the return type, then the parameters
static long prototype_id(struct collector *coll, CXType t) {

	struct type_state	*ts = coll->types;
	int			n = clang_getNumArgTypes(t);
	int			variadic = clang_isFunctionTypeVariadic(t) ? 1 : 0;
	GArray			*list = g_array_new(FALSE, FALSE, sizeof(uint32_t));
	uint32_t		id;

	if(n < 0)
		n = 0;

	id = type_id(coll, clang_getResultType(t));
	g_array_append_val(list, id);
	for(int i = 0; i < n; i++) {
		id = type_id(coll, clang_getArgType(t, i));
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
		proto = sql_prototype(coll, (const uint32_t *) list->data, list->len, variadic);
		if(proto != NONE) {
			g_hash_table_insert(ts->proto_ids, bkey, GSIZE_TO_POINTER(proto));
			proto_signature(coll, proto, (const uint32_t *) list->data, list->len, variadic);	// [Claude]
		}
		else
			g_bytes_unref(bkey);
	}
	g_array_free(list, TRUE);

	return proto == NONE ? 0 : proto;
}

/////////////////////////////////
// Take a clang type apart: chain links outermost first, then the root with its qualifiers and definition.
// The root's definition is stored here; the chain is stored by store_dtype. Non-zero when unsupported
static int peel_type(struct collector *coll, CXType t, struct dtype *d) {

	int pending = 0;

	memset(d, 0, sizeof(*d));

	for(int depth = 0; depth < 4 * MAX_LINKS; depth++) {
		int quals = pending | type_quals(t);

		switch(t.kind) {
			case CXType_Elaborated:
				pending = quals;
				t = clang_Type_getNamedType(t);
				continue;
			case CXType_Attributed:
			case CXType_BTFTagAttributed:
				pending = quals;
				t = clang_Type_getModifiedType(t);
				continue;
			case CXType_Atomic:
				pending = quals | DV_atomic;
				t = clang_Type_getValueType(t);
				continue;
			case CXType_Pointer:
			case CXType_ConstantArray:
			case CXType_IncompleteArray:
			case CXType_VariableArray:
			case CXType_Vector:
			case CXType_ExtVector: {
				if(d->n == MAX_LINKS)
					return -1;

				struct link *l = &d->links[d->n++];
				l->flags = quals;
				l->size	 = 0;
				pending	 = 0;

				if(t.kind == CXType_Pointer) {
					l->flags |= DV_ptr;
					t = clang_getPointeeType(t);
				}
				else if(t.kind == CXType_Vector || t.kind == CXType_ExtVector) {
					l->flags |= DV_vector;
					l->size	  = clang_getNumElements(t);
					t = clang_getElementType(t);
				}
				else {
					if(t.kind == CXType_ConstantArray)
						l->size = clang_getArraySize(t);
					if(t.kind == CXType_VariableArray)
						l->flags |= DV_vla;
					t = clang_getArrayElementType(t);
				}
				continue;
			}
			case CXType_Record:
			case CXType_Enum:
			case CXType_Typedef: {
				struct named *n = named_of_type(coll, t);

				d->root	  = t.kind == CXType_Typedef ? RT_typedef :
					    t.kind == CXType_Enum    ? RT_enum :
					    clang_getCursorKind(n->decl) == CXCursor_UnionDecl ? RT_union : RT_struct;
				d->quals  = quals;
				d->base	  = t;
				d->def_id = store_named(coll, n);
				return d->def_id == NONE ? -1 : 0;
			}
			case CXType_FunctionProto:
			case CXType_FunctionNoProto:
				d->root	  = RT_function;
				d->quals  = quals;
				d->base	  = t;
				d->def_id = prototype_id(coll, t);
				return d->def_id == 0 ? -1 : 0;
			default:
				d->root = root_of_builtin(t);
				if(d->root == RT_none) {
					CXType c = clang_getCanonicalType(t);
					if(c.kind == t.kind)
						return -1;
					pending = quals;
					t = c;
					continue;
				}
				d->quals = quals;
				d->base	 = t;
				return 0;
		}
	}

	return -1;
}

/////////////////////////////////
static long derivative_id(struct collector *coll, struct link *l) {

	struct type_state	*ts = coll->types;
	char			*key = g_strdup_printf("%d:%lld", l->flags, l->size);
	gpointer		value;

	if(g_hash_table_lookup_extended(ts->dv_ids, key, NULL, &value)) {
		g_free(key);
		return GPOINTER_TO_SIZE(value);
	}

	long id = sql_type_derivative(coll, l->flags, l->size);
	if(id != NONE)
		g_hash_table_insert(ts->dv_ids, key, GSIZE_TO_POINTER(id));
	else
		g_free(key);

	return id;
}

/////////////////////////////////
// [Claude] A new derived_types row's signature: root, the root's qualifiers, the signature of the definition the
// root names (0 for none), then each chain link's qualifier_flags and size_array
static void dtype_signature(struct collector *coll, long id, struct dtype *d) {

	GChecksum *ck = g_checksum_new(G_CHECKSUM_SHA1);

	sig_str(ck, "D");
	sig_int(ck, d->root);
	sig_int(ck, d->quals);
	sig_int(ck, d->def_id ? sql_type_signature(coll, d->root, d->def_id) : 0);
	for(int i = 0; i < d->n; i++) {
		sig_int(ck, d->links[i].flags);
		sig_int(ck, d->links[i].size);
	}

	sql_insert_type_signature(coll, 0, id, sig_done(ck));
}

/////////////////////////////////
// The derived_types row of a taken-apart type; resolved is the fully resolved type's id, 0 for this row itself
static long store_dtype(struct collector *coll, struct dtype *d, long resolved) {

	struct type_state	*ts = coll->types;
	uint32_t		chain[MAX_LINKS];

	for(int i = 0; i < d->n; i++) {
		long id = derivative_id(coll, &d->links[i]);
		if(id == NONE)
			return 0;
		chain[i] = id;
	}

	// root, definition, qualifiers, chain
	gsize	len = 3 * sizeof(int64_t) + d->n * sizeof(uint32_t);
	guint8	*key = g_malloc(len);
	int64_t	head[3] = { d->root, d->def_id, d->quals };

	memcpy(key, head, sizeof(head));
	memcpy(key + sizeof(head), chain, d->n * sizeof(uint32_t));

	GBytes		*bkey = g_bytes_new_take(key, len);
	gpointer	value;

	if(g_hash_table_lookup_extended(ts->dtype_ids, bkey, NULL, &value)) {
		g_bytes_unref(bkey);
		return GPOINTER_TO_SIZE(value);
	}

	long id = sql_derived_type(coll, d->root, d->def_id, d->quals, chain, d->n * sizeof(uint32_t), resolved);
	if(id != NONE) {
		g_hash_table_insert(ts->dtype_ids, bkey, GSIZE_TO_POINTER(id));
		dtype_signature(coll, id, d);		// [Claude]
		return id;
	}
	g_bytes_unref(bkey);

	return 0;
}

/////////////////////////////////
// derived_types id of a clang type, storing whatever it is built from; 0 when the type is unsupported
long type_id(struct collector *coll, CXType t) {

	struct dtype d, c;

	if(t.kind == CXType_Invalid || peel_type(coll, t, &d))
		return 0;

	// the fully resolved type: this one, when nothing in it is a typedef
	if(peel_type(coll, clang_getCanonicalType(t), &c))
		return store_dtype(coll, &d, 0);

	int same = c.root == d.root && c.def_id == d.def_id && c.quals == d.quals && c.n == d.n &&
		   memcmp(c.links, d.links, d.n * sizeof(struct link)) == 0;

	if(same)
		return store_dtype(coll, &d, 0);

	long resolved = store_dtype(coll, &c, 0);

	return store_dtype(coll, &d, resolved);
}

/////////////////////////////////
// The type of a referenced or defined declaration; an enum constant stands for its enum
long type_of_decl(struct collector *coll, CXCursor decl) {

	if(clang_getCursorKind(decl) == CXCursor_EnumConstantDecl)
		decl = clang_getCursorSemanticParent(decl);

	return type_id(coll, clang_getCursorType(decl));
}
