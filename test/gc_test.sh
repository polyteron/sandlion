#!/bin/bash
# [Claude] 0.9.0 step 4b Entity-space garbage collection. A TG that searches archives of the build is collected
# twice:
#	reference	fresh, with its link line as it is: the members ld pulls
#	work		first with every searched archive turned --whole-archive (every member collected), then
#			again with the link line as it is: the members not pulled are removed and the GC runs
# When the GC removes what only the removed members used, and nothing else, work ends with the same rows as
# reference, table by table (types aside: within a TG database they are not collected), and with no reference
# to a missing row.
# Reads ./gc_test.params, or without it ./profile_test.params (the same build):
#	SANDLION_DIR	the Sandlion repo to build and run
#	LLVM_CONFIG	llvm-config of the libclang to build against
#	BUILD_DIR	the build directory holding compile_commands.json
#	SPEC		the build's barebear.json
#	ROOT		project root, optional (default BUILD_DIR)
#	PULL_TG		the TG, optional; by default as test/pull_test.sh picks it (the one ending in /test-dlopen,
#			else the exe or so with the fewest objects that searches an archive of the build)
# The last run (work, as linked) parses nothing but removes members and collects garbage; when perf is usable
# (kernel.perf_event_paranoid 1 or lower) it runs under perf and the report ends with where its time went.
# Writes ./gc_test.tgs, ./gc_test.whole.tgs, ./gc_test.ref/ and ./gc_test.dbs/ (TG databases), ./gc_test.log,
# ./gc_test.perf.data, ./gc_test.report

PARAMS=./gc_test.params
TGS=./gc_test.tgs
WHOLE_TGS=./gc_test.whole.tgs
REF_DIR=./gc_test.ref
WORK_DIR=./gc_test.dbs
LOG=./gc_test.log
DATA=./gc_test.perf.data
REPORT=./gc_test.report

[ -f "$PARAMS" ] || PARAMS=./profile_test.params
if [ ! -f "$PARAMS" ]; then
	echo "no ./gc_test.params or ./profile_test.params in $(pwd); it needs SANDLION_DIR, LLVM_CONFIG, BUILD_DIR, SPEC" >&2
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

echo "== building $SANDLION_DIR with $LLVM_CONFIG"
make -C "$SANDLION_DIR" LLVM_CONFIG="$LLVM_CONFIG" || exit 1

echo "== converting $SPEC into $TGS"
perl "$SANDLION_DIR/tools/barebear_tgs.pl" -i "$SPEC" -o "$TGS" || exit 1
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
echo "== testing $TG"

