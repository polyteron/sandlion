#!/bin/bash
# [Claude] 0.9.0 entities test: build sandlion, collect one translation group into a fresh database, report on
# scopes, functions (own and entity space), parameters, variables, declarations, symbols and stubs, and integrity
# checks
#
# Run it from any directory holding entities_test.params; the files it makes go in that directory:
#	entities_test.tgs	the TG list tools/barebear_tgs.pl makes of SPEC (remade on every run)
#	entities_test.db	the collected database (removed and remade on every run)
#	entities_test.log	sandlion's stderr
#	entities_test.report	the report, also printed
#
# entities_test.params (shell assignments):
#	SANDLION_DIR=/path/to/sandlion		the Sandlion repo (Redwood copy)
#	LLVM_CONFIG=/usr/lib/llvm-23/bin/llvm-config
#	BUILD_DIR=/path/to/build		directory holding compile_commands.json
#	ROOT=/path/to/source			project root, files under it are native (default BUILD_DIR)
#	SPEC=/path/to/barebear.json		the barebear spec
#	TG=build/src/basic/libbasic.a		the TG to collect, as its T line in the TG list names it

PARAMS=./entities_test.params
TGS=./entities_test.tgs
DB=./entities_test.db
LOG=./entities_test.log
REPORT=./entities_test.report

if [ ! -f "$PARAMS" ]; then
	echo "no $PARAMS in $(pwd); it needs SANDLION_DIR, LLVM_CONFIG, BUILD_DIR, SPEC, TG, and optionally ROOT" >&2
	exit 1
fi
. "$PARAMS"
SANDLION_DIR=${SANDLION_DIR:-$SAPLING_DIR}	# [Claude] 0.9.0 5d a params file from before the rename names it SAPLING_DIR

for v in SANDLION_DIR LLVM_CONFIG BUILD_DIR SPEC TG; do
	if [ -z "${!v}" ]; then
		echo "$PARAMS: $v is not set" >&2
		exit 1
	fi
done
ROOT=${ROOT:-$BUILD_DIR}

# build
echo "== building $SANDLION_DIR with $LLVM_CONFIG"
make -C "$SANDLION_DIR" LLVM_CONFIG="$LLVM_CONFIG" || exit 1

# the TG list, and the TG's objects in it
echo "== converting $SPEC into $TGS"
perl "$SANDLION_DIR/tools/barebear_tgs.pl" -i "$SPEC" -o "$TGS" || exit 1
N_OBJECTS=$(awk -F'\t' -v tg="$TG" '$1 == "T" { in_tg = ($3 == tg) } in_tg && $1 == "O"' "$TGS" | wc -l)
if ! grep -qP "^T\t[^\t]*\t\Q$TG\E\t" "$TGS"; then
	echo "$TGS: no TG $TG; its T lines: grep -P '^T\\t' $TGS" >&2
	exit 1
fi

# collect
rm -f "$DB"
echo "== collecting TG $TG ($N_OBJECTS objects) from $BUILD_DIR (root $ROOT) into $DB, stderr in $LOG"
START=$(date +%s)
"$SANDLION_DIR/sandlion" -b "$BUILD_DIR" -r "$ROOT" -d "$DB" -s "$TGS" -g "$TG" 2> "$LOG"
STATUS=$?
END=$(date +%s)

q() {
	sqlite3 -header -column "$DB" "$1"
}

