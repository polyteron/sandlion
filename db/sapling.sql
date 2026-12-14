-- Sapling: source structure for analysis viewing, a subset of the Redwood schema
--
-- One database per project, every TU of compile_commands.json, or [Claude] with -s/-g one per translation group
-- (TG): the TUs of that TG's objects. Written by one libclang pass per TU:
-- functions, control nodes with extents, basic blocks and CFG edges, call sites, preprocessor-skipped ranges,
-- macro definitions and uses [Claude], types [Claude], [Claude] 0.9.0 scopes and functions as Redwood has them.
-- Node kinds keep Redwood's numbering.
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
-- translation_group	[Claude] the TG the database holds (-g), its output relative to the build base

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
	-- [Claude] 0.9.0 the database's TG; NULL without -s/-g
	translation_group_id	INTEGER REFERENCES translation_groups(id),
	-- [Claude] 0.9.0 step 8 an archive member: the archive (the TG's L line, its translation_groups row) it came
	-- from; an archive dissolves into the TG that links it, as ld copies its members. NULL: the TG's own object
	archive_id		INTEGER REFERENCES translation_groups(id),
	-- hash of the compile directory and arguments; a TU is stale when it changes
	args_hash		BLOB,

	UNIQUE(file_id)
) STRICT;

-- [Claude] 0.9.0 TRANSLATION GROUPS ------------------------------
-- From the TG list tools/barebear_tgs.pl makes of a barebear spec. Rows: the database's own TG (meta
-- translation_group), and every TG it links, by identity only: a TG of the build by v_filepath (and so_name),
-- a library from outside the build by cc_name until its own build is collected.
-- Redwood's table; v_filepath holds the build output relative to the build base until install locations are known
----------------------------------------
DROP TABLE IF EXISTS "translation_groups";
----------------------------------------
CREATE TABLE "translation_groups" (
	id		INTEGER PRIMARY KEY,
	-- static,shared (library)
	-- dynamic (executable)
	e_tg_type	TEXT,
	-- link name or short name for libraries, eg -lz libz
	cc_name		TEXT,
	-- identifying name for library
	so_name		TEXT,
	-- location, as if it were installed
	v_filepath	TEXT
) STRICT;

-- Static archives a TG links, in link order (ld scans archives in command line order); nothing of them is
-- named in the output ELF
----------------------------------------
DROP TABLE IF EXISTS "tg_static";
----------------------------------------
CREATE TABLE "tg_static" (
	tg_id		INTEGER NOT NULL REFERENCES translation_groups(id),
	seq		INTEGER NOT NULL,
	archive_id	INTEGER NOT NULL REFERENCES translation_groups(id),
	-- placed between -Wl,--whole-archive and -Wl,--no-whole-archive
	whole_archive	INTEGER NOT NULL DEFAULT 0,
	PRIMARY KEY (tg_id, seq)
) WITHOUT ROWID, STRICT;

