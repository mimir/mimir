#!/usr/bin/env bash
# A/B of the code that the native backend generates: cycles per call of a compiled `main`, startup excluded.
set -euo pipefail
export LC_ALL=C

usage() {
    cat <<'EOF'
usage: scripts/native_ab.sh A B [-w W]... [-r N] [-c CPU] [-t SECONDS] [-O LEVEL]...
       scripts/native_ab.sh list

A and B are git revisions, built in a scratch worktree shared with scripts/oracle.sh, or `live` for the build tree.
Each workload is compiled by both, its `main` renamed to `mim_main`, and linked with a driver that calls it in a loop,
cycling through the workload's inputs; the iteration count is calibrated on A to about -t seconds (default 0.5).
A reference `llN` is B's `mim` with the `ll` backend and `clang -ON`, for each -O (repeatable; default 1: LLVM's
backend without its middle-end optimizations on top of ours).
A, B, and the references then run alternately for -r rounds (default 7) under `perf stat`, pinned to CPU -c (default 2).
Reports the median cycles, instructions, and branch misses per call, B relative to A and to each reference,
the spread of cycles over the rounds of A and B, and the code size.
Stop anything noisy first; plug in AC and pick the performance governor.

workloads (-w, repeatable; default: all built-in ones):
  mail_long    lit/regex/match_mail.mim on one long valid address
  mail_mixed   lit/regex/match_mail.mim on long addresses full of separators, valid and invalid
  mail_short   lit/regex/match_mail.mim on the short inputs of its RUN lines
  mail_reject  lit/regex/match_mail.mim on a long input without `@`
  NAME='FILE ARG...'  custom: a .mim (relative to the repository root) whose `main` takes argc/argv

environment: MIM_BUILD_DIR (default build), MIM_ORACLE_DIR (worktrees; default ${TMPDIR:-/tmp}/mim-oracle),
             MIM_NATIVE_DIR (outputs; default ${TMPDIR:-/tmp}/mim-native), MIM_JOBS
EOF
    exit "${1:-0}"
}

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${MIM_BUILD_DIR:-$root/build}"
wts="${MIM_ORACLE_DIR:-${TMPDIR:-/tmp}/mim-oracle}"
out="${MIM_NATIVE_DIR:-${TMPDIR:-/tmp}/mim-native}"
n="$(nproc)"
jobs="${MIM_JOBS:-$((n < 16 ? n : 16))}"
case "$(uname -m)" in
    x86_64) backend=x86 ;;
    aarch64 | arm64) backend=arm ;;
    *) echo "native_ab: no native backend for $(uname -m)" >&2; exit 1 ;;
esac

(($#)) || usage 1
case "$1" in
    -h | --help) usage ;;
    list) sed -n '/^workloads/,/^$/p' "$0" | sed -n 's/^  \([a-z_]*\) .*/\1/p'; exit 0 ;;
esac
(($# >= 2)) || usage 1
rev_a="$1" rev_b="$2"
shift 2
workloads=()
rounds=7
cpu=2
secs=0.5
ll_opts=()
while (($#)); do
    case "$1" in
        -w) workloads+=("$2"); shift ;;
        -r) rounds="$2"; shift ;;
        -c) cpu="$2"; shift ;;
        -t) secs="$2"; shift ;;
        -O) ll_opts+=("$2"); shift ;;
        -h | --help) usage ;;
        *) echo "native_ab: unknown argument '$1'" >&2; usage 1 ;;
    esac
    shift
done
((${#workloads[@]})) || workloads=(mail_long mail_mixed mail_short mail_reject)
((${#ll_opts[@]})) || ll_opts=(1)
refs=()
for o in "${ll_opts[@]}"; do refs+=("ll$o"); done

rep() { printf "%${2}s" "" | tr ' ' "$1"; }

# Prints the file and then the inputs of workload $1, one per line.
workload() {
    local mail=lit/regex/match_mail.mim
    case "$1" in
        mail_long) printf '%s\n' "$mail" "$(rep a 60000)@$(rep b 60000).de" ;;
        mail_mixed)
            local local_part domain
            local_part="$(for _ in $(seq 4000); do printf 'ab.c-d_e'; done)x"
            domain="$(for _ in $(seq 4000); do printf 'b-cd.'; done)de"
            printf '%s\n' "$mail" "$local_part@$domain" "$local_part@${domain%.de}" "$local_part@$domain#a"
            ;;
        mail_short)
            printf '%s\n' "$mail" test@cs.uni-saarland.de tester@test.de a@a.de test@a.test.de test.b@a.test.de \
                joachim..b@a.test.de test@cs.uni-sb tester@test test.de cs.uni-sb.de test@.a.test.de 'a@a.de#a' 'a@a.de/a'
            ;;
        mail_reject) printf '%s\n' "$mail" "$(rep a 120000)" ;;
        *=*)
            local spec="${1#*=}"
            # shellcheck disable=SC2086
            printf '%s\n' $spec
            ;;
        *) echo "native_ab: unknown workload '$1'" >&2; exit 1 ;;
    esac
}

