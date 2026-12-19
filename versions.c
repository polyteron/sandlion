#include<stdio.h>
#include<string.h>
#include<fnmatch.h>
#include<glib.h>
#include<sqlite3.h>
#include<clang-c/Index.h>

#include "collector.h"

// [Claude] 0.9.0 6a Version scripts (ld --version-script), read and matched as ld does (binutils 2.44):
//	the lexer of ld/ldlex.l in its VERS_SCRIPT and VERS_NODE states, the grammar of ld/ldgram.y
//	(version_script_file: vers_nodes), lang_new_vers_pattern, realsymbol, lang_finalize_version_expr_head,
//	lang_register_vers_node and lang_vers_match of ld/ldlang.c.
//
// A script is a series of version nodes, `NAME { global: a; b*; local: *; } DEP;`, or one anonymous node
// `{ ... };`. Every --version-script adds its nodes after the previous one's, in order.
// Each node has two heads, globals and locals. A head keeps its literal patterns (no unescaped ? * [, ld's htab)
// apart from its glob patterns (head->remaining), and the globs in ld's list order: the grammar prepends every
// pattern (lang_new_vers_pattern: ret->next = orig), so the list runs from the last pattern written to the first.
// A C symbol is matched against every language's patterns by its own name: bfd_demangle gives no demangled form
// for a name that is not mangled, and ld then matches the name itself (lang_vers_match: c_sym, cxx_sym = sym).
//
// versions_read ── versions_read_file ── vers_lex_*, vers_parse_node ── vers_parse_body ── vers_parse_defns
//                                                                                          ── vers_add_pattern ── vers_realsymbol
// versions_match ── fnmatch
// versions_find ── versions_match, vers_head_is_empty
// versions_free

enum vers_token {
	VT_END,
	VT_ERROR,
	VT_TAG,		// VERS_TAG, outside a node
	VT_IDENT,	// VERS_IDENTIFIER, inside a node: a pattern
	VT_NAME,	// a quoted string: a literal name (or extern's language)
	VT_GLOBAL,
	VT_LOCAL,
	VT_EXTERN,
	VT_PUNCT	// { } ; : ,
};

// Lexer state: the text, where it stands, whether it is inside a node (VERS_NODE) and how deep in extern blocks
struct vers_lexer {
	const char	*text;
	const char	*p;
	const char	*file;
	int		in_node;
	int		nesting;
	enum vers_token	token;
	char		*value;		// the token's text (VT_TAG, VT_IDENT, VT_NAME), its character (VT_PUNCT)
};

////////////////////
// Whether c is a V_TAG character: [._a-zA-Z0-9], first [.$_a-zA-Z]
static int vers_is_tag_char(int c, int first) {

	if(g_ascii_isalpha(c) || c == '.' || c == '_')
		return 1;

	if(first)
		return c == '$';

	return g_ascii_isdigit(c);
}

////////////////////
// Whether c is a V_IDENTIFIER character: [*?.$_a-zA-Z\[\]\-\!\^\\], digits after the first
static int vers_is_ident_char(int c, int first) {

	if(g_ascii_isalpha(c) || strchr("*?.$_[]-!^\\", c) != NULL)
		return 1;

	return !first && g_ascii_isdigit(c);
}

////////////////////
// Skip white space, /* */ comments and # comments (ldlex.l)
static void vers_lex_skip(struct vers_lexer *lex) {

	for(;;) {
		while(*lex->p == ' ' || *lex->p == '\t' || *lex->p == '\r' || *lex->p == '\n')
			lex->p++;

		if(lex->p[0] == '/' && lex->p[1] == '*') {
			const char *end = strstr(lex->p + 2, "*/");

			lex->p = end != NULL ? end + 2 : lex->p + strlen(lex->p);
			continue;
		}
		if(*lex->p == '#') {
			lex->p += strcspn(lex->p, "\n");
			continue;
		}

		return;
	}
}

