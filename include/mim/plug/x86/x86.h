#pragma once

#include <array>

#include <mim/plug/core/core.h>
#include <mim/plug/mach/mach.h>
#include <mim/plug/mem/mem.h>

#include "mim/plug/x86/autogen.h"

namespace mim::plug::x86 {

using mach::encoding;

constexpr size_t Num_Regs = Annex::num<reg>();
constexpr size_t Num_Xmm  = Annex::num<xmm>();

/// System V AMD64 ABI.
// clang-format off
constexpr std::array<size_t, 6> Arg_Regs = {
    encoding(reg::rdi), encoding(reg::rsi), encoding(reg::rdx),
    encoding(reg::rcx), encoding(reg::r8),  encoding(reg::r9),
};
// clang-format on
constexpr std::array<bool, Num_Regs> Caller_Saved = {1, 1, 1, 0, 0, 0, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0};
constexpr bool reserved(size_t r) { return r == encoding(reg::rsp) || r == encoding(reg::rbp); }

/// Width of the register holding an `Idx size`.
inline nat_t reg_width(nat_t size) { return std::bit_ceil(std::max<nat_t>(Idx::size2bitwidth(size), 8)); }

inline bool fits_i32(s64 x) { return INT32_MIN <= x && x <= INT32_MAX; }

/// Does the literal @p val fit a sign-extended 32-bit immediate, if it is an `Idx size`?
inline bool fits_imm(std::optional<nat_t> size, nat_t val) {
    return (size && reg_width(*size) < 64) || fits_i32(s64(val));
}

/// Does the literal @p lit fit a sign-extended 32-bit immediate?
inline bool fits_imm(const Def* lit) { return fits_imm(Idx::isa_lit(lit->type()), *Lit::isa(lit)); }

} // namespace mim::plug::x86
