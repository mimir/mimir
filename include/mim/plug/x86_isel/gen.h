#pragma once

#include <mim/plug/mach/gen.h>

namespace mim::plug::x86_isel {

/// Writes the closed rules among the annexes of this plugin as the C++ matchers and builders of mim::plug::x86::rules.
class Gen : public mach::Gen {
public:
    Gen(World& world, flags_t annex);

    std::optional<u32> cost(const App* insn, size_t arch, const DefSet& imms) const final;
    std::optional<size_t> tied(const App* insn) const final;
    Catalog catalog() const final;
    bool is_reg(u8 reg, std::string_view llvm) const final;
    const mach::Opcode* twin(const mach::Opcode& op) const final;
    flags_t tie(const App* insn) const final;
    bool reads_pool(flags_t base, std::string_view names) const final;
};

} // namespace mim::plug::x86_isel
