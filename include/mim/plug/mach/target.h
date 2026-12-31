#pragma once

#include <cassert>

#include <algorithm>
#include <optional>
#include <ranges>
#include <utility>

#include <mim/driver.h>
#include <mim/plugin.h>
#include <mim/target.h>

#include <mim/plug/core/aggregate.h>
#include <mim/plug/core/core.h>
#include <mim/plug/math/math.h>
#include <mim/plug/mem/mem.h>

#include "mim/plug/mach/catalog.h"
#include "mim/plug/mach/facts.h"
#include "mim/plug/mach/mach.h"

namespace mim::plug::mach {

/// The lane type `T` of `«n; T»` for a literal `n`, otherwise @p type.
inline const Def* lane(const Def* type) {
    if (auto arr = type->isa<Arr>(); arr && Lit::isa(arr->arity())) return arr->elem();
    return type;
}

/// The tuple and the index of @p ex, where a fused `v#(c, j)` is lane `j` of `v#c`.
inline std::pair<const Def*, const Def*> unfuse(const Extract* ex) {
    auto tuple = ex->tuple();
    auto index = ex->index();
    if (!(index->type()->isa<Sigma>() || index->type()->isa<Arr>()) || !Lit::isa(index->arity())) return {tuple, index};
    auto n = Lit::as(index->arity());
    for (size_t i = 0; i + 1 != n; ++i)
        tuple = tuple->world().extract(tuple, index->proj(n, i));
    return {tuple, index->proj(n, n - 1)};
}

/// The number of lanes of @p type: `n` of `«n; T»` for a literal `n`, otherwise 1.
inline nat_t num_lanes(const Def* type) {
    if (auto arr = type->isa<Arr>())
        if (auto n = Lit::isa(arr->arity())) return *n;
    return 1;
}

/// Is @p type `math.F pe` or `«n; math.F pe»`?
inline bool is_flanes(const Def* type) { return math::isa_f(lane(type)).has_value(); }

/// The bits of @p type if it is an `I8`, `I16`, `I32`, or `I64`, the lane of a vector of integers.
inline std::optional<u64> isa_ilane(const Def* type) {
    if (auto s = Idx::isa_lit(type)) {
        auto w = Idx::size2bitwidth(*s);
        if (w >= 8 && w <= 64 && std::has_single_bit(w) && Idx::bitwidth2size(w) == *s) return w;
    }
    return {};
}

/// Is @p type `«n; Idx s»` of such lanes and at least 128 bits, which is a vector of integers if it fits a register?
/// `«2; I64»` is none, since it is also the quotient and remainder that a division instruction yields.
inline bool is_ilanes(const Def* type) {
    auto n = num_lanes(type);
    auto w = isa_ilane(lane(type));
    return w && n * *w >= 128 && n != 2;
}

/// Is @p def a literal operand: a `Lit`, or a vector of floats or integers whose lanes are all `Lit`s, maybe viewed?
inline bool is_lit(const Def* def) {
    def = Axm::peel<view>(def);
    if (Lit::isa(def)) return true;
    auto type = def->type(); // Level has no type
    if (!type || num_lanes(type) < 2 || !(is_flanes(type) || is_ilanes(type))) return false;
    if (auto pack = def->isa_imm<Pack>()) return Lit::isa(pack->body()).has_value();
    auto tuple = def->isa<Tuple>();
    return tuple && std::ranges::all_of(tuple->ops(), [](const Def* op) { return Lit::isa(op).has_value(); });
}

/// The bits of @p type if it may be a lane of a vector of floats or integers.
inline std::optional<u64> isa_lane_bits(const Def* type) {
    if (auto w = math::isa_f(type)) return u64(*w);
    return isa_ilane(type);
}

/// The bits of a lane of `math.F pe` or of `«n; T»` of floats or integers.
inline u64 lane_bits(const Def* type) { return *isa_lane_bits(lane(type)); }

/// The bits of the literal @p def of floats or integers (see is_lit()) in 64-bit words, lane 0 lowest.
inline fe::Vector<u64> lit_words(const Def* def) {
    def      = Axm::peel<view>(def);
    auto n   = num_lanes(def->type());
    auto w   = lane_bits(def->type());
    auto res = fe::Vector<u64>(size_t((n * w + 63) / 64), 0);
    for (u64 j = 0; j != n; ++j) {
        auto l = Lit::as<u64>(n == 1 ? def : def->proj(n, j));
        if (w < 64) l &= (u64(1) << w) - 1;
        res[j * w / 64] |= l << (j * w % 64);
    }
    return res;
}

/// Does the literal @p def take an idiom that loads nothing, as all zeros and all ones do?
inline bool is_idiom(const Def* def) {
    auto words = lit_words(def);
    return std::ranges::all_of(words, [](u64 q) { return q == 0; })
        || std::ranges::all_of(words, [](u64 q) { return q == ~u64(0); });
}

/// The words of at least 128 bits whose @p n lanes of @p w bits hold `1 << i % w` in lane `i`, lowest first.
inline fe::Vector<u64> lane_bit_words(u64 w, u64 n) {
    auto res = fe::Vector<u64>(size_t(std::max<u64>(w * n, 128) / 64), 0);
    for (u64 i = 0; i != n; ++i)
        res[i * w / 64] |= (u64(1) << i % w) << (i * w % 64);
    return res;
}

/// The lane width `w` and the lane count `n` of `mach.Pred w n` with literal `w` and `n`.
inline std::optional<std::pair<u64, u64>> isa_pred(const Def* type) {
    if (auto pred = Axm::isa<Pred>(type))
        if (auto w = Lit::isa<u64>(pred->decurry()->arg()), n = Lit::isa<u64>(pred->arg()); w && n)
            return std::pair(*w, *n);
    return {};
}

/// The type of `mach.pbits` of a `mach.Pred w n`.
inline const Def* pbits_type(World& w, u64 n) { return n > 32 ? w.type_i64() : w.type_i32(); }

/// Is @p type `mach.Pred 1 n`, which lives in a mask register with a bit per lane?
inline bool is_mask_pred(const Def* type) {
    auto p = isa_pred(type);
    return p && p->first == 1;
}

/// The bits of `math.F pe`, `«n; math.F pe»`, or `mach.Pred w n`.
inline u64 vec_width(const Def* type) {
    if (auto p = isa_pred(type)) return u64(p->first * p->second);
    return u64(num_lanes(type) * lane_bits(type));
}

/// Does @p type have a vec_width(): `math.F pe`, `«n; math.F pe»`, a vector of integers, or a `mach.Pred w n`?
inline bool has_vec_width(const Def* type) { return isa_pred(type) || is_flanes(type) || is_ilanes(type); }
/// Is @p def a value that a register holds, once `mach.legalize` is done?
inline bool is_reg(const Def* def) {
    auto type = def->type();
    return type && (Idx::isa_lit(type) || has_vec_width(type));
}

/// Does the opcode of an instruction with the Facts @p fs and a result of type @p res take the width and format of an
/// operand, as the result has none or `facts.sized_by_op` says so?
inline bool sized_by_op(const Facts& fs, const Def* res) {
    return fs.sized_by_op || !(has_vec_width(res) || Idx::isa(res));
}

/// The bits of the register that holds a value of @p type; a spill slot is as wide as its value.
inline u64 width(const Def* type) {
    if (has_vec_width(type)) return vec_width(type);
    if (auto spill = Axm::isa<Spill>(type)) return width(spill->arg());
    if (Axm::isa<Sret>(type) || Axm::isa<Env>(type)) return 64;
    return reg_width_bits(Idx::expect_bitwidth(type, "an integer"));
}

/// The position of the first of the parameters @p types that is not the memory.
/// The pointer of a large result goes there, and so does the address of its record that a continuation takes.
inline size_t first_value(Defs types) {
    return size_t(std::ranges::find_if_not(types, [](const Def* t) { return Axm::isa<core::M>(t); }) - types.begin());
}

/// The 8-byte frame slots that a value of @p type, or of `T` for a `mach.Spill T`, takes when spilled.
inline size_t num_slots(const Def* type) { return size_t((width(type) + 63) / 64); }

/// The format `(p, e)` of the lanes of @p type if it is `math.F pe` or `«n; math.F pe»` for a literal `pe`, `(0, w)`
/// for a vector of integers or a predicate of `w` bits each, `w` being 8 or 16 for the latter, else `{0, 0}`.
inline Format lane_format(const Def* type) {
    if (is_ilanes(type)) return {0, u8(*isa_ilane(lane(type)))};
    // A predicate's lanes are as wide as the lanes it compared, whose instructions work on it bitwise.
    if (auto p = isa_pred(type)) {
        if (p->first == 8 || p->first == 16) return {0, u8(p->first)};
        return p->first == 1 ? Format{} : p->first == 64 ? Format{52, 11} : Format{23, 8};
    }
    if (auto f = Axm::isa<math::F>(lane(type)))
        if (auto [p, e] = f->args<2>([](const Def* d) { return Lit::isa(d); }); p && e) return {u8(*p), u8(*e)};
    return {};
}

/// What an instruction on the chain prescribes about the registers of its operands; registers are hardware encodings.
struct Constraint {
    DefVec ops;                                    ///< See Target::operands.
    fe::Vector<std::pair<size_t, size_t>> fixed;   ///< Non-literal operands that have to be in a given register.
    fe::Vector<std::pair<size_t, size_t>> results; ///< Results, see Target::result, that land in a given register.
    std::optional<size_t> tied;                    ///< The operand whose register the (only) result takes.
    fe::Vector<size_t> clobbers;                   ///< Registers written while the operands still occupy theirs.
    bool clobbers_flags = false;                   ///< Does it overwrite the flags other than by a `Flags` result?
};

/// The fixed operands with their registers, and the tied one with no register if it is @p live_after.
/// With clobbers, also every other operand with no register, since it must not sit in a clobbered register.
inline fe::Vector<std::pair<size_t, std::optional<size_t>>> copies(const Constraint& c, auto live_after) {
    auto res = fe::Vector<std::pair<size_t, std::optional<size_t>>>();
    for (auto [j, r] : c.fixed)
        res.emplace_back(j, r);
    auto copied = [&](size_t j) { return std::ranges::any_of(res, [j](auto p) { return p.first == j; }); };
    if (c.tied && !copied(*c.tied) && live_after(c.ops[*c.tied])) res.emplace_back(*c.tied, std::nullopt);
    if (!c.clobbers.empty())
        for (size_t j = 0; j != c.ops.size(); ++j)
            if (!is_lit(c.ops[j]) && !copied(j)) res.emplace_back(j, std::nullopt);
    return res;
}

/// Where an argument goes: a register of its class, the first of the 8-byte stack slots it takes, or neither (memory or
/// a dead parameter).
/// The stack slots count from the first one of the call, where the results on the stack go.
struct ArgLoc {
    std::optional<size_t> reg;
    std::optional<size_t> stack;
    size_t words = 1; ///< The stack slots it takes, to whose number its first one is aligned.
};

/// The machine facts of a native backend that the phases of `mach` need.
/// A value's class is `Flags` for `mach.Flags`, `Mask` for `mach.Pred 1 n`, `Stack` for `mach.Spill T`, `Vec` for
/// `math.F pe`, `«n; math.F pe»`, and another `mach.Pred w n`, and `Gpr` otherwise. A backend derives from it and adds
/// its instructions, register file, ABI, and constraints.
class Target : public mim::Target {
public:
    /// The register classes; `Stack` values live in a spill slot and are unbounded.
    enum Class : size_t { Gpr, Vec, Mask, Flags, Stack, Num_Classes };
    static_assert(std::tuple_size_v<decltype(RegFile::num_regs)> == Num_Classes);
    static constexpr std::string_view class_name(Class cls) {
        switch (cls) {
            case Gpr: return "general-purpose";
            case Vec: return "vector";
            case Mask: return "mask";
            case Flags: return "flags";
            case Stack: return "stack";
            default: std::unreachable();
        }
    }
    /// Do values of class @p cls take a register that color_fun() assigns?
    static constexpr bool is_colored(Class cls) { return cls != Flags && cls != Stack; }
    /// @p plugin is the backend's plugin id.
    Target(Driver& driver, std::string_view name, plugin_t plugin, const Tables& tables)
        : mim::Target(name)
        , driver_(driver)
        , plugin_(plugin)
        , tables_(tables) {}

