#include <algorithm>

#include <mim/world.h>

#include "mim/plug/natx/natx.h"

namespace mim::plug::natx {

template<minmax id>
const Def* normalize_minmax(const Def* type, const Def* callee, const Def* arg) {
    auto& world = type->world();
    auto [a, b] = arg->projs<2>();

    if (a == b) return a;
    if (Def::commute(a, b)) std::swap(a, b);

    if (auto lb = Lit::isa(b)) {
        if (auto la = Lit::isa(a)) return world.lit_nat(id == minmax::min ? std::min(*la, *lb) : std::max(*la, *lb));
        if (*lb == 0) return id == minmax::min ? b : a;
    }

    return world.raw_app(type, callee, {a, b});
}

MIM_natx_NORMALIZER_IMPL

} // namespace mim::plug::natx
