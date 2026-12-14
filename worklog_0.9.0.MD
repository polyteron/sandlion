SAPLING 0.9.0 WORKLOG (Redwood copy)
====================================
Current worklog. Supersedes linking_v9x.MD (older worklog, dated reference)
wherever the two differ. Standard: Redwood ast.sql and cpg.sql; departures
are made only for cases the Redwood schema did not anticipate.
Tags: [DONE] implemented, [SETTLED] decided, not implemented, [PROPOSED] put
forward, not confirmed, [OPEN] undecided.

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
  4.1 functions: Sapling's symbols/tu_functions/calls/SRG removed; scopes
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
      their callees' declarations (callee_key: location + name, as types
      through pointers; a callee differing between TUs under one
      declaration leaves its callers matched to the first copy, accepted
      provisionally). Write order: none needed, see 6.3.           [DONE]
  6.2 expression nodes: Redwood kinds, GCC operand order (provisional),
      dtype_id (operators hold the computed type; implicit conversions on
      reference nodes), literals; expr 0x1F goes; a declaration's
      initializer inside its decl node, variables.initializer_id -> it.
      Slot table in db/sapling.sql (trees). Literal tables UNIQUE(value)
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
      assert/_unlikely_, were NULL without them). libclang limit: an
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
  8.2 pulled members only: without --whole-archive ld copies only the
      members that resolve an undefined symbol, transitively; the others
      are deleted after collection (sql_delete_tu)
Trees come before linking: static link then covers every reference in the
trees in one pass. Version labels for 6-8: open.

------------------------------------------------------------------------------
1. BUILD SPEC INPUT                                                    [DONE]
------------------------------------------------------------------------------
No JSON in Sapling or Redwood. tools/barebear_tgs.pl converts barebear.json
to a TG list (.tgs), tab separated, stand-in until the SQLite spec schema
(project.sql) is finished:
  B  base directory
  T  kind(ar|so|exe)  output  soname
  O  object  srcfile
  L  whole_archive  archive  cc_name      static input, link order
  N  library  cc_name                     DT_NEEDED, link order
Library outside the build: by cc_name (-lz, /usr/lib/.../libz.so -> z).
Sapling: -s <list> -g <TG output>; one run per TG, one DB per TG. A compile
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
dlopen (.note.dlopen, SD_ELF_NOTE_DLOPEN): own table, later.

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
types.db (db/types.sql), one per build, written by sapling -T after each
TG run (-s/-g), after the TG DB is closed:                           [DONE]
  type_index (signature, tg_id, kind, type_id): where each type is; the
    definitions stay in the TG DBs.
  build_tgs: the TGs indexed, by output as the T lines name them, each
    with its own composition signature (same recipe, over its own types)
    taken when it was indexed. Recomputed from a TG DB, a mismatch means
    that DB changed since: only that TG's part of the typespace is stale,
    so recovery is per TG, not everything. Where validation runs: OPEN.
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
           e_store_class extern, bind_id 0. An extern is not TU level: the
           stub is entity space, one row per (declaration, symbol), shared by
           every TU that references it; scope_id NULL (departure: Redwood has
           scope_id NOT NULL). name = C name, type from its declaration,
           declaration_id -> the shared declaration, symbol_id -> the
           undefined symbol in module scope (link name). lseek vs lseek64:
           different declaration and symbol, different stubs. References in
           trees point into functions/variables only (one axis). Static link
           moves references from the stub to the definition.       [SETTLED]
variables  Redwood columns. bind_id: block node that bounds an automatic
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
Sapling's USR symbols table, calls, sym_locations, srg_edges, e_sem_rel_type,
srg.c, tu_functions. The SRG stood in for missing expression trees.
Calls: trees (call node 0x72; callee func_ref 0x2A or a pointer expression),
then cpg.sql calls derived from trees, keyed by the call node (blocks split
at calls cannot tell nested calls apart: f(g(x), g(y))).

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
- Entity space is never removed when a TU is: nothing records which TUs use
  an entity-space row. Unused rows need a collection pass (like unused
  macros). A header function's skipped ranges and macro uses stay the
  storing TU's and go when it is removed.
