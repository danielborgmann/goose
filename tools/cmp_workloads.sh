#!/bin/sh
# Compares the generated C of both workloads under two compilers (the bar's
# step 2), running all four compiles at once. The embedded runtime is left
# out of the comparison with --program, which compares from the program's
# includes on; without it the whole files are compared.
#
#   sh tools/cmp_workloads.sh [--program] <base goose.exe> <cand goose.exe> [outdir]
#
# Prints SAME or DIFF per workload, the number of differing lines, and the
# time the round took.
prog=0
if [ "$1" = "--program" ]; then prog=1; shift; fi
B=$(realpath "${1:?base exe}") C=$(realpath "${2:?candidate exe}")
O=${3:-${TEMP:-/tmp}/cmp_workloads}
mkdir -p "${O:?}"
R=$(cd "$(dirname "$0")/.." && pwd)
start=$(date +%s)
(cd "$R/build/work/apo/engine" && "$B" src/viewer.goose -o "$O/apo_b.c" >/dev/null 2>"$O/apo_b.err") &
(cd "$R/build/work/apo/engine" && "$C" src/viewer.goose -o "$O/apo_c.c" >/dev/null 2>"$O/apo_c.err") &
(cd "$R/build/work/nr/engine" && "$B" --include src/viewer_shim.h src/viewer.goose -o "$O/nr_b.c" >/dev/null 2>"$O/nr_b.err") &
(cd "$R/build/work/nr/engine" && "$C" --include src/viewer_shim.h src/viewer.goose -o "$O/nr_c.c" >/dev/null 2>"$O/nr_c.err") &
wait
# The program's own C: from its includes on, past the embedded runtime.
body() { awk '/^\/\* ---- includes ---- \*\//{p=1} p' "$1"; }
for w in apo nr; do
    for s in b c; do
        [ -s "$O/${w}_$s.c" ] || { echo "$w: no C from $s (see $O/${w}_$s.err)"; continue 2; }
    done
    if [ $prog = 1 ]; then
        body "$O/${w}_b.c" > "$O/${w}_b.prog"; body "$O/${w}_c.c" > "$O/${w}_c.prog"
        a="$O/${w}_b.prog" b="$O/${w}_c.prog"
    else
        a="$O/${w}_b.c" b="$O/${w}_c.c"
    fi
    if cmp -s "$a" "$b"; then echo "$w: SAME"
    else echo "$w: DIFF ($(diff "$a" "$b" | grep -c '^[<>]') lines; diff $a $b)"; fi
done
echo "round: $(( $(date +%s) - start ))s"
