==============================================================================
SAPLING 0.9.0 INVENTORY (revision pass, step 5a)
==============================================================================
State of the code after step 4 (sapling-0.9.0-gc4), before any revision:
what each file does, every function with its callers, dead code and
duplication, where libclang code reaches the database, and the coding
style rules (review notes) against the code. Function names are
the ones after the renames (section 7).

------------------------------------------------------------------------------
1. FILES
------------------------------------------------------------------------------
  file             lines  does
  sapling.c         1025  main; per TU: parse, collect the TU's own and
                          referenced header functions, file-scope
                          variables and initializers; header function
                          hashing (shared bodies); the two collection
                          passes and archive member removal (8.2)
  files.c            231  CXFile -> file id and path, file origin, file
                          content hashes, the TU's inclusions (tu_files)
  tgs.c              415  TG list reading (tg_read), which compile
                          commands are the TG's (tg_wanted), TG rows
                          (tg_store)
  statements.c       395  statement nodes of a function's tree, gotos
  expressions.c      595  expression nodes, literals
  cfg.c              559  basic blocks and edges from a function's tree
  types.c           1223  types: clang type -> derived_types rows,
                          user-defined types (records, typedefs, enums)
                          with content hashes and cycles, signatures
  entities.c         578  declarations, variables, locals, symbols,
                          stubs, builtins, filling in references
  link.c             106  static link (SQL only)
  archives.c         319  archive member pulling (8.2)
  db/sql.c          1776  every prepared statement and sql_* function,
                          TU removal, typespace, GC
  include/sapling.h  528  all shared structs, enums, prototypes

------------------------------------------------------------------------------
2. FUNCTIONS
------------------------------------------------------------------------------
  name (after the renames, section 7), s(tatic) or x (extern), lines,
  callers (file:function when in another file). "itself": recursive.
  Visitors are listed under the function that passes them to
  clang_visitChildren.

sapling.c
  print_usage                        s     20  main
  path_resolve                       s     13  commands_collect, main
  args_get_hash                      s     15  tu_collect
  function_data_free                 s     11  function_collect, initializer_collect
  references_queue                   s     11  function_collect, initializer_collect
  visit_last_child                   s      6  initializer_collect
  initializer_collect                s     31  header_variable_keep, visit_tu_cursor
  callee_get_key                     s     13  body_get_hash
  body_get_hash                      s     40  function_collect
  cursor_is_in_main_file             s      9  header_variable_keep, visit_reference, visit_tu_cursor
  variable_get_definition            s     12  header_variable_keep, visit_tu_cursor
  header_variable_keep               s     29  visit_reference
  visit_reference                    s     62  function_collect, header_variable_keep, referenced_functions_collect, visit_tu_cursor
  function_collect                   s    107  referenced_functions_collect, visit_tu_cursor
  cursor_is_native                   s     18  header_variable_keep, visit_reference, visit_tu_cursor
  visit_tu_cursor                    s     23  tu_collect
  header_function_free               s      7  main
  referenced_functions_collect       s     48  tu_collect
  diagnostics_report                 s     21  tu_collect
  args_drop_warnings                 s     15  tu_collect
  tu_collect                         s     72  commands_collect
  commands_collect                   s     62  main
  archive_members_drop_unpulled      s     37  main
  tg_has_searched_archives           s     12  main
  main                               x    186  NONE

cursors.c
  cxstring_take                      x      9  sapling.c:commands_collect, sapling.c:function_collect, sapling.c:initializer_collect, types.c:enum_constant_store, types.c:field_store, types.c:record_is_typedef_named, types.c:resolve_user_defined_type, types.c:store_user_defined_type, types.c:type_walk_constant, types.c:type_walk_field, types.c:type_walk_ref, types.c:user_defined_type_walk
  visit_child                        s      6  cursor_get_children
  cursor_get_children                x      8  expressions.c:expr_add_sizeof, expressions.c:expr_add_stmt_expr, expressions.c:expr_children, statements.c:function_process_body, statements.c:stmt_add

macros.c
  macro_get_expansion_offset         x      9  expressions.c:expr_add_sizeof, expressions.c:type_ref_is_whole_operand, statements.c:stmt_for_get_parts

files.c
  cxfile_get_path                    x     32  cxfile_lookup_file_id, visit_inclusion, sapling.c:cursor_is_native, types.c:resolve_user_defined_type
  path_is_native                     x      6  file_get_origin, sapling.c:cursor_is_native
  file_get_origin                    s     13  db_resolve_file_id
  file_get_hash                      s     20  file_get_current_hash
  file_get_current_hash              x     12  db/sql.c:db_tu_is_current, visit_inclusion
  db_resolve_file_id                 s     32  cxfile_lookup_file_id, path_lookup_file_id
  cxfile_lookup_file_id              x     19  entities.c:location_resolve_id, visit_inclusion, sapling.c:callee_get_key, sapling.c:cursor_is_in_main_file, types.c:resolve_user_defined_type
  path_lookup_file_id                x      4  sapling.c:tu_collect
  visit_inclusion                    s     40  inclusions_collect
  inclusions_collect                 x      6  sapling.c:tu_collect

tgs.c
  path_canonicalize                  s     13  tg_dissolve_archive, tg_owns_command, tg_read
  tg_link_new                        s     10  tg_add_link
  tg_add_input                       s     10  tg_read
  tg_add_link                        s     20  tg_read
  tg_input_free                      s      7  tg_read
  tg_link_free                       s      8  tg_read
  tg_block_free                      s      8  tg_read
  tg_dissolve_archive                s     28  tg_read, itself
  tg_free                            x     20  sapling.c:main, tg_read
  tg_read                            x    117  sapling.c:main
  tg_owns_command                    x     35  sapling.c:commands_collect
  tg_kind_to_type                    s     10  tg_store
  tg_store                           x     40  sapling.c:main

statements.c
  tree_add_node                      x     16  expressions.c:expr_add_node, stmt_add
  stmt_for_get_parts               s     55  stmt_add
  stmt_add_children                  s      7  stmt_add
  stmt_add                           x    178  expressions.c:expr_add_stmt_expr, function_process_body, stmt_add_children, itself
  visit_label_ref                    s      9  stmt_resolve_gotos
  stmt_resolve_gotos                 s     56  function_process_body
  function_process_body              x     20  sapling.c:function_collect

