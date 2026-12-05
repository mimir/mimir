#include "mim/plug/x86/emit.h"

#include <bit>
#include <map>
#include <print>
#include <ranges>
#include <variant>

#include <mim/plugin.h>

#include <mim/plug/mach/emit.h>
#include <mim/plug/math/math.h>

#include "mim/plug/x86/insn_table.h"
#include "mim/plug/x86/target.h"
#include "mim/plug/x86/x86.h"

namespace mim::plug::x86 {

using namespace std::string_literals;
using mach::Reg;
using mach::Src;

namespace {

using Names = std::array<std::string_view, 4>;

// clang-format off
constexpr std::array<Names, 16> names = {{
    {"%al",   "%ax",   "%eax",  "%rax"}, {"%cl",   "%cx",   "%ecx",  "%rcx"},
    {"%dl",   "%dx",   "%edx",  "%rdx"}, {"%bl",   "%bx",   "%ebx",  "%rbx"},
    {"%spl",  "%sp",   "%esp",  "%rsp"}, {"%bpl",  "%bp",   "%ebp",  "%rbp"},
    {"%sil",  "%si",   "%esi",  "%rsi"}, {"%dil",  "%di",   "%edi",  "%rdi"},
    {"%r8b",  "%r8w",  "%r8d",  "%r8" }, {"%r9b",  "%r9w",  "%r9d",  "%r9" },
    {"%r10b", "%r10w", "%r10d", "%r10"}, {"%r11b", "%r11w", "%r11d", "%r11"},
    {"%r12b", "%r12w", "%r12d", "%r12"}, {"%r13b", "%r13w", "%r13d", "%r13"},
    {"%r14b", "%r14w", "%r14d", "%r14"}, {"%r15b", "%r15w", "%r15d", "%r15"},
}};
// clang-format on

constexpr std::array<std::string_view, 16> ccs
    = {"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np", "l", "ge", "le", "g"};

/// Per `x86.fcmp` subtag: the `setcc` after `ucomiss`, and the result of an unordered comparison where `setcc` errs.
/// An unordered `ucomiss` sets ZF, PF, and CF; isel swaps operands so that only `e` and `une` need the fixup.
constexpr std::array<std::pair<std::string_view, std::optional<bool>>, 16> fccs = {{
    // clang-format off
    {"", {}},  {"e", false}, {"b", false}, {"be", false}, {"a", {}},   {"ae", {}},   {"ne", {}},   {"np", {}},
    {"p", {}}, {"e", {}},    {"b", {}},    {"be", {}},    {"a", true}, {"ae", true}, {"ne", true}, {"", {}},
    // clang-format on
}};
constexpr size_t Fcmp_T                                                         = 15;

size_t log_bytes(u64 w) { return std::countr_zero(w / 8); }
std::string_view name(size_t r, u64 w) { return names[r][log_bytes(w)]; }
/// An 8- or 16-bit write would merge with the stale upper bits, so whatever ignores them writes 32 bits.
u64 wide(u64 w) { return std::max<u64>(w, 32); }
std::string xmm(size_t r) { return std::format("%xmm{}", r); }
/// The XMM, YMM, or ZMM register @p r that holds @p w bits.
std::string vreg(size_t r, u64 w) { return std::format("%{}mm{}", w > 256 ? 'z' : w > 128 ? 'y' : 'x', r); }
/// The mnemonic @p m in the VEX encoding if @p vex.
std::string vx(bool vex, std::string_view m) { return std::format("{}{}", vex ? "v" : "", m); }
std::string kreg(size_t r) { return std::format("%k{}", r); }

bool is_alu(flags_t id) {
    return id == Annex::Base<add> || id == Annex::Base<sub> || id == Annex::Base<and_> || id == Annex::Base<or_>
        || id == Annex::Base<xor_> || id == Annex::Base<imul> || id == Annex::Base<fadd> || id == Annex::Base<fsub>
        || id == Annex::Base<fmul> || id == Annex::Base<fdiv> || id == Annex::Base<funpckl>
        || id == Annex::Base<fmovlh>;
}

/// An operand of an Opcode's asm template: a register or the text of an immediate, address, label, or condition.
using Operand = std::variant<size_t, std::string>;

/// Width of the register holding a value of @p type; a spill slot is as wide as its value.
u64 width(const Def* type) {
    if (mach::isa_pred(type) || math::isa_f(mach::lane(type)) || mach::is_ilanes(type)) return mach::vec_width(type);
    if (auto spill = Axm::isa<mach::Spill>(type)) return width(spill->arg());
    return mach::reg_width_bits(Idx::expect_bitwidth(type, "an integer"));
}

/// Writes one function in AT&T syntax.
class Emitter : public mach::Emitter {
public:
    Emitter(std::ostream& os, Emit& emit, Lam* fun)
        : mach::Emitter(emit.target(), os, emit, fun)
        , emit_(emit) {}

private:
    /// The opcodes that `x86_isel.facts.opcodes` names for the instruction @p id in the form @p form at width @p w.
    template<size_t N = 1>
    std::array<const mach::Opcode*, N> opcodes(flags_t id, std::string_view form, u64 w) const;
    const mach::Opcode& opcode(flags_t id, std::string_view form, u64 w) const { return *opcodes(id, form, w)[0]; }
    /// The opcode of @p id in the form @p form on operands of @p type, from `vopcodes` if is_vinsn().
    const mach::Opcode& opcode(flags_t id, std::string_view form, const Def* type) const {
        auto f = is_vinsn(id) ? mach::lane_format(type) : mach::Format{};
        return vex(*mach::Emitter::opcodes<1>(insn::opcodes, insn::catalog, id, form, width(type), f)[0]);
    }
    const Target& target() const { return static_cast<const Target&>(mach::Emitter::target()); }
    bool vex() const { return target().vex(); }
    /// The VEX twin of the SSE opcode @p op if vex().
    const mach::Opcode& vex(const mach::Opcode& op) const {
        if (vex())
            if (auto twin = mach::lookup(insn::catalog, std::format("V{}", op.name))) return *twin;
        return op;
    }
    /// The first operand of a two-address instruction @p id that yields @p dst, unless the Target unties it.
    size_t tied(flags_t id, const Def* a, [[maybe_unused]] size_t dst) const {
        auto r = use_reg(a);
        assert(r == dst || target().untied(id));
        return r;
    }
    /// Prints @p op with its outputs and then its inputs @p ops; a register's width is that of its operand kind.
    void print(const mach::Opcode& op, std::initializer_list<Operand> ops);