    /// The Target of the one loaded backend; every backend's Target is a mach::Target.
    static const Target& of(Driver& driver) { return static_cast<const Target&>(driver.target()); }

    nat_t ptr_size() const override { return 8; }

    /// @name Object Format
    ///@{
    /// Is the host that the emitted assembly is assembled and linked on ELF, not Mach-O?
    static constexpr bool is_elf() {
#ifdef __APPLE__
        return false;
#else
        return true;
#endif
    }
    /// The prefix that the object format adds to a C symbol.
    static constexpr std::string_view global_prefix() { return is_elf() ? "" : "_"; }
    /// The prefix of an assembler-local label.
    static constexpr std::string_view local_prefix() { return is_elf() ? ".L" : "L"; }
    ///@}

    /// The µarch of `-X <backend>:arch=native`, or none if the host does not run this backend's code.
    virtual std::optional<std::string_view> host_arch() const { return {}; }
    /// The index among the µarchs of `-X <backend>:arch=`, the first by default.
    size_t arch_index() const {
        if (!arch_) arch_ = find_arch();
        return *arch_;
    }
    std::string_view arch() const { return tables_.archs[arch_index()]; }
    /// The cost of copying a register of the class @p cls that holds a value of @p bits bits (value_bits()) on arch(),
    /// in the unit of isel's costs.
    u32 copy_cost(Class cls, u64 bits) const {
        assert(cls == Gpr || cls == Vec || cls == Mask);
        return opcode_cost(tables_.catalog, tables_.costs, tables_.archs.size(), tables_.copies[cls][copy_column(bits)],
                           arch_index());
    }
    /// The name of the register @p r of class @p cls that holds a value of @p bits bits (value_bits()).
    std::string_view reg_name(Class cls, u64 bits, size_t r) const {
        auto copy = lookup(tables_.catalog, tables_.copies[cls][copy_column(bits)]);
        assert(copy);
        return mach::reg_name(tables_.reg_names, tables_.kinds, mach::operands(copy->outs).front().first, r);
    }
    Driver& driver() const { return driver_; }
    const Tables& tables() const { return tables_; }

