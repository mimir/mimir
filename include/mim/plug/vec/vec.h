#pragma once

#include <mim/lam.h>

#include "mim/plug/vec/autogen.h"

namespace mim::plug::vec {

/// The `(ni, n)` of the `vec.mzip` @p zip: the number of vectors it combines and their lanes.
inline const Def* shape(Axm::IsA<mzip, App> zip) { return zip->decurry()->decurry()->decurry()->decurry()->arg(); }
/// The number of vectors that the `vec.mzip` @p zip combines; a sole one is its whole argument.
inline u64 num_vecs(Axm::IsA<mzip, App> zip) { return Lit::as<u64>(shape(zip)->proj(2, 0)); }
/// The function that the `vec.mzip` @p zip applies per lane.
inline const Def* fn(Axm::IsA<mzip, App> zip) { return zip->decurry()->decurry()->arg(); }

} // namespace mim::plug::vec
