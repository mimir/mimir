#include "mim/plug/x86_isel/gen.h"

#include <mim/plug/mach/mach.h>
#include <mim/plug/x86/autogen.h>
#include <mim/plug/x86/insn.h>

#include "mim/plug/x86_isel/x86_isel.h"

namespace mim::plug::x86_isel {

using mach::rules::Want;

Gen::Gen(World& world, flags_t annex)
    : mach::Gen(world,
                annex,
                "x86",
                x86::Plugin_Id,
                "x86_isel",
                Plugin_Id,
                {
                    .addr     = Annex::base<addr>(),
                    .reg_imm  = Annex::base<reg_imm>(),
                    .reg_sh   = Annex::base<reg_sh>(),
                    .scaled   = Annex::base<scaled>(),
                    .zx       = Annex::base<zx>(),
                    .imm      = Annex::base<imm>(),
                    .lit      = Annex::base<mach::lit>(),
                    .commutes = Annex::base<commutes>(),
                    .formats  = Annex::base<formats>(),
                    .sizes    = Annex::base<sizes>(),
                    .facts    = Annex::base<x86_isel::facts>(),
                }) {}

u32 Gen::cost(const App* insn) const { return x86::insn::cost(insn); }

/// `x86.rm f (m, a, addr)` overwrites `a` if `f` overwrites its first operand.
std::optional<size_t> Gen::tied(const App* insn) const {
    if (!Axm::isa<x86::rm>(insn)) return mach::Gen::tied(insn);
    auto f = facts(x86::insn::op(insn));
    return f && f->tied == 0 ? std::optional<size_t>(1) : std::nullopt;
}

/// An `x86.Addr i` is a Base, an Index, or, for a dynamic `i`, either.
std::optional<Want> Gen::classify(const Def* type) const {
    if (auto addr = Axm::isa<x86::Addr>(type)) {
        auto i = Lit::isa(addr->arg());
        return !i ? Want::Addr : *i ? Want::Index : Want::Base;
    }
    return {};
}

} // namespace mim::plug::x86_isel
