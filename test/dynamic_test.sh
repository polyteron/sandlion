#!/bin/bash
# [Claude] 0.9.0 6b The dynamic link against the binaries the linker built: an executable (or shared library) that
# links a shared library of the build (an N line with a path), the library collected first, then the executable.
#	1 provider exports	the library's dynamic scope against its own dynamic symbol table (nm -D
#				--defined-only --with-symbol-versions): name@@NODE, both ways (expect 0 each)
#	2 bindings		the executable's imports Sandlion bound to the library (dynamic_bindings), name@VERSION,
#				against the executable's undefined dynamic symbols the library defines (nm -D
#				--undefined-only --with-symbol-versions: the version it requires), both ways (expect 0)
#	3 left unbound		Sandlion's imports the library exports (by its binary) but Sandlion did not bind
#				(expect 0)
# The target, unless DYNAMIC_TG names it: of the executables that link a shared library of the build, the one with
# the fewest objects (its own; whole archives of the build add their members). Each TG's searched archives of the build are collected before it, as test/symbols_test.sh does.
# Reads ./dynamic_test.params, else ./symbols_test.params, else ./profile_test.params (the same build):
#	SANDLION_DIR, LLVM_CONFIG, BUILD_DIR, SPEC, ROOT (optional) as test/symbols_test.sh
#	DYNAMIC_TG	the TG, optional
# Writes ./dynamic_test.tgs, ./dynamic_test.dbs/, ./dynamic_test.out/, ./dynamic_test.log

PARAMS=./dynamic_test.params
TGS=./dynamic_test.tgs
DB_DIR=./dynamic_test.dbs
OUT=./dynamic_test.out
LOG=./dynamic_test.log

[ -f "$PARAMS" ] || PARAMS=./symbols_test.params
[ -f "$PARAMS" ] || PARAMS=./profile_test.params
if [ ! -f "$PARAMS" ]; then
	echo "no ./dynamic_test.params, ./symbols_test.params or ./profile_test.params in $(pwd)" >&2
	exit 1
fi
. "$PARAMS"

for v in SANDLION_DIR LLVM_CONFIG BUILD_DIR SPEC; do
	if [ -z "${!v}" ]; then
		echo "$PARAMS: $v is not set" >&2
		exit 1
	fi
done
ROOT=${ROOT:-$BUILD_DIR}
export LC_ALL=C		# sort and comm agree on the order
for tool in nm sqlite3; do
	if ! command -v "$tool" > /dev/null; then
		echo "$tool not found" >&2
		exit 1
	fi
done

echo "== building $SANDLION_DIR with $LLVM_CONFIG"
make -C "$SANDLION_DIR" LLVM_CONFIG="$LLVM_CONFIG" || exit 1

echo "== converting $SPEC into $TGS"
perl "$SANDLION_DIR/tools/barebear_tgs.pl" -i "$SPEC" -o "$TGS" || exit 1
BASE=$(awk -F'\t' '$1 == "B" { print $2; exit }' "$TGS")

