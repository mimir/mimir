#include <mim/world.h>

#include "mim/plug/mach/mach.h"

namespace mim::plug::mach {

const Def* normalize_lit(const Def* type, const Def*, const Def* arg) {
    return Lit::isa(arg) ? type->world().lit_tt() : nullptr;
}

const Def* normalize_zext(const Def* type, const Def*, const Def* x) { return fold_ext(type, x, false); }

MIM_mach_NORMALIZER_IMPL

} // namespace mim::plug::mach
