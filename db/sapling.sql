-- Sapling: source structure for analysis viewing, a subset of the Redwood schema
--
-- One database per project, every TU of compile_commands.json, written by one libclang pass per TU:
-- functions, control nodes with extents, basic blocks and CFG edges, call sites, preprocessor-skipped ranges,
-- macro definitions and uses [Claude].
-- No types, declarations or scoping. Node kinds keep Redwood's numbering.
--
-- Extents are inline: file_id, begin line/col, end line/col; lines and columns are 1-based, clang columns (bytes),
-- the end is the position just past the last character.
-- A node or block that comes from a macro expansion carries the expansion location.

-- PRAGMA foreign_keys = ON

-- KEY/VALUES
-- schema_version	(SCHEMA_VERSION in include/sapling.h, written when the database is made) [Claude]
-- clang_version
-- compile_db		(path of compile_commands.json)
-- collector_version
-- created		(date)
-- root			(resolved root directory: files under it are native, -r, default the build dir)

----------------------------------------
DROP TABLE IF EXISTS "meta";
----------------------------------------
CREATE TABLE "meta" (
        key             TEXT,
        value           TEXT
) STRICT;

----------------------------------------
DROP TABLE IF EXISTS "e_file_origin";
----------------------------------------
CREATE TABLE "e_file_origin" (
	id 	INTEGER	PRIMARY KEY,
	label	TEXT NOT NULL
) STRICT;
----------
INSERT INTO "e_file_origin" (id, label) VALUES
	(0,'none'),	-- no origin or unknown
	(1,'native'),	-- part of the project being built
	(2,'compiler'), -- from the compiler's tools directory
	(3,'system'),	-- clang's system headers
	(4,'extern');	-- anything else: /usr/include, library headers

----------------------------------------
DROP TABLE IF EXISTS "files";
----------------------------------------
CREATE TABLE "files" (
        id              INTEGER PRIMARY KEY,
        -- none,  native, compiler, system, extern
        e_origin_id	INTEGER REFERENCES e_file_origin(id),
        -- resolved path
        name            TEXT NOT NULL UNIQUE,
        -- the content hash last seen, and a count of the times it changed
        hash            BLOB,
	version		INTEGER NOT NULL DEFAULT 0
) STRICT;
-----
INSERT INTO "files" (id, e_origin_id, name) VALUES
	(0,0,'<built-in>');

----------------------------------------
DROP TABLE IF EXISTS "translation_units";
----------------------------------------
CREATE TABLE "translation_units" (
        id            		INTEGER PRIMARY KEY,
	file_id			INTEGER NOT NULL REFERENCES files(id),
	-- hash of the compile directory and arguments; a TU is stale when it changes
	args_hash		BLOB,

	UNIQUE(file_id)
) STRICT;

-- Every file a TU reads, the TU's own file included
-- version is the file's version when the TU was collected: the TU is stale when the file has changed since
----------------------------------------
DROP TABLE IF EXISTS "tu_files";
----------------------------------------
CREATE TABLE "tu_files" (
	tu_id		INTEGER NOT NULL REFERENCES translation_units(id),
	file_id		INTEGER NOT NULL REFERENCES files(id),
	version		INTEGER NOT NULL,
	PRIMARY KEY (tu_id, file_id)
) WITHOUT ROWID, STRICT;


-- PREPROCESSOR ----------------------------------------------------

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


-- STRUCTURE -------------------------------------------------------

----------------------------------------
DROP TABLE IF EXISTS "e_tree_kind";
----------------------------------------
CREATE TABLE "e_tree_kind" (
        id      INTEGER PRIMARY KEY,
        label   TEXT NOT NULL
) STRICT;
----------
-- Redwood's statement kinds and ids; expressions are only recorded as conditions and call sites
INSERT INTO "e_tree_kind" (id, label) VALUES
    -- 0x00-0x1F statements
    -- 0x00 basic
    (0x00, 'noop'),
    (0x01, 'block'),
    (0x02, 'decl'),
    (0x03, 'label'),
    (0x04, 'asm'),
    -- 0x08 selection
    (0x08, 'if'),
    (0x09, 'switch'),
    (0x0A, 'case'),
    (0x0B, 'default'),
    (0x0C, 'case_range'),
    -- 0x10 loops
    (0x10, 'while'),
    (0x11, 'do'),
    (0x12, 'for'),
    -- 0x18 jumps
    (0x18, 'break'),
    (0x19, 'continue'),
    (0x1A, 'return'),
    (0x1B, 'goto'),
    (0x1C, 'goto_ind'),
    -- Sapling only: an expression statement or condition recorded by extent, without its subtree
    (0x1F, 'expr'),
    -- 0x70 other expressions
    (0x72, 'call');

