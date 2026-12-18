// [Claude] 0.9.0 step 8.2 Archive members the TG pulls: which members of the archives it links ld would copy into
// its output, decided before they are collected.
//
// ld (binutils 2.44: bfd/elflink.c elf_link_add_archive_symbols, ld/ldlang.c open_input_bfds, load_symbols) reads
// its inputs in command line order (tg->inputs) and keeps a table of defined and undefined symbols. An archive is
// searched where it is placed: its map (every member's defined symbols) is gone over again and again until a pass
// pulls no member; a member is pulled when it defines a symbol that is undefined at that point. A later input's
// undefined symbols do not reopen an archive already searched, except inside --start-group/--end-group, where the
// group's archives are searched again until a pass pulls nothing. --whole-archive loads every member.
//
// Symbols come from the TG databases: the TG's own objects and the members of its whole archives are collected
// first (pass 1, sandlion.c) and read from its own DB; a searched archive's members are read from the archive's
// own DB (<db dir>/<archive>.db, collected as its own TG first, as the build makes it first). A TU's defined
// symbols are those in its scope; its undefined ones are the module-scope symbols its code references
// (db_lookup_tu_link_symbols).
// Not modelled yet: shared libraries (N inputs) define nothing here, so a symbol a shared library placed before
// the archive defines still pulls the member (dynamic phase); weak undefined references pull (weak is not
// tokenized: every symbol is GLOBAL); common symbols (-fno-common is GCC's default); default versions (foo@@V for
// foo, .symver is open). An archive outside the cfg_build (-lfoo, no DB) pulls nothing.
//
// archives_pull_members
// ├── archives_add_object ── db_lookup_tu_of_source, db_lookup_tu_link_symbols, link_state_add_member
// ├── archives_add_archive
// │   ├── archives_add_whole ── archive_load_members, link_state_add_member
// │   ├── archives_get_searched ── archive_load_members
// │   └── archive_search
// │       ├── archive_member_is_wanted
// │       └── link_state_add_member
// ├── archives_search_group ── archive_search
// └── archive_free
// archive_load_members
// ├── db_lookup_archive_members
// └── db_lookup_tu_link_symbols
// archive_is_whole

#include<stdio.h>
#include<string.h>
#include<glib.h>
#include<sqlite3.h>
#include<clang-c/Index.h>

#include "collector.h"

////////////////////
// An archive the TG links, while its members are pulled
struct archive {
	struct tg_link	*link;
	GPtrArray	*members;	// struct archive_member, with their symbols
};

////////////////////
// The symbol table ld keeps while it reads its inputs: keys "name\tversion"
struct link_state {
	GHashTable	*defined;
	GHashTable	*undefined;
};

////////////////////
static void archive_free(gpointer data) {

	struct archive *archive = data;

	g_ptr_array_free(archive->members, TRUE);
	g_free(archive);
}

////////////////////
// Read the members of an archive (archive_id NONE: the database's own TUs) with their symbols from a TG database.
// NULL on a database error
static GPtrArray * archive_load_members(sqlite3 *db, long archive_id) {

	GPtrArray *members = g_ptr_array_new_with_free_func(archive_member_free);

	if(db_lookup_archive_members(db, archive_id, members) != SQLITE_OK) {
		g_ptr_array_free(members, TRUE);
		return NULL;
	}

	for(guint i = 0; i < members->len; i++) {
		struct archive_member *member = g_ptr_array_index(members, i);

		member->defined = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		member->undefined = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		if(db_lookup_tu_link_symbols(db, member->tu_id, member->defined, member->undefined) != SQLITE_OK) {
			g_ptr_array_free(members, TRUE);
			return NULL;
		}
	}

	return members;
}

////////////////////
// Add an object's or pulled member's symbols to the link: its definitions resolve undefined symbols, its
// references to symbols not yet defined become undefined
static void link_state_add_member(struct link_state *state, struct archive_member *member) {

	GHashTableIter	iter;
	gpointer	key;

	g_hash_table_iter_init(&iter, member->defined);
	while(g_hash_table_iter_next(&iter, &key, NULL)) {
		g_hash_table_add(state->defined, g_strdup(key));
		g_hash_table_remove(state->undefined, key);
	}

	g_hash_table_iter_init(&iter, member->undefined);
	while(g_hash_table_iter_next(&iter, &key, NULL)) {
		if(!g_hash_table_contains(state->defined, key))
			g_hash_table_add(state->undefined, g_strdup(key));

	}
}

