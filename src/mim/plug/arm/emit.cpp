#include "mim/plug/arm/emit.h"

#include <print>

#include <mim/plugin.h>

#include <mim/plug/mach/emit.h>
#include <mim/plug/math/math.h>

#include "mim/plug/arm/target.h"

namespace mim::plug::arm {

using mach::Reg;
using mach::Src;

namespace {

/// The AAPCS64 condition codes in hardware order; `arm.cc`'s subtag indexes this table.
constexpr std::array<std::string_view, 16> ccs
    = {"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"};

/// Are the @p bits of a float of width @p w the 8-bit immediate of `fmov`, i.e. `a:¬b:b…b:cdefgh:0…0`?
bool is_fimm8(u64 bits, nat_t w) {
    auto [zeros, exp] = w == 64 ? std::pair{48, (bits >> 54) & 0x1ff} : std::pair{19, (bits >> 25) & 0x3f};
    auto b1           = w == 64 ? 0x0ffu : 0x1fu;
    return (bits & ((u64(1) << zeros) - 1)) == 0 && (exp == b1 || exp == b1 + 1);
}

/// `x17` holds a literal operand; `x16` holds a second one, breaks a copy cycle, or carries a spill slot.
constexpr size_t Scratch = encoding(reg::x16), Scratch2 = encoding(reg::x17);

/// The bit width of the register holding a value of @p type.
nat_t width(const Def* type) {
    if (auto w = math::isa_f(type)) return *w;
    return Idx::expect_bitwidth(type, "an integer");
}

/// The `b`/`h` suffix of a load or store of width @p w.
std::string_view suffix(nat_t w) { return w <= 8 ? "b" : w <= 16 ? "h" : ""; }

/// The prefix of a whole 64-bit register of class @p cls.
char wide(Target::Class cls) { return cls == Target::Fpr ? 'd' : 'x'; }

std::string reg(size_t r, nat_t w) { return std::format("{}{}", w == 64 ? 'x' : 'w', r); }
/// The `w`/`x` or `s`/`d` name of the register @p r holding a value of @p type.
std::string name(size_t r, const Def* type) {
    if (!math::isa_f(type)) return reg(r, width(type));
    return std::format("{}{}", width(type) == 64 ? 'd' : 's', r);
}

/// Writes one function in AArch64 syntax.
class Emitter : public mach::Emitter {
public:
    Emitter(std::ostream& os, Emit& emit, Lam* fun)
        : mach::Emitter(emit.target(), os, emit, fun) {}

private:
    /// The frame address @p off bytes above `sp`, also while push_slot() moved `sp` down.
    std::string at(size_t off) const { return std::format("[sp, #{}]", off + pushed_); }
    std::string slot(size_t i) const { return at(8 * (num_saved() + i)); }
    /// The saved registers in frame order.
    fe::Vector<Reg> saved_regs() const;
    /// The register operand @p def of width @p w; a literal goes into @p scratch.
    std::string operand(const Def* def, nat_t w, size_t scratch);
    /// The second operand @p b after @p a: an immediate below @p limit, otherwise a register.
    std::string operand(const Def* a, const Def* b, nat_t w, nat_t limit);
    void insn(const Def* res, const Def* f, const Def* x);
    void fmov_imm(size_t dst, const Def* lit);

    void step(const App*) final;
    void move(Reg dst, Reg src) final {
        auto c = wide(dst.cls);
        if (dst != src) line("{} {}{}, {}{}", c == 'd' ? "fmov" : "mov", c, dst.num, c, src.num);
    }
    std::optional<Reg> scratch(Target::Class cls) const final {
        return cls == Target::Fpr ? Reg{Fpr_Scratch, Target::Fpr} : Reg{Scratch};
    }
    void mov_imm(Reg dst, const Def* lit) final {
        if (dst.cls == Target::Fpr) return fmov_imm(dst.num, lit);
        line("ldr {}, ={}", reg(dst.num, width(lit->type())), *Lit::isa(lit));
    }
    void push_slot(size_t i) final {
        line("ldr x{}, {}", Scratch, slot(i));
        line("str x{}, [sp, #-16]!", Scratch);
        pushed_ += 16;
    }
    void pop_slot(size_t i) final {
        line("ldr x{}, [sp], #16", Scratch);
        pushed_ -= 16;
        line("str x{}, {}", Scratch, slot(i));
    }
    void jmp(std::string_view label) final { line("b {}", label); }
    void branch_cc(size_t cc, std::string_view label) final { line("b.{} {}", ccs[cc], label); }
    void branch_if(size_t r, std::string_view label, bool unless) final {
        line("{} w{}, {}", unless ? "cbz" : "cbnz", r, label);
    }
    void call_insn(std::string_view sym, std::optional<std::array<size_t, Target::Num_Classes>>) final {
        line("bl {}", sym);
    }
    void spill(Src src, const Def*, size_t i) final {
        if (src.imm) return line("str {}, {}", operand(src.imm, 64, Scratch2), slot(i));
        line("str {}{}, {}", wide(src.reg.cls), src.reg.num, slot(i));
    }
    void reload(Reg dst, const Def*, size_t i) final { line("ldr {}{}, {}", wide(dst.cls), dst.num, slot(i)); }
    /// Above `x29` are the caller's `x29` and `x30`, then the arguments in 8-byte slots (AAPCS64, not Apple's).
    void load_arg(Reg dst, const Def*, size_t i) final {
        line("ldr {}{}, [x29, #{}]", wide(dst.cls), dst.num, 16 + 8 * i);
    }
    void slot_addr(size_t dst, size_t first, size_t) final;
    void prologue(std::ostream& os) final;
    void leave() final;
    std::string_view function_type() const final { return "%function"; }

