#!/usr/bin/env python3
"""Writes the instruction catalog of a native backend as C++ from LLVM's TableGen description and llvm-mca.

Every opcode that is no pseudo and needs no feature beyond the selected ones becomes one mim::plug::mach::Opcode:
its operands, tied operand, commutativity, implicit registers, predicates, GAS asm template (AT&T on x86), and encoding size;
the array `costs` holds its costs per µarch, one row per opcode, from `llvm-mca --instruction-tables` on a concrete instance of its asm string.
The array `kinds` classifies each operand kind as a register, memory, or immediate operand, and gives a register kind the names in `reg_names` that LLVM's printer prints for each register encoding.
Only this script needs the LLVM source tree; the build reads the checked-in output.

Example:
    scripts/td2cpp.py --llvm-src ~/llvm-project -o include/mim/plug/x86_isel/catalog.h
    scripts/td2cpp.py --llvm-src ~/llvm-project --target AArch64 -o include/mim/plug/arm_isel/catalog.h
"""

import argparse
import datetime
import json
import os
import re
import resource
import shutil
import subprocess
import sys
import tempfile
from collections.abc import Callable
from dataclasses import dataclass, field
from pathlib import Path

# AVX-512 at 512 bits, which `-X x86:vec=512` admits on the µarchs that have it.
X86_AVX512 = {"HasAVX512", "HasDQI", "HasBWI", "HasVLX"}
# x86-64-v3 plus extensions that every core of it has, and X86_AVX512.
X86_FEATURES = X86_AVX512 | {
    "TruePredicate",
    "HasCMOV", "HasCX8", "HasCX16", "HasFXSR", "HasNOPL",
    "HasSSE1", "HasSSE2", "HasSSE3", "HasSSSE3", "HasSSE41", "HasSSE42", "HasPOPCNT", "HasCRC32",
    "HasAVX", "HasAVX2", "HasFMA", "HasF16C", "HasBMI", "HasBMI2", "HasLZCNT", "HasMOVBE",
    "HasAES", "HasPCLMUL", "HasXSAVE",
}  # fmt: skip
X86_ENCODINGS = {"EncNormal", "EncVEX", "EncEVEX"}

X86_GPR = {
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
    "FR32X": ["%xmm1", "%xmm2", "%xmm3"],
    "FR64X": ["%xmm1", "%xmm2", "%xmm3"],
    "VR128X": ["%xmm1", "%xmm2", "%xmm3"],
    "VR256X": ["%ymm1", "%ymm2", "%ymm3"],
    "RSTi": ["%st(1)", "%st(2)", "%st(3)"],
    "SEGMENT_REG": ["%fs", "%gs", "%fs"],
    "CONTROL_REG": ["%cr0", "%cr2", "%cr3"],
    "DEBUG_REG": ["%dr0", "%dr1", "%dr2"],
}  # fmt: skip


def x86_operand(kind: str, pos: int) -> str | None:
    if kind in X86_GPR:
        return X86_GPR[kind][pos % 3]
    if kind.startswith("VK"):
        return f"%k{1 + pos % 3}"
    if kind.startswith("vx") and kind.endswith("mem"):
        return "8(%rdi,%xmm4,4)"
    if kind.startswith("vy") and kind.endswith("mem"):
        return "8(%rdi,%ymm4,4)"
    if kind.startswith("vz") and kind.endswith("mem"):
        return "8(%rdi,%zmm4,4)"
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


# Armv8.2-A, which every AArch64 core of `AARCH64_ARCHS` implements, without SVE.
AARCH64_FEATURES = {
    "TruePredicate",
    "HasFPARMv8", "HasNEON", "HasCRC", "HasLSE", "HasRDM", "HasFullFP16", "HasRCPC",
    "HasAES", "HasSHA2", "HasDotProd",
}  # fmt: skip

