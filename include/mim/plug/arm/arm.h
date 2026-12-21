#pragma once

#include <array>
#include <bit>
#include <string_view>
#include <utility>

#include <mim/plug/core/core.h>
#include <mim/plug/mach/mach.h>
#include <mim/plug/mem/mem.h>

#include "mim/plug/arm/autogen.h"

namespace mim::plug::arm {

using mach::encoding;

/// The instance of the select family @p Sel (`csel` or `fcsel`) that selects on @p c.
template<class Sel>
constexpr flags_t cc_to(cc c) {
    return Annex::Base<Sel> | Annex::flags2sub(std::to_underlying(c));
}

/// The form of the `vopcodes` row of the `arm.vfcmp` subtag @p sub.
constexpr std::string_view vfcmp_form(size_t sub) { return std::array<std::string_view, 3>{"e", "g", "ge"}[sub]; }
static_assert(Annex::flags2sub(Annex::flags(vfcmp::ge)) == 2);

/// The form of the `vopcodes` row of the `arm.vicmp` subtag @p sub.
constexpr std::string_view vicmp_form(size_t sub) {
    return std::array<std::string_view, 5>{"eq", "gt", "ge", "ugt", "uge"}[sub];
}
static_assert(Annex::flags2sub(Annex::flags(vicmp::hs)) == 4);

/// Does `[base, #off]` address @p bytes bytes, as `ldr`/`str` or as `ldur`/`stur`?
constexpr bool fits_disp(u64 bytes, s64 off) {
    return (off >= 0 && off % s64(bytes) == 0 && off / s64(bytes) < 4096) || (-256 <= off && off < 256);
}

/// Is @p val in a register of @p bits bits, 32 or 64, the bitmask immediate of `and`, `orr`, and `eor`: a rotated run
/// of ones, repeated in elements of 2 to 64 bits?
constexpr bool fits_mask(u64 val, u64 bits) {
    if (bits == 32) val = (val & 0xffffffff) | (val << 32);
    if (val == 0 || val == ~u64(0)) return false;
    auto size = u64(64);
    for (; size > 2; size /= 2)
        if (auto half = size / 2, mask = (u64(1) << half) - 1; (val & mask) != (val >> half & mask)) break;
    auto mask = size == 64 ? ~u64(0) : (u64(1) << size) - 1;
    auto elt  = val & mask;
    auto rot  = (elt >> 1 | elt << (size - 1)) & mask;
    return std::popcount(elt ^ rot) == 2;
}
static_assert(fits_mask(1, 32) && fits_mask(0xff, 32) && fits_mask(0xffffffff, 64)
              && fits_mask(0x5555555555555555, 64));
static_assert(!fits_mask(0, 32) && !fits_mask(0xffffffff, 32) && !fits_mask(5, 64) && !fits_mask(0x1234, 64));

/// Is the literal @p lit the bitmask immediate of `and`, `orr`, and `eor` in its `w` or `x` register?
inline bool fits_mask(const Def* lit) {
    return fits_mask(Lit::as<u64>(lit), Idx::size2bitwidth(Idx::isa(lit->type())) <= 32 ? 32 : 64);
}

/// Are the @p bits of a float of width @p w the 8-bit immediate of `fmov`, i.e. `a:¬b:b…b:cdefgh:0…0`?
inline bool is_fimm8(u64 bits, u64 w) {
    auto [zeros, exp] = w == 64 ? std::pair{48, (bits >> 54) & 0x1ff} : std::pair{19, (bits >> 25) & 0x3f};
    auto b1           = w == 64 ? 0x0ffu : 0x1fu;
    return (bits & ((u64(1) << zeros) - 1)) == 0 && (exp == b1 || exp == b1 + 1);
}

/// Is the literal @p lit the 12-bit immediate of `add`, `sub`, and `cmp`?
inline bool fits_imm(const Def* lit) { return Lit::as(lit) < 4096; }

} // namespace mim::plug::arm
