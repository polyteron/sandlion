// [Claude] 0.9.0 5e.2, 5e.4 types.c (store layer): type rows. types.c takes clang types apart, hashes and orders the
// user-defined ones; the rows, their signatures, tu_types and the id caches are here
//
// derived_type_store
// ├── type_derivative_store ── db_lookup_type_derivative, db_insert_type_derivative
// ├── db_lookup_derived_type, db_insert_derived_type, db_set_derived_type_resolved
// └── derived_type_store_signature ── checksum_add_*, db_lookup_type_signature, signature_finish, db_insert_type_signature
// prototype_store
// ├── db_lookup_prototype, db_insert_prototype, db_insert_proto_param
// └── prototype_store_signature ── checksum_add_*, db_lookup_type_signature, signature_finish, db_insert_type_signature
// user_defined_type_lookup ── db_lookup_user_defined_type
// record_store ── db_insert_record, type_row_store_signature
// typedef_store ── db_insert_typedef, type_row_store_signature
// enum_store ── db_insert_enum, type_row_store_signature
// type_row_store_signature ── checksum_add_*, signature_finish, db_insert_type_signature
// field_store ── db_insert_field
// enum_constant_store ── db_insert_enum_constant
// typedef_set_chain ── db_set_typedef
// tu_type_store ── db_insert_tu_type
// prototype_lookup_of_dtype ── db_lookup_prototype_of_dtype
// user_defined_type_lookup_of_dtype ── db_lookup_user_defined_type_of_dtype
// enum_constant_lookup ── db_lookup_enum_constant

#include<stdio.h>
#include<string.h>
#include<stdint.h>
#include<glib.h>

#include "collector.h"

////////////////////
// [Claude] 0.9.0 5e.4 A type_derivatives row (a chain link), found or added; cached run-wide. NONE when it cannot be
// added. Was types.c dtype_lookup_id
static long type_derivative_store(struct collector *coll, const struct link *link) {

	struct store	*store = coll->store;
	char		*key = g_strdup_printf("%d:%ld", link->flags, link->size);
	gpointer	value;

	if(g_hash_table_lookup_extended(store->dv_ids, key, NULL, &value)) {
		g_free(key);
		return GPOINTER_TO_SIZE(value);
	}

	long id = db_lookup_type_derivative(coll, link->flags, link->size);

	if(id == NONE)
		id = db_insert_type_derivative(coll, link->flags, link->size);

	if(id != NONE)
		g_hash_table_insert(store->dv_ids, key, GSIZE_TO_POINTER(id));
	else
		g_free(key);

	return id;
}

////////////////////
// [Claude] A derived_types row's signature: root, the root's qualifiers, the signature of the definition the root
// names (0 for none), then each chain link's qualifier_flags and size_array. Was types.c dtype_get_signature
static void derived_type_store_signature(struct collector *coll, long id, int root, long def_id, int quals, const struct link *links, int n) {

	GChecksum *ck = g_checksum_new(G_CHECKSUM_SHA1);

	checksum_add_str(ck, "D");
	checksum_add_int(ck, root);
	checksum_add_int(ck, quals);
	checksum_add_int(ck, def_id ? db_lookup_type_signature(coll, root, def_id) : 0);
	for(int i = 0; i < n; i++) {
		checksum_add_int(ck, links[i].flags);
		checksum_add_int(ck, links[i].size);
	}

	db_insert_type_signature(coll, 0, id, signature_finish(ck));
}

////////////////////
// The derived_types row of a taken-apart type: root, the definition it names, the root's qualifiers, n chain links
// outermost first; resolved is the fully resolved type's id, 0 for this row itself. Found or added, cached
// run-wide, its signature stored. 0 when it cannot be stored. Was types.c dtype_store
long derived_type_store(struct collector *coll, int root, long def_id, int quals, const struct link *links, int n, long resolved) {

	struct store	*store = coll->store;
	uint32_t	chain[n > 0 ? n : 1];

	for(int i = 0; i < n; i++) {
		long id = type_derivative_store(coll, &links[i]);
		if(id == NONE)
			return 0;

		chain[i] = id;
	}

	// root, definition, qualifiers, chain
	gsize	len = 3 * sizeof(int64_t) + n * sizeof(uint32_t);
	guint8	*key = g_malloc(len);
	int64_t	head[3] = { root, def_id, quals };

	memcpy(key, head, sizeof(head));
	memcpy(key + sizeof(head), chain, n * sizeof(uint32_t));

	GBytes		*bkey = g_bytes_new_take(key, len);
	gpointer	value;

	if(g_hash_table_lookup_extended(store->dtype_ids, bkey, NULL, &value)) {
		g_bytes_unref(bkey);
		return GPOINTER_TO_SIZE(value);
	}

	long id = db_lookup_derived_type(coll, root, def_id, quals, chain, n * sizeof(uint32_t));

	if(id == NONE) {
		id = db_insert_derived_type(coll, root, def_id, quals, chain, n * sizeof(uint32_t), resolved);
		if(id != NONE && resolved == 0)
			db_set_derived_type_resolved(coll, id);

	}
	if(id == NONE) {
		g_bytes_unref(bkey);
		return 0;
	}
	g_hash_table_insert(store->dtype_ids, bkey, GSIZE_TO_POINTER(id));
	derived_type_store_signature(coll, id, root, def_id, quals, links, n);		// [Claude]

	return id;
}

