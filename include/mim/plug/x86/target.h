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

    /// The widest vector of arch()'s ISA, or `-X x86:vec=` if narrower.
    u64 vec_bits() const final {
        if (!vec_bits_) vec_bits_ = find_vec_bits();
        return *vec_bits_;
    }
    /// Is every instruction in a `Vec` register VEX-encoded, as AVX allows, so that no legacy SSE one mixes with it?
    bool vex() const { return vec_bits() > 128; }
    /// AVX-512 compares into its `k` registers.
    bool mask_preds() const final { return vec_bits() == 512; }
    /// Under vex(), does every tied legacy SSE opcode of @p base have an untied VEX twin?
    bool untied(flags_t base) const final;
    /// An aggregate of at most 16 bytes in eightbytes: in a general-purpose register if one of its scalars is an
    /// integer, else in an XMM register.
    std::optional<fe::Vector<Piece>> pieces(const Def* type) const final;

    mach::Constraint constraint(const App* insn) const final;
    /// A REX prefix that only `r8`–`r15` need, and the ModRM byte of an operation on a 32-bit immediate but on `rax`.
    u32 extra_size(const App* insn, Defs defs, size_t r) const final;
    /// A literal that fits a sign-extended 32-bit immediate.
    bool fits_imm(const Def* lit) const final { return x86::fits_imm(lit); }
    const Def* load_lit(const Def* lit) const final { return lit->world().call<fmov>(lit); }
    /// The catalog µarch closest to the host's by `cpuid`; `x86-64-v3` for any other x86-64 host.
    std::optional<std::string_view> host_arch() const final;

private:
    u64 find_vec_bits() const;

    mutable std::optional<u64> vec_bits_;
};

/// Registers the `x86.emit` Phase, which writes AT&T syntax; see mach::AsmEmit for the output file.
void reg_emit(Flags2Phases& phases);

} // namespace mim::plug::x86
