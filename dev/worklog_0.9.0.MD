SANDLION 0.9.0 WORKLOG (Redwood copy)
=====================================
Current worklog. Supersedes linking_v9x.MD (older worklog, dated reference)
wherever the two differ. Standard: Redwood ast.sql and cpg.sql; departures
are made only for cases the Redwood schema did not anticipate.
Tags: [DONE] implemented, [SETTLED] decided, not implemented, [PROPOSED] put
forward, not confirmed, [OPEN] undecided, [DEFERRED] set aside by the owner.

PRINCIPLE                                                           [SETTLED]
Two separate things, never mixed:
  scope        namespaces: where a name is visible and what it means. Pure:
               only the boundaries and behaviors of the language and the
               compiler/linker (C, GCC, ld/ELF). Rows sit in the scope C gives
               them; module/dynamic only hold what the linker puts there.
  entity space deduplicated storage: data instances that are essentially the
               same, stored once whatever number of TUs use them: header
               declarations, types, inline/static header functions (bodies),
               and the like. No names, no visibility; never changes meaning.
Linking (symbols) is the only place TUs' names meet.
Earlier attempts placed shared rows in module scope to store them once; that
used scope as storage and broke C's rules (static name collisions, lseek vs
lseek64 under one stub). Withdrawn.

------------------------------------------------------------------------------
0. ORDER
------------------------------------------------------------------------------
1 types                                                              [DONE]
2 build spec input, one DB per TG                                    [DONE]
3 type signatures                                                    [DONE]
4 entities (sections 4-8), in three stages:
  4.1 functions: the old symbols/tu_functions/calls/SRG removed; scopes
      (module, tu), functions, func_params, function_bodies          [DONE]
  4.2 variables, function/block scopes, declarations, locations      [DONE]
      header static variables kept when referenced (directly or through a
      kept function); their shared declaration has definition_id NULL.
      Not yet: header variables with external linkage, extern variables
      referenced (stubs, 4.3), sub_location_id (macros).
  4.3 stubs, symbols                                                  [DONE]
      link name from clang_Cursor_getMangling (asm labels applied);
      e_bind_id GLOBAL until weak/alias attributes are read (tokenizing);
      functions defined in headers with external linkage get no symbol;
      compiler builtins (__builtin_*) get no stub or symbol.
      Stubs keep type variants: one declaration and symbol seen with
      different types in different TUs (glibc's pid_t, ssize_t defined in
      several headers) gives one stub per type. Variants whose resolved
      types (derived_types.resolved_dtype_id) agree are benign; ones that
      disagree are mismatched declarations across TUs, a finding. Static
      link binds every variant through the shared symbol.         [SETTLED]
5 types.db per build, typespace signature                            [DONE]
6 statement/expression trees
  6.1 identity and write order: per-TU header functions by reachability
      (visited set, recursion included); shared header bodies hashed with
      their callees' declarations (callee_get_key: location + name, as types
      through pointers; a callee differing between TUs under one
      declaration leaves its callers matched to the first copy, accepted
      provisionally). Write order: none needed, see 6.3.           [DONE]
  6.2 expression nodes: Redwood kinds, GCC operand order (provisional),
      dtype_id (operators hold the computed type; implicit conversions on
      reference nodes), literals; expr 0x1F goes; a declaration's
      initializer inside its decl node, variables.initializer_id -> it.
      Slot table in db/sandlion.sql (trees). Literal tables UNIQUE(value)
      (departure). libclang limits: sizeof_type/alignof op_a only for a
      lone type name (no operand type in the API: NULL for sizeof(int),
      sizeof(struct s *), sizeof(S[3])); designators not recorded; wide
      strings go to raw_literals as their spelling; \u escapes not
      decoded; an expression libclang doesn't expose is a noop holding
      its operands (counted by the test).                            [DONE]
  6.3 references resolved to rows: var_ref/func_ref the TU's row (own
      definitions, header static variables, header functions, locals),
      a stub for what the TU only declares; in an entity-space tree an
      external one is always its stub (body the same for every TU; static
      link moves it). param_ref func_id*128+idx, const_ref enum_constants.
      member/member_ptr: op_b records id, op_c field_idx (split, not
      encoded). No write order: references are recorded as trees are
      written and filled in at the end of the TU, when every row exists
      (forward calls, recursion). Compiler builtins (__builtin_*) are
      functions rows as GCC has them (a FUNCTION_DECL of a builtin class):
      flags bit 2 FN_BUILTIN, entity space, one per name and prototype,
      no tree, no symbol, no declaration; func_ref points at them like any
      function (libbasic: 5543 func_refs, mostly __builtin_expect from
      assert/_unlikely_, were NULL without them). Step 8: a builtin is
      also any function declared implicitly (__atomic_thread_fence,
      __sync_synchronize): clang declares a builtin at its first use, with
      an extent of the name alone; these had been stubs, one per TU. libclang limit: an
      access through an anonymous struct/union member (p->u) names the
      inner record directly, without GCC's intermediate COMPONENT_REF.
      CFG adjusted in 6.2.                                           [DONE]
7 static link within a TG
  7.1 binding (link.c, end of every run): each undefined module-scope
      symbol bound (p_entity_id) when exactly one TU of the TG defines the
      link name (same version and type); references on a bound stub get
      op_a = the definition, op_b = the stub (undo record in the node: 2-3
      bytes per linked reference, no table). Each run first unlinks
      (op_a = op_b, bindings cleared), so a re-collected TU (-f) leaves
      nothing dangling. Several definitions: unbound and reported (weak/
      alias not tokenized). Archive TGs link within themselves; which
      members a consumer pulls is step 8.                            [DONE]
  7.2 exports and still-unresolved symbols ascend to dynamic scope: after
      archives (8.1) and version scripts (OPEN), which decide what is still
      unresolved and what is exported.