    /// @name Machine Facts
    /// What the backend's `.mim` states about the instruction whose axiom has the base @p base.
    ///@{
    const Facts& facts(flags_t base) const { return lookup(tables_.facts, base); }
    bool keeps_flags(flags_t base) const { return facts(base).keeps_flags; }
    /// Adds the operands and results in fixed registers and the clobbered registers to @p c.
    void fix(flags_t base, Constraint& c) const {
        for (const auto& f : tables_.fixed) {
            if (f.base != base) continue;
            if (f.kind == Fixed::Operand) c.fixed.emplace_back(f.index, f.reg);
            if (f.kind == Fixed::Result) c.results.emplace_back(f.index, f.reg);
            if (f.kind == Fixed::Clobber) c.clobbers.emplace_back(f.reg);
        }
    }
    ///@}

    /// @name Register File and ABI
    /// Registers are hardware encodings within their Class; a `Stack` value has none.
    ///@{
    size_t num_regs(Class cls) const { return regs().num_regs[cls]; }
    /// Is @p r never available to register allocation?
    bool reserved(Class cls, size_t r) const { return regs().reserved[cls] >> r & 1; }
    bool caller_saved(Class cls, size_t r) const { return !(regs().callee_saved[cls] >> r & 1); }
    /// Does a callee that saves register @p r preserve only part of a value of @p bits bits in it, so that the value
    /// does not survive a call there?
    bool saves_part(Class cls, size_t r, u64 bits) const {
        auto saved = u64(regs().saved_bits[cls]);
        return saved != 0 && bits > saved && !caller_saved(cls, r);
    }
    size_t num_arg_regs(Class cls) const { return regs().arg_regs[cls].size; }
    /// The register of the @p i-th argument of class @p cls.
    size_t arg_reg(Class cls, size_t i) const {
        assert(i < num_arg_regs(cls));
        return regs().arg_regs[cls].regs[i];
    }
    /// The number of registers of class @p cls that return values.
    size_t num_ret_regs(Class cls) const { return regs().ret_regs[cls].size; }
    /// The first of those num_ret_regs() that a function of the C ABI returns in.
    size_t num_c_ret_regs(Class cls) const { return regs().c_ret_regs[cls]; }
    /// The register of the @p i-th returned value of class @p cls.
    size_t ret_reg(Class cls, size_t i) const {
        assert(i < num_ret_regs(cls));
        return regs().ret_regs[cls].regs[i];
    }
    /// The register through which the backend's emit breaks a cycle of copies of class @p cls, if any.
    std::optional<size_t> scratch(Class cls) const {
        if (auto r = regs().scratch[cls]; r >= 0) return r;
        return {};
    }
    /// The registers of @p cls that register allocation may assign.
    auto allocatable(Class cls) const {
        return std::views::iota(size_t(0), num_regs(cls))
             | std::views::filter([this, cls](size_t r) { return !reserved(cls, r); });
    }
    ///@}

