#!/bin/bash
# [Claude] 0.9.0 6 Symbols against the build's own outputs. Sandlion's symbols for a TG and the archives it searches
# (tools/tu_symbols: each TU's defined and referenced link symbols) are compared with nm on what the build made:
#	1 per object	each TU against its own object file (the build's .o): defined globals, and undefined
#	2 linked output	the TG's output (.so or exe): its global definitions are Sandlion's; Sandlion's definitions
#			are in it or were dropped (--gc-sections); its undefined symbols are among those the
#			static link left unbound; Sandlion's unbound ones are in it or were dropped with their code
#	3 pulled	no member Sandlion did not pull defines a symbol the output has and Sandlion does not
# Expected differences are counted by category, the rest listed by name: an object's undefined symbols the
# compiler adds (__stack_chk_fail, memset/memcpy for zero-init and struct copies) that no tree has; references
# in code the compiler dropped; symbols the linker makes (_init, _edata, __bss_start, ...).
# Reads ./symbols_test.params, or without it ./profile_test.params (the same build):
#	SANDLION_DIR	the Sandlion repo to build and run
#	LLVM_CONFIG	llvm-config of the libclang to build against
#	BUILD_DIR	the build directory holding compile_commands.json
#	SPEC		the build's barebear.json
#	ROOT		project root, optional (default BUILD_DIR)
#	PULL_TG		the TG, optional; by default as test/gc_test.sh picks it
# Writes ./symbols_test.tgs, ./symbols_test.dbs/ (TG databases), ./symbols_test.out/ (the compared lists),
# ./symbols_test.log, ./symbols_test.report

PARAMS=./symbols_test.params
TGS=./symbols_test.tgs
DB_DIR=./symbols_test.dbs
OUT=./symbols_test.out
LOG=./symbols_test.log
REPORT=./symbols_test.report

[ -f "$PARAMS" ] || PARAMS=./profile_test.params
if [ ! -f "$PARAMS" ]; then
	echo "no ./symbols_test.params or ./profile_test.params in $(pwd); it needs SANDLION_DIR, LLVM_CONFIG, BUILD_DIR, SPEC" >&2
	exit 1
fi
. "$PARAMS"
TG=$PULL_TG

for v in SANDLION_DIR LLVM_CONFIG BUILD_DIR SPEC; do
	if [ -z "${!v}" ]; then
		echo "$PARAMS: $v is not set" >&2
		exit 1
	fi
done
ROOT=${ROOT:-$BUILD_DIR}
export LC_ALL=C		# sort, comm and join agree on the order
for tool in nm sqlite3; do
	if ! command -v "$tool" > /dev/null; then
		echo "$tool not found" >&2
		exit 1
	fi
done

echo "== building $SANDLION_DIR with $LLVM_CONFIG"
make -C "$SANDLION_DIR" LLVM_CONFIG="$LLVM_CONFIG" || exit 1
TU_SYMBOLS="$SANDLION_DIR/tools/tu_symbols"

echo "== converting $SPEC into $TGS"
perl "$SANDLION_DIR/tools/barebear_tgs.pl" -i "$SPEC" -o "$TGS" || exit 1
BASE=$(awk -F'\t' '$1 == "B" { print $2; exit }' "$TGS")