8 cross-DB linking
  8.1 archives dissolve: a static library is a list of objects (libtool
      extracts and re-absorbs them for the same reason). An L line naming a
      T of the list brings that archive's O lines, recursively, into the
      linking TG's own objects, collected into its DB;
      translation_units.archive_id records the archive (its L line's
      translation_groups row), NULL for the TG's own. No cross-DB binding
      for archives. Cost: an archive is parsed again for every TG that
      links it.                                                      [DONE]
  6.4 file-scope initializers (needed by 8.2, and by abstract functions:
      const handler tables): a branch of trees per file-scope variable with
      an initializer, root at depth 0, variables.initializer_id -> root
      (Redwood: global initializers are branches in trees); the TU's own
      variables and header static variables (TU rows); references filled
      in and linked like functions'. Static locals were already in their
      function's tree.                                               [DONE]
  8.2 pulled members only: without --whole-archive ld copies only the
      members that resolve an undefined symbol, transitively. Which ones
      is decided from the archive's own DB (its member TUs' defined and
      undefined symbols, as ld uses the archive map), before collecting:
      only pulled members are parsed into the linking TG's DB; nothing is
      collected and deleted. Needs the archive's DB first (build order).
      ld's rules (binutils 2.44 bfd/elflink.c elf_link_add_archive_symbols,
      ld/ldlang.c open_input_bfds, load_symbols):
      - inputs in command-line order; an archive is searched where it is
        placed, again at each placement; a --start-group/--end-group
        group is searched again until no new undefined symbol appears
      - within an archive: passes over its map until no pulled member
        adds an undefined symbol
      - a map entry pulls its member when the name is undefined (strong);
        undefined weak: no; common: only when the member really defines
        it; unreferenced or already defined: no; defined by a shared
        library: yes when a regular object references it and this
        archive comes first (first_hash)
      - foo@@V in the map also matches references to foo@V and foo
      - --whole-archive loads every member
      The TG list carries the link command order: O, L, N lines as ld
      reads them, a line per placement, G start/end for groups
      (tools/barebear_tgs.pl); tg_read keeps them in tg->inputs.
      TG databases: -D <dir>, one per TG at <dir>/<TG output>.db (not -d);
      a TG that searches an archive of the build needs it, and stops when
      the archive's DB is missing (collect it first, as the build does).
      Ideal, later: in the install location, found through a cache like
      ld.so.cache.
      Run (sandlion.c): pass 1 collects the TG's own objects and the
      members of its --whole-archive archives; archives_pull_members (archives.c)
      walks tg->inputs with ld's symbol table: own objects and whole
      members from the TG's DB, searched archives' members from theirs
      (TUs with archive_id NULL); members collected before but no longer
      pulled are removed (archive_members_drop_unpulled); pass 2 collects the pulled.
      A TU's symbols (db_lookup_tu_link_symbols): defined = its TU scope's;
      undefined = module-scope symbols referenced from its functions'
      trees and its variables' initializers, through shared header
      functions transitively (a linked reference's stub is op_b).
      Not modelled yet: shared libraries define nothing (dynamic phase),
      weak undefined references pull (weak not tokenized), commons,
      foo@@V for foo (.symver open). An archive's nested archives (its own
      L lines) are searched only where the TG's own command line places
      them.
      test/pull_test.sh collects the archives a TG searches, then the TG.
      Stubs (and their undefined symbols) come only from references
      written in trees (references_resolve -> reference_resolve_row ->
      stub_collect): visit_reference also sees references no expression
      keeps (inside typeof: systemd's DLSYM_ARG checks) and made stubs for
      them; libsystemd.so had 55 such symbols (zstd, lz4, bzip2, zlib,
      lzma, the __sd_dlopen_anchor_* ones). Expressions dictate.
                                                                [DONE]
Trees come before linking: static link then covers every reference in the
trees in one pass. Version labels for 6-8: open.

------------------------------------------------------------------------------
1. BUILD SPEC INPUT                                                    [DONE]
------------------------------------------------------------------------------
No JSON in Sandlion or Redwood. tools/barebear_tgs.pl converts barebear.json
to a TG list (.tgs), tab separated, stand-in until the SQLite spec schema
(project.sql) is finished:
  B  base directory
  T  kind(ar|so|exe)  output  soname
  O  object  srcfile
  L  whole_archive  archive  cc_name      static input, link order
  N  library  cc_name                     DT_NEEDED, link order
Library outside the build: by cc_name (-lz, /usr/lib/.../libz.so -> z).
Sandlion: -s <list> -g <TG output>; one run per TG, one DB per TG. A compile
command belongs to the TG by its -o object, else by its source.
meta translation_group: a DB refuses a different TG.
Not yet: version scripts in the list.

------------------------------------------------------------------------------
2. TG TABLES                                                           [DONE]
------------------------------------------------------------------------------
translation_groups  Redwood's: own TG + identity rows of every linked TG
                    (v_filepath, so_name) or outside library (cc_name).
translation_units.translation_group_id
tg_static  (tg_id, seq, archive_id, whole_archive)   not in the output ELF
tg_needed  (tg_id, seq, needed_id)                   DT_NEEDED, by soname
dlopen (.note.dlopen, SD_ELF_NOTE_DLOPEN): own table, later. Its anchors
(__sd_dlopen_anchor_<tag>, sd-dlopen.h SD_ELF_NOTE_DLOPEN_ANCHORED) are
declared in C as hidden externs (asm label) but defined in inline asm: weak,
hidden, %object, in a comdat .note.dlopen group, once per TU that uses the
macro. Sandlion sees only the C declaration, so they stay unbound
module-scope symbols (35 in libsystemd-shared) until the dlopen table reads
the notes.

------------------------------------------------------------------------------
3. TYPES, TYPESPACES                                                   [DONE]
------------------------------------------------------------------------------
Type ids are local to a DB. type_signatures (kind, type_id, signature):
64 bits of a SHA1, as DWARF type signatures; one table.
  kind: root_types id of the table: 22 typedefs, 23/24 records, 25 enums,
        26 prototypes; 0 derived_types
  named      "N", kind, content hash (no location: see below)
  prototype  "P", is_variadic, signatures of dtype_list
  derived    "D", root, quals, signature of p_definition (0), chain links
Signature match = same type across DBs, confirmed against content (BTF
dedup: hash narrows, full check confirms). Type identity is name and
content, no location (step 6.2): glibc writes pid_t, uid_t, ssize_t ... in
several headers, each guarded, and a location key made one type four rows
(pid_t: sys/types.h, sched.h, fcntl.h, time.h) and every body or stub
using it four. C (typedefs alias; 6.2.7 compatibility by tag and
members), BTF dedup and Redwood's lexical shape agree. Differing content
still differs (sockaddr variants). Rows keep where the storing TU saw
them. An untagged type still counts by location where another type
refers to it (it is only defined in place).                        [SETTLED]
Incomplete/partial records: never upgraded; record_completions relates them.
types.db (db/types.sql), one per build, written by sandlion -T after each
TG run (-s/-g), after the TG DB is closed:                           [DONE]
  type_index (signature, tg_id, kind, type_id): where each type is; the
    definitions stay in the TG DBs.
  build_tgs: the TGs indexed, by output as the T lines name them, each
    with its own composition signature (same recipe, over its own types)
    taken when it was indexed. Recomputed from a TG DB, a mismatch means
    that DB changed since: only that TG's part of the typespace is stale,
    so recovery is per TG, not everything. Validation: deferred to the
    dynamic linking phase, where how types.db is used gets decided. Only
    a TG that helped compose a types.db and is later modified or
    re-created is a problem (its signature no longer matches the copy in
    types.db); adding a TG is not. Options noted: the new TG sits beside
    the old one without invalidating the types.db's relations; the
    re-written TG uses the old types.db as its reference to stay in sync
    where it can; an overlay DB of corrections applied when the new TG is
    referenced; or a whole new types.db, with relations between projects
    rebuilt progressively.                                          [OPEN]
  typespace (base, signature): the build's typespace, named by its
    signature: SHA1 (first 8 bytes) over the distinct type signatures in
    ascending order, 8 bytes big-endian each. It depends only on the
    composition. Set by the run that finds every T line of the list
    indexed; NULL while the build is incomplete. A run clears it, so a TG
    recollected with different types gives a new signature and invalidates
    whatever was built on the old one.
  A run with failed TUs writes nothing to types.db.                [SETTLED] Hashing: GLib, already a
  dependency (no Redwood sha256 needed).
Cross-build equivalences precomputed centrally later, keyed by typespace
signatures.

------------------------------------------------------------------------------
4. LOCATIONS                                                        [SETTLED]
------------------------------------------------------------------------------
One source_locations table (Redwood: file_id, line, col, sub_location_id).
Extents: src_loc_id + a second column for the end, both into
source_locations. New entity tables use it now; existing tables (trees,
types, macros, skipped_ranges) move when their own step reworks them.
What locations are for: mapping structure back to text, so a file, line
and column can be relayed to the user; and, sparingly, lexical
disambiguation inside Sandlion/Redwood (declarations, macros). Never
identity (a tree node is its id), never structure.                [SETTLED]
Tree nodes carry no location: a function body's extent is its defining
declaration's (src_loc_id .. src_range_end), a file-scope initializer's
its variable's declaration; a node's owner is the nearest depth-0 root
at or before its id. The per-node extent columns and from-macro flag go
to holding with the macro code; the shared-body hash is structure only
(no extents). Node-level positions for the user: Redwood's "locations on
tree nodes", on hold.                                             [SETTLED]
Node positions later, deferred until the design is settled: deltas,
function bodies only, anchored to the body's defining declaration; either
relative to the parent node (smallest numbers, summed along the path) or
to the body's start (line offset + column, one lookup); a node from a
macro takes its expansion position (where the macro is written in the
function), so no macro state is kept. About two small integers per
node.                                                           [PROPOSED]

------------------------------------------------------------------------------
5. SCOPES                                                           [SETTLED]
------------------------------------------------------------------------------
dynamic > module > tu > function > block (Redwood scope_types).
tu, function, block: C's namespaces; UNIQUE(scope_id, name) is C's rule.
module, dynamic: the linker's (static: link name; dynamic: link name +
version, .dynsym).
function: parameters + outermost body locals (C11).
block: only blocks that bind variables (GCC prunes empty BLOCKs).
Everything a TU declares or defines, its headers' included, is in its TU
scope or below, as in GCC (one decl per TU).

