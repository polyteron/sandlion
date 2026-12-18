// [Claude] macros.cpp: macro definitions and uses (Sapling 0.8.8, db/sapling.sql MACROS)
//
// libclang has no API for a macro's parameters or body, or for the definition in effect at a use, so this
// reads clang's own objects behind the TU libclang parsed: CXTranslationUnit -> ASTUnit -> Preprocessor and
// SourceManager. Needs the TU parsed with CXTranslationUnit_DetailedPreprocessingRecord, and clang's C++
// headers and libclang-cpp from the same clang build as libclang (Makefile, LLVM_CONFIG).
//
// Uses come from the preprocessing record: every invocation written in a file, the ones whose body is empty
// included. Definitions are stored when a use or a macro site first needs them, sites resolved at that use.

#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<string>
#include<vector>
#include<sqlite3.h>
#include<glib.h>
#include<clang-c/Index.h>
#include<clang/Frontend/ASTUnit.h>
#include<clang/Basic/SourceManager.h>
#include<clang/Lex/Preprocessor.h>
#include<clang/Lex/PreprocessingRecord.h>
#include<clang/Lex/MacroInfo.h>
#include<clang/Lex/Lexer.h>

extern "C" {
#include "sapling.h"
}

// libclang's private CXTranslationUnitImpl (tools/libclang/CXTranslationUnit.h), up to the member used here;
// must match the libclang being linked
struct cx_tu_impl {
	void		*cidx;
	clang::ASTUnit	*ast_unit;
};

////////////////////
// One TU's macro collection
struct macro_state {
	struct collector		*coll;
	const clang::SourceManager	*sm;
	clang::Preprocessor		*pp;
	const clang::LangOptions	*lo;
	long				main_file_id;

	GHashTable	*macro_ids;	// const clang::MacroInfo * -> macros.id
	GHashTable	*file_ids;	// FileID hash value -> files.id
	GHashTable	*use_files;	// files.id -> 1 the file's uses are kept, 2 they are not
	GHashTable	*seen_uses;	// "file:line:col" of the uses kept, for a header read more than once
};

////////////////////
// files.id of the file a location is in, 0 when it is in no file (<built-in>, the command line); the path is
// resolved the way files.c resolves a CXFile
static long file_id_of(struct macro_state *st, clang::SourceLocation loc) {

	clang::FileID	fid = st->sm->getFileID(st->sm->getSpellingLoc(loc));
	gpointer	key = GUINT_TO_POINTER(fid.getHashValue());
	gpointer	value;

	if(g_hash_table_lookup_extended(st->file_ids, key, NULL, &value))
		return GPOINTER_TO_INT(value);

	long id = 0;
	clang::OptionalFileEntryRef fe = st->sm->getFileEntryRefForID(fid);
	if(fe) {
		llvm::StringRef	real = fe->getFileEntry().tryGetRealPathName();
		std::string	path = real.empty() ? fe->getName().str() : real.str();
		char		*resolved = realpath(path.c_str(), NULL);

		id = file_id_for_path(st->coll, resolved ? resolved : path.c_str());
		free(resolved);
		if(id == NONE)
			id = 0;
	}

	g_hash_table_insert(st->file_ids, key, GINT_TO_POINTER(id));

	return id;
}

////////////////////
// Whether the uses written in a file are kept: the TU's own file and the files it stored definitions from,
// unless another TU kept them already
static int use_file_wanted(struct macro_state *st, long file_id) {

	gpointer value = g_hash_table_lookup(st->use_files, GINT_TO_POINTER(file_id));
	if(value)
		return GPOINTER_TO_INT(value) == 1;

	int wanted = (file_id == st->main_file_id || g_hash_table_contains(st->coll->collected_files, GINT_TO_POINTER(file_id)))
		&& !sql_macro_uses_stored(st->coll, file_id);

	g_hash_table_insert(st->use_files, GINT_TO_POINTER(file_id), GINT_TO_POINTER(wanted ? 1 : 2));

	return wanted;
}

////////////////////
// The definition of a name in effect at a location, from the preprocessor's #define/#undef history;
// NULL when the name is no macro there
static const clang::MacroInfo * definition_at(struct macro_state *st, const clang::IdentifierInfo *ii, clang::SourceLocation loc) {

	if(ii == NULL || !ii->hadMacroDefinition())
		return NULL;

	clang::MacroDirective *md = st->pp->getLocalMacroDirectiveHistory(ii);
	if(md == NULL)
		return NULL;

	clang::MacroDirective::DefInfo def = md->findDirectiveAtLoc(loc, *st->sm);

	return def ? def.getMacroInfo() : NULL;
}

