#pragma once

#include <mim/plug/mach/target.h>

#include "mim/plug/x86/x86.h"

namespace mim::plug::x86 {

/// The machine facts of the x86-64 backend; the ABI is System V AMD64.
class Target : public mach::Target {
public:
    explicit Target(Driver& driver);

    /// The hardware encoding pairs each condition code with its negation in bit 0.
    size_t negate_cc(size_t c) const final { return c ^ 1; }
    static_assert((Annex::flags2sub(Annex::flags(cc::l)) ^ 1) == Annex::flags2sub(Annex::flags(cc::ge)));

    bool is_mem_insn(const App* app) const final;
    /// The widest vector of arch()'s ISA, or `-X x86:vec=` if narrower.
    u64 vec_bits() const final {
        if (!vec_bits_) vec_bits_ = find_vec_bits();
        return *vec_bits_;
    }
    /// Is every instruction in a `Vec` register VEX-encoded, as AVX allows, so that no legacy SSE one mixes with it?
    bool vex() const { return vec_bits() > 128; }
    bool has_preds() const final { return true; }
    /// AVX-512 compares into its `k` registers.
    bool mask_preds() const final { return vec_bits() == 512; }
    bool has_ivecs() const final { return true; }
    /// `padds`, `paddus`, `psubs`, and `psubus` on lanes of 8 or 16 bits.
    bool has_sat(core::sat id, bool, u64 bits) const final {
        return (id == core::sat::add || id == core::sat::sub) && (bits == 8 || bits == 16);
    }
    /// Under vex(), does every tied legacy SSE opcode of @p base have an untied VEX twin?
    bool untied(flags_t base) const final;
    /// `minss`/`maxss` return their second operand on a NaN or a tie, so the other extrema select around them.
    /// `fmin`/`fmax` select the non-NaN operand, and `ieee754minnumber`/`ieee754maxnumber` also fix up a zero tie.
    /// `ieee754min`/`ieee754max` propagate a NaN.
    bool has_extrema(math::extrema, std::optional<math::Mode>) const final { return true; }
    bool scales(u64 c) const final { return c == 2 || c == 4 || c == 8; }
    bool is_unary(const Def* f) const final {
        auto axm = std::get<0>(Axm::get(f));
        return axm && x86::is_unary(axm->base());
    }

    size_t num_regs(Class cls) const final {
        return cls == Gpr ? Num_Regs : cls == Vec ? Num_Xmm : cls == Mask ? Num_Mask : cls == Flags;
    }
    /// `k0` is no writemask.
    bool reserved(Class cls, size_t r) const final {
        return (cls == Gpr && x86::reserved(r)) || (cls == Mask && r == 0);
    }
    /// The vector and mask registers and the flags are all caller-saved.
    bool caller_saved(Class cls, size_t r) const final { return cls != Gpr || Caller_Saved[r]; }
    /// The XMM registers are their own argument registers.
    size_t num_arg_regs(Class cls) const final { return cls == Gpr ? Arg_Regs.size() : cls == Vec ? 8 : 0; }
    size_t arg_reg(Class cls, size_t i) const final { return cls == Gpr ? Arg_Regs[i] : i; }
    size_t num_ret_regs(Class cls) const final { return cls == Gpr ? Ret_Regs.size() : cls == Vec ? 8 : 0; }
    /// `rax`, `rdx` and `xmm0`, `xmm1`.
    size_t num_c_ret_regs(Class cls) const final { return cls == Gpr || cls == Vec ? 2 : 0; }
    size_t ret_reg(Class cls, size_t i) const final { return cls == Gpr ? Ret_Regs[i] : i; }
    /// An aggregate of at most 16 bytes in eightbytes: in a general-purpose register if one of its scalars is an
    /// integer, else in an XMM register.
    std::optional<fe::Vector<Piece>> pieces(const Def* type) const final;
    bool big_by_reference() const final { return false; }
    bool sret_first_arg() const final { return true; }

    mach::Constraint constraint(const App* insn) const final;
    /// Swaps a commutative operation whose other operand dies and turns such a `sub` into an `rsub`.
    /// Otherwise, it turns an `imul` by a literal into an `imul3` and an `add` into an `add3`.
    const App* untie(const App* insn, const DefSet& after, const Def* phi) const final;
    /// An `add` as an `add3`.
    const App* keep_flags(const App* insn) const final;
    /// `test (x, x)` after the 32- or 64-bit `and`, `or`, or `xor` that yields `x`, `cmp (a, b)` after `sub (a, b)`,
    /// and `test (x, x)` after the `add`, `sub`, `inc`, `dec`, or `neg` that yields `x` for readers of ZF, SF, and PF
    /// only.
    bool shares_flags(const App* producer,
                      fe::View<const Def*> producer_ops,
                      const App* setter,
                      fe::View<const Def*> setter_ops,
                      fe::View<const Def*> readers) const final;
    /// A literal that fits a sign-extended 32-bit immediate.
    bool fits_imm(const Def* lit) const final { return x86::fits_imm(lit); }
    bool is_removable(const App* insn) const final;
    /// A float or vector literal that the pool holds, unlike zeros and ones.
    bool holds(const Def* lit) const final { return mach::is_lit(lit) && cls(lit) == Vec && !mach::is_idiom(lit); }
    const Def* load_lit(const Def* lit) const final;
    /// An instruction whose memory form is one opcode, as `emit` picks it, and `fcmp`, whose `ucomiss` it prints
    /// itself.
    bool pools(const App* insn) const final;
    /// The catalog µarch closest to the host's by `cpuid`; `x86-64-v3` for any other x86-64 host.
    std::optional<std::string_view> host_arch() const final;

private:
    u64 find_vec_bits() const;

    mutable std::optional<u64> vec_bits_;
};

} // namespace mim::plug::x86