AARCH64_FIXED = {
    "ccode": "eq",
    "barrier_op": "sy",
    "prfop": "pldl1keep",
    "rprfop": "pldkeep",
    "mrs_sysreg_op": "tpidr_el0",
    "msr_sysreg_op": "tpidr_el0",
    "sys_cr_op": "c1",
    "movimm32_shift": "",
    "movimm64_shift": "",
    "arith_extendlsl64": ", uxtx",
    "fpimm8": "#1.0",
    "fpimm16": "#1.0",
    "fpimm32": "#1.0",
    "fpimm64": "#1.0",
}  # fmt: skip


def aarch64_operand(kind: str, pos: int) -> str | None:
    n = 1 + pos % 3
    if kind in AARCH64_FIXED:
        return AARCH64_FIXED[kind]
    if m := re.fullmatch(r"GPR(32|64)(sp|sp0|z)?", kind):
        return f"{'w' if m.group(1) == '32' else 'x'}{n}"
    if m := re.fullmatch(r"GPR64pi(\d+)", kind):
        return f"#{m.group(1)}"
    if m := re.fullmatch(r"FPR(8|16|32|64|128)(Op)?", kind):
        return f"{dict(zip(('8', '16', '32', '64', '128'), 'bhsdq'))[m.group(1)]}{n}"
    if kind in ("V64", "V128", "V128_lo"):
        return f"v{n}"
    if m := re.fullmatch(r"VecList(One|Two|Three|Four)(\w+)", kind):
        count = ("One", "Two", "Three", "Four").index(m.group(1)) + 1
        return "{ " + ", ".join(f"v{n + i}.{m.group(2)}" for i in range(count)) + " }"
    if kind.startswith("VectorIndex"):
        return "[1]"
    if m := re.fullmatch(r"(arith|logical)_shifted_reg(32|64)", kind):
        return f"{'w' if m.group(2) == '32' else 'x'}3"
    if m := re.fullmatch(r"arith_extended_reg32(to64)?_i(32|64)", kind):
        return "w3, uxtw"
    if m := re.fullmatch(r"ro_([WX])extend\d+", kind):
        return "uxtw" if m.group(1) == "W" else "sxtx"
    if kind.startswith(("am_", "adr")):
        return "#16"
    if kind.startswith(("uimm12s", "simm7s", "simm9")):
        return "#16"
    if kind.startswith(("imm", "timm", "uimm", "simm", "tbz_", "vecshift", "fixedpoint", "logical_imm", "movimm", "addsub_shifted_imm")) or kind == "i32imm":
        return "#1"
    return None


def x86_kind(records, kind: str) -> tuple[bool, bool, int]:
    """Is an operand of the kind @p kind an immediate, a memory operand, and how many bits of memory does it access?"""
    r = records.get(kind) or {}
    mem = r.get("OperandType") == "OPERAND_MEMORY" or r.get("PrintMethod") == "printMemReference"
    bits = r.get("Size") or 0 if kind in records["!instanceof"].get("X86MemOperand", []) else 0
    return r.get("OperandType") == "OPERAND_IMMEDIATE", mem, bits


def aarch64_kind(records, kind: str) -> tuple[bool, bool, int]:
    """Like x86_kind, where the offset of `[xN, #off]` stands for the memory operand, and a lane index and a vector shift count are immediates."""
    imm = "imm" in kind or kind.startswith(("VectorIndex", "vecshift"))
    if m := re.fullmatch(r"uimm12s(\d+)", kind):
        return imm, True, 8 * int(m.group(1))
    if m := re.fullmatch(r"ro_Xextend(\d+)", kind):
        return imm, True, int(m.group(1))
    return imm, kind == "simm9", 0


@dataclass
class Target:
    triple: str
    namespace: str
    archs: list[str]
    features: set[str]
    operand: Callable[[str, int], str | None]
    kind: Callable[[dict, str], tuple[bool, bool, int]]
    aliases: bool = False  # whether the catalog carries the aliases that LLVM's printer prefers
    reg_prefix: str = ""  # what the printer puts before a register's name
    shadowed: tuple[str, ...] = ()  # registers and register classes whose members lose an encoding they share


