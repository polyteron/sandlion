// [Claude] 0.9.0 translation groups: the TG a run collects (-g), from a TG list made by tools/barebear_tgs.pl (-s)
//
// The list is tab-separated, one record per line; O, L and N lines belong to the T line above them:
//	B	<base directory>
//	T	<kind>	<output>	<soname>
//	O	<object output>	<srcfile>
//	L	<whole_archive 0|1>	<archive>	<cc_name>
//	N	<library>	<cc_name>
//	G	<start|end>
// [Claude] 0.9.0 step 8.2 O, L, N and G lines are in link command order, an archive or library once per placement;
// the TG's are kept in that order (inputs), and once each in statics and needed.
// Paths are relative to the B directory. Only the T record named by -g is kept, with the sonames of every so.
// [Claude] 0.9.0 step 8 An archive the TG links (an L line naming a T of the list) dissolves into it, as ld copies
// the members it pulls into the output: the archive's O lines, and those of archives it links in turn, become the
// TG's own objects, each remembering the L line's archive (member_of; translation_units.archive_id). An L line
// naming no T of the list (a library from outside the build) has no objects to collect.
// A compile command belongs to the TG when its -o object is one of the TG's objects, or, without -o, when its
// source is one of the TG's sources.
//
// tg_read
// ├── path_canonicalize
// ├── tg_add_link
// │   └── tg_link_new
// ├── tg_add_input
// └── tg_dissolve_archive ── path_canonicalize
// tg_owns_command ── path_canonicalize
// tg_store
// ├── tg_kind_to_type
// ├── db_set_meta_tg
// ├── db_resolve_tg_row
// ├── db_clear_tg_links
// ├── db_insert_tg_static ── db_resolve_tg_row
// └── db_insert_tg_needed ── db_resolve_tg_row
// tg_free ── tg_link_free

#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<glib.h>
#include<clang-c/Index.h>
#include<clang-c/CXCompilationDatabase.h>

#include "collector.h"

