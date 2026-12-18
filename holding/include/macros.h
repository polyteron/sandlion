// [Claude] 0.9.0 holding: include/collector.h's macro, skipped-range and extent definitions, taken out of the
// Redwood copy, kept for reuse (macros.cpp, preprocessor.c, locations.c, holding/db/sql_macros.c)

// trees.flags bits
#define NODE_FROM_MACRO		(1 << 0)

// [Claude] macros.flags bits
#define MACRO_FUNCTION_LIKE	(1 << 0)
#define MACRO_VARIADIC		(1 << 1)
#define MACRO_BUILTIN		(1 << 2)

// [Claude] macro_tokens.flags bits
#define MACRO_TOKEN_SPACE	(1 << 0)

// [Claude] How an argument goes into a substitution site, e_macro_subst
enum macro_subst {
	MS_none		= 0,
	MS_plain	= 1,
	MS_stringize	= 2,
	MS_paste	= 3
};


////////////////////
// Source extent, expansion locations; end is just past the last character
struct extent {
	long		file_id;
	unsigned int	begin_line, begin_col;
	unsigned int	end_line, end_col;
	unsigned int	flags;
};


////////////////////
// [Claude] A macro body token for sql_insert_macro_tokens: a substitution site has param_pos (from 1) and its
// kind, a macro site the definition it resolved to (site_id), NONE otherwise
struct macro_token {
	const char		*text;
	int			flags;
	int			param_pos;
	enum macro_subst	subst;
	long			site_id;
};


long		sql_find_macro(struct collector *, const char *, long, unsigned int, unsigned int, const void *, int);	// [Claude]
long		sql_insert_macro(struct collector *, const char *, long, unsigned int, unsigned int, int, const void *, int,
			const char **, int);									// [Claude]
int		sql_insert_macro_tokens(struct collector *, long, const struct macro_token *, int);		// [Claude]
long		sql_insert_macro_use(struct collector *, long, const struct extent *, const char **, int);	// [Claude]
int		sql_macro_uses_stored(struct collector *, long);						// [Claude]

	sqlite3_stmt	*skipped_insert;

	sqlite3_stmt	*macro_find;		// [Claude] macros
	sqlite3_stmt	*macro_insert;
	sqlite3_stmt	*macro_param_insert;
	sqlite3_stmt	*macro_token_insert;
	sqlite3_stmt	*macro_use_insert;
	sqlite3_stmt	*macro_arg_insert;
	sqlite3_stmt	*macro_uses_stored;

	// file ids the current TU stored definitions from: its skipped ranges are kept for these
	GHashTable		*collected_files;
