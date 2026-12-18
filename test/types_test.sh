#!/bin/bash
# [Claude] 0.9.0 types test: build sandlion, collect a project into a fresh database, report on the type tables
#
# Run it from any directory holding types_test.params; the database, log and report go in that directory:
#	types_test.db		the collected database (removed and remade on every run)
#	types_test.log		sandlion's stderr
#	types_test.report	the report, also printed
#
# types_test.params (shell assignments):
#	SANDLION_DIR=/path/to/sandlion		the Sandlion repo
#	LLVM_CONFIG=/usr/lib/llvm-23/bin/llvm-config
#	BUILD_DIR=/path/to/build		directory holding compile_commands.json
#	ROOT=/path/to/source			project root, files under it are native (default BUILD_DIR)
#	TUS="src/a.c src/b.c"			optional: collect only these TUs (sandlion -t)
#	SPEC=/path/to/barebear.json		optional, with TARGET: collect only one build target's TUs
#	TARGET=build/systemd-clonesetup		the target as the spec names it (build_targets key); its objects and the
#						members of the static libraries it links (test/target_sources.jq)

PARAMS=./types_test.params
DB=./types_test.db
LOG=./types_test.log
REPORT=./types_test.report

if [ ! -f "$PARAMS" ]; then
	echo "no $PARAMS in $(pwd); it needs SANDLION_DIR, LLVM_CONFIG, BUILD_DIR, and optionally ROOT and TUS" >&2
	exit 1
fi
. "$PARAMS"
SANDLION_DIR=${SANDLION_DIR:-$SAPLING_DIR}	# [Claude] 0.9.0 5d a params file from before the rename names it SAPLING_DIR

for v in SANDLION_DIR LLVM_CONFIG BUILD_DIR; do
	if [ -z "${!v}" ]; then
		echo "$PARAMS: $v is not set" >&2
		exit 1
	fi
done
ROOT=${ROOT:-$BUILD_DIR}

# build
echo "== building $SANDLION_DIR with $LLVM_CONFIG"
make -C "$SANDLION_DIR" LLVM_CONFIG="$LLVM_CONFIG" || exit 1

# a build target's sources, from the barebear spec
if [ -n "$TARGET" ]; then
	TUS=$(jq -r --arg t "$TARGET" -f "$SANDLION_DIR/test/target_sources.jq" "$SPEC" | sort -u)
	if [ -z "$TUS" ]; then
		echo "$SPEC: no sources for target $TARGET" >&2
		exit 1
	fi
	echo "== target $TARGET: $(echo "$TUS" | wc -l) TUs"
fi

# collect
TARGS=()
for t in $TUS; do
	TARGS+=(-t "$t")
done

rm -f "$DB"
echo "== collecting $BUILD_DIR (root $ROOT) into $DB, stderr in $LOG"
START=$(date +%s)
"$SANDLION_DIR/sandlion" -b "$BUILD_DIR" -r "$ROOT" -d "$DB" "${TARGS[@]}" 2> "$LOG"
STATUS=$?
END=$(date +%s)

q() {
	sqlite3 -header -column "$DB" "$1"
}

