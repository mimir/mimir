#pragma once

#include <mim/lam.h>

#include "mim/plug/vec/autogen.h"

namespace mim::plug::vec {

/// The number of vectors that the `vec.mzip` @p zip combines; a sole one is its whole argument.
inline u64 num_vecs(Axm::IsA<mzip, App> zip) {
    return Lit::as<u64>(zip->decurry()->decurry()->decurry()->decurry()->arg(2, 0));
}

} // namespace mim::plug::vec
