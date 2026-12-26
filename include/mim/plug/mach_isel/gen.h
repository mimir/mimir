#pragma once

#include <array>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <mim/driver.h>
#include <mim/phase.h>

#include <mim/plug/mach/catalog.h>
#include <mim/plug/mach/facts.h>
#include <mim/plug/mach/rule_table.h>
#include <mim/plug/mach/target.h>

#include "mim/plug/mach_isel/mach_isel.h"

namespace mim::plug::mach_isel {

class Gen;

/// Gen::start, compiled once into `libmim_mach_isel`; Gen reaches it via `GET_FUN_PTR`.
extern "C" MIM_EXPORT void mim_mach_isel_gen(Gen&);

/// What the marker or guard @p m wants of the operand it applies to.
constexpr mach::rules::Want want(mark m) {
    using mach::rules::Want;
    switch (m) {
        case mark::imm: return Want::Imm;
        case mark::lit: return Want::Lit;
        case mark::reg_imm: return Want::RegImm;
        case mark::reg_mask: return Want::RegMask;
        case mark::reg_sh: return Want::RegSh;
        case mark::log2: return Want::Log2;
        case mark::zx: return Want::Zx;
        case mark::addr: return Want::Addr;
        case mark::scaled: return Want::Scaled;
    }
    std::unreachable();
}

/// Writes the closed rules among the annexes of a backend's isel plugin as the C++ matchers and builders of a
/// mach::rules::Table in `mim::plug::<backend>::rules`, to `-X <isel>:o=<file>` or stdout.
/// Writes the backend's Facts, Fixed registers, and Opcodes, checked against its Catalog, to `-X <isel>:facts=<file>`
/// in `mim::plug::<backend>::insn`. The isel plugin derives from it and states the machine facts of its backend.
class Gen : public Phase {
public:
    /// @p backend is the plugin whose instructions the rules of the isel plugin that declares @p annex select.
    Gen(World& world, flags_t annex, plugin_t backend)
        : Phase(world, annex)
        , backend_id_(backend)
        , backend_(Annex::demangle(backend))
        , isel_(Annex::demangle(annex)) {}

    void start() final { driver().GET_FUN_PTR("mach_isel", mim_mach_isel_gen)(*this); }

    plugin_t backend_id() const { return backend_id_; }
    std::string_view backend() const { return backend_; }
    std::string_view isel() const { return isel_; }

    /// The table @p name of the isel plugin, such as `formats` or `facts.tied`.
    const Def* table(std::string_view name) {
        auto sym = world().sym(std::format("{}.{}", isel_, name));
        if (auto def = world().annex(sym)) return def;
        fe::throwf("{}: there is no table `{}`", isel_, sym);
    }