    /// @name C Aggregates
    /// How the C ABI passes a struct or array by value; `mach.abi` lowers it to these pieces.
    ///@{
    /// The bytes from `offset` of an aggregate as a `type` in a register of class `cls`.
    struct Piece {
        Class cls;
        u64 offset;
        const Def* type;
    };
    /// The pieces in which the C ABI passes a value of the aggregate @p type in registers, or none if in memory.
    virtual std::optional<fe::Vector<Piece>> pieces(const Def* type) const = 0;
    /// The 8-byte chunks of @p type with the scalars @p parts if it has at most 16 bytes: an integer in a `Gpr` or, for
    /// @p floats, a float in a `Vec` if the chunk holds only floats and none if it holds no scalar.
    /// A Piece has the size of the only scalar in its chunk, as the ABI leaves the other bits undefined, or 8 bytes.
    static std::optional<fe::Vector<Piece>> eightbytes(const Def* type, fe::View<core::Leaf> parts, bool floats) {
        auto size = Lit::isa<u64>(core::op(core::trait::size, type));
        if (!size || *size > 16) return {};
        auto& w  = type->world();
        auto res = fe::Vector<Piece>();
        for (u64 off = 0; off < *size; off += 8) {
            auto n       = size_t(0);
            auto integer = !floats;
            auto only    = static_cast<const Def*>(nullptr);
            for (auto [o, t] : parts)
                if (off <= o && o < off + 8) ++n, only = t, integer |= Idx::isa(t) != nullptr;
            if (floats && n == 0) continue;
            if (integer) {
                auto bytes = n == 1 ? Lit::as<u64>(core::op(core::trait::size, only)) : 8;
                res.emplace_back(Gpr, off, w.type_int(8 * bytes));
            } else {
                res.emplace_back(Vec, off, n == 1 ? only : w.annex<math::F64>());
            }
        }
        return res;
    }
    /// Does the C ABI pass an aggregate that pieces() puts in memory by reference to a copy, not on the stack?
    bool big_by_reference() const { return tables_.caps.big_by_reference; }
    /// Does an aggregate that goes on the stack, since the registers left do not hold all its pieces(), take them?
    bool stack_takes_regs() const { return tables_.caps.stack_takes_regs; }
    /// The `Gpr` in which the caller passes the address of such an aggregate as a result, a `mach.Sret`.
    /// If there is none, the address is the first argument, which the callee returns.
    std::optional<size_t> sret_reg() const {
        if (auto r = regs().sret_reg; r >= 0) return r;
        return {};
    }
    ///@}

