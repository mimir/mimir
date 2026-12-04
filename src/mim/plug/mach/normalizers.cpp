#include <mim/world.h>

#include "mim/plug/mach/mach.h"

namespace mim::plug::mach {

const Def* normalize_lit(const Def* type, const Def*, const Def* arg) {
    return Lit::isa(arg) ? type->world().lit_tt() : nullptr;
}

const Def* normalize_zext(const Def* type, const Def*, const Def* x) { return fold_ext(type, x, false); }

const Def* normalize_view(const Def* type, const Def*, const Def* x) {
    if (x->type() == type) return x;
    if (auto v = Axm::isa<view>(x); v && v->arg()->type() == type) return v->arg();
    return nullptr;
}

MIM_mach_NORMALIZER_IMPL

} // namespace mim::plug::mach
