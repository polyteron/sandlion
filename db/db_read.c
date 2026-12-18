// [Claude] 0.9.0 5d db_read.c: the read side of the consumer interface (db/sandlion.h): what a TG database holds,
// read without the collector: archive members and the link symbols of a TU, as the archive pull reads them
//
// db_lookup_archive_members ── db_bind_id
// db_lookup_tu_link_symbols
// db_lookup_tu_of_source
// db_lookup_tus
// archive_member_free

#include<stdio.h>
#include<sqlite3.h>
#include<glib.h>

#include "collector.h"

/////////////////////////////////
// [Claude] 0.9.0 step 8.2 The TUs of an archive in a TG database: archive_id NONE for the database's own (an archive
// TG's own DB: its members), else those an archive dissolved into it; each a struct archive_member, appended to
// members. SQLITE_OK or the error
int db_lookup_archive_members(sqlite3 *db, long archive_id, GPtrArray *members) {

	sqlite3_stmt	*stmt;
	int		result;

	result = sqlite3_prepare_v2(db,
		"SELECT u.id, f.name FROM \"translation_units\" u JOIN \"files\" f ON f.id = u.file_id "
		"WHERE u.archive_id IS ?1 ORDER BY u.id;", -1, &stmt, NULL);
	if(result != SQLITE_OK) {
		fprintf(stderr, "db_lookup_archive_members() - %s\n", sqlite3_errmsg(db));
		return result;
	}

	db_bind_id(stmt, 1, 0, archive_id);
	while((result = sqlite3_step(stmt)) == SQLITE_ROW) {
		struct archive_member *member = g_new0(struct archive_member, 1);

		member->tu_id = sqlite3_column_int64(stmt, 0);
		member->source = g_strdup((const char *) sqlite3_column_text(stmt, 1));
		g_ptr_array_add(members, member);
	}
	sqlite3_finalize(stmt);

	return result == SQLITE_DONE ? SQLITE_OK : result;
}

/////////////////////////////////
// [Claude] 0.9.0 6 Every TU of a TG database, its own and those archives dissolved into it, each a struct
// archive_member (tu_id and source; free with archive_member_free), appended to tus. SQLITE_OK or the error
int db_lookup_tus(sqlite3 *db, GPtrArray *tus) {

	sqlite3_stmt	*stmt;
	int		result;

	result = sqlite3_prepare_v2(db,
		"SELECT u.id, f.name FROM \"translation_units\" u JOIN \"files\" f ON f.id = u.file_id ORDER BY u.id;",
		-1, &stmt, NULL);
	if(result != SQLITE_OK) {
		fprintf(stderr, "db_lookup_tus() - %s\n", sqlite3_errmsg(db));
		return result;
	}

	while((result = sqlite3_step(stmt)) == SQLITE_ROW) {
		struct archive_member *tu = g_new0(struct archive_member, 1);

		tu->tu_id = sqlite3_column_int64(stmt, 0);
		tu->source = g_strdup((const char *) sqlite3_column_text(stmt, 1));
		g_ptr_array_add(tus, tu);
	}
	sqlite3_finalize(stmt);

	return result == SQLITE_DONE ? SQLITE_OK : result;
}

