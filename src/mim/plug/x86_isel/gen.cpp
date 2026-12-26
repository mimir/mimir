#include "mim/plug/x86_isel/gen.h"

#include <mim/plug/mach/mach.h>
#include <mim/plug/mach/target.h>
#include <mim/plug/x86/autogen.h>
#include <mim/plug/x86/x86.h>

#include "mim/plug/x86_isel/catalog.h"
#include "mim/plug/x86_isel/x86_isel.h"

namespace mim::plug::x86_isel {

Gen::Gen(World& world, flags_t annex)
    : mach_isel::Gen(world, annex, x86::Plugin_Id) {}

/// The cost of the memory forms and masks of another instruction, of a gather or scatter by its index, and of an
/// extension that is a copy.
std::optional<u32> Gen::cost(const App* insn, size_t arch, const DefSet& imms) const {
    auto base = insn->axm()->base();
    auto of = [&](flags_t id, std::string_view form, const Def* type) { return form_cost(insn, id, form, type, arch); };
    auto res_t = value(insn->type());
    auto res_w = width(res_t);

    if (x86::is_rm_form(insn)) return of(x86::op(insn), "rm", insn->arg(insn->num_args(), 1)->type());
    if (base == Annex::Base<x86::mr>) {
        auto b = insn->arg(3, 2);
        return either(insn, x86::op(insn), "mr", b->type(), b, arch, imms);
    }
    if (base == Annex::Base<x86::rm1>) {
        auto id = x86::op(insn);
        if (id == Annex::Base<x86::fsqrt>) return of(id, "rm", res_t);
        return of(id, x86::rm1_form(id, res_w), insn->decurry()->arg()->type()->as<Pi>()->dom());
    }
    if (base == Annex::Base<x86::movzx> || base == Annex::Base<x86::movsx>)
        if (width(insn->arg()->type()) >= res_w) return copy_cost(mach::Target::Gpr, 0, arch);
    if (base == Annex::Base<x86::mask>) return of(x86::op(insn), "rrk", res_t);
    if (base == Annex::Base<x86::maskz>) return of(x86::op(insn), "rrkz", res_t);
    if (base == Annex::Base<x86::fmov> && res_w > 64) return of(Annex::Base<x86::fload>, "rm", res_t);
    if (base == Annex::Base<x86::vgather> || base == Annex::Base<x86::kgather> || base == Annex::Base<x86::kscatter>) {
        auto form = base == Annex::Base<x86::kscatter> ? "mr" : "rm";
        return of(base, std::format("{}{}", form, mach::lane_bits(insn->arg(5, 2)->type())), insn->arg(5, 4)->type());
    }
    return {};
}

std::optional<size_t> Gen::tied(const App* insn) const {
    if (!x86::is_rm_form(insn)) return mach_isel::Gen::tied(insn);
    return x86::mem_tied(insn, facts(x86::op(insn)).tied_op());
}

flags_t Gen::tie(const App* insn) const { return x86::is_rm_form(insn) ? x86::op(insn) : mach_isel::Gen::tie(insn); }

/// A memory form of one opcode takes a literal last operand from the pool, as `emit`'s `lit_mem`; so does `fcmp`'s,
/// whose `ucomiss` `emit` prints itself.
bool Gen::reads_pool(flags_t base, std::string_view names) const {
    return !names.contains('+') || base == Annex::Base<x86::fcmp>;
}

mach_isel::Gen::Catalog Gen::catalog() const {
    return {catalog::archs, catalog::opcodes, catalog::costs, {}, catalog::reg_names, catalog::kinds};
}

const mach::Opcode* Gen::twin(const mach::Opcode& op) const { return x86::vex_twin(catalog::opcodes, op); }

} // namespace mim::plug::x86_isel
