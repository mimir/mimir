#include "mim/plug/gpu/phase/split_apply.h"

namespace mim::plug::gpu::phase {

// run extendable pipelines as a phase inspired by optimize.cpp
static void run_stage(World& world, flags_t annex) {
    if (auto phase = Phase::create(world.annex(annex)->as<Lam>()->body())) phase->run();
}

void SplitApply::start() {
    split_phase.run();
    swap(old_world(), split_phase.old_world());
    swap(new_world(), split_phase.new_world());

    run_stage(old_world(), Annex::base<gpu::host_specific_phases>());
    run_stage(new_world(), Annex::base<gpu::device_specific_phases>());
}

} // namespace mim::plug::gpu::phase
