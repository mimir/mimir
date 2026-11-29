#include <mim/world.h>

#include "mim/plug/arm/arm.h"

namespace mim::plug::arm {

namespace {

/// Fuses `sel.ne (cmp (cc.<c> f, 0), x, y)` into `sel.<c> (f, x, y)`.
template<auto id>
const Def* fuse_cc(const Def* type, const Def* arg) {
    using Sel = decltype(id);
    if constexpr (id == Sel::ne) {
        auto [f, x, y] = arg->projs<3>();
        if (auto c = Axm::isa<cmp>(f)) {
            auto [a, b] = c->args<2>();
            if (auto l = Lit::isa(b); l && *l == 0)
                if (auto cond = Axm::isa<cc>(a))
                    return type->world().call(cc_to<Sel>(cond.id()), Defs{cond->arg(), x, y});
        }
    }
    return nullptr;
}

/// @p x of `Idx s` as a literal of @p type, sign-extended if @p sign.
const Def* fold(const Def* type, const Def* x, bool sign) {
    auto l = Lit::isa(x);
    auto s = Idx::isa_lit(x->type());
    auto d = Idx::isa_lit(type);
    if (!l || !s || !d) return nullptr;
    auto v = *l;
    if (auto bits = Idx::size2bitwidth(*s); sign && bits < 64 && (v >> (bits - 1)) & 1) v |= ~0_n << bits;
    return type->world().lit_idx_mod(*d, v);
}

} // namespace

const Def* normalize_zext(const Def* type, const Def*, const Def* x) { return fold(type, x, false); }
const Def* normalize_sext(const Def* type, const Def*, const Def* x) { return fold(type, x, true); }
const Def* normalize_trunc(const Def* type, const Def*, const Def* x) { return fold(type, x, false); }

template<csel id>
const Def* normalize_csel(const Def* type, const Def*, const Def* arg) {
    return fuse_cc<id>(type, arg);
}

template<fcsel id>
const Def* normalize_fcsel(const Def* type, const Def*, const Def* arg) {
    return fuse_cc<id>(type, arg);
}

MIM_arm_NORMALIZER_IMPL

} // namespace mim::plug::arm
