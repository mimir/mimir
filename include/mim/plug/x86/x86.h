#pragma once

#include <array>

#include <mim/plug/core/core.h>
#include <mim/plug/mach/mach.h>
#include <mim/plug/mem/mem.h>

#include "mim/plug/x86/autogen.h"

namespace mim::plug::x86 {

using mach::encoding;
using mach::reg_width;

constexpr size_t Num_Regs = Annex::num<reg>();
constexpr size_t Num_Xmm  = Annex::num<xmm>();
constexpr size_t Num_Mask = Annex::num<kreg>();

/// System V AMD64 ABI.
// clang-format off
constexpr std::array<size_t, 6> Arg_Regs = {
    encoding(reg::rdi), encoding(reg::rsi), encoding(reg::rdx),
    encoding(reg::rcx), encoding(reg::r8),  encoding(reg::r9),
};
// clang-format on
constexpr std::array<bool, Num_Regs> Caller_Saved = {1, 1, 1, 0, 0, 0, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0};
constexpr bool reserved(size_t r) { return r == encoding(reg::rsp) || r == encoding(reg::rbp); }

inline bool fits_i32(s64 x) { return INT32_MIN <= x && x <= INT32_MAX; }

/// Does the literal @p val fit a sign-extended 32-bit immediate, if it is an `Idx size`?
inline bool fits_imm(std::optional<nat_t> size, nat_t val) {
    return (size && reg_width(*size) < 64) || fits_i32(s64(val));
}

/// Is @p id a two-address instruction on vectors of integers, which VEX unties?
inline bool is_ivalu(flags_t id) {
    return id == Annex::Base<vadd> || id == Annex::Base<vsub> || id == Annex::Base<vmul> || id == Annex::Base<vadds>
        || id == Annex::Base<vaddus> || id == Annex::Base<vsubs> || id == Annex::Base<vsubus> || id == Annex::Base<vand>
        || id == Annex::Base<vor> || id == Annex::Base<vxor> || id == Annex::Base<vandn> || id == Annex::Base<vmins>
        || id == Annex::Base<vminu> || id == Annex::Base<vmaxs> || id == Annex::Base<vmaxu> || id == Annex::Base<vshl>
        || id == Annex::Base<vshr> || id == Annex::Base<vsar> || id == Annex::Base<vshlv> || id == Annex::Base<vshrv>
        || id == Annex::Base<vsarv> || id == Annex::Base<vshlx> || id == Annex::Base<vshrx> || id == Annex::Base<vsarx>
        || id == Annex::Base<vinsert>;
}

/// Does @p id take a single operand, which may be a vector, whose lanes are no operands of their own?
inline bool is_unary(flags_t id) {
    return id == Annex::Base<fabs> || id == Annex::Base<fsqrt> || id == Annex::Base<vflip> || id == Annex::Base<pnot>;
}

/// Is @p id an instruction on vectors of integers, whose opcodes `x86_isel.facts.vopcodes` names?
inline bool is_ivinsn(flags_t id) {
    return is_ivalu(id) || id == Annex::Base<vload> || id == Annex::Base<vstore> || id == Annex::Base<vlane0>
        || id == Annex::Base<vextract> || id == Annex::Base<vmovd> || id == Annex::Base<iextract>
        || id == Annex::Base<iinsert> || id == Annex::Base<ibcast> || id == Annex::Base<pcmpeq>
        || id == Annex::Base<pcmpgt> || id == Annex::Base<vflip> || id == Annex::Base<iblendv>
        || id == Annex::Base<kicmp> || id == Annex::Base<kicmpu> || id == Annex::Base<iblendm>;
}

/// Is @p id generic in the lane count, so that `x86_isel.facts.vopcodes` names its opcodes?
inline bool is_vinsn(flags_t id) {
    return id == Annex::Base<fadd> || id == Annex::Base<fma> || id == Annex::Base<fsqrt> || id == Annex::Base<fabs>
        || id == Annex::Base<fsub> || id == Annex::Base<fmul> || id == Annex::Base<fdiv> || id == Annex::Base<fload>
        || id == Annex::Base<fstore> || id == Annex::Base<funpckl> || id == Annex::Base<fmovlh>
        || id == Annex::Base<pshufd> || id == Annex::Base<fextract> || id == Annex::Base<finsert>
        || id == Annex::Base<fbcast> || id == Annex::Base<fcmpp> || id == Annex::Base<pand> || id == Annex::Base<por>
        || id == Annex::Base<pxor> || id == Annex::Base<pandn> || id == Annex::Base<movmsk> || id == Annex::Base<blendv>
        || id == Annex::Base<pmovsx> || id == Annex::Base<shufps> || id == Annex::Base<permpd>
        || id == Annex::Base<pfrombits> || id == Annex::Base<kcmp> || id == Annex::Base<blendm>
        || id == Annex::Base<kfload> || id == Annex::Base<kfloadz> || id == Annex::Base<kfstore>
        || id == Annex::Base<pnot> || id == Annex::Base<packss> || is_ivinsn(id);
}

/// The operation `f` of the memory form `x86.rm f`, `x86.rm1 f`, or `x86.mr f` @p app.
inline flags_t op(const App* app) { return std::get<0>(Axm::get(app->callee()->as<App>()->arg()))->base(); }

/// Does the literal @p lit fit a sign-extended 32-bit immediate?
inline bool fits_imm(const Def* lit) { return fits_imm(Idx::isa_lit(lit->type()), *Lit::isa(lit)); }

} // namespace mim::plug::x86
