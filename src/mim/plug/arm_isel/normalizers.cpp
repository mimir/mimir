#include <mim/world.h>

#include <mim/plug/arm/arm.h>

#include "mim/plug/arm_isel/arm_isel.h"

namespace mim::plug::arm_isel {

const Def* normalize_imm(const Def* type, const Def*, const Def* arg) {
    return Lit::isa(arg) ? type->world().lit_bool(arm::fits_imm(arg)) : nullptr;
}

MIM_arm_isel_NORMALIZER_IMPL

} // namespace mim::plug::arm_isel