-- Nested set: id is bound_left, a subtree is the range [id, bound_right]
-- op slots, node ids:
--	if		op_a cond, op_b then, op_c else
--	for		op_a init, op_b cond, op_c incr; body by containment
--	while do switch	op_a cond; body by containment
--	case		op_a value expression
--	goto		op_a label node
-- case, default and label are contained by their parents
----------------------------------------
DROP TABLE IF EXISTS "trees";
----------------------------------------
-- A node's TU is its function's (functions.tu_id)
CREATE TABLE "trees" (
        id              INTEGER PRIMARY KEY, -- also 'bound_left'
        e_node_kind     INTEGER NOT NULL REFERENCES e_tree_kind(id),
        op_a		INTEGER,
        op_b		INTEGER,
        op_c		INTEGER,
        bound_right     INTEGER NOT NULL,
        "depth"         INTEGER NOT NULL,

	-- extent
	file_id		INTEGER NOT NULL REFERENCES files(id),
	begin_line	INTEGER NOT NULL,
	begin_col	INTEGER NOT NULL,
	end_line	INTEGER NOT NULL,
	end_col		INTEGER NOT NULL,
	-- bits:
	--	0	from_macro	extent is the macro expansion location
	flags		INTEGER NOT NULL DEFAULT 0
) STRICT;
CREATE INDEX "trees_extent" ON "trees" (file_id, begin_line);

-- SYMBOLS ---------------------------------------------------------

----------------------------------------
DROP TABLE IF EXISTS "e_symbol_kind";
----------------------------------------
CREATE TABLE "e_symbol_kind" (
	id	INTEGER PRIMARY KEY,
	label	TEXT NOT NULL
) STRICT;
----------
INSERT INTO "e_symbol_kind" (id, label) VALUES
	(0,'function'),
	(1,'variable'),
	(2,'parameter'),
	(3,'field'),
	(4,'other');

-- [Claude] where a symbol is visible, from its declaration's linkage, storage class and kind
----------------------------------------
DROP TABLE IF EXISTS "e_symbol_scope";
----------------------------------------
CREATE TABLE "e_symbol_scope" (
	id	INTEGER PRIMARY KEY,
	label	TEXT NOT NULL
) STRICT;
----------
INSERT INTO "e_symbol_scope" (id, label) VALUES
	(0,'unknown'),		-- not resolved yet, or no declaration seen
	(1,'global'),		-- external linkage
	(2,'file'),		-- internal linkage: file-scope static
	(3,'local'),		-- block scope, automatic or register
	(4,'local static'),	-- block scope, static
	(5,'parameter'),
	(6,'field');

-- Every USR named once: defined functions and every callee, including those no TU defines and the
-- variables, parameters and fields calls through a pointer go through
----------------------------------------
DROP TABLE IF EXISTS "symbols";
----------------------------------------
CREATE TABLE "symbols" (
	id		INTEGER PRIMARY KEY,
	e_symbol_kind	INTEGER NOT NULL REFERENCES e_symbol_kind(id),
	usr		TEXT NOT NULL UNIQUE,
	name		TEXT NOT NULL,
	-- [Claude] scope; a parameter's position in its function, from 1 (0 for everything else)
	e_symbol_scope	INTEGER NOT NULL DEFAULT 0 REFERENCES e_symbol_scope(id),
	param_pos	INTEGER NOT NULL DEFAULT 0
) STRICT;

