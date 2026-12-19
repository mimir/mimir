#!/usr/bin/env bash
# The native backend against LLVM's codegen alone: cycles per call of a kernel, both from the same `-p opt`.
set -euo pipefail
export LC_ALL=C

usage() {
    cat <<'EOF'
usage: scripts/backend_ab.sh [-w W]... [-a ARCH] [-r N] [-c CPU] [-t SECONDS] [-X ARG]...
       scripts/backend_ab.sh list

Compiles each workload with the build tree's `mim -p opt` twice: through the host's native backend (`x86` or `arm`),
and through `-p ll` and `llc -O2 -mcpu=ARCH` with no `opt` in between, so LLVM contributes only its codegen pipeline:
no vectorizer, unrolling, InstCombine, or GVN.
(`clang -O1`, the reference of `scripts/native_ab.sh`, rebuilds vector code from the lane-wise IR of `tensor`.)
The workload's unchanged driver calls its kernel; `ld --wrap` interposes a shim that first calls the kernel in a loop
for -t seconds (default 0.05) per round under `perf_event_open` and frees what it returns.
Both variants run alternately for -r processes (default 5), pinned to CPU -c (default 2), and must agree on the exit code.
Reports the median over the processes of each process's median over its rounds, per call: cycles, instructions, and
branch misses, native relative to llc, the spread of the native cycles over the processes, and the size of `.text`.
-a picks the µarch of both (`-X <backend>:arch=ARCH` and `-mcpu=ARCH`; default `x86-64-v3` or `generic`, the backends'
defaults); -X passes an argument to both `mim` runs, e.g. `-X tensor:vec-width=4`.
Stop anything noisy first; plug in AC and pick the performance governor.

workloads (-w, repeatable; default: all built-in ones):
  fc_t         lit/tensor/fc_exec.mim, `relu(x · Wᵀ + b)` on 6×40 · 40×8
  fc_odd       lit/tensor/fc_exec.mim on 5×33 · 33×7
  attn         lit/tensor/attn_exec.mim, an attention head on 4 tokens
  attn64       lit/tensor/attn_exec.mim on 64 tokens
  hlo_exec     lit/tensor/hlo_exec.mim, an MLP forward pass with batch 128
  hlo          lit/tensor/hlo.mim, a training step of that MLP
  hlo_train    lit/tensor/hlo_train.mim, a training step of a one-layer MLP
  reduce       lit/tensor/reduce_exec.mim
  gather       lit/tensor/gather_scatter_exec.mim
  generate     lit/tensor/generate_exec.mim
  dynamic      lit/tensor/exec_dynamic.mim with 3 arguments
  tiling_dyn   lit/tensor/tiling_dyn.mim with 1 argument
  mail_long    lit/regex/match_mail.mim on one long valid address, as in scripts/native_ab.sh
  mail_mixed   lit/regex/match_mail.mim on a long valid address full of separators
  mail_short   lit/regex/match_mail.mim on test@cs.uni-saarland.de
  mail_reject  lit/regex/match_mail.mim on a long input without `@`
  NAME='FILE DRIVER KERNEL [ARG...]'  custom: FILE and DRIVER relative to the repository root;
               DRIVER `-` and KERNEL `main` for a `main(argc, argv)` of FILE that gets the ARGs;
               otherwise KERNEL is NAME:NP with N pointer parameters and return type P,
               `p` (a pointer that the shim frees), `f` (float), or `i` (int)

environment: MIM_BUILD_DIR (default build), MIM_BACKEND_DIR (outputs; default ${TMPDIR:-/tmp}/mim-backend)
EOF
    exit "${1:-0}"
}

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${MIM_BUILD_DIR:-$root/build}"
out="${MIM_BACKEND_DIR:-${TMPDIR:-/tmp}/mim-backend}"
mim="$build/bin/mim"
case "$(uname -m)" in
    x86_64) backend=x86 arch=x86-64-v3 ;;
    aarch64 | arm64) backend=arm arch=generic ;;
    *) echo "backend_ab: no native backend for $(uname -m)" >&2; exit 1 ;;
