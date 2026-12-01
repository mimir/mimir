#!/usr/bin/env python3
"""Writes the instruction catalog of a native backend as C++ from LLVM's TableGen description and llvm-mca.

Every opcode that is no pseudo and needs no feature beyond the selected ones becomes one mim::plug::mach::Opcode:
its operands, tied operand, commutativity, implicit registers, predicates, AT&T asm template, and encoding size;
the array `costs` holds its costs per µarch, one row per opcode, from `llvm-mca --instruction-tables` on a concrete instance of its asm string.
Only this script needs the LLVM source tree; the build reads the checked-in output.

Example:
    scripts/td2cpp.py --llvm-src ~/llvm-project -o include/mim/plug/x86_isel/catalog.h
"""

import argparse
import json
import os
import re
import resource
import shutil
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

# x86-64-v3 plus extensions that every core of it has.
X86_FEATURES = {
    "TruePredicate",
    "HasCMOV", "HasCX8", "HasCX16", "HasFXSR", "HasNOPL",
    "HasSSE1", "HasSSE2", "HasSSE3", "HasSSSE3", "HasSSE41", "HasSSE42", "HasPOPCNT", "HasCRC32",
    "HasAVX", "HasAVX2", "HasFMA", "HasF16C", "HasBMI", "HasBMI2", "HasLZCNT", "HasMOVBE",
    "HasAES", "HasPCLMUL", "HasXSAVE",
}  # fmt: skip
# EVEX is AVX-512 and APX, which X86_FEATURES leaves out but some APX opcodes do not predicate on.
X86_ENCODINGS = {"EncNormal", "EncVEX"}
X86_ARCHS = ["x86-64-v3", "skylake", "alderlake", "sapphirerapids", "znver4", "znver5"]

GPR = {
    "GR8": ["%bl", "%dl", "%cl"],
    "GR8_NOREX": ["%bl", "%dl", "%cl"],
    "GR16": ["%bx", "%dx", "%cx"],
    "GR32": ["%ebx", "%edx", "%ecx"],
    "GR32_NOREX": ["%ebx", "%edx", "%ecx"],
    "GR32orGR64": ["%ebx", "%edx", "%ecx"],
    "GR16orGR32orGR64": ["%ebx", "%edx", "%ecx"],
    "GR64": ["%rbx", "%rdx", "%rcx"],
    "VR64": ["%mm1", "%mm2", "%mm3"],
    "FR16": ["%xmm1", "%xmm2", "%xmm3"],
    "FR32": ["%xmm1", "%xmm2", "%xmm3"],
    "FR64": ["%xmm1", "%xmm2", "%xmm3"],
    "VR128": ["%xmm1", "%xmm2", "%xmm3"],
    "VR256": ["%ymm1", "%ymm2", "%ymm3"],
    "VR512": ["%zmm1", "%zmm2", "%zmm3"],
    "RSTi": ["%st(1)", "%st(2)", "%st(3)"],
    "SEGMENT_REG": ["%fs", "%gs", "%fs"],
    "CONTROL_REG": ["%cr0", "%cr2", "%cr3"],
    "DEBUG_REG": ["%dr0", "%dr1", "%dr2"],
}  # fmt: skip


def operand_text(kind: str, pos: int) -> str | None:
    if kind in GPR:
        return GPR[kind][pos % 3]
    if kind.startswith("VK"):
        return f"%k{1 + pos % 3}"
    if kind.startswith("vx") and kind.endswith("mem"):
        return "8(%rdi,%xmm4,4)"
    if kind.startswith("vy") and kind.endswith("mem"):
        return "8(%rdi,%ymm4,4)"
    if kind.startswith("srcidx"):
        return "(%rsi)"
    if kind.startswith("dstidx"):
        return "%es:(%rdi)"
    if kind.startswith("offset"):
        return "0x10"
    if kind.startswith("brtarget") or kind.endswith("brtarget"):
        return "0x10"
    if kind.endswith("mem") or kind.endswith("mem_NOREX") or kind in ("ssmem", "sdmem", "anymem", "opaquemem"):
        return "8(%rdi)"
    if kind.endswith("imm"):
        return "$1"
    if kind == "ccode":
        return "e"
    return None


