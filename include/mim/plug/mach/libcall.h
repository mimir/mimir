#pragma once

#include <mim/phase/ds2cps.h>

namespace mim::plug::mach {

/// Turns each operation without a native instruction into a call of its C library function, e.g. `expf`, `strlen`, or
/// `malloc`. It runs before `mem.add_mem`, which threads the memory through the calls of the memory-free ones.
class LibCall : public DS2CPS {
public:
    using DS2CPS::DS2CPS;

private:
    const Def* rewrite_imm_App(const App*) final;
    /// The C function that computes the operation @p op with a result of @p type and its arity, or an empty name if @p
    /// op has an instruction or no such function.
    std::pair<std::string, size_t> libm(const App* op, const Def* type);
    /// Lifts @p app into a call of the C function @p name that takes @p args and the continuation of @p app's type.
    const Def* call(Sym name, const App* app, Defs args);

    fe::SymMap<DefMap<Lam*>> decls_;
};

} // namespace mim::plug::mach