esac

case "${1:-}" in
    -h | --help) usage ;;
    list) sed -n '/^workloads/,/^$/p' "$0" | sed -n 's/^  \([a-z][a-z_0-9]*\) .*/\1/p'; exit 0 ;;
esac
workloads=()
xargs_=()
procs=5
cpu=2
secs=0.05
while (($#)); do
    case "$1" in
        -w) workloads+=("$2"); shift ;;
        -a) arch="$2"; shift ;;
        -r) procs="$2"; shift ;;
        -c) cpu="$2"; shift ;;
        -t) secs="$2"; shift ;;
        -X) xargs_+=(-X "$2"); shift ;;
        -h | --help) usage ;;
        *) echo "backend_ab: unknown argument '$1'" >&2; usage 1 ;;
    esac
    shift
done
((${#workloads[@]})) || mapfile -t workloads < <("$0" list)

rep() { printf "%${2}s" "" | tr ' ' "$1"; }

# Prints FILE DRIVER KERNEL [ARG...] of workload $1.
workload() {
    local t=lit/tensor mail="lit/regex/match_mail.mim - main"
    case "$1" in
        fc_t) echo "$t/fc_exec.mim $t/fc_aux.cpp fc_t:3p" ;;
        fc_odd) echo "$t/fc_exec.mim $t/fc_aux.cpp fc_odd:3p" ;;
        attn) echo "$t/attn_exec.mim $t/attn_aux.cpp attn:4p" ;;
        attn64) echo "$t/attn_exec.mim $t/attn_aux.cpp attn64:4p" ;;
        hlo_exec) echo "$t/hlo_exec.mim $t/hlo_aux.cpp main_hlo:8p" ;;
        hlo) echo "$t/hlo.mim $t/hlo_step_aux.cpp main_hlo:8f" ;;
        hlo_train) echo "$t/hlo_train.mim $t/hlo_train_aux.cpp main_hlo:4f" ;;
        reduce) echo "$t/reduce_exec.mim - main" ;;
        gather) echo "$t/gather_scatter_exec.mim - main" ;;
        generate) echo "$t/generate_exec.mim - main" ;;
        dynamic) echo "$t/exec_dynamic.mim - main x y z" ;;
        tiling_dyn) echo "$t/tiling_dyn.mim - main x" ;;
        mail_long) echo "$mail $(rep a 60000)@$(rep b 60000).de" ;;
        mail_mixed) echo "$mail $(for _ in $(seq 4000); do printf 'ab.c-d_e'; done)x@$(for _ in $(seq 4000); do printf 'b-cd.'; done)de" ;;
        mail_short) echo "$mail test@cs.uni-saarland.de" ;;
        mail_reject) echo "$mail $(rep a 120000)" ;;
        *=*) echo "${1#*=}" ;;
        *) echo "backend_ab: unknown workload '$1'" >&2; exit 1 ;;
    esac
}

mkdir -p "$out"
shim="$out/shim.o"
cat >"$out/shim.c" <<'EOF'
#define _GNU_SOURCE
#include <linux/perf_event.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static int counter(uint64_t config, int group) {
    struct perf_event_attr a;
    memset(&a, 0, sizeof a);
    a.type           = PERF_TYPE_HARDWARE;
    a.size           = sizeof a;
    a.config         = config;
    a.disabled       = group < 0;
    a.exclude_kernel = 1;
    a.exclude_hv     = 1;
    a.read_format    = PERF_FORMAT_GROUP;
    return syscall(SYS_perf_event_open, &a, 0, -1, group, 0);
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + 1e-9 * t.tv_nsec;
}

static int less(const void* a, const void* b) {
    double x = *(const double*)a, y = *(const double*)b;
    return (x > y) - (x < y);
}

static double median(double* v, int n) {
    qsort(v, n, sizeof *v, less);
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}