TARGETS = {
    "X86": Target(
        "x86_64", "x86_isel", ["x86-64-v3", "skylake", "alderlake", "sapphirerapids", "znver4", "znver5"], X86_FEATURES, x86_operand, x86_kind,
        # A REX prefix turns `ah`, `ch`, `dh`, and `bh` into `spl`, `bpl`, `sil`, and `dil`; `rip` is only an address base.
        reg_prefix="%", shadowed=("GR8_ABCD_H", "RIP"),
    ),
    "AArch64": Target(
        "aarch64", "arm_isel", ["generic", "cortex-a72", "neoverse-n1", "neoverse-n2", "neoverse-v2", "apple-m1"], AARCH64_FEATURES, aarch64_operand, aarch64_kind, True
    ),
}  # fmt: skip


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
            # Variants do not nest, so a brace inside one is literal, as in `{${mask}} {z}`.
            out.append(variant0(s[i + 1 : j - 1].split("|")[0].replace("{", "\\{").replace("}", "\\}")))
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
    template: str  # GAS syntax (AT&T on x86), with `$name` placeholders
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


@dataclass
class Alias:
    opcode: str
    template: str
    ops: list[str]  # per operand of the opcode: `kind:$name`, `=r` for a register, or `#n` for an immediate
    priority: int


def compatible(kind: str, alias: str) -> bool:
    """May an alias print the operand of the kind @p kind as one of the kind @p alias?"""
    if kind == alias or (kind, alias) == ("ccode", "inv_ccode"):
        return True
    reg = re.compile(r"(GPR|FPR)(\d+)")
    k, a = reg.match(kind) or re.search(r"(reg)(32|64)$", kind), reg.match(alias)
    return bool(k and a and k.group(2) == a.group(2))


def reg_num(name: str) -> int | None:
    if name in ("WZR", "XZR", "WSP", "SP"):
        return 31
    m = re.fullmatch(r"[WX](\d+)", name)
    return int(m.group(1)) if m else None


def load_aliases(args, records, ops: list[Opcode]) -> list[Alias]:
    """The aliases with a positive `EmitPriority` whose fixed operands are registers or immediates."""
    by_name = {op.name: op for op in ops}
    res = []
    for name in records["!instanceof"].get("InstAlias", []):
        r = records[name]
        prio = r.get("EmitPriority") or 0
        dag = r["ResultInst"]
        op = by_name.get(dag["operator"]["def"])
        preds = [p["def"] for p in r.get("Predicates") or []]
        if prio <= 0 or not op or not op.canonical or any(p.startswith("Has") and p not in args.features for p in preds):
            continue
        # Apple's NEON syntax puts the arrangement on the mnemonic (`sxtl.2d`), which GNU as rejects.
        if re.match(r"\S+\.\d+[bhsdq]\b", r["AsmString"]):
            continue
        kinds = [k for k, _ in op.outs + op.ins]
        if len(dag["args"]) != len(kinds):
            continue
        words = []
        for kind, (value, var) in zip(kinds, dag["args"]):
            if isinstance(value, dict) and value.get("kind") == "dag":
                (value, var), *rest = value["args"]
                if any(v != 0 for v, _ in rest):
                    break
            if isinstance(value, int):
                words.append(f"#{value}")
            elif var is None and isinstance(value, dict) and (n := reg_num(value.get("def", ""))) is not None:
                words.append(f"={n}")
            elif var and isinstance(value, dict) and compatible(kind, value.get("def", "")):
                # A name that recurs, as in AArch64's `mov v0.16b, v1.16b` for `orr v0.16b, v1.16b, v1.16b`, takes equal operands.
                words.append(f"{value['def']}:${var}")
            else:
                break
        else:
            res.append(Alias(op.name, " ".join(variant0(r["AsmString"]).split()), words, prio))
    res.sort(key=lambda a: (a.opcode, -a.priority))
    return res


