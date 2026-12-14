// [Claude] 0.9.0 translation groups: the TG a run collects (-g), from a TG list made by tools/barebear_tgs.pl (-s)
//
// The list is tab-separated, one record per line; O, L and N lines belong to the T line above them:
//	B	<base directory>
//	T	<kind>	<output>	<soname>
//	O	<object output>	<srcfile>
//	L	<whole_archive 0|1>	<archive>	<cc_name>
//	N	<library>	<cc_name>
// Paths are relative to the B directory. Only the T record named by -g is kept, with the sonames of every so.
// [Claude] 0.9.0 step 8 An archive the TG links (an L line naming a T of the list) dissolves into it, as ld copies
// the members it pulls into the output: the archive's O lines, and those of archives it links in turn, become the
// TG's own objects, each remembering the L line's archive (member_of; translation_units.archive_id). An L line
// naming no T of the list (a library from outside the build) has no objects to collect.
// A compile command belongs to the TG when its -o object is one of the TG's objects, or, without -o, when its
// source is one of the TG's sources.
//
// tg_read
// ├── canon_path
// ├── new_link
// └── dissolve ── canon_path
// tg_wanted ── canon_path
// tg_store
// ├── tg_type
// ├── sql_meta_tg
// ├── sql_tg_row
// ├── sql_clear_tg_links
// ├── sql_insert_tg_static ── sql_tg_row
// └── sql_insert_tg_needed ── sql_tg_row
// tg_free ── free_link

#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<glib.h>
#include<clang-c/Index.h>
#include<clang-c/CXCompilationDatabase.h>

#include "sapling.h"

////////////////////
// dir/path with . and .. folded, then resolved when it exists; g_free() it
static char * canon_path(const char *dir, const char *path) {

	char *canon = g_canonicalize_filename(path, dir);
	char *real = realpath(canon, NULL);

	if(real) {
		g_free(canon);
		canon = g_strdup(real);
		free(real);
	}

	return canon;
}

////////////////////
// An L or N line's library; empty fields are NULL
static struct tg_link * new_link(const char *path, const char *cc_name, int whole_archive) {

	struct tg_link *link = g_new0(struct tg_link, 1);

	link->path = (path && *path) ? g_strdup(path) : NULL;
	link->cc_name = (cc_name && *cc_name) ? g_strdup(cc_name) : NULL;
	link->whole_archive = whole_archive;

	return link;
}

////////////////////
static void free_link(gpointer data) {

	struct tg_link *link = data;

	g_free(link->path);
	g_free(link->cc_name);
	g_free(link);
}

////////////////////
// [Claude] 0.9.0 step 8 Every T line's O lines and L archives, by output, while the list is read
struct tg_block {
	GPtrArray	*objects;	// object path, source path, ... (pairs, as written)
	GPtrArray	*archives;	// L archive paths
};

static void free_block(gpointer data) {

	struct tg_block *b = data;

	g_ptr_array_free(b->objects, TRUE);
	g_ptr_array_free(b->archives, TRUE);
	g_free(b);
}

////////////////////
// [Claude] 0.9.0 step 8 An archive's members as the TG's objects, attributed to archive (the TG's own L line), and
// the members of the archives it links, once each
static void dissolve(struct tg_spec *tg, GHashTable *blocks, const char *path, const char *archive, GHashTable *seen) {

	struct tg_block *b = g_hash_table_lookup(blocks, path);

	if(b == NULL || g_hash_table_contains(seen, path))
		return;
	g_hash_table_add(seen, g_strdup(path));

	for(guint i = 0; i + 1 < b->objects->len; i += 2) {
		char *object = canon_path(tg->base, g_ptr_array_index(b->objects, i));
		char *source = canon_path(tg->base, g_ptr_array_index(b->objects, i + 1));

		// an object the TG builds itself stays its own
		if(!g_hash_table_contains(tg->objects, object)) {
			g_hash_table_replace(tg->member_of, g_strdup(object), g_strdup(archive));
			g_hash_table_replace(tg->member_of, g_strdup(source), g_strdup(archive));
			g_hash_table_replace(tg->objects, object, g_strdup(source));
			g_hash_table_add(tg->sources, source);
		}
		else {
			g_free(object);
			g_free(source);
		}
	}
	for(guint i = 0; i < b->archives->len; i++)
		dissolve(tg, blocks, g_ptr_array_index(b->archives, i), archive, seen);
}

