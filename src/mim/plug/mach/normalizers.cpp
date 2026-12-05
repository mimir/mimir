#include <mim/world.h>

#include <mim/plug/math/math.h>

#include "mim/plug/mach/mach.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

const Def* normalize_lit(const Def* type, const Def*, const Def* arg) {
    return Lit::isa(arg) ? type->world().lit_tt() : nullptr;
}

const Def* normalize_has_vec(const Def* type, const Def*, const Def* arg) {
    auto& w = type->world();
    auto t  = static_cast<const Target*>(w.driver().isa_target());
    auto b  = Lit::isa(arg);
    return t && b ? w.lit_bool(t->vec_bits() >= *b) : nullptr;
}

const Def* normalize_contracts(const Def* type, const Def*, const Def* k) {
    auto l = Lit::isa(k);
    return l ? type->world().lit_bool(u64(*l) & u64(math::Mode::contract)) : nullptr;
}

const Def* normalize_wraps(const Def* type, const Def*, const Def* m) {
    auto l = Lit::isa<core::Mode>(m);
    return l ? type->world().lit_bool(!core::is_sat(*l)) : nullptr;
}

const Def* normalize_zext(const Def* type, const Def*, const Def* x) { return fold_ext(type, x, false); }

const Def* normalize_view(const Def* type, const Def*, const Def* x) {
    if (x->type() == type) return x;
    if (auto v = Axm::isa<view>(x)) return type->world().call<view>(type, v->arg());
    return nullptr;
}

MIM_mach_NORMALIZER_IMPL

} // namespace mim::plug::mach
