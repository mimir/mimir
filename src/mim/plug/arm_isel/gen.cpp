#include "mim/plug/arm_isel/gen.h"

#include <mim/plug/arm/arm.h>
#include <mim/plug/arm/autogen.h>
#include <mim/plug/mach/mach.h>
#include <mim/plug/mach/target.h>
#include <mim/plug/math/math.h>
#include <mim/plug/mem/mem.h>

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

namespace {

/// The width of the register that holds a value of @p type, as `arm.emit` picks the opcode.
u64 width(const Def* type) {
    if (mach::isa_pred(type) || mach::is_flanes(type) || mach::is_ilanes(type)) return mach::vec_width(type);
    return mach::reg_width(Idx::isa_lit(type).value_or(1_n << 64));
}

/// The value of @p type, which is `[mem.M 0, T]` for a load.
const Def* value(const Def* type) {
    return type->num_projs() == 2 && Axm::isa<mem::M>(type->proj(2, 0)) ? type->proj(2, 1) : type;
}

} // namespace

/// The cost of the opcodes that `arm.emit` prints for @p insn.
u32 Gen::cost(const App* insn, size_t arch) const {
    auto base = insn->axm()->base();
    // The opcodes of an instruction generic in the lane count depend on the format of the lanes of @p type.
    auto on = [&](std::string_view form, const Def* type) {
        auto f = arm::is_vinsn(base) ? mach::lane_format(type) : mach::Format{};
        return opcode_cost(opcodes_or_bail(insn, base, form, width(type), f), arch);
    };
    auto of    = [&](std::string_view form, u64 w) { return opcode_cost(opcodes_or_bail(insn, base, form, w), arch); };
    auto res_t = value(insn->type());
    auto res_w = width(res_t);
    // A marked operand becomes an immediate where isel finds a literal that fits, one under `log2` always.
    auto binary = [&](u64 w) {
        auto b = insn->arg(2, 1);
        if (Lit::isa(b) || Axm::isa<log2>(b)) return of("ri", w);
        auto res = of("rr", w);
        return Axm::isa<reg_imm>(b) || Axm::isa<reg_sh>(b) || Axm::isa<reg_mask>(b) ? std::min(res, of("ri", w)) : res;
    };

    if (base == Annex::Base<arm::add> || base == Annex::Base<arm::sub> || base == Annex::Base<arm::and_>
        || base == Annex::Base<arm::or_> || base == Annex::Base<arm::xor_> || base == Annex::Base<arm::shl>
        || base == Annex::Base<arm::shr> || base == Annex::Base<arm::sar>)
        return binary(res_w);
    if (base == Annex::Base<arm::cmp>) return binary(width(insn->arg(2, 0)->type()));
    if (base == Annex::Base<arm::mov>) return of("ri", res_w);
    if (base == Annex::Base<arm::trunc>) return 0;
    if (base == Annex::Base<arm::sext>) return of(std::format("bf{}", res_w), width(insn->arg()->type()));
    if (base == Annex::Base<arm::zero>) return of("bf", res_w);
    if (base == Annex::Base<arm::cc>) return of("rr", 8);
    // An offset that `ldr`/`str` do not encode is one that `ldur`/`stur` do, which cost the same.
    auto x = [](const Def* addr) { return Axm::isa<mach::index>(addr) ? "x" : ""; };
    if (base == Annex::Base<arm::load>) return of(std::format("rm{}", x(insn->arg(2, 1))), res_w);
    if (base == Annex::Base<arm::store>)
        return of(std::format("mr{}", x(insn->arg(3, 1))), width(insn->arg(3, 2)->type()));
    if (base == Annex::Base<arm::fload> || base == Annex::Base<arm::vload>)
        return on(std::format("rm{}", x(insn->arg(2, 1))), res_t);
    if (base == Annex::Base<arm::fstore> || base == Annex::Base<arm::vstore>)
        return on(std::format("mr{}", x(insn->arg(3, 1))), insn->arg(3, 2)->type());
    if (base == Annex::Base<arm::vshl> || base == Annex::Base<arm::vushr> || base == Annex::Base<arm::vsshr>)
        return on("ri", res_t);
    if (base == Annex::Base<arm::vumov>) return on("rix", insn->arg(2, 0)->type());
    if (base == Annex::Base<arm::vins>) return on("rix", res_t);
    if (base == Annex::Base<arm::vdupr>) return on("rrx", res_t);
    if (base == Annex::Base<arm::vfcmp>) return on(arm::vfcmp_form(insn->axm()->sub()), insn->arg(2, 0)->type());
    if (base == Annex::Base<arm::vicmp>) return on(arm::vicmp_form(insn->axm()->sub()), insn->arg(2, 0)->type());
    if (base == Annex::Base<arm::vdup> || base == Annex::Base<arm::vlane>) return on("ri", res_t);
    if (base == Annex::Base<arm::pbits>) return on("rr32", insn->arg()->type());
    if (base == Annex::Base<arm::pfrombits>) return on("rr32", res_t);
    if (base == Annex::Base<arm::psxtl>) return on(Lit::as(insn->decurry()->arg()) ? "rh" : "rl", res_t);
    if (arm::is_vinsn(base)) return on("rr", res_t);
    if (base == Annex::Base<arm::fcmp>) return of("rr", width(insn->arg(2, 0)->type()));
    if (base == Annex::Base<arm::fmov>) return of("ri", res_w);
    if (base == Annex::Base<arm::i2f> || base == Annex::Base<arm::u2f> || base == Annex::Base<arm::f2i>
        || base == Annex::Base<arm::f2u> || base == Annex::Base<arm::f2f>)
        return of(std::format("rr{}", res_w), width(insn->arg()->type()));
    return of("rr", res_w);
}

mach::Gen::Catalog Gen::catalog() const { return {catalog::archs, catalog::opcodes, catalog::costs, catalog::aliases}; }

} // namespace mim::plug::arm_isel
