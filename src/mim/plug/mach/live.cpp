#include <print>

#include "mim/plug/mach/liveness.h"
#include "mim/plug/mach/regalloc.h"

namespace mim::plug::mach {

namespace {

std::string str(const DefVec& values) { return std::format("{}", fe::Join(values, ", ")); }

} // namespace

void Live::visit(Lam* fun) {
    auto out  = Out(std::string(arg_value(target_args(), "live").value_or("-")));
    auto& os  = *out.os();
    auto live = Liveness(target(), fun);
    std::println(os, "fun {}", fun);
    for (const auto& block : live.blocks())
        std::println(os, "  {}: params {{{}}} in {{{}}} out {{{}}} max {} fpr {} flags {}", block.lam,
                     str(block.params), str(live.sorted(block.live_in)), str(live.sorted(block.live_out)),
                     block.max_live[Liveness::Gpr], block.max_live[Liveness::Vec], block.max_live[Liveness::Flags]);
}

} // namespace mim::plug::mach
