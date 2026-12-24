#!/usr/bin/env bash
# Runs the native allowlist under small register counts; each test's expected exit codes are the oracle.
set -euo pipefail

usage() {
    cat <<'EOF'
usage: scripts/mach_ksweep.sh [-k "2 3 4 6"] [--qemu] [FILTER...]

For each k, runs every lit test that compiles with `-X %native:o=` (or, on x86-64, `-X x86:o=`) through
`scripts/lit.sh --param <backend>_k=<k>`, which adds `-X <backend>:k=<k>` to those RUN lines (see lit/lit.cfg.py).
The backend is the host's: `x86` on x86-64, `arm` on AArch64.
`--qemu` sweeps `arm` on any host under `qemu-aarch64` (`--param qemu=arm`, see lit/lit.cfg.py).
A FILTER narrows the tests further (regex over test paths).
A test whose function takes more register arguments than `k` cannot compile and counts as skipped.
Exits with 1 if any other test fails at some k; the per-k logs are <build>/lit-<backend>-k<k>.log.
EOF
    exit "${1:-0}"
}

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
build="${MIM_BUILD_DIR:-$root/build}"
ks="2 3 4 6"
qemu=()
filters=()
while (($#)); do
    case "$1" in
        -h | --help) usage ;;
        -k) ks="$2"; shift ;;
        --qemu) qemu=(--param qemu=arm) ;;
        *) filters+=("$1") ;;
    esac
    shift
done

if ((${#qemu[@]})); then
    backend=arm patterns=(-e '-X %native:o=')
else case "$(uname -m)" in
    x86_64 | amd64) backend=x86 patterns=(-e '-X %native:o=' -e '-X x86:o=') ;;
    aarch64 | arm64) backend=arm patterns=(-e '-X %native:o=') ;;
    *) echo "mach_ksweep: no native backend for $(uname -m)" >&2; exit 1 ;;
esac; fi

# No mapfile: macOS ships bash 3.2.
tests=()
while IFS= read -r t; do tests+=("$t"); done < <(cd "$root/lit" && grep -rl --include='*.mim' "${patterns[@]}" . | sed 's|^\./||' | LC_ALL=C sort)
if ((${#filters[@]})); then
    re="$(IFS='|'; echo "${filters[*]}")"
    kept=()
    while IFS= read -r t; do kept+=("$t"); done < <(printf '%s\n' ${tests[@]+"${tests[@]}"} | grep -E -- "$re" || true)
    tests=(${kept[@]+"${kept[@]}"})
fi
((${#tests[@]})) || { echo "mach_ksweep: no tests" >&2; exit 1; }
filter="$(printf '%s\n' "${tests[@]}" | sed 's/[.]/[.]/g; s/^/(^|[ \/])/; s/$/$/' | paste -sd'|' -)"

status=0
for k in $ks; do
    echo "== k = $k (${#tests[@]} tests)"
    log="$build/lit-$backend-k$k.log"
    rc=0
    out="$("$root/scripts/lit.sh" -- ${qemu[@]+"${qemu[@]}"} --param "${backend}_k=$k" --filter "$filter")" || rc=$?
    cp "$build/lit.log" "$log"
    skipped="$(awk '/^\*+ TEST .* FAILED \*+$/ { test = $6 } /takes more than [0-9]+ register arguments/ && test { print test; test = "" }' "$log" | tr -d "'")"
    fails=0
    while IFS= read -r line; do
        test="$(awk '/^(FAIL|XPASS|UNRESOLVED|TIMEOUT): / { print $5 }' <<<"$line")"
        if [[ -n "$test" ]]; then
            if grep -qxF -- "$test" <<<"$skipped"; then line="SKIP: $test takes more than $k register arguments"; else fails=1; fi
        fi
        printf '%s\n' "$line"
    done <<<"$out"
    # A nonzero exit without any failed test is lit's own.
    ((fails)) || { ((rc)) && [[ -z "$skipped" ]]; } && status=1
done
exit $status