-- DT_NEEDED: shared libraries a TG needs, in link order (the loader searches them in this order)
----------------------------------------
DROP TABLE IF EXISTS "tg_needed";
----------------------------------------
CREATE TABLE "tg_needed" (
	tg_id		INTEGER NOT NULL REFERENCES translation_groups(id),
	seq		INTEGER NOT NULL,
	needed_id	INTEGER NOT NULL REFERENCES translation_groups(id),
	PRIMARY KEY (tg_id, seq)
) WITHOUT ROWID, STRICT;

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
-- [Claude] 0.9.0 step 6.2 and Redwood's expression kinds: expressions are full trees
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

    -- 0x20 literals
    (0x20, 'int_lit'),
    (0x21, 'float_lit'),
    (0x22, 'char_lit'),
    (0x23, 'str_lit'),
    -- 0x28 references
    (0x28, 'var_ref'),
    (0x29, 'param_ref'),
    (0x2A, 'func_ref'),
    (0x2B, 'const_ref'),

    -- 0x30 assignment and init
    (0x30, 'copy'),
    (0x31, 'init'),
    (0x32, 'construct'),
    (0x33, 'designator'),
    -- 0x38 type operand in a slot
    (0x38, 'cast'),
    (0x39, 'sizeof_type'),
    (0x3A, 'alignof'),
    (0x3B, 'offsetof'),
    (0x3C, 'va_arg'),
    (0x3D, 'compound_literal'),

    -- 0x40 binary operations
    (0x40, 'add'),
    (0x41, 'sub'),
    (0x42, 'mult'),
    (0x43, 'div'),
    (0x44, 'mod'),
    (0x45, 'lshift'),
    (0x46, 'rshift'),
    (0x47, 'bit_and'),
    (0x48, 'bit_or'),
    (0x49, 'bit_xor'),
    -- 0x50 compound assignment (binary | 0x10)
    (0x50, 'copy_add'),
    (0x51, 'copy_sub'),
    (0x52, 'copy_mult'),
    (0x53, 'copy_div'),
    (0x54, 'copy_mod'),
    (0x55, 'copy_lshift'),
    (0x56, 'copy_rshift'),
    (0x57, 'copy_bit_and'),
    (0x58, 'copy_bit_or'),
    (0x59, 'copy_bit_xor'),

    -- 0x60 access
    (0x60, 'addrof'),
    (0x61, 'deref'),
    (0x62, 'subscript'),
    (0x63, 'member'),
    (0x64, 'member_ptr'),
    (0x65, 'diff_ptr'),
    -- 0x68 comparison (negation = id ^ 1)
    (0x68, 'eq'),
    (0x69, 'ne'),
    (0x6A, 'lt'),
    (0x6B, 'ge'),
    (0x6C, 'gt'),
    (0x6D, 'le'),
    -- 0x70 other expressions
    (0x70, 'cond'),
    (0x71, 'comma'),
    (0x72, 'call'),
    (0x73, 'paren'),
    (0x74, 'sizeof_expr'),
    -- 0x78 logical
    (0x78, 'log_and'),
    (0x79, 'log_or'),
    (0x7A, 'log_not'),
    -- 0x7C unary
    (0x7C, 'neg'),
    (0x7D, 'pos'),
    (0x7E, 'bit_not'),

    -- 0x80 inc/dec (bit 0 = dec, bit 1 = pre, bit 2 = pointer)
    (0x80, 'inc'),
    (0x81, 'dec'),
    (0x82, 'inc_pre'),
    (0x83, 'dec_pre'),
    (0x84, 'inc_ptr'),
    (0x85, 'dec_ptr'),
    (0x86, 'inc_ptr_pre'),
    (0x87, 'dec_ptr_pre'),
    -- 0x88 complex
    (0x88, 'cplx_real'),
    (0x89, 'cplx_imag'),
    (0x8A, 'conjugate'),
    -- 0x90 rare and GNU expressions
    (0x90, 'generic'),
    (0x91, 'stmt_expr'),
    (0x92, 'label_addr'),

    -- 0xC0 pointer binary (binary | 0x80)
    (0xC0, 'add_ptr'),
    (0xC1, 'sub_ptr'),
    -- 0xD0 pointer compound assignment (binary | 0x80 | 0x10)
    (0xD0, 'copy_add_ptr'),
    (0xD1, 'copy_sub_ptr');