------------------------------------------------------------------------------
6. DECLARATIONS, ENTITY SPACE
------------------------------------------------------------------------------
Only referenced or defined declarations kept.                       [SETTLED]
Header declarations are entity space: one stored instance per distinct
declaration, key kind + location + type signature.                  [SETTLED]
A TU reaches the declarations it saw through its entity rows: a definition
in its scope or a shared stub, each with declaration_id; type declarations
through tu_types.                                                   [SETTLED]
No storage information on declarations (types, functions and variables
differ); storage is on variables.                                   [SETTLED]

------------------------------------------------------------------------------
7. FUNCTIONS, VARIABLES, SYMBOLS                                    [SETTLED]
------------------------------------------------------------------------------
functions  Redwood columns; flags (bit0 inline, bit1 variadic) replaces
           is_inlined/is_variadic. No entry/exit block columns: blocks of
           kind f_entry/f_exit. Extent on the definition's declaration.
           A static function in a header: one declaration, one definition,
           in entity space: a single functions row with no scope holding the
           body (tree, CFG, its function/block scopes, locals), stored once,
           deduplicated at write time by content; its declaration's
           definition_id points at it. No per-TU rows: static only sets the
           namespace (internal linkage) for functions.            [SETTLED]
           A static variable in a header: static sets namespace and storage;
           each TU has its own object, so one variables row per TU in its TU
           scope; its initializer content is entity space.         [SETTLED] A header
           static the TU never references (directly or through a kept
           function) is not kept: no row, no body, as for unreferenced
           declarations; GCC does not emit it either.          [SETTLED]
           A header static function whose body references a per-TU row (a
           header static variable, or a function stored per TU) is stored
           per TU: a row in the TU's scope with its tu_id, as GCC emits a
           copy per TU. This propagates up its callers. Making the
           variable entity space instead would push its identity onto the
           callers, through calls and recursion without bound.   [SETTLED]
           Mechanism (step 6): build the TU's trees with references as
           cursors; hash header functions per strongly connected component
           of the call graph (recursion), with the identities of the
           components they reference, plus the TU when per-TU; write found
           ones by id, new ones with ids allocated before their trees.
           tu_functions dropped.
stubs      a function or variable with no authority and no body (GCC: decl
           with DECL_EXTERNAL): a functions/variables row, tree_id NULL /
           e_store_class extern, db_bind_id 0. An extern is not TU level: the
           stub is entity space, one row per (declaration, symbol), shared by
           every TU that references it; scope_id NULL (departure: Redwood has
           scope_id NOT NULL). name = C name, type from its declaration,
           declaration_id -> the shared declaration, symbol_id -> the
           undefined symbol in module scope (link name). lseek vs lseek64:
           different declaration and symbol, different stubs. References in
           trees point into functions/variables only (one axis). Static link
           moves references from the stub to the definition.       [SETTLED]
variables  Redwood columns. db_bind_id: block node that bounds an automatic
           variable's lifetime (GCC BIND_EXPR); 0 = not bound to a block
           (static storage, extern, thread-local). e_store_class gives the
           space (GCC flags: TREE_STATIC, DECL_EXTERNAL, DECL_THREAD_LOCAL_P).
           initializer_id NULL until trees.
symbols    Redwood's, unchanged: external linkage only, link name
           (clang_Cursor_getMangling), version, e_type_id (FUNC -> functions,
           OBJECT/TLS -> variables, so p_entity_id needs no kind),
           e_bind_id, e_visibility_id. No usr column.

------------------------------------------------------------------------------
8. DROPPED                                                          [SETTLED]
------------------------------------------------------------------------------
The old USR symbols table, calls, sym_locations, srg_edges, e_sem_rel_type,
srg.c, tu_functions. The SRG stood in for missing expression trees.
Calls: trees (call node 0x72; callee func_ref 0x2A or a pointer expression),
then cpg.sql calls derived from trees, keyed by the call node (blocks split
at calls cannot tell nested calls apart: f(g(x), g(y))).

------------------------------------------------------------------------------
8a. HOLDING                                                          [DONE]
------------------------------------------------------------------------------
Old code that is scanbear's, kept for reuse in holding/ (repo paths
kept), out of the build and the schema:
  macros.cpp, preprocessor.c (skipped ranges; its inclusion tracking stays,
  moved to files.c: tu_files decides whether a TU is current),
  locations.c (per-node extents, from-macro flag), holding/db/macros.sql
  (skipped_ranges, macros, macro_params, macro_tokens, e_macro_subst,
  macro_uses, macro_args), holding/db/sql_macros.c (their statements,
  sql_*_macro*, the unused-macro collection, bind_extent),
  holding/include/macros.h (struct extent, struct macro_token, flags),
  holding/Makefile.macros (the C++ build that linked libclang-cpp).
Sandlion builds as plain C against libclang. trees has no location
columns; goto back edges go by node order (source order).
Deleted (SRG remains): struct call_site, function_data.calls, the CFG's
call-to-block attribution; nothing read it.

------------------------------------------------------------------------------
8b. PROFILE                                                            [DONE]
------------------------------------------------------------------------------
test/profile_test.sh (perf, dwarf call graphs; needs perf_event_paranoid 1).
libbasic, 129 TUs: old build 2:28 wall (101 s system: clang_annotateTokens
ran a thread per node); holding build 0:34.5 (8.5 s system).
Fixed after the holding profile:
- realpath per file lookup (14.7%): cxfile_lookup_file_id() caches CXFile -> id per TU
  (tu_file_ids); cxfile_get_path() uses clang_File_tryGetRealPathName() and
  realpath() only when that is empty.
- DetailedPreprocessingRecord dropped (cursor_is_in_main_file on every macro and
  inclusion cursor); nothing uses them since holding.
- -W options removed before parsing (Clang's "did you mean" edit distance
  for unknown ones, 11.2%); -Wp, -Wl, -Wa, kept; the args hash still covers
  all arguments.
After them: 0:21.6 wall (1.5 s system), libclang parsing 61%, SQLite 18%.
Tuning stopped here. Left open: stub_function_find / stub_variable_find go
through UNIQUE(scope_id, ...) with scope_id IS NULL, walking every
entity-space row and stub per lookup; an index on functions(symbol_id) and
variables(symbol_id) would serve them (schema change, not made).

------------------------------------------------------------------------------
8c. ENTITY-SPACE GC                                                    [DONE]
------------------------------------------------------------------------------
db_collect_garbage (db/sql.c), at the end of a run that removed TUs
(re-collected, archive members no longer pulled), before the static link.
Mark and sweep, so header functions that only call each other go too (the
old unused-macro pass, repeated NOT EXISTS, kept such cycles):
  mark   from the TUs' own rows (functions with a tu_id, initializers of
         variables in a TU scope) through func_ref/var_ref in the trees,
         into shared header functions, transitively; a linked reference
         to its stub (op_b)
  sweep  functions without tu_id not marked (shared header functions,
         stubs, builtins) with trees, CFGs, params, function/block scopes
         (locals, their declarations), function_bodies; stub variables not
         marked; module-scope symbols, shared declarations, source
         locations, literals nothing has.
Types are not collected within a TG database: a typespace is collected
across TGs (multi-TG builds).
db_delete_tu also removes the initializer trees of the TU's variables
(they were left behind).
test/gc_test.sh: a TG collected fresh (reference), and collected with its
searched archives made --whole-archive then as linked (work: members
dropped, GC run); same rows per table expected, no reference to a missing
row. libsystemd.so: 27 members dropped, every table the same, no missing
references. The last run (no parsing) took 242 s, 99% in SQLite: the pull's
db_lookup_tu_link_symbols (56%) and the GC's mark (43%) had SQLite build a
temporary index on trees.e_node_kind over every node and walk every
reference for each tree range; +n.e_node_kind makes it read each range by
its ids (and bodies is MATERIALIZED for the two selects that read it).

