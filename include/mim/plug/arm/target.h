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

    bool is_mem_insn(const App* app) const final {
        return mach::Target::is_mem_insn(app) || Axm::isa<load>(app) || Axm::isa<store>(app) || Axm::isa<fload>(app)
            || Axm::isa<fstore>(app) || Axm::isa<vload>(app) || Axm::isa<vstore>(app);
    }

    /// A NEON `q` register; no SVE predicate registers, so a `mach.Pred` of several lanes lives in a `Vec` one.
    u64 vec_bits() const final { return 128; }
    bool has_preds() const final { return true; }
    bool has_ivecs() const final { return true; }
    bool traps_div() const final { return false; }
    /// `sqadd`, `uqadd`, `sqsub`, and `uqsub` on lanes of up to 32 bits.
    bool has_sat(core::sat id, bool, u64 bits) const final {
        return (id == core::sat::add || id == core::sat::sub) && bits <= 32;
    }
    /// In every mode, `fminnm`/`fmaxnm` are libm's `fmin`/`fmax` and IEEE 754-2019 `minimumNumber`/`maximumNumber`.
    /// `fmin`/`fmax` are IEEE 754-2019 `minimum`/`maximum`.
    bool has_extrema(math::extrema, std::optional<math::Mode>) const final { return true; }
    /// A load or store scales by its access size.
    bool scales(u64 c) const final { return c == 2 || c == 4 || c == 8 || c == 16; }

    size_t num_regs(Class cls) const final { return cls == Gpr ? Num_Regs : cls == Vec ? Num_Fpr : cls == Flags; }
    bool reserved(Class cls, size_t r) const final {
        return cls == Gpr ? arm::reserved(r) : cls == Vec && r == Fpr_Scratch;
    }
    bool caller_saved(Class cls, size_t r) const final {
        return cls == Gpr ? Caller_Saved[r] : cls != Vec || arm::caller_saved_fpr(r);
    }
    /// AAPCS64 preserves only the low 64 bits of `v8`–`v15`.
    bool saves_part(Class cls, size_t r, u64 bits) const final {
        return cls == Vec && bits > 64 && !caller_saved(cls, r);
    }
    size_t num_arg_regs(Class cls) const final {
        return cls == Gpr ? Arg_Regs.size() : cls == Vec ? Fpr_Arg_Regs.size() : 0;
    }
    size_t arg_reg(Class cls, size_t i) const final { return cls == Gpr ? Arg_Regs[i] : Fpr_Arg_Regs[i]; }
    size_t num_ret_regs(Class cls) const final { return num_arg_regs(cls); }
    /// `x0`, `x1` and, for a homogeneous aggregate, `d0` … `d3`.
    size_t num_c_ret_regs(Class cls) const final { return cls == Gpr ? 2 : cls == Vec ? 4 : 0; }
    size_t ret_reg(Class cls, size_t i) const final { return arg_reg(cls, i); }
    /// A homogeneous aggregate of up to four floats of one format, one per register, or any other aggregate of at most
    /// 16 bytes in 8-byte pieces in general-purpose registers.
    std::optional<fe::Vector<Piece>> pieces(const Def* type) const final;
    bool big_by_reference() const final { return true; }
    /// A large result goes through `x8`, which `mach.abi` does not support yet.
    bool sret_first_arg() const final { return false; }

    bool fits_imm(const Def* lit) const final { return arm::fits_imm(lit); }
    bool fits_mask(const Def* lit) const final { return arm::fits_mask(lit); }
    /// A float or vector literal that takes a load or a move through `x17`, unlike zeros, ones, and `fmov`'s
    /// immediates.
    bool holds(const Def* lit) const final {
        if (!mach::is_lit(lit) || cls(lit) != Vec || mach::is_idiom(lit)) return false;
        auto bits = Lit::isa<u64>(lit);
        return !bits || !is_fimm8(*bits, mach::width(lit->type()));
    }
    const Def* load_lit(const Def* lit) const final {
        auto& w = lit->world();
        return w.app(w.app(w.annex<fmov>(), lit->type()), lit);
    }

    bool is_removable(const App* insn) const final {
        return mach::Target::is_removable(insn) || Axm::isa<load>(insn) || Axm::isa<fload>(insn)
            || Axm::isa<vload>(insn);
    }
};

} // namespace mim::plug::arm
