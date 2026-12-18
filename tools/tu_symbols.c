// [Claude] 0.9.0 6 tu_symbols: the link symbols Sandlion records for every TU of a TG database, as its object file's
// .symtab should have them, for test/symbols_test.sh to compare with nm. A consumer of db/sandlion.h only.
//
// Usage: tu_symbols -d <TG database>
// Prints one line per symbol, tab separated:
//	D	<source>	<name>	<version>	a symbol the TU defines (its TU scope)
//	U	<source>	<name>	<version>	a module-scope symbol the TU's code references
// <source> is the TU's resolved source path, <version> empty for an unversioned symbol.
//
// main
// ├── db_open_readonly, db_lookup_tus, db_close
// └── tu_print_symbols
//     ├── db_lookup_tu_link_symbols
//     └── symbols_print

#include<stdio.h>
#include<stdlib.h>
#include<unistd.h>
#include<glib.h>
#include<sqlite3.h>

#include "sandlion.h"

////////////////////
// Print a TU's symbols of one kind (tag "D" or "U"), keys "name\tversion", sorted
static void symbols_print(const char *tag, const char *source, GHashTable *symbols) {

	GList *keys = g_list_sort(g_hash_table_get_keys(symbols), (GCompareFunc) g_strcmp0);

	for(GList *key = keys; key != NULL; key = key->next)
		printf("%s\t%s\t%s\n", tag, source, (const char *) key->data);

	g_list_free(keys);
}

////////////////////
// Print a TU's defined and undefined link symbols; 0 on success
static int tu_print_symbols(sqlite3 *db, struct archive_member *tu) {

	GHashTable	*defined = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GHashTable	*undefined = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	int		failed = db_lookup_tu_link_symbols(db, tu->tu_id, defined, undefined) != SQLITE_OK;

	if(!failed) {
		symbols_print("D", tu->source, defined);
		symbols_print("U", tu->source, undefined);
	}

	g_hash_table_destroy(defined);
	g_hash_table_destroy(undefined);

	return failed;
}

////////////////////
// Print the usage and exit with status
static void print_usage(const char *name, FILE *out, int status) {

	fprintf(out, "Usage: %s -d <TG database>\n", name);
	exit(status);
}

////////////////////////////////////////
int main(int argc, char **argv) {

	const char	*db_file = NULL;
	sqlite3		*db = NULL;
	GPtrArray	*tus;
	int		opt;
	int		failed = 0;

	while((opt = getopt(argc, argv, "d:h")) != -1) {
		switch(opt) {
			case 'd':
				db_file = optarg;
				break;

			case 'h':
				print_usage(argv[0], stdout, 0);
				break;

			default:
				print_usage(argv[0], stderr, 1);
				break;
		}
	}
	if(db_file == NULL || optind < argc)
		print_usage(argv[0], stderr, 1);

	if(db_open_readonly(&db, db_file) != SQLITE_OK)
		return 1;

	tus = g_ptr_array_new_with_free_func(archive_member_free);
	failed = db_lookup_tus(db, tus) != SQLITE_OK;
	for(guint i = 0; i < tus->len && !failed; i++)
		failed = tu_print_symbols(db, g_ptr_array_index(tus, i));

	g_ptr_array_free(tus, TRUE);
	db_close(db);

	return failed;
}