////////////////////
// Whether a member defines a symbol that is undefined now
static int archive_member_is_wanted(struct link_state *state, struct archive_member *member) {

	GHashTableIter	iter;
	gpointer	key;

	g_hash_table_iter_init(&iter, member->defined);
	while(g_hash_table_iter_next(&iter, &key, NULL)) {
		if(g_hash_table_contains(state->undefined, key))
			return 1;

	}

	return 0;
}

////////////////////
// Search an archive as ld does where it is placed: passes over its members until one pulls nothing. The pulled
// members' sources go into pulled. Returns the number of members pulled
static int archive_search(struct link_state *state, struct archive *archive, GHashTable *pulled) {

	int n_pulled = 0;
	int again = 1;

	while(again) {
		again = 0;
		for(guint i = 0; i < archive->members->len; i++) {
			struct archive_member *member = g_ptr_array_index(archive->members, i);

			if(g_hash_table_contains(pulled, member->source) || !archive_member_is_wanted(state, member))
				continue;

			link_state_add_member(state, member);
			g_hash_table_add(pulled, g_strdup(member->source));
			n_pulled++;
			again = 1;
		}
	}

	return n_pulled;
}

////////////////////
// Whether the TU collected with archive_id (a translation_groups id, NONE for the TG's own) comes from an archive
// linked with --whole-archive at any of its placements
int archive_is_whole(struct tg_spec *tg, long archive_id) {

	if(archive_id == NONE)
		return 0;

	for(guint i = 0; i < tg->statics->len; i++) {
		struct tg_link	*link = g_ptr_array_index(tg->statics, i);
		gpointer	id;

		if(link->path && link->whole_archive && g_hash_table_lookup_extended(tg->archive_ids, link->path, NULL, &id)
		   && (long) GPOINTER_TO_SIZE(id) == archive_id)
			return 1;

	}

	return 0;
}

////////////////////
// [Claude] 0.9.0 5d The pull, while the TG's inputs are read
struct pull_ctx {
	struct tg_spec		*tg;
	sqlite3			*db;		// the TG's own database
	const char		*db_dir;	// the build's TG databases
	struct link_state	state;
	GHashTable		*pulled;	// sources of the members pulled
	GHashTable		*archives;	// archive path -> struct archive, the searched archives loaded
	GHashTable		*loaded;	// struct tg_link of the whole archives added
};

////////////////////
// [Claude] 0.9.0 5d The TG's own object, from its own DB; one that failed to collect has no TU. 1 on a database error
static int archives_add_object(struct pull_ctx *pull, struct tg_input *input) {

	const char	*source = g_hash_table_lookup(pull->tg->objects, input->object);
	long		tu_id = source ? db_lookup_tu_of_source(pull->db, source) : NONE;
	int		failed = 0;

	if(tu_id == NONE)
		return 0;

	struct archive_member object = {
		.tu_id		= tu_id,
		.defined	= g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL),
		.undefined	= g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL)
	};

	if(db_lookup_tu_link_symbols(pull->db, tu_id, object.defined, object.undefined) == SQLITE_OK)
		link_state_add_member(&pull->state, &object);
	else
		failed = 1;

	g_hash_table_destroy(object.defined);
	g_hash_table_destroy(object.undefined);

	return failed;
}

////////////////////
// [Claude] 0.9.0 5d A --whole-archive archive: every member, collected into the TG's own DB in pass 1; added once.
// 1 on a database error
static int archives_add_whole(struct pull_ctx *pull, struct tg_link *link) {

	gpointer id;

	if(g_hash_table_contains(pull->loaded, link))
		return 0;

	if(!g_hash_table_lookup_extended(pull->tg->archive_ids, link->path, NULL, &id))
		return 0;

	GPtrArray *members = archive_load_members(pull->db, (long) GPOINTER_TO_SIZE(id));

	if(members == NULL)
		return 1;

	for(guint j = 0; j < members->len; j++)
		link_state_add_member(&pull->state, g_ptr_array_index(members, j));

	g_ptr_array_free(members, TRUE);
	g_hash_table_add(pull->loaded, link);

	return 0;
}

////////////////////
// [Claude] 0.9.0 5d A searched archive, its members read from its own DB the first time it is placed. NULL when
// the DB is missing or cannot be read
static struct archive * archives_get_searched(struct pull_ctx *pull, struct tg_link *link) {