////////////////////
void tg_free(struct tg_spec *tg) {

	if(tg == NULL)
		return;

	g_free(tg->base);
	g_free(tg->path);
	g_free(tg->kind);
	g_free(tg->so_name);
	g_hash_table_destroy(tg->objects);
	g_hash_table_destroy(tg->sources);
	g_ptr_array_free(tg->statics, TRUE);
	g_ptr_array_free(tg->needed, TRUE);
	g_hash_table_destroy(tg->so_names);
	g_hash_table_destroy(tg->targets);		// [Claude] 0.9.0
	g_hash_table_destroy(tg->member_of);		// [Claude] 0.9.0 step 8
	g_hash_table_destroy(tg->archive_ids);
	g_free(tg);
}

////////////////////
// The TG named tg (its output, as the T line has it) from the list in file; NULL when the file can't be read or
// has no such TG
struct tg_spec * tg_read(const char *file, const char *tg_path) {

	FILE		*in = fopen(file, "r");
	struct tg_spec	*tg;
	char		*line = NULL;
	size_t		size = 0;
	int		in_tg = 0, found = 0;
	GHashTable	*blocks = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_block);	// [Claude] 8
	struct tg_block	*block = NULL;

	if(in == NULL) {
		fprintf(stderr, "tg_read() - cannot open '%s': %m\n", file);
		return NULL;
	}

	tg = g_new0(struct tg_spec, 1);
	tg->objects  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	tg->sources  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	tg->statics  = g_ptr_array_new_with_free_func(free_link);
	tg->needed   = g_ptr_array_new_with_free_func(free_link);
	tg->so_names = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	tg->targets  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);	// [Claude] 0.9.0 types.db
	tg->member_of   = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);	// [Claude] 0.9.0 step 8
	tg->archive_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

	while(getline(&line, &size, in) != -1) {
		line[strcspn(line, "\n")] = '\0';

		char	**f = g_strsplit(line, "\t", -1);
		guint	n = g_strv_length(f);

		if(n >= 2 && strcmp(f[0], "B") == 0) {
			g_free(tg->base);
			tg->base = canon_path("/", f[1]);
		}
		else if(n >= 4 && strcmp(f[0], "T") == 0) {
			if(*f[3])
				g_hash_table_replace(tg->so_names, g_strdup(f[2]), g_strdup(f[3]));
			g_hash_table_add(tg->targets, g_strdup(f[2]));		// [Claude] 0.9.0 types.db

			// [Claude] 0.9.0 step 8
			block = g_new0(struct tg_block, 1);
			block->objects = g_ptr_array_new_with_free_func(g_free);
			block->archives = g_ptr_array_new_with_free_func(g_free);
			g_hash_table_replace(blocks, g_strdup(f[2]), block);

			in_tg = (strcmp(f[2], tg_path) == 0);
			if(in_tg) {
				found = 1;
				tg->path = g_strdup(f[2]);
				tg->kind = g_strdup(f[1]);
				tg->so_name = *f[3] ? g_strdup(f[3]) : NULL;
			}
		}
		// [Claude] 0.9.0 step 8 every T's objects and archives, for the archives the TG links
		if(block && n >= 3 && strcmp(f[0], "O") == 0) {
			g_ptr_array_add(block->objects, g_strdup(f[1]));
			g_ptr_array_add(block->objects, g_strdup(f[2]));
		}
		if(block && n >= 4 && strcmp(f[0], "L") == 0 && *f[2])
			g_ptr_array_add(block->archives, g_strdup(f[2]));

		if(in_tg && tg->base && n >= 3 && strcmp(f[0], "O") == 0) {
			char *source = canon_path(tg->base, f[2]);

			g_hash_table_replace(tg->objects, canon_path(tg->base, f[1]), g_strdup(source));
			g_hash_table_add(tg->sources, source);
		}
		else if(in_tg && n >= 4 && strcmp(f[0], "L") == 0) {
			g_ptr_array_add(tg->statics, new_link(f[2], f[3], atoi(f[1])));
		}
		else if(in_tg && n >= 3 && strcmp(f[0], "N") == 0) {
			g_ptr_array_add(tg->needed, new_link(f[1], f[2], 0));
		}

		g_strfreev(f);
	}
	free(line);
	fclose(in);

	// [Claude] 0.9.0 step 8 the archives the TG links dissolve into it
	if(found && tg->base) {
		GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

		g_hash_table_add(seen, g_strdup(tg->path));
		for(guint i = 0; i < tg->statics->len; i++) {
			struct tg_link *l = g_ptr_array_index(tg->statics, i);

			if(l->path)
				dissolve(tg, blocks, l->path, l->path, seen);
		}
		g_hash_table_destroy(seen);
	}
	g_hash_table_destroy(blocks);

	if(!found || tg->base == NULL) {
		fprintf(stderr, "tg_read() - '%s' has no %s '%s'\n", file, tg->base ? "TG" : "base directory, or TG", tg_path);
		tg_free(tg);
		return NULL;
	}

	return tg;
}