-- Nested set: id is bound_left, a subtree is the range [id, bound_right]
-- op slots, node ids:
--	if		op_a cond, op_b then, op_c else
--	for		op_a init, op_b cond, op_c incr; body by containment
--	while do switch	op_a cond; body by containment
--	case		op_a value expression
--	goto		op_a label node
--	goto_ind return	op_a expression ([Claude] 0.9.0 step 6.2)
-- case, default and label are contained by their parents
-- [Claude] 0.9.0 step 6.2 expressions: op slots in GCC's operand order (TREE_OPERAND 0, 1, 2), a child node's id,
-- or for a leaf the row it stands for (the node kind says which table):
--	binary ops, copy, compound assignment, comparisons, logical, comma	op_a left, op_b right
--	unary ops, inc/dec, addrof, deref, paren, sizeof_expr, cplx_*		op_a operand
--	subscript		op_a array or pointer, op_b index
--	member member_ptr	op_a object or pointer, op_b records row, op_c the field's field_idx
--	cond			op_a condition, op_b then, op_c else
--	call			op_a callee; arguments by containment, in order
--	cast			op_a operand, op_b derived_types row (target type)
--	sizeof_type alignof	op_a derived_types row (operand type) when the operand is a lone type name; libclang
--				gives no operand type, so NULL for a builtin or derived one (sizeof(int), sizeof(struct s *))
--	va_arg			op_a the va_list expression, op_b derived_types row
--	compound_literal	op_a its construct
--	construct		elements by containment, in order (designators are not recorded)
--	stmt_expr		its block by containment
--	label_addr		op_a label node
--	int_lit char_lit	op_a numeric_literals row; float_lit the same, the double's bits as the integer
--	str_lit			op_a string_literals row (raw_literals when libclang cannot evaluate it: its spelling)
--	var_ref func_ref	op_a the variables or functions row: the TU's own, a header static variable, a header
--				function, a local; a stub for what the TU only declares. In an entity-space tree an
--				external one is always its stub (the body is every TU's); static link moves it
--				([Claude] 0.9.0 step 7: op_a the definition, op_b the stub it went through, so the
--				link can be undone; NULL op_b: not linked)
--	param_ref		op_a func_id * 128 + param_idx
--	const_ref		op_a enum_constants row
-- dtype_id: an operator's computed type; a reference's type after implicit conversions (the variable keeps its
-- declared type). A declaration's initializer is its decl node's child, variables.initializer_id points at it.
-- An expression libclang does not expose is a noop holding its operands
----------------------------------------
DROP TABLE IF EXISTS "trees";
----------------------------------------
-- A node's TU is its function's (functions.tu_id)
CREATE TABLE "trees" (
        id              INTEGER PRIMARY KEY, -- also 'bound_left'
        e_node_kind     INTEGER NOT NULL REFERENCES e_tree_kind(id),
        dtype_id        INTEGER REFERENCES derived_types(id),	-- [Claude] 0.9.0 step 6.2 Redwood's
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

-- [Claude] 0.9.0 step 6.2 Redwood's literal tables. Departure: UNIQUE(value), one row per distinct value
----------------------------------------
DROP TABLE IF EXISTS "numeric_literals";
----------------------------------------
CREATE TABLE "numeric_literals" (
	id	INTEGER PRIMARY KEY,
	value	INTEGER NOT NULL UNIQUE
) STRICT;

----------------------------------------
DROP TABLE IF EXISTS "string_literals";
----------------------------------------
CREATE TABLE "string_literals" (
	id	INTEGER PRIMARY KEY,
	value	TEXT NOT NULL UNIQUE
) STRICT;

----------------------------------------
DROP TABLE IF EXISTS "raw_literals";
----------------------------------------
CREATE TABLE "raw_literals" (
	id	INTEGER PRIMARY KEY,
	value	BLOB NOT NULL UNIQUE
) STRICT;

-- TYPES [Claude] 0.9.0 --------------------------------------------
--
-- Redwood's type tables. A TU stores the types of what it defines or references, and everything beneath
-- them. Types have no scope and are never cleaned up.
-- A record, typedef or enum is keyed by a SHA1 of its content ([Claude] 0.9.0 step 6.2: no longer by its
-- location too: glibc writes the same typedef in several headers, pid_t in sys/types.h, sched.h, fcntl.h,
-- time.h, each guarded, and the location split one type into four rows, and every body using it into four; as
-- C, BTF dedup and Redwood's lexical shape have it, name and content are the type; file_id, line and col are where
-- the storing TU saw it), so the same location compiled differently (macros, flags) is a separate row. The
-- content hash covers the name,
-- and for a record each field's name, offsets, bit width and type. A record, typedef or enum it refers to
-- contributes its kind and name, never its location; held by value it also contributes its content hash. Under
-- a pointer, in a function's return or parameters, or as a typedef's target it contributes only kind and name,
-- so a TU that sees it incomplete stores the same row as one that sees it complete. tu_types records which
-- rows each TU saw.
-- Incomplete and partial records (records.flags) are never upgraded; record_completions relates them to
-- complete records.
-- Chains and lists are blobs of uint32 ids, host byte order.

----------------------------------------
DROP TABLE IF EXISTS "root_types";
----------------------------------------
CREATE TABLE "root_types" (
	id		INTEGER PRIMARY KEY,
	specifier	TEXT,
	-- none integer real typedef record enum function prototype va_args pointer array
	class	 	TEXT,
	-- 1) unsigned 2) complex
	variation	INTEGER,
	has_definition  INTEGER,
	num_bytes	INTEGER
) STRICT;
----------
INSERT INTO "root_types" (id, specifier, class, variation, has_definition, num_bytes) VALUES
	(1,  'void',			'none',		0, 0, 0),
	(2,  '_Bool',			'integer',	0, 0, 1),
	(4,  'char',			'integer',	0, 0, 1),
	(5,  'signed char',		'integer',	0, 0, 1),
	(6,  'short int',		'integer',	0, 0, 2),
	(7,  'int',			'integer',	0, 0, 4),
	(8,  'long int',		'integer',	0, 0, 8),
	(9,  'long long',		'integer',	0, 0, 8),
	(10, '__int128',		'integer',	0, 0, 16),
	(11, 'unsigned char',		'integer',	1, 0, 1),
	(12, 'unsigned short int',	'integer',	1, 0, 2),
	(13, 'unsigned int',		'integer',	1, 0, 4),
	(14, 'unsigned long int',	'integer',	1, 0, 8),
	(15, 'unsigned long long',	'integer',	1, 0, 8),
	(16, 'float',			'real',		0, 0, 4),
	(17, 'double',			'real',		0, 0, 8),
	(18, 'long double',		'real',		0, 0, 16),
	(19, 'complex float',		'real',		2, 0, 8),
	(20, 'complex double',		'real',		2, 0, 16),
	(21, 'complex long double',	'real',		2, 0, 32),
	(22, 'typedef',			'typedef',	0, 1, NULL),
	(23, 'struct',			'record',	0, 1, NULL),
	(24, 'union',			'record',	0, 1, NULL),
	(25, 'enum',			'enum',		0, 1, NULL),
	-- a function type; its definition is a prototypes row, a pointer to a function adds [ptr] to the chain
	(26, '()',			'function',	0, 1, NULL),
	-- unused: a callback is root 26 with [ptr]
	(27, '*()',			'prototype',	0, 1, NULL),
	(28, 'va_list',			'va_args',	0, 0, NULL),
	(29, '*',			'pointer',	0, 0, 8),
	(30, '[]',			'array',	0, 0, NULL),
	-- [Claude] builtins clang has that Redwood's list lacks
	(31, 'unsigned __int128',	'integer',	1, 0, 16),
	(32, '_Float16',		'real',		0, 0, 2),
	(33, '__float128',		'real',		0, 0, 16),
	(34, '__bf16',			'real',		0, 0, 2);

