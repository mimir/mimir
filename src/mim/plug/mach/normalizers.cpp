#include <mim/world.h>

#include <mim/plug/math/math.h>

#include "mim/plug/mach/mach.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

const Def* normalize_has_vec(const Def* type, const Def*, const Def* arg) {
    auto& w = type->world();
    auto t  = static_cast<const Target*>(w.driver().isa_target());
    auto b  = Lit::isa(arg);
    return t && b ? w.lit_bool(t->vec_bits() >= *b) : nullptr;
}

const Def* normalize_sched(const Def*, const Def* c, const Def* x) {
    auto callee = c->as<App>();
    if (auto ex = callee->arg()->isa<Extract>(); ex && Lit::isa(ex->index()) == 0)
        if (auto prev = Axm::isa<sched>(ex->tuple());
            prev && prev->arg() == x && prev->decurry()->callee() == callee->callee())
            return prev;
    return nullptr;
}

const Def* normalize_contracts(const Def* type, const Def*, const Def* k) {
    auto l = Lit::isa(k);
    return l ? type->world().lit_bool(u64(*l) & u64(math::Mode::contract)) : nullptr;
}

const Def* normalize_nnan(const Def* type, const Def*, const Def* k) {
    auto l = Lit::isa(k);
    return l ? type->world().lit_bool(u64(*l) & u64(math::Mode::nnan)) : nullptr;
}

// The register of a `Zx` view holds zeros above the view's size, so `zext` reads it as is.
const Def* normalize_zext(const Def* type, const Def*, const Def* x) {
    if (auto v = Axm::isa<view>(x))
        return v->arg()->type() == type ? v->arg() : type->world().call<view>(type, v->arg());
    return fold_ext(type, x, false);
}

const Def* normalize_view(const Def* type, const Def*, const Def* x) {
    if (x->type() == type) return x;
    if (auto v = Axm::isa<view>(x)) return type->world().call<view>(type, v->arg());
    if (auto c = Axm::isa<code>(x); c && c->arg()->type() == type) return c->arg();
    return nullptr;
}

const Def* normalize_code(const Def* type, const Def*, const Def* f) {
    if (auto v = Axm::isa<view>(f); v && v->arg()->type() == type) return v->arg();
    return nullptr;
}

MIM_mach_NORMALIZER_IMPL

} // namespace mim::plug::mach
