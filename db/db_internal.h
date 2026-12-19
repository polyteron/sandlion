// [Claude] 0.9.0 5d db_internal.h: the db layer as the collector uses it (connections with the schema, the statement
// set, storing) and the helpers the db/ files share. Consumers use db/sandlion.h, which this includes
#pragma once
#include<sqlite3.h>
#include<glib.h>
#include<stdint.h>

#include "sandlion.h"

struct collector;
struct function_data;
struct tg_spec;

////////////////////
// [Claude] 0.9.0 5d A file a TU read (tu_files with its files row), db_visit_tu_files
struct tu_file {
	long		file_id;
	const char	*name;
	const void	*hash;		// the file's hash when last recorded; NULL for none
	int		hash_len;
	long		version;	// the file's version now
	long		seen;		// the version the TU read
};

////////////////////
// The collector's prepared statements, db_prepare (db_write.c)
struct db_statements {
	sqlite3_stmt	*file_find;
	sqlite3_stmt	*file_insert;
	sqlite3_stmt	*file_set_hash;
	sqlite3_stmt	*file_version;
	sqlite3_stmt	*tu_find;
	sqlite3_stmt	*tu_insert;
	sqlite3_stmt	*tu_files_find;
	sqlite3_stmt	*tu_file_insert;
	sqlite3_stmt	*node_insert;
	sqlite3_stmt	*function_insert;
	sqlite3_stmt	*block_insert;
	sqlite3_stmt	*edge_insert;
	sqlite3_stmt	*unreachable_insert;	// [Claude] 0.9.0 6
	sqlite3_stmt	*body_find;		// [Claude] 0.9.0 entities
	sqlite3_stmt	*body_insert;
	sqlite3_stmt	*param_insert;
	sqlite3_stmt	*scope_find;
	sqlite3_stmt	*scope_insert;
	sqlite3_stmt	*proto_of_dtype;
	sqlite3_stmt	*loc_find;		// [Claude] 0.9.0 stage 2
	sqlite3_stmt	*loc_insert;
	sqlite3_stmt	*decl_insert;
	sqlite3_stmt	*decl_set_definition;
	sqlite3_stmt	*function_set_declaration;
	sqlite3_stmt	*var_insert;
	sqlite3_stmt	*shared_var_decl_find;
	sqlite3_stmt	*shared_func_decl_find;		// [Claude] 0.9.0 step 6.1
	sqlite3_stmt	*lit_find;			// [Claude] 0.9.0 raw_literals (step 6.2, 8d)
	sqlite3_stmt	*lit_insert;
	sqlite3_stmt	*named_of_dtype;		// [Claude] 0.9.0 step 6.3
	sqlite3_stmt	*builtin_find;
	sqlite3_stmt	*enum_const_find;
	sqlite3_stmt	*ref_set;
	sqlite3_stmt	*initializer_set;		// [Claude] 0.9.0 step 8
	sqlite3_stmt	*member_set;
	sqlite3_stmt	*sym_find;		// [Claude] 0.9.0 stage 3
	sqlite3_stmt	*sym_insert;
	sqlite3_stmt	*function_set_symbol;
	sqlite3_stmt	*variable_set_symbol;
	sqlite3_stmt	*stub_function_find;
	sqlite3_stmt	*stub_function_insert;
	sqlite3_stmt	*stub_variable_find;
	sqlite3_stmt	*type_dv_find;		// [Claude] 0.9.0 types
	sqlite3_stmt	*type_dv_insert;
	sqlite3_stmt	*dtype_find;
	sqlite3_stmt	*dtype_insert;
	sqlite3_stmt	*dtype_set_resolved;
	sqlite3_stmt	*proto_find;
	sqlite3_stmt	*proto_insert;
	sqlite3_stmt	*proto_param_insert;
	sqlite3_stmt	*record_find;
	sqlite3_stmt	*record_insert;
	sqlite3_stmt	*field_insert;
	sqlite3_stmt	*typedef_find;
	sqlite3_stmt	*typedef_insert;
	sqlite3_stmt	*typedef_set;
	sqlite3_stmt	*enum_find;
	sqlite3_stmt	*enum_insert;
	sqlite3_stmt	*enum_const_insert;
	sqlite3_stmt	*tu_type_insert;
	sqlite3_stmt	*sig_insert;		// [Claude] 0.9.0 type signatures
	sqlite3_stmt	*sig_find;
	// [Claude] 0.9.0 translation groups
	sqlite3_stmt	*tg_find;
	sqlite3_stmt	*tg_insert;
	sqlite3_stmt	*tg_static_insert;
	sqlite3_stmt	*tg_needed_insert;
};

