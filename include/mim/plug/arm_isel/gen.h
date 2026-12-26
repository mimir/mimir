#pragma once

#include <mim/plug/mach_isel/gen.h>

namespace mim::plug::arm_isel {

/// Writes the closed rules among the annexes of this plugin as the C++ matchers and builders of mim::plug::arm::rules.
class Gen : public mach_isel::Gen {
public:
    Gen(World& world, flags_t annex);

    std::optional<u32> cost(const App* insn, size_t arch, const DefSet& imms) const final;
    Catalog catalog() const final;
};

} // namespace mim::plug::arm_isel
