#pragma once

#include <optional>
#include <string_view>
#include <vector>

#include <mim/driver.h>
#include <mim/phase.h>

#include "mim/plug/mach/facts.h"
#include "mim/plug/mach/rule_table.h"

namespace mim::plug::mach {

class Gen;

/// Gen::start, compiled once into `libmim_mach`; Gen reaches it via `GET_FUN_PTR`.
extern "C" MIM_EXPORT void mim_mach_gen(Gen&);

/// Writes the closed rules among the annexes of a backend's isel plugin as the C++ matchers and builders of a
/// rules::Table in `mim::plug::<backend>::rules`, to `-X <isel>:o=<file>` or stdout.
/// Writes the backend's Facts and Fixed registers to `-X <isel>:facts=<file>` in `mim::plug::<backend>::insn`.
/// The isel plugin derives from it and states the machine facts of its backend.
class Gen : public Phase {
public:
    /// The annexes of the isel plugin that Gen knows; `0` for one it does not have.
    struct Annexes {
        flags_t addr    = 0; ///< `addr p`: the address `p` as an address operand, Want::Addr.
        flags_t reg_imm = 0; ///< `reg_imm x`: Want::RegImm.
        flags_t reg_sh  = 0; ///< `reg_sh x`: Want::RegSh.
        flags_t scaled  = 0; ///< `scaled i`: Want::Scaled.
        flags_t zx      = 0; ///< `zx x`: Want::Zx of a meta variable, else the non-terminal Zx of a rhs or conversion.
        flags_t imm     = 0; ///< The guard `imm x`: Want::Imm.
        flags_t lit     = 0; ///< The guard `lit x`: a literal.
        flags_t commutes;    ///< The tuple of the operations whose two operands a rule also matches swapped.
        flags_t formats;     ///< The values of a family parameter of type `«2; Nat»`.
        flags_t sizes;       ///< The values of a family parameter of type `Nat`.
        /// The base of the backend's family `facts`: the tables `tied0`, `tied1`, `commutes`, `keeps_flags`,
        /// `operands`, `results`, and `clobbers`, in this order; see `x86.mim`.
        flags_t facts = 0;
    };

    /// @p backend names the plugin whose instructions the rules of the plugin @p isel select.
    Gen(World& world,
        flags_t annex,
        std::string_view backend,
        plugin_t backend_id,
        std::string_view isel,
        plugin_t isel_id,
        Annexes annexes)
        : Phase(world, annex)
        , backend_(backend)
        , backend_id_(backend_id)
        , isel_(isel)
        , isel_id_(isel_id)
        , annexes_(annexes) {}

    void start() final { driver().GET_FUN_PTR("mach", mim_mach_gen)(*this); }

    std::string_view backend() const { return backend_; }
    plugin_t backend_id() const { return backend_id_; }
    std::string_view isel() const { return isel_; }
    plugin_t isel_id() const { return isel_id_; }
    const Annexes& annexes() const { return annexes_; }

    /// @name Machine Facts
    ///@{
    /// The cost of the instruction @p insn of the backend, which a rule's cost sums up.
    virtual u32 cost(const App* insn) const = 0;
    /// The operand whose register the result of the two-address instruction @p insn takes; by default, from its Facts.
    virtual std::optional<size_t> tied(const App* insn) const {
        if (auto f = facts(insn->axm()->base()); f && f->tied >= 0) return size_t(f->tied);
        return {};
    }
    /// What the backend's `.mim` states about the instruction with the axiom base @p base, if anything.
    const Facts* facts(flags_t base) const { return mach::lookup(facts_, base); }
    /// What an operand of the backend's address type @p type is: Want::Base, Want::Index, or Want::Addr.
    virtual std::optional<mach::rules::Want> classify(const Def*) const { return {}; }
    ///@}

private:
    friend void mim_mach_gen(Gen&);

    std::string_view backend_;
    plugin_t backend_id_;
    std::string_view isel_;
    plugin_t isel_id_;
    Annexes annexes_;
    std::vector<Facts> facts_; ///< Sorted by base.
    std::vector<Fixed> fixed_;
};

} // namespace mim::plug::mach
