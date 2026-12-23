#pragma once

#include <memory>

#include <mim/phase.h>

namespace mim::plug::ll::phase {

/// Lowers the structs and arrays that a C function takes or returns by value to the types to which clang coerces them.
/// A C function is an external or bodyless `Cn` with a memory token.
/// It takes such an aggregate as one or several scalars, an `ll.Array`, an `ll.ByVal`, or an `ll.ByRef`, and its body
/// and its calls convert by `core.bitcast`. Any other use of a C function than as a callee goes through a wrapper of
/// the original type. An aggregate that contains a pointer stays, since a curried group of tensors is one, whose C side
/// takes the pointers one by one. The result stays if there are several.
class Abi : public RWPhase {
public:
    /// How C passes aggregates.
    enum class Kind {
        none,    ///< As LLVM does, which is no C ABI.
        sysv,    ///< x86-64 but Windows.
        aapcs64, ///< AArch64.
        win64,   ///< x86-64 Windows.
    };

    Abi(World&, flags_t annex);

private:
    /// The signature of a C function.
    /// `mem.scalarize` keeps the parameters of a function that is used as a value in a tuple with the memory token,
    /// which this counts one by one.
    struct Sig {
        fe::Vector<size_t> groups; ///< How many parameters each component of the old domain holds.
        DefVec types;              ///< The type of each old parameter, free of the others.
        fe::Vector<DefVec> params; ///< The types that pass it instead.
        const Def* ret = nullptr;  ///< The new type of the return continuation, if there is one.
    };

    void start() final;
    void rewrite_external(Def*) final;
    const Def* rewrite_mut_Lam(Lam*) final;
    const Def* rewrite_imm_App(const App*) final;

    /// The registers for arguments that are left; only SysV decides by them.
    struct Regs {
        size_t gpr, vec;
    };
    /// The types that pass a value of @p type; several only for an argument on SysV.
    DefVec pass(const Def* type, Regs&, bool ret);
    /// The new signature of @p lam or `nullptr` if it takes and returns no aggregate.
    const Sig* sig(Lam* lam);
    /// The successor of the C function @p lam, which has a sig().
    Lam* c_fun(Lam* lam);
    /// Calls c_fun() of @p lam with the new values @p groups of the components of the old domain.
    const Def* call(Lam* lam, Defs groups);
    /// Jumps to the return continuation @p ret of a new type with the values @p args of the old one.
    const Def* jump(const Def* ret, Defs args);

    /// The return continuation @p ret as one of type @p type.
    const Def* adapt(const Def* type, const Def* ret);

    Kind kind_;
    LamMap<std::unique_ptr<Sig>> sigs_; ///< Behind a pointer, as sig() hands it out across rehashes.
    LamMap<Lam*> funs_;
    DefMap<const Def*> rets_; ///< The old return continuation of a C function to the new one.
};

} // namespace mim::plug::ll::phase
