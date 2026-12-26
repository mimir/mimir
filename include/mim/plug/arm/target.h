#pragma once

#include <mim/plug/mach/target.h>

#include "mim/plug/arm/arm.h"

namespace mim::plug::arm {

/// The machine facts of the AArch64 backend; the ABI is AAPCS64.
class Target : public mach::Target {
public:
    explicit Target(Driver& driver);

    /// The hardware encoding pairs each condition code with its negation in bit 0.
    size_t negate_cc(size_t c) const final { return c ^ 1; }
    static_assert((Annex::flags2sub(Annex::flags(cc::ge)) ^ 1) == Annex::flags2sub(Annex::flags(cc::lt)));

    /// The catalog µarch closest to the host's: Apple's cores, or by the part number in `/proc/cpuinfo`; `generic` for
    /// any other AArch64 host.
    std::optional<std::string_view> host_arch() const final;

    /// A homogeneous aggregate of up to four floats of one format, one per register, or any other aggregate of at most
    /// 16 bytes in 8-byte pieces in general-purpose registers.
    std::optional<fe::Vector<Piece>> pieces(const Def* type) const final;

    bool fits_imm(const Def* lit) const final { return arm::fits_imm(lit); }
    bool fits_mask(const Def* lit) const final { return arm::fits_mask(lit); }
    /// A float or vector literal that takes a load or a move through `x17`, unlike zeros, ones, and `fmov`'s
    /// immediates.
    bool holds(const Def* lit) const final {
        if (!mach::Target::holds(lit)) return false;
        auto bits = Lit::isa<u64>(lit);
        return !bits || !is_fimm8(*bits, mach::width(lit->type()));
    }
    const Def* load_lit(const Def* lit) const final { return lit->world().call<fmov>(lit); }
};

/// Registers the `arm.emit` Phase, which writes AArch64 syntax; see mach::AsmEmit for the output file.
void reg_emit(Flags2Phases& phases);

} // namespace mim::plug::arm
