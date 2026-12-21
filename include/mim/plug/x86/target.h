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
    bool has_preds() const final { return true; }
    /// AVX-512 compares into its `k` registers.
    bool mask_preds() const final { return vec_bits() == 512; }
    bool has_ivecs() const final { return true; }
    /// Under vex(), does every tied legacy SSE opcode of @p base have an untied VEX twin?
    bool untied(flags_t base) const final;
    /// An aggregate of at most 16 bytes in eightbytes: in a general-purpose register if one of its scalars is an
    /// integer, else in an XMM register.
    std::optional<fe::Vector<Piece>> pieces(const Def* type) const final;
    bool big_by_reference() const final { return false; }
    bool sret_first_arg() const final { return true; }

    mach::Constraint constraint(const App* insn) const final;
    /// A literal that fits a sign-extended 32-bit immediate.
    bool fits_imm(const Def* lit) const final { return x86::fits_imm(lit); }
    /// A float or vector literal that the pool holds, unlike zeros and ones.
    bool holds(const Def* lit) const final { return mach::is_lit(lit) && cls(lit) == Vec && !mach::is_idiom(lit); }
    const Def* load_lit(const Def* lit) const final {
        auto& w = lit->world();
        return w.app(w.app(w.annex<fmov>(), lit->type()), lit);
    }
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