    /// @name Instructions
    ///@{
    /// The register class of the value @p def, from its type.
    Class cls(const Def* def) const { return type_cls(def->type()); }
    /// The register class of a value of @p type.
    Class type_cls(const Def* type) const {
        if (Axm::isa<mach::Flags>(type)) return Flags;
        if (is_mask_pred(type)) return Mask;
        if (Axm::isa<Spill>(type)) return Stack;
        return is_vec(type) ? Vec : Gpr;
    }
    /// The widest vector that a register of class `Vec` holds on arch(), in bits; 0 if it only holds a single float.
    virtual u64 vec_bits() const { return tables_.vec_bits[arch_index()]; }
    /// Which `vec.pmzip`s of `mem.load` and `mem.store` pay off as one instruction?
    enum class Gathers : u16 {
        None,
        Unknown, ///< Those of which it is unknown which lanes run.
        All,     ///< Also a gather in all lanes.
    };
    Gathers gathers() const { return vec_bits() > 128 ? Gathers(tables_.gathers[arch_index()]) : Gathers::None; }
    /// How many instructions after a use of a rematerialized instruction a further use shares its copy.
    static constexpr size_t remat_reuse() { return 3; }
    /// Is a register worth more than loading the literal @p lit at each use, as from a constant pool?
    /// `mach.schedule` then keeps one load_lit() for all its uses where a use is in a loop or there are several.
    /// By default, a float or vector literal that the pool holds, unlike zeros and ones.
    virtual bool holds(const Def* lit) const { return is_lit(lit) && cls(lit) == Vec && !is_idiom(lit); }
    /// The closed instruction that puts the literal @p lit into a register.
    virtual const Def* load_lit(const Def* lit) const = 0;
    /// Is @p f applied to @p lit the load_lit() of a literal that the Target holds()?
    bool loads_held(const Def* f, const Def* lit) const {
        return holds(lit) && load_lit(lit)->as<App>()->callee() == f;
    }
    /// Does emit read a literal last operand of @p insn, an instruction or its `sched`, from the constant pool?
    bool pools(const App* insn) const {
        auto axm = insn_axm(insn);
        auto n   = axm ? facts(axm->base()).num_ops : 0;
        if (n < 2) return false;
        auto type = insn->arg()->proj(n, n - 1)->type();
        if (!has_vec_width(type)) return false;
        auto rows = std::ranges::equal_range(tables_.opcodes, axm->base(), {}, &Opcodes::base);
        auto fmt  = is_vinsn(tables_.opcodes, axm->base()) ? lane_format(type) : Format{};
        auto col  = column(fmt, vec_width(type));
        return std::ranges::any_of(rows, [&](const Opcodes& r) { return r.format == fmt && (r.pools >> col & 1); });
    }
    /// Do its predicates live in mask registers, as `mach.Pred 1 n`?
    virtual bool mask_preds() const { return false; }
    /// Does isel cover the operation @p op on vectors of lanes of @p bits bits?
    /// `mach.legalize` expands or unrolls the others.
    bool has_vop(flags_t op, u64 bits) const {
        return std::ranges::any_of(tables_.vops, [&](const VOp& r) {
            return r.op == op && r.vec_bits <= vec_bits() && (r.lanes >> column(Format{}, bits) & 1);
        });
    }
    /// Does its division trap on a zero divisor or the lowest value divided by `-1`, both of which core.div makes ⊥?
    bool traps_div() const { return tables_.caps.traps_div; }
    /// Does an address scale its index by @p c at no cost, see mach::Rescale?
    bool scales(u64 c) const { return c < 64 && (tables_.caps.scales >> c & 1); }
    /// Does the encoding that the Target picks for the two-address instruction with the axiom base @p base need no tie?
    virtual bool untied(flags_t /*base*/) const { return false; }
    /// Does a value of @p type live in one register of class `Vec`: `math.F pe`, `«n; math.F pe»` or a vector of
    /// integers (is_ilanes()) of 128 bits up to vec_bits(), or a `mach.Pred w n` of as many bits for `w ≠ 1`?
    /// A predicate of one lane is a scalar, like `math.F pe`.
    bool is_vec(const Def* type) const {
        auto fits = [this](u64 bits) { return bits >= 128 && bits <= vec_bits() && std::has_single_bit(bits); };
        if (auto p = isa_pred(type)) return p->first != 1 && (p->second == 1 || fits(u64(p->first * p->second)));
        return is_ilanes(type) ? fits(vec_width(type))
                               : is_flanes(type) && (num_lanes(type) == 1 || fits(vec_width(type)));
    }
    /// The lane counts of the registers that the vector @p type splits into, if it is wider than vec_bits().
    std::optional<fe::Vector<u64>> chunks(const Def* type) const {
        auto arr = type->isa_imm<Arr>();
        if (!arr) return {};
        auto n    = Lit::isa<u64>(arr->arity());
        auto bits = math::isa_f(arr->elem());
        if (is_ilanes(type)) bits = *isa_ilane(arr->elem());
        if (!n || !bits || is_vec(type)) return {};
        auto res   = fe::Vector<u64>();
        auto& w    = type->world();
        auto lanes = std::max<u64>(vec_bits() / *bits, 1);
        for (u64 m = std::bit_floor(lanes), rest = *n; rest != 0;)
            if (m == 1 || (m <= rest && is_vec(w.arr(m, arr->elem()))))
                res.emplace_back(m), rest -= m;
            else
                m /= 2;
        if (res.empty() || res.front() == 1) return {};
        return res;
    }
    /// The width of the value @p def if it lives in a register of class `Vec`, else 0.
    u64 value_bits(const Def* def) const { return cls(def) == Vec ? vec_width(def->type()) : 0; }
    /// The number of values that @p def consists of: one for a vector, which a single register holds, else its
    /// projections.
    size_t num_values(const Def* def) const {
        auto type = def->type(); // Level has no type
        return type && is_vec(type) ? 1 : def->num_projs();
    }
    /// The axiom that @p app applies, but not the `view` of the address that a jump `view (Cn T) p x` goes to.
    static const Axm* isa_axm_app(const App* app) { return Pi::isa_cn(app->callee_type()) ? nullptr : app->axm(); }
    /// Is @p app an instruction of this backend, other than `mach.sched`, that belongs on a `mem.M 0` chain?
    /// That is an application of an axiom of the backend or of `mach` that is no `Pi`, type, `mach.in`, address,
    /// view, jump, or is_cond().
    bool is_machine_insn(const App* app) const {
        auto axm = isa_axm_app(app);
        return axm && (axm->plugin() == plugin_ || axm->plugin() == Plugin_Id) && !app->type()->isa<Pi>()
            && !app->type()->isa<Type>() && !Axm::isa<mach::in>(app) && !Axm::isa<Addr>(app->type()) && !is_view(app)
            && !is_cond(app);
    }
    /// Is @p app an instruction that belongs on a `mem.M 0` chain?
    bool is_insn(const App* app) const { return Axm::isa<sched>(app) || is_machine_insn(app); }
    /// Is @p app an instruction that takes the `mem.M 0` it continues as its first argument?
    /// A full application of an axiom of the backend or of `mach`, other than `sched` and what is_lowered(), whose
    /// first argument is a `mem.M`.
    bool is_mem_insn(const App* app) const {
        auto axm = isa_axm_app(app);
        return axm && (axm->plugin() == plugin_ || axm->plugin() == Plugin_Id) && axm->base() != Annex::Base<sched>
            && !is_lowered(axm) && !app->type()->isa<Pi>() && is_mem(app->arg(app->num_args(), 0));
    }
    /// May @p insn go if nothing uses its results?
    /// A `mach.sched` and a memory instruction that yields a value besides its memory, i.e., one that only reads it.
    bool is_removable(const App* insn) const {
        return Axm::isa<sched>(insn) || (is_mem_insn(insn) && insn->type()->num_projs() == 2);
    }
    /// The register constraint of @p insn from the facts() of its instruction, unless untied().
    /// Its operands are values, so an operand `zext d v` is `v`, and a literal one is neither fixed nor tied.
    virtual Constraint constraint(const App* insn) const {
        auto res = Constraint();
        res.ops  = operands(insn);
        for (auto& op : res.ops)
            op = unview(op);
        auto is_sched = Axm::isa<sched>(insn);
        auto axm      = insn_axm(insn);
        if (!axm) return res;
        auto id            = axm->base();
        const auto& fs     = facts(id);
        res.clobbers_flags = !fs.keeps_flags && !(is_sched && is_flagged(insn));
        if (!untied(id)) res.tied = fs.tied_op();
        fix(id, res);
        std::erase_if(res.fixed, [&](auto fixed) { return Lit::isa(res.ops[fixed.first]); });
        if (!is_sched) return res;
        if (res.tied && Lit::isa(res.ops[*res.tied])) res.tied.reset();
        return res;
    }
    /// An equivalent of @p insn that needs no copy of its tied operand if the values @p after the instruction hold it,
    /// or that ties the parameter @p phi which its result replaces at the block's jump; none if there is no better one.
    /// A commutative instruction swaps its operands if the second one dies; otherwise, the table `untie` says.
    const App* untie(const App* insn, const DefSet& after, const Def* phi) const {
        if (!Axm::isa<sched>(insn) || (is_flagged(insn) && after.contains(sched_flags(insn)))) return nullptr;
        auto id       = insn_axm(insn)->base();
        auto rows     = untie_rows(id);
        auto commutes = facts(id).commutes;
        if (!rows.empty() && is_step(rows.front()))
            return after.contains(unview(insn->arg())) ? twin(insn, rows.front()) : nullptr;
        if (rows.empty() && !commutes) return nullptr;
        auto [x, y] = insn->args<2>();
        auto a      = unview(x);
        auto b      = unview(y);
        auto live   = after.contains(a);
        // Overwrite `b` instead, which dies here.
        auto onto_b = !is_lit(b) && b != a && !after.contains(b) && (live || (b == phi && a != phi));
        if (onto_b && commutes) return rebuild(insn, insn->decurry()->arg(), Defs{y, x});
        for (const auto& row : rows)
            if ((is(row, mach::untie::swap) && onto_b) || (is(row, mach::untie::lit) && live && Lit::isa(b))
                || (is(row, mach::untie::live) && live))
                return twin(insn, row);
        return nullptr;
    }
    /// An equivalent of @p insn that leaves the flags alone, if any; spilling takes it where the flags stay live
    /// across.
    /// A twin of the table `untie` that keeps the flags and needs no dying or literal operand.
    const App* keep_flags(const App* insn) const {
        if (!Axm::isa<sched>(insn)) return nullptr;
        for (const auto& row : untie_rows(insn_axm(insn)->base()))
            if (keeps_flags(row.twin) && (is(row, mach::untie::live) || is_step(row))) return twin(insn, row);
        return nullptr;
    }
    /// The bytes by which the encoding of @p insn, which defines @p defs, grows if one of its values is in the
    /// general-purpose register @p r.
    virtual u32 extra_size(const App* /*insn*/, Defs /*defs*/, size_t /*r*/) const { return 0; }
    /// Does the literal @p lit fit a hole of type `Want::Imm`?
    virtual bool fits_imm(const Def*) const { return true; }
    /// Does the literal @p lit fit a hole of type `Want::Mask`?
    virtual bool fits_mask(const Def*) const { return false; }
    /// Is @p axm an operation that instruction selection must have replaced?
    /// An axiom of `core`, `mem`, or `math`, `mach.load`/`mach.store`, or a shift of vector lanes.
    static bool is_lowered(const Axm* axm) {
        auto p = axm->plugin();
        return p == core::Plugin_Id || p == mem::Plugin_Id || p == math::Plugin_Id || axm->flags() == Annex::Base<load>
            || axm->flags() == Annex::Base<store> || axm->flags() == Annex::Base<vshl>
            || axm->flags() == Annex::Base<vshr> || axm->flags() == Annex::Base<vsar>;
    }
    /// How dumps call what computes @p def: its axiom, that of the instruction it is a result of, or its kind of node.
    static std::string op_name(const Def* def) {
        for (auto ex = def->isa<Extract>(); ex && Lit::isa(ex->index()); ex = def->isa<Extract>())
            def = ex->tuple();
        if (def->isa<Var>()) return "param";
        auto axm = insn_axm(def);
        return axm ? axm->sym().str() : std::string(def->node_name());
    }
    /// The operands of @p insn: the argument of a `sched`'s instruction, otherwise the arguments including the memory.
    DefVec operands(const App* insn) const {
        // A type cannot tell, since `«2; F64»` is both one vector and the operands of a binary scalar instruction.
        if (auto axm = insn_axm(insn); axm && Axm::isa<sched>(insn) && facts(axm->base()).num_ops == 1)
            return {insn->arg()};
        return insn->args();
    }
    /// The @p j-th projection of the non-memory result of @p insn.
    static const Def* result(const App* insn, size_t j) {
        auto res = Axm::isa<sched>(insn) ? sched_res(insn) : insn->proj(2, 1);
        // No instruction yields several floats or integers other than a division's pair, so lanes are one vector.
        return is_flanes(res->type()) || is_ilanes(res->type()) ? res : res->proj(res->num_projs(), j);
    }
    /// @p insn continuing @p m with @p ops instead of its operands.
    static const App* rebuild(const App* insn, const Def* m, Defs ops) {
        auto& w = insn->world();
        if (Axm::isa<sched>(insn)) return w.app(w.app(insn->decurry()->callee(), m), ops)->as<App>();
        auto args = DefVec(std::from_range, ops);
        args[0]   = m;
        return w.app(insn->callee(), args)->as<App>();
    }
    ///@}

