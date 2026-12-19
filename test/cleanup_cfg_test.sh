#!/bin/bash
# [Claude] 0.9.0 6 Where cleanups (__attribute__((cleanup))) go in a function's CFG: Sandlion's, against GCC's and
# Clang's for the same function, compiled with the build's own command (compile_commands.json):
#	sandlion.txt	the function's basic blocks from the TG database: kind, nodes, predecessors, successors;
#			for a cleanup block, the variable and the line of its declaration
#	GCC, the passes in order ([Claude] the routing is decided in eh, not cfg):
#	gcc_gimple.txt	gimplify (-fdump-tree-gimple-lineno): each cleanup a try/finally around the rest of
#			its scope
#	gcc_eh.txt	eh (-fdump-tree-eh-lineno, tree-eh.cc): the try/finally lowered, the cleanup routed
#			onto the exits there are (copied, or one copy behind a finally_tmp switch); before
#			any CFG exists
#	gcc_cfg.txt	cfg (-fdump-tree-cfg-lineno): the basic blocks; "Removing basic block" lines are
#			blocks the cfg pass drops as unreachable
#	Clang:
#	clang_ir.txt	what Clang generates: the function's LLVM IR (-S -emit-llvm, the build's -O level),
#			extracted with llvm-extract
#	clang.txt	Clang's analyzer CFG for the function alone (debug.DumpCFG, -analyze-function), not
#			what codegen uses: CleanupFunction elements; a block with no Preds line is unreachable
# The functions are picked from the TG database, among those defined in a TU of the TG with a cleanup:
#	dead		every function with a cleanup block that no edge reaches (expect none: cfg.c makes no join or
#			exit nothing reaches, as Clang)
#	was_dead	the functions a previous run's report listed as dead, checked again
#	unreach		every function of a TU of the TG with a block in unreachable_blocks (cleanup or not)
#	goto break continue	PER_KIND each, the smallest, that hold that jump
#	return		PER_KIND, the smallest, with none of those jumps
# Reads ./cleanup_cfg_test.params, or without it ./profile_test.params (the same build):
#	SANDLION_DIR	the Sandlion repo (unused but for the message)
#	LLVM_CONFIG	llvm-config: its clang and llvm-extract make clang.txt and clang_ir.txt
#	BUILD_DIR	the build directory holding compile_commands.json
#	CFG_DB		the TG database, optional; by default the newest TG database that is not an archive's
#			in ./symbols_test.dbs or ./gc_test.dbs (made by those tests)
#	PER_KIND	optional, default 2
#	FUNCTIONS	optional: function names to take instead of the picks (all their definitions in the TG)
# Writes ./cleanup_cfg_test.out/<kind>/<function>.<id>/, ./cleanup_cfg_test.log, ./cleanup_cfg_test.report; at the
# report's end, the TG database's unreachable blocks by kind, each of them (function, block, kind, predecessors,
# file; entity-space functions too), and its cleanup blocks no edge reaches (expect 0)

PARAMS=./cleanup_cfg_test.params
OUT=./cleanup_cfg_test.out
LOG=./cleanup_cfg_test.log
REPORT=./cleanup_cfg_test.report

[ -f "$PARAMS" ] || PARAMS=./profile_test.params
if [ ! -f "$PARAMS" ]; then
	echo "no ./cleanup_cfg_test.params or ./profile_test.params in $(pwd); it needs LLVM_CONFIG, BUILD_DIR" >&2
	exit 1
fi
. "$PARAMS"

for v in LLVM_CONFIG BUILD_DIR; do
	if [ -z "${!v}" ]; then
		echo "$PARAMS: $v is not set" >&2
		exit 1
	fi
done
PER_KIND=${PER_KIND:-2}
for tool in sqlite3 jq realpath; do
	if ! command -v "$tool" > /dev/null; then
		echo "$tool not found" >&2
		exit 1
	fi
