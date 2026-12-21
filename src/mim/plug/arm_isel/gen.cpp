#include "mim/plug/arm_isel/gen.h"

#include <mim/plug/arm/arm.h>
#include <mim/plug/arm/autogen.h>
#include <mim/plug/mach/mach.h>

#include "mim/plug/arm_isel/arm_isel.h"
#include "mim/plug/arm_isel/catalog.h"

namespace mim::plug::arm_isel {

Gen::Gen(World& world, flags_t annex)
    : mach::Gen(world,
                annex,
                "arm",
                arm::Plugin_Id,
                "arm_isel",
                Plugin_Id,
                {
                    .reg_imm  = Annex::base<reg_imm>(),
                    .reg_sh   = Annex::base<reg_sh>(),
                    .log2     = Annex::base<log2>(),
                    .reg_mask = Annex::base<reg_mask>(),
                    .zx       = Annex::base<zx>(),
                    .imm      = Annex::base<imm>(),
                    .lit      = Annex::base<mach::lit>(),
                    .commutes = Annex::base<commutes>(),
                    .formats  = Annex::base<formats>(),
                    .sizes    = Annex::base<sizes>(),
                    .facts    = Annex::base<arm_isel::facts>(),
                }) {}

/// The cost of the instructions whose form depends on more than their operands and result.
std::optional<u32> Gen::cost(const App* insn, size_t arch, const DefSet&) const {
    auto base = insn->axm()->base();
    // The opcodes of an instruction generic in the lane count depend on the format of the lanes of @p type.
    auto on = [&](std::string_view form, const Def* type) {
        return opcode_cost(opcodes_or_bail(insn, base, form, width(type), format(base, type)), arch);
    };
    auto of    = [&](std::string_view form, u64 w) { return opcode_cost(opcodes_or_bail(insn, base, form, w), arch); };
    auto res_t = value(insn->type());
    auto res_w = width(res_t);

    if (base == Annex::Base<arm::trunc>) return 0;
    if (base == Annex::Base<arm::sext>) return of(std::format("bf{}", res_w), width(insn->arg()->type()));
    // An offset that `ldr`/`str` do not encode is one that `ldur`/`stur` do, which cost the same.
    auto x = [](const Def* addr) { return Axm::isa<mach::index>(addr) ? "x" : ""; };
    if (base == Annex::Base<arm::load>) return of(std::format("rm{}", x(insn->arg(2, 1))), res_w);
    if (base == Annex::Base<arm::store>)
        return of(std::format("mr{}", x(insn->arg(3, 1))), width(insn->arg(3, 2)->type()));
    if (base == Annex::Base<arm::fload> || base == Annex::Base<arm::vload>)
        return on(std::format("rm{}", x(insn->arg(2, 1))), res_t);
    if (base == Annex::Base<arm::fstore> || base == Annex::Base<arm::vstore>)
        return on(std::format("mr{}", x(insn->arg(3, 1))), insn->arg(3, 2)->type());
    if (base == Annex::Base<arm::vfcmp>) return on(arm::vfcmp_form(insn->axm()->sub()), insn->arg(2, 0)->type());
    if (base == Annex::Base<arm::vicmp>) return on(arm::vicmp_form(insn->axm()->sub()), insn->arg(2, 0)->type());
    if (base == Annex::Base<arm::psxtl>) return on(Lit::as(insn->decurry()->arg()) ? "rh" : "rl", res_t);
    return {};
}

mach::Gen::Catalog Gen::catalog() const {
    return {catalog::archs, catalog::opcodes, catalog::costs, catalog::aliases, catalog::reg_names, catalog::reg_kinds};
}

} // namespace mim::plug::arm_isel
