#pragma once

#include <algorithm>
#include <bit>
#include <utility>

#include <mim/axm.h>
#include <mim/lam.h>
#include <mim/world.h>

#include "mim/plug/mach/autogen.h"

namespace mim::plug::mach {

/// The hardware encoding of the register @p r of a backend's module `reg`, whose subtags are in encoding order.
template<class Reg>
constexpr size_t encoding(Reg r) {
    return Annex::flags2sub(std::to_underlying(r));
}

/// The width of the register that holds a value @p bits bits wide, rounded up to 8, 16, 32, or 64.
inline u64 reg_width_bits(u64 bits) { return std::bit_ceil(std::max<u64>(bits, 8)); }
/// The width of the register that holds a value of @p size bits, rounded up to 8, 16, 32, or 64.
inline u64 reg_width(nat_t size) { return reg_width_bits(Idx::size2bitwidth(size)); }

/// @p x of `Idx s` as a literal of @p type, sign-extended if @p sign.
inline const Def* fold_ext(const Def* type, const Def* x, bool sign) {
    auto l = Lit::isa(x);
    auto s = Idx::isa_lit(x->type());
    auto d = Idx::isa_lit(type);
    if (!l || !s || !d) return nullptr;
    auto v = *l;
    if (auto bits = Idx::size2bitwidth(*s); sign && bits < 64 && (v >> (bits - 1)) & 1) v |= ~0_n << bits;
    return type->world().lit_idx_mod(*d, v);
}

/// Bails unless the address space @p a of the `mem` operation @p app is `0`.
inline void check_addr_space(const App* app, const Def* a) {
    if (auto l = Lit::isa(a); !l || *l != 0)
        app->blame("native backend: address space `{}` of `{}` is not 0", a, app->axm()).bail();
}

} // namespace mim::plug::mach