------------------------------------------------------------------------------
8d. LITERALS                                                      [SETTLED]
------------------------------------------------------------------------------
How a literal is read is on its node: the kind (int_lit, float_lit,
char_lit, str_lit) and dtype_id (the C type), as GCC's INTEGER_CST and
REAL_CST take their type from the tree.
  int_lit, char_lit  op_a the value (an unsigned one's bits): an INTEGER
                     column holds any 64-bit value; struct node raw bit
                     OP_VALUE(slot) stores it as it is, -1 included
  float_lit          op_a the double's bits
                     NULL when libclang cannot evaluate the literal
  str_lit            op_a a raw_literals row
raw_literals (BLOB) holds every literal that does not fit an operand: a
string's bytes (SQL functions on TEXT stop at a NUL; equality and prefix
searches use the index as TEXT's do, substring search (instr) scans
either way; the element type, char, char16_t, char32_t or wchar_t, is the
node's dtype_id; a wide string is its spelling until it is decoded);
later values wider than 64 bits (long double, __int128, _Float128) and
packed arrays. numeric_literals and string_literals are gone.
Open: constructed data (arrays, initializer lists). LLVM keeps an array of
plain scalar constants packed (ConstantDataArray) and anything else per
element (ConstantArray); GCC 15's RAW_DATA_CST packs runs of byte-sized
initializer elements. A packed array would be one node and a raw_literals
row; handler tables (function and variable references, nested records)
stay element nodes.

------------------------------------------------------------------------------
8e. REVISION PASS (queue item 5)
------------------------------------------------------------------------------
5a inventory: inventory_0.9.0.MD (files, functions and callers, dead code
   and duplication, layering, style rules against the code).    [DONE]
5c renames: every function named by the rules (actions, interrogatives,
   domain prefixes, visit_ for callbacks, the review notes' names as
   given); sql_* -> db_*; struct named -> struct user_defined_type,
   struct sql_statements -> struct db_statements. Map: inventory section
   7. Function names elsewhere in this worklog are the new ones. [DONE]
5b style rules: an empty line after every braceless branch; no long
   long; no single-character names but i j k n; if/else-if cascades and
   designated-initializer tables for the switches (stmt_add's
   stays, as the notes allow; expr_add's goes with its breakout
   in 5d); no one-line case statements; no function written as one return
   expression. Inventory section 5.                              [DONE]
5d duplicates merged: cxstring_take and cursor_get_children (with
   visit_child) in cursors.c; macro_get_expansion_offset in macros.c (the
   notes: under macros); hash_add_* and signature_add_* are one pair,
   checksum_add_str/checksum_add_int (GChecksum *).              [DONE]
5d the expression switch broken out: expr_add_<kind>, one per node kind,
   with struct expr_ctx, dispatched by expr_add_converted;
   tree-node functions are (decl|stmt|expr)_add_<x> (stmt_add,
   stmt_add_children, expr_add, expr_add_children, decl_add), the short
   forms as in bonsai. expr_add_converted dispatches with a switch: a
   switch is fine where each case only hands off (the rule is against case
   bodies full of statements).                                  [DONE]
5d no nested calls inside compound (&& / ||) evaluations: each call's
   result in a named local first (14 places); stmt_is_attributed for the
   unexposed-statement test. Plain libclang call chains elsewhere stay (the
   interface is C++ wrapped in C).                               [DONE]
5d the switch rule applied across the source: a switch is fine where each
   case only hands off (one call, assignment or return); a case body full
   of statements is what the rule forbids. 5b's cascades that were pure
   dispatch are switches again (getopt; expr_add_reference's and
   expr_add_literal's tree kinds; cxtype_resolve_user_defined_type), and
   the ones with real work per branch were broken out into a function per
   kind behind a switch:
     cfg_build            cfg_build_block, _label, _jump (break, continue,
                          return), _goto, _code, _noop
     stmt_add             stmt_add_<kind> with struct stmt_ctx, as
                          expr_add (with_statements, with_expression, decl,
                          asm, case, if, switch_or_while, do, for, goto,
                          other)
     archives_pull_members archives_add_object, _add_archive (_add_whole,
                          _get_searched), _search_group; struct pull_ctx
     type_walk_ref        type_walk_ref_edges, _hash, _partial
     type_walk            type_walk_atomic, _pointer, _array, _vector,
                          _function, _root
     user_defined_type_walk  user_defined_type_walk_record, _typedef, _enum
     store_user_defined_type user_defined_type_store_record, _typedef, _enum
     type_decompose       type_decompose_link, _user_defined, _function,
                          _root
   No output change intended; the pull and GC checks pass; the rest needs
   gc_test.sh on a real build.                                   [DONE]
5d names: binary sandlion, sandlion.c, include/collector.h,
   db/sandlion.sql, default ./sandlion.db. Test scripts read SANDLION_DIR.
   Inventory section 8.                                          [DONE]
5d layering: db/sql.c split into db/db.c (connections, transactions,
   helpers), db_schema.c, db_store.c (the collector's writes), db_read.c
   and db_link.c (the consumer side); db/sandlion.h is the consumer
   interface (reads and the link writes, no general insert or delete),
   db/db_internal.h the collector's. Every SQL statement and sqlite3_* call
   is in db/; the db layer calls nothing in the collector
   (db_tu_is_current became tu_is_current in files.c, signature_finish
   moved to db_store.c). Inventory section 8.                    [DONE]
5e store layer (store/) between the libclang code and the db layer: it
   decides whether a row exists (its caches, then the database), adds it
   when not, and returns the id; the libclang code calls no db_* and keeps
   no id cache. The db layer runs one statement per call: a find-or-add
   db_resolve_* is split into db_lookup_* and db_insert_*, the choice
   made in store/. db/db_store.c renamed db/db_write.c. Order: literals
   and files, then entities, functions (sandlion.c's stores), types.
   5e.1 literals and files: store/literals.c literal_store (was
        db_resolve_literal; no cache, none profiled as needed);
        store/files.c the file ids by path and by CXFile, file hashes,
        tu_is_current, tu_file_store (was visit_inclusion's body);
        files.c keeps paths, origins and the inclusion walk; the caches
        left struct collector for struct store.                [DONE]
   5e.2 entities: store/entities.c location_store, declaration_store,
        shared_function_declaration_store, variable_store, scope_store,
        symbol_store, entity_set_symbol, stub_store, builtin_store,
        reference_store, and the rows by USR (row_record, row_lookup;
        the cache moved to struct store). entities.c reads the cursors
        into struct declaration, variable, symbol, stub (decl_read).
        db_resolve_location, _scope, _symbol split into lookup and
        insert.                                                [DONE]
   5e.3 functions: store/functions.c tu_store, tu_remove,
        function_lookup_body, function_store (with its body hash),
        function_set_declaration, param_store, initializer_store.
        sandlion.c keeps the run itself through the db layer: opening,
        statements, transactions, archive member lookup, GC, types.db.
                                                               [DONE]
   5e.4 types: store/types.c derived_type_store (with type_derivative_
        store), prototype_store, user_defined_type_lookup, record_store,
        typedef_store, enum_store (each with its signature), field_store,
        enum_constant_store, typedef_set_chain, tu_type_store; the
        run-wide id caches (dv_ids, dtype_ids, proto_ids) moved to struct
        store, dropped after a rollback by store_tu_finish. types.c keeps
        taking types apart, hashing and Tarjan; its former stores are
        *_collect (user_defined_type_collect, _collect_record, _typedef,
        _enum, typedef_collect_chain), visit_field, visit_enum_constant,
        dtype_resolve_id. enum root_type and struct link moved to
        store/store.h. checksum_add_str/int and signature_finish in
        db/db_signature.c (no SQL; every layer uses the format).
        db_resolve_type_derivative, _derived_type, _prototype split.
                                                               [DONE]
   No libclang file calls db_* now; tgs.c, link.c, archives.c and
   sandlion.c's run management do (run-level, not per-row).
5f main's exits: every resource freed on every path, no goto: main ->
   build_collect (compile database) -> collector_open, collector_run,
   typespace_update; collector_free frees what was made, whatever stage
   the run stopped at.                                           [DONE]

------------------------------------------------------------------------------
8f. DYNAMIC (queue item 6)
------------------------------------------------------------------------------
6.0 symbols against the build's outputs (test/symbols_test.sh, with
    tools/tu_symbols, a db/sandlion.h consumer: each TU's defined and
    referenced link symbols): per object (each TU against its .o, nm),
    the linked output (its global definitions Sandlion's; Sandlion's in
    it or dropped by --gc-sections; its undefined among those left
    unbound), and the pull (no unpulled member defines what the output
    has and Sandlion lacks). Expected differences counted by category.
    systemd 262.2 links with --gc-sections and compiles with
    -ffunction-sections -fdata-sections; no LTO. Every symbol step is
    checked here.                                                  [DONE]
    First run (libsystemd.so.0.45.0): pull clean; libc-wrapper.a exact.
    Found:
    - library functions (strlen, malloc, free, memcpy) taken for compiler
      builtins: clang declares a library builtin implicitly ahead of the
      header's declaration, so the canonical declaration is the implicit
      one. cursor_is_builtin now gets the declaration a use refers to
      (stub_collect, reference_resolve_row).                         [DONE]
    - external definitions in included files (arphrd-to-name.inc,
      filesystems' gperf output) had no symbol (4.3's header rule): a
      file-scope definition is the TU's own (cursor_is_own) in its own
      file, or with external linkage anywhere it includes, an inline
      function aside (C99 6.7.4: an inline definition emits no symbol).
                                                                     [DONE]
    - calls through __attribute__((cleanup)) (systemd's _cleanup_*:
      strv_free, safe_close, free) are in no tree: GCC lowers them to
      calls at scope exit.                                          [OPEN]
    Second run: both fixes confirmed (only the dlopen anchors left among
    object-only definitions; the builtin rows are compiler builtins).
    - a stub's link name came from the canonical declaration: for a
      library function, clang's implicit one, without the header's asm
      label (fopen, sscanf instead of fopen64, __isoc99_sscanf). Now
      from the declaration referred to.                              [DONE]
    - library calls the compiler rewrites (strstr with a one-character
      needle, fputs and fprintf of constants -> fwrite, strcpy, abs):
      expected.
    - __progname, __progname_full: from inputs outside the build (crt,
      libc_nonshared.a); the test counts those by itself (no object of
      the TG references them).
    - bus_standard_errors: a header static marked used (systemd's
      BUS_ERROR_MAP_ELF_USE) is emitted though nothing references it.
      Header static definitions marked used or retain are now kept as if
      referenced (cursor_is_marked_used: libclang exposes neither
      attribute, so the declaration is printed without its body and its
      attribute lists read).                                         [DONE]
    - calls through __attribute__((cleanup)): a new node kind,
      implicit_call_expr (0x75; Redwood leaves 0x75 free), for calls
      nobody wrote: laid out as a call (callee reference, arguments), op_a
      a value of IC_* flags, when and why it is made: IC_CLEANUP (on every
      exit from the declaring block); the others reserved for calls the
      compiler adds in place (struct copy, zero init, stack protector,
      TLS, libgcc, atomics), not filled. For _cleanup_free_ char *buf:
      under buf's declaration, implicit_call_expr(IC_CLEANUP) ->
      func_ref freep, addrof(var_ref buf). The cleanup function is read
      from the printed declaration (cursor_get_attribute_argument) and
      found by name among the TU's file-scope function declarations;
      visit_reference follows it as a written call's function, so its
      body (freep -> mfree -> free) is kept. functions.flags bits 3
      constructor, 4 destructor (the C runtime calls them, no call site).
      SCHEMA_VERSION 0.9.1.                                          [DONE]
      cfg.c places it: from its declaration on a cleanup is active; every
      path leaving its block runs the active ones it leaves, the last
      declared first, each in a cleanup block (e_block_kind 9 cleanup,
      holding the implicit_call_expr node): falling off the block's end
      (and a for's end, for its init declaration), return (all), break
      and continue (those declared inside the loop or switch), goto
      (those the label is outside of). The declaration's block does not
      run it. Checked on hand-built trees (returns, a loop's break and
      continue, a goto out of an inner block). SCHEMA_VERSION 0.9.2. The
      runs above were made without it (cfg.c, collector.h and sandlion.sql
      had not been extracted).                           [DONE, untested]
      Checked on libsystemd.so.0.45.0's DB: 11165 cleanup blocks, each
      holding an implicit_call_expr, and every implicit_call_expr in one;
      each cleanup block has a successor. 24 cleanup blocks have no
      predecessor: a cfg.c logic error. cfg_build_for always makes its exit
      block (cfg_new_block), cfg_build_if its join block, cfg_ensure_block
      a fresh block after a jump; when no edge reaches it (for(;;) left
      only by return/continue, an if whose branches all return) it is
      still returned as cur, and cfg_build_block / cfg_build_for hand it
      to cfg_run_cleanups, which only treats NONE as no path. The cleanup
      chain hangs off a dead block; cfg_prune_empty_blocks then removes
      that empty block, leaving the chain with no predecessor.
      cg_pid_get_path: for(;;) exits only by return (cleanups path, line,
      f run correctly on each, blocks 59330-59333) or continue (line,
      59311/59315); the for's exit block is reached by nothing, and f's
      fall-off cleanup (59334) was run from it. json_log_internal: an
      if/else chain whose branches all return, the join reached by
      nothing. The other three without for(;;) are the same if-join
      case: the scope's last statement is an if/else every branch of
      which returns (log_syntax_internal, detect_vm_hypervisor; in
      detect_vm_dmi a case block's, for its variable s). In
      json_log_internal and log_syntax_internal the variable is
      _saved_errno_ (a cleanup macro of systemd's, not in log.h); the
      LOG macros are in the returns, not the cause. The 20 for(;;)
      functions are not each checked for a break. A predecessor check at
      build time is wrong: a label's
      block gets its goto edges only after the walk (cfg_run_goto_cleanups),
      before cfg_prune_empty_blocks. Fix undecided.                  [OPEN]
      test/cleanup_cfg_test.sh: Sandlion's blocks for functions picked
      from a TG database (every dead-cleanup function; per goto, break,
      continue and return only, the smallest few) against GCC's CFG after
      EH lowering (-fdump-tree-cfg-lineno, the build's own command) and
      Clang's (analyzer debug.DumpCFG, -analyze-function). On a reduced
      cg_pid_get_path both show the same case: Clang 18 keeps a
      CleanupFunction block with no predecessor, GCC removes its
      unreachable blocks ("Removing basic block").
      First run (libsystemd.so.0.45.0, Clang 23, GCC 14): Clang's CFG has
      a CleanupFunction block with no predecessor in exactly the 24
      functions Sandlion has one in, one each, and none in the 8 others
      (goto, break, continue, return only). GCC's count is every block it
      removes in its cfg pass, not cleanups alone (0 in 11 of the 24).
      That comparison was against the wrong things: Clang's analyzer CFG
      is not what Clang generates code from, and GCC's cfg dump comes
      after the eh pass routed the cleanups and after the cfg pass
      dropped unreachable blocks. Requirement (owner): whatever Sandlion
      does must be compiler accurate, checked against what the compilers
      generate. The test now also dumps GCC's gimple and eh passes and
      Clang's IR. On the reduced cg_pid_get_path, both compilers' code
      has no fall-off path to f's cleanup: GCC's eh pass reaches it only
      from finally_tmp case 0 (the returns), Clang's IR only from its
      cleanup switch's default (the returns). Sandlion's fall-off cleanup
      block is in neither. On the build (GCC 14 eh pass, Clang 23 IR,
      checked by hand):
        cg_pid_get_path (for(;;)): f's cleanup is one copy in each
          compiler, reached from 7 returns (2 before the loop, 5 in it,
          GCC through finally_tmp case 0, Clang through its cleanup
          switch's default); Sandlion's 7 live fclosep(&f) blocks are
          those 7. The continues run line's cleanup and go back to the
          loop in all three. No fall-off path in either compiler: block
          2344 is Sandlion's alone.
        json_log_internal (if-join): _reset_errno_(&_saved_errno_) is
          reached from 4 returns in each compiler (GCC 4 gotos, Clang 4
          predecessors); Sandlion's 4 live blocks match, 85552 is
          Sandlion's alone.
      The other 22 not checked one by one. The test's gimple cut was
      empty (that dump has no ";; Function" headers); fixed.         [OPEN]
      How each compiler decides (sources: GCC 14.4.0, LLVM 23.1.6):
        GCC: tree-eh.cc lower_try_finally gives the finally a fall-through
          destination only when gimple_seq_may_fallthru(try body)
          (gimple-low.cc): the body's last statement after lowering;
          goto, return, switch, cond, noreturn call: no; try/finally: both
          parts; anything else (a label) yes. Conservative by design
          ("if we're wrong, we'll just delete the extra code later"). The
          lowered form decides: gimplify_cond_expr emits the jump over the
          else and the end label only when the then-branch may fall
          through (block_may_fallthru, tree.cc), so an if/else whose
          branches all return ends in a return; a for(;;) without break
          ends in its back goto (cg_pid_get_path's eh dump). How the C
          front end lowers loops and switches (when the break label is
          emitted) is in c-family, not in the files received.
        Clang: CGCleanup.cpp PopCleanupBlock: a fall-through exists only
          when there is an insertion block (Builder.GetInsertBlock()).
          After return/goto/break the insertion point is cleared; CGStmt.cpp
          EmitStmt then skips statements without a label (no code), and a
          join or loop exit block nothing branched to is dropped when
          finished. Edge-based, decided as the statement is emitted; a
          goto's target is its label's own block, not a join, so forward
          gotos do not matter here.
      Both give the same code for the 2 traced functions.
      Decided (owner): Clang's model, edge-based; unreachable blocks are
      flagged, in a table of their own, not a column.               [SETTLED]
      Done, SCHEMA_VERSION 0.9.3:
        cfg_build_if returns NONE when no edge reaches its join,
          cfg_build_for when no break reaches its exit (for(;;)), so the
          for's cleanups do not run from it, cfg_build_switch when no
          break, fall-through or missing default reaches its exit (Clang:
          EmitBlock(ContBlock/LoopExit/SwitchExit, IsFinished) deletes a
          block nothing branched to). cfg_block_is_reached asks it once
          the statement is built: only the statement's own paths lead
          there, a goto targets its label's own block.
        cfg_prune_empty_blocks also drops an empty normal block no edge
          enters or leaves (such a join or exit).
        cfg_mark_unreachable, after pruning: a walk from the entry block;
          every block it does not reach is struct block unreachable,
          written to unreachable_blocks (block_id), deleted with the
          function's blocks (db_delete_tu, the GC).
        while, do: unchanged. Clang always emits do's condition block,
          reached or not, so code after do { return; } while (c) stays
          connected through it, as Sandlion's.
        gc_test compares unreachable_blocks and checks it for missing
          blocks; cleanup_cfg_test re-checks a previous report's dead
          functions (was_dead), lists each function's unreachable blocks,
          and totals the TG database's (dead cleanup blocks: expect 0).
                                                                     [DONE]
        Run (libsystemd.so.0.45.0): builds clean; gc_test reference and
        work equal in every table, no missing references; basic_blocks
        96621 -> 96587 and cfg_edges 122455 -> 122421 (34 each, the 24
        dead cleanup blocks among them); cleanup blocks no edge reaches:
        0; the 24 former dead functions have no unreachable block.
        unreachable_blocks: 10 (return 5, cleanup 1, eval 1, loop_eval 1,
        normal 1, f_exit 1), which functions not yet looked at; the
        cleanup one has a predecessor (it would be the open
        statements-after-a-jump case, not verified). Clang's analyzer
        still keeps its fall-off CleanupFunction blocks (not codegen).
      Not done:
        constant conditions: Clang gives while (1) / for (;1;) no exit
          branch (EmitBoolCondBranch on the folded condition), an if with
          a constant condition only its taken arm unless the other has a
          label, a switch on a constant only its matching case
          (ConstantFoldsToSimpleInteger). Sandlion would need the folded
          value while building the CFG (clang_Cursor_Evaluate when the
          node is added, kept in memory; not Clang's exact test).  [OPEN]
        statements after a jump: Clang's EmitStmt emits no code for a
          statement with no label in it (ContainsLabel); Sandlion builds
          its blocks (now flagged unreachable), and cleanups at the end of
          their scope still run from them (cleanup blocks flagged
          unreachable, where Clang has none). Modelling it exactly needs
          ContainsLabel (clang/lib/CodeGen/CodeGenFunction.cpp, not
          received).                                                 [OPEN]
      The 10 unreachable blocks, by the run's listing: freeze's f_exit
        (freeze never returns: correct); a return block with no
        predecessor in _hashmap_merge, set_merge, _hashmap_move,
        _hashmap_get_strv (4 such return blocks were there before the
        join/exit change); _hashmap_dump_entries_sorted: eval, loop_eval,
        normal, return and cleanup blocks reached only from each other.
        Why the hashmap.c ones are unreachable: not checked (needs the
        source).                                                     [OPEN]

6a EXPORTS
    - TG list: V <version script> after a CC target's T line, each
      --version-script in order (relative to B inside it); barebear_tgs.pl
      version_scripts; tgs.c reads them into struct tg_spec
      version_scripts (GPtrArray of resolved paths). 14 V lines in the
      systemd spec (libsystemd.sym among them).                      [DONE]
    - versions.c: version scripts read and matched as ld does (binutils
      2.44): the lexer of ldlex.l (VERS_SCRIPT/VERS_NODE), the grammar of
      ldgram.y (vers_nodes), lang_new_vers_pattern and realsymbol (literal
      or glob), lang_finalize_version_expr_head (literals apart, globs in
      ld's list order: last written first), lang_register_vers_node
      (append, vernum, anonymous/duplicate tag errors), lang_vers_match
      (a C name matches every language's patterns by itself: no
      demangled form), bfd_find_version_for_sym (linker.c) as
      versions_find. Checked with a harness: literal global beats another
      node's local "*", local "*" hides, a local literal overrides a
      global glob, no match = exported unversioned.                  [DONE]
    - link_dynamic (link.c), after link_static every run, archives
      skipped: a shared library exports each definition of its TUs with
      default or protected visibility (elflink.c: bfd_link_dll makes them
      dynamic, hidden/internal are forced local), unless its version
      scripts hide it, with its version node (_bfd_elf_link_assign_sym_
      version: hidden only when a node matched and hide). Shared library
      and executable import what the static link left unbound, not
      hidden. The dynamic scope (e_scope_type 1, bound to the TG) is
      cleared and refilled each run; an export has p_entity_id, an import
      none (its version comes with 6b). Link names more than one TU
      defines are not exported (counted).                    [DONE, untested]
    - First run (libsystemd.so.0.45.0): exports 887 in the binary
      (nm -D --with-symbol-versions), 887 by Sandlion, none different
      either way, names and version nodes. Imports: 257 in the binary,
      349 by Sandlion: 2 the compiler adds and 7 from inputs outside the
      build, and 101 Sandlion imported that the binary does not, the same
      101 section 2 lists: referenced only from code --gc-sections drops
      (the build compiles with -ffunction-sections -fdata-sections and
      links with --gc-sections).                                  [FOUND]
    - db_link_gc_mark: --gc-sections per function and variable, from
      bfd_elf_gc_sections' roots (elflink.c): a shared library's exported
      symbols (bfd_elf_gc_mark_dynamic_ref_symbol), constructors and
      destructors (.init_array/.fini_array, KEPT by the linker script),
      an executable's main; a kept one keeps every func_ref/var_ref target
      of its tree (body, initializer). Imports are now only the unbound
      symbols whose stub kept code reaches. Not modelled: retain
      (SHF_GNU_RETAIN), note sections, __start_/__stop_ named sections.
      Dry run on an older database, sd_* standing in for the exports:
      3814 functions and 12097 variables kept (0.08 s), 256 imports.
                                                                     [DONE]
      Run: imports 257 in the binary, 251 by Sandlion. Binary only:
      __stack_chk_fail, __tls_get_addr, fwrite (calls the compiler adds;
      fwrite is fputs rewritten). Sandlion only: abs (inlined by the
      compiler, no object references it), __start_/__stop_SYSTEMD_BUS_
      ERROR_MAP (ld defines them: section attributes not collected),
      pthread_atfork (libc_nonshared.a, outside the build, defines it in
      the output). symbols_test section 4 now sorts Sandlion's extra
      imports by cause from the binaries: defined by the output itself,
      referenced by no object, the rest (expect 0).
      Run with the classification: exports 887/887 equal; imports: the
      binary's extra 3 all calls the compiler adds, Sandlion's extra 4:
      3 the output defines itself (__start_/__stop_SYSTEMD_BUS_ERROR_MAP,
      pthread_atfork), 1 no object references (abs); the rest 0.  [VERIFIED]

6b IMPORTS BOUND TO NEEDED LIBRARIES
    - As ld binds at link time: each import to the first of the TG's
      needed libraries (N lines, link order) whose dynamic scope exports
      the name, taking that export's version (what the output requires,
      its verneed). Libraries outside the build have no database: their
      symbols stay unbound (libc and the like). Table dynamic_bindings
      (symbol_id, needed_seq, provider_symbol_id: the export's row in the
      library's own database), SCHEMA_VERSION 0.9.4; the import's version
      set from the export. link_bind_needed (link.c) after link_dynamic's
      commit, db_link_dynamic_bind (db_link.c): ATTACH the library's TG
      database (out of any transaction), bind, DETACH. A library not
      collected is reported and skipped. link_dynamic now takes the -D
      directory.                                           [DONE, untested]
    - test/dynamic_test.sh: an executable linking a library of the build
      (fewest objects: build/systemd-userwork, libsystemd-shared-262.so),
      the library collected first. Checks against the binaries: the
      library's exports vs its nm -D (name@@NODE), the executable's bound
      imports (name@VERSION) vs its nm -D undefined symbols the library
      defines, both ways, and imports left unbound the library exports
      (expect 0 each).
    - First run (systemd-volatile-root, libsystemd-shared-262.so, 129 s):
      the executable imported nothing, so nothing was bound: the import
      query skipped references stored hidden, and libclang gives a
      declaration -fvisibility=hidden's visibility while the compiler
      applies it to definitions only. Filter removed.
      libsystemd-shared exports: 6960 in the binary, 6929 by Sandlion, 0
      extra; missing: __start_/__stop_SYSTEMD_BUS_ERROR_MAP and _OPTIONS
      (ld's, version SD_SHARED), 27 sym_acl_* (dlopen pointers), cause
      not known: dynamic_test now prints what the database has for each.
                                                                  [FOUND]
      Verified on the run's databases: the executable's 34 module-scope
      symbols (libc's mount, mkdir, __errno_location too) were stored
      hidden: its objects compile with -fvisibility=hidden alone, while
      libsystemd's 203 have -fvisibility=hidden then =default; the binary
      imports them dynamically, which a hidden reference cannot be. The
      filter's removal stands.                                 [VERIFIED]
      sym_acl_*: acl-util.c line 18 on is DLSYM_PROTOTYPE(acl_add_perm);
      = typeof(&acl_add_perm) sym_acl_add_perm; a tentative definition
      (C11 6.9.2), after acl-util.h's extern declaration. Clang gives a
      tentative definition no definition cursor, and variable_get_
      definition then took the canonical (first) declaration, the header's
      extern: the TU's tentative definition was not its own, never
      collected. Fixed: tentative_definitions_collect records each
      variable's first tentative definition (no initializer:
      clang_Cursor_getVarDeclInitializer; no storage class or static) by
      USR before the TU is visited (coll->tentative); variable_get_
      definition takes the definition, else that, else none (Clang's
      VarDecl::getActingDefinition).                                 [DONE]
    - Run (systemd-volatile-root, libsystemd-shared-262.so, 126 s):
      exports 6960 in the binary, 6956 by Sandlion, the 4 missing ld's
      __start_/__stop_ (SYSTEMD_BUS_ERROR_MAP, SYSTEMD_OPTIONS), 0 extra;
      bindings 23 in the binary, 23 by Sandlion, name@VERSION equal both
      ways; 0 left unbound. symbols_test and gc_test to be run again (the
      tentative-definition fix changes every TU's definitions).  [VERIFIED]
    - Not modelled: an executable's exports (-E, or symbols a shared
      library it links needs), .symver (versioned definitions, exist_ver),
      --exclude-libs, -Bsymbolic.                                    [OPEN]
    - symbols_test.sh section 4: the output's dynamic symbol table (nm -D,
      the binary the linker built) against the dynamic scope: exports as
      name@@NODE both ways (expect 0 each), imports by name (beyond the
      compiler's calls and inputs outside the build).                [DONE]
      Not covered: cleanups inside statement expressions (the CFG does
      not descend into expressions); a goto's cleanup blocks take depth
      0. The CPG's calls will take implicit_call_expr as well as call.
    - db_lookup_tu_link_symbols listed as undefined names the TU itself
      defines: a shared header function's body (cg_path_get_unit, the same
      body for every TU) refers to the stub of cg_path_get_unit_full, and
      cgroup-util.c defines it. Its object has no undefined entry for it.
      Now left out of undefined (also what archive pulling reads). Fifth
      run: the Sandlion-only undefined are now only library calls the
      compiler rewrote or expanded (strstr, fputs, memcpy, abs, labs,
      strcpy, strchr, stpcpy, memset).                               [DONE]
    - __sd_dlopen_anchor_*: defined in inline asm (see 2. TG TABLES).
    Test categories: version nodes (absolute symbols), crt and
    libc_nonshared.a undefined symbols; diagnostics: builtin rows, where
    an object-only definition is declared, and for each Sandlion-only
    undefined name one TU has, the code referring to its stub (an own
    function, an initializer, or a header function with its callers,
    "(cleanup)" for a cleanup call).
    Design and steps summary: the Claude doc "Sandlion working document".
    Third and fourth runs (systemd 262.2): only the dlopen anchors among
    object-only definitions; object-only undefined are only what the
    compiler adds (__stack_chk_fail, _GLOBAL_OFFSET_TABLE_, __tls_get_addr,
    fwrite, memset, fputc); gc_test equal, 0 missing references. New
    baseline: functions 6853, symbols 5197, declarations 38166,
    source_locations 62129, trees 865826. The cfg cleanup placement is
    checked only on hand-built trees.
    gc_test.sh on the self-reference fix: equal, 0 missing references,
    the same 119 members pulled and 27 dropped; counts as the baseline
    above. 6.0 closed.
    Review of the tree (a fresh session), before 6a:
    - a header static function marked used or retain is queued as a
      referenced one (header_definition_keep) and stored once in entity
      space (tu_id NULL); nothing references it, so db_collect_garbage,
      which marks from rows with a tu_id and file-scope initializers,
      deletes it on any run that removed a TU. A fresh run has it, a run
      with removals does not. gc_test misses it: systemd's one case
      (bus_standard_errors) is a variable, stored per TU. GCC emits a copy
      per TU (static). Options: (a) store it per TU (tu_id set), as GCC
      and as header static variables, a GC root; (b) entity space with a
      functions.flags bit the GC takes as a root, never collected even
      when no TU including it is left.                 (a) [PROPOSED]
    - header static functions marked constructor or destructor are also
      emitted with no caller, but cursor_is_marked_used checks only used
      and retain (emit_attributes): they are not kept at all. Covered by
      the same choice.                                               [OPEN]
      Both deferred by the owner: he holds they need deduplication, and
      wants a review first of why GCC emits header statics nothing
      references (a use somewhere, debugging or plugins that call GCC's
      functions after loading; static makes that odd), not discounting
      GCC's reasoning.                                           [DEFERRED]
    - expr_add_cleanup_call left the addrof node's op[0] empty; a
      written &x has its operand node there (expr_set_op). Now op[0] =
      the var_ref node. Checked on libsystemd.so.0.45.0's DB (schema
      0.9.2): all 1718 implicit_call_expr have IC_CLEANUP, and each one's
      addrof op_a is its var_ref; no written addrof has op_a NULL.  [DONE]
    - db_step_done's error message names db_insert_function() for every
      caller (not made generic when the helper became shared). Now names
      db_step_done().                                                [DONE]
    - referenced_functions_collect's comment: the 5c rename turned
      "changes" into db_exec_count_changes. The same whole-word rename
      turned "build" into cfg_build (archives.c, sandlion.c, db_write.c,
      collector.h twice) and "expression" into expr_add (stmt_add's
      layout comment). All restored.                                 [DONE]
    - struct tg_input.whole_archive is set in tgs.c and never read: the
      pull reads link->whole_archive, the flag merged over every placement
      of the archive (any whole placement makes it whole). ld applies
      --whole-archive per placement, in command-line order. Which members
      end up loaded is the same either way, but the order in which
      definitions are loaded, and so which of duplicate definitions binds
      (an archive member against an earlier or later object or archive,
      weak against strong, aliases), follows the placements. Kept: the
      per-placement flag is what modelling that needs. Not modelled yet
      (weak and alias attributes are not read; 7.1 leaves several
      definitions unbound); it was not recorded as deferred.         [OPEN]
    - collector.h declares references_resolve under archives.c; it is in
      entities.c (moved there from sandlion.c, the declaration stayed at
      the end and archives.c's group was added above it). Moved to the
      entities.c group.                                              [DONE]
    - 6.2 above named the schema file by the old name; now
      db/sandlion.sql.                                               [DONE]
    - db/db_store.c (renamed db_write.c in 5e, not built) was still in
      the owner's tree: to be removed with rm (a tarball cannot delete).
                                                                     [OPEN]
6a exports: next (version scripts in the TG list, binutils 2.44 rules).

6c DYNAMIC RELOCATIONS (findings; nothing implemented)
    Sources: binutils 2.44-3 bfd/elf64-x86-64.c (elf_x86_64_scan_relocs
    2112, elf_x86_64_finish_dynamic_symbol 4657), bfd/elfxx-x86.c
    (_bfd_x86_elf_allocate_dynrelocs ~110). Checked against the built
    libsystemd-shared-262.so (readelf -rW) and the objects of its four
    archives (readelf -rW, .rela.debug* left out).
    - Shared library (-fPIC, -z now, symbols in .dynsym not protected):
        object PLT32 only              -> one JUMP_SLOT    3899 symbols
        object REX_GOTPCRELX           -> one GLOB_DAT      833
        PLT32 and REX_GOTPCRELX        -> one GLOB_DAT only  38
          (.plt.got entry: plt.offset dropped when both counts are set
          and no pointer equality, elfxx-x86.c ~110; .plt.got holds 39 =
          38 + crtbeginS's __cxa_finalize)
        R_X86_64_64 in a kept section  -> one R_X86_64_64 per slot
          (957 relocations, 219 symbols; scan_relocs 2483: for a shared
          library it goes straight to NEED_DYNAMIC_RELOCATION_P)
        64 with PLT32 / with GOTPCRELX -> both kinds        24 / 13
      Totals agree: JUMP_SLOT 3924 = 3899 + 24 + 1, GLOB_DAT 888 =
      833 + 38 + 13 + 4. Defined (exported) and undefined symbols follow
      the same rules: 3521 of the JUMP_SLOTs name the library's own
      exports (calls between its own TUs are interposable).    [VERIFIED]
    - No dynamic relocation: symbols not in .dynsym (35 PC32 against
      LOCAL __sd_dlopen_anchor_*, 34 TLSGD against non-dynamic TLS
      variables -> 34 DTPMOD64 with no symbol, __popcountdi2 and
      pthread_atfork LOCAL from libgcc/libc_nonshared); PROTECTED
      __start_/__stop_SYSTEMD_BUS_ERROR_MAP/OPTIONS (GOTPCRELX relaxed).
                                                               [VERIFIED]
    - bus_common_errors / bus_standard_errors: their only R_X86_64_64
      references are the header statics bus_*_errors_copy_N, each in its
      own .data.rel.ro section, SHF_GNU_RETAIN not set; --gc-sections
      drops them, so no dynamic relocation. Bears on the deferred header
      statics item: GCC emits them (used), ld removes them.    [VERIFIED]
    - 5 relocations come from no systemd object: GLOB_DAT
      _ITM_deregisterTMCloneTable, _ITM_registerTMCloneTable,
      __cxa_finalize, __gmon_start__ (crtbeginS.o/crti.o), JUMP_SLOT
      __register_atfork (libc_nonshared.a via pthread_atfork). Sandlion
      has no objects for the toolchain's startup files.            [OPEN]
    - Method (whole build tree): every PIE executable (182) and
      libsystemd-shared-262.so relinked here from the spec's link lines
      (Ubuntu ld 2.42) with -Wl,-t and --print-gc-sections. Each relink's
      dynamic relocations equal the built binary's, symbol by symbol and
      type by type. libshared.sym was not in the tree; SD_SHARED
      { global: *; }; reproduced the built library's .dynsym and
      relocations exactly. Object relocations counted only in loaded
      inputs (thin archive members by path) and sections ld kept,
      .debug* left out.
    - Object relocation GCC wrote, by code model (spec flags: PIC =
      -fPIC, PIE = compiler default), kept, against symbols that end up
      with a dynamic relocation:
        call to a FUNC                  PLT32           both
        FUNC address in code            REX_GOTPCRELX   both
        OBJECT access in code           REX_GOTPCRELX   PIC
                                        PC32            PIE
        address stored in data          R_X86_64_64     both
      No PC32 against a FUNC anywhere: no canonical PLT.    [VERIFIED]
    - Dynamic relocation per symbol, the same in the library and the
      executables (symbol in .dynsym, not resolved inside the output):
        GOT reference (REX_GOTPCRELX), with or without PLT32
                                        -> one GLOB_DAT, no JUMP_SLOT
        PLT32 only                      -> one JUMP_SLOT
        each kept R_X86_64_64           -> one R_X86_64_64 (723 symbols,
                                           counts equal per symbol)
      Executable only: PC32 to a library OBJECT -> one COPY; the symbol
      becomes defined in the executable. The COPY names the library's
      strong definition when the referenced name is its weak alias
      (environ -> __environ, program_invocation_short_name ->
      __progname, program_invocation_name -> __progname_full, daylight
      -> __daylight; elfxx-x86.c 3498 takes the weakdef's value,
      elflink.c 5619 makes the weakdef dynamic). A GOT reference to a
      copied symbol still gets a GLOB_DAT (3 cases, plus 1 on the weak
      alias name).
      None: defined in the executable (__start_/__stop_SYSTEMD_OPTIONS),
      PROTECTED in the library (GOTPCRELX relaxed), not in .dynsym. TLS
      in executables is local (TLSGD/TPOFF32, relaxed).      [VERIFIED]
    - Toolchain relocations, in every executable: GLOB_DAT
      __libc_start_main (Scrt1.o), __cxa_finalize, _ITM_*,
      __gmon_start__ (crtbeginS.o/crti.o); JUMP_SLOT __register_atfork in
      the 11 .standalone executables (libc_nonshared.a).           [OPEN]
    - Which AST context GCC turns into which object relocation (callee
      func_ref -> PLT32, other func_ref -> GOTPCRELX, var_ref in code ->
      by code model, initializer -> R_X86_64_64) is not checked against
      Sandlion's trees yet.                                        [OPEN]
    - Exported or imported TLS (DTPMOD64/DTPOFF64 with a symbol): none in
      this library, not checked.                                   [OPEN]

------------------------------------------------------------------------------
9. OPEN
------------------------------------------------------------------------------
- .symver in source: versioned names at the static level (stub/symbol key
  link name + version).
- Abstract functions (calls through pointers): one per pointer location or
  one per call site; abstract_function_mapping rows record how found:
  const initializer (exact), value flow, prototype match.
- PLT-like and object location tables (cross-DB).
- Version scripts in the TG list.
- Entity space GC: see 8c.
- ld defines __start_<sec> and __stop_<sec> for every input section whose
  name is a C identifier (ld/ldlang.c lang_init_start_stop); systemd's
  SYSTEMD_BUS_ERROR_MAP leaves the two unbound until section attributes
  are collected.
- A TU whose object leaves the TG (its O line gone from the list) stays in
  the TG's DB: nothing removes TUs the TG no longer has.