-- One link of a type chain
----------------------------------------
DROP TABLE IF EXISTS "type_derivatives";
----------------------------------------
CREATE TABLE "type_derivatives" (
	id		INTEGER PRIMARY KEY,
	-- bits:
	--	0	is_ptr
	--	1	const
	--	2	volatile
	--	3	restrict --+ These two are mutually exclusive
	--	4	atomic	 --|
	--	5	is_VLA
	--	6	is_vector	[Claude] __attribute__((vector_size)); size_array is the element count
	qualifier_flags	INTEGER NOT NULL,
	-- array dimension, 0 for a pointer, an incomplete array or a VLA
	size_array	INTEGER NOT NULL DEFAULT 0,

	UNIQUE(qualifier_flags, size_array)
) STRICT;

-- A type: root, the root's qualifiers, the definition it names, and the chain of derivatives over it.
-- type_chain is outermost first: dereferencing or subscripting leaves the chain from the next index on;
--	const char *const *p	root char, qualifier const, chain [ptr] [ptr const]
--	int a[3][4]		root int, chain [array 3] [array 4]
-- An empty chain is an empty blob.
----------------------------------------
DROP TABLE IF EXISTS "derived_types";
----------------------------------------
CREATE TABLE "derived_types" (
	id			INTEGER PRIMARY KEY,
	qualifier_flags		INTEGER NOT NULL DEFAULT 0,
	root_type_id		INTEGER NOT NULL REFERENCES root_types(id),
	-- records, typedefs or enumerations id by root, prototypes id for root 26; 0 for none
	p_definition_id		INTEGER NOT NULL DEFAULT 0,
	-- type_derivatives ids
	type_chain		BLOB NOT NULL,
	-- the fully resolved type (no typedefs); its own id when it has none
	resolved_dtype_id	INTEGER,

	UNIQUE(root_type_id, p_definition_id, qualifier_flags, type_chain)
) STRICT;

-- A function type: dtype_list holds the return type, then the parameters' types
----------------------------------------
DROP TABLE IF EXISTS "prototypes";
----------------------------------------
CREATE TABLE "prototypes" (
	id		INTEGER PRIMARY KEY,
	dtype_list	BLOB NOT NULL,
	is_variadic	INTEGER NOT NULL DEFAULT 0,

	UNIQUE(dtype_list, is_variadic)
) STRICT;

-- The parameters of dtype_list, from 0
----------------------------------------
DROP TABLE IF EXISTS "proto_params";
----------------------------------------
CREATE TABLE "proto_params" (
	proto_id	INTEGER NOT NULL REFERENCES prototypes(id),
	param_idx	INTEGER NOT NULL CHECK (param_idx BETWEEN 0 AND 127),
	dtype_id	INTEGER NOT NULL REFERENCES derived_types(id),
	PRIMARY KEY (proto_id, param_idx)
) WITHOUT ROWID, STRICT;

