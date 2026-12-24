#pragma once

#include <mim/plug/mem/mem.h>

#include "mim/plug/vec/vec.h"

namespace mim::plug::vec {

/// Computes single lanes of vectors, each one on its own even within nested `vec.pzip`s.
class Lanes {
public:
    /// Lane @p i of the vector @p v of @p n lanes.
    const Def* operator()(const Def* v, u64 n, u64 i) {
        auto zip = Axm::isa<pzip>(v);
        if (!zip) return v->proj(n, i);
        if (auto lanes = fe::lookup(done_, v); lanes && (*lanes)[i]) return (*lanes)[i];
        auto vecs   = zip->arg()->projs(num_vecs(zip));
        auto args   = DefVec(vecs.size(), [&](size_t j) { return (*this)(vecs[j], n, i); });
        auto& lanes = done_[v];
        lanes.resize(size_t(n));
        return lanes[i] = zip->world().app(fn(zip), args);
    }

private:
    DefMap<DefVec> done_; ///< Without it, shared operands would take exponential time.
};

/// Splits @p index into `(x, c)`, where @p index is `x + c` modulo 2^64, or just `c` if `x` is `nullptr`.
inline std::pair<const Def*, u64> split_offset(Lanes& lane, const Def* index) {
    for (u64 offset = 0; true;) {
        if (auto l = Lit::isa<u64>(index)) return {nullptr, offset + *l};
        auto size = Idx::isa_lit(index->type());
        if (auto extract = index->isa<Extract>()) {
            auto i = Lit::isa<u64>(extract->index());
            auto n = Lit::isa<u64>(extract->tuple()->arity());
            if (!i || !n || !Axm::isa<pzip>(extract->tuple())) return {index, offset};
            index = lane(extract->tuple(), *n, *i);
        } else if (auto conv = Axm::isa(core::conv::u, index);
                   conv && (!size || core::conv_fits(conv, core::Mode::nuw, *size))) {
            index = conv->arg();
        } else if (auto add = Axm::isa(core::wrap::add, index)) {
            auto [x, y] = add->args<2>();
            auto l      = Lit::isa<u64>(y);
            auto nuw    = core::has_flag(core::wrap_mode(add), core::Mode::nuw);
            // Under `nuw`, `x - 1` may be ⊥ in an inactive first lane although `x` is fine.
            if (!l || (nuw ? *l >> 63 : size != Idx::bitwidth2size(64))) return {index, offset};
            index = x;
            offset += *l;
        } else {
            return {index, offset};
        }
    }
}

/// The @p n lanes of the pointers @p ps if they are `mem.lea`s to consecutive elements of one array, else empty.
inline DefVec contiguous(const Def* ps, u64 n) {
    auto lane  = Lanes();
    auto res   = DefVec();
    auto base  = (const Def*)nullptr;
    auto first = std::pair<const Def*, u64>();
    for (u64 i = 0; i != n; ++i) {
        auto lea = Axm::isa<mem::lea>(res.emplace_back(lane(ps, n, i)));
        if (!lea || !mem::pointee(lea->arg(2, 0))->isa<Arr>()) return {};
        auto [p, index] = lea->args<2>();
        auto [x, c]     = split_offset(lane, index);
        if (i == 0) base = p, first = {x, c};
        if (base != p || first.first != x || c != first.second + i) return {};
    }
    return res;
}

} // namespace mim::plug::vec
