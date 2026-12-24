#pragma once

#include <mim/plug/vec/phase/branch_lanes.h>

namespace mim::plug::mach {

/// Turns each operation without a native instruction into a call of its C library function, e.g. `expf`, `strlen`, or
/// `malloc`, and each `vec.pmzip` without one into its lanes. It runs before `mem.add_mem`, which threads the memory
/// through the calls of the memory-free ones.
class LibCall : public vec::BranchLanes {
public:
    using vec::BranchLanes::BranchLanes;

private:
    const Def* rewrite_imm_App(const App*) final;
    /// The C function that computes the operation @p op with a result of @p type and its arity, or an empty name if @p
    /// op has an instruction or no such function.
    std::pair<std::string, size_t> libm(const App* op, const Def* type);
    /// The old_world() @p zip of `mem.load` or `mem.store` over consecutive pointers as one `mach.mload` or
    /// `mach.mstore` per register, unmasked if all lanes run, or `nullptr` if the Target has none.
    const Def* move(Axm::IsA<vec::pmzip, App> zip);
    /// The old_world() @p zip of `mem.load` or `mem.store` as `mach.gather`s or `mach.scatter`s, one per register, or
    /// `nullptr` if the Target has none that pays off.
    const Def* gather(Axm::IsA<vec::pmzip, App> zip);
    /// Lifts @p app into a call of the C function @p name that takes @p args and the continuation of @p app's type.
    const Def* call(Sym name, const App* app, Defs args);

    fe::SymMap<DefMap<Lam*>> decls_;
};

} // namespace mim::plug::mach