# the TG, as gc_test.sh picks it
if [ -z "$TG" ]; then
	TG=$(awk -F'\t' '
		$1 == "T" { t = $3; targets[t] = 1; kind[t] = $2; n_obj[t] = 0 }
		$1 == "O" { n_obj[t]++ }
		$1 == "L" && $2 == 0 && $3 != "" { searched[t] = searched[t] " " $3 }
		END {
			for (t in searched) {
				if (kind[t] == "ar")
					continue;
				n = split(searched[t], list, " ")
				for (i = 1; i <= n; i++)
					if (targets[list[i]])
						ok[t] = 1
			}
			for (t in ok)
				if (t ~ /\/test-dlopen$/)
					dlopen = t
			if (dlopen != "") {
				print dlopen
				exit
			}
			for (t in ok)
				if (best == "" || n_obj[t] < n_obj[best])
					best = t
			print best
		}' "$TGS")
	if [ -z "$TG" ]; then
		echo "$TGS: no exe or so searches an archive of the build" >&2
		exit 1
	fi
fi

# the archives of the build the TG searches, once each
ARCHIVES=$(awk -F'\t' -v tg="$TG" '
	$1 == "T" { targets[$3] = 1; in_tg = ($3 == tg) }
	in_tg && $1 == "L" && $2 == 0 && $3 != "" { order[++n] = $3 }
	END { for (i = 1; i <= n; i++) if (targets[order[i]] && !seen[order[i]]++) print order[i] }' "$TGS")

echo "== testing $TG (base $BASE)"
rm -rf "$DB_DIR" "$OUT"
mkdir -p "$DB_DIR" "$OUT"
: > "$LOG"

for t in $ARCHIVES "$TG"; do
	echo "== collecting $t into $DB_DIR, stderr appended to $LOG"
	echo "==== $t" >> "$LOG"
	START=$(date +%s)
	"$SANDLION_DIR/sandlion" -b "$BUILD_DIR" -r "$ROOT" -D "$DB_DIR" -s "$TGS" -g "$t" 2>> "$LOG" || exit 1
	echo "   $(( $(date +%s) - START )) s"
done

# source -> object for the TG and the archives of the build it links (absolute; the TG list's paths are relative
# to the base)
awk -F'\t' -v OFS='\t' -v base="$BASE" -v tg="$TG" '
	{ lines[++n] = $0 }
	$1 == "T" { t = $3 }
	t == tg && $1 == "L" && $3 != "" { linked[$3] = 1 }
	END {
		linked[tg] = 1
		for (i = 1; i <= n; i++) {
			split(lines[i], f, "\t")
			if (f[1] == "T")
				t = f[3]
			if (f[1] == "O" && linked[t])
				print base "/" f[3], base "/" f[2]
		}
	}' "$TGS" | sort -u > "$OUT/objects"

# key: label; the TG's database file; its symbols as Sandlion has them (D/U source name)
db_of() {
	echo "$DB_DIR/$1.db"
}
symbols_of() {
	echo "$OUT/$(echo "$1" | tr '/' '_')"
}

# diagnostic SQL: the code in TU source $1 that refers to the stub of link name $2 (module scope, 2; see section 1)
reference_holders_sql() {
	echo "
	WITH RECURSIVE tu(id) AS (
		SELECT u.id FROM translation_units u JOIN files f ON f.id = u.file_id WHERE f.name = '$1'),
	bodies(lo, hi, fn, var) AS MATERIALIZED (
		SELECT f.tree_id, t.bound_right, f.id, NULL FROM functions f JOIN trees t ON t.id = f.tree_id
			WHERE f.tu_id = (SELECT id FROM tu)
		UNION
		SELECT v.initializer_id, t.bound_right, NULL, v.identifier FROM variables v
			JOIN trees t ON t.id = v.initializer_id
			WHERE v.scope_id = (SELECT id FROM scopes WHERE e_scope_type = 3 AND bind_id = (SELECT id FROM tu))
		UNION
		SELECT g.tree_id, gt.bound_right, g.id, NULL FROM bodies b JOIN trees n ON n.id BETWEEN b.lo AND b.hi
			JOIN functions g ON g.id = COALESCE(n.op_b, n.op_a) JOIN trees gt ON gt.id = g.tree_id
			WHERE +n.e_node_kind = 0x2A AND g.tu_id IS NULL),
	refs(fn, var, kind, target, cleanup) AS MATERIALIZED (
		SELECT b.fn, b.var, n.e_node_kind, COALESCE(n.op_b, n.op_a), p.e_node_kind IS 0x75
			FROM bodies b JOIN trees n ON n.id BETWEEN b.lo AND b.hi LEFT JOIN trees p ON p.id = n.id - 1
			WHERE +n.e_node_kind IN (0x2A, 0x28)),
	targets(kind, id) AS (
		SELECT 0x2A, f.id FROM functions f JOIN symbols s ON s.id = f.symbol_id JOIN scopes sc ON sc.id = s.scope_id
			WHERE s.name = '$2' AND sc.e_scope_type = 2
		UNION
		SELECT 0x28, v.id FROM variables v JOIN symbols s ON s.id = v.symbol_id JOIN scopes sc ON sc.id = s.scope_id
			WHERE s.name = '$2' AND sc.e_scope_type = 2),
	holders(fn, var) AS (
		SELECT DISTINCT r.fn, r.var FROM refs r JOIN targets g ON g.kind = r.kind AND g.id = r.target)
	SELECT CASE
		WHEN h.var IS NOT NULL THEN 'initializer of ' || h.var
		WHEN o.tu_id IS NOT NULL THEN 'function ' || o.name
		ELSE 'header function ' || o.name || ', called by: ' || (
			SELECT group_concat(DISTINCT COALESCE(c.name, r.var) || IIF(r.cleanup, ' (cleanup)', ''))
			FROM refs r LEFT JOIN functions c ON c.id = r.fn WHERE r.kind = 0x2A AND r.target = o.id)
		END
	FROM holders h LEFT JOIN functions o ON o.id = h.fn;"
}

{
echo
echo "== 1 per object: each TU against its own object file"
for t in $ARCHIVES "$TG"; do
	SYM=$(symbols_of "$t")
	"$TU_SYMBOLS" -d "$(db_of "$t")" > "$SYM.sandlion" || { echo "tu_symbols failed on $(db_of "$t")"; continue; }

	# the TUs' objects; a source compiled into several objects of these TGs is ambiguous and left out
	cut -f2 "$SYM.sandlion" | sort -u > "$SYM.sources"
	join -t $'\t' "$SYM.sources" "$OUT/objects" > "$SYM.objects"
	AMBIGUOUS=$(cut -f1 "$SYM.objects" | uniq -d | wc -l)
	cut -f1 "$SYM.objects" | uniq -u > "$SYM.unique"
	join -t $'\t' "$SYM.unique" "$SYM.objects" > "$SYM.map"
	NO_OBJECT=$(comm -23 "$SYM.sources" "$SYM.unique" | wc -l)

	# nm: "object: value type name" -> "source<TAB>name", through the map (object -> source)
	awk -F'\t' -v OFS='\t' '{ print $2, $1 }' "$SYM.map" | sort > "$SYM.byobject"
	cut -f2 "$SYM.map" | xargs -r nm -A -g --defined-only 2> /dev/null \
		| sed -n 's/^\([^:]*\):.* \([^ ]*\)$/\1\t\2/p' | sort -t $'\t' -k1,1 \
		| join -t $'\t' - "$SYM.byobject" | awk -F'\t' -v OFS='\t' '{ print $3, $2 }' | sort -u > "$SYM.nm.D"
	cut -f2 "$SYM.map" | xargs -r nm -A -u 2> /dev/null \
		| sed -n 's/^\([^:]*\):.* \([^ ]*\)$/\1\t\2/p' | sort -t $'\t' -k1,1 \
		| join -t $'\t' - "$SYM.byobject" | awk -F'\t' -v OFS='\t' '{ print $3, $2 }' | sort -u > "$SYM.nm.U"

	# Sandlion's, for the mapped TUs only; a versioned name as name@version
	for kind in D U; do
		awk -F'\t' -v OFS='\t' -v kind="$kind" '$1 == kind { print $2, ($4 == "" ? $3 : $3 "@" $4) }' "$SYM.sandlion" \
			| sort -u | join -t $'\t' - "$SYM.unique" | sort -u > "$SYM.db.$kind"
	done

	echo
	echo "=== $t: $(wc -l < "$SYM.unique") TUs compared ($NO_OBJECT without a single object of these TGs, $AMBIGUOUS of them in several)"
	comm -23 "$SYM.nm.D" "$SYM.db.D" > "$SYM.only_nm.D"
	comm -13 "$SYM.nm.D" "$SYM.db.D" > "$SYM.only_db.D"
	comm -23 "$SYM.nm.U" "$SYM.db.U" > "$SYM.only_nm.U"
	comm -13 "$SYM.nm.U" "$SYM.db.U" > "$SYM.only_db.U"
	echo "defined: $(wc -l < "$SYM.nm.D") by the objects, $(wc -l < "$SYM.db.D") by Sandlion"
	echo "  defined by an object, not by Sandlion (expect 0): $(wc -l < "$SYM.only_nm.D")"
	# diagnostic: where Sandlion has the name declared, when it has a function or variable row of that name
	head -20 "$SYM.only_nm.D" | while IFS=$'\t' read -r src name; do
		WHERE=$(sqlite3 "$(db_of "$t")" "
			SELECT group_concat(DISTINCT fl.name) FROM (
				SELECT declaration_id AS d FROM functions WHERE name = '$name'
				UNION SELECT declaration_id FROM variables WHERE identifier = '$name') r
			JOIN declarations d ON d.id = r.d JOIN source_locations l ON l.id = d.src_loc_id
			JOIN files fl ON fl.id = l.file_id;")
		echo "    $src	$name	(declared in: ${WHERE:-no row})"
	done
	echo "  defined by Sandlion, not by the object (expect 0): $(wc -l < "$SYM.only_db.D")"
	head -20 "$SYM.only_db.D" | sed 's/^/    /'
	echo "undefined: $(wc -l < "$SYM.nm.U") in the objects, $(wc -l < "$SYM.db.U") in Sandlion"
	echo "  in an object, not in Sandlion (calls the compiler adds; by name, the most frequent 25):" \
		"$(wc -l < "$SYM.only_nm.U")"
	cut -f2 "$SYM.only_nm.U" | sort | uniq -c | sort -rn | head -25 | sed 's/^/   /'
	echo "  in Sandlion, not in the object (references in code the compiler dropped; the most frequent 25):" \
		"$(wc -l < "$SYM.only_db.U")"
	cut -f2 "$SYM.only_db.U" | sort | uniq -c | sort -rn | head -25 | sed 's/^/   /'
	# diagnostic: for each name only one TU has here, where that TU's code refers to it: a function of the TU's
	# own source, a variable's initializer, or a header function the TU's code calls (then the functions calling it,
	# "cleanup" when the call is a cleanup call, implicit_call_expr 0x75); 0x2A func_ref, 0x28 var_ref
	echo "  of these, the names one TU has, and where its code refers to them (first 40):"
	awk -F'\t' 'NR == FNR { n[$2]++; next } n[$2] == 1' "$SYM.only_db.U" "$SYM.only_db.U" | head -40 \
		| while IFS=$'\t' read -r src name; do
		echo "    $src	$name"
		sqlite3 "$(db_of "$t")" "$(reference_holders_sql "$src" "${name%@*}")" | sed 's/^/        /'
	done
done

# 2 the TG's output
OUTPUT="$BASE/$TG"
SYM=$(symbols_of "$TG")
LINKER='^(_init|_fini|_edata|_end|__bss_start|__dso_handle|_GLOBAL_OFFSET_TABLE_|_DYNAMIC|__GNU_EH_FRAME_HDR|__TMC_END__|_IO_stdin_used|__data_start|data_start|_start|__(start|stop)_.*|__(init|fini|preinit)_array_(start|end))$'
echo
echo "== 2 linked output: $OUTPUT"
if [ ! -f "$OUTPUT" ]; then
	echo "not built: no $OUTPUT"
else
	NM_FLAGS=""
	if ! nm "$OUTPUT" > /dev/null 2>&1 || [ -z "$(nm "$OUTPUT" 2> /dev/null | head -1)" ]; then
		NM_FLAGS="-D"
		echo "no .symtab (stripped): the dynamic symbols only"
	fi
	nm $NM_FLAGS --defined-only "$OUTPUT" 2> /dev/null | awk '{ print $2 "\t" $3 }' > "$OUT/output.defined"
	# global definitions; absolute ones (A) are the version script's version nodes (LIBSYSTEMD_209), the linker's
	awk -F'\t' '$1 ~ /[A-Z]/ && $1 != "A" { print $2 }' "$OUT/output.defined" | sed 's/@.*//' | sort -u > "$OUT/output.D.global"
	awk -F'\t' '$1 == "A" { print $2 }' "$OUT/output.defined" | sed 's/@.*//' | sort -u > "$OUT/output.D.version_nodes"
	cut -f2 "$OUT/output.defined" | sed 's/@.*//' | sort -u > "$OUT/output.D.all"
	nm $NM_FLAGS -u "$OUTPUT" 2> /dev/null | awk '{ print $NF }' | sed 's/@.*//' | sort -u > "$OUT/output.U"

	awk -F'\t' '$1 == "D" { print $3 }' "$SYM.sandlion" | sort -u > "$OUT/sandlion.D"
	awk -F'\t' '$1 == "U" { print $3 }' "$SYM.sandlion" | sort -u | comm -23 - "$OUT/sandlion.D" > "$OUT/sandlion.unbound"

	comm -23 "$OUT/output.D.global" "$OUT/sandlion.D" > "$OUT/only_output.D"
	grep -Ev "$LINKER" "$OUT/only_output.D" > "$OUT/only_output.D.rest"
	echo "global definitions in the output, not Sandlion's (expect 0 beyond the linker's own):" \
		"$(wc -l < "$OUT/only_output.D.rest") (+ $(( $(wc -l < "$OUT/only_output.D") - $(wc -l < "$OUT/only_output.D.rest") )) the linker's," \
		"$(wc -l < "$OUT/output.D.version_nodes") version nodes)"
	head -30 "$OUT/only_output.D.rest" | sed 's/^/    /'
	comm -23 "$OUT/sandlion.D" "$OUT/output.D.all" > "$OUT/only_sandlion.D"
	echo "Sandlion's definitions not in the output (dropped by --gc-sections, or wrong): $(wc -l < "$OUT/only_sandlion.D")" \
		"of $(wc -l < "$OUT/sandlion.D")"
	head -20 "$OUT/only_sandlion.D" | sed 's/^/    /'
	comm -23 "$OUT/output.U" "$OUT/sandlion.unbound" > "$OUT/only_output.U"
	# those no object of the TG references come from the inputs outside the build the linker adds (crt files,
	# libc_nonshared.a through libc.so's linker script: _ITM_*, __cxa_finalize, __gmon_start__, __progname)
	cut -f2 "$SYM.nm.U" | sort -u > "$OUT/objects.U"
	comm -12 "$OUT/only_output.U" "$OUT/objects.U" > "$OUT/only_output.U.rest"
	comm -23 "$OUT/only_output.U" "$OUT/objects.U" > "$OUT/only_output.U.outside"
	echo "undefined in the output, not left unbound by Sandlion's static link (expect only calls the compiler adds):" \
		"$(wc -l < "$OUT/only_output.U.rest") (+ $(wc -l < "$OUT/only_output.U.outside") from inputs outside the build:" \
		"$(tr '\n' ' ' < "$OUT/only_output.U.outside"))"
	# diagnostic: the TUs whose objects reference each of them
	head -40 "$OUT/only_output.U.rest" | while read -r name; do
		FROM=$(awk -F'\t' -v name="$name" '$2 == name { print $1 }' "$SYM.nm.U" | sed 's|.*/||' | sort -u \
			| head -5 | tr '\n' ' ')
		echo "    $name	(referenced by: $FROM)"
	done
	comm -13 "$OUT/output.U" "$OUT/sandlion.unbound" > "$OUT/only_sandlion.U"
	echo "left unbound by Sandlion, not undefined in the output (their code dropped, or wrong): $(wc -l < "$OUT/only_sandlion.U")" \
		"of $(wc -l < "$OUT/sandlion.unbound")"
	head -20 "$OUT/only_sandlion.U" | sed 's/^/    /'

	# 3 members Sandlion did not pull: none should define a symbol the output has and Sandlion does not
	echo
	echo "== 3 pulled: members not pulled whose definitions are in the output"
	cut -f2 "$SYM.sandlion" | sort -u > "$OUT/tg.sources"
	: > "$OUT/unpulled.D"
	for a in $ARCHIVES; do
		ASYM=$(symbols_of "$a")
		awk -F'\t' -v OFS='\t' '$1 == "D" { print $2, $3 }' "$ASYM.sandlion" | sort -u \
			| join -t $'\t' -v 1 - "$OUT/tg.sources" >> "$OUT/unpulled.D"
	done
	sort -t $'\t' -k2,2 "$OUT/unpulled.D" | join -t $'\t' -1 2 -2 1 - "$OUT/output.D.all" \
		| join -t $'\t' -v 1 - "$OUT/sandlion.D" > "$OUT/unpulled.in_output"
	echo "members not pulled: $(cut -f2 "$OUT/unpulled.D" | sort -u | wc -l); definitions of theirs in the output" \
		"that Sandlion does not have (expect 0): $(wc -l < "$OUT/unpulled.in_output")"
	head -30 "$OUT/unpulled.in_output" | sed 's/^/    /'
fi

# [Claude] 0.9.0 6a 4 the dynamic link: what the output's dynamic symbol table (nm -D, from the binary the linker
# built) exports and imports, against Sandlion's dynamic scope (e_scope_type 1): an export has the definition
# (p_entity_id), an import none. Versions as nm prints them: name@@NODE (default) or name@NODE
if [ -f "$OUTPUT" ]; then
	echo
	echo "== 4 dynamic: the output's dynamic symbol table against Sandlion's dynamic scope"
	# exports: global definitions, without the version nodes' own absolute symbols (A)
	nm -D --defined-only --with-symbol-versions "$OUTPUT" 2> /dev/null \
		| awk '$2 != "A" && $2 ~ /[A-Z]/ { print $3 }' | sort -u > "$OUT/output.dyn.D"
	sqlite3 "$(db_of "$TG")" "SELECT s.name || CASE WHEN s.version = '' THEN '' ELSE '@@' || s.version END
		FROM symbols s JOIN scopes sc ON sc.id = s.scope_id
		WHERE sc.e_scope_type = 1 AND s.p_entity_id IS NOT NULL;" | sort -u > "$OUT/sandlion.dyn.D"
	comm -23 "$OUT/output.dyn.D" "$OUT/sandlion.dyn.D" > "$OUT/only_output.dyn.D"
	comm -13 "$OUT/output.dyn.D" "$OUT/sandlion.dyn.D" > "$OUT/only_sandlion.dyn.D"
	echo "exports: $(wc -l < "$OUT/output.dyn.D") in the output, $(wc -l < "$OUT/sandlion.dyn.D") by Sandlion"
	echo "  exported by the output, not by Sandlion (expect 0): $(wc -l < "$OUT/only_output.dyn.D")"
	head -30 "$OUT/only_output.dyn.D" | sed 's/^/    /'
	echo "  exported by Sandlion, not by the output (expect 0): $(wc -l < "$OUT/only_sandlion.dyn.D")"
	head -30 "$OUT/only_sandlion.dyn.D" | sed 's/^/    /'

	# imports, by name (the version a reference binds to comes with 6b's binding against DT_NEEDED)
	nm -D --undefined-only "$OUTPUT" 2> /dev/null | awk '{ print $NF }' | sed 's/@.*//' | sort -u > "$OUT/output.dyn.U"
	sqlite3 "$(db_of "$TG")" "SELECT s.name FROM symbols s JOIN scopes sc ON sc.id = s.scope_id
		WHERE sc.e_scope_type = 1 AND s.p_entity_id IS NULL;" | sort -u > "$OUT/sandlion.dyn.U"
	comm -23 "$OUT/output.dyn.U" "$OUT/sandlion.dyn.U" > "$OUT/only_output.dyn.U"
	comm -12 "$OUT/only_output.dyn.U" "$OUT/objects.U" > "$OUT/only_output.dyn.U.rest"
	comm -13 "$OUT/output.dyn.U" "$OUT/sandlion.dyn.U" > "$OUT/only_sandlion.dyn.U"
	echo "imports: $(wc -l < "$OUT/output.dyn.U") in the output, $(wc -l < "$OUT/sandlion.dyn.U") by Sandlion"
	echo "  imported by the output, not by Sandlion (expect only calls the compiler adds):" \
		"$(wc -l < "$OUT/only_output.dyn.U.rest") (+ $(( $(wc -l < "$OUT/only_output.dyn.U") - $(wc -l < "$OUT/only_output.dyn.U.rest") ))" \
		"from inputs outside the build)"
	head -30 "$OUT/only_output.dyn.U.rest" | sed 's/^/    /'
	# [Claude] Sandlion's imports the output lacks, by cause, from the binaries: a name the output defines itself
	# (.symtab: the linker's __start_/__stop_, a definition from an input outside the build such as
	# libc_nonshared.a), a name no object references (a library call the compiler replaced or inlined), the rest
	comm -12 "$OUT/only_sandlion.dyn.U" "$OUT/output.D.all" > "$OUT/only_sandlion.dyn.U.defined"
	comm -23 "$OUT/only_sandlion.dyn.U" "$OUT/output.D.all" | comm -23 - "$OUT/objects.U" > "$OUT/only_sandlion.dyn.U.dropped"
	comm -23 "$OUT/only_sandlion.dyn.U" "$OUT/output.D.all" | comm -12 - "$OUT/objects.U" > "$OUT/only_sandlion.dyn.U.rest"
	echo "  imported by Sandlion, not by the output: $(wc -l < "$OUT/only_sandlion.dyn.U")"
	echo "    the output defines them itself (linker-defined, inputs outside the build): $(wc -l < "$OUT/only_sandlion.dyn.U.defined")"
	sed 's/^/      /' "$OUT/only_sandlion.dyn.U.defined" | head -20
	echo "    no object references them (calls the compiler replaced or inlined): $(wc -l < "$OUT/only_sandlion.dyn.U.dropped")"
	sed 's/^/      /' "$OUT/only_sandlion.dyn.U.dropped" | head -20
	echo "    the rest (expect 0): $(wc -l < "$OUT/only_sandlion.dyn.U.rest")"
	sed 's/^/      /' "$OUT/only_sandlion.dyn.U.rest" | head -30
fi

# diagnostic: the TG database's builtin rows (FN_BUILTIN): compiler builtins only, no library function (strlen,
# malloc) should be among them
echo
echo "== builtin rows in $(db_of "$TG") (compiler builtins only; a library function here is a missed symbol)"
sqlite3 "$(db_of "$TG")" "SELECT count(*) FROM functions WHERE flags & 4;"
sqlite3 "$(db_of "$TG")" "SELECT name FROM functions WHERE flags & 4 AND name NOT LIKE '\_\_builtin\_%' ESCAPE '\\'
	ORDER BY name LIMIT 60;" | tr '\n' ' ' | fold -s -w 110 | sed 's/^/    /'
echo

echo
echo "== sandlion errors in $LOG (lines with 'cannot' or ' - '; first 20)"
grep -E "cannot| - " "$LOG" | head -20
} | tee "$REPORT"