    /// @name Spilling
    ///@{
    /// The instruction `f` of `sched f m x` that spills a value of @p type.
    static const Def* spill(const Def* type) { return type->world().app(type->world().annex<mach::spill>(), type); }
    /// The instruction that reloads a value of @p type from its spill slot.
    static const Def* reload(const Def* type) { return type->world().app(type->world().annex<mach::reload>(), type); }
    static const Def* arg(const Def* type) { return type->world().app(type->world().annex<mach::arg>(), type); }
    /// The type of the spill slot of a value of @p type.
    static const Def* spill_type(const Def* type) { return type->world().app(type->world().annex<Spill>(), type); }
    ///@}

    /// @name Registers
    ///@{
    /// Is @p def a register operand `in r v`?
    static bool is_in(const Def* def) { return Axm::isa<mach::in>(def); }
    /// The value @p v of class @p cls in register @p r.
    const Def* in(Class cls, size_t r, const Def* v) const {
        auto& w = v->world();
        return w.call<mach::in>(w.lit_idx(num_regs(cls), r), v);
    }
    /// The register `r` of `in r v`.
    static size_t in_reg(const Def* in) { return Lit::as<size_t>(in->as<App>()->decurry()->decurry()->arg()); }
    /// Is @p def a `zext d v` or `view T v`, which reads `v`'s register?
    static bool is_view(const Def* def) { return Axm::isa<zext>(def) || Axm::isa<view>(def); }
    /// The `v` under the views of `v`, such as `view T (zext d v)`, otherwise @p def.
    static const Def* unview(const Def* def) {
        while (is_view(def))
            def = def->as<App>()->arg();
        return def;
    }
    /// The `v` of `in r v`, a view of `v`, or a view of `in r v`, otherwise @p def.
    static const Def* strip(const Def* def) {
        def = unview(def);
        return is_in(def) ? def->as<App>()->arg() : def;
    }
    ///@}