def members(records, dag) -> list[str]:
    """The registers of the `MemberList` @p dag of a register class, in order."""
    if dag.get("kind") == "def":
        r = records[dag["def"]]
        return members(records, r["MemberList"]) if "MemberList" in r else [dag["def"]]
    op, args = dag["operator"]["def"], [a for a, _ in dag["args"]]
    if op == "sequence":
        fmt, first, last, *step = args
        return [fmt % i for i in range(first, last + 1, *step)]
    sets = [members(records, a) for a in args if isinstance(a, dict)]
    ints = [a for a in args if isinstance(a, int)]
    match op:
        case "add":
            return [r for s in sets for r in s]
        case "sub":
            return [r for r in sets[0] if not any(r in s for s in sets[1:])]
        case "and":
            return [r for r in sets[0] if r in sets[1]]
        case "trunc":
            return sets[0][: ints[0]]
        case "shl":
            return sets[0][ints[0] :]
        case "rotl":
            return sets[0][ints[0] :] + sets[0][: ints[0]]
        case "rotr":
            return sets[0][-ints[0] :] + sets[0][: -ints[0]]
        case "decimate":
            return sets[0][:: ints[0]]
    raise ValueError(f"register set operator `{op}`")


def reg_class(records, kind: str) -> tuple[str, str | None] | None:
    """The register class that an operand of the kind @p kind prints a register of, and the alternative name it prints."""
    r, classes = records.get(kind), records["!instanceof"]["RegisterClass"]
    if kind in classes:
        return kind, None
    if kind in records["!instanceof"].get("RegisterOperand", []):
        alt = {"printOperand": None, "printVRegOperand": "vreg"}
        return (r["RegClass"]["def"], alt[r["PrintMethod"]]) if r.get("PrintMethod") in alt else None
    # A shifted register such as AArch64's `(arith_shifted_reg32 GPR32, arith_shift32)` prints the register first.
    if r and r.get("OperandType") == "OPERAND_SHIFTED_REGISTER":
        return r["MIOperandInfo"]["args"][0][0]["def"], None
    return None


def load_kinds(args, records, ops: list[Opcode], aliases: list[Alias]) -> tuple[list[list[str]], list[tuple]]:
    """The distinct tables of register names by encoding, and a row `(kind, names, imm, mem, reg_bits, mem_bits)` for each operand kind of @p ops and @p aliases, where `names` indexes the tables or is 255."""
    kinds = {k for op in ops for k, _ in op.outs + op.ins} | {w.split(":")[0] for a in aliases for w in a.ops if ":" in w}
    shadowed = {r for s in args.shadowed for r in members(records, {"kind": "def", "def": s})}
    tables, res = [], []
    for kind in sorted(kinds):
        imm, mem, mem_bits = args.kind(records, kind)
        index, reg_bits = 255, 0
        if rc := reg_class(records, kind):
            cls, alt = rc
            reg_bits = records[records[cls]["RegTypes"][0]["def"]].get("Size") or 0
            regs = [records[m] for m in members(records, records[cls]["MemberList"]) if m not in shadowed]
            if all("AsmName" in r for r in regs):  # else a class of register tuples
                names = [""] * 32
                for reg in regs:
                    enc = sum(b << i for i, b in enumerate(reg["HWEncoding"]))
                    name = reg["AsmName"]
                    if alt:
                        name = reg["AltNames"][[i["def"] for i in reg["RegAltNameIndices"]].index(alt)]
                    if names[enc] and names[enc] != args.reg_prefix + name:
                        sys.exit(f"td2cpp: `{cls}` has two registers with the encoding {enc}")
                    names[enc] = args.reg_prefix + name
                if names not in tables:
                    tables.append(names)
                index = tables.index(names)
        res.append((kind, index, imm, mem, reg_bits, mem_bits))
    return tables, res