    size_t pushed_ = 0;
};

std::string Emitter::operand(const Def* def, nat_t w, size_t scratch) {
    if (!Lit::isa(def)) return reg(use_reg(def), w);
    mov_imm(Reg{scratch}, def);
    return reg(scratch, w);
}

std::string Emitter::operand(const Def* a, const Def* b, nat_t w, nat_t limit) {
    if (auto l = Lit::isa(b); l && *l < limit) return std::format("#{}", *l);
    return operand(b, w, Lit::isa(a) ? Scratch : Scratch2);
}

void Emitter::insn(const Def* res, const Def* f, const Def* x) {
    auto [axm, curry, _] = Axm::get(f);
    auto id              = axm->base();

    auto three = [&](std::string_view mnemonic, nat_t limit) {
        auto [a, b] = x->projs<2>();
        auto w      = width(res->type());
        auto lhs    = operand(a, w, Scratch2);
        auto rhs    = operand(a, b, w, limit);
        line("{} {}, {}, {}", mnemonic, reg(def_reg(res), w), lhs, rhs);
    };
    auto fthree = [&](std::string_view mnemonic) {
        auto [a, b] = x->projs<2>();
        auto t      = res->type();
        line("{} {}, {}, {}", mnemonic, name(def_reg(res), t), name(use_reg(a), t), name(use_reg(b), t));
    };
    auto two = [&](std::string_view mnemonic) {
        line("{} {}, {}", mnemonic, name(def_reg(res), res->type()), name(use_reg(x), x->type()));
    };
    constexpr nat_t Imm12 = 4096;

    if (id == Annex::Base<add>)
        three("add", Imm12);
    else if (id == Annex::Base<sub>)
        three("sub", Imm12);
    else if (id == Annex::Base<and_>)
        three("and", 0);
    else if (id == Annex::Base<or_>)
        three("orr", 0);
    else if (id == Annex::Base<xor_>)
        three("eor", 0);
    else if (id == Annex::Base<mul>)
        three("mul", 0);
    else if (id == Annex::Base<madd>) {
        auto w       = width(res->type());
        auto scratch = std::array{Scratch2, Scratch};
        auto next    = size_t(0);
        auto ops     = x->projs<3>([&](const Def* op) { return operand(op, w, scratch[Lit::isa(op) ? next++ : 0]); });
        line("madd {}, {}, {}, {}", reg(def_reg(res), w), ops[0], ops[1], ops[2]);
    } else if (id == Annex::Base<udiv>)
        three("udiv", 0);
    else if (id == Annex::Base<sdiv>)
        three("sdiv", 0);
    else if (id == Annex::Base<shl>)
        three("lsl", width(res->type()));
    else if (id == Annex::Base<shr>)
        three("lsr", width(res->type()));
    else if (id == Annex::Base<sar>)
        three("asr", width(res->type()));
    else if (id == Annex::Base<sext>) {
        auto ws = width(x->type());
        auto wd = width(res->type());
        auto rs = use_reg(x);
        auto rd = def_reg(res);
        if (ws == 64) return move(Reg{rd}, Reg{rs});
        line("sbfx {}, {}, #0, #{}", reg(rd, wd), reg(rs, wd), ws);
    } else if (id == Annex::Base<zero>) {
        auto w  = width(x->type());
        auto rs = use_reg(x);
        auto rd = def_reg(res);
        if (w < 32)
            line("ubfx {}, {}, #0, #{}", reg(rd, 32), reg(rs, 32), w);
        else if (w == 32)
            line("mov {}, {}", reg(rd, 32), reg(rs, 32));
        else
            move(Reg{rd}, Reg{rs});
    } else if (id == Annex::Base<trunc>) {
        move(Reg{def_reg(res)}, Reg{use_reg(x)});
    } else if (id == Annex::Base<cmp>) {
        auto [a, b] = x->projs<2>();
        auto w      = width(a->type());
        auto lhs    = operand(a, w, Scratch2);
        auto rhs    = operand(a, b, w, Imm12);
        line("cmp {}, {}", lhs, rhs);
        set_flags(res);
    } else if (id == Annex::Base<cc>) {
        use_flags(x);
        if (auto r = isa_reg(res)) line("cset w{}, {}", *r, ccs[axm->sub()]);
    } else if (id == Annex::Base<csel>) {
        auto [fl, a, b] = x->projs<3>();
        use_flags(fl);
        auto w  = width(res->type());
        auto ra = operand(a, w, Scratch2);
        auto rb = operand(a, b, w, 0);
        line("csel {}, {}, {}, {}", reg(def_reg(res), w), rb, ra, ccs[axm->sub()]);
    } else if (id == Annex::Base<fadd>)
        fthree("fadd");
    else if (id == Annex::Base<fsub>)
        fthree("fsub");
    else if (id == Annex::Base<fmul>)
        fthree("fmul");
    else if (id == Annex::Base<fdiv>)
        fthree("fdiv");
    else if (id == Annex::Base<fsqrt>)
        two("fsqrt");
    else if (id == Annex::Base<fabs>)
        two("fabs");
    else if (id == Annex::Base<i2f>)
        two("scvtf");
    else if (id == Annex::Base<u2f>)
        two("ucvtf");
    else if (id == Annex::Base<f2i>)
        two("fcvtzs");
    else if (id == Annex::Base<f2u>)
        two("fcvtzu");
    else if (id == Annex::Base<f2f>)
        two("fcvt");
    else if (id == Annex::Base<fmov>)
        mov_imm(Reg{def_reg(res), Target::Fpr}, x);
    else if (id == Annex::Base<fcmp>) {
        auto [a, b] = x->projs<2>();
        line("fcmp {}, {}", name(use_reg(a), a->type()), name(use_reg(b), b->type()));
        set_flags(res);
    } else if (id == Annex::Base<fcsel>) {
        auto [fl, a, b] = x->projs<3>();
        use_flags(fl);
        auto t = res->type();
        line("fcsel {}, {}, {}, {}", name(def_reg(res), t), name(use_reg(b), t), name(use_reg(a), t), ccs[axm->sub()]);
    } else {
        f->blame("{} backend: cannot emit `{}`", backend(), axm).bail();
    }
}

void Emitter::fmov_imm(size_t dst, const Def* lit) {
    auto w    = width(lit->type());
    auto bits = *Lit::isa(lit);
    auto d    = name(dst, lit->type());
    if (bits == 0) return line("fmov {}, {}", d, w == 64 ? "xzr" : "wzr");
    if (is_fimm8(bits, w)) {
        auto imm = std::format("{}", w == 64 ? std::bit_cast<f64>(bits) : f64(std::bit_cast<f32>(u32(bits))));
        if (imm.find('.') == std::string::npos) imm += ".0";
        return line("fmov {}, #{}", d, imm);
    }
    line("ldr {}, ={}", reg(Scratch2, w), w == 64 ? bits : u32(bits));
    line("fmov {}, {}", d, reg(Scratch2, w));
}

void Emitter::step(const App* app) {
    if (Axm::isa<mach::sched>(app)) return insn(app->proj(2, 1), Target::sched_insn(app), app->arg());

    if (Axm::isa<load>(app) || Axm::isa<fload>(app)) {
        auto [_, p] = app->args<2>();
        auto res    = app->proj(2, 1);
        line("ldr{} {}, [x{}]", suffix(width(res->type())), name(def_reg(res), res->type()), use_reg(p));
        return;
    }

    if (Axm::isa<store>(app) || Axm::isa<fstore>(app)) {
        auto [_, p, v] = app->args<3>();
        auto w         = width(v->type());
        auto src       = Lit::isa(v) ? operand(v, w, Scratch2) : name(use_reg(v), v->type());
        line("str{} {}, [x{}]", suffix(w), src, use_reg(p));
        return;
    }

    app->blame("{} backend: cannot emit `{}`", backend(), app).bail();
}

void Emitter::slot_addr(size_t dst, size_t first, size_t) {
    auto off = 8 * (num_saved() + first);
    if (off <= 4095) return line("add x{}, sp, #{}", dst, off);
    line("ldr x{}, ={}", Scratch2, off);
    line("add x{}, sp, x{}", dst, Scratch2);
}

fe::Vector<Reg> Emitter::saved_regs() const {
    auto regs = fe::Vector<Reg>();
    for (auto cls : {Target::Gpr, Target::Fpr})
        for (auto r : saved(cls))
            regs.emplace_back(r, cls);
    return regs;
}

void Emitter::prologue(std::ostream& os) {
    auto frame = frame_size();
    std::println(os, "\tstp x29, x30, [sp, #-16]!");
    std::println(os, "\tmov x29, sp");
    if (frame != 0) std::println(os, "\tsub sp, sp, #{}", frame);
    auto regs = saved_regs();
    for (size_t i = 0; i != regs.size(); ++i)
        std::println(os, "\tstr {}{}, {}", wide(regs[i].cls), regs[i].num, at(8 * i));
}

void Emitter::leave() {
    auto regs = saved_regs();
    for (size_t i = 0; i != regs.size(); ++i)
        line("ldr {}{}, {}", wide(regs[i].cls), regs[i].num, at(8 * i));
    line("mov sp, x29");
    line("ldp x29, x30, [sp], #16");
}

} // namespace

void Emit::emit(std::ostream& os, Lam* fun, bool global) { Emitter(os, *this, fun).emit(global); }

} // namespace mim::plug::arm
