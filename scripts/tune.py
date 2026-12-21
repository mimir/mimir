#!/usr/bin/env python3
"""Auto-tunes the `attr.knob`s of a Mim program.

Each knob picks one of several interchangeable alternatives.
This script finds the knobs, compiles the program per assignment (mim -> LLVM IR -> clang), runs it, and keeps
the fastest assignment whose exit code and output match the untuned program's.
"""

import argparse
import itertools
import json
import math
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path


class Tuner:
    def __init__(self, args, tmp):
        self.args = args
        self.tmp = Path(tmp)
        self.runs = {}  # assignment -> cost, or None if it is invalid
        self.expected = None
        self.knobs = self.discover()

    def flags(self, picks):
        return [f for k, p in zip(self.knobs, picks) for f in ("-X", f"attr:k{k}={p}")]

    def mim(self, out, extra):
        cmd = [self.args.mim, *shlex.split(self.args.mim_flags), self.args.program, "-X", f"ll:o={out}", *extra]
        return subprocess.run(cmd, capture_output=True, text=True)

    def discover(self):
        """One untuned compile reports every knob as `<id> <n>`."""
        listing = self.tmp / "knobs"
        res = self.mim(self.tmp / "discover.ll", ["-X", f"attr:knobs={listing}"])
        if res.returncode != 0:
            sys.exit(f"error: cannot compile {self.args.program}:\n{res.stderr}")
        knobs = {}
        if listing.exists():
            for line in listing.read_text().split("\n"):
                if line:
                    k, n = map(int, line.split())
                    if knobs.setdefault(k, n) != n:
                        sys.exit(f"error: knob {k} has both {knobs[k]} and {n} alternatives")
        return dict(sorted(knobs.items()))

    def build(self, picks):
        stem = self.tmp / ("cfg_" + "_".join(map(str, picks)))
        ll, exe = stem.with_suffix(".ll"), stem.with_suffix(".bin")
        if self.mim(ll, self.flags(picks)).returncode != 0:
            return None
        cc = [self.args.cc, *shlex.split(self.args.cflags), "-Wno-override-module", str(ll), "-o", str(exe)]
        if subprocess.run(cc, capture_output=True).returncode != 0:
            return None
        return exe

    def run_once(self, exe):
        cmd = [str(exe), *self.args.run_args]
        if self.args.metric == "instructions":
            stat = self.tmp / "perf.csv"
            cmd = ["perf", "stat", "-x,", "-e", "instructions:u", "-o", str(stat), "--", *cmd]
        start = time.perf_counter()
        res = subprocess.run(cmd, capture_output=True, timeout=self.args.timeout)
        cost = time.perf_counter() - start
        if self.args.metric == "instructions":
            cost = next(float(line.split(",")[0]) for line in stat.read_text().splitlines() if "instructions" in line)
        return cost, (res.returncode, res.stdout)

    def measure(self, picks):
        """The cost of an assignment: the minimum over the repetitions, which is the least noisy estimate."""
        if picks in self.runs:
            return self.runs[picks]
        cost = None
        if exe := self.build(picks):
            try:
                samples = []
                for _ in range(self.args.repeat):
                    sample, behavior = self.run_once(exe)
                    if self.expected is None:
                        self.expected = behavior
                    if behavior != self.expected:
                        raise ValueError
                    samples.append(sample)
                cost = min(samples)
            except (ValueError, subprocess.TimeoutExpired):
                cost = None  # behaves differently than the untuned program, or hangs
        self.runs[picks] = cost
        shown = "invalid" if cost is None else self.show(cost)
        print(f"  [{len(self.runs):3}] {self.name(picks):<32} {shown}", flush=True)
        return cost

    def show(self, cost):
        return f"{cost:.4f} s" if self.args.metric == "time" else f"{cost:.4g} instr"

    def name(self, picks):
        return " ".join(f"k{k}={p}" for k, p in zip(self.knobs, picks)) or "(no knobs)"

    def better(self, cost, than):
        return cost is not None and cost < than * (1 - self.args.min_gain)

    def exhaustive(self, base):
        best = base
        for picks in itertools.product(*(range(n) for n in self.knobs.values())):
            if self.better(self.measure(picks), self.runs[best]):
                best = picks
        return best

    def descend(self, base):
        """Coordinate descent: settle one knob at a time and repeat until a whole pass changes nothing."""
        best, changed = base, True
        while changed:
            changed = False
            for i, n in enumerate(self.knobs.values()):
                for p in range(n):
                    if len(self.runs) >= self.args.budget:
                        return best
                    picks = best[:i] + (p,) + best[i + 1 :]
                    if self.better(self.measure(picks), self.runs[best]):
                        best, changed = picks, True
        return best

    def tune(self):
        base = (0,) * len(self.knobs)
        space = math.prod(self.knobs.values())
        listing = ", ".join(f"k{k}: {n}" for k, n in self.knobs.items()) or "none"
        print(f"knobs: {listing} ({space} assignments)")
        if self.measure(base) is None:
            sys.exit("error: the untuned program does not build or run")
        best = self.exhaustive(base) if space <= self.args.budget else self.descend(base)
        self.report(base, best)
        return best

    def report(self, base, best):
        valid = {p: c for p, c in self.runs.items() if c is not None}
        base_cost, best_cost = valid[base], valid[best]
        print(f"\nuntuned: {self.show(base_cost)}")
        print(f"best:    {self.show(best_cost)}  ({(1 - best_cost / base_cost) * 100:+.1f} %)  {self.name(best)}")
        print("\neffect per knob (best cost seen with each alternative):")
        for i, (k, n) in enumerate(self.knobs.items()):
            per_alt = [min((c for p, c in valid.items() if p[i] == a), default=None) for a in range(n)]
            seen = [c for c in per_alt if c is not None]
            spread = (max(seen) / min(seen) - 1) * 100
            note = "" if spread > self.args.min_gain * 100 else "  (no measurable effect)"
            cells = "  ".join("-" if c is None else self.show(c) for c in per_alt)
            print(f"  k{k}: {cells}  spread {spread:.1f} %{note}")
        if best != base:
            print("\nuse: " + " ".join(self.flags(best)))
        else:
            print("\nno assignment beats the untuned program by more than the noise threshold")
        if self.args.json:
            log = {
                "program": self.args.program,
                "metric": self.args.metric,
                "knobs": self.knobs,
                "best": dict(zip(self.knobs, best)),
                "runs": [{"picks": dict(zip(self.knobs, p)), "cost": c} for p, c in self.runs.items()],
            }
            Path(self.args.json).write_text(json.dumps(log, indent=2) + "\n")