    /// @name Machine Facts
    ///@{
    /// The cost of the instruction @p insn of the backend on the µarch @p arch of the Catalog, which a rule's cost sums
    /// up, where the meta variables @p imms may become immediates; by default, that of its form (cost_by_form).
    virtual std::optional<u32> cost(const App* /*insn*/, size_t /*arch*/, const DefSet& /*imms*/) const { return {}; }
    /// The cost of the opcodes of the form that `print_insn` picks for @p insn, where a literal last operand is an
    /// immediate (`ri`, `mi`) or from the pool (`rm`, `rmx`), and one that @p imms holds the cheaper of both.
    u32 cost_by_form(const App* insn, size_t arch, const DefSet& imms) const;
    /// The operand whose register the result of the two-address instruction @p insn takes; by default, from its Facts.
    virtual std::optional<size_t> tied(const App* insn) const { return facts(insn->axm()->base()).tied_op(); }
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
            if (auto names = opcodes(base, form, t); !names.empty()) return reads_pool(base, names);
        return false;
    }
    /// What the backend's `.mim` states about the instruction with the axiom base @p base, if anything.
    const mach::Facts& facts(flags_t base) const { return mach::lookup(facts_, base); }
    /// The catalog of LLVM's opcodes that `scripts/td2cpp.py` writes for the backend, which the table `opcodes` names.
    struct Catalog {
        fe::View<std::string_view> archs;
        fe::View<mach::Opcode> opcodes;
        fe::View<mach::Cost> costs;    ///< A row of `archs.size()` per opcode.
        fe::View<mach::Alias> aliases; ///< Sorted by opcode.
        fe::View<mach::RegNames> reg_names;
        fe::View<mach::Kind> kinds; ///< Sorted by kind.
    };
    virtual Catalog catalog() const = 0;
    /// The `+`-joined opcodes that the table `opcodes`, or `vopcodes` for its lanes, names for @p base in the form
    /// @p form on @p type, or empty.
    std::string_view opcodes(flags_t base, std::string_view form, const Def* type) const {
        auto f = is_vinsn(base) ? mach::lane_format(type) : mach::Format{};
        for (const auto& row : opcodes_)
            if (row.axm->base() == base && row.form == form && row.format == f)
                return row.names[mach::column(f, width(type))];
        return {};
    }
    /// Is @p base generic in the lane count, i.e., has a row of `vopcodes`?
    bool is_vinsn(flags_t base) const {
        return std::ranges::any_of(
            opcodes_, [base](const OpcodeRow& row) { return row.axm->base() == base && row.format != mach::Format{}; });
    }
    /// The width of the register that holds a value of @p type, as the backend's emit picks the opcode.
    static u64 width(const Def* type) {
        if (mach::is_mask_pred(type)) return mach::reg_width_bits(mach::vec_width(type));
        if (mach::has_vec_width(type)) return mach::vec_width(type);
        return mach::reg_width(Idx::isa_lit(type).value_or(1_n << 64));
    }
    /// The value of @p type, which is `[mem.M 0, T]` for a load.
    static const Def* value(const Def* type) {
        return type->num_projs() == 2 && Axm::isa<mem::M>(type->proj(2, 0)) ? type->proj(2, 1) : type;
    }
    /// The mach::opcode_cost of @p names on the µarch @p arch.
    u32 opcode_cost(std::string_view names, size_t arch) const {
        auto catalog = this->catalog();
        return mach::opcode_cost(catalog.opcodes, catalog.costs, catalog.archs.size(), names, arch);
    }
    /// The cost of the opcodes() of @p base in the form @p form on @p type, bailing if there are none.
    u32 form_cost(const App* insn, flags_t base, std::string_view form, const Def* type, size_t arch) const {
        auto names = opcodes(base, form, type);
        if (names.empty())
            insn->blame("{}: `{}.facts.opcodes` has no form `{}` at {} bits for `{}`", isel(), isel(), form,
                        width(type), insn)
                .bail();
        return opcode_cost(names, arch);
    }
    /// The cost of copying a register of the class @p cls (`Gpr`, `Vec`, or `Mask`) that holds @p bits bits.
    u32 copy_cost(size_t cls, u64 bits, size_t arch) const {
        return opcode_cost(copies_[cls][mach::copy_column(bits)], arch);
    }
    /// Another encoding of the opcode @p op that the emitter may print instead, such as the VEX form of an SSE one.
    virtual const mach::Opcode* twin(const mach::Opcode& /*op*/) const { return nullptr; }
    /// An operand that the table `imm_ops` puts under a marker such as `reg_imm` wherever a rule leaves it bare.
    struct ImmOp {
        flags_t base;
        size_t index;
        mach::rules::Want want;
    };
    /// The Want of operand @p i of @p insn by the table `imm_ops`, if any.
    std::optional<mach::rules::Want> imm_op(flags_t base, size_t i) const {
        for (const auto& op : imm_ops_)
            if (op.base == base && op.index == i) return op.want;
        return {};
    }
    /// Is the operand @p b always an immediate?
    static bool is_imm(const Def* b) { return mach::is_lit(b) || Axm::isa(mark::log2, b); }
    /// Is the operand @p b a register or an immediate, by a marker or as one of the meta variables @p imms?
    static bool widens(const Def* b, const DefSet& imms) {
        auto m = Axm::isa<mark>(b);
        return imms.contains(b) || (m && mach::rules::literal_of(want(m.id())) != want(m.id()));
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
        if (is_imm(b)) return form_cost(insn, base, imm, type, arch);
        auto res = form_cost(insn, base, reg, type, arch);
        if (auto names = opcodes(base, imm, type); !names.empty() && widens(b, imms))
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
        mach::Format format = {};
    };

private:
    friend void mim_mach_isel_gen(Gen&);

    plugin_t backend_id_;
    std::string backend_;
    std::string isel_;
    std::vector<mach::Facts> facts_; ///< Sorted by base.
    fe::Vector<OpcodeRow> opcodes_;  ///< Sorted by base.
    std::vector<ImmOp> imm_ops_;
    std::array<std::array<std::string, 4>, 3> copies_;
};

} // namespace mim::plug::mach_isel
