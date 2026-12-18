// [Claude] 0.9.0 5e literals.c: raw_literals rows (literals that do not fit a node: strings and wider values)
//
// literal_store ── db_lookup_literal, db_insert_literal

#include<glib.h>

#include "collector.h"

////////////////////
// A literal's row (len bytes), found or added; NONE when it cannot be added. Was db_resolve_literal (db/sql.c).
// No cache in front of the database: none was profiled as needed
long literal_store(struct collector *coll, const void *bytes, int len) {

	long id = db_lookup_literal(coll, bytes, len);

	if(id == NONE)
		id = db_insert_literal(coll, bytes, len);

	return id;
}