# Prints the `mim` binary of revision $1.
mim_of() {
    if [[ $1 == live ]]; then
        echo "$build/bin/mim"
        return
    fi
    local sha wt
    sha="$(git -C "$root" rev-parse --short=12 "$1^{commit}")"
    wt="$wts/wt-$sha"
    if [[ ! -x $wt/build/bin/mim ]]; then
        [[ -d $wt ]] || git -C "$root" worktree add --detach "$wt" "$sha" >&2
        git -C "$wt" submodule update --init --recursive >&2
        local cache="$build/CMakeCache.txt" type gen cxx
        type="$(sed -n 's/^CMAKE_BUILD_TYPE:STRING=//p' "$cache")"
        gen="$(sed -n 's/^CMAKE_GENERATOR:INTERNAL=//p' "$cache")"
        cxx="$(sed -n 's/^CMAKE_CXX_COMPILER:[A-Z]*=//p' "$cache")"
        cmake -S "$wt" -B "$wt/build" -G "$gen" -DCMAKE_BUILD_TYPE="$type" -DCMAKE_CXX_COMPILER="$cxx" \
            -DBUILD_TESTING=OFF -DMIM_BUILD_PYTHON=OFF -DMIM_BUILD_DOCS=OFF -DMIM_BUILD_EXAMPLES=OFF >&2
        cmake --build "$wt/build" -j "$jobs" --target mim mim_all_plugins >&2
    fi
    echo "$wt/build/bin/mim"
}

mkdir -p "$out"
driver="$out/driver.c"
cat >"$driver" <<'EOF'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int mim_main(int, char**);

// usage: bench N FILE: calls mim_main N times, cycling through the lines of FILE as argv[1].
int main(int argc, char** argv) {
    if (argc != 3) return 1;
    long n = atol(argv[1]);
    FILE* f = fopen(argv[2], "r");
    if (!f) return 1;
    char** in = NULL;
    size_t num = 0, cap = 0, len = 0;
    char* line = NULL;
    for (ssize_t r; (r = getline(&line, &len, f)) > 0;) {
        if (line[r - 1] == '\n') line[r - 1] = '\0';
        if (num == cap) in = realloc(in, (cap = cap ? 2 * cap : 8) * sizeof(char*));
        in[num++] = strdup(line);
    }
    fclose(f);
    if (num == 0) return 1;
    long sum = 0;
    for (long i = 0; i != n; ++i) {
        char* args[] = {argv[0], in[i % num], NULL};
        sum += mim_main(2, args);
    }
    if (getenv("NATIVE_AB_CODES"))
        for (size_t i = 0; i != num; ++i) {
            char* args[] = {argv[0], in[i], NULL};
            printf("%d\n", mim_main(2, args));
        }
    return sum == 42424242;
}
EOF

mim_a="$(mim_of "$rev_a")"
mim_b="$(mim_of "$rev_b")"
echo "A = $rev_a ($mim_a)"
echo "B = $rev_b ($mim_b)"
for o in "${ll_opts[@]}"; do echo "ll$o = B with -p ll and clang -O$o"; done

# Builds variant $2 of workload directory $1 with `mim` $3 from FILE $4.
compile() {
    local dir="$1" v="$2" mim="$3" file="$4"
    (cd "$root" && "$mim" -p opt "$file" -p "$backend" -X "$backend:o=$dir/$v.s")
    clang -c "$dir/$v.s" -o "$dir/$v.o"
    link "$dir" "$v"
}

# Builds the references of workload directory $1 with `mim` $2 from FILE $3: the `ll` backend and `clang`.
compile_ll() {
    local dir="$1" mim="$2" file="$3"
    (cd "$root" && "$mim" -p opt "$file" -p ll -X "ll:o=$dir/ll.ll")
    for o in "${ll_opts[@]}"; do
        clang -O"$o" -c -Wno-override-module "$dir/ll.ll" -o "$dir/ll$o.o"
        link "$dir" "ll$o"
    done
}

link() {
    objcopy --redefine-sym main=mim_main "$1/$2.o"
    clang -O2 "$driver" "$1/$2.o" -o "$1/$2"
}