def variant0(s: str) -> str:
    """The AT&T variant of a TableGen asm string: the first alternative of each `{a|b}`."""
    out, i = [], 0
    while i < len(s):
        c = s[i]
        if c == "$" and i + 1 < len(s) and s[i + 1] == "{":
            j = s.index("}", i)
            out.append(s[i : j + 1])
            i = j + 1
        elif c == "{":
            depth, j = 1, i + 1
            while depth:
                depth += {"{": 1, "}": -1}.get(s[j], 0)
                j += 1
            out.append(variant0(s[i + 1 : j - 1].split("|")[0]))
            i = j
        elif c == "\\" and i + 1 < len(s):
            out.append(s[i + 1])
            i += 2
        else:
            out.append(c)
            i += 1
    return "".join(out)


@dataclass
class Opcode:
    name: str
    template: str  # AT&T, with `$name` placeholders
    outs: list[tuple[str, str]]
    ins: list[tuple[str, str]]
    tied: int
    commutes: bool
    may_load: bool
    may_store: bool
    side_effects: bool
    codegen_only: bool
    defs: list[str]
    uses: list[str]
    predicates: list[str]
    line: str | None = None
    canonical: str | None = None
    assembles_to: str | None = None
    size: int = 0
    costs: dict[str, tuple[int, int, int]] = field(default_factory=dict)


def dag_args(dag) -> list[tuple[str, str]]:
    return [(a[0]["def"], a[1]) for a in dag["args"]]


def tied_input(constraints: str, outs, ins) -> int:
    """The input that the first output is tied to, or -1."""
    if not outs:
        return -1
    dst = outs[0][1]
    for c in constraints.split(","):
        names = [n.strip().lstrip("$") for n in c.split("=")]
        if len(names) == 2 and dst in names:
            other = names[0] if names[1] == dst else names[1]
            for i, (_, n) in enumerate(ins):
                if n == other:
                    return i
    return -1


def load(args) -> list[Opcode]:
    target = Path(args.llvm_src) / "llvm/lib/Target" / args.target
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / "td.json"
        subprocess.run(
            [
                args.tblgen,
                "--dump-json",
                "-I", str(Path(args.llvm_src) / "llvm/include"),
                "-I", str(target),
                str(target / f"{args.target}.td"),
                "-o", str(out),
            ],
            check=True,
        )  # fmt: skip
        records = json.loads(out.read_text())

    res = []
    for name in records["!instanceof"]["Instruction"]:
        r = records[name]
        if r.get("isPseudo") or r.get("isAsmParserOnly") or (r.get("AsmString") or "#").startswith("#"):
            continue
        if (r.get("OpEnc") or {}).get("def", "EncNormal") not in X86_ENCODINGS:
            continue
        preds = [p["def"] for p in r.get("Predicates") or []]
        if "Not64BitMode" in preds or any(p.startswith("Has") and p not in args.features for p in preds):
            continue
        outs, ins = dag_args(r["OutOperandList"]), dag_args(r["InOperandList"])
        res.append(
            Opcode(
                name=name,
                template=" ".join(variant0(r["AsmString"]).split()),
                outs=outs,
                ins=ins,
                tied=tied_input(r.get("Constraints") or "", outs, ins),
                commutes=bool(r.get("isCommutable")),
                may_load=bool(r.get("mayLoad")),
                may_store=bool(r.get("mayStore")),
                side_effects=bool(r.get("hasSideEffects")),
                codegen_only=bool(r.get("isCodeGenOnly")),
                defs=[d["def"] for d in r.get("Defs") or []],
                uses=[u["def"] for u in r.get("Uses") or []],
                predicates=[p for p in preds if p != "TruePredicate"],
            )
        )
    res.sort(key=lambda o: o.name)
    return res


def instantiate(op: Opcode) -> str | None:
    kinds = {n: k for k, n in op.outs + op.ins}
    order = {n: i for i, (_, n) in enumerate(op.outs + op.ins)}
    bad = False

    def sub(m):
        nonlocal bad
        n = m.group(1) or m.group(2)
        text = operand_text(kinds.get(n, ""), order.get(n, 0)) if n in kinds else None
        bad |= text is None
        return text or ""

    line = re.sub(r"\$\{(\w+)\}|\$(\w+)", sub, op.template.replace("$$", "\0")).replace("\0", "$")
    return None if bad else line


