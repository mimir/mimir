#!/usr/bin/env python3
"""Profile feedback for a Mim program.

1. generate: compile with `-X attr:prof-gen`, which counts every branch and records the `Nat` parameters of the
             external functions.
2. train:    run the instrumented program; it writes the counts on exit.
3. use:      compile with `-X attr:prof-use=<profile>`, which clones code for the values the profile shows and puts
             the branch counts on the conditions as `attr.hits`, which the `ll` backend emits as branch weights.

Finally it times the result against a build without a profile.
"""

import argparse
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent


class Pgo:
    def __init__(self, args, tmp):
        self.args = args
        self.tmp = Path(tmp)
        self.profile = Path(args.profile) if args.profile else self.tmp / "program.prof"

    def sh(self, cmd, what, **kw):
        res = subprocess.run(list(map(str, cmd)), capture_output=True, text=True, **kw)
        if res.returncode != 0:
            sys.exit(f"error: {what} failed:\n{' '.join(map(str, cmd))}\n{res.stderr}")
        return res

    def build(self, name, mim_extra, cc_extra=()):
        ll, exe = (self.tmp / f"{name}{ext}" for ext in (".ll", ".bin"))
        mim = [self.args.mim, *shlex.split(self.args.mim_flags), self.args.program, "-X", f"ll:o={ll}", *mim_extra]
        res = self.sh(mim, f"compiling ({name})")
        if res.stderr.strip():
            print(res.stderr.strip())
        cc = [self.args.cc, *shlex.split(self.args.cflags), "-Wno-override-module", ll, *cc_extra, *self.args.link, "-o", exe]
        self.sh(cc, f"linking ({name})")
        return exe

    def run(self, exe, argv, env=None):
        start = time.perf_counter()
        res = subprocess.run([str(exe), *argv], capture_output=True, env=env, timeout=self.args.timeout)
        return time.perf_counter() - start, (res.returncode, res.stdout)

    def measure(self, exe):
        runs = [self.run(exe, self.args.run_args) for _ in range(self.args.repeat)]
        return min(t for t, _ in runs), runs[0][1]

    def train(self, exe):
        if self.profile.exists() and not self.args.accumulate:
            self.profile.unlink()
        env = dict(os.environ, MIM_PROF=str(self.profile))
        for argv in self.args.train or [self.args.run_args]:
            self.run(exe, argv, env)
        if not self.profile.exists():
            sys.exit("error: the training run wrote no profile; does the program reach a branch and return from main?")

    def show_profile(self):
        branches, works, seen, tuples = {}, {}, [], []
        for line in self.profile.read_text().splitlines():
            tag, *nums = line.split()
            nums = list(map(int, nums))
            if tag == "b":
                site, target, count, work = nums
                branches.setdefault(site, {})[target] = count
                works[(site, target)] = work
            elif tag == "r":
                seen.append(nums)
            elif tag == "t":
                site, target, count, work, n, *items = nums
                tuples.append((site, target, count, work, list(zip(items[::2], items[1::2]))))

        entry = 0xFFFFFFFF
        name = lambda site: f"{'early' if site >> 31 else 'late'} branch {site & 0x7fffffff}"
        all_work = sum(works.values()) or 1
        print(f"profile: {len(branches)} branches, {len({t[0] for t in tuples if t[1] == entry})} functions")
        for site, counts in sorted(branches.items(), key=lambda kv: -sum(kv[1].values())):
            total = sum(counts.values())
            cells = "  ".join(
                f"{t}: {c} ({c / total:.2%}" + (f", {works[(site, t)] / all_work:.0%} of the work)" if site >> 31 else ")")
                for t, c in sorted(counts.items()))
            print(f"  {name(site)}: {cells}")
        for site, operand, target, total, lo, hi, *tops in sorted(seen):
            top = ", ".join(f"{v} ({c / total:.0%})" for v, c in zip(tops[::2], tops[1::2]) if c)
            print(f"  {name(site)}, arm {target}, operand {operand}: [{lo}, {hi}] in {total} cases; mostly {top}")
        fn_work = sum(t[3] for t in tuples if t[1] == entry) or 1
        for site, target, count, work, items in sorted(tuples, key=lambda t: (t[1] != entry, t[0], t[1], -t[2])):
            values = ", ".join(f"{k}={v}" for k, v in items)
            if target == entry:
                print(f"  function {site}: parameters ({values}) in {count} calls, {work / fn_work:.0%} of the work")
            elif len(items) > 1:
                print(f"  {name(site)}, arm {target}: ({values}) together in {count} cases")

    def main(self):
        base = self.build("base", [])
        kind = "attr:prof-gen" if self.args.kind == "all" else f"attr:prof-gen={self.args.kind}"
        runtime = Path(self.args.mim).resolve().parents[1] / "lib/mim/rt/attr_rt.ll"
        if not runtime.exists():
            sys.exit(f"error: the counter runtime {runtime} is missing; build mim with MIM_BUILD_LL_RUNTIME=ON")
        gen = self.build("gen", ["-X", kind], [runtime])
        self.train(gen)
        self.show_profile()
        use = self.build("use", ["-X", f"attr:prof-use={self.profile}"])

        base_time, expected = self.measure(base)
        use_time, behavior = self.measure(use)
        if behavior != expected:
            sys.exit("error: the program built with the profile behaves differently")
        print(f"\nwithout profile: {base_time:.4f} s")
        print(f"with profile:    {use_time:.4f} s  ({(use_time / base_time - 1) * 100:+.1f} %)")
        if self.args.profile:
            print(f"\nuse: -X attr:prof-use={self.profile}")
        if self.args.keep:
            shutil.copytree(self.tmp, self.args.keep, dirs_exist_ok=True)
            print(f"artifacts: {self.args.keep}")


def main():
    root = HERE.parent
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("program", help="Mim program with a `main`")
    ap.add_argument("run_args", nargs="*", help="arguments of the timed runs (after `--`)")
    ap.add_argument("--train", action="append", type=shlex.split, metavar="ARGS",
                    help="arguments of one training run; repeatable (default: those of the timed runs)")
    ap.add_argument("--kind", choices=["all", "early", "branches", "values"], default="all",
                    help="what to record: `early` and `branches` record the branches at the start of the pipeline "
                         "and after the loops are lowered, `values` the Nat parameters of the external functions "
                         "(default: all of them in one run)")
    ap.add_argument("--profile", help="where to write the profile (default: a temporary file)")
    ap.add_argument("--accumulate", action="store_true", help="add to an existing --profile instead of replacing it")
    ap.add_argument("--mim", default=str(root / "build/bin/mim"), help="the mim binary")
    ap.add_argument("--mim-flags", default="-p opt", help="flags for mim (default: %(default)s)")
    ap.add_argument("--cc", default="clang", help="compiler for the emitted LLVM IR")
    ap.add_argument("--cflags", default="-O2", help="flags for --cc (default: %(default)s)")
    ap.add_argument("--repeat", type=int, default=5, help="timed runs per build; the minimum counts")
    ap.add_argument("--timeout", type=float, default=300, help="seconds per run")
    ap.add_argument("--link", action="append", default=[], metavar="FILE",
                    help="another source or object to link, e.g. a C file with `main`; repeatable")
    ap.add_argument("--keep", help="copy the IR and binaries of all three builds to this directory")
    args = ap.parse_args()

    if not shutil.which(args.cc):
        sys.exit(f"error: {args.cc} not found")
    with tempfile.TemporaryDirectory(prefix="mim-pgo-") as tmp:
        Pgo(args, tmp).main()


if __name__ == "__main__":
    main()
