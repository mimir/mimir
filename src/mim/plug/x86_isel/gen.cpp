#include "mim/plug/x86_isel/gen.h"

#include <mim/plug/mach/mach.h>
#include <mim/plug/mach/target.h>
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

u64 wide(u64 w) { return std::max<u64>(w, 32); }

} // namespace

/// The cost of the memory forms and masks of another instruction, of a gather or scatter by its index, and of an
/// extension that is a copy.
std::optional<u32> Gen::cost(const App* insn, size_t arch, const DefSet& imms) const {
    auto base = insn->axm()->base();
    auto of   = [&](flags_t id, std::string_view form, u64 w, mach::Format f = {}) {
        return opcode_cost(opcodes_or_bail(insn, id, form, w, f), arch);
    };
    auto res_t = value(insn->type());
    auto res_w = width(res_t);

    if (x86::is_rm_form(insn)) {
        auto a  = insn->arg(insn->num_args(), 1);
        auto id = x86::op(insn);
        return of(id, "rm", width(a->type()), format(id, a->type()));
    }
    if (base == Annex::Base<x86::mr>) {
        auto b  = insn->arg(3, 2);
        auto id = x86::op(insn);
        return either(insn, id, "mr", b->type(), b, arch, imms);
    }
    if (base == Annex::Base<x86::rm1>) {
        auto id = x86::op(insn);
        auto ws = width(insn->callee()->as<App>()->arg()->type()->as<Pi>()->dom());
        if (id == Annex::Base<x86::fsqrt>) return of(id, "rm", res_w, format(id, res_t));
        return of(id, std::format("rm{}", id == Annex::Base<x86::movsx> ? wide(res_w) : res_w), ws);
    }
    if (base == Annex::Base<x86::movzx> || base == Annex::Base<x86::movsx>)
        if (width(insn->arg()->type()) >= res_w) return copy_cost(mach::Target::Gpr, 0, arch);
    if (base == Annex::Base<x86::mask> || base == Annex::Base<x86::maskz>) {
        auto id = x86::op(insn);
        return of(id, base == Annex::Base<x86::mask> ? "rrk" : "rrkz", res_w, format(id, res_t));
    }
    if (base == Annex::Base<x86::fmov> && res_w > 64)
        return of(Annex::Base<x86::fload>, "rm", res_w, format(Annex::Base<x86::fload>, res_t));
    if (base == Annex::Base<x86::vgather> || base == Annex::Base<x86::kgather> || base == Annex::Base<x86::kscatter>) {
        auto t    = insn->arg(5, 4)->type();
        auto form = base == Annex::Base<x86::kscatter> ? "mr" : "rm";
        return of(base, std::format("{}{}", form, mach::lane_bits(insn->arg(5, 2)->type())), width(t), format(base, t));
    }
    return {};
}

std::optional<size_t> Gen::tied(const App* insn) const {
    if (!x86::is_rm_form(insn)) return mach::Gen::tied(insn);
    auto f = facts(x86::op(insn));
    return x86::mem_tied(insn, f && f->tied >= 0 ? std::optional<size_t>(f->tied) : std::nullopt);
}

flags_t Gen::tie(const App* insn) const { return x86::is_rm_form(insn) ? x86::op(insn) : mach::Gen::tie(insn); }

/// A memory form of one opcode takes a literal last operand from the pool, as `emit`'s `lit_mem`; so does `fcmp`'s,
/// whose `ucomiss` `emit` prints itself.
bool Gen::reads_pool(flags_t base, std::string_view names) const {
    return !names.contains('+') || base == Annex::Base<x86::fcmp>;
}

mach::Gen::Catalog Gen::catalog() const {
    return {catalog::archs, catalog::opcodes, catalog::costs, {}, catalog::reg_names, catalog::kinds};
}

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

const mach::Opcode* Gen::twin(const mach::Opcode& op) const { return x86::vex_twin(catalog::opcodes, op); }

} // namespace mim::plug::x86_isel
