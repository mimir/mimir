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
using mach::width;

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

using mach::Operand;

/// Writes one function in AT&T syntax.
class Emitter : public mach::Emitter {
public:
    Emitter(std::ostream& os, Emit& emit, Lam* fun)
        : mach::Emitter(emit.target(), os, emit, fun)
        , emit_(emit) {}

private:
    const Target& target() const { return static_cast<const Target&>(mach::Emitter::target()); }
    bool vex() const { return target().vex(); }
    /// The VEX twin of the SSE opcode @p op if vex().
    const mach::Opcode& twin(const mach::Opcode& op) const final {
        if (vex())
            if (auto twin = vex_twin(insn::catalog, op)) return *twin;
        return op;
    }
    /// The first operand of a two-address instruction @p id that yields @p dst, unless the Target unties it.
    size_t tied(flags_t id, const Def* a, [[maybe_unused]] size_t dst) const {
        auto r = use_reg(a);
        assert(r == dst || target().untied(id));
        return r;
    }
    /// Prints @p op with its outputs and then its inputs @p ops; a register's width is that of its operand kind.
    void print(const mach::Opcode& op, fe::View<Operand> ops) final;
    void print(const mach::Opcode& op, std::initializer_list<Operand> ops) {
        print(op, fe::View<Operand>(ops.begin(), ops.size()));
    }

