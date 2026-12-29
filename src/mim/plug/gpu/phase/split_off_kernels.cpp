#include "mim/plug/gpu/phase/split_off_kernels.h"

namespace mim::plug::gpu::phase {

void SplitOffKernels::start() {
    visit_old([this](const Def* def) {
        if (auto launch = Axm::isa<gpu::launch>(def))
            if (auto lam = launch->decurry()->decurry()->arg()->isa_mut<Lam>()) kernels_.emplace(lam);
    });
    if (kernels_.empty()) return;

    auto device = RWPhase(old_world(), "split_off_kernels_device");
    // A kernel's name becomes its external symbol, so gid-suffix it: two kernels may share a name.
    for (auto kernel : kernels_)
        device.rewrite(kernel)->as_mut<Lam>()->set<true>(kernel->unique_name())->externalize();

    RWPhase::start();
    swap(new_world(), device.new_world());
}

const Def* SplitOffKernels::rewrite_mut_Lam(Lam* old_lam) {
    if (kernels_.contains(old_lam))
        return map(old_lam, new_world().mut_lam(rewrite(old_lam->type())->as<Pi>())->set<true>(old_lam->unique_name()));
    return RWPhase::rewrite_mut_Lam(old_lam);
}

} // namespace mim::plug::gpu::phase