////////////////////
// dir/path with . and .. folded, then resolved when it exists; g_free() it
static char * path_canonicalize(const char *dir, const char *path) {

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
static struct tg_link * tg_link_new(const char *path, const char *cc_name, int whole_archive) {

	struct tg_link *link = g_new0(struct tg_link, 1);

	link->path = (path && *path) ? g_strdup(path) : NULL;
	link->cc_name = (cc_name && *cc_name) ? g_strdup(cc_name) : NULL;
	link->whole_archive = whole_archive;

	return link;
}

////////////////////
// [Claude] 0.9.0 step 8.2 Append one input of the TG's link command; object is taken over, link is borrowed
static void tg_add_input(struct tg_spec *tg, enum tg_input_kind kind, char *object, struct tg_link *link, int whole_archive) {

	struct tg_input *input = g_new0(struct tg_input, 1);

	input->kind = kind;
	input->object = object;
	input->link = link;
	input->whole_archive = whole_archive;
	g_ptr_array_add(tg->inputs, input);
}

////////////////////
// [Claude] 0.9.0 step 8.2 The statics or needed entry of an L or N line, added at its first placement; a later
// placement with --whole-archive sets whole_archive. keys: "L:" or "N:" + path, or + -l<cc_name>, -> struct tg_link
static struct tg_link * tg_add_link(GPtrArray *list, GHashTable *keys, const char *prefix, const char *path,
	const char *cc_name, int whole_archive) {

	char *key = g_strdup_printf("%s%s%s", prefix, *path ? "" : "-l", *path ? path : cc_name);
	struct tg_link *link = g_hash_table_lookup(keys, key);

	if(link) {
		if(whole_archive)
			link->whole_archive = 1;

		g_free(key);
		return link;
	}

	link = tg_link_new(path, cc_name, whole_archive);
	g_ptr_array_add(list, link);
	g_hash_table_insert(keys, key, link);

	return link;
}

////////////////////
static void tg_input_free(gpointer data) {

	struct tg_input *input = data;

	g_free(input->object);
	g_free(input);
}

////////////////////
static void tg_link_free(gpointer data) {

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

static void tg_block_free(gpointer data) {

	struct tg_block *block = data;

	g_ptr_array_free(block->objects, TRUE);
	g_ptr_array_free(block->archives, TRUE);
	g_free(block);
}

////////////////////
// [Claude] 0.9.0 step 8 An archive's members as the TG's objects, attributed to archive (the TG's own L line), and
// the members of the archives it links, once each
static void tg_dissolve_archive(struct tg_spec *tg, GHashTable *blocks, const char *path, const char *archive, GHashTable *seen) {

	struct tg_block *block = g_hash_table_lookup(blocks, path);

	if(block == NULL || g_hash_table_contains(seen, path))
		return;

	g_hash_table_add(seen, g_strdup(path));

	for(guint i = 0; i + 1 < block->objects->len; i += 2) {
		char *object = path_canonicalize(tg->base, g_ptr_array_index(block->objects, i));
		char *source = path_canonicalize(tg->base, g_ptr_array_index(block->objects, i + 1));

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
	for(guint i = 0; i < block->archives->len; i++)
		tg_dissolve_archive(tg, blocks, g_ptr_array_index(block->archives, i), archive, seen);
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
	g_ptr_array_free(tg->inputs, TRUE);		// [Claude] 0.9.0 step 8.2
	g_ptr_array_free(tg->version_scripts, TRUE);	// [Claude] 0.9.0 6a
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
	GHashTable	*blocks = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, tg_block_free);	// [Claude] 8
	struct tg_block	*block = NULL;
	GHashTable	*link_keys = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);	// [Claude] 8.2

	if(in == NULL) {
		fprintf(stderr, "tg_read() - cannot open '%s': %m\n", file);
		return NULL;
	}

	tg = g_new0(struct tg_spec, 1);
	tg->objects  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	tg->sources  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	tg->statics  = g_ptr_array_new_with_free_func(tg_link_free);
	tg->needed   = g_ptr_array_new_with_free_func(tg_link_free);
	tg->inputs   = g_ptr_array_new_with_free_func(tg_input_free);	// [Claude] 0.9.0 step 8.2
	tg->so_names = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	tg->targets  = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);	// [Claude] 0.9.0 types.db
	tg->member_of   = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);	// [Claude] 0.9.0 step 8
	tg->archive_ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	tg->version_scripts = g_ptr_array_new_with_free_func(g_free);		// [Claude] 0.9.0 6a

	while(getline(&line, &size, in) != -1) {
		line[strcspn(line, "\n")] = '\0';

		char	**fields = g_strsplit(line, "\t", -1);
		guint	n = g_strv_length(fields);

		if(n >= 2 && strcmp(fields[0], "B") == 0) {
			g_free(tg->base);
			tg->base = path_canonicalize("/", fields[1]);
		}
		else if(n >= 4 && strcmp(fields[0], "T") == 0) {
			if(*fields[3])
				g_hash_table_replace(tg->so_names, g_strdup(fields[2]), g_strdup(fields[3]));

			g_hash_table_add(tg->targets, g_strdup(fields[2]));		// [Claude] 0.9.0 types.db

			// [Claude] 0.9.0 step 8
			block = g_new0(struct tg_block, 1);
			block->objects = g_ptr_array_new_with_free_func(g_free);
			block->archives = g_ptr_array_new_with_free_func(g_free);
			g_hash_table_replace(blocks, g_strdup(fields[2]), block);

			in_tg = (strcmp(fields[2], tg_path) == 0);
			if(in_tg) {
				found = 1;
				tg->path = g_strdup(fields[2]);
				tg->kind = g_strdup(fields[1]);
				tg->so_name = *fields[3] ? g_strdup(fields[3]) : NULL;
			}
		}
		// [Claude] 0.9.0 step 8 every T's objects and archives, for the archives the TG links
		if(block && n >= 3 && strcmp(fields[0], "O") == 0) {
			g_ptr_array_add(block->objects, g_strdup(fields[1]));
			g_ptr_array_add(block->objects, g_strdup(fields[2]));
		}
		if(block && n >= 4 && strcmp(fields[0], "L") == 0 && *fields[2])
			g_ptr_array_add(block->archives, g_strdup(fields[2]));

		// [Claude] 0.9.0 step 8.2 every line of the TG is also an input, in link order
		if(in_tg && tg->base && n >= 3 && strcmp(fields[0], "O") == 0) {
			char *source = path_canonicalize(tg->base, fields[2]);
			char *object = path_canonicalize(tg->base, fields[1]);

			tg_add_input(tg, TI_object, g_strdup(object), NULL, 0);
			g_hash_table_replace(tg->objects, object, g_strdup(source));
			g_hash_table_add(tg->sources, source);
		}
		else if(in_tg && n >= 4 && strcmp(fields[0], "L") == 0) {
			struct tg_link *link = tg_add_link(tg->statics, link_keys, "L:", fields[2], fields[3], atoi(fields[1]));

			tg_add_input(tg, TI_archive, NULL, link, atoi(fields[1]));
		}
		else if(in_tg && n >= 3 && strcmp(fields[0], "N") == 0) {
			struct tg_link *link = tg_add_link(tg->needed, link_keys, "N:", fields[1], fields[2], 0);

			tg_add_input(tg, TI_shared, NULL, link, 0);
		}
		// [Claude] 0.9.0 6a the output's version scripts, in order
		else if(in_tg && tg->base && n >= 2 && strcmp(fields[0], "V") == 0) {
			g_ptr_array_add(tg->version_scripts, path_canonicalize(tg->base, fields[1]));
		}
		else if(in_tg && n >= 2 && strcmp(fields[0], "G") == 0) {
			tg_add_input(tg, strcmp(fields[1], "start") == 0 ? TI_group_start : TI_group_end, NULL, NULL, 0);
		}

		g_strfreev(fields);
	}
	free(line);
	fclose(in);
	g_hash_table_destroy(link_keys);		// [Claude] 0.9.0 step 8.2

	// [Claude] 0.9.0 step 8 the archives the TG links dissolve into it
	if(found && tg->base) {
		GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);

		g_hash_table_add(seen, g_strdup(tg->path));
		for(guint i = 0; i < tg->statics->len; i++) {
			struct tg_link *archive_link = g_ptr_array_index(tg->statics, i);

			if(archive_link->path)
				tg_dissolve_archive(tg, blocks, archive_link->path, archive_link->path, seen);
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
int tg_owns_command(struct tg_spec *tg, CXCompileCommand command, const char *dir, const char *source, long *archive_id) {

	unsigned int	n_args = clang_CompileCommand_getNumArgs(command);
	char		*object = NULL;
	int		wanted;

	for(unsigned int i = 0; i < n_args && object == NULL; i++) {
		CXString	arg = clang_CompileCommand_getArg(command, i);
		const char	*text = clang_getCString(arg);

		if(strcmp(text, "-o") == 0 && i + 1 < n_args) {
			CXString next = clang_CompileCommand_getArg(command, i + 1);

			object = path_canonicalize(dir, clang_getCString(next));
			clang_disposeString(next);
		}
		else if(strncmp(text, "-o", 2) == 0 && text[2]) {
			object = path_canonicalize(dir, text + 2);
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
static const char * tg_kind_to_type(const char *kind) {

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

	db_begin(coll->db);		// [Claude] 0.9.0 5d

	if(db_set_meta_tg(coll, tg->path)) {
		db_rollback(coll->db);
		return NONE;
	}

	tg_id = db_resolve_tg_row(coll, tg_kind_to_type(tg->kind), NULL, tg->so_name, tg->path);
	if(tg_id == NONE || db_clear_tg_links(coll, tg_id)) {
		db_rollback(coll->db);
		return NONE;
	}

	for(guint i = 0; i < tg->statics->len && !failed; i++) {
		struct tg_link	*link = g_ptr_array_index(tg->statics, i);
		long		id = db_resolve_tg_row(coll, "static", link->cc_name, NULL, link->path);

		failed = (id == NONE) || db_insert_tg_static(coll, tg_id, i, id, link->whole_archive);
		if(id != NONE && link->path)		// [Claude] 0.9.0 step 8
			g_hash_table_replace(tg->archive_ids, g_strdup(link->path), GSIZE_TO_POINTER((gsize) id));
	}

	for(guint i = 0; i < tg->needed->len && !failed; i++) {
		struct tg_link	*link = g_ptr_array_index(tg->needed, i);
		const char	*so_name = link->path ? g_hash_table_lookup(tg->so_names, link->path) : NULL;
		long		id = db_resolve_tg_row(coll, "shared", link->cc_name, so_name, link->path);

		failed = (id == NONE) || db_insert_tg_needed(coll, tg_id, i, id);
	}

	// [Claude] 0.9.0 5d db_rollback / db_commit
	if(failed)
		db_rollback(coll->db);
	else
		db_commit(coll->db);


	return failed ? NONE : tg_id;
}