////////////////////
// macros.id of a definition, stored with its parameters and body the first time; its macro sites are
// resolved at the location of the use that needs it (at) and stored first, recursively. NONE on failure
static long definition_id(struct macro_state *st, const clang::MacroInfo *mi, const char *name, clang::SourceLocation at) {

	gpointer value;
	if(g_hash_table_lookup_extended(st->macro_ids, (gpointer) mi, NULL, &value))
		return GPOINTER_TO_INT(value);

	int flags = 0;
	if(mi->isFunctionLike())
		flags |= MACRO_FUNCTION_LIKE;
	if(mi->isVariadic())
		flags |= MACRO_VARIADIC;
	if(mi->isBuiltinMacro())
		flags |= MACRO_BUILTIN;

	// Where the name sits in the #define; a builtin has no location
	long		file_id = 0;
	unsigned int	line = 0, col = 0;
	clang::SourceLocation def_loc = mi->getDefinitionLoc();
	if(!mi->isBuiltinMacro() && def_loc.isValid()) {
		file_id = file_id_of(st, def_loc);
		line    = st->sm->getSpellingLineNumber(def_loc);
		col     = st->sm->getSpellingColumnNumber(def_loc);
	}

	// Parameter names and body token texts, for the hash and the rows
	std::vector<std::string>	params, texts;
	std::vector<const char *>	param_names;
	for(unsigned int p = 0; p < mi->getNumParams(); p++)
		params.push_back(mi->params()[p]->getName().str());
	for(unsigned int p = 0; p < params.size(); p++)
		param_names.push_back(params[p].c_str());
	for(unsigned int k = 0; k < mi->getNumTokens(); k++)
		texts.push_back(st->pp->getSpelling(mi->getReplacementToken(k)));

	// SHA1 of the flags, parameter names, and each token's text and leading space
	GChecksum *checksum = g_checksum_new(G_CHECKSUM_SHA1);
	g_checksum_update(checksum, (const guchar *) &flags, sizeof(flags));
	for(unsigned int p = 0; p < params.size(); p++)
		g_checksum_update(checksum, (const guchar *) params[p].c_str(), params[p].size() + 1);
	for(unsigned int k = 0; k < texts.size(); k++) {
		guchar space = mi->getReplacementToken(k).hasLeadingSpace();
		g_checksum_update(checksum, (const guchar *) texts[k].c_str(), texts[k].size() + 1);
		g_checksum_update(checksum, &space, 1);
	}
	guint8	hash[20];
	gsize	hash_len = sizeof(hash);
	g_checksum_get_digest(checksum, hash, &hash_len);
	g_checksum_free(checksum);

	long id = sql_find_macro(st->coll, name, file_id, line, col, hash, hash_len);
	if(id != NONE) {
		g_hash_table_insert(st->macro_ids, (gpointer) mi, GINT_TO_POINTER(id));
		return id;
	}

	id = sql_insert_macro(st->coll, name, file_id, line, col, flags, hash, hash_len, param_names.data(), param_names.size());
	if(id == NONE)
		return NONE;

	// Known before the body goes in: a macro naming itself, or two naming each other, find it here
	g_hash_table_insert(st->macro_ids, (gpointer) mi, GINT_TO_POINTER(id));

	std::vector<struct macro_token> tokens(texts.size());
	for(unsigned int k = 0; k < texts.size(); k++) {
		const clang::Token		&tok = mi->getReplacementToken(k);
		const clang::IdentifierInfo	*ii  = tok.getIdentifierInfo();
		struct macro_token		*t   = &tokens[k];

		t->text		= texts[k].c_str();
		t->flags	= tok.hasLeadingSpace() ? MACRO_TOKEN_SPACE : 0;
		t->param_pos	= 0;
		t->subst	= MS_none;
		t->site_id	= NONE;

		if(ii == NULL)
			continue;

		// Substitution site: its kind by its neighbours, after # or on either side of ##
		int param = mi->isFunctionLike() ? mi->getParameterNum(ii) : -1;
		if(param >= 0) {
			t->param_pos = param + 1;
			if(k > 0 && mi->getReplacementToken(k - 1).is(clang::tok::hash))
				t->subst = MS_stringize;
			else if((k > 0 && mi->getReplacementToken(k - 1).is(clang::tok::hashhash))
				|| (k + 1 < texts.size() && mi->getReplacementToken(k + 1).is(clang::tok::hashhash)))
				t->subst = MS_paste;
			else
				t->subst = MS_plain;
			continue;
		}

		// Macro site: the definition the name has at the use
		const clang::MacroInfo *site = definition_at(st, ii, at);
		if(site)
			t->site_id = definition_id(st, site, texts[k].c_str(), at);
	}

	sql_insert_macro_tokens(st->coll, id, tokens.data(), tokens.size());

	return id;
}

