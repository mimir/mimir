#include "mim/plug/arm/emit.h"

#include <print>
#include <ranges>
#include <variant>

#include <mim/plugin.h>

#include <mim/plug/mach/emit.h>
#include <mim/plug/math/math.h>

#include "mim/plug/arm/insn_table.h"
#include "mim/plug/arm/target.h"

namespace mim::plug::arm {

using namespace std::string_literals;
using mach::Reg;
using mach::Src;

namespace {

/// The AAPCS64 condition codes in hardware order; `arm.cc`'s subtag indexes this table.
constexpr std::array<std::string_view, 16> ccs
    = {"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"};

/// Are the @p bits of a float of width @p w the 8-bit immediate of `fmov`, i.e. `a:¬b:b…b:cdefgh:0…0`?
bool is_fimm8(u64 bits, u64 w) {
    auto [zeros, exp] = w == 64 ? std::pair{48, (bits >> 54) & 0x1ff} : std::pair{19, (bits >> 25) & 0x3f};
    auto b1           = w == 64 ? 0x0ffu : 0x1fu;
    return (bits & ((u64(1) << zeros) - 1)) == 0 && (exp == b1 || exp == b1 + 1);
}

/// The encoding of the zero register in an operand that is no `sp`.
constexpr size_t Zr = 31;

/// `x17` holds a literal operand; `x16` holds a second one, breaks a copy cycle, or carries a spill slot.
constexpr size_t Scratch = encoding(reg::x16), Scratch2 = encoding(reg::x17);

/// The bit width of the register holding a value of @p type; a spill slot is as wide as its value.
u64 width(const Def* type) {
    if (mach::has_vec_width(type)) return mach::vec_width(type);
    if (auto spill = Axm::isa<mach::Spill>(type)) return width(spill->arg());
    return Idx::expect_bitwidth(type, "an integer");
}

/// An immediate or a condition code.
struct Imm {
    u64 val;
};

/// An operand of an Opcode's asm template: a register, an immediate, or the text of a label or a float.
using Operand = std::variant<size_t, Imm, std::string>;

/// The register @p r as an operand of the kind @p kind, where `31` is the zero register or, for a `…sp` kind, `sp`.
std::string reg_text(std::string_view kind, size_t r) {
    auto x = kind.starts_with("GPR64") || kind.ends_with("reg64");
    if (kind.starts_with("GPR") || kind.ends_with("reg32") || kind.ends_with("reg64")) {
        if (r == 31) return kind.ends_with("sp") ? (x ? "sp" : "wsp") : (x ? "xzr" : "wzr");
        return std::format("{}{}", x ? 'x' : 'w', r);
    }
    if (kind.starts_with("FPR")) {
        auto bits = std::stoull(std::string(kind.substr(3, kind.find_first_not_of("0123456789", 3) - 3)));
        return std::format("{}{}", "bhsdq"[std::countr_zero(bits / 8)], r);
    }
    return std::format("v{}", r);
}

/// The prefix of a whole 64-bit register of class @p cls.
char wide(Target::Class cls) { return cls == Target::Vec ? 'd' : 'x'; }

/// Writes one function in AArch64 syntax.
class Emitter : public mach::Emitter {
public:
    Emitter(std::ostream& os, Emit& emit, Lam* fun)
        : mach::Emitter(emit.target(), os, emit, fun)
        , emit_(emit) {}

private:
    /// The frame address @p off bytes above `sp`.
    static std::string at(size_t off) { return std::format("[sp, #{}]", off); }
    std::string slot(size_t i) const { return at(slot_off(i)); }
    /// The slots lie above the saved registers, from a multiple of slot_align() above `sp`.
    size_t slot_off(size_t i) const { return save_off(0) + size_t(fe::pad(8 * num_saved(), slot_align())) + 8 * i; }
    /// The saved registers lie above the out() bytes for the arguments of calls.
    size_t save_off(size_t i) const { return out() + 8 * i; }
    size_t frame_size() const { return size_t(fe::pad(slot_off(num_slots()), 16)); }
    /// The saved registers in frame order.
    fe::Vector<Reg> saved_regs() const;
    /// Stores or loads the saved registers, two of one class at a time.
    void move_saved(std::ostream&, std::string_view pair, std::string_view single) const;
    /// The opcodes that `arm_isel.facts.opcodes` names for the instruction @p id in the form @p form at width @p w.
    template<size_t N = 1>
    std::array<const mach::Opcode*, N> opcodes(flags_t id, std::string_view form, u64 w) const;
    const mach::Opcode& opcode(flags_t id, std::string_view form, u64 w) const { return *opcodes(id, form, w)[0]; }
    /// The opcode of @p id in the form @p form on operands of @p type, for its lanes if mach::is_vinsn().
    const mach::Opcode& opcode(flags_t id, std::string_view form, const Def* type) const {
        return *opcodes<1>(id, form, type)[0];
    }
    template<size_t N>
    std::array<const mach::Opcode*, N> opcodes(flags_t id, std::string_view form, const Def* type) const {
        return mach::Emitter::opcodes<N>(insn::opcodes, insn::catalog, id, form, type);
    }
    /// The `mach.Pred` @p type gathered into or spread from a general-purpose register @p r by pbits/pfrombits.
    void pbits(size_t dst, size_t p, const Def* type);
    void pfrombits(size_t dst, size_t x, const Def* type);
    /// Prints @p op with its outputs and then its inputs @p ops; a register's name is that of its operand kind.
    void print(const mach::Opcode& op, fe::View<Operand> ops);
    void print(const mach::Opcode& op, std::initializer_list<Operand> ops) {
        print(op, fe::View<Operand>(ops.begin(), ops.size()));
    }
    /// Appends the operands of the address @p a of an access of @p bytes bytes to @p ops and yields the suffix of its
    /// form: `""` for `[base, #off]` as `ldr`/`str`, `u` for it as `ldur`/`stur`, and `x` for `[base, i, lsl #s]`.
    std::string_view address(const Def* a, u64 bytes, fe::Vector<Operand>& ops);
    /// Prints the load or store @p id of a value of @p type in the form @p form from @p first and the operands of
    /// @p addr.
    void mem(flags_t id, std::string_view form, const Def* type, Operand first, const Def* addr);
    /// The `ldr` or `str` @p op of the `q` register @p r at @p off bytes above `sp`, which `ldr` only takes in steps of
    /// 16.
    void qmem(std::string_view op, size_t r, size_t off);

