#pragma once

#include <optional>

#include "mim/plug/mach/escape.h"
#include "mim/plug/mach/lift.h"

namespace mim::plug::mach {

/// Turns each function whose return continuation escapes into one that never returns and takes it by its address.
/// So a call of it becomes a jump with the address of what comes after it, and no frame waits for the function.
/// This is a selective CPS conversion: it goes on through the callers up to the first that C may call.
class Reify : public Lifter {
public:
    using Lifter::Lifter;

private:
    void start() final;
    const Def* rewrite_imm_App(const App*) final;
    const Def* rewrite_mut_Lam(Lam*) final;
    std::array<const Def*, 2> rewrite_filter_body(Lam*, Lam*) final;

    bool is_reified(Lam* lam) const { return escape_->reified().contains(lam); }

    std::optional<const Escape> escape_;
};

} // namespace mim::plug::mach