expressions.c
  cxtype_get_dtype_or_none           s      6  expr_add_cast, expr_add_converted, expr_add_sizeof, expr_add_va_arg
  cxtype_is_pointer                  s      4  expr_add_binary, expr_add_member, expr_add_subscript, expr_add_unary
  expr_children                      s     15  expr_add_children, expr_add_converted
  implicit_conversion_get_child      s     12  expr_add_converted
  cursor_get_first_token             s     16  expr_add_converted, expr_add_sizeof
  type_ref_is_whole_operand          s     15  expr_add_sizeof
  string_literal_decode              s     50  string_literal_resolve
  string_literal_resolve             s     18  expr_add_literal
  literal_get_value                  s     27  expr_add_literal
  expr_add_child                     s      4  expr_add_binary, expr_add_call, expr_add_cast, expr_add_compound_literal, expr_add_conditional, expr_add_construct, expr_add_generic, expr_add_member, expr_add_noop, expr_add_paren, expr_add_sizeof, expr_add_subscript, expr_add_unary, expr_add_va_arg
  expr_set_op                        s      4  expr_add_binary, expr_add_call, expr_add_cast, expr_add_compound_literal, expr_add_conditional, expr_add_member, expr_add_paren, expr_add_sizeof, expr_add_subscript, expr_add_unary, expr_add_va_arg
  expr_set_row                       s      7  expr_add_cast, expr_add_literal, expr_add_sizeof, expr_add_va_arg
  expr_add_node                      s      4  expr_add_binary, expr_add_call, expr_add_cast, expr_add_compound_literal, expr_add_conditional, expr_add_construct, expr_add_generic, expr_add_label_addr, expr_add_literal, expr_add_member, expr_add_noop, expr_add_paren, expr_add_reference, expr_add_sizeof, expr_add_stmt_expr, expr_add_subscript, expr_add_unary, expr_add_va_arg
  expr_add_reference                 s     18  expr_add_converted
  expr_add_literal                   s     22  expr_add_converted
  expr_add_paren                     s      7  expr_add_converted
  expr_add_unary                     s     20  expr_add_converted
  expr_add_binary                    s     25  expr_add_converted
  expr_add_conditional               s      7  expr_add_converted
  expr_add_subscript                 s     11  expr_add_converted
  expr_add_member                    s      9  expr_add_converted
  expr_add_call                      s     10  expr_add_converted
  expr_add_cast                      s      8  expr_add_converted
  expr_add_compound_literal          s      7  expr_add_converted
  expr_add_construct                 s      7  expr_add_converted
  expr_add_sizeof                    s     35  expr_add_converted
  expr_add_label_addr                s      5  expr_add_converted
  expr_add_stmt_expr                 s     12  expr_add_converted
  expr_add_generic                   s      7  expr_add_converted
  expr_add_va_arg                    s      8  expr_add_converted
  expr_add_noop                      s      7  expr_add_converted
  expr_add_converted                 s    114  expr_add, expr_add_child, itself
  expr_add                           x      4  expr_add_children, sapling.c:initializer_collect, statements.c:stmt_add
  expr_add_children                  x     11  statements.c:stmt_add

cfg.c
  cfg_new_block                      s     15  cfg_build, cfg_build_case, cfg_build_do, cfg_build_for, cfg_build_function, cfg_build_if, cfg_build_switch, cfg_build_while, cfg_ensure_block, cfg_new_eval_block
  cfg_add_edge                       s     10  cfg_build, cfg_build_case, cfg_build_do, cfg_build_for, cfg_build_function, cfg_build_if, cfg_build_switch, cfg_build_while, cfg_new_eval_block
  cfg_append_node                    s     13  cfg_build, cfg_build_do, cfg_build_for, cfg_build_if, cfg_build_switch, cfg_build_while
  cfg_ensure_block                   s      4  cfg_build, cfg_build_for
  cfg_new_eval_block                 s     14  cfg_build_for, cfg_build_if, cfg_build_switch, cfg_build_while
  tree_first_child                   s      4  cfg_build, tree_get_body_child
  tree_next_child                    s      6  cfg_build, tree_get_body_child
  tree_get_body_child                s     15  cfg_build, cfg_build_case, cfg_build_do, cfg_build_for, cfg_build_switch, cfg_build_while
  cfg_build_if                       s     33  cfg_build
  cfg_build_loop_body                s     16  cfg_build_do, cfg_build_for, cfg_build_while
  cfg_build_while                    s     22  cfg_build
  cfg_build_do                       s     24  cfg_build
  cfg_build_for                      s     43  cfg_build
  cfg_build_switch                   s     34  cfg_build
  cfg_build_case                     s     21  cfg_build
  cfg_build                          s    100  cfg_build_case, cfg_build_function, cfg_build_if, cfg_build_loop_body, cfg_build_switch, itself
  cfg_prune_empty_blocks             s     73  cfg_build_function
  cfg_build_function                 x     44  sapling.c:function_collect