{
echo "== sandlion exit status $STATUS, $((END - START)) s, $(wc -l < "$LOG") lines on stderr"
echo
echo "== schema version"
q "SELECT value FROM meta WHERE key = 'schema_version';"
echo
echo "== rows"
q "SELECT 'type_derivatives' AS tbl, COUNT(*) AS n FROM type_derivatives
   UNION ALL SELECT 'derived_types',	COUNT(*) FROM derived_types
   UNION ALL SELECT 'prototypes',	COUNT(*) FROM prototypes
   UNION ALL SELECT 'proto_params',	COUNT(*) FROM proto_params
   UNION ALL SELECT 'typedefs',		COUNT(*) FROM typedefs
   UNION ALL SELECT 'records',		COUNT(*) FROM records
   UNION ALL SELECT 'fields',		COUNT(*) FROM fields
   UNION ALL SELECT 'enumerations',	COUNT(*) FROM enumerations
   UNION ALL SELECT 'enum_constants',	COUNT(*) FROM enum_constants
   UNION ALL SELECT 'translation_units', COUNT(*) FROM translation_units;"
echo
echo "== unsupported types (type id 0)"
q "SELECT 'fields' AS what, COUNT(*) AS n FROM fields WHERE dtype_id = 0
   UNION ALL SELECT 'proto_params',		COUNT(*) FROM proto_params WHERE dtype_id = 0
   UNION ALL SELECT 'prototype returns',	COUNT(*) FROM prototypes WHERE substr(hex(dtype_list), 1, 8) = '00000000'
   UNION ALL SELECT 'typedef canonical',	COUNT(*) FROM typedefs WHERE canonical_dtype_id = 0
   UNION ALL SELECT 'resolved type missing',	COUNT(*) FROM derived_types WHERE resolved_dtype_id IS NULL;"
echo
echo "== fields with an unsupported type (first 20)"
q "SELECT r.tag, f.identifier, fl.name AS file, r.line
   FROM fields f JOIN records r ON r.id = f.record_id JOIN files fl ON fl.id = r.file_id
   WHERE f.dtype_id = 0 LIMIT 20;"
echo
echo "== records, typedefs, enums with more than one variant at one location (first 20)"
echo "   (records grouped by tag and field names: untagged structs one macro expansion makes share a location)"
q "SELECT 'record' AS kind, tag AS name, file_id, line, col, COUNT(*) AS variants FROM
     (SELECT r.*, (SELECT group_concat(identifier, ',') FROM
                    (SELECT identifier FROM fields f WHERE f.record_id = r.id ORDER BY field_idx)) AS sig
      FROM records r)
   GROUP BY file_id, line, col, tag, sig HAVING COUNT(*) > 1
   UNION ALL SELECT 'typedef', name, file_id, line, col, COUNT(*) FROM typedefs
   GROUP BY file_id, line, col, name HAVING COUNT(*) > 1
   UNION ALL SELECT 'enum', tag, file_id, line, col, COUNT(*) FROM enumerations
   GROUP BY file_id, line, col, tag HAVING COUNT(*) > 1
   ORDER BY variants DESC LIMIT 20;"
echo
echo "== record flags"
q "SELECT SUM(flags & 1 != 0) AS unions, SUM(flags & 2 != 0) AS anonymous, SUM(flags & 4 != 0) AS typedef_named,
          SUM(flags & 8 != 0) AS cyclic, SUM(flags & 16 != 0) AS incomplete, SUM(flags & 32 != 0) AS partial
   FROM records;"
echo
echo "== typedefs with a chain (first 10)"
q "SELECT t.name, length(t.typedef_chain) / 4 AS layers, fl.name AS file, t.line
   FROM typedefs t JOIN files fl ON fl.id = t.file_id
   WHERE length(t.typedef_chain) > 0 ORDER BY layers DESC LIMIT 10;"
echo
echo "== the 5 records with the most fields"
q "SELECT r.id, r.tag, r.flags, r.sizeof, fl.name AS file, r.line, COUNT(f.field_idx) AS n_fields
   FROM records r JOIN fields f ON f.record_id = r.id JOIN files fl ON fl.id = r.file_id
   GROUP BY r.id ORDER BY n_fields DESC LIMIT 5;"
echo
echo "== fields of the largest of them"
q "SELECT f.field_idx, f.identifier, f.flags, f.byte_offset, f.bit_offset, f.bit_width,
          d.root_type_id AS root, d.p_definition_id AS def, d.qualifier_flags AS quals,
          length(d.type_chain) / 4 AS links
   FROM fields f JOIN derived_types d ON d.id = f.dtype_id
   WHERE f.record_id = (SELECT record_id FROM fields GROUP BY record_id ORDER BY COUNT(*) DESC LIMIT 1)
   ORDER BY f.field_idx;"
echo
echo "== last 20 lines of $LOG"
tail -20 "$LOG"
} 2>&1 | tee "$REPORT"
