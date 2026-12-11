SAPLING LINKING ARCHITECTURE
============================
Scope: how Sapling creates entities per TU, groups TUs into translation groups,
links them, and resolves symbols. Model follows ELF/ld semantics; where it
departs, the reason is stated. Status tags: [SETTLED] decided, [PROPOSED] put
forward but not confirmed, [OPEN] undecided.

Versions
  0.9.0  types + TU level: functions, variables, func_params, fields, scopes,
         extern stubs, TU symbols rows (link name + USR).            [SETTLED]
  0.9.x  link stage: barebear spec input, TG relations, link pass, routing
         rows, archive pulls, version scripts.                         [SETTLED]
  1.0    statement/expression trees.                                   [SETTLED]

Standard: Redwood ast.sql + Redwood working document. Sapling stays in step
with Redwood; departures listed under DEPARTURES.

------------------------------------------------------------------------------
1. TERMS
------------------------------------------------------------------------------
TU          one compilation (source file + args). Stored once per DB.
TG          translation group = one build product from the barebear spec:
              static   archive (AR target)
              shared   shared object (CC target, -shared, soname from -Wl,-soname)
              exec     executable (CC target)
            No implied/synthetic TGs. Only what the build produces.  [SETTLED]
link step   a shared or exec TG. Archives are never linked themselves.
stub        per-TU function/variable row for an extern the TU declares but does
            not define (tree_id/bind_id NULL). References in the TU point at it.
link name   symbol name as the linker sees it (clang_Cursor_getMangling;
            differs from source name under asm labels / alias).
agglomerated mode  all TGs of a build in one DB; TUs shared between TGs are
            stored once. Sapling's mode.
