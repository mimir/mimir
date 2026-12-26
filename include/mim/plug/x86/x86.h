#pragma once

#include <algorithm>
#include <format>
#include <string>

#include <mim/plug/core/core.h>
#include <mim/plug/mach/catalog.h>
#include <mim/plug/mach/mach.h>
#include <mim/plug/mem/mem.h>

#include "mim/plug/x86/autogen.h"

namespace mim::plug::x86 {

using mach::encoding;
using mach::reg_width;

inline bool fits_i32(s64 x) { return INT32_MIN <= x && x <= INT32_MAX; }

/// Does the literal @p val fit a sign-extended 32-bit immediate, if it is an `Idx size`?
inline bool fits_imm(std::optional<nat_t> size, nat_t val) {
    return (size && reg_width(*size) < 64) || fits_i32(s64(val));
}

/// The VEX twin `V<name>` of the legacy SSE opcode @p op in @p catalog, if any.
inline const mach::Opcode* vex_twin(fe::View<mach::Opcode> catalog, const mach::Opcode& op) {
    if (!op.predicates.contains("SSE")) return nullptr;
    return mach::lookup(catalog, std::format("V{}", op.name));
}

/// Is @p app the memory form `x86.rm f` or `x86.rrm f`?
inline bool is_rm_form(const App* app) { return Axm::isa<rm>(app) || Axm::isa<rrm>(app); }

/// The operation `f` of the memory form `x86.rm f`, `x86.rrm f`, `x86.rm1 f`, or `x86.mr f` @p app.
inline flags_t op(const App* app) { return std::get<0>(Axm::get(app->decurry()->arg()))->base(); }

/// Is @p app a memory form, whose operation `f` decides its flags?
inline bool is_mem_form(const App* app) { return is_rm_form(app) || Axm::isa<rm1>(app) || Axm::isa<mr>(app); }

/// The operand that the memory form @p app overwrites if its operation overwrites operand @p tied:
/// `a` of `rm f (m, a, addr)` and `rrm f (m, a, b, addr)` if `f` overwrites its first operand.
inline std::optional<size_t> mem_tied(const App* app, std::optional<size_t> tied) {
    return is_rm_form(app) && tied == 0 ? std::optional<size_t>(1) : std::nullopt;
}

/// The form of the opcode of `x86.rm1 op` that extends to @p w bits; `movsx` writes at least 32, since an 8- or 16-bit
/// write would merge with the stale upper bits.
inline std::string rm1_form(flags_t op, u64 w) {
    return std::format("rm{}", op == Annex::Base<movsx> ? std::max<u64>(w, 32) : w);
}

/// Does the literal @p lit fit a sign-extended 32-bit immediate?
inline bool fits_imm(const Def* lit) { return fits_imm(Idx::isa_lit(lit->type()), Lit::as(lit)); }

} // namespace mim::plug::x86