    /// The register of the operand @p def; a literal goes into @p scratch.
    size_t operand(const Def* def, size_t scratch);
    void insn(const Def* res, const Def* f, const Def* x);
    void fmov_imm(size_t dst, const Def* lit);
    /// Puts the vector literal @p lit into `v`@p dst: zero and all ones by `movi`, else from the pool via `x17`.
    void vconst(size_t dst, const Def* lit);
    /// Loads the constant of @p words from the pool into `q`@p dst via `x17`.
    void ldr_pool(size_t dst, fe::View<u64> words);

    void step(const App*) final;
    void move(Reg dst, Reg src, u64 bits) final {
        auto c = wide(dst.cls);
        if (dst == src) return;
        if (bits > 64) return line("mov v{}.16b, v{}.16b", dst.num, src.num);
        line("{} {}{}, {}{}", c == 'd' ? "fmov" : "mov", c, dst.num, c, src.num);
    }
    std::optional<Reg> scratch(Target::Class cls) const final {
        return cls == Target::Vec ? Reg{Fpr_Scratch, Target::Vec} : Reg{Scratch};
    }
    void mov_imm(Reg dst, const Def* lit) final;
    /// Puts @p val into the general-purpose register @p dst.
    void mov_int(size_t dst, u64 val);
    void copy_slots(fe::View<std::pair<size_t, size_t>> copies, std::optional<size_t>) final {
        for (auto [to, from] : copies) {
            line("ldr x{}, {}", Scratch, slot(from));
            line("str x{}, {}", Scratch, slot(to));
        }
    }
    void jmp(std::string_view label) final { line("b {}", label); }
    void branch_cc(size_t cc, std::string_view label) final { line("b.{} {}", ccs[cc], label); }
    void branch_if(size_t r, std::string_view label, bool unless) final {
        line("{} w{}, {}", unless ? "cbz" : "cbnz", r, label);
    }
    void call_insn(std::string_view sym) final { line("bl {}", sym); }
    /// Stores @p src, a value of @p type, at @p off bytes above `sp`.
    void put(Src src, const Def* type, size_t off) {
        if (src.imm && mach::num_lanes(type) > 1) {
            auto words = mach::lit_words(src.imm);
            for (size_t k = 0; k != words.size(); ++k) {
                mov_int(Scratch2, words[k]);
                line("str x{}, {}", Scratch2, at(off + 8 * k));
            }
            return;
        }
        if (src.imm) return line("str x{}, {}", operand(src.imm, Scratch2), at(off));
        if (width(type) > 64) return qmem("str", src.reg.num, off);
        line("str {}{}, {}", wide(src.reg.cls), src.reg.num, at(off));
    }
    void spill(Src src, const Def* type, size_t i) final { put(src, type, slot_off(i)); }
    void store_arg(Src src, const Def* type, size_t i) final { put(src, type, 8 * i); }
    void load_res(Reg dst, const Def* type, size_t i) final {
        if (width(type) > 64) return qmem("ldr", dst.num, 8 * i);
        line("ldr {}{}, {}", wide(dst.cls), dst.num, at(8 * i));
    }
    void reload(Reg dst, const Def* type, size_t i) final {
        if (width(type) > 64) return qmem("ldr", dst.num, slot_off(i));
        line("ldr {}{}, {}", wide(dst.cls), dst.num, slot(i));
    }
    /// Above the frame and the frame record are the arguments in 8-byte slots (AAPCS64, not Apple's).
    size_t in_off(size_t i) const { return frame_size() + (calls() ? 16 : 0) + 8 * i; }
    void store_tail_arg(Src src, const Def* type, size_t i) final { put(src, type, in_off(i)); }
    void copy_tail_arg(size_t i) final {
        line("ldr x{}, {}", Scratch, at(8 * i));
        line("str x{}, {}", Scratch, at(in_off(i)));
    }
    void load_arg(Reg dst, const Def* type, size_t i) final {
        if (width(type) > 64) return qmem("ldr", dst.num, in_off(i));
        line("ldr {}{}, {}", wide(dst.cls), dst.num, at(in_off(i)));
    }
    void slot_addr(size_t dst, size_t first) final;
    void arg_addr(size_t dst, size_t i) final {
        if (auto off = in_off(i); off < 4096) return line("add x{}, sp, #{}", dst, off);
        mov_int(dst, in_off(i));
        line("add x{}, sp, x{}", dst, dst);
    }
    void prologue(std::ostream& os) final;
    void leave() final;
    std::string_view function_type() const final { return "%function"; }

