#pragma once

#include <array>
#include <bit>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include <mim/driver.h>
#include <mim/phase.h>

#include "mim/plug/mach/catalog.h"
#include "mim/plug/mach/facts.h"
#include "mim/plug/mach/rule_table.h"

namespace mim::plug::mach {

class Gen;

/// Gen::start, compiled once into `libmim_mach`; Gen reaches it via `GET_FUN_PTR`.
extern "C" MIM_EXPORT void mim_mach_gen(Gen&);

/// Writes the closed rules among the annexes of a backend's isel plugin as the C++ matchers and builders of a
/// rules::Table in `mim::plug::<backend>::rules`, to `-X <isel>:o=<file>` or stdout.
/// Writes the backend's Facts, Fixed registers, and Opcodes, checked against its Catalog, to `-X <isel>:facts=<file>`
/// in `mim::plug::<backend>::insn`. The isel plugin derives from it and states the machine facts of its backend.
class Gen : public Phase {
public:
    /// The annexes of the isel plugin that Gen knows; `0` for one it does not have.
    struct Annexes {
        flags_t addr     = 0; ///< `addr p`: the address `p` as an address operand, Want::Addr.
        flags_t reg_imm  = 0; ///< `reg_imm x`: Want::RegImm.
        flags_t reg_sh   = 0; ///< `reg_sh x`: Want::RegSh.
        flags_t log2     = 0; ///< `log2 x`: Want::Log2.
        flags_t reg_mask = 0; ///< `reg_mask x`: Want::RegMask.
        flags_t scaled   = 0; ///< `scaled i`: Want::Scaled.
        flags_t zx       = 0; ///< `zx x`: Want::Zx of a meta variable, else the non-terminal Zx of a rhs or conversion.
        flags_t imm      = 0; ///< The guard `imm x`: Want::Imm.
        flags_t lit      = 0; ///< The guard `lit x`: a literal.
        flags_t commutes;     ///< The tuple of the operations whose two operands a rule also matches swapped.
        flags_t formats;      ///< The values of a family parameter of type `«2; Nat»`.
        flags_t sizes;        ///< The values of a family parameter of type `Nat`.
        /// The base of the backend's family `facts`: the tables `tied0`, `tied1`, `commutes`, `keeps_flags`,
        /// `operands`, `results`, `clobbers`, `opcodes`, and `vopcodes`, in this order; see `x86_isel.mim`.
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
    /// The cost of the instruction @p insn of the backend on the µarch @p arch of archs(), which a rule's cost sums up.
    virtual u32 cost(const App* insn, size_t arch) const = 0;
    /// The operand whose register the result of the two-address instruction @p insn takes; by default, from its Facts.
    virtual std::optional<size_t> tied(const App* insn) const {
        if (auto f = facts(insn->axm()->base()); f && f->tied >= 0) return size_t(f->tied);
        return {};
    }
    /// The axiom base whose tie Target::untied decides for the two-address instruction @p insn.
    virtual flags_t tie(const App* insn) const { return insn->axm()->base(); }
    /// What the backend's `.mim` states about the instruction with the axiom base @p base, if anything.
    const Facts* facts(flags_t base) const { return mach::lookup(facts_, base); }
    /// The catalog of LLVM's opcodes that `scripts/td2cpp.py` writes for the backend, which the table `opcodes` names.
    struct Catalog {
        fe::View<std::string_view> archs;
        fe::View<Opcode> opcodes;
        fe::View<Cost> costs;    ///< A row of `archs.size()` per opcode.
        fe::View<Alias> aliases; ///< Sorted by opcode.
    };
    virtual Catalog catalog() const { return {}; }
    /// The µarchs of the catalog, or a single `generic` one without a catalog.
    fe::View<std::string_view> archs() const {
        static constexpr std::array<std::string_view, 1> generic = {"generic"};
        auto archs                                               = catalog().archs;
        return archs.empty() ? fe::View<std::string_view>(generic) : archs;
    }
    /// The `+`-joined opcodes that the table `opcodes`, or `vopcodes` for lanes of format @p f, names for @p base in
    /// the form @p form at width @p w, or empty.
    std::string_view opcodes(flags_t base, std::string_view form, u64 w, Format f = {}) const {
        for (const auto& row : opcodes_)
            if (row.axm->base() == base && row.form == form && row.format == f) return row.names[column(f, w)];
        return {};
    }
    /// The `+`-joined opcodes of @p base in @p form at width @p w, bailing if the table has none.
    std::string_view opcodes_or_bail(const App* insn, flags_t base, std::string_view form, u64 w, Format f = {}) const {
        auto res = opcodes(base, form, w, f);
        if (res.empty())
            insn->blame("{}: `{}.facts.opcodes` has no form `{}` at {} bits for `{}`", isel(), isel(), form, w, insn)
                .bail();
        return res;
    }
    /// The cost of the `+`-joined opcodes @p names on the µarch @p arch: each one's `llvm-mca` latency plus one, so
    /// of two equally fast covers the shorter wins.
    u32 opcode_cost(std::string_view names, size_t arch) const {
        auto catalog = this->catalog();
        u32 res      = 0;
        for (auto name : names | std::views::split('+')) {
            auto op = lookup(catalog.opcodes, std::string_view(name));
            res += catalog.costs[size_t(op - catalog.opcodes.data()) * catalog.archs.size() + arch].latency + 1;
        }
        return res;
    }
    /// Is @p llvm, an LLVM register name, the register with the hardware encoding @p reg at some width?
    virtual bool is_reg(u8 /*reg*/, std::string_view /*llvm*/) const { return false; }
    /// Another encoding of the opcode @p op that the emitter may print instead, such as the VEX form of an SSE one.
    virtual const Opcode* twin(const Opcode& /*op*/) const { return nullptr; }
    ///@}

    /// An entry `(insn, form, names)` of the table `opcodes` or `(insn, form, format, names)` of `vopcodes`.
    struct OpcodeRow {
        const Def* entry;
        const Axm* axm;
        std::string form;
        std::array<std::string, 4> names;
        Format format = {};
    };

private:
    friend void mim_mach_gen(Gen&);

    std::string_view backend_;
    plugin_t backend_id_;
    std::string_view isel_;
    plugin_t isel_id_;
    Annexes annexes_;
    std::vector<Facts> facts_; ///< Sorted by base.
    std::vector<Fixed> fixed_;
    std::vector<OpcodeRow> opcodes_; ///< Sorted by base.
};

} // namespace mim::plug::mach