def dag_args(dag) -> list[tuple[str, str]]:
    """The `(kind, name)` of each operand, where a complex operand such as AArch64's `(arith_shifted_reg32 ...)` is its operator."""
    return [(a[0]["def"] if "def" in a[0] else a[0]["operator"]["def"], a[1]) for a in dag["args"]]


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


def load(args) -> tuple[list[Opcode], dict]:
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
        # Some APX opcodes are EVEX without a predicate; of the writemasked ones, isel takes the register and memory forms, gathers, and scatters.
        evex = (r.get("OpEnc") or {}).get("def") == "EncEVEX"
        masked = any(n == "mask" for _, n in ins)
        if evex and (not X86_AVX512 & set(preds) or (masked and not re.search(r"Z(128|256)?(rri?|rm|mr)kz?$|(GATHER|SCATTER)[DQ].*Z(128|256)?(rm|mr)$", name))):
            continue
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
    return res, records


def instantiate(args, op: Opcode) -> str | None:
    kinds = {n: k for k, n in op.outs + op.ins}
    order = {n: i for i, (_, n) in enumerate(op.outs + op.ins)}
    bad = False

    def sub(m):
        nonlocal bad
        n = m.group(1) or m.group(2)
        text = args.operand(kinds.get(n, ""), order.get(n, 0)) if n in kinds else None
        bad |= text is None
        return text or ""

    line = re.sub(r"\$\{(\w+)\}|\$(\w+)", sub, op.template.replace("$$", "\0")).replace("\0", "$")
    return None if bad else line


def assemble(args, ops: list[Opcode], tmp: Path):
    """Keeps the lines that `llvm-mc` accepts and records what it assembles them to."""
    lines = [(op, instantiate(args, op)) for op in ops]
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
        c = "(?:#|//)"  # the comment of x86 and of AArch64
        insts = re.findall(rf"^\t(.*?)\s+{c} encoding: \[(.*?)\]\n(?:\s+{c}\s+fixup.*\n)*\s+{c} <MCInst #\d+ (\w+)", block, re.M)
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
                # The Apple models print an unknown latency as 2^32 - 1.
                if int(lat) <= 0xFFFF:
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
    m = re.search(r"version (.+)", out)
    return m.group(1).strip() if m else "?"


def mim_version() -> str:
    mim = shutil.which("mim")
    return (mim and subprocess.run([mim, "--version"], capture_output=True, text=True).stdout.strip()) or "mim ?"


