#pragma once

#include <array>
#include <bit>
#include <string_view>

#include <mim/plug/core/core.h>
#include <mim/plug/mach/mach.h>
#include <mim/plug/mem/mem.h>

#include "mim/plug/arm/autogen.h"

namespace mim::plug::arm {

using mach::encoding;

constexpr size_t Num_Regs = Annex::num<reg>();
constexpr size_t Num_Fpr  = Annex::num<fpr>();

/// AAPCS64: arguments in x0 … x7, result in x0.
// clang-format off
constexpr std::array<size_t, 8> Arg_Regs = {
    encoding(reg::x0), encoding(reg::x1), encoding(reg::x2), encoding(reg::x3),
    encoding(reg::x4), encoding(reg::x5), encoding(reg::x6), encoding(reg::x7),
};
// clang-format on
constexpr size_t Ret_Reg              = encoding(reg::x0);
constexpr bool Caller_Saved[Num_Regs] = {
    true,  true,  true,  true,  true,  true,  true,  true,                // x0 - x7
    true,  true,  true,  true,  true,  true,  true,  true,                // x8 - x15
    false, false, false,                                                  // x16 - x18: scratch, reserved
    false, false, false, false, false, false, false, false, false, false, // x19 - x28: callee-saved
    false, false,                                                         // x29 fp, x30 lr
};
/// `x16`/`x17`/`x18` are the scratch and platform registers, `x29`/`x30` the frame pointer and link register.
constexpr bool reserved(size_t r) {
    return r == encoding(reg::x16) || r == encoding(reg::x17) || r == encoding(reg::x18) || r == encoding(reg::x29)
        || r == encoding(reg::x30);
}

/// AAPCS64: floating-point arguments in d0 … d7, result in d0.
constexpr std::array<size_t, 8> Fpr_Arg_Regs = {
    encoding(fpr::d0), encoding(fpr::d1), encoding(fpr::d2), encoding(fpr::d3),
    encoding(fpr::d4), encoding(fpr::d5), encoding(fpr::d6), encoding(fpr::d7),
};
constexpr size_t Ret_Fpr = encoding(fpr::d0);
/// `d31` breaks a copy cycle, so allocation leaves it alone.
constexpr size_t Fpr_Scratch = encoding(fpr::d31);
/// AAPCS64: `d8`–`d15` are callee-saved.
constexpr bool caller_saved_fpr(size_t r) { return r < encoding(fpr::d8) || r > encoding(fpr::d15); }

/// The instance of the select family @p Sel (`csel` or `fcsel`) that selects on @p c.
template<class Sel>
constexpr flags_t cc_to(cc c) {
    return Annex::Base<Sel> | Annex::flags2sub(std::to_underlying(c));
}

/// Is @p id a binary instruction on vectors of integers?
inline bool is_ivalu(flags_t id) {
    return id == Annex::Base<vadd> || id == Annex::Base<vsub> || id == Annex::Base<vmul> || id == Annex::Base<vsqadd>
        || id == Annex::Base<vuqadd> || id == Annex::Base<vsqsub> || id == Annex::Base<vuqsub>
        || id == Annex::Base<vand> || id == Annex::Base<vorr> || id == Annex::Base<veor> || id == Annex::Base<vbic>
        || id == Annex::Base<vsmin> || id == Annex::Base<vumin> || id == Annex::Base<vsmax> || id == Annex::Base<vumax>
        || id == Annex::Base<vushl> || id == Annex::Base<vsshl>;
}

/// Is @p id an instruction on vectors of integers, whose opcodes `arm_isel.facts.vopcodes` names?
inline bool is_ivinsn(flags_t id) {
    return is_ivalu(id) || id == Annex::Base<vneg> || id == Annex::Base<vshl> || id == Annex::Base<vushr>
        || id == Annex::Base<vsshr> || id == Annex::Base<vload> || id == Annex::Base<vstore> || id == Annex::Base<vumov>
        || id == Annex::Base<vins> || id == Annex::Base<vdupr> || id == Annex::Base<vicmp> || id == Annex::Base<vbsl>;
}

/// Is @p id generic in the lane count, so that `arm_isel.facts.vopcodes` names its opcodes?
inline bool is_vinsn(flags_t id) {
    return id == Annex::Base<fadd> || id == Annex::Base<fmadd> || id == Annex::Base<fmla> || id == Annex::Base<fsqrt>
        || id == Annex::Base<fabs> || id == Annex::Base<vlane> || id == Annex::Base<fsub> || id == Annex::Base<fmul>
        || id == Annex::Base<fdiv> || id == Annex::Base<fload> || id == Annex::Base<fstore> || id == Annex::Base<vdup>
        || id == Annex::Base<vzip1> || id == Annex::Base<vfcmp> || id == Annex::Base<pand> || id == Annex::Base<por>
        || id == Annex::Base<pxor> || id == Annex::Base<pandn> || id == Annex::Base<pnot> || id == Annex::Base<vblend>
        || id == Annex::Base<pbits> || id == Annex::Base<pfrombits> || id == Annex::Base<psxtl>
        || id == Annex::Base<puzp1> || is_ivinsn(id);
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

/// Is the literal @p lit the 12-bit immediate of `add`, `sub`, and `cmp`?
inline bool fits_imm(const Def* lit) { return Lit::as(lit) < 4096; }

} // namespace mim::plug::arm
