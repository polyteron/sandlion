// [Claude] 0.9.0 5e store.c: the store layer's state (struct store), made once per run
//
// store_new, store_free, store_tu_start, store_tu_finish

#include<glib.h>

#include "collector.h"

////////////////////
// The store layer's state for a run
struct store * store_new(void) {

	struct store *store = g_new0(struct store, 1);

	store->file_ids    = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	store->file_hashes = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, (GDestroyNotify) g_bytes_unref);
	store->tu_file_ids = g_hash_table_new(g_direct_hash, g_direct_equal);		// [Claude] 0.9.0 perf
	store->rows        = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);	// [Claude] 0.9.0 5e.2
	// [Claude] 0.9.0 5e.4 from types.c
	store->dv_ids      = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	store->dtype_ids   = g_hash_table_new_full(g_bytes_hash, g_bytes_equal, (GDestroyNotify) g_bytes_unref, NULL);
	store->proto_ids   = g_hash_table_new_full(g_bytes_hash, g_bytes_equal, (GDestroyNotify) g_bytes_unref, NULL);

	return store;
}

////////////////////
// Free the store layer's state
void store_free(struct store *store) {

	g_hash_table_destroy(store->file_ids);
	g_hash_table_destroy(store->file_hashes);
	g_hash_table_destroy(store->tu_file_ids);
	g_hash_table_destroy(store->rows);
	g_hash_table_destroy(store->dv_ids);
	g_hash_table_destroy(store->dtype_ids);
	g_hash_table_destroy(store->proto_ids);
	g_free(store);
}

////////////////////
// [Claude] 0.9.0 5e.2 A TU begins: the previous TU's rows by USR are dropped
void store_tu_start(struct collector *coll) {

	g_hash_table_remove_all(coll->store->rows);
}

////////////////////
// What the store layer keeps for the current TU only, dropped when the TU is finished (its CXFiles go with it);
// after a rollback (rolled_back) the run-wide type ids are stale too ([Claude] 0.9.0 5e.4 was types_tu_finish's)
void store_tu_finish(struct collector *coll, int rolled_back) {

	struct store *store = coll->store;

	g_hash_table_remove_all(store->tu_file_ids);
	if(rolled_back) {
		g_hash_table_remove_all(store->dv_ids);
		g_hash_table_remove_all(store->dtype_ids);
		g_hash_table_remove_all(store->proto_ids);
	}
}