////////////////////
// A function-like use's arguments as written, read from the invocation in its file: commas outside nested
// parentheses split them, except within the variadic argument; an argument's text runs from its first token
// to its last. A macro without parameters takes no argument, an empty one included
static std::vector<std::string> split_args(struct macro_state *st, const clang::MacroInfo *mi, clang::SourceRange range) {

	std::vector<std::string>	args;
	const clang::SourceManager	&sm = *st->sm;
	clang::FileID			fid = sm.getFileID(range.getBegin());
	bool				invalid = false;
	llvm::StringRef			buffer = sm.getBufferData(fid, &invalid);

	if(invalid)
		return args;

	// Raw lexing from the macro name: the name, then (
	const char	*stop = sm.getCharacterData(range.getEnd());
	clang::Lexer	lexer(sm.getLocForStartOfFile(fid), *st->lo, buffer.begin(), sm.getCharacterData(range.getBegin()), buffer.end());
	clang::Token	tok;

	lexer.LexFromRawLexer(tok);
	lexer.LexFromRawLexer(tok);
	if(!tok.is(clang::tok::l_paren))
		return args;

	unsigned int	n_params = mi->getNumParams();
	const char	*first = NULL, *last = NULL;
	int		depth = 1;

	for(;;) {
		lexer.LexFromRawLexer(tok);
		if(tok.is(clang::tok::eof))
			break;

		const char *at = sm.getCharacterData(tok.getLocation());
		if(at > stop)
			break;

		if(tok.is(clang::tok::r_paren) && --depth == 0) {
			if(n_params > 0 || first)
				args.push_back(first ? std::string(first, last - first) : std::string());
			break;
		}

		// A top-level comma ends an argument, unless the variadic one has started
		if(tok.is(clang::tok::comma) && depth == 1 && !(mi->isVariadic() && args.size() + 1 >= n_params)) {
			args.push_back(first ? std::string(first, last - first) : std::string());
			first = last = NULL;
			continue;
		}

		if(tok.is(clang::tok::l_paren))
			depth++;
		if(first == NULL)
			first = at;
		last = at + tok.getLength();
	}

	return args;
}

////////////////////
// Every macro use written in the files the TU keeps uses for, with its definition and arguments
// Run after the TU's functions are collected (collected_files); returns the number of uses stored
extern "C" int collect_macros(struct collector *coll) {

	clang::ASTUnit			*unit = ((struct cx_tu_impl *) coll->tu)->ast_unit;
	clang::Preprocessor		&pp   = unit->getPreprocessor();
	clang::PreprocessingRecord	*rec  = pp.getPreprocessingRecord();
	const clang::SourceManager	&sm   = unit->getSourceManager();
	const clang::LangOptions	&lo   = unit->getLangOpts();
	int				count = 0;

	if(rec == NULL)
		return 0;

	struct macro_state st;
	st.coll		= coll;
	st.sm		= &sm;
	st.pp		= &pp;
	st.lo		= &lo;
	st.macro_ids	= g_hash_table_new(g_direct_hash, g_direct_equal);
	st.file_ids	= g_hash_table_new(g_direct_hash, g_direct_equal);
	st.use_files	= g_hash_table_new(g_direct_hash, g_direct_equal);
	st.seen_uses	= g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	st.main_file_id	= file_id_of(&st, sm.getLocForStartOfFile(sm.getMainFileID()));

	for(clang::PreprocessingRecord::iterator it = rec->local_begin(); it != rec->local_end(); ++it) {
		clang::MacroExpansion *me = llvm::dyn_cast_or_null<clang::MacroExpansion>(*it);
		if(me == NULL)
			continue;

		clang::SourceRange	range = me->getSourceRange();
		clang::SourceLocation	begin = range.getBegin();
		if(!begin.isFileID())
			continue;

		long file_id = file_id_of(&st, begin);
		if(file_id <= 0 || !use_file_wanted(&st, file_id))
			continue;

		unsigned int line = sm.getSpellingLineNumber(begin);
		unsigned int col  = sm.getSpellingColumnNumber(begin);
		if(!g_hash_table_add(st.seen_uses, g_strdup_printf("%ld:%u:%u", file_id, line, col)))
			continue;

		const clang::IdentifierInfo	*ii = me->getName();
		const clang::MacroInfo		*mi = definition_at(&st, ii, begin);
		if(mi == NULL)
			continue;

		std::string	name = ii->getName().str();
		long		macro_id = definition_id(&st, mi, name.c_str(), begin);
		if(macro_id == NONE)
			continue;

		// Extent: the name through the end of the last token, the closing parenthesis for a function-like use
		struct extent ext;
		ext.file_id	= file_id;
		ext.begin_line	= line;
		ext.begin_col	= col;
		ext.end_line	= line;
		ext.end_col	= col;
		ext.flags	= 0;

		clang::SourceLocation end = clang::Lexer::getLocForEndOfToken(range.getEnd(), 0, sm, lo);
		if(end.isValid() && end.isFileID()) {
			ext.end_line = sm.getSpellingLineNumber(end);
			ext.end_col  = sm.getSpellingColumnNumber(end);
		}

		std::vector<std::string>	args;
		std::vector<const char *>	arg_texts;
		if(mi->isFunctionLike())
			args = split_args(&st, mi, range);
		for(unsigned int a = 0; a < args.size(); a++)
			arg_texts.push_back(args[a].c_str());

		if(sql_insert_macro_use(coll, macro_id, &ext, arg_texts.data(), arg_texts.size()) != NONE)
			count++;
	}

	g_hash_table_destroy(st.macro_ids);
	g_hash_table_destroy(st.file_ids);
	g_hash_table_destroy(st.use_files);
	g_hash_table_destroy(st.seen_uses);

	return count;
}
