#pragma once

#include <mim/lam.h>
#include <mim/world.h>

#include <mim/plug/core/core.h>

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

/// The arguments of a `vec.pmzip`.
struct PMZip {
    explicit PMZip(Axm::IsA<pmzip, App> zip) {
        auto [ni_n, _, f, pred, mem, arg] = zip->uncurry_args<6>();
        this->f                           = f;
        this->pred                        = pred;
        this->mem                         = mem;
        n                                 = Lit::isa(ni_n->proj(2, 1));
        vecs                              = arg->projs(Lit::as<u64>(ni_n->proj(2, 0)));
    }

    /// The @p i-th operands of PMZip::f.
    DefVec lane(size_t i) const {
        return DefVec(vecs.size(), [&](size_t j) { return vecs[j]->proj(*n, i); });
    }

    const Def* f;
    const Def* pred;
    const Def* mem;
    std::optional<nat_t> n; ///< The number of lanes, if known.
    DefVec vecs;
};

/// The lanes of the `vec.pmzip` @p zip one after another, or `nullptr` if it is unknown whether one of them runs.
/// A division runs in each such lane, but by 1 where it is inactive.
inline const Def* unroll(Axm::IsA<pmzip, App> zip) {
    auto& w  = zip->world();
    auto z   = PMZip(zip);
    auto div = Axm::isa<core::div, 2>(z.f);
    if (!z.n) return nullptr;

    auto n     = size_t(*z.n);
    auto mem   = z.mem;
    auto res   = DefVec();
    auto value = !Axm::isa<core::M>(zip->type());
    for (size_t i = 0; i != n; ++i) {
        auto active = z.pred->proj(n, i);
        auto args   = z.lane(i);
        if (active == w.lit_ff()) {
            if (value) res.emplace_back(w.bot(zip->type()->proj(2, 1)->proj(n, i)));
            continue;
        }
        if (active != w.lit_tt()) {
            if (!div) return nullptr;
            args[1] = w.select(active, args[1], w.lit(args[1]->type(), 1));
        }
        auto app = w.app(w.app(z.f, mem), args);
        if (value) {
            auto [m, r] = app->projs<2>();
            mem         = m;
            res.emplace_back(r);
        } else {
            mem = app;
        }
    }
    return value ? w.tuple({mem, w.tuple(res)}) : mem;
}

} // namespace mim::plug::vec