// db.c: helpers for the db/ files
int		db_exec(sqlite3 *, const char *);
int		db_prepare_statement(sqlite3 *, sqlite3_stmt **, const char *);
void		db_bind_id(sqlite3_stmt *, int, long, long);
void		db_bind_blob(sqlite3_stmt *, int, const void *, int);
void		db_bind_text_or_null(sqlite3_stmt *, int, const char *);		// [Claude] 0.9.0
int		db_step_done(sqlite3 *, sqlite3_stmt *, const char *);
long		db_step_find(sqlite3_stmt *);						// [Claude] 0.9.0
long		db_step_insert(sqlite3 *, sqlite3_stmt *, const char *);		// [Claude] 0.9.0

// db_signature.c [Claude] 0.9.0 5e.4: the signature format (no SQL), used by every layer
void		checksum_add_str(GChecksum *, const char *);
void		checksum_add_int(GChecksum *, long);
int64_t		signature_finish(GChecksum *);

// db_schema.c: a TG database (db/sandlion.sql) or a build's types.db (db/types.sql), made when new
int		db_open(sqlite3 **, const char *);
int		db_open_types(sqlite3 **, const char *);				// [Claude] 0.9.0

// db_write.c (was db_store.c)
int		db_store_typespace(sqlite3 *, const char *, struct tg_spec *);		// [Claude] 0.9.0
int		db_prepare(sqlite3 *, struct db_statements *);
void		db_finalize(struct db_statements *);
long		db_get_next_node_id(sqlite3 *);
// [Claude] 0.9.0 5d files, from files.c
long		db_lookup_file(struct collector *, const char *);
long		db_insert_file(struct collector *, int, const char *);
void		db_set_file_hash(struct collector *, long, const void *, int);
long		db_lookup_file_version(struct collector *, long);
int		db_insert_tu_file(struct collector *, long, long, long, const char *);
long		db_lookup_tu(struct collector *, long, GBytes **);			// [Claude] 0.9.0 5d
void		db_visit_tu_files(struct collector *, long, int (*)(struct tu_file *, void *), void *);	// [Claude] 0.9.0 5d
int		db_delete_tu(sqlite3 *, long);
long		db_insert_tu(struct collector *, long, GBytes *);
long		db_insert_function(struct collector *, struct function_data *, long, long, int, long);	// [Claude] 0.9.0
long		db_lookup_body(struct collector *, const void *, int);				// [Claude] 0.9.0
int		db_insert_body(struct collector *, const void *, int, long);			// [Claude] 0.9.0
int		db_insert_param(struct collector *, long, int, long, const char *);		// [Claude] 0.9.0
long		db_lookup_scope(struct collector *, long, int, long);			// [Claude] 0.9.0 5e
long		db_insert_scope(struct collector *, long, int, long);			// [Claude] 0.9.0 5e
long		db_lookup_prototype_of_dtype(struct collector *, long);					// [Claude] 0.9.0
long		db_lookup_location(struct collector *, long, unsigned int, unsigned int);	// [Claude] 0.9.0 5e
long		db_insert_location(struct collector *, long, unsigned int, unsigned int);	// [Claude] 0.9.0 5e
long		db_insert_declaration(struct collector *, int, long, long, long, long);
int		db_set_declaration_definition(struct collector *, long, long);
int		db_set_function_declaration(struct collector *, long, long);
long		db_insert_variable(struct collector *, long, long, long, const char *, long, int, long);	// [Claude] 6.2 initializer
long		db_lookup_literal(struct collector *, const void *, int);		// [Claude] 0.9.0 5e
long		db_insert_literal(struct collector *, const void *, int);		// [Claude] 0.9.0 5e
long		db_lookup_user_defined_type_of_dtype(struct collector *, long, int);			// [Claude] 0.9.0 step 6.3
long		db_lookup_enum_constant(struct collector *, long, const char *);
void		db_set_reference(struct collector *, long, int, long, long);
int		db_insert_nodes(struct collector *, struct function_data *);		// [Claude] 0.9.0 step 8
void		db_set_initializer(struct collector *, long, long);
long		db_lookup_shared_var_decl(struct collector *, long, long, const char *);
long		db_lookup_shared_func_decl(struct collector *, long, long, const char *);	// [Claude] 0.9.0 6.1
long		db_lookup_symbol(struct collector *, const char *, long);		// [Claude] 0.9.0 5e
long		db_insert_symbol(struct collector *, const char *, long, long, int, int, int);	// [Claude] 0.9.0 5e
int		db_set_entity_symbol(struct collector *, int, long, long);
long		db_lookup_stub(struct collector *, int, long, long, long);
long		db_insert_stub_function(struct collector *, long, long, long, const char *, int);
long		db_lookup_builtin(struct collector *, const char *, long);		// [Claude] 0.9.0 step 6.3
long		db_lookup_type_derivative(struct collector *, int, long);		// [Claude] 0.9.0 5e.4
long		db_insert_type_derivative(struct collector *, int, long);		// [Claude] 0.9.0 5e.4
long		db_lookup_derived_type(struct collector *, int, long, int, const void *, int);		// [Claude] 0.9.0 5e.4
long		db_insert_derived_type(struct collector *, int, long, int, const void *, int, long);	// [Claude] 0.9.0 5e.4
void		db_set_derived_type_resolved(struct collector *, long);			// [Claude] 0.9.0 5e.4
long		db_lookup_prototype(struct collector *, const uint32_t *, int, int);	// [Claude] 0.9.0 5e.4
long		db_insert_prototype(struct collector *, const uint32_t *, int, int);	// [Claude] 0.9.0 5e.4
void		db_insert_proto_param(struct collector *, long, int, long);		// [Claude] 0.9.0 5e.4
long		db_lookup_user_defined_type(struct collector *, int, const void *, int);		// [Claude] 0.9.0 step 6.2 by content
long		db_insert_record(struct collector *, const char *, long, unsigned int, unsigned int, const void *, int, int, long);
int		db_insert_field(struct collector *, long, int, const char *, int, long, int, long);
long		db_insert_typedef(struct collector *, const char *, long, unsigned int, unsigned int, const void *, int);
int		db_set_typedef(struct collector *, long, const void *, int, long);
long		db_insert_enum(struct collector *, const char *, long, unsigned int, unsigned int, const void *, int, int);
int		db_insert_enum_constant(struct collector *, long, const char *, long);
int		db_insert_tu_type(struct collector *, int, long);
int		db_insert_type_signature(struct collector *, int, long, int64_t);	// [Claude] 0.9.0
int64_t		db_lookup_type_signature(struct collector *, int, long);			// [Claude] 0.9.0
int		db_set_meta_tg(struct collector *, const char *);
long		db_resolve_tg_row(struct collector *, const char *, const char *, const char *, const char *);
int		db_clear_tg_links(struct collector *, long);
int		db_insert_tg_static(struct collector *, long, int, long, int);
int		db_insert_tg_needed(struct collector *, long, int, long);
int		db_collect_garbage(sqlite3 *);			// [Claude] 0.9.0 step 4b