types.c
  user_defined_type_free             s      7  types_init
  types_init                         x     13  sapling.c:main
  types_tu_finish                    x     16  sapling.c:tu_collect
  types_free                         x     13  sapling.c:main
  builtin_get_root                   s      7  type_decompose, type_walk
  cxtype_get_qualifiers              s     15  type_decompose, type_walk
  cxtype_get_declaration             s      7  cxtype_resolve_user_defined_type, field_is_anonymous_member
  record_is_typedef_named            s     13  decl_is_untagged, store_user_defined_type
  decl_is_untagged                   s      4  resolve_user_defined_type, store_user_defined_type, type_walk_ref, user_defined_type_walk
  resolve_user_defined_type          s     53  cxtype_resolve_user_defined_type
  cxtype_resolve_user_defined_type   s     13  type_decompose, type_walk
  checksum_add_str                   s      4  checksum_add_int, dtype_get_signature, prototype_get_signature, type_walk, type_walk_constant, type_walk_field, type_walk_ref, user_defined_type_get_signature, user_defined_type_walk
  checksum_add_int                   s      6  dtype_get_signature, prototype_get_signature, type_walk, type_walk_constant, type_walk_field, type_walk_ref, user_defined_type_get_signature, user_defined_type_walk
  type_walk_ref                      s     57  type_walk
  type_walk                          s     87  type_has_cycle, type_walk_field, user_defined_type_walk, itself
  field_is_anonymous_member          s      9  field_store, type_walk_field
  type_walk_field                    s     15  user_defined_type_walk
  type_walk_constant                 s     13  user_defined_type_walk
  user_defined_type_walk             s     39  compute_type_dependencies, hash_user_defined_type, record_is_partial, type_walk_ref
  compute_type_dependencies          s     34  resolve_type_cycle_info, type_walk_ref
  hash_user_defined_type             s     17  store_user_defined_type, type_walk_ref
  resolve_type_cycle_info            s      8  store_user_defined_type
  record_is_partial                  s      7  store_user_defined_type
  type_has_cycle                     s      7  field_store
  field_store                        s     21  store_user_defined_type
  enum_constant_store                s     12  store_user_defined_type
  typedef_store                      s     39  store_user_defined_type
  signature_finish                   x     13  db/sql.c:typespace_get_composition_signature, dtype_get_signature, prototype_get_signature, user_defined_type_get_signature
  root_of_user_defined_type          s     13  tu_types_record, type_decompose, user_defined_type_get_signature
  user_defined_type_get_signature    s     10  store_user_defined_type
  tu_types_record                    s      9  store_user_defined_type
  store_user_defined_type            s     56  type_decompose
  prototype_get_signature            s     11  prototype_resolve_id
  prototype_resolve_id               s     45  type_decompose
  type_decompose                     s     91  get_dtype_from_cxtype, store_user_defined_type, typedef_store
  dtype_lookup_id                    s     19  dtype_store
  dtype_get_signature                s     15  dtype_store
  dtype_store                        s     39  get_dtype_from_cxtype, typedef_store
  get_dtype_from_cxtype              x     21  entities.c:references_resolve, expressions.c:cxtype_get_dtype_or_none, field_store, get_dtype_from_decl, prototype_resolve_id, typedef_store
  get_dtype_from_decl                x      7  entities.c:builtin_collect, entities.c:stub_collect, entities.c:variable_collect, sapling.c:function_collect

entities.c
  location_resolve_id                s     11  decl_add, shared_function_resolve_declaration, stub_collect, variable_collect
  decl_add                           x     10  shared_function_resolve_declaration, stub_collect, variable_collect, sapling.c:function_collect
  cursor_get_store_class             x      9  stub_collect, variable_collect, visit_local
  variable_collect                   x     27  visit_local, sapling.c:header_variable_keep, sapling.c:visit_tu_cursor
  shared_function_resolve_declaration x     13  sapling.c:function_collect
  visit_var_decl                     s      9  decl_stmt_has_variable
  decl_stmt_has_variable             s      8  locals_collect
  visit_local                        s     21  locals_collect
  locals_collect                     x     66  sapling.c:function_collect
  cursor_get_link_name               s     16  stub_collect, symbol_define
  cursor_get_symbol_type             s     10  stub_collect, symbol_define
  cursor_get_symbol_visibility       s      6  stub_collect, symbol_define
  symbol_define                      x     16  sapling.c:function_collect, sapling.c:visit_tu_cursor
  stub_collect                       x     59  reference_resolve_row
  row_record                         x     10  builtin_collect, stub_collect, visit_local, sapling.c:function_collect, sapling.c:header_variable_keep, sapling.c:visit_tu_cursor
  row_lookup                         x     15  builtin_collect, reference_resolve_row, stub_collect
  visit_field                        s     12  references_resolve
  cursor_is_builtin                  x     19  reference_resolve_row, stub_collect
  builtin_collect                    s     22  reference_resolve_row
  reference_resolve_row              s     23  references_resolve
  references_resolve                 x     37  sapling.c:tu_collect

link.c
  db_exec_count_changes              s      7  link_static
  link_static                        x     70  sapling.c:main

archives.c
  archive_member_free                x     13  archive_load_members, sapling.c:archive_members_drop_unpulled
  archive_free                       s      7  archives_pull_members
  archive_load_members               s     22  archives_pull_members
  link_state_add_member              s     18  archive_search, archives_pull_members
  archive_member_is_wanted           s     14  archive_search
  archive_search                     s     22  archives_pull_members
  archive_is_whole                   x     17  sapling.c:archive_members_drop_unpulled, sapling.c:commands_collect
  archives_pull_members              x    126  sapling.c:main