# the archives of the build the TG searches, once each
ARCHIVES=$(awk -F'\t' -v tg="$TG" '
	$1 == "T" { targets[$3] = 1; in_tg = ($3 == tg) }
	in_tg && $1 == "L" && $2 == 0 && $3 != "" { order[++n] = $3 }
	END { for (i = 1; i <= n; i++) if (targets[order[i]] && !seen[order[i]]++) print order[i] }' "$TGS")
if [ -z "$ARCHIVES" ]; then
	echo "$TG searches no archive of the build" >&2
	exit 1
fi

# the same list with the TG's searched archives of the build made --whole-archive
awk -F'\t' -v OFS='\t' -v tg="$TG" '
	$1 == "T" { targets[$3] = 1 }
	{ lines[++n] = $0 }
	END {
		for (i = 1; i <= n; i++) {
			split(lines[i], f, "\t")
			if (f[1] == "T")
				in_tg = (f[3] == tg)
			if (in_tg && f[1] == "L" && f[2] == 0 && f[3] != "" && targets[f[3]])
				sub(/^L\t0\t/, "L\t1\t", lines[i])
			print lines[i]
		}
	}' "$TGS" > "$WHOLE_TGS"

rm -rf "$REF_DIR" "$WORK_DIR"
mkdir -p "$REF_DIR" "$WORK_DIR"
: > "$LOG"

run() {
	echo "== $1: $2 with $3 into $4, stderr appended to $LOG"
	echo "==== $1" >> "$LOG"
	START=$(date +%s)
	"$SANDLION_DIR/sandlion" -b "$BUILD_DIR" -r "$ROOT" -D "$4" -s "$3" -g "$2" 2>> "$LOG"
	STATUS=$?
	echo "   exit $STATUS, $(( $(date +%s) - START )) s"
	return $STATUS
}

for a in $ARCHIVES; do
	run "archive $a" "$a" "$TGS" "$REF_DIR" || exit 1
done
cp -r "$REF_DIR/." "$WORK_DIR/"
run reference "$TG" "$TGS" "$REF_DIR" || exit 1
run "work, whole" "$TG" "$WHOLE_TGS" "$WORK_DIR" || exit 1
# the last run under perf when it can sample this user's processes (cycles, else cpu-clock)
PROFILED=0
PARANOID=$(cat /proc/sys/kernel/perf_event_paranoid 2> /dev/null)
rm -f "$DATA"
if command -v perf > /dev/null && [ -n "$PARANOID" ] && [ "$PARANOID" -le 1 ]; then
	EVENT=cycles:u
	perf stat -q -e "$EVENT" true > /dev/null 2>&1 || EVENT=cpu-clock:u
	echo "== work, as linked: $TG with $TGS into $WORK_DIR under perf ($EVENT), stderr appended to $LOG"
	echo "==== work, as linked" >> "$LOG"
	START=$(date +%s)
	perf record -q -e "$EVENT" -F 49 --call-graph dwarf,8192 -o "$DATA" -- \
		"$SANDLION_DIR/sandlion" -b "$BUILD_DIR" -r "$ROOT" -D "$WORK_DIR" -s "$TGS" -g "$TG" 2>> "$LOG"
	WORK_STATUS=$?
	echo "   exit $WORK_STATUS, $(( $(date +%s) - START )) s"
	[ -s "$DATA" ] && PROFILED=1
else
	echo "== perf not usable (missing, or kernel.perf_event_paranoid $PARANOID above 1): the last run is not profiled"
	run "work, as linked" "$TG" "$TGS" "$WORK_DIR"
	WORK_STATUS=$?
fi

REF="$REF_DIR/$TG.db"
WORK="$WORK_DIR/$TG.db"

count() {
	sqlite3 "$1" "SELECT COUNT(*) FROM \"$2\";"
}

q() {
	sqlite3 -header -column "$1" "$2"
}

{
echo "== $TG: work's last run exit status $WORK_STATUS"
echo
echo "== the runs' summary lines (from $LOG)"
grep -E "^==== |archive members|no longer pulled|garbage collected|collected,|^static link:" "$LOG"
echo
echo "== rows per table, reference and work (expect the same)"
printf "%-20s %10s %10s %s\n" table reference work ""
for t in translation_units functions func_params variables symbols declarations source_locations scopes trees \
	 basic_blocks cfg_edges unreachable_blocks function_bodies raw_literals; do		# [Claude] 0.9.0 6 unreachable_blocks
	r=$(count "$REF" $t)
	w=$(count "$WORK" $t)
	printf "%-20s %10s %10s %s\n" $t "$r" "$w" "$([ "$r" = "$w" ] || echo DIFFERS)"
done
echo
echo "== types, not collected within a TG database (work keeps the removed members' types)"
printf "%-20s %10s %10s\n" table reference work
for t in derived_types prototypes records typedefs enumerations fields enum_constants; do
	printf "%-20s %10s %10s\n" $t "$(count "$REF" $t)" "$(count "$WORK" $t)"
done
echo
echo "== work: references to missing rows (expect 0 each)"
q "$WORK" "SELECT 'func_ref or var_ref to a missing row' AS check_, COUNT(*) AS n FROM trees n
     WHERE (n.e_node_kind = 0x2A AND COALESCE(n.op_b, n.op_a) NOT IN (SELECT id FROM functions))
        OR (n.e_node_kind = 0x28 AND COALESCE(n.op_b, n.op_a) NOT IN (SELECT id FROM variables))
   UNION ALL SELECT 'str_lit to a missing literal', COUNT(*) FROM trees n
     WHERE n.e_node_kind = 0x23 AND n.op_a NOT IN (SELECT id FROM raw_literals)
   UNION ALL SELECT 'tree root that is no function''s or initializer''s', COUNT(*) FROM trees r
     WHERE r.depth = 0 AND r.id NOT IN (SELECT tree_id FROM functions WHERE tree_id IS NOT NULL)
       AND r.id NOT IN (SELECT initializer_id FROM variables WHERE initializer_id IS NOT NULL)
   UNION ALL SELECT 'function_bodies to a missing function', COUNT(*) FROM function_bodies
     WHERE function_id NOT IN (SELECT id FROM functions)
   UNION ALL SELECT 'function or variable with a missing declaration', COUNT(*) FROM
     (SELECT declaration_id AS d FROM functions WHERE declaration_id IS NOT NULL UNION ALL SELECT declaration_id FROM variables)
     WHERE d NOT IN (SELECT id FROM declarations)
   UNION ALL SELECT 'function or variable with a missing symbol', COUNT(*) FROM
     (SELECT symbol_id AS s FROM functions WHERE symbol_id IS NOT NULL UNION ALL SELECT symbol_id FROM variables WHERE symbol_id IS NOT NULL)
     WHERE s NOT IN (SELECT id FROM symbols)
   UNION ALL SELECT 'declaration with a missing location', COUNT(*) FROM declarations
     WHERE src_loc_id NOT IN (SELECT id FROM source_locations)
        OR (src_range_end IS NOT NULL AND src_range_end NOT IN (SELECT id FROM source_locations))
   UNION ALL SELECT 'scope with a missing parent', COUNT(*) FROM scopes
     WHERE parent_id IS NOT NULL AND parent_id NOT IN (SELECT id FROM scopes)
   UNION ALL SELECT 'basic block of a missing function', COUNT(*) FROM basic_blocks
     WHERE function_id NOT IN (SELECT id FROM functions)
   UNION ALL SELECT 'unreachable block that is no block', COUNT(*) FROM unreachable_blocks
     WHERE block_id NOT IN (SELECT id FROM basic_blocks);"
echo
echo "== sandlion errors in $LOG (lines with 'cannot' or ' - '; first 20)"
grep -E "cannot| - " "$LOG" | head -20
if [ "$PROFILED" = 1 ]; then
	echo
	echo "== work, as linked: share of each library (own time)"
	perf report -i "$DATA" --stdio --no-children --sort dso -g none --percent-limit 0.5 2> /dev/null \
		| grep -v '^#' | grep -v '^$'
	echo
	echo "== work, as linked: most expensive functions by own time (first 30)"
	perf report -i "$DATA" --stdio --no-children --sort dso,symbol --percent-limit 0.3 -g none 2> /dev/null \
		| grep -v '^#' | grep -v '^$' | head -30
	echo
	echo "== work, as linked: sandlion's functions by inclusive time (first 30)"
	perf report -i "$DATA" --stdio --children --sort dso,symbol --percent-limit 0.5 -g none 2> /dev/null \
		| awk '$3 == "sandlion"' | head -30
fi
} 2>&1 | tee "$REPORT"
