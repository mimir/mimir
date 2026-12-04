#pragma once

#include <memory>
#include <vector>

#include <mim/phase.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Lowers the structs and arrays that a C function takes or returns by value to the pieces of Target::pieces().
/// A C function is an external or bodyless `Cn`; it takes a memory token, which threads the stack slot through which
/// an aggregate is taken apart and reassembled.
/// An external rebuilds its aggregate parameters from their pieces and returns through a wrapper of its return
/// continuation; a call of a C function does the converse.
/// A large aggregate goes by reference to a copy or, as a result, through a pointer that the caller passes first, if
/// the Target's ABI does so.
class Abi : public RWPhase {
public:
    Abi(World& world, flags_t annex, const Target& target)
        : RWPhase(world, annex)
        , target_(target) {}

    /// How a parameter of a C function, or a value it returns, is passed.
    struct Pass {
        enum Kind { Same, Split, Ref, Ret, Sret } kind = Same;
        const Def* type                                = nullptr; ///< The new type of the old parameter.
        fe::Vector<Target::Piece> pieces;                         ///< Split: the registers.
        std::vector<Pass> ret;                                    ///< Ret: how the continuation takes its values.
    };

private:
    const Def* rewrite_mut_Lam(Lam*) final;
    const Def* rewrite_imm_App(const App*) final;

    /// How the C function @p lam passes its parameters, or none if it takes no aggregate.
    const std::vector<Pass>* plan(Lam* lam);
    /// How the C ABI passes the values @p types; @p ret if they are results.
    std::vector<Pass> plan(Defs types, bool ret, const Def* at);
    /// The parameter types of what @p passes describe.
    DefVec lower(const std::vector<Pass>& passes);

    /// The stack slot of @p bytes after @p m.
    std::pair<const Def*, const Def*> slot(const Def*& m, u64 bytes);
    /// Stores the scalars of the aggregate @p val to @p p.
    const Def* store(const Def* m, const Def* p, const Def* val);
    /// Loads an aggregate of @p type from @p p.
    const Def* load(const Def*& m, const Def* p, const Def* type);
    /// The pieces of @p val, by way of a slot.
    DefVec split(const Def*& m, const Pass& pass, const Def* val);
    /// The value of the pieces @p pieces, by way of a slot.
    const Def* join(const Def*& m, const Pass& pass, Defs pieces);
    /// The pieces of the values @p vals that the return continuation @p ret takes; @p sret is the pointer of a large
    /// result.
    DefVec ret_args(const Pass& ret, Defs vals, const Def* sret);
    /// A continuation of the lowered type @p passes that rebuilds the values of the continuation @p k from their
    /// pieces;
    /// @p sret is the slot of a large result.
    Lam* unwrap(const std::vector<Pass>& passes, const Def* k, const Def* sret);

    /// A return continuation of an external with its lowered successor, how it is passed, and the pointer of a large
    /// result.
    struct RetTo {
        const Def* ret;
        const Pass* pass;
        const Def* sret;
    };

    const Target& target_;
    DefMap<RetTo> rets_;
    LamMap<std::unique_ptr<std::vector<Pass>>> plans_; ///< Behind a pointer, as plan() hands it out across rehashes.
};

} // namespace mim::plug::mach