{
echo "== sandlion exit status $STATUS, $((END - START)) s, $(wc -l < "$LOG") lines on stderr"
echo
echo "== TG and TUs (expect $N_OBJECTS of its own, plus the members of the archives it links)"
q "SELECT g.id, g.e_tg_type, g.so_name, g.v_filepath,
          (SELECT COUNT(*) FROM translation_units u WHERE u.translation_group_id = g.id) AS tus,
          (SELECT COUNT(*) FROM translation_units u WHERE u.translation_group_id = g.id AND u.archive_id IS NOT NULL) AS from_archives
   FROM translation_groups g WHERE g.v_filepath = (SELECT value FROM meta WHERE key = 'translation_group');"
echo
# [Claude] 0.9.0 step 8 archives the TG links, dissolved into it
echo "== archives linked (L lines) and the TUs each brought in"
q "SELECT s.seq, a.v_filepath AS archive, s.whole_archive,
          (SELECT COUNT(*) FROM translation_units u WHERE u.archive_id = a.id) AS tus
     FROM tg_static s JOIN translation_groups a ON a.id = s.archive_id ORDER BY s.seq;"
echo
echo "== scopes by type (expect 1 module, one tu per TU, one function per function; blocks only where variables bind)"
q "SELECT t.label AS scope_type, COUNT(s.id) AS n FROM scope_types t LEFT JOIN scopes s ON s.e_scope_type = t.id
   GROUP BY t.id ORDER BY t.id;"
echo
# [Claude] 0.9.0 step 6.1 per_tu: a header function stored per TU (a row in the TU's scope, its declaration shared)
echo "== functions: own (a row in its TU's scope), per_tu (from headers, one row per TU) and entity space (from headers, stored once); builtins (compiler builtins, one row each)"
q "SELECT CASE WHEN f.flags & 4 THEN 'builtin' WHEN f.tree_id IS NULL THEN 'stub' WHEN f.scope_id IS NULL THEN 'entity'
               WHEN d.scope_id IS NULL THEN 'per_tu' ELSE 'own' END AS space, COUNT(*) AS n,
          SUM(f.flags & 1 != 0) AS inline, SUM(f.flags & 2 != 0) AS variadic,
          SUM(f.prototype_id IS NULL) AS no_prototype
   FROM functions f LEFT JOIN declarations d ON d.id = f.declaration_id GROUP BY 1;"
echo
echo "== per_tu header functions: TUs storing each (first 20)"
q "SELECT f.name, COUNT(*) AS tus FROM functions f JOIN declarations d ON d.id = f.declaration_id
    WHERE f.tree_id IS NOT NULL AND f.scope_id IS NOT NULL AND d.scope_id IS NULL
    GROUP BY f.declaration_id ORDER BY tus DESC, f.name LIMIT 20;"
echo
echo "== entity-space bodies: one per entity function (expect equal)"
q "SELECT (SELECT COUNT(*) FROM functions WHERE scope_id IS NULL AND tree_id IS NOT NULL) AS entity_functions,
          (SELECT COUNT(*) FROM function_bodies) AS bodies,
          (SELECT COUNT(*) FROM function_bodies b LEFT JOIN functions f ON f.id = b.function_id
           WHERE f.id IS NULL OR f.scope_id IS NOT NULL) AS bad_bodies;"
echo
echo "== entity functions stored more than once by name (bodies that differ between TUs; first 20)"
q "SELECT f.name, COUNT(*) AS variants, GROUP_CONCAT(DISTINCT fl.name) AS files
   FROM functions f JOIN declarations d ON d.id = f.declaration_id JOIN source_locations l ON l.id = d.src_loc_id
     JOIN files fl ON fl.id = l.file_id
   WHERE f.scope_id IS NULL AND f.tree_id IS NOT NULL GROUP BY f.name HAVING COUNT(*) > 1 ORDER BY variants DESC LIMIT 20;"
echo
echo "== entity functions by header (first 20)"
q "SELECT fl.name AS header, COUNT(*) AS functions
   FROM functions f JOIN declarations d ON d.id = f.declaration_id JOIN source_locations l ON l.id = d.src_loc_id
     JOIN files fl ON fl.id = l.file_id
   WHERE f.scope_id IS NULL AND f.tree_id IS NOT NULL GROUP BY fl.id ORDER BY functions DESC LIMIT 20;"
echo
echo "== own functions per TU (5 largest, 5 smallest)"
q "SELECT * FROM (SELECT fl.name AS tu, COUNT(f.id) AS functions FROM translation_units u
     JOIN files fl ON fl.id = u.file_id LEFT JOIN functions f ON f.tu_id = u.id GROUP BY u.id ORDER BY functions DESC LIMIT 5)
   UNION ALL SELECT * FROM (SELECT fl.name, COUNT(f.id) FROM translation_units u
     JOIN files fl ON fl.id = u.file_id LEFT JOIN functions f ON f.tu_id = u.id GROUP BY u.id ORDER BY 2 LIMIT 5);"