// Calls `call(env)` in rounds of about BENCH_SECS each and appends "cycles instructions branch-misses" per call,
// each the median over BENCH_ROUNDS rounds, to BENCH_OUT; runs once without it.
void bench_run(void (*call)(void*), void* env) {
    const char* path = getenv("BENCH_OUT");
    if (!path) return;
    enum { Rounds = 9 };
    double secs = atof(getenv("BENCH_SECS"));
    long n      = 1;
    for (;; n *= 4) {
        double t0 = now();
        for (long i = 0; i != n; ++i) call(env);
        double dt = now() - t0;
        if (dt > secs / 4) {
            n = (long)(n * secs / dt) + 1;
            break;
        }
    }
    int group = counter(PERF_COUNT_HW_CPU_CYCLES, -1);
    int ins   = counter(PERF_COUNT_HW_INSTRUCTIONS, group);
    int miss  = counter(PERF_COUNT_HW_BRANCH_MISSES, group);
    if (group < 0 || ins < 0 || miss < 0) {
        perror("backend_ab: perf_event_open");
        exit(125);
    }
    double v[3][Rounds];
    for (int r = 0; r != Rounds; ++r) {
        uint64_t buf[4];
        ioctl(group, PERF_EVENT_IOC_RESET, PERF_IOC_FLAG_GROUP);
        ioctl(group, PERF_EVENT_IOC_ENABLE, PERF_IOC_FLAG_GROUP);
        for (long i = 0; i != n; ++i) call(env);
        ioctl(group, PERF_EVENT_IOC_DISABLE, PERF_IOC_FLAG_GROUP);
        if (read(group, buf, sizeof buf) != sizeof buf) exit(125);
        for (int k = 0; k != 3; ++k) v[k][r] = (double)buf[k + 1] / n;
    }
    FILE* f = fopen(path, "a");
    fprintf(f, "%.1f %.1f %.2f\n", median(v[0], Rounds), median(v[1], Rounds), median(v[2], Rounds));
    fclose(f);
}
EOF
clang -O2 -c "$out/shim.c" -o "$shim"

# Writes the C wrapper of kernel spec $1 (NAME:NP or main) to stdout.
wrapper() {
    echo 'void bench_run(void (*)(void*), void*);'
    if [[ $1 == main ]]; then
        echo 'int mim_main(int, char**);'
        echo 'struct args { int c; char** v; };'
        echo 'static void call(void* e) { struct args* a = e; mim_main(a->c, a->v); }'
        echo 'int main(int c, char** v) { struct args a = {c, v}; bench_run(call, &a); return mim_main(c, v); }'
        return
    fi
    local f="${1%%:*}" sig="${1#*:}"
    local n="${sig%?}" ret="${sig: -1}" ty params args names
    case "$ret" in
        p) ty='void*' ;;
        f) ty=float ;;
        i) ty=int ;;
        *) echo "backend_ab: return type '$ret' of '$1' is none of p, f, i" >&2; exit 1 ;;
    esac
    params="$(for ((i = 0; i < n; ++i)); do printf '%svoid* a%d' "$( ((i)) && echo ', ')" "$i"; done)"
    args="$(for ((i = 0; i < n; ++i)); do printf '%sa[%d]' "$( ((i)) && echo ', ')" "$i"; done)"
    names="$(for ((i = 0; i < n; ++i)); do printf '%sa%d' "$( ((i)) && echo ', ')" "$i"; done)"
    echo '#include <stdlib.h>'
    echo "$ty __real_$f($params);"
    if [[ $ret == p ]]; then
        echo "static void call(void* e) { void** a = e; free(__real_$f($args)); }"
    else
        echo "static void call(void* e) { void** a = e; __real_$f($args); }"
    fi
    echo "$ty __wrap_$f($params) {"
    echo "    void* a[] = {$names};"
    echo "    bench_run(call, a);"
    echo "    return __real_$f($names);"
    echo "}"
}

# Builds variant $2 (native or llc) of workload directory $1.
link() {
    local dir="$1" v="$2" cxx=(clang) wrap=()
    [[ $driver == *.cpp ]] && cxx=(clang++ -std=c++23)
    if [[ $kernel == main ]]; then
        objcopy --redefine-sym main=mim_main "$dir/$v.o"
    else
        wrap=("-Wl,--wrap=${kernel%%:*}")
    fi
    "${cxx[@]}" "${drv[@]}" "$dir/$v.o" "$dir/wrap.o" "$shim" "${wrap[@]}" -lm -o "$dir/$v"
}