	struct archive *archive = g_hash_table_lookup(pull->archives, link->path);

	if(archive)
		return archive;

	char	*file = g_strdup_printf("%s/%s.db", pull->db_dir, link->path);
	sqlite3	*adb = NULL;
	int	exists = g_file_test(file, G_FILE_TEST_EXISTS);

	// [Claude] 0.9.0 5d db_open_readonly prints why it cannot open the file
	if(!exists || db_open_readonly(&adb, file) != SQLITE_OK) {
		fprintf(stderr, "archives_pull_members() - %s links %s, whose database %s %s: collect it first\n",
			pull->tg->path, link->path, file, exists ? "cannot be opened" : "does not exist");
		g_free(file);
		return NULL;
	}

	archive = g_new0(struct archive, 1);
	archive->link = link;
	archive->members = archive_load_members(adb, NONE);
	db_close(adb);
	g_free(file);
	g_hash_table_insert(pull->archives, link->path, archive);
	if(archive->members == NULL) {
		archive->members = g_ptr_array_new();
		return NULL;
	}

	return archive;
}

////////////////////
// [Claude] 0.9.0 5d An archive placement: a whole archive's members are added, a searched one is searched where it
// is placed. An archive from outside the build (-lfoo) has no DB and pulls nothing. 1 on a database error
static int archives_add_archive(struct pull_ctx *pull, struct tg_link *link) {

	if(link->path == NULL)
		return 0;

	if(link->whole_archive)
		return archives_add_whole(pull, link);

	struct archive *archive = archives_get_searched(pull, link);

	if(archive == NULL)
		return 1;

	archive_search(&pull->state, archive, pull->pulled);

	return 0;
}

////////////////////
// [Claude] 0.9.0 5d --end-group: the group's searched archives (inputs group_start .. group_end) again, until a pass
// pulls nothing
static void archives_search_group(struct pull_ctx *pull, guint group_start, guint group_end) {

	int n_pulled = 1;

	while(n_pulled) {
		n_pulled = 0;
		for(guint j = group_start; j < group_end; j++) {
			struct tg_input	*grouped = g_ptr_array_index(pull->tg->inputs, j);
			struct archive	*archive;

			if(grouped->kind != TI_archive || grouped->link->path == NULL || grouped->link->whole_archive)
				continue;

			archive = g_hash_table_lookup(pull->archives, grouped->link->path);
			if(archive)
				n_pulled += archive_search(&pull->state, archive, pull->pulled);

		}
	}
}

////////////////////
// The sources of the archive members the TG pulls from the archives it searches (not --whole-archive), after its
// own objects and its whole archives' members are collected into db. db_dir holds the archives' TG databases.
// NULL when an archive's database is missing or cannot be read
GHashTable * archives_pull_members(struct tg_spec *tg, sqlite3 *db, const char *db_dir) {

	struct pull_ctx pull = {
		.tg		= tg,
		.db		= db,
		.db_dir		= db_dir,
		.state		= {
			.defined	= g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL),
			.undefined	= g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL)
		},
		.pulled		= g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL),
		.archives	= g_hash_table_new_full(g_str_hash, g_str_equal, NULL, archive_free),
		.loaded		= g_hash_table_new(g_direct_hash, g_direct_equal)
	};
	int	failed = 0;
	guint	group_start = 0;

	// [Claude] 0.9.0 5d a switch: every case hands the input to its function
	for(guint i = 0; i < tg->inputs->len && !failed; i++) {
		struct tg_input *input = g_ptr_array_index(tg->inputs, i);

		switch(input->kind) {
			case TI_object:
				failed = archives_add_object(&pull, input);
				break;

			case TI_archive:
				failed = archives_add_archive(&pull, input->link);
				break;

			case TI_group_start:
				group_start = i;
				break;

			case TI_group_end:
				archives_search_group(&pull, group_start, i);
				break;

			case TI_shared:
				// nothing yet (see the top of the file)
				break;
		}
	}

	g_hash_table_destroy(pull.state.defined);
	g_hash_table_destroy(pull.state.undefined);
	g_hash_table_destroy(pull.loaded);
	g_hash_table_destroy(pull.archives);

	if(failed) {
		g_hash_table_destroy(pull.pulled);
		return NULL;
	}

	return pull.pulled;
}
