#pragma once

#include <algorithm>
#include <ranges>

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
    explicit PMZip(Axm::IsA<pmzip, App> zip)
        : type(zip->type()) {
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
    /// The type of the vector it yields besides the memory, if any.
    const Def* res_type() const { return Axm::isa<core::M>(type) ? nullptr : type->proj(2, 1); }

    /// Do all lanes run?
    bool all() const { return pred == type->world().pack(u64(*n), type->world().lit_tt()); }
    /// Is it known of each lane whether it may run? A division may in any, by 1 where it is inactive.
    bool is_known() const {
        if (!n) return false;
        if (Axm::isa<core::div, 2>(f)) return true;
        return std::ranges::all_of(std::views::iota(size_t(0), size_t(*n)),
                                   [this](size_t i) { return Lit::isa(pred->proj(*n, i)).has_value(); });
    }

    const Def* type;
    const Def* f;
    const Def* pred;
    const Def* mem;
    std::optional<nat_t> n; ///< The number of lanes, if known.
    DefVec vecs;
};

/// The lanes of @p z one after another, or `nullptr` unless PMZip::is_known.
inline const Def* unroll(const PMZip& z) {
    if (!z.is_known()) return nullptr;
    auto& w  = z.type->world();
    auto n   = size_t(*z.n);
    auto t   = z.res_type();
    auto mem = z.mem;
    auto res = DefVec();
    for (size_t i = 0; i != n; ++i) {
        auto active = z.pred->proj(n, i);
        if (active == w.lit_ff()) {
            if (t) res.emplace_back(w.bot(t->proj(n, i)));
            continue;
        }
        auto args = z.lane(i);
        if (active != w.lit_tt()) args[1] = w.select(active, args[1], w.lit(args[1]->type(), 1));
        auto app = w.app(w.app(z.f, mem), args);
        mem      = t ? app->proj(2, 0) : app;
        if (t) res.emplace_back(app->proj(2, 1));
    }
    return t ? w.tuple({mem, w.tuple(res)}) : mem;
}

} // namespace mim::plug::vec