-- One row per definition: a function defined in a header (static inline) is stored once, by the first TU
-- that defines it; tu_functions records every TU that defines it
----------------------------------------
DROP TABLE IF EXISTS "functions";
----------------------------------------
CREATE TABLE "functions" (
        id              INTEGER PRIMARY KEY,
	-- the TU the definition was collected from: its preprocessing (skipped ranges) is the one the tree shows
	tu_id		INTEGER NOT NULL REFERENCES translation_units(id),
	symbol_id	INTEGER NOT NULL REFERENCES symbols(id),

	-- body, the root node of the function's tree
	tree_id		INTEGER NOT NULL REFERENCES trees(id),
	entry_block_id	INTEGER REFERENCES basic_blocks(id),
	exit_block_id	INTEGER REFERENCES basic_blocks(id),

	-- extent, signature through closing brace
	file_id		INTEGER NOT NULL REFERENCES files(id),
	begin_line	INTEGER NOT NULL,
	begin_col	INTEGER NOT NULL,
	end_line	INTEGER NOT NULL,
	end_col		INTEGER NOT NULL,

	-- a USR names one definition per defining file; functions defined apart under one USR (each program's
	-- main) stay separate
	UNIQUE(symbol_id, file_id)
) STRICT;
CREATE INDEX "functions_extent" ON "functions" (file_id, begin_line);

-- Every function each TU defines, its own and the headers' it includes
----------------------------------------
DROP TABLE IF EXISTS "tu_functions";
----------------------------------------
CREATE TABLE "tu_functions" (
	tu_id		INTEGER NOT NULL REFERENCES translation_units(id),
	function_id	INTEGER NOT NULL REFERENCES functions(id),
	PRIMARY KEY (tu_id, function_id)
) WITHOUT ROWID, STRICT;
CREATE INDEX "tu_functions_function" ON "tu_functions" (function_id);


-- CONTROL FLOW GRAPHS ---------------------------------------------

----------------------------------------
DROP TABLE IF EXISTS "e_block_kind";
----------------------------------------
CREATE TABLE "e_block_kind" (
	id	INTEGER PRIMARY KEY,
	label	TEXT NOT NULL
) STRICT;
----------
INSERT INTO "e_block_kind" (id, label) VALUES
	(0, 'normal'),
	(1, 'f_entry'),
	(2, 'f_exit'),
	(3, 'eval'),		-- if or switch condition
	(4, 'loop_eval'),	-- the main condition for starting/repeating a loop
	(5, 'loop_iter'),	-- for loop iterator
	(6, 'case'),
	(7, 'default'),
	(8, 'return');

