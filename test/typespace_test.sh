#!/bin/bash
# [Claude] 0.9.0 typespace test: build sandlion, collect a few translation groups of one build, each into its own
# fresh database, indexing each in one types.db (-T); report the index and the typespace signature, check the
# signature and each TG's composition signature independently, and check that recollecting a TG leaves them
# unchanged
#
# The TG list is cut down to the TGs named in TG_NAMES, so collecting them completes the build and the last run
# writes the typespace signature.
#
# Run it from any directory holding typespace_test.params; the files it makes go in that directory:
#	typespace_test.tgs	the TG list of SPEC cut down to TG_NAMES (remade on every run)
#	typespace_test.N.db	the database of the Nth TG of TG_NAMES (removed and remade on every run)
#	typespace_test.types.db	the build's types.db (removed and remade on every run)
#	typespace_test.log	sandlion's stderr, every run
#	typespace_test.report	the report, also printed
#
# typespace_test.params (shell assignments):
#	SANDLION_DIR=/path/to/sandlion		the Sandlion repo (Redwood copy)
#	LLVM_CONFIG=/usr/lib/llvm-23/bin/llvm-config
#	BUILD_DIR=/path/to/build		directory holding compile_commands.json
#	ROOT=/path/to/source			project root, files under it are native (default BUILD_DIR)
#	SPEC=/path/to/barebear.json		the barebear spec
#	TG_NAMES="build/src/basic/libbasic.a build/src/fundamental/libfundamental.a"
#						the TGs to collect, as their T lines in the TG list name them

PARAMS=./typespace_test.params
TGS=./typespace_test.tgs
TYPES=./typespace_test.types.db
LOG=./typespace_test.log
REPORT=./typespace_test.report

if [ ! -f "$PARAMS" ]; then
	echo "no $PARAMS in $(pwd); it needs SANDLION_DIR, LLVM_CONFIG, BUILD_DIR, SPEC, TG_NAMES, and optionally ROOT" >&2
	exit 1
fi
. "$PARAMS"
SANDLION_DIR=${SANDLION_DIR:-$SAPLING_DIR}	# [Claude] 0.9.0 5d a params file from before the rename names it SAPLING_DIR

for v in SANDLION_DIR LLVM_CONFIG BUILD_DIR SPEC TG_NAMES; do
	if [ -z "${!v}" ]; then
		echo "$PARAMS: $v is not set" >&2
		exit 1
	fi
done
ROOT=${ROOT:-$BUILD_DIR}

# build
echo "== building $SANDLION_DIR with $LLVM_CONFIG"
make -C "$SANDLION_DIR" LLVM_CONFIG="$LLVM_CONFIG" || exit 1

# the TG list, cut down to the B line and the T records (with their O, L and N lines) of TG_NAMES
echo "== converting $SPEC into $TGS, cut down to TG_NAMES"
perl "$SANDLION_DIR/tools/barebear_tgs.pl" -i "$SPEC" -o "$TGS.full" || exit 1
awk -F'\t' -v names="$TG_NAMES" '
	BEGIN { n = split(names, a, " "); for(i = 1; i <= n; i++) want[a[i]] = 1 }
	$1 == "B" { print; next }
	$1 == "T" { keep = ($3 in want) }
	keep' "$TGS.full" > "$TGS"
rm -f "$TGS.full"
for tg in $TG_NAMES; do
	if ! grep -qP "^T\t[^\t]*\t\Q$tg\E\t" "$TGS"; then
		echo "$TGS: no TG $tg" >&2
		exit 1
	fi
done

# collect each TG into its own database, indexing it in types.db
rm -f "$TYPES" "$TYPES-wal" "$TYPES-shm" ./typespace_test.*.db ./typespace_test.*.db-wal ./typespace_test.*.db-shm
: > "$LOG"

ts() {
	sqlite3 "$TYPES" "SELECT IFNULL(signature, 'NULL') FROM typespace;"
}

{
n=0
for tg in $TG_NAMES; do
	n=$((n + 1))
	START=$(date +%s)
	echo "-- TG $n $tg" >> "$LOG"
	"$SANDLION_DIR/sandlion" -b "$BUILD_DIR" -r "$ROOT" -d "./typespace_test.$n.db" -s "$TGS" -g "$tg" -T "$TYPES" 2>> "$LOG"
	STATUS=$?
	END=$(date +%s)
	echo "== TG $n $tg: exit status $STATUS, $((END - START)) s; typespace signature $(ts) (NULL until the last TG)"
done
echo

echo "== typespace"
sqlite3 -header -column "$TYPES" "SELECT base, signature FROM typespace;"
echo

echo "== TGs indexed: rows, and the TG database's type_signatures rows (expect equal)"
n=0
for tg in $TG_NAMES; do
	n=$((n + 1))
	sqlite3 -header -column "$TYPES" "
		ATTACH './typespace_test.$n.db' AS tg;
		SELECT b.id, b.v_filepath,
		       (SELECT COUNT(*) FROM type_index i WHERE i.tg_id = b.id) AS index_rows,
		       (SELECT COUNT(*) FROM tg.type_signatures) AS tg_rows
		  FROM build_tgs b WHERE b.v_filepath = '$tg';"
done
echo

# composition signature of the signatures sqlite3 prints, one per line
sign() {
	perl -MDigest::SHA=sha1 -ne 'chomp; $b .= pack("q>", $_); END { print unpack("q>", substr(sha1($b // ""), 0, 8)), "\n" }'
}

echo "== TG composition signatures: stored, and recomputed by perl from the TG database (expect equal)"
n=0
for tg in $TG_NAMES; do
	n=$((n + 1))
	STORED=$(sqlite3 "$TYPES" "SELECT signature FROM build_tgs WHERE v_filepath = '$tg';")
	CHECK=$(sqlite3 "./typespace_test.$n.db" "SELECT DISTINCT signature FROM type_signatures ORDER BY signature;" | sign)
	echo "$tg: stored $STORED, recomputed $CHECK"
done
echo

echo "== type signatures: distinct, and in more than one TG"
sqlite3 -header -column "$TYPES" "
	SELECT COUNT(DISTINCT signature) AS distinct_signatures,
	       (SELECT COUNT(*) FROM (SELECT signature FROM type_index GROUP BY signature
	                              HAVING COUNT(DISTINCT tg_id) > 1)) AS shared
	  FROM type_index;"
echo

echo "== typespace signature, recomputed by perl from type_index (expect equal)"
STORED=$(ts)
CHECK=$(sqlite3 "$TYPES" "SELECT DISTINCT signature FROM type_index ORDER BY signature;" | sign)
echo "stored $STORED, recomputed $CHECK"
echo

FIRST=${TG_NAMES%% *}
echo "== recollecting $FIRST with -f (expect the same signatures)"
TG_BEFORE=$(sqlite3 "$TYPES" "SELECT signature FROM build_tgs WHERE v_filepath = '$FIRST';")
echo "-- recollect $FIRST" >> "$LOG"
"$SANDLION_DIR/sandlion" -b "$BUILD_DIR" -r "$ROOT" -d "./typespace_test.1.db" -s "$TGS" -g "$FIRST" -T "$TYPES" -f 2>> "$LOG"
echo "exit status $?; typespace before $STORED, after $(ts)"
echo "$FIRST before $TG_BEFORE, after $(sqlite3 "$TYPES" "SELECT signature FROM build_tgs WHERE v_filepath = '$FIRST';")"
echo

echo "== sandlion errors in $LOG (lines with 'cannot' or ' - '; first 20)"
grep -E 'cannot| - ' "$LOG" | head -20
} | tee "$REPORT"