////////////////////
// 1 when a compile command builds one of the TG's objects: its -o object is one, or, without -o, its source is one
// of the TG's sources; dir is the command's directory, source its resolved file
// [Claude] 0.9.0 step 8 *archive_id: the translation_groups id of the archive an archive member came from, NONE
// for the TG's own
int tg_wanted(struct tg_spec *tg, CXCompileCommand command, const char *dir, const char *source, long *archive_id) {

	unsigned int	n_args = clang_CompileCommand_getNumArgs(command);
	char		*object = NULL;
	int		wanted;

	for(unsigned int a = 0; a < n_args && object == NULL; a++) {
		CXString	arg = clang_CompileCommand_getArg(command, a);
		const char	*text = clang_getCString(arg);

		if(strcmp(text, "-o") == 0 && a + 1 < n_args) {
			CXString next = clang_CompileCommand_getArg(command, a + 1);

			object = canon_path(dir, clang_getCString(next));
			clang_disposeString(next);
		}
		else if(strncmp(text, "-o", 2) == 0 && text[2]) {
			object = canon_path(dir, text + 2);
		}
		clang_disposeString(arg);
	}

	if(object)
		wanted = g_hash_table_contains(tg->objects, object);
	else
		wanted = g_hash_table_contains(tg->sources, source);

	// [Claude] 0.9.0 step 8
	const char *archive = g_hash_table_lookup(tg->member_of, object ? object : source);
	gpointer id;
	*archive_id = (archive && g_hash_table_lookup_extended(tg->archive_ids, archive, NULL, &id)) ? (long) GPOINTER_TO_SIZE(id) : NONE;
	g_free(object);

	return wanted;
}

////////////////////
// e_tg_type of a T line's kind: Redwood's static, shared (libraries), dynamic (executables)
static const char * tg_type(const char *kind) {

	if(strcmp(kind, "ar") == 0)
		return "static";
	if(strcmp(kind, "so") == 0)
		return "shared";

	return "dynamic";
}

////////////////////
// Write the TG's rows, in one transaction: its own translation_groups row, an identity row for every archive and
// library it links, and its tg_static and tg_needed rows in link order. The TG's translation_groups id, NONE when
// it fails
long tg_store(struct collector *coll) {

	struct tg_spec	*tg = coll->tg;
	long		tg_id;
	int		failed = 0;

	sql_exec(coll->db, "BEGIN;");

	if(sql_meta_tg(coll, tg->path)) {
		sql_exec(coll->db, "ROLLBACK;");
		return NONE;
	}

	tg_id = sql_tg_row(coll, tg_type(tg->kind), NULL, tg->so_name, tg->path);
	if(tg_id == NONE || sql_clear_tg_links(coll, tg_id)) {
		sql_exec(coll->db, "ROLLBACK;");
		return NONE;
	}

	for(guint i = 0; i < tg->statics->len && !failed; i++) {
		struct tg_link	*l = g_ptr_array_index(tg->statics, i);
		long		id = sql_tg_row(coll, "static", l->cc_name, NULL, l->path);

		failed = (id == NONE) || sql_insert_tg_static(coll, tg_id, i, id, l->whole_archive);
		if(id != NONE && l->path)		// [Claude] 0.9.0 step 8
			g_hash_table_replace(tg->archive_ids, g_strdup(l->path), GSIZE_TO_POINTER((gsize) id));
	}

	for(guint i = 0; i < tg->needed->len && !failed; i++) {
		struct tg_link	*l = g_ptr_array_index(tg->needed, i);
		const char	*so_name = l->path ? g_hash_table_lookup(tg->so_names, l->path) : NULL;
		long		id = sql_tg_row(coll, "shared", l->cc_name, so_name, l->path);

		failed = (id == NONE) || sql_insert_tg_needed(coll, tg_id, i, id);
	}

	sql_exec(coll->db, failed ? "ROLLBACK;" : "COMMIT;");

	return failed ? NONE : tg_id;
}