def main():
    root = Path(__file__).resolve().parents[1]
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("program", help="Mim program with a `main` and `attr.knob`s")
    ap.add_argument("run_args", nargs="*", help="arguments for each run of the compiled program (after `--`)")
    ap.add_argument("--mim", default=str(root / "build/bin/mim"), help="the mim binary")
    ap.add_argument("--mim-flags", default="-p opt", help="flags for mim (default: %(default)s)")
    ap.add_argument("--cc", default="clang", help="compiler for the emitted LLVM IR")
    ap.add_argument("--cflags", default="-O2", help="flags for --cc (default: %(default)s)")
    ap.add_argument("--metric", choices=["time", "instructions"], default="time", help="what to minimize")
    ap.add_argument("--repeat", type=int, default=5, help="runs per assignment; the minimum counts")
    ap.add_argument("--budget", type=int, default=64, help="assignments to try; beyond it, coordinate descent")
    ap.add_argument("--min-gain", type=float, default=0.02, help="improvement below this fraction is noise")
    ap.add_argument("--timeout", type=float, default=60, help="seconds per run before an assignment is invalid")
    ap.add_argument("--json", help="write every measurement to this file")
    args = ap.parse_args()

    if not shutil.which(args.cc):
        sys.exit(f"error: {args.cc} not found")
    if args.metric == "instructions" and not shutil.which("perf"):
        sys.exit("error: --metric instructions needs perf")
    with tempfile.TemporaryDirectory(prefix="mim-tune-") as tmp:
        Tuner(args, tmp).tune()


if __name__ == "__main__":
    main()