    /// @name Chain
    ///@{
    /// The `f` of `sched f m x` or of `sched (flagged f) m x`.
    static const Def* sched_insn(const App* app) {
        auto f = sched_arg(app);
        return Axm::isa<flagged, 1>(f) ? f->as<App>()->arg() : f;
    }
    /// The axiom of the instruction or condition @p def or, if it is a `sched`, of its sched_insn(), if any.
    static const Axm* insn_axm(const Def* def) {
        if (auto app = Axm::isa<sched>(def)) def = sched_insn(app);
        return std::get<0>(Axm::get(def));
    }
    /// Is @p app a `sched f m x` or `sched (flagged f) m x` with `f` an application of @p Id?
    template<class Id>
    static bool isa_sched(const App* app) {
        return Axm::isa<sched>(app) && Axm::isa<Id, 1>(sched_insn(app));
    }
    /// The result of `f x` of `sched f m x` or of `sched (flagged f) m x`.
    static const Def* sched_res(const App* app) {
        auto res = app->proj(2, 1);
        return is_flagged(app) ? res->proj(2, 0) : res;
    }
    /// The `Flags` of `sched (flagged f) m x`, otherwise its result.
    static const Def* sched_flags(const App* app) {
        auto res = app->proj(2, 1);
        return is_flagged(app) ? res->proj(2, 1) : res;
    }
    /// The `f` of `sched f m x`, possibly a `flagged f`.
    static const Def* sched_arg(const App* app) { return app->decurry()->decurry()->arg(); }
    /// Is @p app a `sched (flagged f) m x`?
    static bool is_flagged(const App* app) { return Axm::isa<flagged, 1>(sched_arg(app)); }
    /// The `flagged f x` that a rule writes to read the flags of `f x`, if @p def is one.
    static const App* isa_flagged(const Def* def) {
        auto app = def->isa<App>();
        return app && Axm::isa<flagged, 1>(app->callee()) ? app : nullptr;
    }
    /// @p value, a result of @p old_insn or a projection thereof, as the one of @p new_insn.
    /// A `sched` may differ in whether it is `flagged`; none for the `Flags` that @p new_insn no longer defines.
    static const Def* reroot(const Def* value, const Def* old_insn, const Def* new_insn) {
        if (value == old_insn) return new_insn;
        if (auto old = old_insn->isa<App>(); old && Axm::isa<sched>(old)) {
            auto nu = new_insn->as<App>();
            if (value == sched_res(old)) return sched_res(nu);
            if (is_flagged(old) && value == sched_flags(old)) return is_flagged(nu) ? sched_flags(nu) : nullptr;
        }
        auto ex  = value->as<Extract>();
        auto tup = reroot(ex->tuple(), old_insn, new_insn);
        return value->world().extract(tup, ex->index());
    }
    static bool is_mem(const Def* def) {
        auto type = def->type(); // Level has no type
        return type && Axm::isa<core::M>(type);
    }
    /// Does @p lam follow the C ABI, as an external or a bodyless declaration?
    static bool is_c(const Lam* lam) { return lam->is_external() || !lam->is_set(); }
    static bool is_env(const Def* type) { return Axm::isa<Env>(type) != nullptr; }
    /// Is @p lam a continuation within a function that is a value, which `mach.schedule` marked by a `mach.Env`?
    static bool is_landing(const Lam* lam) { return std::ranges::any_of(lam->type()->doms(), is_env); }
    /// The is_landing() block whose record @p insn fills, if it is such a `mach.cont`.
    static Lam* isa_landing(const App* insn) {
        auto k = isa_sched<cont>(insn) ? insn->arg()->as_mut<Lam>() : nullptr;
        return k && is_landing(k) ? k : nullptr;
    }
    /// Is @p def a `mach.Stk`, which takes stack slots but no register?
    static bool is_stk(const Def* def) {
        auto type = def->type();
        return type && Axm::isa<Stk>(type);
    }
    /// The memory @p app continues, if @p app is an instruction on a `mem.M 0` chain.
    const Def* prev_mem(const App* app) const {
        if (Axm::isa<sched>(app)) return app->decurry()->arg();
        return is_mem_insn(app) ? app->arg(app->num_args(), 0) : nullptr;
    }
    /// The memory after the instruction @p insn.
    static const Def* next_mem(const Def* insn) { return is_mem(insn) ? insn : insn->proj(2, 0); }
    ///@}