singular mode      one TG per DB (Redwood's original model).

------------------------------------------------------------------------------
2. INPUT
------------------------------------------------------------------------------
compile_commands.json  -> TUs (existing Sapling path).
barebear.json (spec)   -> TGs and their relations.                    [SETTLED]
  build_targets.<out>.AR  { input[], output[], path, args }  -> static TG
  build_targets.<out>.CC  { output, path, objects[], static_libs[],
                            shared_libs[], args }           -> shared/exec TG
  objects.<obj>           { srcfile, output, path, template_id }
                            -> maps an object file back to its TU
  Input-group separator: "--" inside static_libs/objects lists. Each
  placeholder instance in args (<static_libs>, <objects>, ...) consumes the
  list up to the next separator. Specs on disk use "--" (intended "---");
  Sapling matches "--" as found.                                       [SETTLED]
  whole-archive: a static_libs instance placed between -Wl,--whole-archive and
  -Wl,--no-whole-archive in args.                                      [SETTLED]
  Object paths are relative to the entry's path; qualify with path before
  comparing.
  Version scripts: named in args (-Wl,--version-script=FILE), not expanded;
  the link stage reads the file.                                       [SETTLED]

------------------------------------------------------------------------------
3. ENTITIES AND LEVELS
------------------------------------------------------------------------------
Scopes (Redwood, 5 levels, chained by parent_id):
  dynamic   bind_id -> translation_groups   holds exports / imports of a TG
  module    bind_id -> translation_groups   holds a link step's routing rows
  tu        bind_id -> translation_units    holds the TU's definitions, stubs,
                                            TU symbols rows
  function  bind_id -> functions            parameters + outermost body locals
  block     bind_id -> tree node            nested blocks
  Function scope follows C11 in Sapling (see DEPARTURES).              [SETTLED]
  tu scope parent in agglomerated mode: a TU may belong to several TGs, so it
  has no single module parent.                                         [OPEN]

Definitions and stubs:
  Every functions/variables row sits in its TU's scope or below, stubs
  included. Key UNIQUE(scope_id, name). Externs are keyed in the tu scope,
  same as statics. One row per definition, stored once.                [SETTLED]
  Static vs extern: told apart by store class and presence of a symbols row,
  never by scope.                                                      [SETTLED]
  Store class and scope are different things.                          [SETTLED]

Symbols (one table, Redwood/ELF-style, all levels, distinguished by scope):
  columns per Redwood: name (link name), version ('' unversioned), scope_id,
  p_entity_id, e_type_id (FUNC/OBJECT), e_bind_id, e_visibility_id; + usr.
  UNIQUE(name, version, scope_id).                                     [SETTLED]
  Only external-linkage items get symbols. No rows for file- or block-scope
  statics.                                                             [SETTLED]
  Row at tu scope      = TU symbol table entry (ELF .symtab of the .o):
                         defined extern -> p_entity_id = defining row;
                         undefined     -> stub-backed, unbound.
  Row at module scope  = link step routing entry: name -> definition
                         (p_entity_id) for that link step.
  Row at dynamic scope = what crosses the TG boundary (ELF .dynsym):
                         exports and still-unresolved imports.
  TU-level rows are permanent (TUs stay in unlinked state, like archive
  members). Only link-pass working state is discarded.                 [SETTLED]

Attributes (frontend, per Redwood working document "Attributes"):
  exposed: visibility (clang_getCursorVisibility), asm label (link name).
  unexposed (weak, alias, weakref, section, ...): tokenize attribute extent.
  via macro: clang_getCursorPrettyPrinted on the declaration.
  inherited: redeclaration's attribute children.
  #pragma weak: token scan only. #pragma weak a = b: synthetic decl, not a stub.
  Results set e_bind_id (GLOBAL/WEAK) and e_visibility_id.             [SETTLED]

------------------------------------------------------------------------------
4. RELATIONS
------------------------------------------------------------------------------
R1  TU -> TG   object file placed into a TG.                           [SETTLED]
      AR input[]      : TU member of a static TG
      CC objects[]    : TU linked directly into a link step
    Many-to-many. Replaces translation_units.translation_group_id.
    Example: clonesetup-util.c -> systemd-clonesetup, systemd-clonesetup-generator.
R2  TG -> TG   one table, kind is an attribute:                        [SETTLED]
      static   link step pulls an archive     (attr: whole_archive)
      dynamic  link step needs a shared TG    (DT_NEEDED)
    Example: libsystemd.so.0 -static(whole)-> libsystemd_static.a
             libsystemd.so.0 -static-> libc-wrapper.a, libbasic.a
             systemd-clonesetup -dynamic-> libsystemd-shared-262.so
R3  Archive pull set (non-whole-archive): which members a link step actually
    pulled. Not derivable without re-running resolution.
      agglomerated: must be recorded per link step (proposed: R1 rows for the
                    consuming link step).                              [PROPOSED]
      singular:     implicit, the DB holds only pulled members.
    whole_archive links need no rows (all members).

------------------------------------------------------------------------------
5. PHASES
------------------------------------------------------------------------------
P1  TU collection (0.9.0, per compile command)
    - definitions -> functions/variables rows in tu scope (or below)
    - extern declared, not defined -> stub row in tu scope
    - every reference to an extern -> the TU's stub (or its own definition)
    - TU symbols rows at tu scope: defined externs bound (p_entity_id),
      undefined unbound
    - types per types design (location + content hash), independent of TGs
    TU data never depends on which TGs use it.

P2  Static link (0.9.x, per link step, after all TUs collected)
    Inputs, in command-line order: direct objects (R1), archives (R2 static).
    ld rules:
    - direct objects: all included.
    - archive, whole_archive: all members included.
    - archive, normal: a member is pulled when it defines a symbol that is
      undefined at that point; pulled members add their own undefined
      references; rescan the current archive until nothing new is pulled.
      Earlier archives are not revisited unless grouped
      (--start-group/--end-group).
    - resolution: strong over weak; undefined weak allowed; ELF rules.
    Output per link step:
    - module-scope symbols rows: each extern used in the link step
      -> defining row (p_entity_id)
    - R3 pull set (agglomerated)                                  [PROPOSED]
    - exports: per version script if present (names, version nodes, hides
      the rest), else every GLOBAL/WEAK default-visibility definition;
      hidden never exported. -> dynamic-scope rows with version
    - still-unresolved externs -> dynamic-scope import rows
    Archives (static TGs) get no routing rows: their externs are resolved by
    each consuming link step.                                          [SETTLED]

P3  Dynamic link (0.9.x, after all link steps)
    - each link step's dynamic imports are matched against exports of the TGs
      it needs (R2 dynamic), by link name + version.
    - FUNC bindings -> PLT-like table; OBJECT bindings -> object location
      table (GOT side). Exact form not yet designed.                   [OPEN]
    - imports nothing exports (libc etc.) stay open.
    - cross-TG references use TG identity (so_name / v_filepath) + name +
      version (+ usr), never row ids. A resolved row id may be kept as a
      same-DB cache only.                                              [SETTLED]

------------------------------------------------------------------------------
6. REFERENCE RESOLUTION BY MODE
------------------------------------------------------------------------------
singular mode
    P2 rewrites tree references from stub to defining row (as ld patches
    relocations). Stubs stay (declarations point at them). Cross-DB: stub ->
    dynamic symbol hop kept.                                           [SETTLED]
agglomerated mode (Sapling)
    References are never rewritten; they stay on the TU's stub. Resolution is
    stub -> link step's module symbol row -> definition. Reason: a TU in
    several TGs can resolve the same name to different definitions per TG;
    rewriting would bake in one TG's binding.                          [SETTLED]
    Example:
      util.c call get_name() -> stub get_name (util.c tu scope)
      TG prog_a  module row get_name -> prog_a.c's get_name()
      TG prog_b  module row get_name -> prog_b.c's get_name()

Lookup "what does this reference resolve to in link step L":
    ref -> stub (tu scope) -> symbols row (L's module scope, same link name)
        -> p_entity_id; if absent there, L's dynamic import -> P3 binding.

------------------------------------------------------------------------------
7. INVARIANTS
------------------------------------------------------------------------------
- A TU's rows are identical regardless of how many TGs use it.
- Linked state lives only in link-step rows (module/dynamic scope, P3 tables).
- No row id crosses a DB boundary; cross-TG binding is by name + version.
- File identity is location + hash (not DB row id), valid across DBs.
- Splitting agglomerated -> singular later needs no TU-level change.

------------------------------------------------------------------------------
8. DEPARTURES FROM REDWOOD DOCUMENT
------------------------------------------------------------------------------
- Redwood: tu scope parent = module; one DB per module. Sapling agglomerated:
  TU in many TGs, R1 is a relation, tu parent open.
- Redwood P2 rewrites stub refs to definitions. Sapling agglomerated keeps
  the stub hop (see 6).
- Redwood: function scope holds parameters, separate from body block. Sapling
  uses C11: parameters and outermost body locals share function scope.
- Redwood lists records.is_union as a column; Sapling uses one flags int
  (bit0 is_union, bit1 is_anonymous, bit2 is_typedef, bit3 is_cyclic).

------------------------------------------------------------------------------
9. OPEN
------------------------------------------------------------------------------
- tu scope parent in agglomerated mode.
- R3 pull-set storage (proposed: R1 rows per consuming link step).
- PLT-like and object location table form.
- libtool .so/.a pairs (same sources, -fPIC -DPIC): collapse to one TG with
  aliasing where args do not change the AST (location+hash dedups identical
  content anyway).