def cstr(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"sv'


def write(args, ops: list[Opcode], aliases: list[Alias], regs, llvm_version: str, os):
    archs = args.archs
    p = lambda *a: print(*a, file=os)  # noqa: E731
    date = datetime.datetime.now(datetime.timezone.utc).date().isoformat()
    if args.mismatch:
        tools = ", ".join(f"{t} {v}" for t, v in args.versions.items()) + " (mismatch)"
    else:
        tools = f"LLVM tools {next(iter(args.versions.values()))}"
    p("// clang-format off")
    p(f"// Generated by `scripts/td2cpp.py` on {date} with {mim_version()} from {args.target}.td of LLVM {llvm_version} and {tools}; do not edit.")
    if args.options:
        p(f"// Options: {' '.join(args.options)}")
    p("#pragma once")
    p()
    p("#include <array>")
    p("#include <string_view>")
    p()
    p("#include <mim/plug/mach/catalog.h>")
    p()
    p(f"namespace mim::plug::{args.namespace}::catalog {{")
    p()
    p("using namespace std::string_view_literals;")
    p()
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
    if args.aliases:
        p()
        p(f"inline constexpr std::array<mach::Alias, {len(aliases)}> aliases = {{{{")
        for a in aliases:
            p(f"    {{{cstr(a.opcode)}, {cstr(a.template)}, {cstr(' '.join(a.ops))}, {a.priority}}},")
        p("}};")
    tables, kinds = regs
    p()
    p(f"inline constexpr std::array<mach::RegNames, {len(tables)}> reg_names = {{{{")
    for names in tables:
        p(f"    {{{', '.join(map(cstr, names))}}},")
    p("}};")
    p()
    p(f"inline constexpr std::array<mach::Kind, {len(kinds)}> kinds = {{{{")
    for kind, i, imm, mem, reg_bits, mem_bits in kinds:
        p(f"    {{{cstr(kind)}, {i}, {str(imm).lower()}, {str(mem).lower()}, {reg_bits}, {mem_bits}}},")
    p("}};")
    p()
    p(f"}} // namespace mim::plug::{args.namespace}::catalog")
    p("// clang-format on")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--llvm-src", required=True, help="root of an llvm-project checkout or release tarball")
    ap.add_argument("--target", default="X86", choices=TARGETS, help="the LLVM target")
    ap.add_argument("--arch", dest="archs", action="append", help="an -mcpu for llvm-mca; repeatable")
    ap.add_argument("--feature", dest="features", action="append", help="an admitted `Has*` predicate; repeatable")
    ap.add_argument("--llvm-bin", help="directory of llvm-tblgen, llvm-mc, and llvm-mca; default: PATH")
    ap.add_argument("-o", "--output", default="-")
    args = ap.parse_args()

    target = TARGETS[args.target]
    args.options = []
    if args.archs and args.archs != target.archs:
        args.options += [f"--arch {a}" for a in args.archs]
    if args.features and set(args.features) != target.features:
        args.options += [f"--feature {f}" for f in sorted(set(args.features))]
    args.triple, args.namespace, args.operand, args.kind, args.aliases = target.triple, target.namespace, target.operand, target.kind, target.aliases
    args.reg_prefix, args.shadowed = target.reg_prefix, target.shadowed
    args.archs = args.archs or target.archs
    args.features = set(args.features or target.features)
    tool = lambda t: str(Path(args.llvm_bin) / t) if args.llvm_bin else shutil.which(t) or sys.exit(f"no {t}")  # noqa: E731
    args.tblgen, args.mc, args.mca = tool("llvm-tblgen"), tool("llvm-mc"), tool("llvm-mca")

    args.versions = {t: tool_version(path) for t, path in (("llvm-tblgen", args.tblgen), ("llvm-mc", args.mc), ("llvm-mca", args.mca))}
    cmake = (Path(args.llvm_src) / "cmake/Modules/LLVMVersion.cmake").read_text()
    parts = [re.search(rf"set\(LLVM_VERSION_{p} (\d+)\)", cmake) for p in ("MAJOR", "MINOR", "PATCH")]
    src_version = ".".join(m.group(1) for m in parts) if all(parts) else "?"
    args.mismatch = len(set(args.versions.values())) > 1 or any(v.split()[0].removesuffix("git") != src_version for v in args.versions.values())
    if args.mismatch:
        print(f"td2cpp: warning: LLVM source {src_version}, tools {', '.join(sorted(set(args.versions.values())))}", file=sys.stderr)

    ops, records = load(args)
    with tempfile.TemporaryDirectory() as tmp:
        assemble(args, ops, Path(tmp))
        costs(args, ops, Path(tmp))
    aliases = load_aliases(args, records, ops) if args.aliases else []
    regs = load_kinds(args, records, ops, aliases)

    unasm = sum(op.canonical is None for op in ops)
    uncosted = {a: sum(op.canonical is not None and a not in op.costs for op in ops) for a in args.archs}
    print(f"td2cpp: {len(ops)} opcodes, {len(aliases)} aliases, {len(regs[1])} operand kinds, {unasm} without an asm instance, without costs: {uncosted}", file=sys.stderr)

    if args.output == "-":
        write(args, ops, aliases, regs, src_version, sys.stdout)
    else:
        with open(args.output, "w") as os:
            write(args, ops, aliases, regs, src_version, os)


if __name__ == "__main__":
    main()