db/sql.c
  db_exec                            x     12  db_clear_tg_links, db_collect_garbage, db_create_tables, db_delete_tu, db_gc_step, db_open_schema, db_store_typespace, typespace_fill, link.c:db_exec_count_changes, link.c:link_static, sapling.c:archive_members_drop_unpulled, sapling.c:tu_collect, tgs.c:tg_store
  db_create_tables                   s      8  db_open_schema
  db_open_schema                     s     50  db_open, db_open_types
  db_open                            x      4  sapling.c:main
  db_open_types                      x      4  sapling.c:main
  db_check_version                   s     27  db_open_schema
  db_prepare_statement               s      9  db_delete_tu, db_get_next_node_id, db_prepare, db_store_typespace, typespace_fill, typespace_get_composition_signature, typespace_store_signature
  db_prepare                         x    160  sapling.c:main
  db_finalize                        x      9  sapling.c:main
  db_get_next_node_id                x     15  sapling.c:main
  blob_is_equal                      s     10  db_tu_is_current
  db_tu_is_current                   x     32  sapling.c:tu_collect
  db_delete_tu                       x     80  sapling.c:archive_members_drop_unpulled, sapling.c:tu_collect
  db_insert_tu                       x     25  sapling.c:tu_collect
  db_bind_id                         s      9  db_insert_declaration, db_insert_function, db_insert_nodes, db_insert_stub_function, db_insert_tu, db_insert_variable, db_lookup_archive_members, db_lookup_stub, db_resolve_scope, db_resolve_symbol
  db_step_done                       s     12  db_delete_tu, db_insert_body, db_insert_enum_constant, db_insert_field, db_insert_function, db_insert_nodes, db_insert_param, db_insert_tg_needed, db_insert_tg_static, db_insert_tu_type, db_insert_type_signature, db_resolve_derived_type, db_resolve_prototype, db_set_declaration_definition, db_set_entity_symbol, db_set_function_declaration, db_set_typedef, db_step_insert
  db_insert_nodes                    x     30  db_insert_function, sapling.c:initializer_collect
  db_insert_function                 x     57  sapling.c:function_collect
  db_lookup_body                     x      6  sapling.c:function_collect
  db_insert_body                     x      7  sapling.c:function_collect
  db_insert_param                    x     11  sapling.c:function_collect
  db_resolve_scope                   x     17  entities.c:locals_collect, sapling.c:function_collect, sapling.c:main, sapling.c:tu_collect
  db_resolve_location                x     17  entities.c:location_resolve_id
  db_insert_declaration              x     12  entities.c:decl_add
  db_set_declaration_definition      x      7  entities.c:stub_collect, entities.c:variable_collect
  db_set_function_declaration        x      7  sapling.c:function_collect
  db_insert_variable                 x     15  entities.c:stub_collect, entities.c:variable_collect
  db_lookup_user_defined_type_of_dtype x     10  entities.c:references_resolve
  db_lookup_enum_constant            x      9  entities.c:references_resolve
  db_set_reference                   x     20  entities.c:references_resolve
  db_set_initializer                 x     11  sapling.c:initializer_collect
  db_resolve_literal                 x     12  expressions.c:string_literal_resolve
  db_resolve_symbol                  x     19  entities.c:stub_collect, entities.c:symbol_define
  db_set_entity_symbol               x      9  entities.c:stub_collect, entities.c:symbol_define
  db_lookup_stub                     x     10  entities.c:stub_collect
  db_insert_stub_function            x     13  entities.c:builtin_collect, entities.c:stub_collect
  db_lookup_builtin                  x     12  entities.c:builtin_collect
  db_lookup_shared_var_decl          x     10  entities.c:variable_collect
  db_lookup_shared_func_decl         x     14  entities.c:shared_function_resolve_declaration
  db_lookup_prototype_of_dtype       x      9  entities.c:builtin_collect, entities.c:stub_collect, sapling.c:function_collect
  db_bind_blob                       s      7  db_resolve_derived_type, db_resolve_prototype, db_set_typedef
  db_step_find                       s     11  db_lookup_body, db_lookup_builtin, db_lookup_enum_constant, db_lookup_prototype_of_dtype, db_lookup_shared_func_decl, db_lookup_shared_var_decl, db_lookup_stub, db_lookup_user_defined_type, db_lookup_user_defined_type_of_dtype, db_resolve_derived_type, db_resolve_literal, db_resolve_location, db_resolve_prototype, db_resolve_scope, db_resolve_symbol, db_resolve_tg_row, db_resolve_type_derivative, typespace_fill
  db_bind_text_or_null               s      7  db_insert_param, db_resolve_tg_row
  db_step_insert                     s      7  db_insert_declaration, db_insert_enum, db_insert_record, db_insert_stub_function, db_insert_typedef, db_insert_variable, db_resolve_derived_type, db_resolve_literal, db_resolve_location, db_resolve_prototype, db_resolve_scope, db_resolve_symbol, db_resolve_tg_row, db_resolve_type_derivative
  db_resolve_type_derivative         x     15  types.c:dtype_lookup_id
  db_resolve_derived_type            x     30  types.c:dtype_store
  db_resolve_prototype               x     25  types.c:prototype_resolve_id
  db_lookup_user_defined_type        x      9  types.c:store_user_defined_type
  db_insert_record                   x     18  types.c:store_user_defined_type
  db_insert_field                    x     26  types.c:field_store
  db_insert_typedef                  x     13  types.c:store_user_defined_type
  db_set_typedef                     x     10  types.c:typedef_store
  db_insert_enum                     x     14  types.c:store_user_defined_type
  db_insert_enum_constant            x     10  types.c:enum_constant_store
  db_insert_tu_type                  x     10  types.c:tu_types_record
  db_insert_type_signature           x     10  types.c:dtype_get_signature, types.c:prototype_get_signature, types.c:user_defined_type_get_signature
  db_lookup_type_signature           x     14  types.c:dtype_get_signature, types.c:prototype_get_signature
  db_set_meta_tg                     x     37  tgs.c:tg_store
  db_resolve_tg_row                  x     17  tgs.c:tg_store
  db_clear_tg_links                  x      9  tgs.c:tg_store
  db_insert_tg_static                x     11  tgs.c:tg_store
  db_insert_tg_needed                x     10  tgs.c:tg_store
  typespace_get_composition_signature s     35  typespace_store_signature
  typespace_store_signature          s     27  typespace_fill
  typespace_fill                     s     82  db_store_typespace
  db_store_typespace                 x     30  sapling.c:main
  db_lookup_archive_members          x     25  archives.c:archive_load_members, sapling.c:archive_members_drop_unpulled
  db_lookup_tu_link_symbols          x     57  archives.c:archive_load_members, archives.c:archives_pull_members
  db_lookup_tu_of_source             x     20  archives.c:archives_pull_members
  db_gc_step                         s      9  db_collect_garbage
  db_collect_garbage                 x    105  sapling.c:main

------------------------------------------------------------------------------
3. DEAD CODE AND DUPLICATION
------------------------------------------------------------------------------
Dead code: none; every function has a caller.
Duplication found in 5a (all merged in 5d, section 7):
  macro_get_expansion_offset
      statements.c and expressions.c, identical (static in both)
  visit_child
      statements.c and expressions.c: append every child to a GArray;
      cursor_get_children (statements.c) is the first half of
      cursor_get_expression_children (expressions.c)
  cxstring_take
      sapling.c and types.c: CXString -> g_strdup'd copy, disposing the
      CXString; the types.c one maps NULL to ""
  hash_add_str/hash_add_int and signature_add_str/signature_add_int
      types.c: the same two functions, one taking struct walk *, the other
      the GChecksum * it holds