echo
# [Claude] 0.9.0 step 6.2 expression trees
echo "== tree nodes: statements (below 0x20), expressions, and expressions libclang does not expose (noop under an expression)"
q "SELECT SUM(t.e_node_kind < 0x20) AS statements, SUM(t.e_node_kind >= 0x20) AS expressions,
          SUM(t.e_node_kind >= 0x20 AND t.dtype_id IS NULL) AS expressions_without_type,
          (SELECT COUNT(*) FROM trees n WHERE n.e_node_kind = 0 AND (SELECT p.e_node_kind FROM trees p
            WHERE p.id < n.id AND p.depth = n.depth - 1 ORDER BY p.id DESC LIMIT 1) >= 0x20) AS unexposed
     FROM trees t;"
echo
echo "== expression kinds (first 25)"
q "SELECT k.label AS kind, COUNT(*) AS n FROM trees t JOIN e_tree_kind k ON k.id = t.e_node_kind
    WHERE t.e_node_kind >= 0x20 GROUP BY t.e_node_kind ORDER BY n DESC LIMIT 25;"
echo
# [Claude] 0.9.0 step 6.3
echo "== references, and those not filled in (a non-native header's internal function or variable)"
q "SELECT k.label AS kind, COUNT(*) AS n, SUM(CASE WHEN t.e_node_kind IN (0x63, 0x64) THEN t.op_b IS NULL ELSE t.op_a IS NULL END) AS unfilled
     FROM trees t JOIN e_tree_kind k ON k.id = t.e_node_kind
    WHERE t.e_node_kind IN (0x28, 0x29, 0x2A, 0x2B, 0x63, 0x64) GROUP BY t.e_node_kind;"
echo
echo "== func_ref targets: own (TU scope), entity, stub, builtin"
q "SELECT CASE WHEN f.flags & 4 THEN 'builtin' WHEN f.tree_id IS NULL THEN 'stub' WHEN f.scope_id IS NULL THEN 'entity' ELSE 'tu' END AS target, COUNT(*) AS n
     FROM trees t JOIN functions f ON f.id = t.op_a WHERE t.e_node_kind = 0x2A GROUP BY 1;"
echo
echo "== file-scope initializers (branches of trees): variables with one, and their nodes"
q "SELECT COUNT(*) AS variables, SUM(r.bound_right - r.id + 1) AS nodes FROM variables v JOIN scopes s ON s.id = v.scope_id
     JOIN trees r ON r.id = v.initializer_id WHERE s.e_scope_type = 3;"
echo
echo "== literals: nodes holding their value (int_lit, float_lit, char_lit) and not evaluated, strings and their"
echo "   distinct raw_literals rows"
q "SELECT (SELECT COUNT(*) FROM trees WHERE e_node_kind IN (0x20, 0x21, 0x22) AND op_a IS NOT NULL) AS valued,
          (SELECT COUNT(*) FROM trees WHERE e_node_kind IN (0x20, 0x21, 0x22) AND op_a IS NULL) AS not_evaluated,
          (SELECT COUNT(*) FROM trees WHERE e_node_kind = 0x23) AS strings,
          (SELECT COUNT(*) FROM raw_literals) AS raw;"
echo
echo "== parameters"
q "SELECT COUNT(*) AS params, SUM(dtype_id = 0) AS unsupported_type, SUM(identifier IS NULL) AS unnamed FROM func_params;"
echo
echo "== variables by scope type and storage class"
q "SELECT st.label AS scope_type, c.label AS store_class, COUNT(*) AS n, SUM(v.bind_id = 0) AS unbound
   FROM variables v JOIN scopes s ON s.id = v.scope_id JOIN scope_types st ON st.id = s.e_scope_type
   JOIN e_store_class c ON c.id = v.e_store_class GROUP BY 1, 2 ORDER BY s.e_scope_type, v.e_store_class;"
