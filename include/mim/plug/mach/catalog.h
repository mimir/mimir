#pragma once

#include <array>
#include <string_view>

#include <fe/enum.h>

#include <mim/util/types.h>

namespace mim::plug::mach {

/// What `llvm-mca --instruction-tables` reports for an instruction on one µarch; all `0` without a model of it.
struct Cost {
    u16 latency;
    u16 uops;
    u16 rthroughput; ///< Reciprocal throughput in hundredths of a cycle.

    constexpr bool known() const { return uops != 0 || latency != 0 || rthroughput != 0; }
};

enum class OpcodeFlags : u8 {
    None        = 0,
    Commutes    = 1 << 0,
    MayLoad     = 1 << 1,
    MayStore    = 1 << 2,
    SideEffects = 1 << 3,
    CodeGenOnly = 1 << 4,
};

} // namespace mim::plug::mach

#ifndef DOXYGEN
// clang-format off
template<> struct fe::is_bit_enum<mim::plug::mach::OpcodeFlags> : std::true_type {};
// clang-format on
#endif

namespace mim::plug::mach {

/// One opcode of an LLVM target as `scripts/td2cpp.py` writes it to a backend's `catalog.h`.
/// Operand lists, registers, and predicates are space-separated TableGen names.
template<size_t NumArchs>
struct Opcode {
    std::string_view name;
    std::string_view asm_string; ///< AT&T, with `$operand` placeholders.
    std::string_view outs;
    std::string_view ins;
    s8 tied; ///< The input the first output is tied to, or -1.
    OpcodeFlags flags;
    std::string_view defs; ///< Implicitly defined registers.
    std::string_view uses; ///< Implicitly used registers.
    std::string_view predicates;
    std::string_view
        assembles_to; ///< The opcode the assembler picks for `asm_string` if another, such as for a CodeGenOnly twin.
    u8 size;          ///< Encoding size in bytes; `0` if the assembler took no instance.
    std::array<Cost, NumArchs> costs;

    constexpr bool is(OpcodeFlags f) const { return fe::has_flag(flags, f); }
};

} // namespace mim::plug::mach
