// [Claude] 0.9.0 5e.3 functions.c (store layer): TUs, functions with their trees, blocks and edges, entity-space
// function bodies, parameters, function declarations, and file-scope initializers' trees. sandlion.c decides what
// to collect and hands the function data here
//
// tu_store ── db_insert_tu
// tu_remove ── db_delete_tu
// function_lookup_body ── db_lookup_body
// function_store ── db_insert_function, db_insert_body
// function_set_declaration ── db_set_function_declaration
// param_store ── db_insert_param
// initializer_store ── db_insert_nodes, db_set_initializer

#include<glib.h>
#include<clang-c/Index.h>

#include "collector.h"

////////////////////
// A TU's row, from its source file and argument hash; its id, NONE when it cannot be added
long tu_store(struct collector *coll, long file_id, GBytes *args_hash) {

	return db_insert_tu(coll, file_id, args_hash);
}

////////////////////
// Remove a TU (re-collected, or an archive member no longer pulled): its own functions, trees and the rest; the
// entity space it used stays for the garbage collection. SQLITE_OK or the error
int tu_remove(struct collector *coll, long tu_id) {

	return db_delete_tu(coll->db, tu_id);
}

////////////////////
// The entity-space function already stored with this body hash, NONE when there is none
long function_lookup_body(struct collector *coll, GBytes *body) {

	gsize		len;
	const void	*hash = g_bytes_get_data(body, &len);

	return db_lookup_body(coll, hash, len);
}

////////////////////
// A collected function: its nodes, the function row, blocks and edges. in_tu: a row in the TU's scope, otherwise
// entity space; flags FN_*; prototype_id NONE when the type is unsupported; body: an entity-space function's body
// hash, recorded with it (NULL for none). Returns the function id, NONE when it cannot be added
long function_store(struct collector *coll, struct function_data *fd, int in_tu, int flags, long prototype_id, GBytes *body) {

	long id;

	if(in_tu)
		id = db_insert_function(coll, fd, coll->tu_scope_id, coll->tu_id, flags, prototype_id);
	else
		id = db_insert_function(coll, fd, NONE, NONE, flags, prototype_id);

	if(id != NONE && body) {
		gsize		len;
		const void	*hash = g_bytes_get_data(body, &len);

		db_insert_body(coll, hash, len, id);
	}

	return id;
}

////////////////////
// A function's declaration
void function_set_declaration(struct collector *coll, long function_id, long decl_id) {

	db_set_function_declaration(coll, function_id, decl_id);
}

////////////////////
// A parameter of a stored function: position from 0, its derived type, its name (NULL for none)
void param_store(struct collector *coll, long function_id, int idx, long dtype_id, const char *name) {

	db_insert_param(coll, function_id, idx, dtype_id, name);
}

////////////////////
// [Claude] 0.9.0 step 6.2 A file-scope variable's initializer: its tree's nodes (fd, ids from coll->next_node_id on),
// and the variable's initializer_id pointing at the root. 0 on success
int initializer_store(struct collector *coll, long var_id, struct function_data *fd) {

	long base = coll->next_node_id;

	if(db_insert_nodes(coll, fd) != 0)
		return 1;

	db_set_initializer(coll, var_id, base);

	return 0;
}