echo
echo "== header static variables: rows (one per TU that uses one) and shared declarations"
q "SELECT COUNT(*) AS rows, COUNT(DISTINCT v.declaration_id) AS shared_declarations
   FROM variables v JOIN declarations d ON d.id = v.declaration_id WHERE d.scope_id IS NULL AND v.scope_id IS NOT NULL;"
echo
echo "== header static variables used by the most TUs (first 10)"
q "SELECT v.identifier, fl.name AS header, COUNT(*) AS tus
   FROM variables v JOIN declarations d ON d.id = v.declaration_id JOIN source_locations l ON l.id = d.src_loc_id
   JOIN files fl ON fl.id = l.file_id WHERE d.scope_id IS NULL AND v.scope_id IS NOT NULL
   GROUP BY v.declaration_id ORDER BY tus DESC LIMIT 10;"
echo
echo "== declarations by kind and space"
q "SELECT k.label AS kind, CASE WHEN d.scope_id IS NULL THEN 'entity' ELSE 'scoped' END AS space, COUNT(*) AS n
   FROM declarations d JOIN declaration_kinds k ON k.id = d.e_decl_kind GROUP BY 1, 2 ORDER BY d.e_decl_kind;"
echo
echo "== symbols: defined ones in TU scope, undefined ones in module scope"
q "SELECT st.label AS scope_type, t.label AS type, v.label AS visibility, COUNT(*) AS n, SUM(s.p_entity_id IS NULL) AS unbound
   FROM symbols s JOIN scopes sc ON sc.id = s.scope_id JOIN scope_types st ON st.id = sc.e_scope_type
   JOIN e_sym_type t ON t.id = s.e_type_id JOIN e_sym_visibility v ON v.id = s.e_visibility_id
   GROUP BY 1, 2, 3 ORDER BY sc.e_scope_type, s.e_type_id;"
echo
# [Claude] 0.9.0 step 7
echo "== static link: undefined symbols the TG's own TUs define, bound (one definition) and left unbound (several)"
q "SELECT COUNT(*) AS defined_in_tg, SUM(u.p_entity_id IS NOT NULL) AS bound,
          SUM((SELECT COUNT(*) FROM symbols d JOIN scopes sd ON sd.id = d.scope_id AND sd.e_scope_type = 3
               WHERE d.name = u.name AND d.version = u.version) > 1) AS multiply_defined
     FROM symbols u JOIN scopes su ON su.id = u.scope_id AND su.e_scope_type = 2
    WHERE EXISTS (SELECT 1 FROM symbols d JOIN scopes sd ON sd.id = d.scope_id AND sd.e_scope_type = 3 WHERE d.name = u.name);"
echo
echo "== link names defined by more than one TU (first 10)"
q "SELECT d.name, COUNT(*) AS definitions FROM symbols d JOIN scopes sd ON sd.id = d.scope_id AND sd.e_scope_type = 3
    GROUP BY d.name, d.version HAVING COUNT(*) > 1 ORDER BY definitions DESC, d.name LIMIT 10;"
echo
echo "== references linked (op_a the definition, op_b the stub)"
q "SELECT k.label AS kind, COUNT(*) AS linked FROM trees t JOIN e_tree_kind k ON k.id = t.e_node_kind
    WHERE t.e_node_kind IN (0x28, 0x2A) AND t.op_b IS NOT NULL GROUP BY t.e_node_kind;"
echo
echo "== stubs (functions and variables with no authority and no body)"
q "SELECT 'function' AS kind, COUNT(*) AS n FROM functions WHERE tree_id IS NULL AND flags & 4 = 0
   UNION ALL SELECT 'variable', COUNT(*) FROM variables WHERE scope_id IS NULL;"
echo
echo "== C names with more than one stub (one name, different symbols or declarations; first 10)"
q "SELECT f.name, COUNT(*) AS stubs, GROUP_CONCAT(s.name) AS symbols FROM functions f JOIN symbols s ON s.id = f.symbol_id
   WHERE f.tree_id IS NULL AND f.flags & 4 = 0 GROUP BY f.name HAVING COUNT(*) > 1 ORDER BY stubs DESC LIMIT 10;"