////////////////////
// The next token. Inside a node: a quoted string (NAME), global, local, extern (a keyword only as the whole
// identifier, flex taking the longest match), an identifier, punctuation; outside: a tag, punctuation
static void vers_lex_next(struct vers_lexer *lex) {

	g_free(lex->value);
	lex->value = NULL;
	vers_lex_skip(lex);

	char c = *lex->p;

	if(c == '\0') {
		lex->token = VT_END;
		return;
	}

	if(strchr("{};:,", c) != NULL) {
		lex->value = g_strndup(lex->p, 1);
		lex->token = VT_PUNCT;
		lex->p++;

		// ldlex.l: '{' outside a node enters it; inside, '{' and '}' count extern nesting, the last '}' leaves
		if(c == '{' && !lex->in_node) {
			lex->in_node = 1;
			lex->nesting = 0;
		}
		else if(c == '{')
			lex->nesting++;

		else if(c == '}' && lex->in_node && --lex->nesting < 0)
			lex->in_node = 0;

		return;
	}

	if(lex->in_node && c == '"') {
		const char *end = strchr(lex->p + 1, '"');

		if(end == NULL) {
			lex->token = VT_ERROR;
			return;
		}
		lex->value = g_strndup(lex->p + 1, end - lex->p - 1);
		lex->token = VT_NAME;
		lex->p = end + 1;
		return;
	}

	const char *start = lex->p;

	if(lex->in_node && vers_is_ident_char(c, 1)) {
		lex->p++;
		while(vers_is_ident_char(*lex->p, 0) || (lex->p[0] == ':' && lex->p[1] == ':')) {
			if(*lex->p == ':')
				lex->p++;

			lex->p++;
		}
		lex->value = g_strndup(start, lex->p - start);

		if(strcmp(lex->value, "global") == 0)
			lex->token = VT_GLOBAL;

		else if(strcmp(lex->value, "local") == 0)
			lex->token = VT_LOCAL;

		else if(strcmp(lex->value, "extern") == 0)
			lex->token = VT_EXTERN;

		else
			lex->token = VT_IDENT;

		return;
	}

	if(!lex->in_node && vers_is_tag_char(c, 1)) {
		lex->p++;
		while(vers_is_tag_char(*lex->p, 0))
			lex->p++;

		lex->value = g_strndup(start, lex->p - start);
		lex->token = VT_TAG;
		return;
	}

	lex->token = VT_ERROR;
}

////////////////////
// Whether the current token is the punctuation c
static int vers_lex_is(struct vers_lexer *lex, char c) {

	return lex->token == VT_PUNCT && lex->value[0] == c;
}

////////////////////
// realsymbol (ldlang.c): the name a pattern stands for with its backslash quotes removed, NULL when it is a glob
// (an unescaped ? * or [)
static char * vers_realsymbol(const char *pattern) {

	GString	*name = g_string_new(NULL);
	int	backslash = 0;

	for(const char *p = pattern; *p != '\0'; p++) {
		if(backslash) {
			name->str[name->len - 1] = *p;
			backslash = 0;
			continue;
		}

		if(*p == '?' || *p == '*' || *p == '[') {
			g_string_free(name, TRUE);
			return NULL;
		}

		g_string_append_c(name, *p);
		backslash = *p == '\\';
	}

	return g_string_free(name, FALSE);
}

////////////////////
// A pattern of a head (lang_new_vers_pattern), in source order for now: is_literal for a quoted name, else a
// literal when realsymbol finds no glob in it; lang from extern's string (C, C++, Java; any other is an error
// and taken as C, as ld reports it)
static void vers_add_pattern(GPtrArray *patterns, const char *text, const char *lang, int is_literal,
	const char *file) {

	struct vers_expr *expr = g_new0(struct vers_expr, 1);
	char *name = is_literal ? g_strdup(text) : vers_realsymbol(text);

	expr->literal = name != NULL;
	expr->pattern = name != NULL ? name : g_strdup(text);

	if(lang == NULL || g_ascii_strcasecmp(lang, "C") == 0)
		expr->lang = VL_C;

	else if(g_ascii_strcasecmp(lang, "C++") == 0)
		expr->lang = VL_CXX;

	else if(g_ascii_strcasecmp(lang, "Java") == 0)
		expr->lang = VL_JAVA;

	else {
		fprintf(stderr, "versions_read() - %s: unknown language `%s' in version information\n", file, lang);
		expr->lang = VL_C;
	}

	g_ptr_array_add(patterns, expr);
}

static int vers_parse_defns(struct vers_lexer *lex, GPtrArray *patterns, const char *lang);

