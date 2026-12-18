#!/bin/bash
# [Claude] 0.9.0 profile: build sandlion with frame pointers, collect one TG under perf, and report where the time
# goes: wall against CPU time (CPU far below wall means waiting on I/O, not computing), the share of each library
# (sandlion, libclang, libclang-cpp, sqlite, glib, libc), the most expensive functions by their own time, and
# sandlion's functions by inclusive time (what they and everything they call cost)
#
# Run it from any directory holding profile_test.params; the files it makes go in that directory:
#	profile_test.tgs	the TG list of SPEC (remade on every run)
#	profile_test.db		the TG's database (removed and remade on every run)
#	profile_test.perf.data	perf's samples (removed and remade on every run; ~100-300 MB for libbasic)
#	profile_test.log	sandlion's stderr
#	profile_test.report	the report, also printed
#
# profile_test.params (shell assignments):
#	SANDLION_DIR=/path/to/sandlion		the Sandlion repo (Redwood copy)
#	LLVM_CONFIG=/usr/lib/llvm-23/bin/llvm-config
#	BUILD_DIR=/path/to/build		directory holding compile_commands.json
#	ROOT=/path/to/source			project root, files under it are native (default BUILD_DIR)
#	SPEC=/path/to/barebear.json		the barebear spec
#	TG=build/src/basic/libbasic.a		the TG to collect, as its T line in the TG list names it
#	FREQ=99					samples per second (optional, default 99)
#
# Needs perf (Debian: linux-perf) and /usr/bin/time (Debian: time), and kernel.perf_event_paranoid at 1 or lower
# (sudo sysctl kernel.perf_event_paranoid=1)

PARAMS=./profile_test.params
TGS=./profile_test.tgs
DB=./profile_test.db
DATA=./profile_test.perf.data
LOG=./profile_test.log
REPORT=./profile_test.report

if [ ! -f "$PARAMS" ]; then
	echo "no $PARAMS in $(pwd); it needs SANDLION_DIR, LLVM_CONFIG, BUILD_DIR, SPEC, TG, and optionally ROOT, FREQ" >&2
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
FREQ=${FREQ:-99}

for tool in perf /usr/bin/time; do
	if ! command -v "$tool" > /dev/null; then
		echo "$tool not found (Debian: linux-perf for perf, time for /usr/bin/time)" >&2
		exit 1
	fi
done

# perf refused an unprivileged user even at level 2 on deneb (Debian's default is higher): 1 is needed
PARANOID=$(cat /proc/sys/kernel/perf_event_paranoid 2> /dev/null)
if [ -n "$PARANOID" ] && [ "$PARANOID" -gt 1 ]; then
	echo "kernel.perf_event_paranoid is $PARANOID; perf needs 1 or lower: sudo sysctl kernel.perf_event_paranoid=1" >&2
	exit 1
fi

# a clean build with frame pointers, so perf can walk sandlion's own frames; the Makefile appends its flags to these
echo "== building $SANDLION_DIR with frame pointers"
make -C "$SANDLION_DIR" clean > /dev/null
CFLAGS="-fno-omit-frame-pointer" make -C "$SANDLION_DIR" LLVM_CONFIG="$LLVM_CONFIG" || exit 1

echo "== converting $SPEC into $TGS"
perl "$SANDLION_DIR/tools/barebear_tgs.pl" -i "$SPEC" -o "$TGS" || exit 1

rm -f "$DB" "$DB-wal" "$DB-shm" "$DATA" "$DATA.old"

# user-space samples only (":u"): level 2 does not allow sampling the kernel. The hardware cycle counter if the
# machine has one, otherwise the CPU clock (a VM often has no counters)
EVENT=cycles:u
if ! perf stat -q -e "$EVENT" true > /dev/null 2>&1; then
	EVENT=cpu-clock:u
fi

# perf samples on-CPU time; libclang is not built with frame pointers, so call graphs come from the stack copy (dwarf)
echo "== collecting TG $TG under perf ($EVENT, $FREQ samples/s), stderr in $LOG"
/usr/bin/time -v -o "$LOG.time" \
	perf record -q -e "$EVENT" -F "$FREQ" --call-graph dwarf,16384 -o "$DATA" -- \
	"$SANDLION_DIR/sandlion" -b "$BUILD_DIR" -r "$ROOT" -d "$DB" -s "$TGS" -g "$TG" 2> "$LOG"
STATUS=$?

# perf failing to start leaves no samples: show what it said
if [ ! -s "$DATA" ]; then
	echo "perf recorded nothing (exit status $STATUS); it said:" >&2
	head -20 "$LOG" >&2
	exit 1
fi

{
echo "== exit status $STATUS (perf's, or sandlion's under it); $(tail -2 "$LOG" | tr '\n' ' ')"
echo
echo "== wall and CPU time (CPU well below wall: waiting, mostly on the database's writes)"
grep -E 'Elapsed \(wall|User time|System time|Percent of CPU|Maximum resident' "$LOG.time"
echo
echo "== share of each library (own time)"
perf report -i "$DATA" --stdio --no-children --sort dso --percent-limit 0.5 2> /dev/null | grep -v '^#' | grep -v '^$'
echo
echo "== most expensive functions by own time, any library (first 40)"
perf report -i "$DATA" --stdio --no-children --sort dso,symbol --percent-limit 0.3 -g none 2> /dev/null \
	| grep -v '^#' | grep -v '^$' | head -40
echo
echo "== sandlion's functions by inclusive time: themselves and everything they call (first 40)"
# [Claude] --dsos keeps only samples taken in sandlion itself, so the inclusive time of sandlion's functions (mostly
# spent in libclang and SQLite under them) was lost; every entry is kept and sandlion's are picked by the dso column
perf report -i "$DATA" --stdio --children --sort dso,symbol --percent-limit 0.5 -g none 2> /dev/null \
	| awk '$3 == "sandlion"' | head -40
} | tee "$REPORT"
rm -f "$LOG.time"