    Emit& emit_;
};

template<size_t N>
std::array<const mach::Opcode*, N> Emitter::opcodes(flags_t id, std::string_view form, u64 w) const {
    return mach::Emitter::opcodes<N>(insn::opcodes, insn::catalog, id, form, w);
}

void Emitter::print(const mach::Opcode& op, fe::View<Operand> os) {
    assert(os.size() == mach::operands(op).size());
    auto fixed = [&](size_t i, std::string_view w) {
        auto n = std::stoull(std::string(w.substr(1)));
        if (w[0] == '=') return std::holds_alternative<size_t>(os[i]) && std::get<size_t>(os[i]) == n;
        return std::holds_alternative<Imm>(os[i]) && std::get<Imm>(os[i]).val == n;
    };
    auto text = [&](size_t i, std::string_view kind) -> std::string {
        if (auto r = std::get_if<size_t>(&os[i])) return reg_text(kind, *r);
        if (auto t = std::get_if<std::string>(&os[i])) return *t;
        auto n = std::get<Imm>(os[i]).val;
        if (kind == "ccode") return std::string(ccs[n]);
        if (kind == "inv_ccode") return std::string(ccs[n ^ 1]);
        if (kind.starts_with("ro_Xextend")) return std::format("lsl #{}", n);
        if (kind.starts_with("VectorIndex")) return std::format("[{}]", n);
        if (kind == "simm9") return std::format("#{}", std::bit_cast<s64>(n));
        return std::format("#{}", n);
    };
    line("{}", mach::print(op, insn::aliases, fixed, text));
}

size_t Emitter::operand(const Def* def, size_t scratch) {
    if (!Lit::isa(def)) return use_reg(def);
    mov_imm(Reg{scratch}, def);
    return scratch;
}

void Emitter::mov_imm(Reg dst, const Def* lit) {
    if (dst.cls == Target::Vec && mach::num_lanes(lit->type()) > 1) return vconst(dst.num, lit);
    if (dst.cls == Target::Vec) return fmov_imm(dst.num, lit);
    mov_int(dst.num, *Lit::isa<u64>(lit));
}

// A `movz` or, if more of its 16-bit chunks are all ones than zero, a `movn`, then a `movk` for each other chunk.
void Emitter::mov_int(size_t dst, u64 val) {
    // Writing a `w` register clears the upper half.
    auto w     = val >> 32 == 0 ? u64(32) : u64(64);
    auto chunk = [&](u64 i) { return val >> (16 * i) & 0xffff; };
    auto shift = [](u64 i) { return i == 0 ? ""s : std::format(", lsl #{}", 16 * i); };
    auto n     = w / 16;
    auto zeros = size_t(0), ones = size_t(0);
    for (u64 i = 0; i != n; ++i)
        zeros += chunk(i) == 0, ones += chunk(i) == 0xffff;
    auto inv   = ones > zeros;
    auto skip  = inv ? u64(0xffff) : u64(0);
    auto first = u64(0);
    while (first + 1 != n && chunk(first) == skip)
        ++first;
    auto c    = chunk(first);
    auto more = std::ranges::count_if(std::views::iota(first + 1, n), [&](u64 i) { return chunk(i) != skip; });
    if (more != 0 && fits_mask(val, w)) return print(opcode(Annex::Base<mov>, "rl", w), {dst, Zr, Imm{val}});
    print(opcode(Annex::Base<mov>, inv ? "rn" : "ri", w), {dst, Imm{inv ? ~c & 0xffff : c}, shift(first)});
    for (auto i = first + 1; i != n; ++i)
        if (chunk(i) != skip) print(*opcodes<2>(Annex::Base<mov>, "rk", w)[1], {dst, dst, Imm{chunk(i)}, shift(i)});
}

void Emitter::insn(const Def* res, const Def* f, const Def* x) {
    auto [axm, curry, _] = Axm::get(f);
    auto id              = axm->base();
    auto imm             = [](u64 n) { return Imm{n}; };

    // A literal second operand that @p fits is an immediate.
    auto binary = [&](auto fits) {
        auto [a, b] = x->projs<2>();
        auto w      = width(res->type());
        auto ra     = operand(a, Scratch2);
        if (Lit::isa(b) && fits(b)) return print(opcode(id, "ri", w), {def_reg(res), ra, imm(Lit::as<u64>(b))});
        print(opcode(id, "rr", w), {def_reg(res), ra, operand(b, Lit::isa(a) ? Scratch : Scratch2)});
    };
    auto none = [](const Def*) { return false; };
    // A shift by a literal is a bitfield move of the register's 32 or 64 bits.
    auto shift = [&]() {
        auto [a, b] = x->projs<2>();
        auto w      = width(res->type());
        auto l      = Lit::isa<u64>(b);
        if (!l || *l >= w) return binary(none);
        auto n   = *l;
        auto rw  = w <= 32 ? u64(32) : u64(64);
        auto& op = opcode(id, "ri", w);
        if (id == Annex::Base<shl>) return print(op, {def_reg(res), use_reg(a), imm((rw - n) % rw), imm(rw - 1 - n)});
        print(op, {def_reg(res), use_reg(a), imm(n), imm(rw - 1)});
    };
    auto unary          = [&](std::string_view form, u64 w) { print(opcode(id, form, w), {def_reg(res), use_reg(x)}); };
    constexpr u64 Imm12 = 4096;

    if (id == Annex::Base<add> || id == Annex::Base<sub>)
        binary(fits_imm);
    else if (id == Annex::Base<and_> || id == Annex::Base<or_> || id == Annex::Base<xor_>)
        binary([](const Def* l) { return fits_mask(l); });
    else if (id == Annex::Base<udiv> || id == Annex::Base<sdiv> || id == Annex::Base<umulh> || id == Annex::Base<smulh>
             || id == Annex::Base<eon> || id == Annex::Base<bic> || id == Annex::Base<orn>)
        binary(none);
    else if (id == Annex::Base<mvn>)
        print(opcode(id, "rr", width(res->type())), {def_reg(res), Zr, use_reg(x)});
    else if (id == Annex::Base<mul> || id == Annex::Base<umull> || id == Annex::Base<smull>) {
        auto [a, b] = x->projs<2>();
        auto ra     = operand(a, Scratch2);
        print(opcode(id, "rr", width(res->type())),
              {def_reg(res), ra, operand(b, Lit::isa(a) ? Scratch : Scratch2), Zr});
    } else if (id == Annex::Base<madd>) {
        auto scratch = std::array{Scratch2, Scratch};
        auto next    = size_t(0);
        auto ops     = x->projs<3>([&](const Def* op) { return operand(op, scratch[Lit::isa(op) ? next++ : 0]); });
        print(opcode(id, "rr", width(res->type())), {def_reg(res), ops[0], ops[1], ops[2]});
    } else if (id == Annex::Base<shl> || id == Annex::Base<shr> || id == Annex::Base<sar>)
        shift();
    else if (id == Annex::Base<sext>) {
        auto ws = Idx::expect_bitwidth(x->type(), "an integer");
        auto wd = width(res->type());
        if (ws == 64) return move(Reg{def_reg(res)}, Reg{use_reg(x)}, 0);
        print(opcode(id, std::format("bf{}", mach::reg_width_bits(wd)), ws),
              {def_reg(res), use_reg(x), imm(0), imm(ws - 1)});
    } else if (id == Annex::Base<zero>) {
        auto w  = Idx::expect_bitwidth(x->type(), "an integer");
        auto rd = def_reg(res);
        auto rs = use_reg(x);
        if (w < 32) return print(opcode(id, "bf", w), {rd, rs, imm(0), imm(w - 1)});
        if (w == 32) return print(opcode(id, "bf", w), {rd, Zr, rs});
        move(Reg{rd}, Reg{rs}, 0);
    } else if (id == Annex::Base<trunc>) {
        move(Reg{def_reg(res)}, Reg{use_reg(x)}, 0);
    } else if (id == Annex::Base<mov>) {
        mov_imm(Reg{def_reg(res)}, x);
    } else if (id == Annex::Base<cmp>) {
        auto [a, b] = x->projs<2>();
        auto w      = width(a->type());
        auto ra     = operand(a, Scratch2);
        if (auto l = Lit::isa<u64>(b); l && *l < Imm12) return print(opcode(id, "ri", w), {Zr, ra, imm(*l)});
        print(opcode(id, "rr", w), {Zr, ra, operand(b, Lit::isa(a) ? Scratch : Scratch2)});
    } else if (id == Annex::Base<cc>) {
        // `cset` is `csinc` of the zero register under the negated condition.
        print(opcode(id, "rr", 8), {def_reg(res), Zr, Zr, Imm{u64(axm->sub() ^ 1)}});
    } else if (id == Annex::Base<csel>) {
        auto [_, a, b] = x->projs<3>();
        auto ra        = operand(a, Scratch2);
        auto rb        = operand(b, Lit::isa(a) ? Scratch : Scratch2);
        print(opcode(id, "rr", width(res->type())), {def_reg(res), rb, ra, Imm{axm->sub()}});
    } else if (id == Annex::Base<cneg>) {
        // `cneg` is `csneg` of the operand twice under the negated condition.
        auto rx = operand(x->proj(2, 1), Scratch2);
        print(opcode(id, "rr", width(res->type())), {def_reg(res), rx, rx, Imm{u64(axm->sub() ^ 1)}});
    } else if (id == Annex::Base<fadd> || id == Annex::Base<fsub> || id == Annex::Base<fmul> || id == Annex::Base<fdiv>
               || id == Annex::Base<fmin> || id == Annex::Base<fmax> || id == Annex::Base<ieee754min>
               || id == Annex::Base<ieee754max> || id == Annex::Base<vzip1> || id == Annex::Base<pand>
               || id == Annex::Base<por> || id == Annex::Base<pxor> || id == Annex::Base<puzp1> || is_ivalu(id)) {
        auto [a, b] = x->projs<2>();
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<vneg> || id == Annex::Base<pnot> || id == Annex::Base<fsqrt>
               || id == Annex::Base<fabs>) {
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(x)});
    } else if (id == Annex::Base<vshl> || id == Annex::Base<vushr> || id == Annex::Base<vsshr>) {
        auto [a, c] = x->projs<2>();
        print(opcode(id, "ri", res->type()), {def_reg(res), use_reg(a), imm(u64(nat(c)))});
    } else if (id == Annex::Base<vumov>) {
        auto [v, i] = x->projs<2>();
        print(opcode(id, "rix", v->type()), {def_reg(res), use_reg(v), imm(u64(nat(i)))});
    } else if (id == Annex::Base<vins>) {
        auto [v, y, i] = x->projs<3>();
        auto dst       = def_reg(res);
        assert(use_reg(v) == dst);
        print(opcode(id, "rix", res->type()), {dst, use_reg(v), imm(u64(nat(i))), operand(y, Scratch2)});
    } else if (id == Annex::Base<vdupr>) {
        print(opcode(id, "rrx", res->type()), {def_reg(res), operand(x, Scratch2)});
    } else if (id == Annex::Base<pandn>) {
        // `bic` clears the bits of its second operand.
        auto [a, b] = x->projs<2>();
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(b), use_reg(a)});
    } else if (id == Annex::Base<vicmp>) {
        auto [a, b] = x->projs<2>();
        print(opcode(id, vicmp_form(axm->sub()), a->type()), {def_reg(res), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<vbsl> || id == Annex::Base<vblend>) {
        auto [p, a, b] = x->projs<3>();
        auto dst       = def_reg(res);
        assert(use_reg(p) == dst);
        print(opcode(id, "rr", res->type()), {dst, use_reg(p), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<vfcmp>) {
        auto [a, b] = x->projs<2>();
        print(opcode(id, vfcmp_form(axm->sub()), a->type()), {def_reg(res), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<fmadd>) {
        auto [c, a, b] = x->projs<3>();
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(a), use_reg(b), use_reg(c)});
    } else if (id == Annex::Base<fmla>) {
        auto [c, a, b] = x->projs<3>();
        auto dst       = def_reg(res);
        assert(use_reg(c) == dst);
        print(opcode(id, "rr", res->type()), {dst, use_reg(c), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<vlane> || id == Annex::Base<vdup>) {
        auto [v, i] = x->projs<2>();
        print(opcode(id, "ri", res->type()), {def_reg(res), use_reg(v), imm(u64(nat(i)))});
    } else if (id == Annex::Base<arm::pbits>) {
        pbits(def_reg(res), use_reg(x), x->type());
    } else if (id == Annex::Base<arm::pfrombits>) {
        pfrombits(def_reg(res), use_reg(x), res->type());
    } else if (id == Annex::Base<psxtl>) {
        print(opcode(id, Lit::as(f->as<App>()->arg()) ? "rh" : "rl", res->type()), {def_reg(res), use_reg(x), imm(0)});
    } else if (id == Annex::Base<i2f> || id == Annex::Base<u2f> || id == Annex::Base<f2i> || id == Annex::Base<f2u>
               || id == Annex::Base<f2f>)
        unary(std::format("rr{}", width(res->type())), width(x->type()));
    else if (id == Annex::Base<fbits> || id == Annex::Base<bitsf>)
        unary("rr", width(x->type()));
    else if (id == Annex::Base<fmov>)
        mov_imm(Reg{def_reg(res), Target::Vec}, x);
    else if (id == Annex::Base<fcmp>) {
        auto [a, b] = x->projs<2>();
        print(opcode(id, "rr", width(a->type())), {use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<fcsel>) {
        auto [_, a, b] = x->projs<3>();
        print(opcode(id, "rr", width(res->type())), {def_reg(res), use_reg(b), use_reg(a), Imm{axm->sub()}});
    } else {
        f->blame("{} backend: cannot emit `{}`", backend(), axm).bail();
    }
}

// Shifts each lane's top bit down and accumulates neighbors into ever wider lanes of `v31`, down to the low bits.
void Emitter::pbits(size_t dst, size_t p, const Def* type) {
    auto v = Fpr_Scratch;
    // The lane bits sum pairwise into a byte per half, or into one halfword.
    if (auto w = mach::isa_pred(type)->first; w == 8 || w == 16) {
        ldr_pool(v, mach::lane_bit_words(w, 128 / w));
        line("and v{}.16b, v{}.16b, v{}.16b", v, v, p);
        if (w == 16)
            line("addv h{}, v{}.8h", v, v);
        else
            for (int i = 0; i != 3; ++i)
                line("addp v{}.16b, v{}.16b, v{}.16b", v, v, v);
        return line("umov w{}, v{}.h[0]", dst, v);
    }
    if (mach::isa_pred(type)->first == 32) {
        auto [ushr, usra, xtn, usrad, fmov] = opcodes<5>(Annex::Base<arm::pbits>, "rr32", type);
        print(*ushr, {v, p, Imm{31}});
        print(*usra, {v, v, v, Imm{31}});
        print(*xtn, {v, v});
        print(*usrad, {v, v, v, Imm{30}});
        return print(*fmov, {dst, v});
    }
    auto [ushr, xtn, usrad, fmov] = opcodes<4>(Annex::Base<arm::pbits>, "rr32", type);
    print(*ushr, {v, p, Imm{63}});
    print(*xtn, {v, v});
    print(*usrad, {v, v, v, Imm{31}});
    print(*fmov, {dst, v});
}

// The lane bits `1 << i` go through `x17` into `v31`, against which `cmtst` tests the broadcast bits.
void Emitter::pfrombits(size_t dst, size_t x, const Def* type) {
    auto v = Fpr_Scratch;
    if (auto w = mach::isa_pred(type)->first; w == 8 || w == 16) {
        if (w == 16) {
            line("dup v{}.8h, w{}", dst, x);
        } else {
            line("dup v{}.8b, w{}", dst, x);
            line("lsr w{}, w{}, #8", Scratch2, x);
            line("dup v{}.8b, w{}", v, Scratch2);
            line("mov v{}.d[1], v{}.d[0]", dst, v);
        }
        ldr_pool(v, mach::lane_bit_words(w, 128 / w));
        auto a = w == 8 ? "16b" : "8h";
        return line("cmtst v{}.{}, v{}.{}, v{}.{}", dst, a, dst, a, v, a);
    }
    auto w32      = mach::isa_pred(type)->first == 32;
    auto [lo, hi] = w32 ? std::pair<u64, u64>{0x2'0000'0001, 0x8'0000'0004} : std::pair<u64, u64>{1, 2};
    // The `mov`s are mov_int's; the others are `fmov`, `ins`, `dup`, and `cmtst`.
    auto spread = [&](const auto& ops) {
        auto n = ops.size();
        mov_int(Scratch2, lo);
        print(*ops[w32 ? 2 : 1], {v, Scratch2});
        mov_int(Scratch2, hi);
        print(*ops[n - 3], {v, v, Imm{1}, Scratch2});
        print(*ops[n - 2], {dst, x});
        print(*ops[n - 1], {dst, dst, v});
    };
    if (w32) return spread(opcodes<8>(Annex::Base<arm::pfrombits>, "rr32", type));
    spread(opcodes<6>(Annex::Base<arm::pfrombits>, "rr32", type));
}

void Emitter::fmov_imm(size_t dst, const Def* lit) {
    auto w    = width(lit->type());
    auto bits = *Lit::isa<u64>(lit);
    if (w != 32 && w != 64) lit->blame("{} backend: `math.F` of {} bits is not supported", backend(), w).bail();
    if (bits == 0) return print(opcode(Annex::Base<fmov>, "rz", w), {dst, Zr});
    if (is_fimm8(bits, w)) {
        auto imm = std::format("{}", w == 64 ? std::bit_cast<f64>(bits) : f64(std::bit_cast<f32>(u32(bits))));
        if (imm.find('.') == std::string::npos) imm += ".0";
        return print(opcode(Annex::Base<fmov>, "ri", w), {dst, "#" + imm});
    }
    mov_int(Scratch2, bits);
    print(opcode(Annex::Base<fmov>, "rz", w), {dst, Scratch2});
}

void Emitter::vconst(size_t dst, const Def* lit) {
    auto words = mach::lit_words(lit);
    if (std::ranges::all_of(words, [](u64 q) { return q == 0; })) return line("movi v{}.2d, #0", dst);
    if (std::ranges::all_of(words, [](u64 q) { return q == ~u64(0); }))
        return line("movi v{}.2d, #0xffffffffffffffff", dst);
    ldr_pool(dst, words);
}

void Emitter::ldr_pool(size_t dst, fe::View<u64> words) {
    auto l = emit_.pool(words);
    if (Target::is_elf()) {
        line("adrp x{}, {}", Scratch2, l);
        return line("ldr q{}, [x{}, :lo12:{}]", dst, Scratch2, l);
    }
    line("adrp x{}, {}@PAGE", Scratch2, l);
    line("ldr q{}, [x{}, {}@PAGEOFF]", dst, Scratch2, l);
}

void Emitter::step(const App* app) {
    if (Axm::isa<mach::sched>(app)) return insn(Target::sched_res(app), Target::sched_insn(app), app->arg());

    if (Axm::isa<load>(app) || Axm::isa<fload>(app) || Axm::isa<vload>(app)) {
        auto [_, p] = app->args<2>();
        auto res    = app->proj(2, 1);
        auto id     = app->axm()->base();
        return mem(id, "rm", res->type(), def_reg(res), p);
    }

    if (Axm::isa<store>(app) || Axm::isa<fstore>(app) || Axm::isa<vstore>(app)) {
        auto [_, p, v] = app->args<3>();
        auto id        = app->axm()->base();
        return mem(id, "mr", v->type(), operand(v, Scratch2), p);
    }

    app->blame("{} backend: cannot emit `{}`", backend(), app).bail();
}

std::string_view Emitter::address(const Def* a, u64 bytes, fe::Vector<Operand>& ops) {
    auto ix           = Axm::isa<mach::index>(a);
    auto [disp, base] = Axm::as<mach::addr>(ix ? ix->decurry()->arg() : a)->args<2>();
    auto d            = std::bit_cast<s64>(Lit::as<u64>(disp));
    ops.emplace_back(use_reg(base));
    if (ix) {
        auto [i, scale] = ix->args<2>();
        auto s          = Lit::as<u64>(scale);
        if (d != 0 || (s != 0 && u64(1) << s != bytes))
            a->blame("{} backend: AArch64 has no address `{}` for {} bytes", backend(), a, bytes).bail();
        ops.emplace_back(use_reg(i));
        ops.emplace_back(Imm{s});
        return "x";
    }
    ops.emplace_back(Imm{u64(d)});
    if (d >= 0 && d % s64(bytes) == 0 && d / s64(bytes) < 4096) return "";
    if (!fits_disp(bytes, d)) a->blame("{} backend: offset {} does not fit a load or store", backend(), d).bail();
    return "u";
}

void Emitter::mem(flags_t id, std::string_view form, const Def* type, Operand first, const Def* addr) {
    auto ops    = fe::Vector<Operand>{first};
    auto suffix = address(addr, std::max<u64>(width(type) / 8, 1), ops);
    print(opcode(id, std::format("{}{}", form, suffix), type), ops);
}

void Emitter::qmem(std::string_view op, size_t r, size_t off) {
    if (off % 16 == 0 && off / 16 < 4096) return line("{} q{}, [sp, #{}]", op, r, off);
    if (off < 256) return line("{}ur q{}, [sp, #{}]", op.substr(0, 2), r, off);
    line("add x{}, sp, #{}", Scratch2, off);
    line("{} q{}, [x{}]", op, r, Scratch2);
}

void Emitter::slot_addr(size_t dst, size_t first) {
    auto off = slot_off(first);
    if (off <= 4095) return line("add x{}, sp, #{}", dst, off);
    mov_int(Scratch2, off);
    line("add x{}, sp, x{}", dst, Scratch2);
}

fe::Vector<Reg> Emitter::saved_regs() const {
    auto regs = fe::Vector<Reg>();
    for (auto cls : {Target::Gpr, Target::Vec})
        for (auto r : saved(cls))
            regs.emplace_back(r, cls);
    return regs;
}

void Emitter::move_saved(std::ostream& os, std::string_view pair, std::string_view single) const {
    auto regs = saved_regs();
    for (size_t i = 0; i != regs.size(); ++i) {
        auto [num, cls] = regs[i];
        if (i + 1 != regs.size() && regs[i + 1].cls == cls) {
            std::println(os, "\t{} {}{}, {}{}, {}", pair, wide(cls), num, wide(cls), regs[i + 1].num, at(save_off(i)));
            ++i;
        } else {
            std::println(os, "\t{} {}{}, {}", single, wide(cls), num, at(save_off(i)));
        }
    }
}

// A leaf keeps its return address in `x30` and needs no frame record.
void Emitter::prologue(std::ostream& os) {
    auto frame = frame_size();
    if (calls()) {
        std::println(os, "\tstp x29, x30, [sp, #-16]!");
        std::println(os, "\tmov x29, sp");
    }
    if (frame != 0) std::println(os, "\tsub sp, sp, #{}", frame);
    move_saved(os, "stp", "str");
}

void Emitter::leave() {
    move_saved(body(), "ldp", "ldr");
    if (auto frame = frame_size()) line("add sp, sp, #{}", frame);
    if (calls()) line("ldp x29, x30, [sp], #16");
}

} // namespace

void Emit::emit(std::ostream& os, Lam* fun, bool global) { Emitter(os, *this, fun).emit(global); }

} // namespace mim::plug::arm
