#include "mim/plug/x86_isel/gen.h"

#include <mim/plug/mach/mach.h>
#include <mim/plug/mach/target.h>
#include <mim/plug/math/math.h>
#include <mim/plug/x86/autogen.h>
#include <mim/plug/x86/x86.h>

#include "mim/plug/x86_isel/catalog.h"
#include "mim/plug/x86_isel/x86_isel.h"

namespace mim::plug::x86_isel {

using mach::rules::Want;

Gen::Gen(World& world, flags_t annex)
    : mach::Gen(world,
                annex,
                "x86",
                x86::Plugin_Id,
                "x86_isel",
                Plugin_Id,
                {
                    .addr     = Annex::base<addr>(),
                    .reg_imm  = Annex::base<reg_imm>(),
                    .reg_sh   = Annex::base<reg_sh>(),
                    .log2     = Annex::base<log2>(),
                    .scaled   = Annex::base<scaled>(),
                    .zx       = Annex::base<zx>(),
                    .imm      = Annex::base<imm>(),
                    .lit      = Annex::base<mach::lit>(),
                    .commutes = Annex::base<commutes>(),
                    .formats  = Annex::base<formats>(),
                    .sizes    = Annex::base<sizes>(),
                    .facts    = Annex::base<x86_isel::facts>(),
                }) {}

namespace {

/// The width of the register that holds a value of @p type, as `x86.emit` picks the opcode.
u64 width(const Def* type) {
    if (mach::is_mask_pred(type)) return mach::reg_width_bits(mach::vec_width(type));
    if (mach::isa_pred(type) || math::isa_f(mach::lane(type)) || mach::is_ilanes(type)) return mach::vec_width(type);
    return x86::reg_width(Idx::isa_lit(type).value_or(1_n << 64));
}

u64 wide(u64 w) { return std::max<u64>(w, 32); }

} // namespace

/// The cost of the opcodes that `x86.emit` prints for @p insn, which isel sees before it knows immediates.
u32 Gen::cost(const App* insn, size_t arch) const {
    auto base = insn->axm()->base();
    // The format of the lanes of @p type if @p id takes its opcodes from `vopcodes`.
    auto fmt = [](flags_t id, const Def* type) { return x86::is_vinsn(id) ? mach::lane_format(type) : mach::Format{}; };
    auto names = [&](flags_t b, std::string_view form, u64 w, mach::Format f = {}) {
        return opcodes_or_bail(insn, b, form, w, f);
    };
    auto of
        = [&](std::string_view form, u64 w, mach::Format f = {}) { return opcode_cost(names(base, form, w, f), arch); };
    // A marked operand becomes an immediate where isel finds a literal that fits, one under `log2` always.
    auto either = [&](flags_t id, std::string_view reg, std::string_view imm, u64 w, const Def* b) {
        auto f = fmt(id, b->type());
        if (Lit::isa(b) || Axm::isa<log2>(b)) return opcode_cost(names(id, imm, w, f), arch);
        auto res = opcode_cost(names(id, reg, w, f), arch);
        if (auto i = opcodes(id, imm, w, f); !i.empty() && (Axm::isa<reg_imm>(b) || Axm::isa<reg_sh>(b)))
            res = std::min(res, opcode_cost(i, arch));
        return res;
    };
    auto res_type = [&] {
        return insn->type()->num_projs() == 2 && Axm::isa<mem::M>(insn->type()->proj(2, 0)) ? insn->type()->proj(2, 1)
                                                                                            : insn->type();
    };
    auto res_w = [&] { return width(res_type()); };

    if (Axm::isa<mach::Addr>(insn->type()) || base == Annex::Base<mach::index> || base == Annex::Base<mach::slot>)
        return 0;
    if (base == Annex::Base<x86::rm>) {
        auto [_, a, p] = insn->args<3>();
        auto id        = x86::op(insn);
        return opcode_cost(names(id, "rm", width(a->type()), fmt(id, a->type())), arch);
    }
    if (base == Annex::Base<x86::mr>) {
        auto b = insn->arg(3, 2);
        return either(x86::op(insn), "mr", "mi", width(b->type()), b);
    }
    if (base == Annex::Base<x86::rm1>) {
        auto id = x86::op(insn);
        auto ws = width(insn->callee()->as<App>()->arg()->type()->as<Pi>()->dom());
        auto wd = res_w();
        if (id == Annex::Base<x86::fsqrt>) return opcode_cost(names(id, "rm", wd, fmt(id, res_type())), arch);
        return opcode_cost(names(id, std::format("rm{}", id == Annex::Base<x86::movsx> ? wide(wd) : wd), ws), arch);
    }
    if (base == Annex::Base<x86::trunc>) {
        auto w = width(insn->type());
        auto n = *Idx::isa_lit(insn->type());
        if (!fe::has_single_bit(n)) return of("rem", width(insn->arg()->type()));
        // The copy is isel's to count; the mask is the opcode after it.
        auto seq = names(base, "rr", w);
        return n == 1_n << w ? 0 : opcode_cost(seq.substr(seq.find('+') + 1), arch);
    }
    if (base == Annex::Base<x86::movzx> || base == Annex::Base<x86::movsx> || base == Annex::Base<x86::i2f>
        || base == Annex::Base<x86::u2f> || base == Annex::Base<x86::f2i> || base == Annex::Base<x86::f2u>
        || base == Annex::Base<x86::f2f>) {
        auto ws = width(insn->arg()->type());
        auto wd = res_w();
        if (ws >= wd && (base == Annex::Base<x86::movzx> || base == Annex::Base<x86::movsx>))
            return copy_cost(mach::Target::Gpr, 0, arch);
        return of(std::format("rr{}", wd), ws);
    }
    if (base == Annex::Base<x86::load> || base == Annex::Base<x86::fload>)
        return of("rm", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::store> || base == Annex::Base<x86::fstore>) {
        auto v = insn->arg(3, 2);
        return either(base, "mr", "mi", width(v->type()), v);
    }
    if (base == Annex::Base<x86::lea>) return of("rm", 64);
    if (base == Annex::Base<x86::add3> || base == Annex::Base<x86::fmov>) return of("rm", res_w());
    if (base == Annex::Base<x86::mov>) return of("ri", res_w());
    if (base == Annex::Base<x86::imul3>) return of("ri", res_w());
    if (base == Annex::Base<x86::zero> || base == Annex::Base<x86::inc> || base == Annex::Base<x86::dec>)
        return of("rr", width(insn->arg()->type()));
    if (base == Annex::Base<x86::fsqrt> || base == Annex::Base<x86::fabs>)
        return of("rr", width(insn->arg()->type()), fmt(base, insn->arg()->type()));
    if (base == Annex::Base<x86::cc>) return of("rr", 8);
    if (base == Annex::Base<x86::pshufd> || base == Annex::Base<x86::finsert>)
        return of("ri", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::fextract>) {
        auto v = insn->arg(2, 0);
        return of("ri128", width(v->type()), fmt(base, v->type()));
    }
    if (base == Annex::Base<x86::vflip> || base == Annex::Base<x86::pnot>)
        return of("rm", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::iblendv> || base == Annex::Base<x86::iblendm> || base == Annex::Base<x86::packss>)
        return of("rr", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::fbcast> || base == Annex::Base<x86::pand> || base == Annex::Base<x86::por>
        || base == Annex::Base<x86::pxor> || base == Annex::Base<x86::pandn> || base == Annex::Base<x86::blendv>
        || base == Annex::Base<x86::kand> || base == Annex::Base<x86::kor> || base == Annex::Base<x86::kxor>
        || base == Annex::Base<x86::kandn> || base == Annex::Base<x86::kmovk>)
        return of("rr", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::shufps> || base == Annex::Base<x86::permpd> || base == Annex::Base<x86::kshr>)
        return of("ri", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::pmovsx> || base == Annex::Base<x86::kunpck>)
        return of("rr", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::pfrombits>) return of("rr32", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::blendm>) return of("rr", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::mask> || base == Annex::Base<x86::maskz>) {
        auto id = x86::op(insn);
        return opcode_cost(names(id, base == Annex::Base<x86::mask> ? "rrk" : "rrkz", res_w(), fmt(id, res_type())),
                           arch);
    }
    if (base == Annex::Base<x86::kfload>) return of("rmk", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::kfloadz>) return of("rmkz", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::kfstore>) {
        auto v = insn->arg(4, 3);
        return of("mrk", width(v->type()), fmt(base, v->type()));
    }
    if (base == Annex::Base<x86::kmovr>) return of("rr", width(insn->arg()->type()));
    if (base == Annex::Base<x86::movmsk>) {
        auto p = insn->arg();
        return of("rr32", width(p->type()), fmt(base, p->type()));
    }
    if (base == Annex::Base<x86::fcmpp> || base == Annex::Base<x86::kcmp> || base == Annex::Base<x86::kicmp>
        || base == Annex::Base<x86::kicmpu>) {
        auto v = insn->arg(3, 0);
        return of("ri", width(v->type()), fmt(base, v->type()));
    }
    if (base == Annex::Base<x86::vload>) return of("rm", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::vstore>) {
        auto v = insn->arg(3, 2);
        return of("mr", width(v->type()), fmt(base, v->type()));
    }
    if (base == Annex::Base<x86::vshl> || base == Annex::Base<x86::vshr> || base == Annex::Base<x86::vsar>)
        return of("ri", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::vmovd>) return of("rrx", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::vlane0>) return of("rrx", width(insn->arg()->type()), fmt(base, insn->arg()->type()));
    if (base == Annex::Base<x86::vinsert> || base == Annex::Base<x86::iextract> || base == Annex::Base<x86::vextract>) {
        auto v = insn->arg(insn->num_args(), 0);
        return of("rix", width(v->type()), fmt(base, v->type()));
    }
    if (base == Annex::Base<x86::iinsert>) return of("ri", res_w(), fmt(base, res_type()));
    if (x86::is_ivalu(base) || base == Annex::Base<x86::ibcast>) return of("rr", res_w(), fmt(base, res_type()));
    if (base == Annex::Base<x86::cmovcc> || base == Annex::Base<x86::fsel>) return of("rr", res_w());
    // Comparisons and divisions are as wide as their operands.
    auto [a, b] = insn->args<2>();
    if (base == Annex::Base<x86::pcmpeq> || base == Annex::Base<x86::pcmpgt>)
        return of("rr", width(a->type()), fmt(base, a->type()));
    return either(base, "rr", "ri", width(a->type()), b);
}

/// `x86.rm f (m, a, addr)` overwrites `a` if `f` overwrites its first operand, and `x86.kfload` its pass-through.
std::optional<size_t> Gen::tied(const App* insn) const {
    if (Axm::isa<x86::kfload>(insn)) return 3;
    if (!Axm::isa<x86::rm>(insn)) return mach::Gen::tied(insn);
    auto f = facts(x86::op(insn));
    return f && f->tied == 0 ? std::optional<size_t>(1) : std::nullopt;
}

flags_t Gen::tie(const App* insn) const { return Axm::isa<x86::rm>(insn) ? x86::op(insn) : mach::Gen::tie(insn); }

mach::Gen::Catalog Gen::catalog() const { return {catalog::archs, catalog::opcodes, catalog::costs, {}}; }

bool Gen::is_reg(u8 reg, std::string_view llvm) const {
    // clang-format off
    static constexpr std::array<std::array<std::string_view, 4>, 16> names = {{
        {"AL",   "AX",   "EAX",  "RAX"}, {"CL",   "CX",   "ECX",  "RCX"}, {"DL",   "DX",   "EDX",  "RDX"}, {"BL",   "BX",   "EBX",  "RBX"},
        {"SPL",  "SP",   "ESP",  "RSP"}, {"BPL",  "BP",   "EBP",  "RBP"}, {"SIL",  "SI",   "ESI",  "RSI"}, {"DIL",  "DI",   "EDI",  "RDI"},
        {"R8B",  "R8W",  "R8D",  "R8"},  {"R9B",  "R9W",  "R9D",  "R9"},  {"R10B", "R10W", "R10D", "R10"}, {"R11B", "R11W", "R11D", "R11"},
        {"R12B", "R12W", "R12D", "R12"}, {"R13B", "R13W", "R13D", "R13"}, {"R14B", "R14W", "R14D", "R14"}, {"R15B", "R15W", "R15D", "R15"},
    }};
    // clang-format on
    return reg < names.size() && std::ranges::contains(names[reg], llvm);
}

const mach::Opcode* Gen::twin(const mach::Opcode& op) const {
    if (!op.predicates.contains("SSE")) return nullptr;
    return mach::lookup(catalog::opcodes, std::format("V{}", op.name));
}

} // namespace mim::plug::x86_isel