/////////////////////////////////
// [Claude] 0.9.0 step 8.2 A TU's link symbols, as its object file's .symtab has them: defined, the symbols in the
// TU's scope; undefined, the module-scope (undefined) symbols its code references: references in its own
// functions' trees and its file-scope variables' initializers, and in the shared header functions those call,
// transitively; not those it defines. A linked reference keeps its stub in op_b. Keys "name\tversion" (g_strdup)
// are added to the two tables. SQLITE_OK or the error
int db_lookup_tu_link_symbols(sqlite3 *db, long tu_id, GHashTable *defined, GHashTable *undefined) {

	sqlite3_stmt	*stmt;
	int		result;

	result = sqlite3_prepare_v2(db,
		"SELECT s.name, s.version FROM \"symbols\" s JOIN \"scopes\" sc ON sc.id = s.scope_id "
		"WHERE sc.e_scope_type = 3 AND sc.bind_id = ?1;", -1, &stmt, NULL);
	if(result != SQLITE_OK) {
		fprintf(stderr, "db_lookup_tu_link_symbols() - %s\n", sqlite3_errmsg(db));
		return result;
	}

	sqlite3_bind_int64(stmt, 1, tu_id);
	while((result = sqlite3_step(stmt)) == SQLITE_ROW)
		g_hash_table_add(defined, g_strdup_printf("%s\t%s", sqlite3_column_text(stmt, 0), sqlite3_column_text(stmt, 1)));

	sqlite3_finalize(stmt);
	if(result != SQLITE_DONE)
		return result;

	// bodies: the tree ranges (root id, bound_right) the TU's code reaches; 0x2A func_ref, 0x28 var_ref,
	// scope types 2 module, 3 tu. [Claude] 0.9.0 perf: +n.e_node_kind keeps SQLite from indexing the kind (it built
	// a temporary index over every node and walked every reference for each range): each range is read by its ids.
	// bodies is MATERIALIZED, computed once for the two selects that read it
	result = sqlite3_prepare_v2(db,
		"WITH RECURSIVE bodies(lo, hi) AS MATERIALIZED ("
		"  SELECT f.tree_id, t.bound_right FROM \"functions\" f JOIN \"trees\" t ON t.id = f.tree_id WHERE f.tu_id = ?1"
		"  UNION"
		"  SELECT v.initializer_id, t.bound_right FROM \"variables\" v JOIN \"trees\" t ON t.id = v.initializer_id"
		"    WHERE v.scope_id = (SELECT id FROM \"scopes\" WHERE e_scope_type = 3 AND bind_id = ?1)"
		"  UNION"
		"  SELECT g.tree_id, gt.bound_right FROM bodies b JOIN \"trees\" n ON n.id BETWEEN b.lo AND b.hi"
		"    JOIN \"functions\" g ON g.id = COALESCE(n.op_b, n.op_a) JOIN \"trees\" gt ON gt.id = g.tree_id"
		"    WHERE +n.e_node_kind = 0x2A AND g.tu_id IS NULL"
		") "
		"SELECT s.name, s.version FROM bodies b JOIN \"trees\" n ON n.id BETWEEN b.lo AND b.hi"
		"  JOIN \"functions\" f ON f.id = COALESCE(n.op_b, n.op_a) JOIN \"symbols\" s ON s.id = f.symbol_id"
		"  JOIN \"scopes\" sc ON sc.id = s.scope_id WHERE +n.e_node_kind = 0x2A AND sc.e_scope_type = 2 "
		"UNION "
		"SELECT s.name, s.version FROM bodies b JOIN \"trees\" n ON n.id BETWEEN b.lo AND b.hi"
		"  JOIN \"variables\" v ON v.id = COALESCE(n.op_b, n.op_a) JOIN \"symbols\" s ON s.id = v.symbol_id"
		"  JOIN \"scopes\" sc ON sc.id = s.scope_id WHERE +n.e_node_kind = 0x28 AND sc.e_scope_type = 2;",
		-1, &stmt, NULL);
	if(result != SQLITE_OK) {
		fprintf(stderr, "db_lookup_tu_link_symbols() - %s\n", sqlite3_errmsg(db));
		return result;
	}

	// [Claude] 0.9.0 6 a name the TU defines is not undefined: a shared header function's body refers to its stub
	// (the same body for every TU), but in the TU's object the reference is to its own definition
	sqlite3_bind_int64(stmt, 1, tu_id);
	while((result = sqlite3_step(stmt)) == SQLITE_ROW) {
		char	*key = g_strdup_printf("%s\t%s", sqlite3_column_text(stmt, 0), sqlite3_column_text(stmt, 1));

		if(g_hash_table_contains(defined, key)) {
			g_free(key);
			continue;
		}

		g_hash_table_add(undefined, key);
	}

	sqlite3_finalize(stmt);

	return result == SQLITE_DONE ? SQLITE_OK : result;
}

/////////////////////////////////
// [Claude] 0.9.0 step 8.2 The TU of a source file in a TG database, NONE when it has none
long db_lookup_tu_of_source(sqlite3 *db, const char *source) {

	sqlite3_stmt	*stmt;
	long		id = NONE;

	if(sqlite3_prepare_v2(db,
		"SELECT u.id FROM \"translation_units\" u JOIN \"files\" f ON f.id = u.file_id WHERE f.name = ?1;",
		-1, &stmt, NULL) != SQLITE_OK) {
		fprintf(stderr, "db_lookup_tu_of_source() - %s\n", sqlite3_errmsg(db));
		return NONE;
	}

	sqlite3_bind_text(stmt, 1, source, -1, SQLITE_TRANSIENT);
	if(sqlite3_step(stmt) == SQLITE_ROW)
		id = sqlite3_column_int64(stmt, 0);

	sqlite3_finalize(stmt);

	return id;
}

/////////////////////////////////
// The struct archive_member db_lookup_archive_members made (a GPtrArray free function)
// [Claude] 0.9.0 5d from archives.c: it frees what the read interface returns
void archive_member_free(gpointer data) {

	struct archive_member *member = data;

	g_free(member->source);
	if(member->defined)
		g_hash_table_destroy(member->defined);

	if(member->undefined)
		g_hash_table_destroy(member->undefined);

	g_free(member);
}
