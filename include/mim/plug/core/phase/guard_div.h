#pragma once

#include <mim/phase.h>

#include "mim/plug/core/core.h"

namespace mim::plug::core::phase {

/// Guards each scalar core.divnz by core::guard_div, which a backend runs whose division is undefined where core.divnz
/// is ⊥.
class GuardDiv : public RWPhase {
public:
    GuardDiv(World& world)
        : RWPhase(world, "guard_div") {}

protected:
    const Def* rewrite_imm_App(const App* app) override {
        if (auto div = Axm::isa<divnz>(app); div && Idx::isa(app->type())) {
            auto [a, b] = div->args<2>([this](const Def* def) { return rewrite(def); });
            return guard_div(new_world(), div.id(), a, b);
        }
        return RWPhase::rewrite_imm_App(app);
    }
};

} // namespace mim::plug::core::phase