////////////////////
// One item of vers_defns: an identifier, a quoted name, the keywords as plain patterns, or an extern block
// (EXTERN NAME '{' vers_defns opt_semicolon '}'). 0 on success
static int vers_parse_item(struct vers_lexer *lex, GPtrArray *patterns, const char *lang) {

	if(lex->token == VT_IDENT || lex->token == VT_NAME) {
		vers_add_pattern(patterns, lex->value, lang, lex->token == VT_NAME, lex->file);
		vers_lex_next(lex);
		return 0;
	}

	if(lex->token == VT_GLOBAL || lex->token == VT_LOCAL) {
		vers_add_pattern(patterns, lex->value, lang, 0, lex->file);
		vers_lex_next(lex);
		return 0;
	}

	if(lex->token != VT_EXTERN)
		return 1;

	vers_lex_next(lex);
	if(lex->token != VT_NAME) {
		vers_add_pattern(patterns, "extern", lang, 0, lex->file);
		return 0;
	}

	char *block_lang = g_strdup(lex->value);
	int result = 1;

	vers_lex_next(lex);
	if(vers_lex_is(lex, '{')) {
		vers_lex_next(lex);
		result = vers_parse_defns(lex, patterns, block_lang);
		if(result == 0 && vers_lex_is(lex, ';'))
			vers_lex_next(lex);

		if(result == 0 && vers_lex_is(lex, '}'))
			vers_lex_next(lex);

		else
			result = 1;

	}
	g_free(block_lang);

	return result;
}

////////////////////
// vers_defns: items separated by ';', at least one; stops before a ';' that is followed by global/local with ':',
// by a '}', or by the end of what the caller parses. 0 on success
static int vers_parse_defns(struct vers_lexer *lex, GPtrArray *patterns, const char *lang) {

	if(vers_parse_item(lex, patterns, lang))
		return 1;

	while(vers_lex_is(lex, ';')) {
		const char	*save_p = lex->p;
		int		save_in = lex->in_node, save_nesting = lex->nesting;

		vers_lex_next(lex);

		// ';' then '}' or "global :" / "local :" ends the list: put the ';' back for the caller
		int ends = vers_lex_is(lex, '}');

		if((lex->token == VT_GLOBAL || lex->token == VT_LOCAL) && !ends) {
			const char *after = lex->p;

			while(*after == ' ' || *after == '\t' || *after == '\r' || *after == '\n')
				after++;

			ends = *after == ':';
		}

		if(ends) {
			lex->p = save_p;
			lex->in_node = save_in;
			lex->nesting = save_nesting;
			g_free(lex->value);
			lex->value = g_strdup(";");
			lex->token = VT_PUNCT;
			return 0;
		}

		if(vers_parse_item(lex, patterns, lang))
			return 1;

	}

	return 0;
}

////////////////////
// One head's patterns in ld's order (the list runs from the last written to the first), literals apart from
// globs (lang_finalize_version_expr_head); a repeated literal of the same language is dropped as ld drops it
static void vers_finalize_head(struct vers_head *head, GPtrArray *patterns) {

	head->literals = g_ptr_array_new();
	head->remaining = g_ptr_array_new();

	for(guint i = patterns->len; i > 0; i--) {
		struct vers_expr *expr = g_ptr_array_index(patterns, i - 1);

		if(!expr->literal) {
			g_ptr_array_add(head->remaining, expr);
			continue;
		}

		int is_duplicate = 0;

		for(guint j = 0; j < head->literals->len; j++) {
			struct vers_expr *seen = g_ptr_array_index(head->literals, j);

			if(seen->lang == expr->lang && strcmp(seen->pattern, expr->pattern) == 0)
				is_duplicate = 1;

		}

		if(is_duplicate) {
			g_free(expr->pattern);
			g_free(expr);
			continue;
		}

		g_ptr_array_add(head->literals, expr);
	}
}

////////////////////
// vers_tag: empty | defns ';' | global ':' defns ';' | local ':' defns ';' | global ':' defns ';' local ':'
// defns ';'. The patterns go to globals and locals in source order. 0 on success
static int vers_parse_body(struct vers_lexer *lex, GPtrArray *globals, GPtrArray *locals) {

	if(vers_lex_is(lex, '}'))
		return 0;

	GPtrArray *target = globals;

	if(lex->token == VT_GLOBAL || lex->token == VT_LOCAL) {
		const char *after = lex->p;

		while(*after == ' ' || *after == '\t' || *after == '\r' || *after == '\n')
			after++;

		if(*after == ':') {
			target = lex->token == VT_LOCAL ? locals : globals;
			int was_global = lex->token == VT_GLOBAL;

			vers_lex_next(lex);
			vers_lex_next(lex);
			if(vers_parse_defns(lex, target, NULL) || !vers_lex_is(lex, ';'))
				return 1;

			vers_lex_next(lex);
			if(!was_global || lex->token != VT_LOCAL)
				return 0;

			vers_lex_next(lex);
			if(!vers_lex_is(lex, ':'))
				return 1;

			vers_lex_next(lex);
			if(vers_parse_defns(lex, locals, NULL) || !vers_lex_is(lex, ';'))
				return 1;

			vers_lex_next(lex);
			return 0;
		}
	}

	if(vers_parse_defns(lex, target, NULL) || !vers_lex_is(lex, ';'))
		return 1;

	vers_lex_next(lex);

	return 0;
}

