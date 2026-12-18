// [Claude] 0.9.0 5e files.c (store layer): files and tu_files rows, and the TU currency check. The ids by path and by
// CXFile, and the files' content hashes, are cached here; files.c (top level) keeps paths, origins and the
// inclusion walk
//
// cxfile_lookup_file_id ── file_resolve_id
// path_lookup_file_id ── file_resolve_id
// file_resolve_id ── db_lookup_file, file_get_origin, db_insert_file
// file_get_current_hash ── file_get_hash
// tu_is_current
// ├── db_lookup_tu
// ├── blob_is_equal
// └── db_visit_tu_files ── visit_tu_file ── file_get_current_hash, blob_is_equal
// tu_file_store
// ├── cxfile_get_path
// ├── cxfile_lookup_file_id
// ├── file_get_current_hash
// └── db_set_file_hash, db_lookup_file_version, db_insert_tu_file

#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<glib.h>
#include<clang-c/Index.h>

#include "collector.h"

////////////////////
// SHA1 of a file's contents, NULL if it can't be read
static GBytes * file_get_hash(const char *path) {

	gchar	*contents;
	gsize	length;

	if(!g_file_get_contents(path, &contents, &length, NULL))
		return NULL;

	GChecksum *checksum = g_checksum_new(G_CHECKSUM_SHA1);
	g_checksum_update(checksum, (const guchar *) contents, length);

	guint8	digest[20];
	gsize	digest_len = sizeof(digest);
	g_checksum_get_digest(checksum, digest, &digest_len);

	g_checksum_free(checksum);
	g_free(contents);

	return g_bytes_new(digest, digest_len);
}

////////////////////
// Current hash of a file, hashed once per run
GBytes * file_get_current_hash(struct collector *coll, long file_id, const char *path) {

	GBytes *hash = g_hash_table_lookup(coll->store->file_hashes, GINT_TO_POINTER(file_id));

	if(hash == NULL && file_id != 0) {
		hash = file_get_hash(path);
		if(hash)
			g_hash_table_insert(coll->store->file_hashes, GINT_TO_POINTER(file_id), hash);
	}

	return hash;
}

////////////////////
// File id for a path, the row is added when it is new
// file may be NULL when the path doesn't come from the current TU (origin is then decided by path only)
static long file_resolve_id(struct collector *coll, CXFile file, const char *path) {

	gpointer value;
	if(g_hash_table_lookup_extended(coll->store->file_ids, path, NULL, &value))
		return GPOINTER_TO_INT(value);

	// [Claude] 0.9.0 5d the row through db_lookup_file and db_insert_file (db/db_write.c)
	long id = db_lookup_file(coll, path);

	if(id == NONE)
		id = db_insert_file(coll, file_get_origin(coll, file, path), path);

	if(id != NONE)
		g_hash_table_insert(coll->store->file_ids, g_strdup(path), GINT_TO_POINTER(id));

	return id;
}

////////////////////
long cxfile_lookup_file_id(struct collector *coll, CXFile file) {

	if(file == NULL)
		return 0;

	// [Claude] 0.9.0 perf: a CXFile is the same file for the whole TU, so the path is resolved once per TU
	gpointer value;
	if(g_hash_table_lookup_extended(coll->store->tu_file_ids, file, NULL, &value))
		return GPOINTER_TO_INT(value);

	char *path = cxfile_get_path(file);
	long id = file_resolve_id(coll, file, path);
	g_free(path);

	if(id != NONE)
		g_hash_table_insert(coll->store->tu_file_ids, file, GINT_TO_POINTER(id));

	return id;
}

////////////////////
long path_lookup_file_id(struct collector *coll, const char *path) {

	return file_resolve_id(coll, NULL, path);
}

////////////////////
// [Claude] 0.9.0 5d from db/sql.c: whether a blob (data, a_len; NULL for none) holds the same bytes as bytes (NULL for
// none)
static int blob_is_equal(const void *data, int a_len, GBytes *bytes) {

	gsize b_len = 0;
	const void *b_data = bytes ? g_bytes_get_data(bytes, &b_len) : NULL;

	if(data == NULL || b_data == NULL)
		return data == NULL && b_data == NULL;

	return (gsize) a_len == b_len && !memcmp(data, b_data, b_len);
}

////////////////////
// [Claude] 0.9.0 5d The TU check, tu_is_current
struct tu_check {
	struct collector	*coll;
	int			current;
};

////////////////////
// [Claude] 0.9.0 5d A file the TU read is unchanged: no change recorded since the TU was collected (version), and
// none since the last one recorded (hash). 1 to go on to the next file, 0 to stop
static int visit_tu_file(struct tu_file *file, void *data) {

	struct tu_check	*check = data;
	GBytes		*now = file_get_current_hash(check->coll, file->file_id, file->name);

	check->current = file->seen == file->version && blob_is_equal(file->hash, file->hash_len, now);

	return check->current;
}

////////////////////
// Whether a TU is collected and up to date: same arguments, and every file it read unchanged
// Returns 1 when current; *tu_id is the existing TU's id, NONE when it isn't collected
// [Claude] 0.9.0 5d was db_tu_is_current (db/sql.c); the rows through db_lookup_tu and db_visit_tu_files
int tu_is_current(struct collector *coll, long file_id, GBytes *args_hash, long *tu_id) {

	struct tu_check	check = { .coll = coll, .current = 0 };
	GBytes		*then = NULL;
	gsize		len = 0;

	*tu_id = db_lookup_tu(coll, file_id, &then);
	if(*tu_id == NONE)
		return 0;

	const void *data = then ? g_bytes_get_data(then, &len) : NULL;

	check.current = blob_is_equal(data, len, args_hash);
	if(then)
		g_bytes_unref(then);

	if(check.current)
		db_visit_tu_files(coll, *tu_id, visit_tu_file, &check);

	return check.current;
}

////////////////////
// A file the TU reads goes into tu_files with the file's version; a file whose hash changed since it was last seen
// gets the new hash and a new version first. [Claude] 0.9.0 5e was visit_inclusion's body (files.c)
void tu_file_store(struct collector *coll, CXFile included) {

	char *path = cxfile_get_path(included);
	long file_id = cxfile_lookup_file_id(coll, included);

	if(file_id != NONE) {
		GBytes *hash = file_get_current_hash(coll, file_id, path);
		gsize hash_len = 0;
		const void *hash_data = hash ? g_bytes_get_data(hash, &hash_len) : NULL;

		if(hash_data)
			db_set_file_hash(coll, file_id, hash_data, hash_len);

		long version = db_lookup_file_version(coll, file_id);

		db_insert_tu_file(coll, coll->tu_id, file_id, version, path);
	}

	g_free(path);
}