-- typedef_chain: the typedef layers the type goes through, outermost first, ending before the first type
-- without a typedef root (empty when the typedef names such a type directly); that type is canonical_dtype_id.
--	typedef bufp_t xbuf;	(typedef buf_t *bufp_t; typedef struct buf buf_t;)
--	xbuf: typedef_chain [bufp_t] [buf_t *], canonical_dtype_id struct buf *
----------------------------------------
DROP TABLE IF EXISTS "typedefs";
----------------------------------------
CREATE TABLE "typedefs" (
	id			INTEGER PRIMARY KEY,
	name			TEXT NOT NULL,
	file_id			INTEGER NOT NULL REFERENCES files(id),
	line			INTEGER NOT NULL,
	col			INTEGER NOT NULL,
	hash			BLOB NOT NULL,
	-- derived_types ids
	typedef_chain		BLOB NOT NULL,
	canonical_dtype_id	INTEGER NOT NULL REFERENCES derived_types(id),

	UNIQUE(hash)		-- [Claude] 0.9.0 step 6.2 was UNIQUE(file_id, line, col, hash)
) STRICT;

-- A record without a definition in the TU has no fields and a NULL sizeof
----------------------------------------
DROP TABLE IF EXISTS "records";
----------------------------------------
CREATE TABLE "records" (
	id		INTEGER PRIMARY KEY,
	-- empty when anonymous
	tag		TEXT NOT NULL,
	file_id		INTEGER NOT NULL REFERENCES files(id),
	line		INTEGER NOT NULL,
	col		INTEGER NOT NULL,
	hash		BLOB NOT NULL,
	-- bits:
	--	0	is_union
	--	1	is_anonymous	no tag
	--	2	is_typedef	anonymous, named by a typedef (typedef struct { ... } name;)
	--	3	is_cyclic	refers back to itself, directly or through other types
	--	4	is_incomplete	no definition in the TU that stored it (no fields, sizeof NULL)
	--	5	is_partial	defined, but a field reaches an incomplete record (through pointers, arrays,
	--				typedefs or function types, without passing a complete record)
	flags		INTEGER NOT NULL DEFAULT 0,
	sizeof		INTEGER,

	UNIQUE(hash)		-- [Claude] 0.9.0 step 6.2 was UNIQUE(file_id, line, col, hash)
) STRICT;

-- The records, typedefs and enums each TU saw. Types are keyed by content, not by where they are written, so
-- equivalent types written in several places (glibc's pid_t in sys/types.h, unistd.h, ...) share a hash, and a
-- shared row (struct ucred) refers to the one its storing TU saw. A TU that did not see that row used the row
-- of the same name and hash it did see, listed here.
----------------------------------------
DROP TABLE IF EXISTS "tu_types";
----------------------------------------
CREATE TABLE "tu_types" (
	tu_id		INTEGER NOT NULL REFERENCES translation_units(id),
	-- root_types id: 22 typedef, 23 struct, 24 union, 25 enum
	kind		INTEGER NOT NULL,
	-- typedefs, records or enumerations id by kind
	type_id		INTEGER NOT NULL,
	PRIMARY KEY (tu_id, kind, type_id)
) WITHOUT ROWID, STRICT;

-- [Claude] 0.9.0 A type's identity across databases: a 64-bit signature (as DWARF's type signatures), the first 8
-- bytes of a SHA1, big-endian, as a signed integer. Ids stay local to a database; a type in two databases is the
-- same type when the signatures match (confirmed against the content on a match). What is hashed, strings with
-- their NUL, numbers as decimal strings:
--	typedef, record, enum	"N", kind, its content hash ([Claude] 0.9.0 step 6.2: no location, as the row)
--	prototype		"P", is_variadic, the signature of each type of dtype_list in order
--	derived type		"D", root_type_id, qualifier_flags, the signature of p_definition_id (0 for none), then
--				per chain link its qualifier_flags and size_array
-- Types that share name and content are one type (C has no one-definition rule; differing content gives a
-- differing hash).
----------------------------------------
DROP TABLE IF EXISTS "type_signatures";
----------------------------------------
CREATE TABLE "type_signatures" (
	-- the table type_id is in, by root_types id: 22 typedefs, 23 struct and 24 union (records),
	-- 25 enumerations, 26 prototypes; 0 derived_types
	kind		INTEGER NOT NULL,
	type_id		INTEGER NOT NULL,
	signature	INTEGER NOT NULL,
	PRIMARY KEY (kind, type_id)
) WITHOUT ROWID, STRICT;
CREATE INDEX "type_signatures_signature" ON "type_signatures" (signature);

-- An incomplete or partial record and a complete record taken to be the same type. Filled by a later pass
-- that sees across TUs (by tag and association); the complete side may be synthesized from partial ones
----------------------------------------
DROP TABLE IF EXISTS "record_completions";
----------------------------------------
CREATE TABLE "record_completions" (
	partial_id	INTEGER NOT NULL REFERENCES records(id),
	complete_id	INTEGER NOT NULL REFERENCES records(id),
	PRIMARY KEY (partial_id, complete_id)
) WITHOUT ROWID, STRICT;