done
CLANG="$("$LLVM_CONFIG" --bindir)/clang"
LLVM_EXTRACT="$("$LLVM_CONFIG" --bindir)/llvm-extract"
for tool in "$CLANG" "$LLVM_EXTRACT"; do
	if [ ! -x "$tool" ]; then
		echo "no $tool" >&2
		exit 1
	fi
done
CDB="$BUILD_DIR/compile_commands.json"
if [ ! -f "$CDB" ]; then
	echo "no $CDB" >&2
	exit 1
fi

# the TG database
if [ -z "$CFG_DB" ]; then
	CFG_DB=$(find ./symbols_test.dbs ./gc_test.dbs -name '*.db' ! -name '*.a.db' -printf '%T@\t%p\n' 2> /dev/null \
		| sort -rn | head -1 | cut -f2)
fi
if [ ! -f "$CFG_DB" ]; then
	echo "no TG database (CFG_DB, or one in ./symbols_test.dbs or ./gc_test.dbs: run test/symbols_test.sh)" >&2
	exit 1
fi

# [Claude] the functions a previous run found with a cleanup block no edge reaches, checked again
WAS_DEAD=""
if [ -f "$REPORT" ]; then
	WAS_DEAD=$(awk '$1 == "dead" || $1 == "was_dead" { print $2 }' "$REPORT" | sort -u | tr '\n' ' ')
fi

rm -rf "$OUT"
mkdir -p "$OUT/.gcc" "$OUT/.clang"
: > "$LOG"
OUT_ABS=$(realpath "$OUT")
echo "== TG database $CFG_DB, compile commands $CDB, clang $CLANG"