    std::string slot(size_t i, size_t off = 0) const {
        return std::format("{}(%rbp)", int64_t(off) - int64_t(8 * (saved(Target::Gpr).size() + i + 1)));
    }
    std::string imm(const Def* lit, u64 w) const;
    std::string addr(const Def*) const;
    /// A 16-byte constant in the `.rodata` pool, by its two halves.
    std::string pool(u64 lo, u64 hi);
    /// The 16- or 32-byte constant @p qs, of which the first @p bits count.
    std::string pool(std::array<u64, 4> qs, u64 bits);
    /// The 16- or 32-byte constant whose @p n lanes of @p w bits hold `1 << i % w` in lane `i`.
    std::string lane_bits(u64 w, u64 n);
    /// The vector literal @p c in the pool of vectors.
    std::string vpool(const Def* c);
    /// The `andps`/`andpd` mask that clears the sign bit of a value @p w bits wide.
    std::string abs_mask(u64 w) {
        return w == 64 ? pool(0x7fff'ffff'ffff'ffff, 0x7fff'ffff'ffff'ffff)
                       : pool(0x7fff'ffff'7fff'ffff, 0x7fff'ffff'7fff'ffff);
    }
    /// The `f64` 2^32, which turns a signed `i32` into an unsigned one.
    std::string two32() { return pool(std::bit_cast<u64>(4294967296.0), 0); }
    /// A fresh label for an instruction's own fixup.
    std::string local(std::string_view what) {
        return std::format("{}{}.{}{}", target().local_prefix(), fun()->unique_name(), what, sel_++);
    }
    /// `ucomiss src, a` in the form @p form and the `setcc` of the `x86.fcmp` subtag @p sub into @p dst.
    void ucomi(size_t sub, u64 w, std::string_view form, Operand src, size_t a, size_t dst);
    /// The `x86.fsqrt` or conversion @p id in the form @p form of the operand @p src, @p ws bits wide, into the result
    /// @p res.
    void unary(flags_t id, std::string_view form, Operand src, u64 ws, const Def* res);
    void insn(const Def* res, const Def* f, const Def* x);

    void step(const App*) final;
    void move(Reg dst, Reg src, u64 bits) final;
    /// Swaps the contents of @p a and @p b; the XMM registers have no `xchg`.
    void swap(Reg a, Reg b, u64 bits) final;
    void mov_imm(Reg dst, const Def* lit) final;
    /// Puts the vector literal @p lit into the register @p dst: zero and all ones by an idiom, else from the pool.
    void vconst(size_t dst, const Def* lit);
    void push_slot(size_t i) final { line("pushq {}", slot(i)); }
    void pop_slot(size_t i) final { line("popq {}", slot(i)); }
    void spill(Src src, const Def* type, size_t i) final;
    void reload(Reg dst, const Def* type, size_t i) final;
    void load_arg(Reg dst, const Def* type, size_t i) final;
    void load_from(Reg dst, const Def* type, std::string_view src);
    /// The area grows down from `rbp`, so its address is that of its last slot.
    void slot_addr(size_t dst, size_t first, size_t n) final {
        line("leaq {}, {}", slot(first + n - 1), name(dst, 64));
    }
    void jmp(std::string_view label) final { line("jmp {}", label); }
    void branch_cc(size_t cc, std::string_view label) final { line("j{} {}", ccs[cc], label); }
    void branch_if(size_t r, std::string_view label, bool unless) final {
        auto n = name(r, 8);
        line("testb {}, {}", n, n);
        line("{} {}", unless ? "je" : "jne", label);
    }
    void call_insn(std::string_view sym, std::optional<std::array<size_t, Target::Num_Classes>> num_args) final {
        // A variadic callee reads the number of vector registers used from `al`.
        if (num_args) line("movl ${}, %eax", (*num_args)[Target::Vec]);
        line("call {}", sym);
    }
    void prologue(std::ostream& os) final;
    void leave() final;
    /// Code that only knows the ABI may run legacy SSE, which stalls or depends on dirty upper halves.
    void to_abi() final {
        if (widest_vec() > 128) line("vzeroupper");
    }
    /// The move of a whole register or slot of @p w bits; a legacy SSE one would keep the upper bits of a wider
    /// register.
    std::string vmov(u64 w) const { return vx(vex(), w > 64 ? "movups" : w == 64 ? "movsd" : "movss"); }