----------------------------------------
DROP TABLE IF EXISTS "fields";
----------------------------------------
CREATE TABLE "fields" (
	record_id	INTEGER NOT NULL REFERENCES records(id),
	-- from 0, in declaration order
	field_idx	INTEGER NOT NULL,
	-- empty for an anonymous struct or union member
	identifier	TEXT NOT NULL,
	-- record flags bits:
	--	1	is_anonymous	an anonymous struct or union member
	--	3	is_cyclic	its type leads back to the record
	flags		INTEGER NOT NULL DEFAULT 0,
	byte_offset	INTEGER,
	bit_offset	INTEGER,
	-- NULL when not a bit-field
	bit_width	INTEGER,
	dtype_id	INTEGER NOT NULL REFERENCES derived_types(id),

	UNIQUE(record_id, field_idx)
) STRICT;

----------------------------------------
DROP TABLE IF EXISTS "enumerations";
----------------------------------------
CREATE TABLE "enumerations" (
	id		INTEGER PRIMARY KEY,
	-- empty when anonymous
	tag		TEXT NOT NULL,
	file_id		INTEGER NOT NULL REFERENCES files(id),
	line		INTEGER NOT NULL,
	col		INTEGER NOT NULL,
	hash		BLOB NOT NULL,
	-- only integer types
	base_type_id	INTEGER NOT NULL REFERENCES root_types(id),

	UNIQUE(hash)		-- [Claude] 0.9.0 step 6.2 was UNIQUE(file_id, line, col, hash)
) STRICT;

----------------------------------------
DROP TABLE IF EXISTS "enum_constants";
----------------------------------------
CREATE TABLE "enum_constants" (
	id		INTEGER NOT NULL PRIMARY KEY,
	enum_id		INTEGER NOT NULL REFERENCES enumerations(id),
	identifier	TEXT NOT NULL,
	value		INTEGER NOT NULL,

	UNIQUE(enum_id, identifier)
) STRICT;

-- [Claude] 0.9.0 ENTITIES ------------------------------------------
-- Redwood's scopes, functions and func_params. Scope and entity space are kept apart (worklog_0.9.0.MD):
-- scope is C's and the linker's namespaces; entity space holds what is stored once whatever number of TUs use
-- it, and has no scope. A function defined in the TU's own source file is a row in the TU's scope; one defined
-- in a header is entity space (scope_id NULL, tu_id NULL), stored once, and kept only when some kept function
-- references it.

----------------------------------------
DROP TABLE IF EXISTS "scope_types";
----------------------------------------
CREATE TABLE "scope_types" (
	id	INTEGER PRIMARY KEY,
	label	TEXT NOT NULL
) STRICT;
----------
INSERT INTO "scope_types" (id, label) VALUES
	(1, 'dynamic'),	-- EXTERN/Default
	(2, 'module'),	-- HIDDEN
	(3, 'tu'),	-- STATIC
	(4, 'function'),-- scoped to a function
	-- scoped in some statement
	(5, 'block');

----------------------------------------
DROP TABLE IF EXISTS "scopes";
----------------------------------------
CREATE TABLE "scopes" (
	id		INTEGER PRIMARY KEY,
	parent_id	INTEGER REFERENCES scopes(id),
	-- dynamic, module, tu, function block
	e_scope_type	INTEGER NOT NULL,
	-- id of tu, file, func, or block
	-- [Claude] module: the database's translation_groups id (NULL without -s/-g); tu: translation_units id
	bind_id		INTEGER,

	UNIQUE(parent_id, e_scope_type, bind_id)
) STRICT;

