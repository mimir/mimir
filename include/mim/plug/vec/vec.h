#pragma once

#include <mim/lam.h>
#include <mim/world.h>

#include "mim/plug/vec/autogen.h"

namespace mim::plug::vec {

/// The `(ni, n)` of the `vec.pzip` @p zip: the number of vectors it combines and their lanes.
inline const Def* shape(Axm::IsA<pzip, App> zip) { return zip->decurry()->decurry()->decurry()->decurry()->arg(); }
/// The number of vectors that the `vec.pzip` @p zip combines; a sole one is its whole argument.
inline u64 num_vecs(Axm::IsA<pzip, App> zip) { return Lit::as<u64>(shape(zip)->proj(2, 0)); }
/// The function that the `vec.pzip` @p zip applies per lane.
inline const Def* fn(Axm::IsA<pzip, App> zip) { return zip->decurry()->decurry()->arg(); }
/// The @p n lanes of the `vec.pzip` @p zip, each computed on its own.
inline const Def* unroll(Axm::IsA<pzip, App> zip, u64 n) {
    auto& w   = zip->world();
    auto vecs = zip->arg()->projs(num_vecs(zip));
    return w.tuple(DefVec(size_t(n), [&](size_t i) {
        return w.app(fn(zip), DefVec(vecs.size(), [&](size_t j) { return vecs[j]->proj(n, i); }));
    }));
}

} // namespace mim::plug::vec