# the compile commands by source file (absolute, normalized): index, directory
CMD_INDEX="$OUT/.commands"
jq -r 'to_entries[] | [.key, .value.directory, .value.file] | @tsv' "$CDB" \
	| while IFS=$'\t' read -r idx dir file; do
		case "$file" in
			/*)	path=$file ;;
			*)	path="$dir/$file" ;;
		esac
		printf '%s\t%s\t%s\n' "$(realpath -m -- "$path")" "$idx" "$dir"
	done > "$CMD_INDEX"

# the functions: kind, id, name, TU id, source file. A function's tree is its root node and everything up to the
# root's bound_right
FN_SQL="
WITH f AS (
	SELECT fn.id, fn.name, fn.tu_id, t.id AS lo, t.bound_right AS hi, fi.name AS file
	FROM functions fn
	JOIN trees t ON t.id = fn.tree_id
	JOIN translation_units tu ON tu.id = fn.tu_id
	JOIN files fi ON fi.id = tu.file_id
	WHERE fn.tu_id IS NOT NULL
),
cl AS (
	SELECT f.*,
		EXISTS (SELECT 1 FROM basic_blocks b WHERE b.function_id = f.id AND b.e_block_kind = 9
			AND NOT EXISTS (SELECT 1 FROM cfg_edges e WHERE e.dest_id = b.id)) AS dead,
		EXISTS (SELECT 1 FROM trees n WHERE n.id BETWEEN f.lo AND f.hi AND +n.e_node_kind = 27) AS has_goto,
		EXISTS (SELECT 1 FROM trees n WHERE n.id BETWEEN f.lo AND f.hi AND +n.e_node_kind = 24) AS has_break,
		EXISTS (SELECT 1 FROM trees n WHERE n.id BETWEEN f.lo AND f.hi AND +n.e_node_kind = 25) AS has_continue
	FROM f
	WHERE EXISTS (SELECT 1 FROM trees n WHERE n.id BETWEEN f.lo AND f.hi AND +n.e_node_kind = 117)
)"
if [ -n "$FUNCTIONS" ]; then
	names=""
	for fn in $FUNCTIONS; do
		names="$names${names:+,}'$fn'"
	done
	PICK_SQL="$FN_SQL SELECT 'named', id, name, tu_id, file FROM cl WHERE name IN ($names) ORDER BY name, id;"
else
	was_dead="''"
	for fn in $WAS_DEAD; do
		was_dead="$was_dead,'$fn'"
	done
	PICK_SQL="$FN_SQL
SELECT 'dead', id, name, tu_id, file FROM cl WHERE dead
UNION ALL SELECT 'was_dead', id, name, tu_id, file FROM cl WHERE NOT dead AND name IN ($was_dead)
UNION ALL SELECT 'unreach', f.id, f.name, f.tu_id, f.file FROM f WHERE EXISTS (SELECT 1 FROM unreachable_blocks u
	JOIN basic_blocks b ON b.id = u.block_id WHERE b.function_id = f.id)
UNION ALL SELECT * FROM (SELECT 'goto', id, name, tu_id, file FROM cl WHERE has_goto AND NOT dead
	ORDER BY hi - lo LIMIT $PER_KIND)
UNION ALL SELECT * FROM (SELECT 'break', id, name, tu_id, file FROM cl WHERE has_break AND NOT dead AND NOT has_goto
	ORDER BY hi - lo LIMIT $PER_KIND)
UNION ALL SELECT * FROM (SELECT 'continue', id, name, tu_id, file FROM cl WHERE has_continue AND NOT dead
	AND NOT has_goto AND NOT has_break ORDER BY hi - lo LIMIT $PER_KIND)
UNION ALL SELECT * FROM (SELECT 'return', id, name, tu_id, file FROM cl WHERE NOT dead AND NOT has_goto
	AND NOT has_break AND NOT has_continue ORDER BY hi - lo LIMIT $PER_KIND);"
fi

# Sandlion's blocks of one function. A cleanup block holds an implicit_call_expr laid out as callee func_ref (+1),
# addrof (+2), var_ref (+3) (expressions.c expr_add_cleanup_call)
sandlion_blocks() {
	sqlite3 -separator $'\t' "$CFG_DB" "
SELECT b.id,
	CASE b.e_block_kind WHEN 0 THEN 'normal' WHEN 1 THEN 'entry' WHEN 2 THEN 'exit' WHEN 3 THEN 'eval'
		WHEN 4 THEN 'loop_eval' WHEN 5 THEN 'loop_iter' WHEN 6 THEN 'case' WHEN 7 THEN 'default'
		WHEN 8 THEN 'return' WHEN 9 THEN 'cleanup' ELSE b.e_block_kind END,
	'nodes ' || coalesce(b.first_node_id, '-') || '..' || coalesce(b.last_node_id, '-'),
	'preds ' || coalesce((SELECT group_concat(e.origin_id, ',') FROM cfg_edges e WHERE e.dest_id = b.id), 'NONE'),
	'succs ' || coalesce((SELECT group_concat(e.dest_id, ',') FROM cfg_edges e WHERE e.origin_id = b.id), '-'),
	CASE WHEN b.e_block_kind = 9 THEN
		(SELECT cf.name || '(&' || v.identifier || ') line ' || l.line
		FROM trees c
		JOIN functions cf ON cf.id = c.op_a
		JOIN trees r ON r.id = b.first_node_id + 3
		JOIN variables v ON v.id = r.op_a
		JOIN declarations d ON d.id = v.declaration_id
		JOIN source_locations l ON l.id = d.src_loc_id
		WHERE c.id = b.first_node_id + 1)
	ELSE '' END,
	CASE WHEN b.id IN (SELECT block_id FROM unreachable_blocks) THEN 'UNREACHABLE' ELSE '' END
FROM basic_blocks b WHERE b.function_id = $1 ORDER BY b.id;"
}

# The compile command of a source file as arguments (in ARGS), without its output, dependency file and -c, and its
# directory (in DIR); 1 when the file has none
command_get() {
	local file=$1 idx cmd skip arg

	IFS=$'\t' read -r _ idx DIR < <(awk -F'\t' -v f="$file" '$1 == f { print; exit }' "$CMD_INDEX")
	[ -n "$idx" ] || return 1

	cmd=$(jq -r --argjson i "$idx" '.[$i] | if .arguments then (.arguments | @sh) else .command end' "$CDB")
	eval "set -- $cmd"
	ARGS=()
	skip=0
	for arg in "$@"; do
		if [ $skip -eq 1 ]; then
			skip=0
			continue
		fi

		case "$arg" in
			-o|-MF|-MQ|-MT)	skip=1 ;;
			-c|-MD|-MMD)	;;
			*)		ARGS+=("$arg") ;;
		esac
	done

	return 0
}

# Clang gets the command without -W options (as Sandlion parses it), its compiler replaced
clang_args() {
	local arg

	CLANG_ARGS=("$CLANG")
	for arg in "${ARGS[@]:1}"; do
		case "$arg" in
			-Wp,*|-Wl,*|-Wa,*)	CLANG_ARGS+=("$arg") ;;
			-W*)			;;
			*)			CLANG_ARGS+=("$arg") ;;
		esac
	done
}

echo "== picking functions"
sqlite3 -separator $'\t' "$CFG_DB" "$PICK_SQL" > "$OUT/.picked"
if [ ! -s "$OUT/.picked" ]; then
	echo "no functions picked" >&2
	exit 1
fi
awk -F'\t' '{ n[$1]++ } END { for (k in n) printf "   %-9s %d\n", k, n[k] }' "$OUT/.picked"

{
	echo "cleanup CFG comparison, TG database $CFG_DB"
	echo "per function: Sandlion's cleanup blocks no edge reaches; Sandlion's blocks in unreachable_blocks;"
	echo "Clang's analyzer blocks with a CleanupFunction and no predecessor; the GCC passes and Clang's IR are"
	echo "in the function's directory"
	printf '%-9s %-40s %8s %11s %8s  %s\n' kind function sandlion unreachable clang file
} > "$REPORT"

while IFS=$'\t' read -r kind fid name tu file; do
	dir="$OUT/$kind/$name.$fid"
	mkdir -p "$dir"
	sandlion_blocks "$fid" > "$dir/sandlion.txt"
	s_dead=$(awk -F'\t' '$2 == "cleanup" && $4 == "preds NONE"' "$dir/sandlion.txt" | wc -l)
	s_unreachable=$(sqlite3 "$CFG_DB" "SELECT COUNT(*) FROM unreachable_blocks u JOIN basic_blocks b ON b.id = u.block_id
		WHERE b.function_id = $fid;")
	c_dead="-"

	if ! command_get "$file"; then
		echo "$name ($file): no compile command" | tee -a "$LOG"
		printf '%-9s %-40s %8s %11s %8s  %s\n' "$kind" "$name" "$s_dead" "$s_unreachable" - "$file" >> "$REPORT"
		continue
	fi

	# GCC, once per TU: the whole TU's dumps of the gimple, eh and cfg passes, each cut to the function
	gdir="$OUT_ABS/.gcc/$tu"
	if [ ! -d "$gdir" ]; then
		mkdir -p "$gdir"
		echo "== $file: gcc" >> "$LOG"
		( cd "$DIR" && "${ARGS[@]}" -fdump-tree-gimple-lineno -fdump-tree-eh-lineno -fdump-tree-cfg-lineno \
			-dumpdir "$gdir/" -dumpbase tu.c -c -o /dev/null ) >> "$LOG" 2>&1
	fi
	for pass in gimple eh cfg; do
		gdump=$(ls "$gdir"/tu.c.*t.$pass 2> /dev/null | head -1)
		if [ -z "$gdump" ]; then
			echo "$name: no GCC $pass dump (see $LOG)" >> "$LOG"
			continue
		fi

		# [Claude] the gimple dump has no ";; Function" headers: a function starts at its declaration line
		# (column 0, "<type> <name> (") and ends at the "}" in column 0
		if [ "$pass" = gimple ]; then
			awk -v fn="$name" '
				!p && $0 !~ /^[ \[]/ && index($0, " " fn " (") > 0	{ p = 1 }
				p							{ print }
				p && /^}$/						{ exit }' "$gdump" > "$dir/gcc_$pass.txt"
		else
			awk -v fn="$name" '
				index($0, ";; Function " fn " (") == 1	{ p = 1; print; next }
				/^;; Function /				{ p = 0 }
				p' "$gdump" > "$dir/gcc_$pass.txt"
		fi
	done

	clang_args

	# Clang's IR, once per TU, cut to the function
	cdir="$OUT_ABS/.clang/$tu"
	if [ ! -d "$cdir" ]; then
		mkdir -p "$cdir"
		echo "== $file: clang IR" >> "$LOG"
		( cd "$DIR" && "${CLANG_ARGS[@]}" -S -emit-llvm -o "$cdir/tu.ll" ) >> "$LOG" 2>&1
	fi
	if [ -f "$cdir/tu.ll" ]; then
		"$LLVM_EXTRACT" --func="$name" -S "$cdir/tu.ll" -o "$dir/clang_ir.txt" >> "$LOG" 2>&1
	fi

	# Clang's analyzer CFG, the function alone; debug.DumpCFG writes to stderr, so its diagnostics are copied
	# to the log
	echo "== $file: clang $name" >> "$LOG"
	( cd "$DIR" && "${CLANG_ARGS[@]}" --analyze --analyzer-no-default-checks \
		-Xclang -analyzer-checker=debug.DumpCFG -Xclang -analyze-function="$name" -o /dev/null ) \
		> /dev/null 2> "$dir/clang.txt"
	grep -E '(error|warning):' "$dir/clang.txt" >> "$LOG"
	if [ -s "$dir/clang.txt" ]; then
		c_dead=$(awk '
			/^ \[B[0-9]+/	{ if (cl && !pr && !en) n++; cl = 0; pr = 0; en = /ENTRY/ }
			/CleanupFunction/	{ cl = 1 }
			/^   Preds/	{ pr = 1 }
			END		{ if (cl && !pr && !en) n++; print n + 0 }' "$dir/clang.txt")
	fi

	printf '%-9s %-40s %8s %11s %8s  %s\n' "$kind" "$name" "$s_dead" "$s_unreachable" "$c_dead" "$file" >> "$REPORT"
done < "$OUT/.picked"

# [Claude] the whole TG database: unreachable blocks by kind, and cleanup blocks no edge reaches
{
	echo
	echo "TG database: blocks in unreachable_blocks, by kind"
	sqlite3 -separator $'\t' "$CFG_DB" "SELECT k.label, COUNT(*) FROM unreachable_blocks u
		JOIN basic_blocks b ON b.id = u.block_id JOIN e_block_kind k ON k.id = b.e_block_kind
		GROUP BY k.label ORDER BY k.label;"
	echo "TG database: each block in unreachable_blocks: function, block, kind, predecessors, file"
	sqlite3 -separator $'\t' "$CFG_DB" "SELECT f.name, b.id, k.label,
		coalesce((SELECT group_concat(e.origin_id, ',') FROM cfg_edges e WHERE e.dest_id = b.id), 'NONE'),
		coalesce(fi.name, '(entity space)')
		FROM unreachable_blocks u
		JOIN basic_blocks b ON b.id = u.block_id
		JOIN e_block_kind k ON k.id = b.e_block_kind
		JOIN functions f ON f.id = b.function_id
		LEFT JOIN translation_units tu ON tu.id = f.tu_id
		LEFT JOIN files fi ON fi.id = tu.file_id
		ORDER BY f.name, b.id;"
	echo "TG database: cleanup blocks no edge reaches (expect 0): $(sqlite3 "$CFG_DB" "SELECT COUNT(*) FROM basic_blocks b
		WHERE b.e_block_kind = 9 AND NOT EXISTS (SELECT 1 FROM cfg_edges e WHERE e.dest_id = b.id);")"
} >> "$REPORT"

echo
cat "$REPORT"
echo
echo "== errors in $LOG (first 20)"
grep -E 'error:|cannot' "$LOG" | head -20		# [Claude] not 'error': it matched fill_iovec_perror_and_send