----------------------------------------
DROP TABLE IF EXISTS "functions";
----------------------------------------
CREATE TABLE "functions" (
        id              INTEGER PRIMARY KEY,
	-- [Claude] the TU that collected a definition in its own source file; NULL in entity space
	tu_id		INTEGER REFERENCES translation_units(id),

	prototype_id    INTEGER	REFERENCES prototypes(id),
	-- requires constraing check on mangement layer
	-- [Claude] NULL until declarations are collected (0.9.0 stage 2)
	declaration_id	INTEGER REFERENCES declarations(id),
	-- [Claude] external linkage only: the defined symbol (TU scope), or for a stub the undefined one (module scope)
	symbol_id	INTEGER REFERENCES symbols(id),

        name            TEXT,
	-- [Claude] NULL in entity space (a definition from a header, a stub)
	scope_id	INTEGER REFERENCES scopes(id),

	-- [Claude] bits: 0 inline, 1 variadic (Redwood's TODO: roll is_inlined into flags)
	-- [Claude] 0.9.0 step 6.3 bit 2 builtin: a compiler builtin (__builtin_expect), as GCC has it a function
	-- declaration of a builtin class; entity space, one per name and prototype, no tree, no symbol, no declaration
	flags		INTEGER NOT NULL DEFAULT 0,

	-- tree structure, this is our function body
	-- [Claude] NULL for a stub: a function with no authority and no body (an extern the TU references but does not
	-- define), entity space, one per (declaration, symbol)
	tree_id		INTEGER	REFERENCES trees(id),

	UNIQUE(scope_id, name)
) STRICT;
CREATE INDEX "functions_tu" ON "functions" (tu_id);

----------------------------------------
DROP TABLE IF EXISTS "func_params";
----------------------------------------
CREATE TABLE "func_params" (
	func_id		INTEGER NOT NULL REFERENCES functions(id),
	param_idx	INTEGER NOT NULL CHECK (param_idx BETWEEN 0 AND 127),
        dtype_id        INTEGER NOT NULL REFERENCES derived_types(id),
        identifier      TEXT, -- Not all params have identifiers
	PRIMARY KEY (func_id, param_idx)
) WITHOUT ROWID, STRICT;

-- [Claude] 0.9.0 stage 2: Redwood's source_locations, declarations and variables
----------------------------------------
DROP TABLE IF EXISTS "source_locations";
----------------------------------------
CREATE TABLE "source_locations" (
	id		INTEGER PRIMARY KEY,
        file_id         INTEGER NOT NULL REFERENCES files(id),
        line            INTEGER,
        col             INTEGER,
	-- for areas obscured behind preprocessing (macros)
	-- [Claude] NULL for now: locations are expansion locations
	sub_location_id	INTEGER,

	UNIQUE(file_id,line,col)
) STRICT;
----------
INSERT INTO "source_locations" (id,file_id,line,col) VALUES
	(0,0,0,0);

----------------------------------------
DROP TABLE IF EXISTS "declaration_kinds";
----------------------------------------
CREATE TABLE "declaration_kinds" (
	id	INTEGER PRIMARY KEY,
	label	TEXT NOT NULL
) STRICT;
----------
INSERT INTO "declaration_kinds" (id, label) VALUES
	(1, 'typedef'),
	(2, 'record'),
	(3, 'field'),
	(4, 'enum'),
	(5, 'constant'),
	(6, 'function'),
	(7, 'param'),
	(8, 'variable'),
	(9, 'label');

-- [Claude] Only referenced or defined declarations are kept. scope_id: the scope the declared entity is in (tu,
-- function, block), NULL in entity space (a header's function, a header static variable's shared declaration,
-- a stub's).
-- definition_id by kind: functions id, variables id, func_id * 128 + param_idx for a parameter; NULL for a header
-- static variable, whose storage is one variables row per TU (each pointing back with declaration_id)
----------------------------------------
DROP TABLE IF EXISTS "declarations";
----------------------------------------
CREATE TABLE "declarations" (
        id              INTEGER PRIMARY KEY,
	-- ^^^
        e_decl_kind     INTEGER NOT NULL REFERENCES declaration_kinds(id),
	-- TODO: For function params- composite key is function_id * 128 + param_idx
        definition_id   INTEGER,
	-- TU, function, or block
	scope_id	INTEGER,
        src_loc_id      INTEGER NOT NULL REFERENCES source_locations(id),
	src_range_end	INTEGER REFERENCES source_locations(id)
) STRICT;
CREATE INDEX "declarations_loc" ON "declarations" (src_loc_id);
CREATE INDEX "declarations_scope" ON "declarations" (scope_id);

----------------------------------------
DROP TABLE IF EXISTS "e_store_class";
----------------------------------------
CREATE TABLE "e_store_class" (
	id	INTEGER PRIMARY KEY,
	label	TEXT
) STRICT;
----------
INSERT INTO "e_store_class" (id,label) VALUES
	(0,'none'), -- auto if in function scope
	(1,'register'),
	(2,'static'),
	(3,'extern'),
	(4,'thread'),
	(6,'thread static'),
	(7,'thread extern');

-- Constraint for valid field: !5 && <= 7;
-- [Claude] bind_id: the tree node of the block that bounds an automatic variable's lifetime (GCC's BIND_EXPR);
-- 0 when it is not bound to a block (static storage, extern, thread-local), e_store_class gives the space.
-- A header static variable: one row per TU that references it, in the TU's scope (each TU has its own object)
----------------------------------------
DROP TABLE IF EXISTS "variables";
----------------------------------------
CREATE TABLE "variables" (
        id              INTEGER PRIMARY KEY,
	-- declaration_id points back to the defining declartions
	-- requires constraing check on mangement layer
	declaration_id	INTEGER NOT NULL REFERENCES declarations(id), 
	symbol_id	INTEGER REFERENCES symbols(id),

        dtype_id        INTEGER NOT NULL REFERENCES derived_types(id),

	-- [Claude] NULL for a stub (an extern variable the TU references but does not define: e_store_class extern,
	-- bind_id 0), entity space, one per (declaration, symbol); departure: Redwood has NOT NULL
	scope_id	INTEGER,
        identifier      TEXT    NOT NULL,

	initializer_id	INTEGER, -- Points to branch in trees.
	
	-- Where the variable storage is managed
	bind_id		INTEGER, 
	e_store_class	INTEGER NOT NULL
		 CHECK (e_store_class BETWEEN 0 AND 7 AND e_store_class != 5),

	UNIQUE(scope_id, identifier)
) STRICT;
CREATE INDEX "variables_declaration" ON "variables" (declaration_id);

-- [Claude] 0.9.0 stage 3: Redwood's symbols. External linkage only (no rows for statics); name is the link name
-- (an asm label applies). A symbol the TU defines is in its TU scope (an object file's .symtab), p_entity_id the
-- functions or variables row (by e_type_id: FUNC functions, OBJECT and TLS variables). One the TU references
-- but does not define is in module scope, shared by the TG's TUs, p_entity_id NULL until static link binds it.
-- e_bind_id GLOBAL until weak attributes are read.

-- elf.h: ST_TYPE  - STT_xxx
----------------------------------------
DROP TABLE IF EXISTS "e_sym_type";
----------------------------------------
CREATE TABLE "e_sym_type" (
	id	INTEGER PRIMARY KEY,
	label	TEXT NOT NULL UNIQUE
) STRICT;
----------
INSERT INTO "e_sym_type" (id,label)
	VALUES
	(0, 'NOTYPE'),
	(1, 'OBJECT'),
	(2, 'FUNC'),
	(3, 'SECTION'),
	(4, 'FILE'),
	(5, 'COMMON'),
	(6, 'TLS'),
	(10,'GNU_IFUNC');


-- elf.h: ST_BIND  - STB_xxx
----------------------------------------
DROP TABLE IF EXISTS "e_sym_binding";
----------------------------------------
CREATE TABLE "e_sym_binding" (
	id	INTEGER PRIMARY KEY,
	label	TEXT NOT NULL UNIQUE
) STRICT;
----------
INSERT INTO "e_sym_binding" (id,label)
	VALUES
	(0,  'LOCAL'),
	(1,  'GLOBAL'),
	(2,  'WEAK'),
	(10, 'GNU_UNIQUE');


-- elf.h: st_other(bits 0-2) - STV_xxx
----------------------------------------
DROP TABLE IF EXISTS "e_sym_visibility";
----------------------------------------
CREATE TABLE "e_sym_visibility" (
	id	INTEGER PRIMARY KEY,
	label	TEXT NOT NULL UNIQUE
) STRICT;
----------
INSERT INTO "e_sym_visibility" (id,label)
	VALUES
	(0, 'DEFAULT'),
	(1, 'INTERNAL'),
	(2, 'HIDDEN'),
	(3, 'PROTECTED');

----------------------------------------
DROP TABLE IF EXISTS "symbols";
----------------------------------------
CREATE TABLE "symbols" (
	id		INTEGER PRIMARY KEY,
        name            TEXT,
        version 	TEXT NOT NULL DEFAULT '',
	scope_id	INTEGER NOT NULL,
	p_entity_id	INTEGER,

	
        -- ENUM: NOTYPE OBJECT FUNC SECTION FILE COMMON TLS GNU_IFUNC 
        e_type_id       INTEGER NOT NULL REFERENCES e_sym_type(id), 
        -- ENUM: LOCAL GLOBAL WEAK GNU_UNIQUE 
        e_bind_id      	INTEGER NOT NULL REFERENCES e_sym_binding(id), 
        -- ENUM: DEFAULT INTERNAL HIDDEN PROTECTED 
        e_visibility_id INTEGER NOT NULL REFERENCES e_sym_visibility(id),
--      section         TEXT(3)
	UNIQUE(name, version, scope_id)
) STRICT;

-- [Claude] 0.9.0 Entity space: a header function's body by content (SHA1 over its tree's nodes, kinds, extents
-- and depths), so the next TU that includes the header finds the stored function instead of storing it again
----------------------------------------
DROP TABLE IF EXISTS "function_bodies";
----------------------------------------
CREATE TABLE "function_bodies" (
	hash		BLOB PRIMARY KEY,
	function_id	INTEGER NOT NULL REFERENCES functions(id)
) WITHOUT ROWID, STRICT;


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