# the TG: the executable with the fewest objects among those linking a shared library of the build
TG=$DYNAMIC_TG
if [ -z "$TG" ]; then
	TG=$(awk -F'\t' '
		$1 == "T" { t = $3; targets[t] = 1; kind[t] = $2; n_obj[t] = 0 }
		$1 == "O" { n_obj[t]++ }
		$1 == "N" && $2 != "" { needs[t] = needs[t] " " $2 }
		END {
			for (t in needs) {
				if (kind[t] != "exe")
					continue;
				n = split(needs[t], list, " ")
				for (i = 1; i <= n; i++)
					if (targets[list[i]] && (best == "" || n_obj[t] < n_obj[best]))
						best = t
			}
			print best
		}' "$TGS")
	if [ -z "$TG" ]; then
		echo "$TGS: no executable links a shared library of the build" >&2
		exit 1
	fi
fi

# the shared libraries of the build it links (N lines), in order
PROVIDERS=$(awk -F'\t' -v tg="$TG" '
	$1 == "T" { targets[$3] = 1; in_tg = ($3 == tg) }
	in_tg && $1 == "N" && $2 != "" { order[++n] = $2 }
	END { for (i = 1; i <= n; i++) if (targets[order[i]] && !seen[order[i]]++) print order[i] }' "$TGS")

# the archives of the build a TG searches, once each
archives_of() {
	awk -F'\t' -v tg="$1" '
		$1 == "T" { targets[$3] = 1; in_tg = ($3 == tg) }
		in_tg && $1 == "L" && $2 == 0 && $3 != "" { order[++n] = $3 }
		END { for (i = 1; i <= n; i++) if (targets[order[i]] && !seen[order[i]]++) print order[i] }' "$TGS"
}

db_of() {
	echo "$DB_DIR/$1.db"
}

echo "== testing $TG (base $BASE), linking: $(echo $PROVIDERS)"
rm -rf "$DB_DIR" "$OUT"
mkdir -p "$DB_DIR" "$OUT"
: > "$LOG"

# collection order: each provider after its archives, then the TG after its archives; a TG collected once
COLLECTED=""
for p in $PROVIDERS "$TG"; do
	for t in $(archives_of "$p") "$p"; do
		case " $COLLECTED " in
			*" $t "*)	continue ;;
		esac
		COLLECTED="$COLLECTED $t"
		echo "== collecting $t into $DB_DIR, stderr appended to $LOG"
		echo "==== $t" >> "$LOG"
		START=$(date +%s)
		"$SANDLION_DIR/sandlion" -b "$BUILD_DIR" -r "$ROOT" -D "$DB_DIR" -s "$TGS" -g "$t" 2>> "$LOG" || exit 1
		echo "   $(( $(date +%s) - START )) s"
	done
done

OUTPUT="$BASE/$TG"
if [ ! -f "$OUTPUT" ]; then
	echo "not built: no $OUTPUT"
	exit 1
fi

# 1 each provider's exports against its own binary
for p in $PROVIDERS; do
	P_OUT="$OUT/$(echo "$p" | tr '/' '_')"
	echo
	echo "== 1 provider exports: $p"
	nm -D --defined-only --with-symbol-versions "$BASE/$p" 2> /dev/null \
		| awk '$2 != "A" && $2 ~ /[A-Z]/ { print $3 }' | sort -u > "$P_OUT.binary.D"
	sqlite3 "$(db_of "$p")" "SELECT s.name || CASE WHEN s.version = '' THEN '' ELSE '@@' || s.version END
		FROM symbols s JOIN scopes sc ON sc.id = s.scope_id
		WHERE sc.e_scope_type = 1 AND s.p_entity_id IS NOT NULL;" | sort -u > "$P_OUT.sandlion.D"
	echo "exports: $(wc -l < "$P_OUT.binary.D") in the binary, $(wc -l < "$P_OUT.sandlion.D") by Sandlion"
	echo "  in the binary, not by Sandlion (expect 0): $(comm -23 "$P_OUT.binary.D" "$P_OUT.sandlion.D" | wc -l)"
	comm -23 "$P_OUT.binary.D" "$P_OUT.sandlion.D" | head -20 | sed 's/^/    /'
	# [Claude] diagnostic: what the library's database has under each name it lacks (__start_/__stop_ are ld's):
	# the function or variable rows, the TU, the storage class, the symbol's scope and visibility
	comm -23 "$P_OUT.binary.D" "$P_OUT.sandlion.D" | sed 's/@.*//' | grep -v '^__st\(art\|op\)_' | head -5 \
	| while read -r name; do
		echo "    $name in the database:"
		sqlite3 -separator ' ' "$(db_of "$p")" "
			SELECT '      function', f.id, coalesce(fi.name, '(entity space)'), 'symbol', coalesce(sc.e_scope_type, '-'),
				'visibility', coalesce(s.e_visibility_id, '-')
			FROM functions f LEFT JOIN translation_units tu ON tu.id = f.tu_id LEFT JOIN files fi ON fi.id = tu.file_id
			LEFT JOIN symbols s ON s.id = f.symbol_id LEFT JOIN scopes sc ON sc.id = s.scope_id WHERE f.name = '$name'
			UNION ALL
			SELECT '      variable', v.id, 'store class ' || v.e_store_class, 'symbol', coalesce(sc.e_scope_type, '-'),
				'visibility', coalesce(s.e_visibility_id, '-')
			FROM variables v LEFT JOIN symbols s ON s.id = v.symbol_id LEFT JOIN scopes sc ON sc.id = s.scope_id
			WHERE v.identifier = '$name'
			UNION ALL
			SELECT '      symbol', s.id, s.name, 'scope type', sc.e_scope_type, 'visibility', s.e_visibility_id
			FROM symbols s JOIN scopes sc ON sc.id = s.scope_id WHERE s.name = '$name';"
	done
	echo "  by Sandlion, not in the binary (expect 0): $(comm -13 "$P_OUT.binary.D" "$P_OUT.sandlion.D" | wc -l)"
	comm -13 "$P_OUT.binary.D" "$P_OUT.sandlion.D" | head -20 | sed 's/^/    /'
	# the names the provider's binary defines, for 2 and 3
	sed 's/@.*//' "$P_OUT.binary.D" >> "$OUT/providers.names"
done
sort -u -o "$OUT/providers.names" "$OUT/providers.names"

# 2 the TG's imports bound to its providers, with the version the binary requires
echo
echo "== 2 bindings: $TG"
nm -D --undefined-only --with-symbol-versions "$OUTPUT" 2> /dev/null | awk '{ print $NF }' | sort -u \
	> "$OUT/binary.U.all"
awk -F'@' 'NR == FNR { names[$1] = 1; next } names[$1]' "$OUT/providers.names" "$OUT/binary.U.all" \
	| sed 's/@@/@/' | sort -u > "$OUT/binary.U.provided"
sqlite3 "$(db_of "$TG")" "SELECT s.name || CASE WHEN s.version = '' THEN '' ELSE '@' || s.version END
	FROM dynamic_bindings b JOIN symbols s ON s.id = b.symbol_id;" | sort -u > "$OUT/sandlion.bound"
echo "imports the providers define: $(wc -l < "$OUT/binary.U.provided") in the binary, $(wc -l < "$OUT/sandlion.bound") bound by Sandlion"
echo "  in the binary, not bound so by Sandlion (expect 0): $(comm -23 "$OUT/binary.U.provided" "$OUT/sandlion.bound" | wc -l)"
comm -23 "$OUT/binary.U.provided" "$OUT/sandlion.bound" | head -30 | sed 's/^/    /'
echo "  bound by Sandlion, not so in the binary (expect 0): $(comm -13 "$OUT/binary.U.provided" "$OUT/sandlion.bound" | wc -l)"
comm -13 "$OUT/binary.U.provided" "$OUT/sandlion.bound" | head -30 | sed 's/^/    /'

# 3 Sandlion's imports a provider exports, left unbound
echo
echo "== 3 left unbound: Sandlion's imports a provider's binary exports"
sqlite3 "$(db_of "$TG")" "SELECT s.name FROM symbols s JOIN scopes sc ON sc.id = s.scope_id
	WHERE sc.e_scope_type = 1 AND s.p_entity_id IS NULL
	  AND s.id NOT IN (SELECT symbol_id FROM dynamic_bindings);" | sort -u | comm -12 - "$OUT/providers.names" \
	> "$OUT/sandlion.unbound"
echo "left unbound (expect 0): $(wc -l < "$OUT/sandlion.unbound")"
head -30 "$OUT/sandlion.unbound" | sed 's/^/    /'

echo
echo "== the runs' link lines (from $LOG)"
grep -E "^==== |dynamic link:|dynamic bind:|link_bind_needed" "$LOG"
echo
echo "== sandlion errors in $LOG (lines with 'cannot' or ' - '; first 20)"
grep -E "cannot| - " "$LOG" | head -20
