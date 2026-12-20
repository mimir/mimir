#include <mim/world.h>

#include <mim/plug/mach/mach.h>
#include <mim/plug/mach/target.h>
#include <mim/plug/math/math.h>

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

} // namespace

const Def* normalize_zero(const Def* type, const Def*, const Def* x) { return mach::fold_ext(type, x, false); }
const Def* normalize_sext(const Def* type, const Def*, const Def* x) { return mach::fold_ext(type, x, true); }
const Def* normalize_trunc(const Def* type, const Def*, const Def* x) { return mach::fold_ext(type, x, false); }

const Def* normalize_disp(const Def* type, const Def*, const Def* arg) {
    auto [t, off] = arg->projs<2>();
    auto o        = Lit::isa(off);
    auto bits     = mach::is_flanes(t) || mach::is_ilanes(t) ? std::optional<nat_t>(mach::vec_width(t)) : std::nullopt;
    if (!bits)
        if (auto size = Idx::isa_lit(t)) bits = Idx::size2bitwidth(*size);
    if (!o || !bits) return nullptr;
    return type->world().lit_bool(fits_disp(std::max<u64>(u64(*bits / 8), 1), std::bit_cast<s64>(u64(*o))));
}

template<fits32 id>
const Def* normalize_fits32(const Def* type, const Def*, const Def* x) {
    auto l = Lit::isa(x);
    if (!l) return nullptr;
    auto v = u64(*l);
    return type->world().lit_bool(id == fits32::u ? v >> 32 == 0 : u64(s64(s32(v))) == v);
}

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