# Prints the median of the numbers on stdin.
median() { sort -g | awk '{ a[NR] = $1 } END { print (NR % 2 ? a[(NR + 1) / 2] : (a[NR / 2] + a[NR / 2 + 1]) / 2) }'; }

# Prints "cycles instructions branch-misses" of one run of binary $1 with $2 iterations on inputs $3.
measure() {
    local stat
    stat="$(mktemp)"
    taskset -c "$cpu" perf stat -x, -e cycles:u,instructions:u,branch-misses:u -o "$stat" "$1" "$2" "$3" >/dev/null || true
    awk -F, '$3 ~ /cycles/ { c = $1 } $3 ~ /instructions/ { i = $1 } $3 ~ /branch-misses/ { b = $1 }
             END { print c, i, b }' "$stat"
    rm -f "$stat"
}

printf '\n%-12s %12s %12s %8s' workload "A cyc/call" "B cyc/call" "B/A-1%"
for r in "${refs[@]}"; do printf ' %12s %8s' "$r cyc/call" "B/$r"; done
printf ' %8s %12s %12s %8s %8s\n' spread% "A ins/call" "B ins/call" "A miss" "B miss"
for w in "${workloads[@]}"; do
    name="${w%%=*}"
    dir="$out/$name"
    rm -rf "$dir"
    mkdir -p "$dir"
    mapfile -t spec < <(workload "$w")
    printf '%s\n' "${spec[@]:1}" >"$dir/inputs"
    compile "$dir" A "$mim_a" "${spec[0]}"
    compile "$dir" B "$mim_b" "${spec[0]}"
    compile_ll "$dir" "$mim_b" "${spec[0]}"
    for v in B "${refs[@]}"; do
        if ! diff -q <(NATIVE_AB_CODES=1 "$dir/A" 0 "$dir/inputs") <(NATIVE_AB_CODES=1 "$dir/$v" 0 "$dir/inputs") >/dev/null; then
            echo "native_ab: $name: A and $v disagree on the exit codes" >&2
            exit 1
        fi
    done
    same=""
    cmp -s "$dir/A.s" "$dir/B.s" && same=" (same code)"

    # Calibrate on A.
    iters=16
    while :; do
        t0="$(date +%s%N)"
        taskset -c "$cpu" "$dir/A" "$iters" "$dir/inputs" >/dev/null || true
        dt=$(($(date +%s%N) - t0))
        ((dt > 50000000 || iters > 1000000000)) && break
        iters=$((iters * 4))
    done
    iters="$(awk -v i="$iters" -v dt="$dt" -v s="$secs" 'BEGIN { n = int(i * s * 1e9 / dt); print n < 1 ? 1 : n }')"

    for v in A B "${refs[@]}"; do : >"$dir/$v.runs"; done
    for _ in $(seq "$rounds"); do
        for v in A B "${refs[@]}"; do measure "$dir/$v" "$iters" "$dir/inputs" >>"$dir/$v.runs"; done
    done
    col() { awk -v k="$2" -v n="$iters" '{ print $k / n }' "$1" | median; }
    # The largest relative range of cycles over the rounds of A and B.
    spread="$(for v in A B; do
        awk '{ lo = (NR == 1 || $1 < lo) ? $1 : lo; hi = ($1 > hi) ? $1 : hi } END { print (hi - lo) / lo }' "$dir/$v.runs"
    done | sort -g | tail -1)"
    ca="$(col "$dir/A.runs" 1)" cb="$(col "$dir/B.runs" 1)"
    printf '%-12s %12.1f %12.1f %+8.2f' "$name" "$ca" "$cb" "$(awk -v a="$ca" -v b="$cb" 'BEGIN { print 100 * (b - a) / a }')"
    for r in "${refs[@]}"; do
        cl="$(col "$dir/$r.runs" 1)"
        printf ' %12.1f %8.2f' "$cl" "$(awk -v l="$cl" -v b="$cb" 'BEGIN { print b / l }')"
    done
    printf ' %8.1f %12.1f %12.1f %8.2f %8.2f%s\n' "$(awk -v s="$spread" 'BEGIN { print 100 * s }')" \
        "$(col "$dir/A.runs" 2)" "$(col "$dir/B.runs" 2)" "$(col "$dir/A.runs" 3)" "$(col "$dir/B.runs" 3)" "$same"
    text() { size -A "$1" | awk '$1 == ".text" { print $2 }'; }
    sizes="A $(text "$dir/A.o"), B $(text "$dir/B.o")"
    for r in "${refs[@]}"; do sizes+=", $r $(text "$dir/$r.o")"; done
    printf '%-12s .text %s bytes; %s iterations x %s rounds\n' "" "$sizes" "$iters" "$rounds"
done
echo "outputs: $out"