Before the renames the function names type_id, prototype_id and
store_class were also parameter and variable names (db/sql.c, entities.c,
sapling.c); the functions are now get_dtype_from_cxtype,
prototype_resolve_id and cursor_get_store_class.
------------------------------------------------------------------------------
4. LAYERING: libclang code reaching the database
------------------------------------------------------------------------------
The design (review notes): libclang -> intern/store layer (deduplicated
structures for the build's lifetime, ids written back once stored) ->
db_* interface layer. Today every libclang file calls the DB directly:
  file            sql_* calls  sqlite3_* calls  SQL text
  sapling.c            28             2          BEGIN/COMMIT/ROLLBACK
  entities.c           25             0
  types.c              16             0
  tgs.c                11             0          BEGIN/COMMIT/ROLLBACK
  files.c               0            24          (prepared in db/sql.c,
                                                  stepped and bound here)
  link.c                4             5          every statement of the
                                                  static link
  archives.c            4             4          opens archive DBs
  expressions.c         2             0
Mixed purposes the review named, confirmed:
  types.c prototype_get_signature, dtype_get_signature, user_defined_type_get_signature compute a
    signature and insert it (db_insert_type_signature)
  files.c file_get_current_hash and db_resolve_file_id look up and insert
  db/sql.c typespace_get_composition_signature calls types.c signature_finish (the DB
    layer calling back into types)
Interned structures that exist: types.c struct type_state (user-defined
types by key and by declaration, per TU, ids once stored); sapling.c
header_fns, queued, pending; entities.c rows (row_record/row_lookup,
"U:"/"S:"/"B:"); files.c file_ids, tu_file_ids, file_hashes. Each is
filled from libclang and stored by its own caller.

------------------------------------------------------------------------------
5. CODING STYLE RULES AGAINST THE CODE
------------------------------------------------------------------------------
Found in 5a, and what 5b did:
  rule (review notes)              5a                       5b
  1 braceless if/else/for/while    114 bodies not followed  an empty line after each
    body followed by an empty      by one                   (104; the rest were
    line                                                    restructured)
  2 long long                      16                       long (64-bit on LP64)
  3 single-character variable      10 files                 named by purpose (walk,
    names (not i j k n)                                     udt, type, dtype, link,
                                                            canon, str, value, ...)
  4 switch instead of if/else-if   19                       if/else-if cascades or
                                                            tables; two stay: see
                                                            below
  5 one-line case statements       95                       none left
  lookup tables as designated-     builtin_get_root,        builtin_roots and
    initializer arrays             binary/unary operator    complex_roots (BUILTIN_ROOT),
                                   kinds, store class,      binary_tree_kinds and
                                   visibility               unary_tree_kinds
                                                            (BINARY_TREE_KIND,
                                                            UNARY_TREE_KIND),
                                                            store_classes,
                                                            symbol_visibilities,
                                                            simple_escapes
  whole function as one return     root_of_user_defined_    statements
    expression                     type, cxtype_get_
                                   qualifiers
Row 4 superseded in 5d: the rule is against case bodies full of
statements, not against switch. Every dispatch on one value is a switch
whose cases only hand off (a call, an assignment or a return); branches
with real work are functions of their own (the worklog's 5d list):
cfg_build, stmt_add, expr_add_converted, archives_pull_members,
type_walk_ref, type_walk, user_defined_type_walk, store_user_defined_type,
type_decompose, cxtype_resolve_user_defined_type, expr_add_reference,
expr_add_literal, the getopt loop. The function table in section 2 predates
these breakouts.

------------------------------------------------------------------------------
6. REVIEW NOTES: WHAT EACH NAMED FUNCTION DOES
------------------------------------------------------------------------------
New names (old in parentheses), what the function does now.
types.c
  struct user_defined_type (struct named)
      a user-defined type of the TU: record, typedef or enum, with its key,
      content hash, SCC data and stored id
  types_tu_finish (types_tu_done)
      ends a TU: commits or drops the TU's types
  builtin_get_root (root_of_builtin)
      switch: clang builtin type kind -> root_types id; to become a
      designated-initializer table
  resolve_user_defined_type (named_for)
      the TU's struct user_defined_type for a record/typedef/enum
      declaration, made on first sight
  cxtype_resolve_user_defined_type (named_of_type)
      switch on a clang type: record, enum or typedef -> the above, else
      NULL; the notes fold it into resolve_user_defined_type
  hash_add_str, hash_add_int (hash_str, hash_int)
      feed the content hash (struct walk)
  signature_add_str, signature_add_int (sig_str, sig_int)
      feed type signatures (type_signatures: type identity across DBs,
      worklog 3); the same two functions as hash_add_*
  compute_type_dependencies (tarjan)
      Tarjan's SCC over user-defined types (cycles through pointers)
  hash_user_defined_type (named_hash)
      content hash of a user-defined type
  resolve_type_cycle_info (named_scc)
      hashes and stores one SCC
  record_is_partial (record_partial)
      whether a record is incomplete in the TU
  type_has_cycle (type_reaches)
      whether a field's type leads back into its record's SCC
  root_of_user_defined_type (named_root)
      root_types id of a user-defined type's kind
  store_user_defined_type (store_named)
      stores a user-defined type (switch on kind)
  prototype_get_signature, dtype_get_signature (proto_signature,
  dtype_signature)
      compute a signature and insert it
  type_decompose (peel_type)
      a clang type into root + derivation chain, stored
  dtype_lookup_id (derivative_id)
      type_derivatives row of a derivation step
  get_dtype_from_cxtype (type_id)
      derived_types id of a clang type
  get_dtype_from_decl (type_of_decl)
      derived_types id of a declaration's type
statements.c
  macro_get_expansion_offset (expansion_offset)
      file offset of a location after macro expansion; stmt_for_get_parts
      and expressions.c's type_ref_is_whole_operand compare token positions
      with it; nothing macro-related is collected
  stmt_for_get_parts (for_child_roles)
      which part of a for header (init, cond, incr, body) each child is:
      libclang gives the children without their roles; it reads the ';'
      and ')' tokens
  stmt_add (build_statement)
      statement nodes (switch on cursor kind)
  function_process_body (build_function_tree)
      a function body's tree
expressions.c
  cxtype_get_dtype_or_none (type_or_none)
      get_dtype_from_cxtype, with NONE for an invalid or unsupported type
  cxtype_is_pointer (is_pointer)
      whether a clang type is a pointer
  implicit_conversion_get_child (implicit_child)
      the child of an implicit conversion (an UnexposedExpr with one child
      of the same extent)
  cursor_get_first_token (first_token)
      tells sizeof from _Alignof/__alignof__ (UnaryExpr) and finds
      __builtin_va_arg (UnexposedExpr); libclang gives neither
  type_ref_is_whole_operand (whole_operand)
      whether a type reference is all of a sizeof/alignof operand (by
      token position)
  binary_op_to_tree_kind, unary_op_to_tree_kind (binary_kind, unary_kind)
      switch: clang operator kind -> tree kind; to become designated-
      initializer tables
  string_literal_decode (string_bytes)
      the bytes of a string literal from its spelling: escapes decoded,
      concatenation joined. Clang decodes them (StringLiteral::getBytes in
      the C++ API) but libclang's C API gives only the spelling, and
      clang_Cursor_Evaluate gave no result for string literals
  expr_add (expression)
      one switch over every expression cursor kind
  expr_add (add_expression)
      expr_add with no conversion type
  expr_add_children (add_expressions_within)
      the expression children of a cursor libclang does not expose, each
      a node
cursor_get_first_token, stmt_for_get_parts and type_ref_is_whole_operand
tokenize for information libclang's C API does not give; not left over
from the old Sapling.
files.c
  cxfile_get_path (cxfile_path)        resolved path of a CXFile
  file_get_origin (file_origin)        native/compiler/system/extern
  file_get_hash (hash_file)            SHA1 of a file's content
  file_get_current_hash (file_current_hash)
      a file's hash this run, cached (no insert)
  db_resolve_file_id (file_id_lookup)  file id by path: cache, select,
                                       insert
  cxfile_lookup_file_id (file_id_for)  file id of a CXFile (per-TU cache)
  path_lookup_file_id (file_id_for_path)
      file id of a path: the TU's own source, which has no CXFile before
      parsing
entities.c: renamed by the same rules (section 7).
------------------------------------------------------------------------------
7. RENAMES (step 5c)
------------------------------------------------------------------------------
Old name -> new name, by file. Rules: an action names what it does, an
interrogative what it figures out (is_, has_); a domain prefix says where
it belongs (types_, dtype_, cxtype_, file_, cxfile_, tg_, cfg_, tree_,
statement_, expression_, archive_, link_, db_); visitors (callbacks) are
visit_<what>; the names the review notes gave are used as given. db_*
is the database layer (was sql_*); functions doing SQL outside db/sql.c
got db_ names (db_resolve_file_id, db_exec_count_changes) and move in
5d. Types: struct named -> struct user_defined_type (enum
user_defined_type_kind, UDT_record/typedef/enum); struct sql_statements
-> struct db_statements.

sapling.c
  usage                            -> print_usage
  resolve_path                     -> path_resolve
  hash_arguments                   -> args_get_hash
  cx_strdup                        -> cxstring_take
  free_function_data               -> function_data_free
  queue_references                 -> references_queue
  last_child_visitor               -> visit_last_child
  collect_initializer              -> initializer_collect
  callee_key                       -> callee_get_key
  hash_body                        -> body_get_hash
  in_main_file                     -> cursor_is_in_main_file
  variable_definition              -> variable_get_definition
  keep_header_variable             -> header_variable_keep
  reference_visitor                -> visit_reference
  collect_function                 -> function_collect
  tu_visitor                       -> visit_tu_cursor
  free_header_fn                   -> header_function_free
  collect_referenced               -> referenced_functions_collect
  report_diagnostics               -> diagnostics_report
  args_without_warnings            -> args_drop_warnings
  collect_tu                       -> tu_collect
  collect_commands                 -> commands_collect
  drop_unpulled                    -> archive_members_drop_unpulled
  tg_searches_archives             -> tg_has_searched_archives
  archives_is_whole                -> archive_is_whole
  sql_tu_is_current                -> db_tu_is_current
  sql_insert_nodes                 -> db_insert_nodes

files.c
  cxfile_path                      -> cxfile_get_path
  file_origin                      -> file_get_origin
  hash_file                        -> file_get_hash
  file_current_hash                -> file_get_current_hash
  file_id_lookup                   -> db_resolve_file_id
  file_id_for                      -> cxfile_lookup_file_id
  file_id_for_path                 -> path_lookup_file_id
  inclusion_visitor                -> visit_inclusion
  collect_inclusions               -> inclusions_collect

tgs.c
  canon_path                       -> path_canonicalize
  new_link                         -> tg_link_new
  add_input                        -> tg_add_input
  add_link                         -> tg_add_link
  free_input                       -> tg_input_free
  free_link                        -> tg_link_free
  free_block                       -> tg_block_free
  dissolve                         -> tg_dissolve_archive
  tg_wanted                        -> tg_owns_command
  tg_type                          -> tg_kind_to_type
  sql_meta_tg                      -> db_set_meta_tg
  sql_clear_tg_links               -> db_clear_tg_links

statements.c
  add_node                         -> tree_add_node
  children_visitor                 -> visit_child
  cursor_children                  -> cursor_get_children
  expansion_offset                 -> macro_get_expansion_offset
  for_child_roles                  -> stmt_for_get_parts
  build_children                   -> stmt_add_children
  build_statement                  -> stmt_add
  label_ref_visitor                -> visit_label_ref
  resolve_gotos                    -> stmt_resolve_gotos
  build_function_tree              -> function_process_body

expressions.c
  expansion_offset                 -> macro_get_expansion_offset
  type_or_none                     -> cxtype_get_dtype_or_none
  is_pointer                       -> cxtype_is_pointer
  expr_children_visitor            -> visit_child
  expr_children                    -> cursor_get_expression_children
  implicit_child                   -> implicit_conversion_get_child
  first_token                      -> cursor_get_first_token
  whole_operand                    -> type_ref_is_whole_operand
  binary_kind                      -> binary_op_to_tree_kind
  unary_kind                       -> unary_op_to_tree_kind
  string_bytes                     -> string_literal_decode
  string_literal                   -> string_literal_resolve
  literal_value                    -> literal_get_value
  expression                       -> expr_add
  add_expression                   -> expr_add
  add_expressions_within           -> expr_add_children

cfg.c
  new_block                        -> cfg_new_block
  add_edge                         -> cfg_add_edge
  append_node                      -> cfg_append_node
  ensure_block                     -> cfg_ensure_block
  eval_block                       -> cfg_new_eval_block
  first_child                      -> tree_first_child
  next_child                       -> tree_next_child
  body_child                       -> tree_get_body_child
  build_if                         -> cfg_build_if
  build_loop_body                  -> cfg_build_loop_body
  build_while                      -> cfg_build_while
  build_do                         -> cfg_build_do
  build_for                        -> cfg_build_for
  build_switch                     -> cfg_build_switch
  build_case                       -> cfg_build_case
  build                            -> cfg_build
  prune_empty_blocks               -> cfg_prune_empty_blocks
  build_function_cfg               -> cfg_build_function

types.c
  cx_take                          -> cxstring_take
  free_named                       -> user_defined_type_free
  types_tu_done                    -> types_tu_finish
  root_of_builtin                  -> builtin_get_root
  type_quals                       -> cxtype_get_qualifiers
  type_decl                        -> cxtype_get_declaration
  typedef_named                    -> record_is_typedef_named
  untagged                         -> decl_is_untagged
  named_for                        -> resolve_user_defined_type
  named_of_type                    -> cxtype_resolve_user_defined_type
  hash_str                         -> hash_add_str
  hash_int                         -> hash_add_int
  walk_ref                         -> type_walk_ref
  walk_type                        -> type_walk
  anonymous_member                 -> field_is_anonymous_member
  walk_field                       -> type_walk_field
  walk_constant                    -> type_walk_constant
  walk_named                       -> user_defined_type_walk
  tarjan                           -> compute_type_dependencies
  named_hash                       -> hash_user_defined_type
  named_scc                        -> resolve_type_cycle_info
  record_partial                   -> record_is_partial
  type_reaches                     -> type_has_cycle
  store_field                      -> field_store
  store_constant                   -> enum_constant_store
  store_typedef                    -> typedef_store
  sig_str                          -> signature_add_str
  sig_int                          -> signature_add_int
  sig_done                         -> signature_finish
  named_root                       -> root_of_user_defined_type
  named_signature                  -> user_defined_type_get_signature
  tu_saw                           -> tu_types_record
  store_named                      -> store_user_defined_type
  proto_signature                  -> prototype_get_signature
  prototype_id                     -> prototype_resolve_id
  peel_type                        -> type_decompose
  derivative_id                    -> dtype_lookup_id
  dtype_signature                  -> dtype_get_signature
  store_dtype                      -> dtype_store
  type_id                          -> get_dtype_from_cxtype
  type_of_decl                     -> get_dtype_from_decl

entities.c
  location_of                      -> location_resolve_id
  declare                          -> decl_add
  store_class                      -> cursor_get_store_class
  collect_variable                 -> variable_collect
  shared_function_declaration      -> shared_function_resolve_declaration
  var_visitor                      -> visit_var_decl
  decl_binds                       -> decl_stmt_has_variable
  local_visitor                    -> visit_local
  collect_locals                   -> locals_collect
  link_name                        -> cursor_get_link_name
  symbol_type                      -> cursor_get_symbol_type
  symbol_visibility                -> cursor_get_symbol_visibility
  define_symbol                    -> symbol_define
  collect_stub                     -> stub_collect
  field_visitor                    -> visit_field
  is_builtin                       -> cursor_is_builtin
  collect_builtin                  -> builtin_collect
  reference_row                    -> reference_resolve_row
  resolve_references               -> references_resolve

link.c
  changes                          -> db_exec_count_changes
  static_link                      -> link_static

archives.c
  archives_free_member             -> archive_member_free
  free_archive                     -> archive_free
  archive_load                     -> archive_load_members
  member_add                       -> link_state_add_member
  member_is_wanted                 -> archive_member_is_wanted
  archives_is_whole                -> archive_is_whole
  archives_pull                    -> archives_pull_members
  sql_archive_members              -> db_lookup_archive_members
  sql_tu_link_symbols              -> db_lookup_tu_link_symbols

db/sql.c
  sql_exec                         -> db_exec
  sql_mk_tables                    -> db_create_tables
  db_open                          -> db_open_schema
  sql_db_open                      -> db_open
  sql_types_db_open                -> db_open_types
  sql_check_version                -> db_check_version
  prepare                          -> db_prepare_statement
  sql_prepare                      -> db_prepare
  sql_finalize                     -> db_finalize
  sql_next_node_id                 -> db_get_next_node_id
  blob_equal                       -> blob_is_equal
  sql_tu_is_current                -> db_tu_is_current
  sql_delete_tu                    -> db_delete_tu
  sql_insert_tu                    -> db_insert_tu
  bind_id                          -> db_bind_id
  step_done                        -> db_step_done
  sql_insert_nodes                 -> db_insert_nodes
  sql_insert_function              -> db_insert_function
  sql_find_body                    -> db_lookup_body
  sql_insert_body                  -> db_insert_body
  sql_insert_param                 -> db_insert_param
  sql_scope                        -> db_resolve_scope
  sql_location                     -> db_resolve_location
  sql_insert_declaration           -> db_insert_declaration
  sql_set_declaration_definition   -> db_set_declaration_definition
  sql_set_function_declaration     -> db_set_function_declaration
  sql_insert_variable              -> db_insert_variable
  sql_named_of_dtype               -> db_lookup_user_defined_type_of_dtype
  sql_enum_constant                -> db_lookup_enum_constant
  sql_set_reference                -> db_set_reference
  sql_set_initializer              -> db_set_initializer
  sql_literal                      -> db_resolve_literal
  sql_symbol                       -> db_resolve_symbol
  sql_set_entity_symbol            -> db_set_entity_symbol
  sql_find_stub                    -> db_lookup_stub
  sql_insert_stub_function         -> db_insert_stub_function
  sql_find_builtin                 -> db_lookup_builtin
  sql_find_shared_var_decl         -> db_lookup_shared_var_decl
  sql_find_shared_func_decl        -> db_lookup_shared_func_decl
  sql_prototype_of                 -> db_lookup_prototype_of_dtype
  bind_blob                        -> db_bind_blob
  step_find                        -> db_step_find
  bind_text_or_null                -> db_bind_text_or_null
  step_insert                      -> db_step_insert
  sql_type_derivative              -> db_resolve_type_derivative
  sql_derived_type                 -> db_resolve_derived_type
  sql_prototype                    -> db_resolve_prototype
  sql_find_named                   -> db_lookup_user_defined_type
  sql_insert_record                -> db_insert_record
  sql_insert_field                 -> db_insert_field
  sql_insert_typedef               -> db_insert_typedef
  sql_set_typedef                  -> db_set_typedef
  sql_insert_enum                  -> db_insert_enum
  sql_insert_enum_constant         -> db_insert_enum_constant
  sql_insert_tu_type               -> db_insert_tu_type
  sql_insert_type_signature        -> db_insert_type_signature
  sql_type_signature               -> db_lookup_type_signature
  sql_meta_tg                      -> db_set_meta_tg
  sql_tg_row                       -> db_resolve_tg_row
  sql_clear_tg_links               -> db_clear_tg_links
  sql_insert_tg_static             -> db_insert_tg_static
  sql_insert_tg_needed             -> db_insert_tg_needed
  composition_signature            -> typespace_get_composition_signature
  store_signature                  -> typespace_store_signature
  sql_typespace_store              -> db_store_typespace
  sql_archive_members              -> db_lookup_archive_members
  sql_tu_link_symbols              -> db_lookup_tu_link_symbols
  sql_tu_of_source                 -> db_lookup_tu_of_source
  gc_step                          -> db_gc_step
  sql_collect_garbage              -> db_collect_garbage

5d (after the first map above)
  expressions.c: expression_process's switch broken out, one function per
  node kind, expr_add_<kind> (the tree-node rule: (decl|stmt|expr)_add_<x>,
  as in bonsai), taking a struct expr_ctx; expr_add_converted dispatches
  (a switch), expr_add has no conversion
    expression_process            -> expr_add_converted (dispatch)
    expression_add                -> expr_add
    expression_process_subtree    -> expr_add_children
    cursor_get_expression_children -> expr_children
  statements.c
    statement_process             -> stmt_add
    statement_process_children    -> stmt_add_children
    for_stmt_get_child_roles      -> stmt_for_get_parts
    gotos_resolve                 -> stmt_resolve_gotos
  entities.c
    declaration_add               -> decl_add
  merged into cursors.c: cxstring_take (sapling.c, types.c), visit_child
    and cursor_get_children (statements.c, expressions.c)
  moved to macros.c: macro_get_expansion_offset (statements.c,
    expressions.c)
  types.c: hash_add_str/int and signature_add_str/int -> checksum_add_str,
    checksum_add_int

------------------------------------------------------------------------------
8. DB LAYER AND RENAME (step 5d)
------------------------------------------------------------------------------
The project is Sandlion (was Sapling): binary sandlion (default database
./sandlion.db), sapling.c -> sandlion.c, include/sapling.h ->
include/collector.h, db/sapling.sql -> db/sandlion.sql (schema.h's array
sandlion_sql). Sections 1-7 are the state before 5d and keep the old names.

db/sql.c is split; db/ holds every SQL statement and sqlite3_* call but
those of holding/. The db layer calls nothing in the collector (only
SQLite, GLib, libc).
  file               lines  does
  db/db.c              154  connections (db_open_readonly, db_close),
                            transactions (db_begin, db_commit,
                            db_rollback), db_exec, and the helpers the
                            db files share: db_prepare_statement,
                            db_bind_*, db_step_*
  db/db_schema.c       134  db_open (TG database), db_open_types
                            (types.db): made from the schema when new,
                            schema version checked when not
  db/db_write.c       1574  (5e: was db_store.c) the collector's writes and the lookups it
                            makes while writing: statement set
                            (db_prepare, db_finalize), files, TUs,
                            trees, entities, types, signatures, TG rows,
                            types.db index, TU removal, GC
  db/db_read.c         147  consumer reads: db_lookup_archive_members,
                            db_lookup_tu_link_symbols,
                            db_lookup_tu_of_source, archive_member_free
  db/db_link.c         114  consumer link writes: db_link_undo,
                            db_link_bind_symbols,
                            db_link_function_references,
                            db_link_variable_references,
                            db_count_multiply_defined
  db/sandlion.h         39  the consumer interface: db.c's connections
                            and transactions, db_read.c, db_link.c,
                            struct archive_member, NONE. Nothing that
                            adds or removes collected rows
  db/db_internal.h     168  the collector's interface: struct
                            db_statements, struct tu_file, db_schema.c,
                            db_store.c, db.c's helpers; includes
                            sandlion.h
  include/collector.h  394  the collector's own definitions; includes
                            db_internal.h

Section 4's findings, resolved:
  sandlion.c, tgs.c, link.c  BEGIN/COMMIT/ROLLBACK text -> db_begin,
                             db_commit, db_rollback; sqlite3_close ->
                             db_close
  files.c                    db_resolve_file_id -> file_resolve_id
                             (cache, origin) over db_lookup_file and
                             db_insert_file; visit_inclusion over
                             db_set_file_hash, db_lookup_file_version,
                             db_insert_tu_file
  db_tu_is_current           hashed files on disk from the db layer
                             (file_get_current_hash): now tu_is_current
                             in files.c over db_lookup_tu and
                             db_visit_tu_files; blob_is_equal moved
                             with it
  link.c                     its statements -> db/db_link.c; link_static
                             orders the calls in one transaction
  archives.c                 sqlite3_open_v2 -> db_open_readonly;
                             archive_member_free -> db/db_read.c
  signature_finish           types.c -> db/db_store.c (the stored
                             signature format, used by both): the db
                             layer no longer calls types.c
Not done (section 4's design): the intern/store layer between libclang
and db_*; types.c's *_get_signature still compute and store in one call.

------------------------------------------------------------------------------
9. STORE LAYER (step 5e)
------------------------------------------------------------------------------
Who stored what before 5e, and the cache each kept:
  file           db_* calls  stores                          cache
  files.c             7      files, tu_files, TU currency    file_ids,
                                                             file_hashes,
                                                             tu_file_ids
  sandlion.c         14      TUs, functions, trees, bodies,  (header_fns,
                             params, scopes, initializers    queued, pending:
                                                             what to collect)
  entities.c         25      declarations, variables,        rows,
                             stubs, symbols, locations,      pending_refs
                             references
  types.c            16      derived types, prototypes,      struct
                             records, typedefs, enums,       type_state
                             signatures, tu_types
  expressions.c       2      literals                        none
  tgs.c              12      TG rows (stays: a few rows per run, nothing to
                             deduplicate)
store/:
  store/store.h     struct store (the caches: file ids, file hashes,
                    CXFile ids, rows by USR, dv/dtype/proto ids), the
                    structs the libclang side fills (declaration,
                    variable, symbol, stub, type_row, link), enum
                    root_type, the store calls
  store/store.c     store_new, store_free, store_tu_start,
                    store_tu_finish
  store/files.c     cxfile_lookup_file_id, path_lookup_file_id,
                    file_get_current_hash, tu_is_current, tu_file_store
  store/literals.c  literal_store
  store/entities.c  location_store, declaration_store,
                    shared_function_declaration_store, variable_store,
                    scope_store, symbol_store, entity_set_symbol,
                    stub_store, builtin_store, reference_store,
                    row_record, row_lookup
  store/functions.c tu_store, tu_remove, function_lookup_body,
                    function_store, function_set_declaration,
                    param_store, initializer_store
  store/types.c     derived_type_store, prototype_store,
                    user_defined_type_lookup, record_store,
                    typedef_store, enum_store, field_store,
                    enum_constant_store, typedef_set_chain,
                    tu_type_store, prototype_lookup_of_dtype,
                    user_defined_type_lookup_of_dtype,
                    enum_constant_lookup
  db/db_signature.c checksum_add_str, checksum_add_int,
                    signature_finish
db_* calls left outside db/ and store/: sandlion.c (opening, statement set,
transactions, archive member lookup, GC, types.db), tgs.c (TG rows),
link.c (static link), archives.c (archive DBs).