----------------------------------------
DROP TABLE IF EXISTS "basic_blocks";
----------------------------------------
CREATE TABLE "basic_blocks" (
	id			INTEGER PRIMARY KEY,
	function_id		INTEGER NOT NULL REFERENCES functions(id),
	e_block_kind		INTEGER NOT NULL REFERENCES e_block_kind(id),

	branch_depth		INTEGER NOT NULL,
	loop_depth		INTEGER NOT NULL DEFAULT 0,

	-- the block's source runs from its first node's start to its last node's end; both NULL for f_entry and
	-- f_exit; a case or default block starts at its case node; a loop head with no condition (for(;;)) has the
	-- loop node as its first node and no last one (its source is that node's first line)
	first_node_id		INTEGER REFERENCES trees(id),
	last_node_id		INTEGER REFERENCES trees(id)
) STRICT;
CREATE INDEX "basic_blocks_function" ON "basic_blocks" (function_id);

----------------------------------------
DROP TABLE IF EXISTS "cfg_edges";
----------------------------------------
CREATE TABLE "cfg_edges" (
	function_id	INTEGER NOT NULL REFERENCES functions(id),

	-- bits:
	--	0	regular		fall-through to the next block
	--	1	branch		result of a positive evaluation (the true side)
	--	2	loop		branches into a loop
	--	3	repeat		repeats the loop
	--	4	break		exits a loop or switch
	--	5	continue	repeats the loop (abnormal)
	--	6	goto
	--	7	back		back edge (per standard)
	--	8	case		switch dispatch to a case or default
	--	9	fallthrough	case into the next case
	--	10	return		to the function exit
	flags		INTEGER NOT NULL DEFAULT 0,

	origin_id	INTEGER NOT NULL REFERENCES basic_blocks(id),
	dest_id		INTEGER NOT NULL REFERENCES basic_blocks(id),

	PRIMARY KEY (origin_id, dest_id, flags)
) WITHOUT ROWID, STRICT;
CREATE INDEX "cfg_edges_function" ON "cfg_edges" (function_id);
CREATE INDEX "cfg_edges_dest" ON "cfg_edges" (dest_id);

-- Call edges, one per call site: the calling function and the symbol called; a direct call's callee is a
-- function symbol, a call through a pointer's is the variable, parameter or field it goes through, and a
-- computed call has none; the site is its tree node, whose extent is its location
----------------------------------------
DROP TABLE IF EXISTS "calls";
----------------------------------------
CREATE TABLE "calls" (
	node_id		INTEGER PRIMARY KEY REFERENCES trees(id),
	caller_id	INTEGER NOT NULL REFERENCES functions(id),
	callee_id	INTEGER REFERENCES symbols(id)
) WITHOUT ROWID, STRICT;
CREATE INDEX "calls_caller" ON "calls" (caller_id);
CREATE INDEX "calls_callee" ON "calls" (callee_id);

--- ADDED 02 Dec 2026: semantic relation graph support
----------------------------------------
DROP TABLE IF EXISTS "sym_locations"; 
----------------------------------------
-- [Claude] one row per symbol reference or declaration (occurrence), in function bodies and at file scope;
-- srg_edges join occurrences. A reference written as a macro argument sits where it is written; one in a
-- macro's body sits at the expansion site, so a symbol referenced there more than once is one occurrence
CREATE TABLE "sym_locations" (
	id		INTEGER PRIMARY KEY,
	symbol_id	INTEGER NOT NULL REFERENCES symbols(id),
	file_id		INTEGER NOT NULL REFERENCES files(id),
	line		INTEGER NOT NULL,
	col		INTEGER NOT NULL,
	-- These below might be used for a DFG
	-- block_id	INTEGER REFERENCES basic_blocks,
	-- seq_num	INTEGER

	-- [Claude] also the index for pulling a file's occurrences
	UNIQUE(file_id, line, col, symbol_id)
) STRICT;

----------------------------------------
DROP TABLE IF EXISTS "e_sem_rel_type";
----------------------------------------
CREATE TABLE "e_sem_rel_type" (
	id	INTEGER NOT NULL PRIMARY KEY,
	label	TEXT
);
------
INSERT INTO "e_sem_rel_type" (id, label) VALUES
	(0, 'copy'),
	(1, 'operation'),  -- arithmetic, bit-wise logic/shifting
	(2, 'subscript'),  -- as index, or array
	(3, 'reference'),  -- pointer alias or dereference
	(4, 'comparison'), -- relational operator
	(5, 'argument'),   -- argument/parameter association
	(6, 'return'),	   -- return by function
			   -- related as struct/member
	(7, 'member');     
--
-- Semantic relation graph. For any variable, it models
-- the all 1st order relations and association types.
--
----------------------------------------
DROP TABLE IF EXISTS "srg_edges";
----------------------------------------
-- [Claude] an edge joins two occurrences of one expression, kind from the operator where their paths in the
-- expression meet; adirectional, stored once with occ_a_id < occ_b_id. Both ends are in the same file, so a
-- file's edges are those whose occ_a_id is one of its occurrences
CREATE TABLE "srg_edges" (
	occ_a_id	INTEGER NOT NULL REFERENCES sym_locations(id),
	occ_b_id	INTEGER NOT NULL REFERENCES sym_locations(id),
	reltype_id	INTEGER NOT NULL REFERENCES e_sem_rel_type(id),
	-- [Claude] an argument edge's argument position, from 1, matching the callee's symbols.param_pos; 0 for other kinds
	arg_pos		INTEGER NOT NULL DEFAULT 0,

	CHECK (occ_a_id < occ_b_id),
	PRIMARY KEY (occ_a_id, occ_b_id, reltype_id, arg_pos)
) WITHOUT ROWID, STRICT;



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

----------------------------------------
DROP TABLE IF EXISTS "e_macro_subst";
----------------------------------------
CREATE TABLE "e_macro_subst" (
	id	INTEGER PRIMARY KEY,
	label	TEXT NOT NULL
) STRICT;
----------
INSERT INTO "e_macro_subst" (id, label) VALUES
	(0, 'none'),		-- not a parameter
	(1, 'plain'),		-- the argument, macro-expanded first
	(2, 'stringize'),	-- after #: the argument's text as written, as a string literal
	(3, 'paste');		-- beside ##: the argument's tokens as written, then pasted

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
