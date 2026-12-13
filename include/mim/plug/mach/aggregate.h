#pragma once

#include <mim/plug/core/core.h>
#include <mim/plug/math/math.h>

#include "mim/plug/mach/mach.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// The static size or alignment @p t of @p type in bytes.
inline u64 trait(core::trait t, const Def* type) {
    if (auto n = Lit::isa<u64>(core::op(t, type))) return *n;
    type->blame("native backend: type `{}` has no static size or alignment", type).bail();
}

/// Is @p type a struct or array of scalars?
inline bool is_aggregate(const Def* type) {
    auto n = Lit::isa(type->arity());
    if (!n || *n < 2 || !(type->isa<Sigma>() || type->isa<Arr>())) return false;
    return std::ranges::all_of(type->projs(),
                               [](const Def* t) { return Idx::isa(t) || math::isa_f(t) || is_aggregate(t); });
}

/// The address @p off bytes after the `I64` address @p p.
inline const Def* at(const Def* p, u64 off) {
    auto& w = p->world();
    return off == 0 ? p : w.call(core::wrap::add, core::Mode::none, Defs{p, w.lit_i64(off)});
}

/// Stores @p val to @p p after @p m by its scalars and the vectors of @p target that are no tuple of their lanes.
inline const Def* store_leaves(const Target* target, const Def* m, const Def* p, const Def* val) {
    auto type = val->type();
    if ((target && target->is_vec(type) && !val->isa<Tuple>() && !val->isa<Pack>()) || !is_aggregate(type))
        return type->world().call<store>(Defs{m, p, val});
    auto n = Lit::as(type->arity());
    auto l = core::layout(type->projs());
    for (size_t i = 0; i != n; ++i)
        m = store_leaves(target, m, at(p, l->offsets[i]), val->proj(n, i));
    return m;
}

/// Loads a @p type from @p p after @p m by its scalars, and by the vectors of @p target if @p vectors.
inline const Def* load_leaves(const Target* target, const Def*& m, const Def* p, const Def* type, bool vectors) {
    auto& w = type->world();
    // A `Bool` is a byte, which isel loads as an `I8`.
    if (type == w.type_bool())
        return w.call(core::conv::u, core::Mode::none, w.lit_nat(2), load_leaves(target, m, p, w.type_i8(), vectors));
    if ((vectors && target && target->is_vec(type)) || !is_aggregate(type)) {
        auto res = w.call<load>(type, Defs{m, p});
        m        = res->proj(2, 0);
        return res->proj(2, 1);
    }
    auto n   = Lit::as(type->arity());
    auto l   = core::layout(type->projs());
    auto ops = DefVec(
        size_t(n), [&](size_t i) { return load_leaves(target, m, at(p, l->offsets[i]), type->proj(n, i), vectors); });
    return w.tuple(type, ops);
}

} // namespace mim::plug::mach