    /// The slots lie upwards from out() bytes above `rsp`, or from red_zone() bytes below it.
    s64 slot_off(size_t i) const { return s64(out() + 8 * i) - s64(red_zone()); }
    std::string slot(size_t i) const { return rsp(slot_off(i)); }
    static std::string at(s64 off, std::string_view base) {
        return off == 0 ? std::format("({})", base) : std::format("{}({})", off, base);
    }
    static std::string rsp(s64 off) { return at(off, "%rsp"); }
    /// Does the frame realign `rsp` beyond 16 bytes, which keeps the caller's `rsp` in the slot after the others?
    bool realigns() const { return slot_align() > 16; }
    /// The bytes that the prologue subtracts from `rsp` after pushing the callee-saved registers.
    size_t locals() const;
    /// The bytes of the slots, padded so that they end where `rsp` is a multiple of 16.
    size_t padded() const;
    /// The bytes below `rsp` that hold the slots of a leaf, which SysV's red zone of 128 bytes keeps intact.
    size_t red_zone() const;
    /// Keeps @p r in the save_slot() @p i, or with @p restore, takes it back.
    void save(size_t r, size_t i, bool restore = false) {
        auto [reg, mem] = std::pair(std::string(name(r, 64)), slot(save_slot(i)));
        if (restore) return line("movq {}, {}", mem, reg);
        line("movq {}, {}", reg, mem);
    }
    std::string imm(const Def* lit, u64 w) const;
    /// A shift count modulo @p w, since x86 masks it; a vector instruction's immediate as it is.
    Operand imm(const Def* lit, std::string_view kind, u64 w) const final {
        if (w > 64) return std::format("${}", Lit::as(lit));
        if (kind == "u8imm") return std::format("${}", Lit::as(lit) % w);
        return imm(lit, w);
    }
    std::string addr(const Def*) const;
    /// The constant of @p words in the `.rodata` pool as a memory operand.
    std::string pool(fe::View<u64> words) { return std::format("{}(%rip)", emit_.pool(words)); }
    /// The vector literal @p c in the pool.
    std::string pool(const Def* c) { return pool(mach::lit_words(c)); }
    /// The `andps`/`andpd` mask that clears the sign bit of a value @p w bits wide.
    std::string abs_mask(u64 w) {
        return w == 64 ? pool({0x7fff'ffff'ffff'ffff, 0x7fff'ffff'ffff'ffff})
                       : pool({0x7fff'ffff'7fff'ffff, 0x7fff'ffff'7fff'ffff});
    }
    /// The `f64` 2^32, which turns a signed `i32` into an unsigned one.
    std::string two32() { return pool({std::bit_cast<u64>(4294967296.0), 0}); }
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
    /// Copies through @p free, or else through `rax`, which a save slot keeps meanwhile.
    void copy_slots(fe::View<std::pair<size_t, size_t>> copies, std::optional<size_t> free) final {
        auto r = free.value_or(encoding(reg::rax));
        if (!free) save(r, 0);
        for (auto [to, from] : copies) {
            line("movq {}, {}", slot(from), name(r, 64));
            line("movq {}, {}", name(r, 64), slot(to));
        }
        if (!free) save(r, 0, true);
    }
    /// A realigned frame borrows `rax` to load an argument into another class, and a register to reach the incoming
    /// slots of its results.
    size_t saves() const final {
        auto other = std::ranges::any_of(stack_args(), [](const auto& a) { return std::get<0>(a).cls != Target::Gpr; });
        return borrows() || (realigns() && (other || num_res() != 0)) ? 1 : 0;
    }
    /// Stores @p src, a value of @p type, at @p off bytes above @p base, which is @p aligned to a vector's size.
    void put(Src src, const Def* type, s64 off, bool aligned = true, std::string_view base = "%rsp");
    void spill(Src src, const Def* type, size_t i) final { put(src, type, slot_off(i)); }
    void reload(Reg dst, const Def* type, size_t i) final;
    void load_arg(Reg dst, const Def* type, size_t i) final;
    void store_arg(Src src, const Def* type, size_t i) final { put(src, type, s64(8 * i), false); }
    void load_res(Reg dst, const Def* type, size_t i) final { load_from(dst, type, rsp(s64(8 * i)), false); }
    /// The offset of the @p i-th incoming stack argument from the caller's `rsp`, above the pushed registers and the
    /// return address.
    s64 caller_off(size_t i) const { return s64(8 * saved(Target::Gpr).size() + 8 + 8 * i); }
    /// The offset from `rsp` of the @p i-th incoming stack argument.
    s64 in_off(size_t i) const { return s64(locals()) + caller_off(i); }
    /// Loads the caller's `rsp`, which a realigned frame keeps in the slot after the others, into @p r.
    void caller_rsp(size_t r) { line("movq {}, {}", slot(num_slots()), name(r, 64)); }
    /// Runs @p f with the caller's `rsp` in the general-purpose register @p r, which a save slot keeps meanwhile.
    void with_caller_rsp(size_t r, auto f) {
        save(r, 0);
        caller_rsp(r);
        f();
        save(r, 0, true);
    }
    /// Runs @p f with the base and offset of the @p i-th incoming stack argument, which a realigned frame reaches
    /// through @p r.
    void incoming(size_t i, size_t r, auto f) {
        if (!realigns()) return f(std::string_view("%rsp"), in_off(i));
        with_caller_rsp(r, [&] { f(name(r, 64), caller_off(i)); });
    }
    void store_tail_arg(Src src, const Def* type, size_t i) final {
        auto rax = encoding(reg::rax);
        auto r   = !src.imm && src.reg == Reg{rax, Target::Gpr} ? encoding(reg::rcx) : rax;
        incoming(i, r, [&](std::string_view base, s64 off) { put(src, type, off, false, base); });
    }
    /// Copies memory to memory, since nothing tells which register is free there.
    void copy_tail_arg(size_t i) final {
        incoming(i, encoding(reg::rax), [&](std::string_view base, s64 off) {
            line("pushq {}", rsp(s64(8 * i)));
            line("popq {}", at(off, base));
        });
    }
    /// A realigned frame knows the caller's `rsp` only in a slot.
    bool tail_args() const final { return !realigns(); }
    void load_from(Reg dst, const Def* type, std::string_view src, bool aligned = true);
    void slot_addr(size_t dst, size_t first) final { line("leaq {}, {}", slot(first), name(dst, 64)); }
    void arg_addr(size_t dst, size_t i) final;
    void jmp(std::string_view label) final { line("jmp {}", label); }
    void branch_cc(size_t cc, std::string_view label) final { line("j{} {}", ccs[cc], label); }
    void branch_if(size_t r, std::string_view label, bool unless) final {
        auto n = name(r, 8);
        line("testb {}, {}", n, n);
        line("{} {}", unless ? "je" : "jne", label);
    }
    void call_insn(std::string_view sym) final { line("call {}", sym); }
    void prologue(std::ostream& os) final;
    void leave() final;
    /// Code that only knows the ABI may run legacy SSE, which stalls or depends on dirty upper halves.
    /// A wider value that it receives in a register lives in those upper halves.
    void to_abi(u64 passed) final {
        if (widest_vec() > 128 && passed <= 128) line("vzeroupper");
    }
    /// The move of a whole register or slot of @p w bits; a legacy SSE one would keep the upper bits of a wider
    /// register.
    std::string vmov(u64 w, bool aligned = false) const {
        return vx(vex(), w > 64 ? (aligned ? "movaps" : "movups") : w == 64 ? "movsd" : "movss");
    }

    Emit& emit_;
    size_t sel_ = 0;
};

