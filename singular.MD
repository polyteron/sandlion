SAPLING LINKING SPECIFICATION (singular mode)
=============================================
Model: ELF/ld semantics. One DB per TG. Standard: Redwood ast.sql + Redwood
working document; departures listed at the end.
Tags: [SETTLED] decided, [PROPOSED] follows from decisions, not confirmed,
[OPEN] undecided.

Versions
  0.9.0  types + TU level: functions, variables, func_params, fields, scopes,
         declarations, stubs, symbols (link name + USR).               [SETTLED]
  0.9.x  link stage: barebear spec, TG relations, static/dynamic link,
         version scripts.                                              [SETTLED]
  1.0    statement/expression trees.                                   [SETTLED]

------------------------------------------------------------------------------
1. TERMS
------------------------------------------------------------------------------
TU     one compilation (source file + args).
TG     one build product from the barebear spec; one DB each.          [SETTLED]
         static  archive (AR target)          own module DB
         shared  shared object (CC, -shared)  soname from -Wl,-soname
         exec    executable (CC target)
       No implied TGs.
stub   functions/variables row for an extern a TU references but does not
       define (tree_id / bind_id NULL).
link name  name as the linker sees it (clang_Cursor_getMangling); differs
       from the source name under asm labels and alias.

------------------------------------------------------------------------------
2. INPUT
------------------------------------------------------------------------------
compile_commands.json -> TUs.
barebear.json         -> TGs and relations.                            [SETTLED]
  build_targets.<out>.AR { input[], output[], path, args }       static TG
  build_targets.<out>.CC { output, path, objects[], static_libs[],
                           shared_libs[], args }                 shared/exec TG
  objects.<obj>          { srcfile, output, path, template_id }  obj -> TU
  "--" separates input groups in a list; each placeholder instance in args
  (<static_libs>, <objects>) takes the list up to the next separator
  (intended separator "---"; specs on disk use "--").
  whole_archive: a <static_libs> instance between -Wl,--whole-archive and
  -Wl,--no-whole-archive in args.
  Object paths are relative to the entry's path.
  Version scripts: -Wl,--version-script=FILE in args; the file is read.

------------------------------------------------------------------------------
3. RELATIONS
------------------------------------------------------------------------------
TU -> TG   the TGs the TU's object goes into (AR input[], CC objects[]).
           A TU in several TGs is stored in each TG's DB.              [SETTLED]
TG -> TG   one relation, kind is an attribute:                         [SETTLED]
             static   consumer links an archive module (attr whole_archive)
             dynamic  consumer needs a shared TG (DT_NEEDED)
Pull set   not stored. The consumer loads the archive DB whole; its stubs
           are bound to the archive's definitions (and on through the
           archive's own stubs). The bindings are the selection.        [SETTLED]

------------------------------------------------------------------------------
4. SCOPES AND ROWS
------------------------------------------------------------------------------
Scopes: dynamic > module > tu > function > block (Redwood).
  dynamic, module  bind_id -> translation_groups
  tu               bind_id -> translation_units, parent = module
  function         parameters + outermost body locals (C11)
  block            nested blocks
Only symbols occupy module and dynamic, except elevated stubs (see 5).

functions/variables  definitions in tu scope or below, UNIQUE(scope_id, name).
declarations         one row per referenced/defined entity's declaration;
                     unreferenced declarations are not kept.            [SETTLED]
                     keyed by source location + content hash.        [PROPOSED]
symbols              external linkage only; no rows for statics.
                     name = link name, version '' unless versioned, scope_id,
                     p_entity_id (filled at static link), e_type_id,
                     e_bind_id, e_visibility_id, usr.
                     UNIQUE(name, version, scope_id).                  [SETTLED]
types                location + content hash, no scope (types design). [SETTLED]

Attributes per declaration (Redwood document, "Attributes"): visibility and
asm label exposed; weak/alias/section etc. by tokenizing the attribute
extent; through a macro by clang_getCursorPrettyPrinted; inherited from the
redeclaration's children; #pragma weak by token scan. Redeclarations of one
extern are merged in memory; the result sets the symbol's link name,
e_bind_id, e_visibility_id.                                            [SETTLED]

------------------------------------------------------------------------------
5. PHASES
------------------------------------------------------------------------------
P1  TU (compile)
    - definitions -> rows in tu scope (or below)
    - extern referenced but not defined in the TU -> stub; unresolved in the
      TU, the stub is elevated to module scope and shared by every TU of the
      TG that references it                                            [SETTLED]
    - declarations point definition_id at the stub or definition
    - symbols created by link name, unbound; unresolved ones in module scope
    - references point at the stub, or at the TU's own definition

P2  Static link (per TG, after all its TUs)
    - stub symbols bound: p_entity_id = defining row in the TG
    - references rewritten from stub to defining row; stubs stay
      (declarations point at them, they hold the declared type)
    - static archives: consumer links the archive module (TG -> TG static).
      ld rules: consumer objects first; whole_archive pulls all members;
      otherwise a member is pulled when it defines a still-undefined symbol,
      its own undefined references are added, the archive is rescanned until
      nothing new is pulled; earlier archives are not revisited unless
      grouped (--start-group/--end-group). Strong over weak; undefined weak
      allowed.
    - archive-internal references are bound at the consumer's link, not
      pre-resolved in the archive: a consumer definition of the same name
      wins (ld order).
    - hidden definitions stay in module scope
    - exports ascend to dynamic: per version script (listed names, version
      nodes, rest hidden), else every GLOBAL/WEAK default-visibility
      definition; hidden never exported
    - still-unresolved symbols ascend to dynamic

P3  Dynamic link (after all TGs)
    - unbound dynamic symbols matched against exports of needed TGs
      (TG -> TG dynamic) by link name + version
    - references to externs outside the DB keep the stub -> symbol hop
    - FUNC bindings -> PLT-like table, OBJECT bindings -> object location
      table. Form:                                                     [OPEN]
    - imports nothing exports (libc etc.) stay open
    - row ids never cross DBs; cross-DB references use TG identity
      (so_name / v_filepath) + link name + version (+ usr)             [SETTLED]

------------------------------------------------------------------------------
6. QUERIES
------------------------------------------------------------------------------
Within a DB after P2: references and calls point straight at the defining
row; caller -> callee is a direct relation.
Across DBs (shared or archive module): ref -> stub -> symbol (link name,
version) -> binding table -> target DB's defining row. Queries spanning a
program and its libraries ATTACH their DBs (SQLite default limit 10,
raisable at build time).
File identity is location + hash, valid across DBs.

------------------------------------------------------------------------------
7. DEPARTURES FROM THE REDWOOD DOCUMENT
------------------------------------------------------------------------------
- Unresolved stubs are elevated to module scope and shared within the TG
  (document: every functions/variables row sits in its TU's scope).
- Declarations keyed by location + hash, unreferenced ones dropped
  (document: one row per source occurrence).                   [PROPOSED]
- Function scope follows C11: parameters share it with the outermost body
  locals (document: separate).
- records/fields use one flags int (bit0 is_union, bit1 is_anonymous,
  bit2 is_typedef, bit3 is_cyclic) instead of records.is_union.

------------------------------------------------------------------------------
8. OPEN
------------------------------------------------------------------------------
- PLT-like and object location table form
- libtool .so/.a pairs (same sources, -fPIC -DPIC): handled as two separate
  TGs/DBs. An overlay (one body, switched between static and shared link
  semantics) is deferred, not planned for 0.9.x.                  [SETTLED]
