#pragma once

#include <array>
#include <bit>
#include <format>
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
#include "mim/plug/mach/target.h"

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
        /// The base of the backend's family `facts`, whose tables are those of `mach.facts` in that order; see
        /// `x86_isel.mim`.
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
    /// The cost of the instruction @p insn of the backend on the µarch @p arch of archs(), which a rule's cost sums up,
    /// where the meta variables @p imms may become immediates; by default, that of its form (cost_by_form).
    virtual std::optional<u32> cost(const App* /*insn*/, size_t /*arch*/, const DefSet& /*imms*/) const { return {}; }
    /// The cost of the opcodes of the form that `print_insn` picks for @p insn, where a literal last operand is an
    /// immediate (`ri`, `mi`) or from the pool (`rm`, `rmx`), and one that @p imms holds the cheaper of both.
    u32 cost_by_form(const App* insn, size_t arch, const DefSet& imms) const;
    /// The operand whose register the result of the two-address instruction @p insn takes; by default, from its Facts.
    virtual std::optional<size_t> tied(const App* insn) const {
        if (auto f = facts(insn->axm()->base()); f && f->tied >= 0) return size_t(f->tied);
        return {};
    }
    /// The axiom base whose tie Target::untied decides for the two-address instruction @p insn.
    virtual flags_t tie(const App* insn) const { return insn->axm()->base(); }
    /// Does the backend's emit read a literal last operand from its constant pool where @p base takes the opcodes
    /// @p names in the form `rm` or `rmx`?
    virtual bool reads_pool(flags_t /*base*/, std::string_view /*names*/) const { return false; }
    /// Does the backend's emit read a literal last operand of @p insn from its constant pool (reads_pool)?
    bool pools(const App* insn) const {
        auto base = insn->axm()->base();
        auto x    = insn->arg();
        auto t    = x->proj(x->num_projs(), x->num_projs() - 1)->type();
        for (auto form : {"rm", "rmx"})
            if (auto names = opcodes(base, form, width(t), format(base, t)); !names.empty())
                return reads_pool(base, names);
        return false;
    }
    /// What the backend's `.mim` states about the instruction with the axiom base @p base, if anything.
    const Facts* facts(flags_t base) const { return mach::lookup(facts_, base); }
    /// The catalog of LLVM's opcodes that `scripts/td2cpp.py` writes for the backend, which the table `opcodes` names.
    struct Catalog {
        fe::View<std::string_view> archs;
        fe::View<Opcode> opcodes;
        fe::View<Cost> costs;    ///< A row of `archs.size()` per opcode.
        fe::View<Alias> aliases; ///< Sorted by opcode.
        fe::View<RegNames> reg_names;
        fe::View<Kind> kinds; ///< Sorted by kind.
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
    /// Is @p base generic in the lane count, i.e., has a row of `vopcodes`?
    bool is_vinsn(flags_t base) const {
        return std::ranges::any_of(
            opcodes_, [base](const OpcodeRow& row) { return row.axm->base() == base && row.format != Format{}; });
    }
    /// The format of the lanes of @p type if @p base takes its opcodes from `vopcodes`.
    Format format(flags_t base, const Def* type) const { return is_vinsn(base) ? lane_format(type) : Format{}; }
    /// The width of the register that holds a value of @p type, as the backend's emit picks the opcode.
    static u64 width(const Def* type) {
        if (is_mask_pred(type)) return reg_width_bits(vec_width(type));
        if (has_vec_width(type)) return vec_width(type);
        return reg_width(Idx::isa_lit(type).value_or(1_n << 64));
    }
    /// The value of @p type, which is `[mem.M 0, T]` for a load.
    static const Def* value(const Def* type) {
        return type->num_projs() == 2 && Axm::isa<mem::M>(type->proj(2, 0)) ? type->proj(2, 1) : type;
    }
    /// The `+`-joined opcodes of @p base in @p form at width @p w, bailing if the table has none.
    std::string_view opcodes_or_bail(const App* insn, flags_t base, std::string_view form, u64 w, Format f = {}) const {
        auto res = opcodes(base, form, w, f);
        if (res.empty())
            insn->blame("{}: `{}.facts.opcodes` has no form `{}` at {} bits for `{}`", isel(), isel(), form, w, insn)
                .bail();
        return res;
    }
    /// The mach::opcode_cost of @p names on the µarch @p arch.
    u32 opcode_cost(std::string_view names, size_t arch) const {
        auto catalog = this->catalog();
        return mach::opcode_cost(catalog.opcodes, catalog.costs, catalog.archs.size(), names, arch);
    }
    /// The cost of copying a register of the class @p cls (`Gpr`, `Vec`, or `Mask`) that holds @p bits bits.
    u32 copy_cost(size_t cls, u64 bits, size_t arch) const {
        return opcode_cost(copies_[cls][copy_column(bits)], arch);
    }
    /// Is @p llvm, an LLVM register name, the register with the hardware encoding @p reg at some width?
    virtual bool is_reg(u8 /*reg*/, std::string_view /*llvm*/) const { return false; }
    /// Another encoding of the opcode @p op that the emitter may print instead, such as the VEX form of an SSE one.
    virtual const Opcode* twin(const Opcode& /*op*/) const { return nullptr; }
    /// An operand that the table `imm_ops` puts under a marker such as `reg_imm` wherever a rule leaves it bare.
    struct ImmOp {
        flags_t base;
        size_t index;
        rules::Want want;
    };
    /// The Want of operand @p i of @p insn by the table `imm_ops`, if any.
    std::optional<rules::Want> imm_op(flags_t base, size_t i) const {
        for (const auto& op : imm_ops_)
            if (op.base == base && op.index == i) return op.want;
        return {};
    }
    /// Is @p b under `log2`, i.e., always an immediate?
    bool is_log2(const Def* b) const { return is_marker(annexes_.log2, b); }
    /// Is the operand @p b a register or an immediate, by a marker or as one of the meta variables @p imms?
    bool widens(const Def* b, const DefSet& imms) const {
        return is_marker(annexes_.reg_imm, b) || is_marker(annexes_.reg_sh, b) || is_marker(annexes_.reg_mask, b)
            || imms.contains(b);
    }
    /// The cost of @p base on @p type with the last operand @p b in the register form @p reg (`rr` or `mr`), or in its
    /// immediate form (`ri` or `mi`) where @p b is or may be an immediate.
    u32 either(const App* insn,
               flags_t base,
               std::string_view reg,
               const Def* type,
               const Def* b,
               size_t arch,
               const DefSet& imms) const {
        auto imm = std::format("{}i", reg.front());
        auto w   = width(type);
        auto f   = format(base, type);
        if (is_lit(b) || is_log2(b)) return opcode_cost(opcodes_or_bail(insn, base, imm, w, f), arch);
        auto res = opcode_cost(opcodes_or_bail(insn, base, reg, w, f), arch);
        if (auto names = opcodes(base, imm, w, f); !names.empty() && widens(b, imms))
            res = std::min(res, opcode_cost(names, arch));
        return res;
    }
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
    static bool is_marker(flags_t m, const Def* def) {
        auto [axm, curry, _] = Axm::get(def);
        return m != 0 && axm && curry == 0 && axm->flags() == m;
    }

    friend void mim_mach_gen(Gen&);

    std::string_view backend_;
    plugin_t backend_id_;
    std::string_view isel_;
    plugin_t isel_id_;
    Annexes annexes_;
    std::vector<Facts> facts_; ///< Sorted by base.
    std::vector<Fixed> fixed_;
    fe::Vector<OpcodeRow> opcodes_; ///< Sorted by base.
    std::vector<ImmOp> imm_ops_;
    std::array<std::array<std::string, 4>, 3> copies_;
};

} // namespace mim::plug::mach
