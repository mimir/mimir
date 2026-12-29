#pragma once

#include <memory>
#include <vector>

#include <mim/phase.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Lowers the structs and arrays that a C function takes or returns by value to the pieces of Target::pieces().
/// A C function is an external, bodyless, or unknown `Cn`.
/// It takes a memory token, which threads the stack slot through which an aggregate is taken apart and reassembled,
/// unless each piece is exactly one scalar.
/// An external rebuilds its aggregate parameters from their pieces and returns through a wrapper of its return
/// continuation; a call of a C function does the converse.
/// A large aggregate goes by reference to a copy or on the stack as a `mach.Stk`, or, as a result, through a pointer
/// that the caller passes first, as the Target's ABI does.
/// Several results that do not fit into the registers are the fields of one large struct.
/// Any other function or continuation takes a parameter that needs several registers, such as a vector that
/// mach::Legalize split, as one parameter per register, which liveness, spilling, and coloring see as values.
class Abi : public RWPhase {
public:
    Abi(World& world, flags_t annex, const Target& target)
        : RWPhase(world, annex)
        , target_(target) {}

    /// How a parameter of a C function, or a value it returns, is passed.
    struct Pass {
        enum Kind { Same, Split, Ref, Stack, Ret, Sret, Field } kind = Same;
        const Def* type                                              = nullptr; ///< The new type of the old parameter.
        u64 offset = 0;                   ///< Field: where the struct whose first field is the Sret holds the value.
        fe::Vector<Target::Piece> pieces; ///< Split: the registers.
        fe::Vector<core::Leaf> scalars;   ///< Split: what they hold.
        size_t num_taken = 0;             ///< Stack: the registers for a piece that it takes nonetheless.
        std::vector<Pass> ret;            ///< Ret: how the continuation takes its values.
    };

private:
    const Def* rewrite_mut_Lam(Lam*) final;
    const Def* rewrite_imm_App(const App*) final;

    /// Is @p def of the old World a C function or the return continuation of one?
    bool is_c(const Def* def) const;
    /// Does a parameter of the rewritten @p type need several registers?
    bool splits(const Def* type) const;
    /// Appends the types of the registers that pass a value of the rewritten @p type to @p res.
    void flatten(const Def* type, DefVec& res);
    /// The values in the registers that pass the rewritten @p args.
    DefVec flatten_vals(Defs args) const;

    /// How the C function @p callee, a Lam or an address, passes its parameters, or none if it takes no aggregate.
    const std::vector<Pass>* plan(const Def* callee);
    /// How the C ABI passes the values @p types; @p ret if they are results.
    std::vector<Pass> plan(Defs types, bool ret, const Def* at);
    /// Turns each Split among the parameters @p passes whose pieces do not all get a register into a Stack.
    void to_stack(std::vector<Pass>& passes);
    /// Do the registers of the C ABI hold the results that @p ret describes?
    bool fits(fe::View<Pass> ret);
    /// The parameter types of what @p passes describe.
    DefVec lower(fe::View<Pass> passes);

    /// The address of a stack slot of @p bytes after @p m.
    const Def* slot(const Def*& m, u64 bytes);
    /// The type of the address of a large result, see Target::sret_reg.
    const Def* sret_type();
    /// The `mach.Stk` that passes a value of @p type.
    const Def* stk(const Def* type);
    /// `put`s the words of the aggregates that @p slots hold after @p m, for their `mach.Stk` arguments in @p args.
    const Def* put_stack(const Def* m, Defs args, fe::View<std::pair<size_t, const Def*>> slots);
    /// The pieces of @p val; only one that holds several scalars goes through a slot().
    DefVec split(const Def*& m, const Pass& pass, const Def* val);
    /// The value of the pieces @p pieces; only one that holds several scalars goes through a slot().
    const Def* join(const Def*& m, const Pass& pass, Defs pieces);
    /// The pieces of the values @p vals that the return continuation @p ret takes; @p sret is the pointer of a large
    /// result.
    DefVec ret_args(const Pass& ret, Defs vals, const Def* sret);
    /// The values that @p lam takes as @p passes describe; @p sret is the pointer of a large result.
    /// A return continuation among them is that of the C function @p old.
    DefVec values(fe::View<Pass> passes, Lam* lam, const Def* sret, Lam* old = nullptr);
    /// A continuation of the lowered type @p passes that rebuilds the values of the continuation @p k, rewritten from
    /// @p old_k, from their pieces; @p sret is the slot of a large result.
    Lam* unwrap(fe::View<Pass> passes, const Def* old_k, const Def* k, const Def* sret);

    /// A return continuation of an external with its lowered successor, how it is passed, and the pointer of a large
    /// result.
    struct RetTo {
        const Def* ret;
        const Pass* pass;
        const Def* sret;
    };

    const Target& target_;
    DefMap<RetTo> rets_;
    LamSet unknown_; ///< The Lams whose address the program takes, so `compile.eta_conv` left no call that names them.
    DefMap<std::unique_ptr<std::vector<Pass>>> plans_; ///< Behind a pointer, as plan() hands it out across rehashes.
};

} // namespace mim::plug::mach
