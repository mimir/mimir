#pragma once

#include <mim/plug/math/math.h>

#include "mim/plug/core/core.h"

namespace mim::plug::core {

/// Is @p type a scalar that C can hold in a struct or array? Pointers do not count.
inline bool is_scalar(const Def* type) { return type->isa<Nat>() || Idx::isa(type) || math::isa_f(type); }

/// Is @p type a struct or array of at least two scalars?
inline bool is_aggregate(const Def* type) {
    auto n = Lit::isa(type->arity());
    if (!n || *n < 2 || !(type->isa<Sigma>() || type->isa<Arr>())) return false;
    auto ok = [](const Def* t) { return is_scalar(t) || is_aggregate(t); };
    if (auto arr = type->isa_imm<Arr>()) return ok(arr->elem());
    return std::ranges::all_of(type->projs(), ok);
}

/// A scalar of an aggregate at a byte offset.
struct Leaf {
    u64 offset;
    const Def* type;
};

/// Appends the scalars of @p type, a scalar or a Sigma or Arr of them, at @p offset to @p res.
inline void leaves(const Def* type, u64 offset, fe::Vector<Leaf>& res) {
    if (is_scalar(type)) {
        res.emplace_back(offset, type);
    } else if (type->isa<Sigma>() || type->isa<Arr>()) {
        auto fields = type->projs();
        auto l      = layout(fields);
        if (!l) type->blame("C aggregate `{}` has no static layout", type).bail();
        for (size_t i = 0; i != fields.size(); ++i)
            leaves(fields[i], offset + l->offsets[i], res);
    } else {
        type->blame("`{}` is no scalar of a C aggregate", type).bail();
    }
}

} // namespace mim::plug::core
