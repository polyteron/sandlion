#!/bin/bash
# [Claude] 0.9.0 step 8.2 Archive members pulled: collects every archive of the build a TG searches (an L line
# without --whole-archive naming a T of the list), each as its own TG into the database directory, then the TG
# itself, which pulls from them; reports what each collected and what the TG pulled and linked.
# Reads ./pull_test.params, or without it ./profile_test.params (the same build):
#	SANDLION_DIR	the Sandlion repo to build and run
#	LLVM_CONFIG	llvm-config of the libclang to build against
#	BUILD_DIR	the build directory holding compile_commands.json
#	SPEC		the build's barebear.json
#	ROOT		project root, optional (default BUILD_DIR)
#	PULL_TG		the linking TG, its output as the TG list names it, optional; by default the TG whose output
#			ends in /test-dlopen (systemd's: one object, libbasic.a searched in a group), else the exe or so
#			with the fewest objects that searches an archive of the build. TG of profile_test.params is not used
#	FRESH		1: remove the database directory first, optional (default 1)
#	REF_GLOB	unbound symbols whose references are shown with the expressions they sit in, optional
#			(default 'ZSTD_*|LZ4*|BZ2_*': libraries systemd dlopens, which it does not link)
# Writes ./pull_test.tgs, ./pull_test.dbs/ (the TG databases), ./pull_test.log, ./pull_test.report

PARAMS=./pull_test.params
TGS=./pull_test.tgs
DB_DIR=./pull_test.dbs
LOG=./pull_test.log
REPORT=./pull_test.report

[ -f "$PARAMS" ] || PARAMS=./profile_test.params
if [ ! -f "$PARAMS" ]; then
	echo "no ./pull_test.params or ./profile_test.params in $(pwd); it needs SANDLION_DIR, LLVM_CONFIG, BUILD_DIR, SPEC" >&2
	exit 1
fi
. "$PARAMS"
SANDLION_DIR=${SANDLION_DIR:-$SAPLING_DIR}	# [Claude] 0.9.0 5d a params file from before the rename names it SAPLING_DIR
TG=$PULL_TG

for v in SANDLION_DIR LLVM_CONFIG BUILD_DIR SPEC; do
	if [ -z "${!v}" ]; then
		echo "$PARAMS: $v is not set" >&2
		exit 1
	fi
