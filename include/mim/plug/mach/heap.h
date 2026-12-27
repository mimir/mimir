#pragma once

#include <optional>

#include "mim/plug/mach/escape.h"
#include "mim/plug/mach/lift.h"

namespace mim::plug::mach {

/// Moves the record of each continuation in Escape::heap() to the heap and the continuation out of its function.
/// The Lam that makes the record allocates it and fills it right before its jump, as nobody can throw before that.
/// The continuation becomes a closed one that never returns and loads what it uses from its record.
/// Nothing frees a record, since a continuation may run any number of times.
class Heap : public Lifter {
public:
    using Lifter::Lifter;

private:
    void start() final;
    void take(Lam*, Lam*) final;
    const Pi* lifted_type(Lam*) final;
    const Def* rewrite_imm_App(const App*) final;
    std::array<const Def*, 2> rewrite_filter_body(Lam*, Lam*) final;

    bool is_heap(Lam* lam) const { return escape_->heap().contains(lam); }
    /// The `cont k`.
    const Def* cont_of(Lam* k) { return old_world().call<cont>(0, k); }
    /// The types in the record of @p k: the code and what @p k uses.
    DefVec fields(Lam* k);
    /// From here on, @p m is the memory of @p old_lam.
    void thread(Lam* old_lam, const Def* m);

    std::optional<const Escape> escape_;
    LamMap<fe::Vector<Lam*>> conts_;       ///< Escape::maker() ↦ the continuations whose records it makes.
    LamMap<fe::Vector<const App*>> slots_; ///< Likewise for the `slot`s that a continuation uses.
    DefMap<const Def*> areas_;             ///< Each such `slot` ↦ its address.
    Lam* malloc_ = nullptr;
};

} // namespace mim::plug::mach
