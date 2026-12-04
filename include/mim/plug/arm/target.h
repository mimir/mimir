#pragma once

#include <mim/plug/mach/target.h>

#include "mim/plug/arm/arm.h"

namespace mim::plug::arm {

/// The machine facts of the AArch64 backend; the ABI is AAPCS64.
class Target : public mach::Target {
public:
    Target(Driver& driver, fe::View<std::string_view> archs)
        : mach::Target(driver, "arm", Plugin_Id, archs) {}

    /// The hardware encoding pairs each condition code with its negation in bit 0.
    size_t negate_cc(size_t c) const final { return c ^ 1; }
    static_assert((Annex::flags2sub(Annex::flags(cc::ge)) ^ 1) == Annex::flags2sub(Annex::flags(cc::lt)));

    /// The catalog µarch closest to the host's: Apple's cores, or by the part number in `/proc/cpuinfo`; `generic` for
    /// any other AArch64 host.
    std::optional<std::string_view> host_arch() const final;

    bool is_mem_insn(const App* app) const final {
        return mach::Target::is_mem_insn(app) || Axm::isa<load>(app) || Axm::isa<store>(app) || Axm::isa<fload>(app)
            || Axm::isa<fstore>(app);
    }

    /// No SVE predicate registers yet.
    size_t num_regs(Class cls) const final { return cls == Gpr ? Num_Regs : cls == Vec ? Num_Fpr : cls == Flags; }
    bool reserved(Class cls, size_t r) const final {
        return cls == Gpr ? arm::reserved(r) : cls == Vec && r == Fpr_Scratch;
    }
    bool caller_saved(Class cls, size_t r) const final {
        return cls == Gpr ? Caller_Saved[r] : cls != Vec || arm::caller_saved_fpr(r);
    }
    size_t num_arg_regs(Class cls) const final {
        return cls == Gpr ? Arg_Regs.size() : cls == Vec ? Fpr_Arg_Regs.size() : 0;
    }
    size_t arg_reg(Class cls, size_t i) const final { return cls == Gpr ? Arg_Regs[i] : Fpr_Arg_Regs[i]; }
    size_t num_ret_regs(Class cls) const final { return cls == Gpr ? 2 : cls == Vec ? 4 : 0; }
    size_t ret_reg(Class cls, size_t i) const final { return (cls == Gpr ? Ret_Reg : Ret_Fpr) + i; }
    /// A homogeneous aggregate of up to four floats of one format, one per register, or any other aggregate of at most
    /// 16 bytes in 8-byte pieces in general-purpose registers.
    std::optional<fe::Vector<Piece>> pieces(const Def* type) const final;
    bool big_by_reference() const final { return true; }
    /// A large result goes through `x8`, which `mach.abi` does not support yet.
    bool sret_first_arg() const final { return false; }

    bool fits_imm(const Def* lit) const final { return arm::fits_imm(lit); }
    bool fits_mask(const Def* lit) const final { return arm::fits_mask(lit); }

    /// Every instruction but a flag setter leaves the flags alone (`keeps_flags` of `insn_table.h`), and `trunc` is
    /// tied.
    mach::Constraint constraint(const App* insn) const final;

    bool is_removable(const App* insn) const final {
        return mach::Target::is_removable(insn) || Axm::isa<load>(insn) || Axm::isa<fload>(insn);
    }
};

} // namespace mim::plug::arm