void Emitter::print(const mach::Opcode& op, fe::View<Operand> list) {
    auto kinds = mach::operands(op);
    auto ops   = fe::Vector<Operand>(list.begin(), list.end());
    // A VEX unary operation such as `vsqrtss` takes the upper lanes from an extra source, which reuses the result's.
    if (ops.size() + 1 == kinds.size()) ops.insert(ops.begin() + mach::operands(op.outs).size(), ops.front());
    auto texts = fe::Vector<std::string>();
    auto i     = ops.begin();
    for (auto [kind, _] : kinds) {
        assert(i != ops.end());
        texts.emplace_back(std::visit(
            [&](const auto& o) -> std::string {
                using T = std::decay_t<decltype(o)>;
                if constexpr (std::is_same_v<T, std::string>) {
                    return o;
                } else if constexpr (std::is_same_v<T, mach::Imm>) {
                    return kind == "ccode" ? std::string(ccs[o.val]) : std::format("${}", o.val);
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
    line("{} {}, {}", vmov(w), pool(lit), r);
}

void Emitter::mov_imm(Reg dst, const Def* lit) {
    if (dst.cls == Target::Vec && mach::num_lanes(lit->type()) > 1) return vconst(dst.num, lit);
    auto w = width(lit->type());
    auto l = *Lit::isa<u64>(lit);
    if (dst.cls == Target::Vec) {
        if (w != 32 && w != 64) lit->blame("{} backend: `math.F` of {} bits is not supported", backend(), w).bail();
        if (l == 0) return vconst(dst.num, lit);
        return print(opcode(Annex::Base<fmov>, "rm", w), {dst.num, pool({l, w == 64 ? 0 : l})});
    }
    // `xorl` clobbers the flags, so only use it while none are pending.
    if (l == 0 && flags_clobbered()) return print(opcode(Annex::Base<xor_>, "rr", 32), {dst.num, dst.num, dst.num});
    // A 32-bit `mov` zero-extends, which is shorter than a 64-bit one.
    if (w < 64 || l <= UINT32_MAX) return print(opcode(Annex::Base<mov>, "ri", 32), {dst.num, std::format("${}", l)});
    auto s = std::bit_cast<int64_t>(l);
    print(opcode(Annex::Base<mov>, s < INT32_MIN || s > INT32_MAX ? "ri64" : "ri", 64),
          {dst.num, std::format("${}", s)});
}

void Emitter::insn(const Def* res, const Def* f, const Def* x) {
    auto axm = std::get<0>(Axm::get(f));
    auto id  = axm->base();

    // The form of a binary instruction whose second operand @p b is a register or an immediate.
    auto ri     = [](const Def* b) { return Lit::isa(b) ? "ri" : "rr"; };
    auto divide = [&]() {
        auto [a, b]      = x->projs<2>();
        auto w           = width(a->type());
        auto [ext, div_] = opcodes<2>(id, "rr", w);
        auto rax         = encoding(reg::rax);
        auto rdx         = encoding(reg::rdx);
        assert(use_reg(a) == rax);
        // Like LLVM, divide operands that both fit 32 bits by the much faster `divl`; then `rdx` is zero already.
        auto done = std::string();
        if (w == 64) {
            auto [mov_, or_, shr_, jcc, div32, jmp_] = opcodes<6>(Annex::Base<div>, "rr32", w);
            auto slow                                = local("div");
            done                                     = local("div");
            print(*mov_, {rdx, rax});
            print(*or_, {rdx, rdx, use_reg(b)});
            print(*shr_, {rdx, rdx, "$32"s});
            print(*jcc, {slow, "ne"s});
            print(*div32, {use_reg(b)});
            print(*jmp_, {done});
            label_here(slow);
        }
        if (id == Annex::Base<div>)
            print(*ext, {rdx, rdx, rdx});
        else
            print(*ext, {});
        print(*div_, {use_reg(b)});
        if (!done.empty()) label_here(done);
    };
    auto extend = [&]() {
        auto ws = width(x->type());
        auto wd = width(res->type());
        auto rs = use_reg(x);
        auto rd = def_reg(res);
        if (ws < wd) return print(opcode(id, std::format("rr{}", wd), ws), {rd, rs});
        if (rs != rd) move(Reg{rd, Target::Gpr}, Reg{rs, Target::Gpr}, 0);
    };

    if (id == Annex::Base<kunpck>) {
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
    } else if (id == Annex::Base<blendm> || id == Annex::Base<iblendm>) {
        auto [a, b, p] = x->projs<3>();
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(p), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<pfrombits>) {
        auto dst    = def_reg(res);
        auto [w, n] = *mach::isa_pred(res->type());
        auto bits   = u64(w * n);
        auto q      = w == 64 ? "q" : w == 32 ? "d" : w == 16 ? "w" : "b";
        auto c      = pool(mach::lane_bit_words(u64(w), u64(n)));
        line("{} {}, {}", vx(vex(), "movd"), name(use_reg(x), 32), xmm(dst));
        if (w == 8) {
            // Byte `i` of the predicate tests bit `i % 8` of byte `i / 8` of `x`.
            auto sel = std::array<u64, 4>{0x0000'0000'0000'0000, 0x0101'0101'0101'0101, 0x0202'0202'0202'0202,
                                          0x0303'0303'0303'0303};
            if (bits == 256) line("vpbroadcastd {}, {}", xmm(dst), vreg(dst, bits));
            if (vex())
                line("vpshufb {}, {}, {}", pool(fe::View<u64>(sel.data(), bits / 64)), vreg(dst, bits),
                     vreg(dst, bits));
            else
                line("pshufb {}, {}", pool(fe::View<u64>(sel.data(), bits / 64)), xmm(dst));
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
    } else if (id == Annex::Base<vflip> || id == Annex::Base<pnot>) {
        auto& w  = res->world();
        auto t   = res->type();
        auto dst = def_reg(res);
        auto c   = id == Annex::Base<pnot>
                     ? w.pack(width(t) / 64, w.lit_i64(~u64(0)))
                     : w.pack(u64(mach::num_lanes(t)), w.lit(mach::lane(t), u64(1) << (mach::lane_bits(t) - 1)));
        print(opcode(id, "rm", t), {dst, tied(id, x, dst), pool(c)});
    } else if (id == Annex::Base<iblendv> || id == Annex::Base<blendv>) {
        auto [a, b, p] = x->projs<3>();
        if (!vex())
            f->blame("{} backend: `{}` needs AVX", backend(), id == Annex::Base<blendv> ? "blendv" : "iblendv").bail();
        print(opcode(id, "rr", res->type()), {def_reg(res), use_reg(a), use_reg(b), use_reg(p)});
    } else if (id == Annex::Base<fcmpp>) {
        auto [a, b, c] = x->projs<3>();
        auto dst       = def_reg(res);
        auto imm       = Lit::as(c);
        if (imm > 7 && !vex()) f->blame("{} backend: the `cmpps` predicate {} needs AVX", backend(), imm).bail();
        print(opcode(id, "ri", a->type()), {dst, tied(id, a, dst), use_reg(b), std::format("${}", imm)});
    } else if (id == Annex::Base<mov>) {
        if (!Lit::isa(x)) x->blame("{} backend: `x86.mov` of `{}`, which is no literal", backend(), x).bail();
        mov_imm(Reg{def_reg(res), Target::Gpr}, x);
    } else if (id == Annex::Base<zero>) {
        auto w  = width(x->type());
        auto rs = use_reg(x);
        auto rd = def_reg(res);
        if (w <= 32 || rs != rd) print(opcode(id, "rr", w), {rd, rs});
    } else if (id == Annex::Base<lea>) {
        print(opcode(id, "rm", 64), {def_reg(res), addr(x)});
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
        auto w            = width(res->type());
        auto rs           = use_reg(x);
        auto rd           = def_reg(res);
        auto n            = *Idx::isa_lit(res->type());
        auto full         = 1_n << w;
        auto [copy, mask] = opcodes<2>(id, "rr", w);
        if (rs != rd) print(*copy, {rd, rs});
        if (fe::has_single_bit(n) && n != full) print(*mask, {rd, rd, std::format("${}", n - 1)});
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
    } else if (id == Annex::Base<div> || id == Annex::Base<idiv>) {
        divide();
    } else if (id == Annex::Base<movzx> || id == Annex::Base<movsx>) {
        extend();
    } else if (id == Annex::Base<f2u>) {
        unary(id, "rr", use_reg(x), width(x->type()), res);
    } else if (!print_insn(res, f, x)) {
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
        if (mach::is_vinsn(insn::opcodes, id))
            return print(opcode(id, "rm", a->type()), {dst, tied(id, a, dst), addr(p)});
        return print(opcode(id, "rm", w), {dst, tied(id, a, dst), addr(p)});
    }

    if (Axm::isa<rrm>(app)) {
        auto [_, c, a, p] = app->args<4>();
        auto dst          = def_reg(app->proj(2, 1));
        auto id           = x86::op(app);
        return print(opcode(id, "rm", c->type()), {dst, tied(id, c, dst), use_reg(a), addr(p)});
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

void Emitter::put(Src src, const Def* type, s64 off, bool aligned, std::string_view base) {
    auto w     = width(type);
    auto words = [&](fe::View<u64> ws, bool half = false) {
        for (size_t k = 0; k != ws.size(); ++k) {
            line("movl ${}, {}", u32(ws[k]), at(off + s64(8 * k), base));
            if (!half) line("movl ${}, {}", u32(ws[k] >> 32), at(off + s64(8 * k + 4), base));
        }
    };
    if (src.imm && mach::num_lanes(type) > 1) {
        words(mach::lit_words(src.imm));
    } else if (src.imm) {
        auto l = *Lit::isa<u64>(src.imm);
        if (src.reg.cls == Target::Gpr && fits_i32(std::bit_cast<s64>(l)))
            line("movq ${}, {}", std::bit_cast<s64>(l), at(off, base));
        else
            words({l}, src.reg.cls == Target::Vec && w != 64);
    } else if (src.reg.cls == Target::Gpr) {
        line("movq {}, {}", name(src.reg.num, 64), at(off, base));
    } else if (src.reg.cls == Target::Mask) {
        line("kmovq {}, {}", kreg(src.reg.num), at(off, base));
    } else {
        line("{} {}, {}", vmov(w, aligned && std::has_single_bit(w)), vreg(src.reg.num, w), at(off, base));
    }
}

void Emitter::load_from(Reg dst, const Def* type, std::string_view src, bool aligned) {
    auto w = width(type);
    if (dst.cls == Target::Vec)
        line("{} {}, {}", vmov(w, aligned && std::has_single_bit(w)), src, vreg(dst.num, w));
    else if (dst.cls == Target::Mask)
        line("kmovq {}, {}", src, kreg(dst.num));
    else
        line("movq {}, {}", src, name(dst.num, 64));
}

void Emitter::reload(Reg dst, const Def* type, size_t i) { load_from(dst, type, slot(i)); }

void Emitter::arg_addr(size_t dst, size_t i) {
    if (!realigns()) return line("leaq {}, {}", rsp(in_off(i)), name(dst, 64));
    caller_rsp(dst);
    line("leaq {}, {}", at(caller_off(i), name(dst, 64)), name(dst, 64));
}

void Emitter::load_arg(Reg dst, const Def* type, size_t i) {
    auto load = [&](std::string_view base, s64 off) { load_from(dst, type, at(off, base), false); };
    if (!realigns() || dst.cls != Target::Gpr) return incoming(i, encoding(reg::rax), load);
    caller_rsp(dst.num);
    load(name(dst.num, 64), caller_off(i));
}

// The return address and the pushed registers count towards the 16-byte alignment of `rsp` at a call.
size_t Emitter::padded() const {
    auto pushed = 8 * saved(Target::Gpr).size() + 8;
    return size_t(fe::pad(out() + 8 * num_slots() + pushed, 16)) - pushed;
}

size_t Emitter::locals() const {
    if (realigns()) return size_t(fe::pad(out() + 8 * num_slots() + 8, slot_align()));
    auto n = padded();
    return calls() || out() != 0 || n > 128 ? n : 0;
}

size_t Emitter::red_zone() const { return calls() || realigns() || num_slots() == 0 || locals() != 0 ? 0 : padded(); }

void Emitter::leave() {
    if (realigns())
        line("movq {}, %rsp", slot(num_slots()));
    else if (auto n = locals())
        line("addq ${}, %rsp", n);
    for (auto r : saved(Target::Gpr) | std::views::reverse)
        line("popq {}", name(r, 64));
}

void Emitter::prologue(std::ostream& os) {
    for (auto r : saved(Target::Gpr))
        std::println(os, "\tpushq {}", name(r, 64));
    if (realigns()) {
        // `rax` carries the caller's `rsp` past the realignment and is restored, since it may hold an argument.
        std::println(os, "\tpushq %rax");
        std::println(os, "\tleaq 8(%rsp), %rax");
        std::println(os, "\tandq $-{}, %rsp", slot_align());
        std::println(os, "\tsubq ${}, %rsp", locals());
        std::println(os, "\tmovq %rax, {}", slot(num_slots()));
        std::println(os, "\tmovq -8(%rax), %rax");
    } else if (auto n = locals()) {
        std::println(os, "\tsubq ${}, %rsp", n);
    }
}

} // namespace

void Emit::emit(std::ostream& os, Lam* fun, bool global) { Emitter(os, *this, fun).emit(global); }

} // namespace mim::plug::x86