////////////////////
// vers_node: [TAG] '{' vers_tag '}' [verdep] ';' added after the nodes so far (lang_register_vers_node: an
// anonymous node cannot be combined with named ones; a repeated name is an error). 0 on success
static int vers_parse_node(struct vers_lexer *lex, GPtrArray *nodes, int *version_index) {

	char *name = NULL;

	if(lex->token == VT_TAG) {
		name = g_strdup(lex->value);
		vers_lex_next(lex);
	}

	if(!vers_lex_is(lex, '{')) {
		g_free(name);
		return 1;
	}
	vers_lex_next(lex);

	struct vers_node *node = g_new0(struct vers_node, 1);
	GPtrArray *globals = g_ptr_array_new();
	GPtrArray *locals = g_ptr_array_new();
	int result = vers_parse_body(lex, globals, locals);

	node->name = name != NULL ? name : g_strdup("");
	node->deps = g_ptr_array_new_with_free_func(g_free);
	vers_finalize_head(&node->globals, globals);
	vers_finalize_head(&node->locals, locals);
	g_ptr_array_free(globals, TRUE);
	g_ptr_array_free(locals, TRUE);

	if(result == 0 && vers_lex_is(lex, '}'))
		vers_lex_next(lex);

	else
		result = 1;

	while(result == 0 && lex->token == VT_TAG) {
		g_ptr_array_add(node->deps, g_strdup(lex->value));
		vers_lex_next(lex);
	}

	if(result == 0 && vers_lex_is(lex, ';'))
		vers_lex_next(lex);

	else
		result = 1;

	for(guint i = 0; result == 0 && i < nodes->len; i++) {
		struct vers_node *other = g_ptr_array_index(nodes, i);

		if(node->name[0] == '\0' || other->name[0] == '\0') {
			fprintf(stderr, "versions_read() - %s: anonymous version tag cannot be combined with other version "
				"tags\n", lex->file);
			result = 1;
		}
		else if(strcmp(other->name, node->name) == 0) {
			fprintf(stderr, "versions_read() - %s: duplicate version tag `%s'\n", lex->file, node->name);
			result = 1;
		}
	}

	node->vernum = node->name[0] != '\0' ? ++*version_index : 0;
	g_ptr_array_add(nodes, node);

	return result;
}

////////////////////
// One script's nodes, added to nodes. 0 on success
static int versions_read_file(const char *file, GPtrArray *nodes, int *version_index) {

	char	*text = NULL;
	GError	*error = NULL;

	if(!g_file_get_contents(file, &text, NULL, &error)) {
		fprintf(stderr, "versions_read() - cannot read '%s': %s\n", file, error->message);
		g_error_free(error);
		return 1;
	}

	struct vers_lexer lex = {
		.text	= text,
		.p	= text,
		.file	= file
	};
	int result = 0;

	vers_lex_next(&lex);
	if(lex.token == VT_END)
		result = 1;

	while(result == 0 && lex.token != VT_END)
		result = vers_parse_node(&lex, nodes, version_index);

	if(result)
		fprintf(stderr, "versions_read() - %s: syntax error in VERSION script\n", file);

	g_free(lex.value);
	g_free(text);

	return result;
}

////////////////////
// The version nodes of the scripts (paths, char *), in order; NULL when a script cannot be read or parsed (ld
// stops there)
GPtrArray * versions_read(GPtrArray *paths) {

	GPtrArray	*nodes = g_ptr_array_new_with_free_func(versions_free_node);
	int		version_index = 0;

	for(guint i = 0; i < paths->len; i++) {
		if(versions_read_file(g_ptr_array_index(paths, i), nodes, &version_index)) {
			g_ptr_array_free(nodes, TRUE);
			return NULL;
		}
	}

	return nodes;
}