    Emit& emit_;
    size_t sel_ = 0;
};

template<size_t N>
std::array<const mach::Opcode*, N> Emitter::opcodes(flags_t id, std::string_view form, u64 w) const {
    auto res = mach::Emitter::opcodes<N>(insn::opcodes, insn::catalog, id, form, w);
    for (auto& op : res)
        op = &vex(*op);
    return res;
}

void Emitter::print(const mach::Opcode& op, std::initializer_list<Operand> list) {
    auto kinds = mach::operands(op);
    auto ops   = fe::Vector<Operand>(list);
    // A VEX unary operation such as `vsqrtss` takes the upper lanes from an extra source, which reuses the result's.
    if (ops.size() + 1 == kinds.size()) ops.insert(ops.begin() + mach::operands(op.outs).size(), ops.front());
    auto texts = fe::Vector<std::string>();
    auto i     = ops.begin();
    for (auto [kind, _] : kinds) {
        assert(i != ops.end());
        texts.emplace_back(std::visit(
            [&](const auto& o) -> std::string {
                if constexpr (std::is_same_v<std::decay_t<decltype(o)>, std::string>) {
                    return o;
                } else {
                    if (kind.starts_with("GR")) return std::string(name(o, std::stoull(std::string(kind.substr(2)))));
                    if (kind.starts_with("VK")) return kreg(o);
                    if (kind.starts_with("VR256")) return vreg(o, 256);
                    if (kind.starts_with("VR512")) return vreg(o, 512);
                    return xmm(o);
                }
            },
            *i++));
    }
    assert(i == ops.end());
    line("{}", mach::fill(op, texts));
}

std::string Emitter::imm(const Def* lit, u64 w) const {
    auto l = *Lit::isa<u64>(lit);
    auto s = std::bit_cast<int64_t>(l << (64 - w)) >> (64 - w);
    if (s < INT32_MIN || s > INT32_MAX)
        lit->blame("{} backend: literal `{}` does not fit an immediate", backend(), lit).bail();
    return std::format("${}", s);
}

std::string Emitter::addr(const Def* a) const {
    auto ix           = Axm::isa<mach::index>(a);
    auto [disp, base] = Axm::as<mach::addr>(ix ? ix->decurry()->arg() : a)->args<2>();
    auto d            = std::bit_cast<s64>(u64(nat(disp)));
    if (!fits_i32(d)) disp->blame("{} backend: displacement `{}` does not fit 32 bits", backend(), disp).bail();
    if (auto l = Lit::isa<u64>(base); l && *l != 0)
        base->blame("{} backend: literal base `{}`", backend(), base).bail();
    auto has_base = !Lit::isa(base);
    if (!has_base && !ix) return std::to_string(d);

    auto res = d != 0 ? std::to_string(d) : ""s;
    res += "(";
    if (has_base) res += name(use_reg(base), 64);
    if (ix) {
        auto [index, scale] = ix->args<2>();
        res += std::format(",{},{}", name(use_reg(index), 64), 1 << nat(scale));
    }
    return res + ")";
}

std::string Emitter::pool(u64 lo, u64 hi) {
    return std::format("{}pool{}(%rip)", target().local_prefix(), emit_.pool(lo, hi));
}

std::string Emitter::pool(std::array<u64, 4> qs, u64 bits) {
    if (bits == 128) return pool(qs[0], qs[1]);
    return std::format("{}ypool{}(%rip)", target().local_prefix(), emit_.pool32(qs));
}

std::string Emitter::lane_bits(u64 w, u64 n) {
    auto qs = std::array<u64, 4>{};
    for (u64 i = 0; i != n; ++i)
        qs[i * w / 64] |= (u64(1) << i % w) << (i * w % 64);
    return pool(qs, w * n);
}

std::string Emitter::vpool(const Def* c) {
    return std::format("{}vpool{}(%rip)", target().local_prefix(), emit_.vpool(c));
}

void Emitter::move(Reg dst, Reg src, u64 bits) {
    if (dst.cls == Target::Vec)
        line("{} {}, {}", vx(vex(), "movaps"), vreg(src.num, bits), vreg(dst.num, bits));
    else if (dst.cls == Target::Mask)
        line("kmovq {}, {}", kreg(src.num), kreg(dst.num));
    else
        line("movq {}, {}", name(src.num, 64), name(dst.num, 64));
}

/// Swaps the contents of @p a and @p b; the XMM registers have no `xchg`.
void Emitter::swap(Reg a, Reg b, u64 bits) {
    if (a.cls == Target::Gpr) return line("xchgq {}, {}", name(a.num, 64), name(b.num, 64));
    if (a.cls == Target::Mask) {
        line("kxorq {}, {}, {}", kreg(b.num), kreg(a.num), kreg(a.num));
        line("kxorq {}, {}, {}", kreg(a.num), kreg(b.num), kreg(b.num));
        return line("kxorq {}, {}, {}", kreg(b.num), kreg(a.num), kreg(a.num));
    }
    if (!vex()) {
        line("xorps {}, {}", xmm(a.num), xmm(b.num));
        line("xorps {}, {}", xmm(b.num), xmm(a.num));
        return line("xorps {}, {}", xmm(a.num), xmm(b.num));
    }
    auto [ra, rb] = std::pair(vreg(a.num, bits), vreg(b.num, bits));
    auto xor_     = bits > 256 ? "vpxorq" : "vxorps";
    line("{} {}, {}, {}", xor_, ra, rb, rb);
    line("{} {}, {}, {}", xor_, rb, ra, ra);
    line("{} {}, {}, {}", xor_, ra, rb, rb);
}

void Emitter::vconst(size_t dst, const Def* lit) {
    auto w     = width(lit->type());
    auto words = mach::lit_words(lit);
    auto r     = vreg(dst, w);
    if (std::ranges::all_of(words, [](u64 q) { return q == 0; }))
        return vex() ? line("vxorps {}, {}, {}", xmm(dst), xmm(dst), xmm(dst)) : line("xorps {}, {}", r, r);
    if (w <= 256 && std::ranges::all_of(words, [](u64 q) { return q == ~u64(0); }))
        return vex() ? line("vpcmpeqd {}, {}, {}", r, r, r) : line("pcmpeqd {}, {}", r, r);
    line("{} {}, {}", vmov(w), vpool(lit), r);
}

void Emitter::mov_imm(Reg dst, const Def* lit) {
    auto w = width(lit->type());
    auto l = *Lit::isa<u64>(lit);
    if (dst.cls == Target::Vec && mach::num_lanes(lit->type()) > 1) return vconst(dst.num, lit);
    if (dst.cls == Target::Vec) {
        if (w != 32 && w != 64) lit->blame("{} backend: `math.F` of {} bits is not supported", backend(), w).bail();
        return print(opcode(Annex::Base<fmov>, "rm", w), {dst.num, pool(l, w == 64 ? 0 : l)});
    }
    // `xorl` clobbers the flags, so only use it while none are pending.
    if (l == 0 && flags_clobbered()) return print(opcode(Annex::Base<xor_>, "rr", 32), {dst.num, dst.num, dst.num});
    if (w < 64) return print(opcode(Annex::Base<mov>, "ri", 32), {dst.num, std::format("${}", l)});
    auto s = std::bit_cast<int64_t>(l);
    print(opcode(Annex::Base<mov>, s < INT32_MIN || s > INT32_MAX ? "ri64" : "ri", 64),
          {dst.num, std::format("${}", s)});
}

void Emitter::insn(const Def* res, const Def* f, const Def* x) {
    auto axm = std::get<0>(Axm::get(f));
    auto id  = axm->base();

    // The form of a binary instruction whose second operand @p b is a register or an immediate.
    auto ri     = [](const Def* b) { return Lit::isa(b) ? "ri" : "rr"; };
    auto binary = [&]() {
        auto [a, b] = x->projs<2>();
        auto w      = width(res->type());
        auto dst    = def_reg(res);
        if (Lit::isa(b)) return print(opcode(id, "ri", w), {dst, tied(id, a, dst), imm(b, w)});
        print(opcode(id, "rr", w), {dst, tied(id, a, dst), use_reg(b)});
    };
    auto shift = [&]() {
        auto [a, b] = x->projs<2>();
        auto w      = width(res->type());
        auto dst    = def_reg(res);
        assert(use_reg(a) == dst);
        if (auto l = Lit::isa<u64>(b)) return print(opcode(id, "ri", w), {dst, dst, std::format("${}", *l % w)});
        print(opcode(id, "rr", w), {dst, dst});
    };
    auto divide = [&]() {
        auto [a, b]      = x->projs<2>();
        auto w           = width(a->type());
        auto [ext, div_] = opcodes<2>(id, "rr", w);
        assert(use_reg(a) == encoding(reg::rax));
        auto rdx = encoding(reg::rdx);
        if (id == Annex::Base<div>)
            print(*ext, {rdx, rdx, rdx});
        else
            print(*ext, {});
        print(*div_, {use_reg(b)});
    };
    auto extend = [&]() {
        auto ws = width(x->type());
        auto wd = width(res->type());
        auto rs = use_reg(x);
        auto rd = def_reg(res);
        if (ws < wd) return print(opcode(id, std::format("rr{}", wd), ws), {rd, rs});
        if (rs != rd) move(Reg{rd, Target::Gpr}, Reg{rs, Target::Gpr}, 0);
    };

    auto lit = [](const Def* c) { return std::format("${}", Lit::as(c)); };
    if (id == Annex::Base<vshl> || id == Annex::Base<vshr> || id == Annex::Base<vsar>) {
        auto [a, c] = x->projs<2>();
        auto dst    = def_reg(res);
        print(opcode(id, "ri", res->type()), {dst, tied(id, a, dst), lit(c)});
    } else if (is_ivalu(id) && id != Annex::Base<vinsert>) {
        auto [a, b] = x->projs<2>();
        auto dst    = def_reg(res);
        print(opcode(id, "rr", res->type()), {dst, tied(id, a, dst), use_reg(b)});
    } else if (id == Annex::Base<vinsert>) {
        auto [v, y, i] = x->projs<3>();
        auto dst       = def_reg(res);
        print(opcode(id, "rix", v->type()), {dst, tied(id, v, dst), use_reg(y), lit(i)});
    } else if (id == Annex::Base<vlane0>) {
        print(opcode(id, "rrx", x->type()), {def_reg(res), use_reg(x)});
    } else if (id == Annex::Base<vextract>) {
        auto [v, i] = x->projs<2>();
        print(opcode(id, "rix", v->type()), {def_reg(res), use_reg(v), lit(i)});
    } else if (id == Annex::Base<vmovd>) {
        print(opcode(id, "rrx", res->type()), {def_reg(res), use_reg(x)});
    } else if (id == Annex::Base<ibcast>) {
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(x)});
    } else if (id == Annex::Base<iextract>) {
        auto [v, k] = x->projs<2>();
        print(opcode(id, "rix", v->type()), {def_reg(res), use_reg(v), lit(k)});
    } else if (id == Annex::Base<iinsert>) {
        auto [v, y, k] = x->projs<3>();
        print(opcode(id, "ri", res->type()), {def_reg(res), use_reg(v), use_reg(y), lit(k)});
    } else if (id == Annex::Base<pand> || id == Annex::Base<por> || id == Annex::Base<pxor>
               || id == Annex::Base<pandn>) {
        auto [a, b] = x->projs<2>();
        auto dst    = def_reg(res);
        print(opcode(id, "rr", res->type()), {dst, tied(id, a, dst), use_reg(b)});
    } else if (id == Annex::Base<kand> || id == Annex::Base<kor> || id == Annex::Base<kxor>
               || id == Annex::Base<kandn>) {
        auto [a, b] = x->projs<2>();
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<kmovr>) {
        print(opcode(id, "rr", x->type()), {def_reg(res), use_reg(x)});
    } else if (id == Annex::Base<kmovk>) {
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(x)});
    } else if (id == Annex::Base<pmovsx>) {
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(x)});
    } else if (id == Annex::Base<shufps>) {
        auto [a, b, imm] = x->projs<3>();
        auto dst         = def_reg(res);
        print(opcode(id, "ri", res->type()), {dst, tied(id, a, dst), use_reg(b), std::format("${}", Lit::as(imm))});
    } else if (id == Annex::Base<permpd> || id == Annex::Base<kshr>) {
        auto [v, imm] = x->projs<2>();
        print(opcode(id, "ri", res->type()), {def_reg(res), use_reg(v), std::format("${}", Lit::as(imm))});
    } else if (id == Annex::Base<kunpck>) {
        auto [a, b] = x->projs<2>();
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(b), use_reg(a)});
    } else if (id == Annex::Base<mask>) {
        auto [p, c, ab] = x->projs<3>();
        auto [a, b]     = ab->projs<2>();
        auto dst        = def_reg(res);
        print(opcode(std::get<0>(Axm::get(f->as<App>()->arg()))->base(), "rrk", res->type()),
              {dst, tied(id, c, dst), use_reg(p), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<maskz>) {
        auto [p, ab] = x->projs<2>();
        auto [a, b]  = ab->projs<2>();
        print(opcode(std::get<0>(Axm::get(f->as<App>()->arg()))->base(), "rrkz", res->type()),
              {def_reg(res), use_reg(p), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<blendm>) {
        auto [a, b, p] = x->projs<3>();
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(p), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<pfrombits>) {
        auto dst    = def_reg(res);
        auto [w, n] = *mach::isa_pred(res->type());
        auto bits   = u64(w * n);
        auto q      = w == 64 ? "q" : w == 32 ? "d" : w == 16 ? "w" : "b";
        auto c      = lane_bits(u64(w), u64(n));
        line("{} {}, {}", vx(vex(), "movd"), name(use_reg(x), 32), xmm(dst));
        if (w == 8) {
            // Byte `i` of the predicate tests bit `i % 8` of byte `i / 8` of `x`.
            auto sel = std::array<u64, 4>{0x0000'0000'0000'0000, 0x0101'0101'0101'0101, 0x0202'0202'0202'0202,
                                          0x0303'0303'0303'0303};
            if (bits == 256) line("vpbroadcastd {}, {}", xmm(dst), vreg(dst, bits));
            if (vex())
                line("vpshufb {}, {}, {}", pool(sel, bits), vreg(dst, bits), vreg(dst, bits));
            else
                line("pshufb {}, {}", pool(sel, bits), xmm(dst));
        } else if (vex()) {
            line("vpbroadcast{} {}, {}", q, xmm(dst), vreg(dst, bits));
        } else if (w == 16) {
            line("pshuflw $0, {}, {}", xmm(dst), xmm(dst));
            line("pshufd $0, {}, {}", xmm(dst), xmm(dst));
        } else {
            line("pshufd ${}, {}, {}", w == 64 ? 0x44 : 0, xmm(dst), xmm(dst));
        }
        if (vex()) {
            line("vpand {}, {}, {}", c, vreg(dst, bits), vreg(dst, bits));
            line("vpcmpeq{} {}, {}, {}", q, c, vreg(dst, bits), vreg(dst, bits));
        } else {
            line("pand {}, {}", c, xmm(dst));
            line("pcmpeq{} {}, {}", q, c, xmm(dst));
        }
    } else if (id == Annex::Base<pcmpeq> || id == Annex::Base<pcmpgt>) {
        auto [a, b] = x->projs<2>();
        auto dst    = def_reg(res);
        print(opcode(id, "rr", a->type()), {dst, tied(id, a, dst), use_reg(b)});
    } else if (id == Annex::Base<packss>) {
        auto [a, b] = x->projs<2>();
        auto dst    = def_reg(res);
        print(opcode(id, "rr", res->type()), {dst, tied(id, a, dst), use_reg(b)});
    } else if (id == Annex::Base<vflip> || id == Annex::Base<pnot>) {
        auto& w  = res->world();
        auto t   = res->type();
        auto dst = def_reg(res);
        auto c   = id == Annex::Base<pnot>
                     ? w.pack(width(t) / 64, w.lit_i64(~u64(0)))
                     : w.pack(u64(mach::num_lanes(t)), w.lit(mach::lane(t), u64(1) << (mach::lane_bits(t) - 1)));
        print(opcode(id, "rm", t), {dst, tied(id, x, dst), vpool(c)});
    } else if (id == Annex::Base<iblendv>) {
        auto [a, b, p] = x->projs<3>();
        if (!vex()) f->blame("{} backend: `iblendv` needs AVX", backend()).bail();
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(a), use_reg(b), use_reg(p)});
    } else if (id == Annex::Base<iblendm>) {
        auto [a, b, p] = x->projs<3>();
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(p), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<kicmp> || id == Annex::Base<kicmpu>) {
        auto [a, b, c] = x->projs<3>();
        print(opcode(id, "ri", a->type()), {def_reg(res), use_reg(a), use_reg(b), std::format("${}", Lit::as(c))});
    } else if (id == Annex::Base<movmsk>) {
        print(opcode(id, "rr32", x->type()), {def_reg(res), use_reg(x)});
    } else if (id == Annex::Base<kcmp>) {
        auto [a, b, c] = x->projs<3>();
        print(opcode(id, "ri", a->type()), {def_reg(res), use_reg(a), use_reg(b), std::format("${}", Lit::as(c))});
    } else if (id == Annex::Base<fcmpp>) {
        auto [a, b, c] = x->projs<3>();
        auto dst       = def_reg(res);
        auto imm       = Lit::as(c);
        if (imm > 7 && !vex()) f->blame("{} backend: the `cmpps` predicate {} needs AVX", backend(), imm).bail();
        print(opcode(id, "ri", a->type()), {dst, tied(id, a, dst), use_reg(b), std::format("${}", imm)});
    } else if (id == Annex::Base<blendv>) {
        auto [a, b, p] = x->projs<3>();
        if (!vex()) f->blame("{} backend: `blendv` needs AVX", backend()).bail();
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(a), use_reg(b), use_reg(p)});
    } else if (is_alu(id) && !mach::is_flanes(res->type()))
        binary();
    else if (id == Annex::Base<div> || id == Annex::Base<idiv>)
        divide();
    else if (id == Annex::Base<shl> || id == Annex::Base<shr> || id == Annex::Base<sar>)
        shift();
    else if (id == Annex::Base<movzx> || id == Annex::Base<movsx>)
        extend();
    else if (id == Annex::Base<mov>) {
        if (!Lit::isa(x)) x->blame("{} backend: `x86.mov` of `{}`, which is no literal", backend(), x).bail();
        mov_imm(Reg{def_reg(res), Target::Gpr}, x);
    } else if (id == Annex::Base<zero>) {
        auto w  = width(x->type());
        auto rs = use_reg(x);
        auto rd = def_reg(res);
        if (w <= 32 || rs != rd) print(opcode(id, "rr", w), {rd, rs});
    } else if (id == Annex::Base<lea>) {
        print(opcode(id, "rm", 64), {def_reg(res), addr(x)});
    } else if (id == Annex::Base<inc> || id == Annex::Base<dec>) {
        auto dst = def_reg(res);
        assert(use_reg(x) == dst);
        print(opcode(id, "rr", width(res->type())), {dst, dst});
    } else if (id == Annex::Base<imul3>) {
        auto [a, b] = x->projs<2>();
        auto w      = width(res->type());
        print(opcode(id, "ri", w), {def_reg(res), use_reg(a), imm(b, w)});
    } else if (id == Annex::Base<rsub>) {
        auto [a, b]     = x->projs<2>();
        auto w          = width(res->type());
        auto dst        = def_reg(res);
        auto [neg, add] = opcodes<2>(id, ri(a), w);
        assert(use_reg(b) == dst);
        print(*neg, {dst, dst});
        if (Lit::isa(a))
            print(*add, {dst, dst, imm(a, w)});
        else
            print(*add, {dst, dst, use_reg(a)});
    } else if (id == Annex::Base<add3>) {
        auto [a, b] = x->projs<2>();
        auto w      = width(res->type());
        auto ra     = name(use_reg(a), 64);
        auto src    = Lit::isa(b) ? std::format("{}({})", imm(b, w).substr(1), ra)
                                  : std::format("({},{})", ra, name(use_reg(b), 64));
        print(opcode(id, "rm", w), {def_reg(res), src});
    } else if (id == Annex::Base<trunc>) {
        auto w    = width(res->type());
        auto rs   = use_reg(x);
        auto rd   = def_reg(res);
        auto n    = *Idx::isa_lit(res->type());
        auto full = 1_n << w;
        if (!fe::has_single_bit(n)) {
            auto wx                            = width(x->type());
            auto [ext, zero, mov_, div_, copy] = opcodes<5>(id, "rem", wx);
            auto [rax, rcx, rdx]               = std::tuple(encoding(reg::rax), encoding(reg::rcx), encoding(reg::rdx));
            // Nothing reserves rax, rcx, and rdx for the division, so save them around it.
            auto save = fe::Vector<size_t>();
            for (auto r : {rax, rcx, rdx})
                if (r != rd) save.emplace_back(r);
            for (auto r : save)
                line("pushq {}", name(r, 64));
            print(*ext, {rax, rs});
            print(*zero, {rdx, rdx, rdx});
            print(*mov_, {rcx, std::format("${}", n)});
            print(*div_, {rcx});
            if (rd != rdx) print(*copy, {rd, rdx});
            for (auto r : save | std::views::reverse)
                line("popq {}", name(r, 64));
        } else {
            auto [copy, mask] = opcodes<2>(id, "rr", w);
            if (rs != rd) print(*copy, {rd, rs});
            if (n != full) print(*mask, {rd, rd, std::format("${}", n - 1)});
        }
    } else if (id == Annex::Base<cmp> || id == Annex::Base<test>) {
        auto [a, b] = x->projs<2>();
        auto w      = width(a->type());
        if (Lit::isa(b)) return print(opcode(id, "ri", w), {use_reg(a), imm(b, w)});
        print(opcode(id, "rr", w), {use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<cc>) {
        print(opcode(id, "rr", 8), {def_reg(res), std::string(ccs[axm->sub()])});
    } else if (id == Annex::Base<cmovcc>) {
        auto [_, a, b] = x->projs<3>();
        auto w         = width(res->type());
        auto dst       = def_reg(res);
        assert(use_reg(a) == dst);
        print(opcode(id, "rr", w), {dst, dst, use_reg(b), std::string(ccs[axm->sub()])});
    } else if (is_alu(id)) {
        auto [a, b] = x->projs<2>();
        auto dst    = def_reg(res);
        print(opcode(id, "rr", res->type()), {dst, tied(id, a, dst), use_reg(b)});
    } else if (id == Annex::Base<pshufd>) {
        auto [v, imm] = x->projs<2>();
        print(opcode(id, "ri", res->type()), {def_reg(res), use_reg(v), std::format("${}", Lit::as(imm))});
    } else if (id == Annex::Base<fextract>) {
        auto [v, k] = x->projs<2>();
        print(opcode(id, "ri128", v->type()), {def_reg(res), use_reg(v), std::format("${}", Lit::as(k))});
    } else if (id == Annex::Base<finsert>) {
        auto [v, y, k] = x->projs<3>();
        print(opcode(id, "ri", res->type()), {def_reg(res), use_reg(v), use_reg(y), std::format("${}", Lit::as(k))});
    } else if (id == Annex::Base<fbcast>) {
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(x)});
    } else if (id == Annex::Base<fsqrt> || id == Annex::Base<i2f> || id == Annex::Base<f2i> || id == Annex::Base<f2u>
               || id == Annex::Base<f2f>) {
        unary(id, "rr", use_reg(x), width(x->type()), res);
    } else if (id == Annex::Base<fma>) {
        auto [c, a, b] = x->projs<3>();
        auto dst       = def_reg(res);
        print(opcode(id, "rr", res->type()), {dst, tied(id, c, dst), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<fabs>) {
        auto t   = res->type();
        auto dst = def_reg(res);
        print(opcode(id, "rr", t), {dst, tied(id, x, dst), abs_mask(width(t->proj(Lit::as(t->arity()), 0)))});
    } else if (id == Annex::Base<fmov>) {
        if (!mach::is_lit(x)) x->blame("{} backend: `x86.fmov` of `{}`, which is no literal", backend(), x).bail();
        mov_imm(Reg{def_reg(res), Target::Vec}, x);
    } else if (id == Annex::Base<fcmp>) {
        auto [a, b] = x->projs<2>();
        ucomi(axm->sub(), width(a->type()), "rr", use_reg(b), use_reg(a), def_reg(res));
    } else if (id == Annex::Base<fsel>) {
        auto [c, a, b]           = x->projs<3>();
        auto w                   = width(res->type());
        auto dst                 = def_reg(res);
        auto [test_, jcc, movap] = opcodes<3>(id, "rr", w);
        assert(use_reg(a) == dst);
        auto l = local("fsel");
        print(*test_, {use_reg(c), use_reg(c)});
        print(*jcc, {l, "e"s});
        print(*movap, {dst, use_reg(b)});
        label_here(l);
    } else if (id == Annex::Base<u2f>) {
        auto ws = width(x->type());
        auto wr = width(res->type());
        if (ws == 64) f->blame("{} backend: `x86.u2f` from `i64` is not supported yet", backend()).bail();
        auto [cvt, test_, jcc, add, narrow] = opcodes<5>(id, "rr32", ws);
        auto src                            = use_reg(x);
        auto dst                            = def_reg(res);
        auto l                              = local("u2f");
        // Exact in `f64`, so an `f32` result rounds only once.
        print(*cvt, {dst, src});
        print(*test_, {src, src});
        print(*jcc, {l, "ns"s});
        print(*add, {dst, dst, two32()});
        label_here(l);
        if (wr == 32) print(*narrow, {dst, dst});
    } else {
        f->blame("{} backend: cannot emit `{}`", backend(), axm).bail();
    }
}

void Emitter::ucomi(size_t sub, u64 w, std::string_view form, Operand src, size_t a, size_t dst) {
    auto [cc, unordered] = fccs[sub];
    auto movl = [&](bool b) { print(opcode(Annex::Base<mov>, "ri", 32), {dst, std::format("${}", b ? 1 : 0)}); };
    if (cc.empty()) return movl(sub == Fcmp_T);
    auto [ucomis, setcc] = opcodes<2>(Annex::Base<fcmp>, form, w);
    print(*ucomis, {a, std::move(src)});
    print(*setcc, {dst, std::string(cc)});
    if (!unordered) return;
    auto l = local("fcmp");
    line("jnp {}", l);
    movl(*unordered);
    label_here(l);
}

void Emitter::unary(flags_t id, std::string_view form, Operand src, u64 ws, const Def* res) {
    auto wr  = width(res->type());
    auto dst = def_reg(res);
    if (id == Annex::Base<movsx>)
        return print(opcode(id, std::format("{}{}", form, wide(wr)), ws), {dst, std::move(src)});
    if (id == Annex::Base<fsqrt>) return print(opcode(id, form, res->type()), {dst, std::move(src)});
    if (id == Annex::Base<f2u> && wr == 64)
        res->blame("{} backend: `x86.f2u` to `i64` is not supported yet", backend()).bail();
    if (id != Annex::Base<f2u>) return print(opcode(id, std::format("{}{}", form, wr), ws), {dst, std::move(src)});
    auto [cvt, zext] = opcodes<2>(id, std::format("{}{}", form, wr), ws);
    print(*cvt, {dst, std::move(src)});
    print(*zext, {dst, dst});
}

void Emitter::step(const App* app) {
    if (Axm::isa<mach::sched>(app)) return insn(Target::sched_res(app), Target::sched_insn(app), app->arg());

    if (auto op = Axm::isa<rm>(app)) {
        auto [_, a, p] = app->args<3>();
        auto w         = width(a->type());
        auto dst       = def_reg(app->proj(2, 1));
        auto insn      = op->decurry()->arg()->as<App>()->axm();
        if (insn->base() == Annex::Base<fcmp>) return ucomi(insn->sub(), w, "rm", addr(p), use_reg(a), dst);
        auto id = insn->base();
        if (is_vinsn(id)) return print(opcode(id, "rm", a->type()), {dst, tied(id, a, dst), addr(p)});
        return print(opcode(id, "rm", w), {dst, tied(id, a, dst), addr(p)});
    }

    if (Axm::isa<rm1>(app)) {
        auto [_, p] = app->args<2>();
        auto f      = app->callee()->as<App>()->arg();
        return unary(x86::op(app), "rm", addr(p), width(f->type()->as<Pi>()->dom()), app->proj(2, 1));
    }

    if (auto op = Axm::isa<mr>(app)) {
        auto [_, p, b] = app->args<3>();
        auto w         = width(b->type());
        auto id        = op->decurry()->arg()->as<App>()->axm()->base();
        if (Lit::isa(b)) return print(opcode(id, "mi", w), {addr(p), imm(b, w)});
        return print(opcode(id, "mr", w), {addr(p), use_reg(b)});
    }

    if (Axm::isa<load>(app)) {
        auto [_, p] = app->args<2>();
        auto res    = app->proj(2, 1);
        // A load into a partial register would merge with its stale upper bits.
        return print(opcode(Annex::Base<load>, "rm", width(res->type())), {def_reg(res), addr(p)});
    }

    if (Axm::isa<fload>(app)) {
        auto [_, p] = app->args<2>();
        auto res    = app->proj(2, 1);
        return print(opcode(Annex::Base<fload>, "rm", res->type()), {def_reg(res), addr(p)});
    }

    if (Axm::isa<vload>(app)) {
        auto [_, p] = app->args<2>();
        auto res    = app->proj(2, 1);
        return print(opcode(Annex::Base<vload>, "rm", res->type()), {def_reg(res), addr(p)});
    }

    if (Axm::isa<vstore>(app)) {
        auto [_, p, v] = app->args<3>();
        return print(opcode(Annex::Base<vstore>, "mr", v->type()), {addr(p), use_reg(v)});
    }

    if (Axm::isa<fstore>(app)) {
        auto [_, p, v] = app->args<3>();
        return print(opcode(Annex::Base<fstore>, "mr", v->type()), {addr(p), use_reg(v)});
    }

    if (Axm::isa<kfload>(app)) {
        auto [_, p, k, c] = app->args<4>();
        auto res          = app->proj(2, 1);
        auto dst          = def_reg(res);
        return print(opcode(Annex::Base<kfload>, "rmk", res->type()),
                     {dst, tied(Annex::Base<kfload>, c, dst), use_reg(k), addr(p)});
    }

    if (Axm::isa<kfloadz>(app)) {
        auto [_, p, k] = app->args<3>();
        auto res       = app->proj(2, 1);
        return print(opcode(Annex::Base<kfloadz>, "rmkz", res->type()), {def_reg(res), use_reg(k), addr(p)});
    }

    if (Axm::isa<kfstore>(app)) {
        auto [_, p, k, v] = app->args<4>();
        return print(opcode(Annex::Base<kfstore>, "mrk", v->type()), {addr(p), use_reg(k), use_reg(v)});
    }

    auto [_, p, v] = app->args<3>();
    auto w         = width(v->type());
    if (Lit::isa(v)) return print(opcode(Annex::Base<store>, "mi", w), {addr(p), imm(v, w)});
    print(opcode(Annex::Base<store>, "mr", w), {addr(p), use_reg(v)});
}

// A value of several slots starts at the address of its last one.
void Emitter::spill(Src src, const Def* type, size_t i) {
    auto w = width(type);
    if (src.imm && mach::num_lanes(type) > 1) {
        auto words = mach::lit_words(src.imm);
        for (size_t k = 0; k != words.size(); ++k) {
            line("movl ${}, {}", u32(words[k]), slot(i + words.size() - 1, 8 * k));
            line("movl ${}, {}", u32(words[k] >> 32), slot(i + words.size() - 1, 8 * k + 4));
        }
    } else if (src.imm && src.reg.cls == Target::Vec) {
        auto l = *Lit::isa<u64>(src.imm);
        line("movl ${}, {}", u32(l), slot(i));
        if (w == 64) line("movl ${}, {}", u32(l >> 32), slot(i, 4));
    } else if (src.imm || src.reg.cls == Target::Gpr) {
        auto s = src.imm ? imm(src.imm, 64) : std::string(name(src.reg.num, 64));
        line("movq {}, {}", s, slot(i));
    } else if (src.reg.cls == Target::Mask) {
        line("kmovq {}, {}", kreg(src.reg.num), slot(i));
    } else {
        line("{} {}, {}", vmov(w), vreg(src.reg.num, w), slot(i + mach::num_slots(type) - 1));
    }
}

void Emitter::load_from(Reg dst, const Def* type, std::string_view src) {
    auto w = width(type);
    if (dst.cls == Target::Vec)
        line("{} {}, {}", vmov(w), src, vreg(dst.num, w));
    else if (dst.cls == Target::Mask)
        line("kmovq {}, {}", src, kreg(dst.num));
    else
        line("movq {}, {}", src, name(dst.num, 64));
}

void Emitter::reload(Reg dst, const Def* type, size_t i) { load_from(dst, type, slot(i + mach::num_slots(type) - 1)); }

// Above `rbp` are the caller's `rbp` and the return address, then the arguments in 8-byte slots.
void Emitter::load_arg(Reg dst, const Def* type, size_t i) {
    if (mach::num_slots(type) != 1)
        fun()->blame("{} backend: a vector argument on the stack is not supported", backend()).bail();
    load_from(dst, type, std::format("{}(%rbp)", 16 + 8 * i));
}

void Emitter::leave() {
    if (saved(Target::Gpr).empty()) {
        line("leave");
    } else {
        line("leaq -{}(%rbp), %rsp", 8 * saved(Target::Gpr).size());
        for (auto r : saved(Target::Gpr) | std::views::reverse)
            line("popq {}", name(r, 64));
        line("popq %rbp");
    }
}

void Emitter::prologue(std::ostream& os) {
    auto frame = frame_size() - 8 * saved(Target::Gpr).size();
    std::println(os, "\tpushq %rbp");
    std::println(os, "\tmovq %rsp, %rbp");
    for (auto r : saved(Target::Gpr))
        std::println(os, "\tpushq {}", name(r, 64));
    if (frame != 0) std::println(os, "\tsubq ${}, %rsp", frame);
}

} // namespace

void Emit::emit(std::ostream& os, Lam* fun, bool global) { Emitter(os, *this, fun).emit(global); }

void Emit::finish(std::ostream& os) {
    if (pool_.empty() && pool32_.empty() && vpool_.empty()) return;
    std::println(os, "\t{}", Target::is_elf() ? ".section .rodata" : ".section __TEXT,__const");
    if (!pool_.empty()) {
        auto constants = fe::Vector<std::pair<u64, u64>>(pool_.size());
        for (auto& [c, i] : pool_)
            constants[i] = c;
        std::println(os, "\t.p2align 4");
        for (size_t i = 0; i != constants.size(); ++i) {
            std::println(os, "{}pool{}:", Target::local_prefix(), i);
            std::println(os, "\t.quad 0x{:016x}", constants[i].first);
            std::println(os, "\t.quad 0x{:016x}", constants[i].second);
        }
    }
    if (!pool32_.empty()) {
        auto constants = fe::Vector<std::array<u64, 4>>(pool32_.size());
        for (auto& [c, i] : pool32_)
            constants[i] = c;
        std::println(os, "\t.p2align 5");
        for (size_t i = 0; i != constants.size(); ++i) {
            std::println(os, "{}ypool{}:", Target::local_prefix(), i);
            for (auto q : constants[i])
                std::println(os, "\t.quad 0x{:016x}", q);
        }
    }
    auto constants = DefVec(vpool_.size());
    for (auto [c, i] : vpool_)
        constants[i] = c;
    for (size_t i = 0; i != constants.size(); ++i) {
        auto words = mach::lit_words(constants[i]);
        std::println(os, "\t.p2align {}", std::countr_zero(8 * words.size()));
        std::println(os, "{}vpool{}:", Target::local_prefix(), i);
        for (auto q : words)
            std::println(os, "\t.quad 0x{:016x}", q);
    }
}

} // namespace mim::plug::x86