////////////////////
// [Claude] A prototype row's signature: is_variadic, then the signature of each type of its dtype_list. Was types.c
// prototype_get_signature
static void prototype_store_signature(struct collector *coll, long proto, const uint32_t *list, int n, int variadic) {

	GChecksum *ck = g_checksum_new(G_CHECKSUM_SHA1);

	checksum_add_str(ck, "P");
	checksum_add_int(ck, variadic);
	for(int i = 0; i < n; i++)
		checksum_add_int(ck, list[i] ? db_lookup_type_signature(coll, 0, list[i]) : 0);

	db_insert_type_signature(coll, RT_function, proto, signature_finish(ck));
}

////////////////////
// A prototype row: dtype_list (n ids) is the return type, then the parameters (proto_params, at most 128). Found or
// added, cached run-wide, its signature stored. NONE when it cannot be stored. Was the store half of types.c
// prototype_resolve_id and db_resolve_prototype
long prototype_store(struct collector *coll, const uint32_t *list, int n, int variadic) {

	struct store	*store = coll->store;
	gsize		len = n * sizeof(uint32_t);
	guint8		*key = g_malloc(len + 1);

	memcpy(key, list, len);
	key[len] = variadic;

	GBytes		*bkey = g_bytes_new_take(key, len + 1);
	gpointer	value;

	if(g_hash_table_lookup_extended(store->proto_ids, bkey, NULL, &value)) {
		g_bytes_unref(bkey);
		return GPOINTER_TO_SIZE(value);
	}

	long proto = db_lookup_prototype(coll, list, n, variadic);

	if(proto == NONE) {
		proto = db_insert_prototype(coll, list, n, variadic);
		for(int i = 1; proto != NONE && i < n && i <= 128; i++)
			db_insert_proto_param(coll, proto, i - 1, list[i]);

	}
	if(proto == NONE) {
		g_bytes_unref(bkey);
		return NONE;
	}
	g_hash_table_insert(store->proto_ids, bkey, GSIZE_TO_POINTER(proto));
	prototype_store_signature(coll, proto, list, n, variadic);	// [Claude]

	return proto;
}

////////////////////
// A user-defined type's row by kind ('R' record, 'T' typedef, 'E' enum) and content hash, NONE when it has none
long user_defined_type_lookup(struct collector *coll, int kind, const void *hash, int hash_len) {

	return db_lookup_user_defined_type(coll, kind, hash, hash_len);
}

////////////////////
// [Claude] A new typedef, record or enum row's signature: kind, content hash ([Claude] 0.9.0 step 6.2: no location,
// as the row). Stored before the row's content, which may refer back to it. Was types.c
// user_defined_type_get_signature
static void type_row_store_signature(struct collector *coll, long id, struct type_row *row) {

	GChecksum *ck = g_checksum_new(G_CHECKSUM_SHA1);

	checksum_add_str(ck, "N");
	checksum_add_int(ck, row->root);
	g_checksum_update(ck, row->hash, row->hash_len);

	db_insert_type_signature(coll, row->root, id, signature_finish(ck));
}

////////////////////
// A new record's row (flags RF_*, size -1 when incomplete) and its signature; its id, NONE when it cannot be added
long record_store(struct collector *coll, struct type_row *row, int flags, long size) {

	long id = db_insert_record(coll, row->label, row->file_id, row->line, row->col, row->hash, row->hash_len, flags, size);

	if(id != NONE)
		type_row_store_signature(coll, id, row);

	return id;
}

////////////////////
// A new typedef's row and its signature; its id, NONE when it cannot be added
long typedef_store(struct collector *coll, struct type_row *row) {

	long id = db_insert_typedef(coll, row->label, row->file_id, row->line, row->col, row->hash, row->hash_len);

	if(id != NONE)
		type_row_store_signature(coll, id, row);

	return id;
}

////////////////////
// A new enum's row (base_root: its base type's root) and its signature; its id, NONE when it cannot be added
long enum_store(struct collector *coll, struct type_row *row, int base_root) {

	long id = db_insert_enum(coll, row->label, row->file_id, row->line, row->col, row->hash, row->hash_len, base_root);

	if(id != NONE)
		type_row_store_signature(coll, id, row);

	return id;
}

////////////////////
// A record's field: position, name ("" for an anonymous member), flags RF_*, byte offset, bit width (-1 for none),
// dtype
void field_store(struct collector *coll, long record_id, int idx, const char *name, int flags, long offset, int bit_width, long dtype_id) {

	db_insert_field(coll, record_id, idx, name, flags, offset, bit_width, dtype_id);
}

////////////////////
// An enum's constant: name and value
void enum_constant_store(struct collector *coll, long enum_id, const char *name, long value) {

	db_insert_enum_constant(coll, enum_id, name, value);
}

////////////////////
// A typedef's chain (n derived_types ids, one per typedef layer) and canonical type
void typedef_set_chain(struct collector *coll, long typedef_id, const uint32_t *chain, int n, long canonical) {

	db_set_typedef(coll, typedef_id, chain, n * sizeof(uint32_t), canonical);
}

////////////////////
// The TU saw this user-defined type's row (root: its root_types id)
void tu_type_store(struct collector *coll, int root, long id) {

	db_insert_tu_type(coll, root, id);
}

////////////////////
// The prototype a function dtype names, NONE for none
long prototype_lookup_of_dtype(struct collector *coll, long dtype_id) {

	return db_lookup_prototype_of_dtype(coll, dtype_id);
}

////////////////////
// The record ('R') or enum ('E') a dtype names, NONE for none
long user_defined_type_lookup_of_dtype(struct collector *coll, long dtype_id, int kind) {

	return db_lookup_user_defined_type_of_dtype(coll, dtype_id, kind);
}

////////////////////
// An enum constant's row by its enum and name, NONE for none
long enum_constant_lookup(struct collector *coll, long enum_id, const char *name) {

	return db_lookup_enum_constant(coll, enum_id, name);
}