echo
echo "== integrity (every count expect 0)"
q "SELECT 'function without its tree' AS check_, COUNT(*) AS n FROM functions f
     WHERE f.tree_id IS NOT NULL AND NOT EXISTS (SELECT 1 FROM trees t WHERE t.id = f.tree_id)
   UNION ALL SELECT 'function without f_entry and f_exit blocks', COUNT(*) FROM functions f
     WHERE f.tree_id IS NOT NULL
     AND (SELECT COUNT(*) FROM basic_blocks b WHERE b.function_id = f.id AND b.e_block_kind IN (1, 2)) != 2
   UNION ALL SELECT 'blocks of no function', COUNT(*) FROM basic_blocks b
     WHERE NOT EXISTS (SELECT 1 FROM functions f WHERE f.id = b.function_id)
   UNION ALL SELECT 'params of no function', COUNT(*) FROM func_params p
     WHERE NOT EXISTS (SELECT 1 FROM functions f WHERE f.id = p.func_id)
   UNION ALL SELECT 'param count differs from prototype', COUNT(*) FROM functions f
     WHERE f.prototype_id IS NOT NULL AND f.tree_id IS NOT NULL
     AND (SELECT COUNT(*) FROM func_params p WHERE p.func_id = f.id)
      != (SELECT COUNT(*) FROM proto_params pp WHERE pp.proto_id = f.prototype_id)
   UNION ALL SELECT 'own function outside a tu scope', COUNT(*) FROM functions f
     WHERE f.scope_id IS NOT NULL AND NOT EXISTS (SELECT 1 FROM scopes s WHERE s.id = f.scope_id AND s.e_scope_type = 3)
   UNION ALL SELECT 'entity function with a tu_id', COUNT(*) FROM functions WHERE scope_id IS NULL AND tu_id IS NOT NULL
   UNION ALL SELECT 'per_tu function with a declaration defined', COUNT(*) FROM functions f JOIN declarations d ON d.id = f.declaration_id
     WHERE f.tree_id IS NOT NULL AND f.scope_id IS NOT NULL AND d.scope_id IS NULL AND d.definition_id IS NOT NULL
   UNION ALL SELECT 'per_tu function stored twice in one TU', COUNT(*) FROM (SELECT 1 FROM functions f JOIN declarations d ON d.id = f.declaration_id
     WHERE f.tree_id IS NOT NULL AND f.scope_id IS NOT NULL AND d.scope_id IS NULL GROUP BY f.declaration_id, f.tu_id HAVING COUNT(*) > 1)
   UNION ALL SELECT 'file-scope initializer not a root (depth 0)', COUNT(*) FROM variables v JOIN trees t ON t.id = v.initializer_id
     JOIN scopes s ON s.id = v.scope_id WHERE s.e_scope_type = 3 AND t.depth != 0
   UNION ALL SELECT 'initializer not directly under a decl node', COUNT(*) FROM variables v JOIN trees t ON t.id = v.initializer_id
     JOIN scopes s ON s.id = v.scope_id WHERE s.e_scope_type IN (4, 5) AND IFNULL((SELECT d.e_node_kind FROM trees d WHERE d.id < t.id AND d.depth = t.depth - 1 ORDER BY d.id DESC LIMIT 1), -1) != 2
   UNION ALL SELECT 'initializer missing from trees', COUNT(*) FROM variables v
     WHERE v.initializer_id IS NOT NULL AND NOT EXISTS (SELECT 1 FROM trees t WHERE t.id = v.initializer_id)
   UNION ALL SELECT 'call without a callee', COUNT(*) FROM trees WHERE e_node_kind = 0x72 AND op_a IS NULL
   UNION ALL SELECT 'literal without its row', COUNT(*) FROM trees WHERE e_node_kind BETWEEN 0x20 AND 0x23 AND op_a IS NULL
   UNION ALL SELECT 'func_ref to a missing function', COUNT(*) FROM trees t
     WHERE t.e_node_kind = 0x2A AND t.op_a IS NOT NULL AND NOT EXISTS (SELECT 1 FROM functions f WHERE f.id = t.op_a)
   UNION ALL SELECT 'var_ref to a missing variable', COUNT(*) FROM trees t
     WHERE t.e_node_kind = 0x28 AND t.op_a IS NOT NULL AND NOT EXISTS (SELECT 1 FROM variables v WHERE v.id = t.op_a)
   UNION ALL SELECT 'param_ref to a missing parameter', COUNT(*) FROM trees t
     WHERE t.e_node_kind = 0x29 AND t.op_a IS NOT NULL
       AND NOT EXISTS (SELECT 1 FROM func_params p WHERE p.func_id = t.op_a / 128 AND p.param_idx = t.op_a % 128)
   UNION ALL SELECT 'member of a missing field', COUNT(*) FROM trees t
     WHERE t.e_node_kind IN (0x63, 0x64) AND t.op_b IS NOT NULL
       AND NOT EXISTS (SELECT 1 FROM fields f WHERE f.record_id = t.op_b AND f.field_idx = t.op_c)
   UNION ALL SELECT 'entity tree referencing a TU function', COUNT(*) FROM functions e
     JOIN trees r ON r.id = e.tree_id JOIN trees t ON t.id BETWEEN e.tree_id AND r.bound_right
     JOIN functions f ON f.id = t.op_a
    WHERE e.scope_id IS NULL AND e.tree_id IS NOT NULL AND t.e_node_kind = 0x2A AND f.tu_id IS NOT NULL AND t.op_b IS NULL
   UNION ALL SELECT 'entity tree referencing a TU variable', COUNT(*) FROM functions e
     JOIN trees r ON r.id = e.tree_id JOIN trees t ON t.id BETWEEN e.tree_id AND r.bound_right
     JOIN variables v ON v.id = t.op_a JOIN scopes s ON s.id = v.scope_id
    WHERE e.scope_id IS NULL AND e.tree_id IS NOT NULL AND t.e_node_kind = 0x28 AND s.e_scope_type = 3 AND t.op_b IS NULL
   UNION ALL SELECT 'function without a declaration', COUNT(*) FROM functions WHERE declaration_id IS NULL AND flags & 4 = 0
   UNION ALL SELECT 'function without a function scope', COUNT(*) FROM functions f
     WHERE f.tree_id IS NOT NULL AND NOT EXISTS (SELECT 1 FROM scopes s WHERE s.e_scope_type = 4 AND s.bind_id = f.id)
   UNION ALL SELECT 'parameter without a declaration', COUNT(*) FROM func_params p
     WHERE NOT EXISTS (SELECT 1 FROM declarations d WHERE d.e_decl_kind = 7 AND d.definition_id = p.func_id * 128 + p.param_idx)
   UNION ALL SELECT 'scoped declaration not pointing back', COUNT(*) FROM variables v JOIN declarations d ON d.id = v.declaration_id
     WHERE d.scope_id IS NOT NULL AND d.definition_id IS NOT v.id
   UNION ALL SELECT 'block scope not on a block or for node', COUNT(*) FROM scopes s
     WHERE s.e_scope_type = 5 AND NOT EXISTS (SELECT 1 FROM trees t WHERE t.id = s.bind_id AND t.e_node_kind IN (1, 18))
   UNION ALL SELECT 'block scope binding no variable', COUNT(*) FROM scopes s
     WHERE s.e_scope_type = 5 AND NOT EXISTS (SELECT 1 FROM variables v WHERE v.scope_id = s.id)
   UNION ALL SELECT 'automatic variable not bound to a block', COUNT(*) FROM variables v JOIN scopes s ON s.id = v.scope_id
     WHERE s.e_scope_type IN (4, 5) AND v.e_store_class IN (0, 1) AND v.bind_id = 0
   UNION ALL SELECT 'static or extern variable bound to a block', COUNT(*) FROM variables WHERE e_store_class >= 2 AND bind_id != 0
   UNION ALL SELECT 'variable in a missing scope', COUNT(*) FROM variables v
     WHERE v.scope_id IS NOT NULL AND NOT EXISTS (SELECT 1 FROM scopes s WHERE s.id = v.scope_id)
   UNION ALL SELECT 'stub without a symbol', COUNT(*) FROM functions WHERE tree_id IS NULL AND flags & 4 = 0 AND symbol_id IS NULL
   UNION ALL SELECT 'variable stub without a symbol', COUNT(*) FROM variables WHERE scope_id IS NULL AND symbol_id IS NULL
   UNION ALL SELECT 'stub with a scope', COUNT(*) FROM functions WHERE tree_id IS NULL AND flags & 4 = 0 AND scope_id IS NOT NULL
   UNION ALL SELECT 'stub declaration not pointing back', COUNT(*) FROM functions f JOIN declarations d ON d.id = f.declaration_id
     WHERE f.tree_id IS NULL AND f.flags & 4 = 0 AND d.definition_id IS NOT f.id
   UNION ALL SELECT 'stub symbol not undefined in module scope', COUNT(*) FROM functions f JOIN symbols s ON s.id = f.symbol_id
     JOIN scopes sc ON sc.id = s.scope_id WHERE f.tree_id IS NULL AND f.flags & 4 = 0 AND sc.e_scope_type != 2
   UNION ALL SELECT 'defined symbol not bound back', COUNT(*) FROM symbols s JOIN scopes sc ON sc.id = s.scope_id
     WHERE sc.e_scope_type = 3 AND NOT EXISTS (SELECT 1 FROM functions f WHERE f.id = s.p_entity_id AND f.symbol_id = s.id)
     AND NOT EXISTS (SELECT 1 FROM variables v WHERE v.id = s.p_entity_id AND v.symbol_id = s.id)
   UNION ALL SELECT 'linked reference not through a stub', COUNT(*) FROM trees t
     WHERE t.e_node_kind = 0x2A AND t.op_b IS NOT NULL
       AND NOT EXISTS (SELECT 1 FROM functions f WHERE f.id = t.op_b AND f.tree_id IS NULL AND f.flags & 4 = 0)
   UNION ALL SELECT 'linked reference not to its stub symbol''s definition', COUNT(*) FROM trees t
     JOIN functions f ON f.id = t.op_b JOIN symbols s ON s.id = f.symbol_id
    WHERE t.e_node_kind = 0x2A AND t.op_b IS NOT NULL AND s.p_entity_id IS NOT t.op_a
   UNION ALL SELECT 'reference on a bound stub left unlinked', COUNT(*) FROM trees t
     JOIN functions f ON f.id = t.op_a JOIN symbols s ON s.id = f.symbol_id
    WHERE t.e_node_kind = 0x2A AND f.tree_id IS NULL AND f.flags & 4 = 0 AND s.p_entity_id IS NOT NULL
   UNION ALL SELECT 'undefined symbol with one definition left unbound', COUNT(*) FROM symbols u
     JOIN scopes su ON su.id = u.scope_id AND su.e_scope_type = 2
    WHERE u.p_entity_id IS NULL AND (SELECT COUNT(*) FROM symbols d JOIN scopes sd ON sd.id = d.scope_id AND sd.e_scope_type = 3
            WHERE d.name = u.name AND d.version = u.version AND d.e_type_id = u.e_type_id) = 1
      AND (SELECT COUNT(*) FROM symbols d JOIN scopes sd ON sd.id = d.scope_id AND sd.e_scope_type = 3
            WHERE d.name = u.name AND d.version = u.version) = 1
   UNION ALL SELECT 'symbol in a missing scope', COUNT(*) FROM symbols s WHERE NOT EXISTS (SELECT 1 FROM scopes sc WHERE sc.id = s.scope_id)";
echo
echo "== sandlion errors in $LOG (lines with 'cannot' or ' - '; first 20)"
grep -E "cannot| - " "$LOG" | head -20
echo
echo "== last 10 lines of $LOG"
tail -10 "$LOG"
} 2>&1 | tee "$REPORT"
