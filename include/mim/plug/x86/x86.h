#pragma once

#include <array>
#include <format>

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
inline flags_t op(const App* app) { return std::get<0>(Axm::get(app->callee()->as<App>()->arg()))->base(); }

/// Does the literal @p lit fit a sign-extended 32-bit immediate?
inline bool fits_imm(const Def* lit) { return fits_imm(Idx::isa_lit(lit->type()), *Lit::isa(lit)); }

} // namespace mim::plug::x86