done
ROOT=${ROOT:-$BUILD_DIR}
FRESH=${FRESH:-1}
REF_GLOB=${REF_GLOB:-'ZSTD_*|LZ4*|BZ2_*'}
# REF_GLOB as an SQL condition on u.name: name GLOB 'a' OR name GLOB 'b' ...
REF_WHERE=$(echo "$REF_GLOB" | awk -F'|' '{ for (i = 1; i <= NF; i++) printf "%su.name GLOB '\''%s'\''", (i > 1 ? " OR " : ""), $i }')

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
	echo "== testing $TG"
fi
if ! grep -qP "^T\t[^\t]*\t\Q$TG\E\t" "$TGS"; then
	echo "$TGS: no TG $TG; its T lines: grep -P '^T\\t' $TGS" >&2
	exit 1
fi

# the archives of the build the TG searches, once each, in link order
ARCHIVES=$(awk -F'\t' -v tg="$TG" '
	$1 == "T" { targets[$3] = 1; in_tg = ($3 == tg) }
	in_tg && $1 == "L" && $2 == 0 && $3 != "" { order[++n] = $3 }
	END { for (i = 1; i <= n; i++) if (targets[order[i]] && !seen[order[i]]++) print order[i] }' "$TGS")
if [ -z "$ARCHIVES" ]; then
	echo "$TG searches no archive of the build (no L line with whole_archive 0 naming a T line)" >&2
	exit 1
fi

[ "$FRESH" = 1 ] && rm -rf "$DB_DIR"
mkdir -p "$DB_DIR"
: > "$LOG"

run() {
	echo "== collecting $1 into $DB_DIR/$1.db, stderr appended to $LOG"
	echo "==== $1" >> "$LOG"
	START=$(date +%s)
	"$SANDLION_DIR/sandlion" -b "$BUILD_DIR" -r "$ROOT" -D "$DB_DIR" -s "$TGS" -g "$1" 2>> "$LOG"
	STATUS=$?
	echo "   exit $STATUS, $(( $(date +%s) - START )) s"
	return $STATUS
}

for a in $ARCHIVES; do
	run "$a"
done
run "$TG"
TG_STATUS=$?

q() {
	sqlite3 -header -column "$1" "$2"
}

{
echo "== $TG exit status $TG_STATUS"
echo
for a in $ARCHIVES; do
	echo "== archive $a: members (TUs of its own DB) and its static link"
	q "$DB_DIR/$a.db" "SELECT COUNT(*) AS members FROM translation_units WHERE archive_id IS NULL;"
	awk -v a="$a" '$0 == "==== " a { on = 1; next } /^==== / { on = 0 } on && /^static link:/' "$LOG"
	echo
done
echo "== $TG: what it pulled (from its run's stderr)"
awk -v tg="$TG" '$0 == "==== " tg { on = 1; next } /^==== / { on = 0 }
	on && (/archive members|collected,|^static link:|searches archives|collect it first/)' "$LOG"
echo
echo "== $TG: TUs by archive (own: NULL) and whether the archive is --whole-archive"
q "$DB_DIR/$TG.db" "SELECT a.v_filepath AS archive, MAX(s.whole_archive) AS whole, COUNT(u.id) AS tus
     FROM translation_units u LEFT JOIN translation_groups a ON a.id = u.archive_id
     LEFT JOIN tg_static s ON s.archive_id = u.archive_id
    GROUP BY u.archive_id ORDER BY u.archive_id;"
echo
echo "== $TG: pulled members by source (first 40)"
q "$DB_DIR/$TG.db" "SELECT a.v_filepath AS archive, f.name AS source
     FROM translation_units u JOIN translation_groups a ON a.id = u.archive_id JOIN files f ON f.id = u.file_id
    ORDER BY a.v_filepath, f.name LIMIT 40;"
echo
echo "== $TG: undefined symbols left unbound after the static link (first 40; expect only what shared libraries"
echo "   and the outside world define)"
q "$DB_DIR/$TG.db" "SELECT u.name FROM symbols u JOIN scopes su ON su.id = u.scope_id AND su.e_scope_type = 2
    WHERE u.p_entity_id IS NULL ORDER BY u.name LIMIT 40;"
echo
# references (func_ref 0x2A, var_ref 0x28) by the stub they go through: op_b once linked, else op_a
echo "== $TG: unbound undefined symbols by the number of references to them in the trees (0: a stub no written"
echo "   expression uses, e.g. one seen only inside typeof or sizeof)"
q "$DB_DIR/$TG.db" "WITH refs(kind, stub, n) AS (
       SELECT e_node_kind, COALESCE(op_b, op_a), COUNT(*) FROM trees WHERE e_node_kind IN (0x28, 0x2A)
        GROUP BY e_node_kind, COALESCE(op_b, op_a)),
     unbound(name, kind, stub) AS (
       SELECT u.name, 0x2A, f.id FROM symbols u JOIN scopes su ON su.id = u.scope_id AND su.e_scope_type = 2
         JOIN functions f ON f.symbol_id = u.id WHERE u.p_entity_id IS NULL
       UNION ALL
       SELECT u.name, 0x28, v.id FROM symbols u JOIN scopes su ON su.id = u.scope_id AND su.e_scope_type = 2
         JOIN variables v ON v.symbol_id = u.id WHERE u.p_entity_id IS NULL)
   SELECT CASE WHEN n = 0 THEN 'none' ELSE 'some' END AS refs, COUNT(*) AS symbols,
          CASE WHEN n = 0 THEN GROUP_CONCAT(name, ' ') ELSE '' END AS names
     FROM (SELECT b.name, SUM(COALESCE(r.n, 0)) AS n FROM unbound b
             LEFT JOIN refs r ON r.kind = b.kind AND r.stub = b.stub GROUP BY b.name)
    GROUP BY n = 0;"
echo
echo "== $TG: references to unbound symbols matching $REF_GLOB, with the node kinds above them (parent,"
echo "   grandparent, great-grandparent) and the function or variable whose tree holds them (first 40)"
q "$DB_DIR/$TG.db" "WITH unbound(name, kind, stub) AS (
       SELECT u.name, 0x2A, f.id FROM symbols u JOIN scopes su ON su.id = u.scope_id AND su.e_scope_type = 2
         JOIN functions f ON f.symbol_id = u.id WHERE u.p_entity_id IS NULL AND ($REF_WHERE)
       UNION ALL
       SELECT u.name, 0x28, v.id FROM symbols u JOIN scopes su ON su.id = u.scope_id AND su.e_scope_type = 2
         JOIN variables v ON v.symbol_id = u.id WHERE u.p_entity_id IS NULL AND ($REF_WHERE)),
     hits(name, id, depth) AS (
       SELECT b.name, n.id, n.depth FROM unbound b JOIN trees n ON n.e_node_kind = b.kind AND COALESCE(n.op_b, n.op_a) = b.stub
        LIMIT 40)
   SELECT h.name, h.id AS node,
          (SELECT k.label FROM trees a JOIN e_tree_kind k ON k.id = a.e_node_kind
            WHERE a.id < h.id AND a.depth = h.depth - 1 ORDER BY a.id DESC LIMIT 1) AS parent,
          (SELECT k.label FROM trees a JOIN e_tree_kind k ON k.id = a.e_node_kind
            WHERE a.id < h.id AND a.depth = h.depth - 2 ORDER BY a.id DESC LIMIT 1) AS grandparent,
          (SELECT k.label FROM trees a JOIN e_tree_kind k ON k.id = a.e_node_kind
            WHERE a.id < h.id AND a.depth = h.depth - 3 ORDER BY a.id DESC LIMIT 1) AS great,
          (SELECT COALESCE(f.name, v.identifier) FROM trees r LEFT JOIN functions f ON f.tree_id = r.id
             LEFT JOIN variables v ON v.initializer_id = r.id
            WHERE r.id <= h.id AND r.depth = 0 ORDER BY r.id DESC LIMIT 1) AS owner
     FROM hits h ORDER BY h.name, h.id;"
echo
echo "== sandlion errors in $LOG (lines with 'cannot' or ' - '; first 20)"
grep -E "cannot| - " "$LOG" | head -20
} 2>&1 | tee "$REPORT"