    /// @name Flags
    ///@{
    /// Is @p app a condition on the flags, such as `x86.cc.l fl`?
    /// Unscheduled, it is the condition of a branch and no instruction; `mach.schedule` schedules its other uses.
    bool is_cond(const App* app) const {
        auto axm = app->axm();
        return axm && axm->plugin() == plugin_ && cls(app->arg()) == Flags;
    }
    /// The condition that the branch @p callee tests, if it is one.
    const App* isa_cond(const Def* callee) const {
        if (auto ex = callee->isa<Extract>())
            if (auto app = ex->index()->isa<App>(); app && is_cond(app)) return app;
        return nullptr;
    }
    /// Is @p def a `Flags` value or a condition on one, neither of which is a register value?
    bool is_flags(const Def* def) const {
        auto app = def->isa<App>();
        return cls(def) == Flags || (app && is_cond(app));
    }
    /// May the conditions @p readers on the flags of the setter @p setter, both `sched`s, read those that @p producer
    /// leaves instead?
    /// A reader is the instruction `f` of a `sched f m x` or the condition of a branch; @p producer_ops and @p
    /// setter_ops are the operands as the values they copy, without `in`, views, and the parameters that a split passes
    /// on.
    /// A row of the table `shares_flags` says so.
    bool shares_flags(const App* producer,
                      fe::View<const Def*> producer_ops,
                      const App* setter,
                      fe::View<const Def*> setter_ops,
                      fe::View<const Def*> readers) const {
        auto p    = insn_axm(producer);
        auto s    = insn_axm(setter);
        auto x    = sched_res(producer);
        auto bits = isa_ilane(x->type());
        if (!p || !s || !bits) return false;
        if (setter_ops.size() != 2 || setter_ops[0]->type() != x->type()) return false;
        auto a = setter_ops[0], b = setter_ops[1];
        for (const auto& row : tables_.shares) {
            if (row.producer != p->base() || row.setter != s->base() || !(row.bits >> column(Format{}, *bits) & 1))
                continue;
            auto ops = row.how == encoding(mach::share::ops)
                         ? producer_ops.size() == 2 && a == producer_ops[0] && b == producer_ops[1]
                         : a == x && b == x;
            if (!ops) continue;
            if (row.first == row.last) return true;
            auto set = tables_.share_readers.subspan(row.first, row.last - row.first);
            if (std::ranges::all_of(readers, [set](const Def* r) {
                    auto axm = std::get<0>(Axm::get(r));
                    return axm && std::ranges::contains(set, axm->flags());
                }))
                return true;
        }
        return false;
    }
    /// The setter whose flags on the operands of the instruction @p f are those that @p f leaves for any reader, as
    /// `cmp` for `sub`, applied to the implicit arguments of @p f; none if no row of `shares_flags` says so.
    /// With @p whole, only at a width at which @p f writes its whole register, so that `x86.emit` leaves these flags.
    const Def* flags_setter(const Def* f, bool whole) const {
        auto app = f->isa<App>();
        auto axm = std::get<0>(Axm::get(f));
        auto pi  = f->type()->isa<Pi>();
        if (!app || !axm || !pi) return nullptr;
        auto bits = isa_ilane(pi->codom());
        if (!bits) return nullptr;
        for (const auto& row : tables_.shares)
            if (row.producer == axm->base() && row.how == encoding(mach::share::ops) && row.first == row.last
                && (!whole || row.bits >> column(Format{}, *bits) & 1)) {
                auto& w = f->world();
                return w.app(w.annex(row.setter), app->arg());
            }
        return nullptr;
    }
    /// The subtag of the backend's condition that holds iff the one with subtag @p cc does not.
    virtual size_t negate_cc(size_t cc) const = 0;
    ///@}

private:
    size_t find_arch() const {
        auto name = arg_value(driver_.args(this->name()), "arch");
        if (!name) return 0;
        if (name == "native" && !(name = host_arch()))
            fe::throwf("{}: `-X {}:arch=native` needs a host that runs {} code", this->name(), this->name(),
                       this->name());
        auto i = std::ranges::find(tables_.archs, *name);
        if (i == tables_.archs.end())
            fe::throwf("{}: unknown µarch `{}`; `-X {}:arch=` takes {}", this->name(), *name, this->name(),
                       fe::Join(tables_.archs, ", "));
        return size_t(i - tables_.archs.begin());
    }

    const RegFile& regs() const { return tables_.reg_file; }
    fe::View<Untie> untie_rows(flags_t base) const {
        auto [first, last] = std::ranges::equal_range(tables_.untie, base, {}, &Untie::base);
        return {first, last};
    }
    static bool is(const Untie& row, mach::untie how) { return row.how == encoding(how); }
    static bool is_step(const Untie& row) { return is(row, mach::untie::inc) || is(row, mach::untie::dec); }
    /// The twin of the `sched`uled @p insn by @p row of the table `untie`, `flagged` if both clobber the flags.
    const App* twin(const App* insn, const Untie& row) const {
        auto& w    = insn->world();
        auto f     = sched_insn(insn);
        auto m     = insn->decurry()->arg();
        auto annex = w.app(w.annex(row.twin), f->as<App>()->arg());
        if (is_flagged(insn) && !keeps_flags(row.twin)) annex = w.call<flagged>(annex);
        if (!is_step(row)) return w.call<sched>(annex, m, insn->arg())->as<App>();
        auto x    = insn->arg();
        auto size = *Idx::isa_lit(x->type());
        auto step = is(row, mach::untie::inc) ? w.lit_idx(size, 1) : w.lit_idx(size, size - 1);
        return w.call<sched>(annex, m, Defs{x, step})->as<App>();
    }

    Driver& driver_;
    plugin_t plugin_;
    Tables tables_;
    // Resolved on first use, since the Driver may receive `-X` arguments after loading the plugin.
    mutable std::optional<size_t> arch_;
};

} // namespace mim::plug::mach