def assemble(args, ops: list[Opcode], tmp: Path):
    """Keeps the lines that `llvm-mc` accepts and records what it assembles them to."""
    lines = [(op, instantiate(op)) for op in ops]
    lines = [(op, line) for op, line in lines if line is not None]
    src = tmp / "all.s"
    src.write_text("".join(f"op{i}:\n{line}\n" for i, (_, line) in enumerate(lines)))
    p = subprocess.run(
        [args.mc, f"-triple={args.triple}", "--show-inst", "--show-encoding", str(src)],
        capture_output=True,
        text=True,
    )
    blocks = re.split(r"^op(\d+):\n", p.stdout, flags=re.M)
    for i, block in zip(blocks[1::2], blocks[2::2]):
        insts = re.findall(r"^\t(.*?)\s+# encoding: \[(.*?)\]\n(?:\s+#\s+fixup.*\n)*\s+# <MCInst #\d+ (\w+)", block, re.M)
        if len(insts) != 1:
            continue
        op, line = lines[int(i)]
        canonical, enc, inst = insts[0]
        op.line = line
        op.canonical = " ".join(canonical.split())
        op.size = len(enc.split(","))
        op.assembles_to = inst


def costs(args, ops: list[Opcode], tmp: Path):
    # The canonical text need not parse again, so mca reads one synthesized line per canonical text.
    lines = {op.canonical: op.line for op in ops if op.canonical}
    lines = [lines[t] for t in sorted(lines)]
    row = re.compile(r"^\s*(\d+)\s+(\d+)\s+(\d+\.\d+)\s+(?:\*\s+)?(?:\*\s+)?(?:U\s+)?(\S.*)$")
    src = tmp / "mca.s"

    def run(arch: str, chunk: list[str], table: dict):
        """Bisects a chunk that crashes llvm-mca (LLVM 23 does on 16-bit and segment push/pop)."""
        src.write_text("".join(line + "\n" for line in chunk))
        try:
            p = mca(arch)
        except subprocess.TimeoutExpired:
            p = None
        if p is None or p.returncode < 0 or p.returncode >= 128:
            if len(chunk) > 1:
                run(arch, chunk[: len(chunk) // 2], table)
                run(arch, chunk[len(chunk) // 2 :], table)
            return
        info = p.stdout.split("Instructions:", 1)[-1].split("Resources:", 1)[0]
        for line in info.splitlines():
            if m := row.match(line):
                uops, lat, rthru, text = m.groups()
                table[" ".join(text.split())] = (int(lat), int(uops), round(float(rthru) * 100))

    def mca(arch: str):
        return subprocess.run(
            [
                args.mca,
                f"-mtriple={args.triple}",
                f"-mcpu={arch}",
                "--instruction-tables=normal",
                "--skip-unsupported-instructions=any",
                str(src),
            ],
            capture_output=True,
            text=True,
            timeout=20,
            env=os.environ | {"LLVM_DISABLE_SYMBOLIZATION": "1"},
            preexec_fn=lambda: resource.setrlimit(resource.RLIMIT_CORE, (0, 0)),
        )

    for arch in args.archs:
        table = {}
        run(arch, lines, table)
        if not table:
            sys.exit(f"td2cpp: llvm-mca -mcpu={arch} reported nothing")
        for op in ops:
            if op.canonical in table:
                op.costs[arch] = table[op.canonical]


def tool_version(tool: str) -> str:
    out = subprocess.run([tool, "--version"], capture_output=True, text=True).stdout
    m = re.search(r"version (\S+)", out)
    return m.group(1) if m else "?"


def cstr(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def write(args, ops: list[Opcode], llvm_version: str, os):
    archs = args.archs
    p = lambda *a: print(*a, file=os)  # noqa: E731
    p(f"// Generated by `scripts/td2cpp.py` from {args.target}.td of LLVM {llvm_version} and llvm-mca {tool_version(args.mca)}; do not edit.")
    p("#pragma once")
    p()
    p("#include <array>")
    p("#include <string_view>")
    p()
    p("#include <mim/plug/mach/catalog.h>")
    p()
    p(f"namespace mim::plug::{args.namespace}::catalog {{")
    p()
    p("// clang-format off")
    p(f"inline constexpr std::array<std::string_view, {len(archs)}> archs = {{{', '.join(map(cstr, archs))}}};")
    p()
    p(f"inline constexpr std::array<mach::Opcode, {len(ops)}> opcodes = {{{{")
    for op in ops:
        flags = [
            f
            for f, b in [
                ("Commutes", op.commutes),
                ("MayLoad", op.may_load),
                ("MayStore", op.may_store),
                ("SideEffects", op.side_effects),
                ("CodeGenOnly", op.codegen_only),
            ]
            if b
        ]
        fields = [
            cstr(op.name),
            cstr(op.template),
            cstr(" ".join(f"{k}:${n}" for k, n in op.outs)),
            cstr(" ".join(f"{k}:${n}" for k, n in op.ins)),
            str(op.tied),
            " | ".join(f"mach::OpcodeFlags::{f}" for f in flags) or "mach::OpcodeFlags::None",
            cstr(" ".join(op.defs)),
            cstr(" ".join(op.uses)),
            cstr(" ".join(op.predicates)),
            cstr(op.assembles_to if op.assembles_to and op.assembles_to != op.name else ""),
            str(op.size),
        ]
        p(f"    {{{', '.join(fields)}}},")
    p("}};")
    p()
    p(f"inline constexpr std::array<mach::Cost, {len(archs)} * {len(ops)}> costs = {{{{")
    for op in ops:
        cost = ", ".join("{{{}, {}, {}}}".format(*op.costs[a]) if a in op.costs else "{}" for a in archs)
        p(f"    {cost}, // {op.name}")
    p("}};")
    p("// clang-format on")
    p()
    p(f"}} // namespace mim::plug::{args.namespace}::catalog")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--llvm-src", required=True, help="root of an llvm-project checkout or release tarball")
    ap.add_argument("--target", default="X86")
    ap.add_argument("--triple", default="x86_64")
    ap.add_argument("--namespace", default="x86_isel")
    ap.add_argument("--arch", dest="archs", action="append", help="an -mcpu for llvm-mca; repeatable")
    ap.add_argument("--feature", dest="features", action="append", help="an admitted `Has*` predicate; repeatable")
    ap.add_argument("--llvm-bin", help="directory of llvm-tblgen, llvm-mc, and llvm-mca; default: PATH")
    ap.add_argument("-o", "--output", default="-")
    args = ap.parse_args()

    args.archs = args.archs or X86_ARCHS
    args.features = set(args.features or X86_FEATURES)
    tool = lambda t: str(Path(args.llvm_bin) / t) if args.llvm_bin else shutil.which(t) or sys.exit(f"no {t}")  # noqa: E731
    args.tblgen, args.mc, args.mca = tool("llvm-tblgen"), tool("llvm-mc"), tool("llvm-mca")

    versions = {tool_version(t) for t in (args.tblgen, args.mc, args.mca)}
    cmake = (Path(args.llvm_src) / "cmake/Modules/LLVMVersion.cmake").read_text()
    parts = [re.search(rf"set\(LLVM_VERSION_{p} (\d+)\)", cmake) for p in ("MAJOR", "MINOR", "PATCH")]
    src_version = ".".join(m.group(1) for m in parts) if all(parts) else "?"
    if versions != {src_version}:
        print(f"td2cpp: warning: LLVM source {src_version}, tools {', '.join(sorted(versions))}", file=sys.stderr)

    ops = load(args)
    with tempfile.TemporaryDirectory() as tmp:
        assemble(args, ops, Path(tmp))
        costs(args, ops, Path(tmp))

    unasm = sum(op.canonical is None for op in ops)
    uncosted = {a: sum(op.canonical is not None and a not in op.costs for op in ops) for a in args.archs}
    print(f"td2cpp: {len(ops)} opcodes, {unasm} without an asm instance, without costs: {uncosted}", file=sys.stderr)

    if args.output == "-":
        write(args, ops, src_version, sys.stdout)
    else:
        with open(args.output, "w") as os:
            write(args, ops, src_version, os)


if __name__ == "__main__":
    main()
