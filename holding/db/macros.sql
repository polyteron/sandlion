-- [Claude] 0.9.0 holding: scanbear-related tables taken out of the Redwood copy's schema (db/sandlion.sql),
-- kept for reuse: skipped ranges and macro collection (macros.cpp, preprocessor.c)

-- MACROS ----------------------------------------------------------
-- [Claude] 0.8.8
--
-- A definition is stored once: its parameters and its body token by token. A body token that is a parameter
-- carries the parameter's position and how the argument goes in (substitution site); a body token that names
-- a macro carries the definition it resolved to (macro site). A nested invocation's arguments are the body
-- tokens that follow its site, so they are part of the definition.
-- A use is an invocation written in a source file: its extent and its arguments as written. Nothing is stored
-- for the expansions inside it; expanding a use substitutes its arguments into its definition, then expands
-- the macro sites of the result the same way, recursively through the definitions.


----------
INSERT INTO "e_macro_subst" (id, label) VALUES
	(0, 'none'),		-- not a parameter
	(1, 'plain'),		-- the argument, macro-expanded first
	(2, 'stringize'),	-- after #: the argument's text as written, as a string literal
	(3, 'paste');		-- beside ##: the argument's tokens as written, then pasted

-- Ranges the preprocessor skipped in a TU (clang_getSkippedRanges), per file; kept only for the files a TU
-- stored definitions from, so a header's ranges are stored by the TU that collected its definitions
----------------------------------------
DROP TABLE IF EXISTS "skipped_ranges";
----------------------------------------
CREATE TABLE "skipped_ranges" (
	tu_id		INTEGER NOT NULL REFERENCES translation_units(id),
	file_id		INTEGER NOT NULL REFERENCES files(id),
	begin_line	INTEGER NOT NULL,
	begin_col	INTEGER NOT NULL,
	end_line	INTEGER NOT NULL,
	end_col		INTEGER NOT NULL
) STRICT;
CREATE INDEX "skipped_ranges_file" ON "skipped_ranges" (file_id, tu_id);

----------------------------------------
DROP TABLE IF EXISTS "e_macro_subst";
----------------------------------------
CREATE TABLE "e_macro_subst" (
	id	INTEGER PRIMARY KEY,
	label	TEXT NOT NULL
) STRICT;

-- Keyed by where the name sits in the #define, plus a hash of the definition, so a definition that changes
-- in place is a new row; a builtin (__COUNTER__, __LINE__, __FILE__ ...) is on <built-in> (file 0) at 0:0,
-- with no parameters or tokens; a definition from the command line (-D) is on <built-in> at its line there
----------------------------------------
DROP TABLE IF EXISTS "macros";
----------------------------------------
CREATE TABLE "macros" (
	id		INTEGER PRIMARY KEY,
	name		TEXT NOT NULL,
	file_id		INTEGER NOT NULL REFERENCES files(id),
	line		INTEGER NOT NULL,
	col		INTEGER NOT NULL,
	-- bits:
	--	0	function_like	takes arguments
	--	1	variadic	the last parameter takes the rest of the arguments (__VA_ARGS__, or GNU name...)
	--	2	builtin		supplied by the compiler, no body
	flags		INTEGER NOT NULL DEFAULT 0,
	-- SHA1 of the flags, parameter names and body tokens
	hash		BLOB NOT NULL,

	UNIQUE(file_id, line, col, name, hash)
) STRICT;

-- Parameter names in order, from 1; a variadic macro's last one is __VA_ARGS__ or its GNU name
----------------------------------------
DROP TABLE IF EXISTS "macro_params";
----------------------------------------
CREATE TABLE "macro_params" (
	macro_id	INTEGER NOT NULL REFERENCES macros(id),
	pos		INTEGER NOT NULL,
	name		TEXT NOT NULL,
	PRIMARY KEY (macro_id, pos)
) WITHOUT ROWID, STRICT;

-- The body, one row per token from 0. # and ## stay as tokens of their own: a stringize site follows its #,
-- paste operands sit either side of their ##
----------------------------------------
DROP TABLE IF EXISTS "macro_tokens";
----------------------------------------
CREATE TABLE "macro_tokens" (
	macro_id	INTEGER NOT NULL REFERENCES macros(id),
	pos		INTEGER NOT NULL,
	text		TEXT NOT NULL,
	-- bits:
	--	0	space		whitespace before the token in the definition
	flags		INTEGER NOT NULL DEFAULT 0,
	-- substitution site: the parameter's position (from 1) and kind; 0 and none for other tokens
	param_pos	INTEGER NOT NULL DEFAULT 0,
	e_subst		INTEGER NOT NULL DEFAULT 0 REFERENCES e_macro_subst(id),
	-- macro site: the definition the name resolved to where the macro was first used; NULL for other tokens.
	-- A function-like macro's name only expands when ( follows it, and a macro's own name in its body
	-- never expands
	site_id		INTEGER REFERENCES macros(id),
	PRIMARY KEY (macro_id, pos)
) WITHOUT ROWID, STRICT;
CREATE INDEX "macro_tokens_site" ON "macro_tokens" (site_id) WHERE site_id IS NOT NULL;

-- Invocations written in a source file: the extent runs from the macro name through the closing parenthesis
-- of its arguments. Kept, like skipped_ranges, for the TU's own file and the files it stored definitions from,
-- once per file. An invocation inside another one's arguments is a use of its own
----------------------------------------
DROP TABLE IF EXISTS "macro_uses";
----------------------------------------
CREATE TABLE "macro_uses" (
	id		INTEGER PRIMARY KEY,
	tu_id		INTEGER NOT NULL REFERENCES translation_units(id),
	macro_id	INTEGER NOT NULL REFERENCES macros(id),

	-- extent
	file_id		INTEGER NOT NULL REFERENCES files(id),
	begin_line	INTEGER NOT NULL,
	begin_col	INTEGER NOT NULL,
	end_line	INTEGER NOT NULL,
	end_col		INTEGER NOT NULL
) STRICT;
CREATE INDEX "macro_uses_extent" ON "macro_uses" (file_id, begin_line);
CREATE INDEX "macro_uses_macro" ON "macro_uses" (macro_id);

-- A use's arguments as written, from 1; a variadic macro's last argument holds the rest, commas included;
-- a variadic argument left out has no row
----------------------------------------
DROP TABLE IF EXISTS "macro_args";
----------------------------------------
CREATE TABLE "macro_args" (
	use_id		INTEGER NOT NULL REFERENCES macro_uses(id),
	pos		INTEGER NOT NULL,
	text		TEXT NOT NULL,
	PRIMARY KEY (use_id, pos)
) WITHOUT ROWID, STRICT;