median() { sort -g | awk '{ a[NR] = $1 } END { print (NR % 2 ? a[(NR + 1) / 2] : (a[NR / 2] + a[NR / 2 + 1]) / 2) }'; }

echo "mim = $mim; native = $backend, llc = llc -O2; both -mcpu=$arch${xargs_:+ ${xargs_[*]}}"
printf '\n%-12s %14s %14s %7s %8s %14s %14s %9s %9s %7s %7s\n' workload "native cyc" "llc cyc" native/ spread% \
    "native ins" "llc ins" "nat miss" "llc miss" "nat .t" "llc .t"
for w in "${workloads[@]}"; do
    name="${w%%=*}"
    [[ $name =~ ^[A-Za-z0-9_.-]+$ ]] || { echo "backend_ab: bad workload name '$name'" >&2; exit 1; }
    spec_line="$(workload "$w")"
    read -ra spec <<<"$spec_line"
    ((${#spec[@]} >= 3)) || { echo "backend_ab: workload '$name' needs FILE DRIVER KERNEL" >&2; exit 1; }
    dir="$out/$name"
    rm -rf "$dir"
    mkdir -p "$dir"
    file="${spec[0]}" driver="${spec[1]}" kernel="${spec[2]}"
    run_args=("${spec[@]:3}")
    drv=()
    [[ $driver != - ]] && drv=("$root/$driver")
    wrapper "$kernel" >"$dir/wrap.c"
    clang -O2 -c "$dir/wrap.c" -o "$dir/wrap.o"

    (cd "$root" && "$mim" -p opt "$file" "${xargs_[@]}" -p "$backend" -X "$backend:arch=$arch" -X "$backend:o=$dir/native.s")
    clang -c "$dir/native.s" -o "$dir/native.o"
    (cd "$root" && "$mim" -p opt "$file" "${xargs_[@]}" -p ll -X "ll:o=$dir/llc.ll")
    llc -O2 -mcpu="$arch" -relocation-model=pic -filetype=obj "$dir/llc.ll" -o "$dir/llc.o"
    for v in native llc; do link "$dir" "$v"; done

    for v in native llc; do : >"$dir/$v.runs"; done
    for _ in $(seq "$procs"); do
        for v in native llc; do
            code=0
            BENCH_OUT="$dir/$v.runs" BENCH_SECS="$secs" taskset -c "$cpu" "$dir/$v" "${run_args[@]}" >"$dir/$v.out" 2>&1 \
                || code=$?
            ((code == 125)) && { cat "$dir/$v.out" >&2; exit 1; }
            echo "$code" >"$dir/$v.code"
        done
        if ! cmp -s "$dir/native.code" "$dir/llc.code"; then
            echo "backend_ab: $name: native exits with $(<"$dir/native.code"), llc with $(<"$dir/llc.code")" >&2
            exit 1
        fi
    done

    col() { awk -v k="$2" '{ print $k }' "$dir/$1.runs" | median; }
    spread="$(awk '{ lo = (NR == 1 || $1 < lo) ? $1 : lo; hi = ($1 > hi) ? $1 : hi } END { print 100 * (hi - lo) / lo }' \
        "$dir/native.runs")"
    text() { size -A "$dir/$1.o" | awk '$1 == ".text" { print $2 }'; }
    cn="$(col native 1)" cl="$(col llc 1)"
    printf '%-12s %14.1f %14.1f %7.2f %8.1f %14.1f %14.1f %9.2f %9.2f %7s %7s\n' "$name" "$cn" "$cl" \
        "$(awk -v n="$cn" -v l="$cl" 'BEGIN { print n / l }')" "$spread" "$(col native 2)" "$(col llc 2)" \
        "$(col native 3)" "$(col llc 3)" "$(text native)" "$(text llc)"
done
echo "outputs: $out"
