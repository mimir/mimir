#pragma once

#include <memory>

#include <mim/nest.h>
#include <mim/use.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// Finds the continuations that are values and may be needed when the frame of their function is gone.
/// A value *escapes* if it is stored, returned, thrown, or passed to C or an unknown function, or if a continuation
/// uses it that escapes; anything else only hands it down to functions that are done before its own function is.
class Escape {
public:
    explicit Escape(World& world);

    /// @name Results
    ///@{
    /// The continuations whose record must not lie in the frame:
    /// * one that escapes, unless its record is made once per frame and it leaves its function only by a return to C;
    /// * one that the next iteration of a loop gets, which makes another record;
    /// * one of a function that never returns, or of another such continuation, as nothing would pop the frame.
    const LamSet& heap() const { return heap_; }
    /// The functions whose return continuation escapes and whose callers can pass it as a value.
    const LamSet& reified() const { return reified_; }
    /// The `slot`s whose address a heap() continuation uses.
    const DefSet& slots() const { return slots_; }
    /// What each heap() continuation uses but does not define, and likewise each block that several of them share.
    /// It may contain the return continuation of a function that is not reified().
    const LamMap<DefVec>& free() const { return free_; }
    ///@}

    /// @name Helpers
    ///@{
    /// The innermost Lam around all uses of the continuation @p k, which makes its record.
    Lam* maker(Lam* k) const;
    /// The Lam that has the `slot` @p app on its memory chain.
    static Lam* maker(const App* app);
    /// The `k` of `cont k` if it is open.
    static Lam* isa_cont(const Def*);
    /// The return continuation to which @p k, the `k` of a `cont k`, does nothing but pass on its arguments.
    static const Def* isa_ret(Lam* k);
    ///@}

private:
    /// Why a record must not lie in the frame.
    enum Why {
        Escapes, ///< It is needed after the frame is gone.
        Loops,   ///< It is needed after its maker() ran again.
        Num_Whys,
    };

    /// The mutables and records that a Lam mentions in its own body.
    struct Refs {
        LamSet lams; ///< Those it jumps to or passes as a return continuation.
        LamSet conts;
        DefVec stored; ///< The values that it stores.
    };

    bool add(auto& set, const auto& x) { return set.emplace(x).second && (todo_ = true); }
    const Nest::Node* node(Lam* lam) const { return fe::assert_lookup(nodes_, lam); }
    /// Is @p node below @p lam or that of @p lam?
    static bool is_below(const Nest::Node* node, Lam* lam);
    bool is_header(Lam* lam) const { return node(lam)->in_loop(node(lam)); }
    /// The innermost function, continuation on the heap, or shared block around @p lam.
    Lam* owner(Lam* lam) const;
    /// The function around @p lam that returns, if any.
    Lam* function(Lam* lam) const;
    bool returns(Lam* lam) const { return Pi::isa_returning(lam->type()) && !reified_.contains(lam); }
    /// Do we know all callers of the function @p lam, which returns?
    bool can_reify(Lam* lam) const { return lam->is_rewritable() && !lam->is_external() && uses_.is_known(lam); }

    void refs(Lam* lam);
    /// Everything that may flow into @p def is needed because of @p why.
    void mark(const Def* def, Why why);
    /// Marks the arguments of the jump at the end of @p lam.
    void visit(Lam* lam);
    /// Does @p lam, a Lam of the function @p fun or that function, end in nothing but a return from @p fun?
    /// We trust a C function to return or to throw to what it gets.
    bool only_returns(Lam* lam, Lam* fun) const;
    bool needs_heap(Lam* k) const;
    /// Finds the blocks that @p lam mentions but does not own.
    void share(Lam* lam);
    DefVec collect(Lam* lam) const;

    UseMap uses_;
    fe::Vector<std::unique_ptr<const Nest>> nests_; ///< The late one of each closed Lam.
    LamMap<const Nest::Node*> nodes_;
    LamMap<Refs> refs_;
    fe::Vector<Lam*> lams_; ///< In the order of refs_, which grows no further.
    bool todo_ = false;

    std::array<DefSet, Num_Whys> marked_; ///< Parameters, and Lams whose address is meant.
    LamSet conts_;                        ///< The `k` of each `cont k`, and what a reified() function returns to.
    LamSet leaves_;                       ///< The functions that may end other than by returning.
    LamSet heap_, reified_;
    DefSet slots_;
    LamMap<DefVec> free_;
    mutable LamMap<Vars> scopes_;
    Vars scope(Lam* lam) const;
};

} // namespace mim::plug::mach