////////////////////
// lang_vers_match for a C symbol: the next pattern of head that matches name after prev (NULL: from the start).
// The literals first, only when prev is NULL or a literal (ld's htab); then the globs from the start (prev NULL
// or a literal) or after prev, a "*" pattern matching at once
struct vers_expr * versions_match(struct vers_head *head, struct vers_expr *prev, const char *name) {

	if(prev == NULL || prev->literal) {
		for(guint i = 0; prev == NULL && i < head->literals->len; i++) {
			struct vers_expr *expr = g_ptr_array_index(head->literals, i);

			if(strcmp(expr->pattern, name) == 0)
				return expr;

		}
	}

	guint start = 0;

	if(prev != NULL && !prev->literal) {
		while(start < head->remaining->len && g_ptr_array_index(head->remaining, start) != prev)
			start++;

		start++;
	}

	for(guint i = start; i < head->remaining->len; i++) {
		struct vers_expr *expr = g_ptr_array_index(head->remaining, i);

		if(strcmp(expr->pattern, "*") == 0)
			return expr;

		if(fnmatch(expr->pattern, name, 0) == 0)
			return expr;

	}

	return NULL;
}

////////////////////
// Whether a head has no pattern (ld: head->list == NULL)
static int vers_head_is_empty(struct vers_head *head) {

	return head->literals->len == 0 && head->remaining->len == 0;
}

////////////////////
// bfd_find_version_for_sym (bfd/linker.c): the version node a C symbol (name) belongs to, NULL when none matches
// (exported unversioned: _bfd_elf_link_assign_sym_version leaves vertree NULL). hide is set when the node returned
// is a local match (the symbol is not exported). Node by node in script order: a literal global match ends the
// search, a glob keeps looking for a more explicit one, a literal local match overrides any global wildcard; "*"
// matches count only when nothing else did. A global match is never hidden here: hiding it takes a versioned
// definition of the same node (.symver, exist_ver), which is not modelled
struct vers_node * versions_find(GPtrArray *nodes, const char *name, int *hide) {

	struct vers_node *local_ver = NULL, *global_ver = NULL;
	struct vers_node *star_local_ver = NULL, *star_global_ver = NULL;

	*hide = 0;
	for(guint i = 0; i < nodes->len; i++) {
		struct vers_node	*node = g_ptr_array_index(nodes, i);
		struct vers_expr	*match = NULL;

		if(!vers_head_is_empty(&node->globals)) {
			while((match = versions_match(&node->globals, match, name)) != NULL) {
				if(match->literal || strcmp(match->pattern, "*") != 0)
					global_ver = node;

				else
					star_global_ver = node;

				// a glob: keep looking for a more explicit, perhaps even local, match
				if(match->literal)
					break;

			}

			if(match != NULL)
				break;

		}

		if(!vers_head_is_empty(&node->locals)) {
			while((match = versions_match(&node->locals, match, name)) != NULL) {
				if(match->literal || strcmp(match->pattern, "*") != 0)
					local_ver = node;

				else
					star_local_ver = node;

				// an exact local match overrides a global wildcard
				if(match->literal) {
					global_ver = NULL;
					star_global_ver = NULL;
					break;
				}
			}

			if(match != NULL)
				break;

		}
	}

	if(global_ver == NULL && local_ver == NULL)
		global_ver = star_global_ver;

	if(global_ver != NULL)
		return global_ver;

	if(local_ver == NULL)
		local_ver = star_local_ver;

	if(local_ver != NULL) {
		*hide = 1;
		return local_ver;
	}

	return NULL;
}

////////////////////
// Free one head's patterns
static void versions_free_head(struct vers_head *head) {

	for(guint i = 0; i < head->literals->len; i++) {
		struct vers_expr *expr = g_ptr_array_index(head->literals, i);

		g_free(expr->pattern);
		g_free(expr);
	}
	for(guint i = 0; i < head->remaining->len; i++) {
		struct vers_expr *expr = g_ptr_array_index(head->remaining, i);

		g_free(expr->pattern);
		g_free(expr);
	}
	g_ptr_array_free(head->literals, TRUE);
	g_ptr_array_free(head->remaining, TRUE);
}

////////////////////
// Free a version node (GDestroyNotify of versions_read's array)
void versions_free_node(gpointer data) {

	struct vers_node *node = data;

	versions_free_head(&node->globals);
	versions_free_head(&node->locals);
	g_ptr_array_free(node->deps, TRUE);
	g_free(node->name);
	g_free(node);
}
