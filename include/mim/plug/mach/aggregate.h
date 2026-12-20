#pragma once

#include <algorithm>

#include <fe/bitset.h>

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

/// Appends the scalars of @p val and the vectors of @p target that are no tuple of their lanes to @p res.
/// Each goes at its offset from @p off.
inline void leaves(const Target* target, const Def* val, u64 off, fe::Vector<std::pair<u64, const Def*>>& res) {
    auto type = val->type();
    if ((target && target->is_vec(type) && !val->isa<Tuple>() && !val->isa<Pack>()) || !is_aggregate(type)) {
        res.emplace_back(off, val);
    } else {
        auto n = Lit::as(type->arity());
        auto l = core::layout(type->projs());
        for (size_t i = 0; i != n; ++i)
            leaves(target, val->proj(n, i), off + l->offsets[i], res);
    }
}

/// Stores @p val to @p p after @p m by its leaves().
/// But each 16 bytes of it that hold only literals, at least two, go as one vector of @p target from the pool.
/// So do as many such 16 bytes in a row as fill its widest vector.
inline const Def* store_leaves(const Target* target, const Def* m, const Def* p, const Def* val) {
    constexpr u64 Chunk = 16;
    auto& w             = val->world();
    auto ls             = fe::Vector<std::pair<u64, const Def*>>();
    leaves(target, val, 0, ls);

    auto vec    = [&](u64 k) { return w.arr(k * Chunk / 4, w.type_i32()); };
    auto chunks = ls.size() > 1 && target && target->is_vec(vec(1)) ? trait(core::trait::size, val->type()) / Chunk : 0;
    auto bytes  = fe::Vector<u8>(chunks * Chunk, 0);
    auto lits   = fe::Vector<size_t>(chunks, 0);
    auto other  = fe::Bitset();
    for (auto [off, leaf] : ls) {
        auto c = off / Chunk;
        if (c >= chunks) continue;
        auto size = trait(core::trait::size, leaf->type());
        auto l    = Lit::isa(leaf);
        if ((off + size - 1) / Chunk != c || !l || size > 8) {
            for (auto d = c; d != chunks && d * Chunk < off + size; ++d)
                other[d] = true;
            continue;
        }
        ++lits[c];
        for (u64 b = 0; b != size; ++b)
            bytes[off + b] = u8(u64(*l) >> (8 * b));
    }

    auto per = chunks ? std::max<u64>(target->vec_bits() / 8 / Chunk, 1) : 1;
    if (per > 1 && !target->is_vec(vec(per))) per = 1;
    auto wide = [&](u64 g) {
        if (per == 1 || (g + 1) * per > chunks) return false;
        auto n = size_t(0);
        for (auto c = g * per; c != (g + 1) * per; ++c) {
            if (other[c]) return false;
            n += lits[c];
        }
        return n >= 2;
    };
    // The first chunk and the number of chunks of the vector that stores chunk @p c; none if it is no vector's.
    auto span = [&](u64 c) -> std::pair<u64, u64> {
        if (c >= chunks) return {c, 0};
        if (wide(c / per)) return {c / per * per, per};
        return {c, !other[c] && lits[c] >= 2 ? 1 : 0};
    };

    auto done = fe::Bitset();
    for (auto [off, leaf] : ls) {
        if (auto [c, k] = span(off / Chunk); k == 0) {
            m = w.call<store>(Defs{m, at(p, off), leaf});
        } else if (!done[c]) {
            done[c]    = true;
            auto words = DefVec(k * Chunk / 4, [&](size_t i) {
                auto x = u32(0);
                for (u64 b = 0; b != 4; ++b)
                    x |= u32(bytes[c * Chunk + 4 * i + b]) << (8 * b);
                return w.lit_i32(x);
            });
            m          = w.call<store>(Defs{m, at(p, c * Chunk), w.tuple(vec(k), words)});
        }
    }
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
