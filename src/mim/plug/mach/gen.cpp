#include "mim/plug/mach/gen.h"

#include <cctype>

#include <algorithm>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <fe/bitset.h>
#include <fe/hash.h>
#include <fe/vector.h>

#include <mim/driver.h>
#include <mim/plugin.h>
#include <mim/rewrite.h>
#include <mim/rule.h>
#include <mim/world.h>

#include <mim/plug/core/core.h>
#include <mim/plug/math/math.h>
#include <mim/plug/refly/refly.h>
#include <mim/plug/vec/vec.h>

#include "mim/plug/mach/mach.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

using rules::Ref;
using rules::Ty;
using rules::Want;

namespace {

enum class Kind : u8 { Hole, Axm, Lit, Nat, Idx, App, Tuple, Pack, Extract, Sigma, Arr, Pi, Bot };

/// Flags of an App node.
enum : u64 {
    Implicit = 1, ///< Its callee takes an implicit argument.
    Inner    = 2, ///< It saturates an axiom into a term, so in a term position of an lhs it is an inner node.
    Commutes = 4, ///< It applies a commuting axiom to two operands.
};

/// Flag of an Extract node: it is the memory of a memory operation.
constexpr u64 Mem = 1;

/// A `u128` constant as a cheap `fe::make_u128`, whose digits MSVC cannot evaluate in a large `constexpr` table.
std::string u128_lit(u128 val) { return std::format("fe::make_u128(0x{:x}ull, 0x{:x}ull)", u64(val >> 64), u64(val)); }

/// Does @p def use @p meta, a projection of the Var @p var or a Var of its own, directly or by @p var as a whole?
bool uses(const Def* def, const Def* meta, const Var* var, DefSet& done) {
    if (def == meta) return true;
    if (!def || !done.emplace(def).second) return false;
    if (auto ex = meta->isa<Extract>(); def == var && ex && ex->tuple() == var) return true;
    if (auto ex = def->isa<Extract>(); ex && ex->tuple() == var && Lit::isa(ex->index())) return false;
    if (auto type = def->type(); type && uses(type, meta, var, done)) return true;
    for (auto op : def->ops())
        if (uses(op, meta, var, done)) return true;
    return false;
}

bool uses(const Def* def, const Def* meta, const Var* var) {
    auto done = DefSet();
    return uses(def, meta, var, done);
}

/// The root of a lhs @p def that applies no axiom.
std::optional<rules::Other> root_of_lhs(const Def* def) {
    if (auto ex = def->isa<Extract>()) return Lit::isa(ex->index()) ? rules::Other::Lane : rules::Other::Select;
    if (def->isa<Tuple>()) return rules::Other::Tuple;
    if (def->isa_imm<Pack>()) return rules::Other::Pack;
    return {};
}

/// The conditions of the `refly.check`s in @p def, e.g. the one of `mach.fpe pe`.
void checks(const Def* def, DefVec& conds, DefSet& done) {
    if (def->isa_mut() || !done.emplace(def).second) return;
    for (auto op : def->ops())
        checks(op, conds, done);
    if (auto check = Axm::isa<refly::check>(def)) conds.emplace_back(check->arg(3, 0));
}

/// A ref with its owner, the node it is an operand of (0 for the root, `k + 1` for cover `k`).
struct RefInfo {
    u8 cover;
    u8 owner;
    Ref kind;
};

/// The least Target::vec_bits at which the guard @p g holds for any operands, if any.
std::optional<u64> holds_from(const Def* g) {
    if (g == g->world().lit_tt()) return 0;
    if (auto conj = Axm::isa(core::bit2::and_, g)) {
        auto [a, b] = conj->args<2>([](const Def* op) { return holds_from(op); });
        return a && b ? std::optional(std::max(*a, *b)) : std::nullopt;
    }
    auto has = Axm::isa<has_vec>(g);
    return has ? Lit::isa<u64>(has->arg()) : std::nullopt;
}

/// The shape of an lhs that a matcher records; covers are in walk order until `Code::match` puts them into preorder.
struct Shape {
    fe::Vector<u32> covers;
    fe::Vector<RefInfo> refs;
    fe::Vector<rules::Use> uses;
    fe::Vector<std::pair<u32, u32>> swaps; ///< The operands of each commuting node.
};

class Table {
public:
    explicit Table(const Gen& gen)
        : gen_(gen) {}

    /// The axioms in @p def whose two operands a rule may also match swapped.
    void commutes(const Def* def) {
        for (auto op : def->projs())
            commutes_.emplace(op->as<Axm>()->flags());
    }

    /// The values of an implicit family parameter of type `«2; Nat»` or `Nat` that gen instantiates.
    void universes(const Def* formats, const Def* sizes) {
        for (auto op : formats->projs())
            formats_.emplace_back(op);
        for (auto op : sizes->projs())
            sizes_.emplace_back(op);
    }

    void collect(const Def* def) {
        def = def->world().force(def);
        if (auto rule = def->isa<Rule>())
            add(rule);
        else if (auto lam = def->isa_mut<Lam>(); lam && lam->type()->as<Pi>()->is_implicit())
            family(lam);
        else if (auto tuple = def->isa<Tuple>())
            for (auto op : tuple->ops())
                collect(op);
    }

    /// Puts the rewrites with the same root next to each other, in their order.
    void sort() { std::ranges::stable_sort(rewrites_, {}, &Rewrite::root); }
    void dump(std::ostream& os) const;

    /// The operations on vectors that the rules cover on a Target whose Target::vec_bits is at most @p max.
    std::vector<VOp> vops(u64 max) const;

private:
    /// What an operand of @p type is: an address form, `Scaled` for `[I64, I2]`, `FReg`, else `Reg`.
    Want classify(const Def* type) const;
    /// The non-terminal of a value of @p type in @p rule.
    Ty nonterminal(const Rule* rule, const Def* type) const;
    /// The non-terminal the rhs of @p rule yields; that of a memory operation is its value.
    Ty type(const Rule* rule) const;
    /// The summed Gen::cost of the instructions of the backend in @p def on the µarch @p arch.
    u32 cost(const Def* def, size_t arch, const DefSet& imms, DefSet& done) const;
    /// The costs of @p def per µarch.
    fe::Vector<u32> costs(const Def* def) const;
    /// Appends the instructions of the backend in @p def to @p res, operands first.
    void insns(const Def* def, DefSet& done, fe::Vector<std::string>& res) const;
    /// The names of the instructions of the backend that @p def mentions, each once and operands first.
    std::string insns(const Def* def) const;
    /// Is @p def the marker or guard @p flags of the isel plugin applied to an argument?
    const App* isa_marker(flags_t flags, const Def* def) const {
        if (flags == 0) return nullptr;
        auto [axm, curry, _] = Axm::get(def);
        return axm && curry == 0 && axm->flags() == flags ? def->as<App>() : nullptr;
    }

    /// Rejects a rule set that cannot cover every program: each root needs an atomic rule and each hole a filler.
    void check(fe::View<Shape>, fe::View<size_t> ids) const;

    struct Node {
        Kind kind;
        u128 val = 0;
        fe::Vector<u32> ops;
        bool operator==(const Node&) const = default;

        struct Hash {
            size_t operator()(const Node& n) const noexcept {
                auto h = fe::hash_combine(size_t(n.kind), n.val);
                for (auto op : n.ops)
                    h = fe::hash_combine(h, op);
                return h;
            }
        };
    };

    struct Meta {
        Want want;
        u32 type;
    };

    struct Conv {
        std::string name;
        std::string rho;
        std::string insns;
        fe::Vector<u32> costs;
        Ty from, to;
        u32 rhs;
        size_t arity;
    };

    struct Rewrite {
        std::string name;
        std::string rho;
        std::string insns;
        fe::Vector<u32> costs;
        flags_t root;
        Ty type;
        u32 lhs, rhs;
        u32 mapped;  ///< The memory Extract the rhs replaces, or `u32(-1)`.
        u64 tied;    ///< The meta variables that a two-address instruction of the rhs overwrites.
        flags_t tie; ///< The instruction that overwrites them, or 0 for several.
        fe::Vector<Meta> metas;
        fe::Vector<u32> checks; ///< The guard atoms of the backend, which isel evaluates.
    };

    /// A rule for an operation on a vector of any operands.
    struct Cover {
        flags_t op;
        bool is_float;
        u8 flags;  ///< Bit `b` if it takes the operation with the Bool argument `b`, such as the sign of a `core.sat`.
        u64 bits;  ///< The bits of a lane.
        u64 width; ///< The bits of the vector.
        u64 vec_bits; ///< The least Target::vec_bits.
    };

    void family(Lam*);
    void add(const Rule*, const Var* param = nullptr);
    void cover(const Rule*);
    bool covers(flags_t op, u64 bits, u64 vec_bits) const;
    fe::Vector<Meta> metas(const Rule*);
    bool pooled(const Def* def, const Def* meta, bool& any, DefSet& done) const;
    void guard(const Def*, fe::Span<Meta>);
    /// The guard atoms of the current rule that only the backend's normalizers decide.
    fe::Vector<const Def*> checks_;
    u32 node(const Def*);
    u32 node_(const Def*);
    u32 make(Node, std::string comment = {});
    u32 hole(u64 i) { return make({Kind::Hole, i, {}}); }
    /// The meta variable @p meta under a marker, as an operand of type @p want.
    u32 marked(const Def* meta, Want want) {
        auto id = node(meta);
        if (nodes_[id].kind != Kind::Hole) meta->blame("{}: `{}` must be a meta variable", gen_.isel(), meta).bail();
        marks_[u64(nodes_[id].val)] = want;
        return id;
    }

    size_t num_metas() const { return metas_.size(); }
    /// The meta variable @p def is, under its markers and a view, which reads its register.
    std::optional<size_t> meta(const Def* def) const {
        for (;;) {
            auto [axm, curry, _] = Axm::get(def);
            if (!axm || curry != 0
                || (axm->plugin() != gen_.isel_id() && axm->flags() != Annex::base<mach::zext>()
                    && axm->flags() != Annex::base<mach::view>()))
                break;
            def = def->as<App>()->arg();
        }
        if (auto i = fe::lookup(meta_ids_, def)) return *i;
        return {};
    }
    std::pair<u64, flags_t> tied(const Def* rhs) const;
    void imm_ops(const Def* rhs);

    const Gen& gen_;
    DefSet seen_;
    DefVec formats_;
    DefVec sizes_;
    ankerl::unordered_dense::map<u64, Want> marks_; ///< The marker of each meta variable of the current rule.
    const Var* var_ = nullptr;                      ///< The Var of the current rule.
    DefVec metas_; ///< The meta variables of the current rule: a family parameter, then the Var's projections.
    DefMap<size_t> meta_ids_;
    DefMap<u32> def2node_;
    ankerl::unordered_dense::map<Node, u32, Node::Hash> node2id_;
    std::vector<Node> nodes_; // fe::Vector caps alignment at 8, which a u128 exceeds on wasm32
    fe::Vector<std::string> comments_;
    std::vector<Rewrite> rewrites_;
    std::vector<Cover> covers_;
    fe::Vector<Conv> convs_;
    ankerl::unordered_dense::set<flags_t> commutes_;
    friend class Code;
    friend std::string sig(const Table&, u32, fe::View<Meta>, bool);
};

/// A `mach.Addr i` is a Base, an Index, or, for a dynamic `i`, either.
std::optional<Want> address(const Def* type) {
    if (auto addr = Axm::isa<mach::Addr>(type)) {
        auto i = Lit::isa(addr->arg());
        return !i ? Want::Addr : *i ? Want::Index : Want::Base;
    }
    return {};
}

Want Table::classify(const Def* type) const {
    if (auto want = address(type)) return *want;
    if (is_flanes(type) || is_ilanes(type) || Axm::isa<mach::Pred>(type)) return Want::FReg;
    auto& w = type->world();
    if (type == w.sigma({w.type_i64(), w.type_i2()})) return Want::Scaled;
    return Want::Reg;
}

Ty Table::nonterminal(const Rule* rule, const Def* type) const {
    switch (classify(type)) {
        case Want::Base: return Ty::Base;
        case Want::Index: return Ty::Index;
        case Want::Scaled: return Ty::Scaled;
        case Want::Reg: return Ty::Reg;
        case Want::FReg: return Ty::FReg;
        default: rule->blame("{}: `{}` must fix its address form in `{}`", gen_.isel(), type, rule).bail();
    }
}

Ty Table::type(const Rule* rule) const {
    auto rhs = rule->rhs();
    if (auto t = rhs->isa<Tuple>(); t && t->num_ops() == 2 && core::isa_mem(t->op(0))) rhs = t->op(1);
    if (isa_marker(gen_.annexes().zx, rhs)) return Ty::Zx;
    return nonterminal(rule, Gen::value(rule->rhs()->type()));
}

u32 Table::cost(const Def* def, size_t arch, const DefSet& imms, DefSet& done) const {
    if (def->isa_mut() || !done.emplace(def).second) return 0;
    if (auto fl = Target::isa_flagged(def))
        return cost(def->world().app(fl->callee()->as<App>()->arg(), fl->arg()), arch, imms, done);
    u32 n = 0;
    if (auto [axm, curry, _] = Axm::get(def); axm && curry == 0 && axm->plugin() == gen_.backend_id()) {
        auto insn = def->as<App>();
        auto c    = gen_.cost(insn, arch, imms);
        n += c ? *c : gen_.cost_by_form(insn, arch, imms);
    }
    for (auto op : def->ops())
        n += cost(op, arch, imms, done);
    return n;
}

fe::Vector<u32> Table::costs(const Def* def) const {
    auto imms = DefSet();
    for (auto [m, want] : marks_)
        if (want == Want::RegImm || want == Want::RegSh || want == Want::RegMask) imms.emplace(metas_[m]);
    auto res = fe::Vector<u32>();
    for (size_t a = 0, e = gen_.archs().size(); a != e; ++a) {
        auto done = DefSet();
        res.emplace_back(cost(def, a, imms, done));
    }
    return res;
}

void Table::insns(const Def* def, DefSet& done, fe::Vector<std::string>& res) const {
    // Types and the numbers that compute them are no instructions.
    if (def->isa_mut() || !def->type() || def->isa<Type>() || def->type()->isa<Type>() || def->type()->isa<Nat>()
        || !done.emplace(def).second)
        return;
    if (auto axm = def->isa<Axm>(); axm && axm->plugin() == gen_.backend_id()) {
        auto name = axm->sym().str();
        res.emplace_back(name.substr(name.find('.') + 1));
    }
    if (auto app = def->isa<App>()) {
        insns(app->arg(), done, res);
        insns(app->callee(), done, res);
    } else {
        for (auto op : def->ops())
            insns(op, done, res);
    }
}

std::string Table::insns(const Def* def) const {
    auto done = DefSet();
    auto res  = fe::Vector<std::string>();
    insns(def, done, res);
    return std::format("{}", fe::Join(res, ", "));
}

/// Adds the Rule in the body of the implicit family @p lam, possibly under further implicit families.
/// If a `refly.check` in that Rule or its guard mentions the family parameter, it is instantiated at each value of its
/// universe that the checks admit, and the guard decides once all are instantiated. Otherwise, the parameter is a meta
/// variable of the Rule.
void Table::family(Lam* lam) {
    if (!seen_.emplace(lam).second) return;
    auto body = lam->body();
    while (body->isa_mut<Lam>() && body->type()->as<Pi>()->is_implicit())
        body = body->as_mut<Lam>()->body();
    auto rule = body->isa<Rule>();
    if (!rule) lam->blame("{}: the body of the family `{}` is no rule", gen_.isel(), lam).bail();
    auto param = lam->has_var();
    if (!param) return collect(lam->body());

    // A condition that also mentions an inner family parameter is decided once that one is instantiated.
    auto conds = DefVec();
    auto done  = DefSet();
    for (auto def : {rule->type()->dom(), rule->type()->codom(), rule->rhs()})
        checks(def, conds, done);
    std::erase_if(conds, [&](const Def* c) {
        auto fvs = c->free_vars();
        return fvs.size() != 1 || !fvs.contains(param);
    });
    if (conds.empty() && !rule->guard()->has_free_var(param)) {
        if (lam->body() != rule)
            lam->blame("{}: `{}` of `{}` must be instantiated", gen_.isel(), lam->dom(), lam).bail();
        return add(rule, param);
    }

    auto& w       = lam->world();
    auto dom      = lam->dom();
    auto universe = dom == w.type_nat() ? &sizes_ : dom == w.arr(2, w.type_nat()) ? &formats_ : nullptr;
    if (!universe) lam->blame("{}: no values to instantiate `{}` of `{}` with", gen_.isel(), dom, lam).bail();
    for (auto val : *universe) {
        auto ok        = true;
        auto undecided = (const Def*)nullptr;
        for (auto cond : conds) {
            auto c = Lit::isa<bool>(VarRewriter(param, val).rewrite(cond));
            if (!c) undecided = cond;
            if (!(ok = c.value_or(true))) break;
        }
        // A check that a false one guards may fail to fold.
        if (ok && undecided)
            lam->blame("{}: cannot decide `{}` of `{}` at `{}`", gen_.isel(), undecided, lam, val).bail();
        if (ok) collect(lam->reduce_body(val));
    }
}

/// Adds @p rule, whose meta variables are preceded by the family parameter @p param, if any.
void Table::add(const Rule* rule, const Var* param) {
    if (!seen_.emplace(rule).second) return;
    auto fvs = rule->free_vars();
    if (!(fvs.empty() || (param && fvs.size() == 1 && fvs.contains(param))))
        rule->blame("{}: rule `{}` is not closed", gen_.isel(), rule).bail();
    if (rule->guard() == rule->world().lit_ff()) return;

    var_ = rule->has_var();
    metas_.clear();
    meta_ids_.clear();
    auto lhs    = rule->lhs();
    auto vector = var_ && (is_flanes(var_->type()) || is_ilanes(var_->type())) && num_lanes(var_->type()) > 1;
    // The lanes of a vector as a tuple η-collapse into the Var; otherwise, a vector is one meta variable.
    auto lanes = vector && lhs == var_;
    if (param) metas_.emplace_back(param);
    if (var_) {
        auto n = vector && !lanes ? 1 : var_->num_projs();
        for (size_t i = 0; i != n; ++i)
            metas_.emplace_back(n == 1 ? var_ : var_->proj(n, i));
    }
    for (size_t i = 0; i != metas_.size(); ++i)
        meta_ids_[metas_[i]] = i;
    marks_.clear();
    imm_ops(rule->rhs());
    auto mapped = u32(-1);
    auto zx     = isa_marker(gen_.annexes().zx, lhs);
    if (var_ && !lanes && (lhs == var_ || (zx && zx->arg() == var_))) {
        auto from = var_->type();
        if (!Idx::isa(from) && classify(from) == Want::Reg)
            rule->blame("{}: the meta variable of conversion `{}` must be a register or a non-terminal", gen_.isel(),
                        rule)
                .bail();
        // `lit x` makes it a conversion of a literal.
        auto lit     = isa_marker(gen_.annexes().lit, rule->guard());
        bool literal = lit && lit->arg() == var_;
        if (!literal && rule->guard() != rule->world().lit_tt())
            rule->blame("{}: the guard of conversion `{}` is no `lit` of its meta variable", gen_.isel(), rule).bail();
        convs_.emplace_back(Conv{.name  = rule->sym().str(),
                                 .rho   = std::format("{} ↝ {}", rule->dom(), rule->codom()),
                                 .insns = insns(rule->rhs()),
                                 .costs = costs(rule->rhs()),
                                 .from  = literal ? Ty::Lit
                                        : zx      ? Ty::Zx
                                                  : nonterminal(rule, from),
                                 .to    = type(rule),
                                 .rhs   = node(rule->rhs()),
                                 .arity = num_metas()});
        var_ = nullptr;
        return;
    }
    // `(m, e)`: the memory `m` of an inner node of `e` becomes that of the rhs.
    if (auto t = lhs->isa<Tuple>(); t && t->num_ops() == 2 && core::isa_mem(t->op(0))) {
        mapped = node(t->op(0));
        lhs    = t->op(1);
    }
    auto [root, _, __] = Axm::get(lhs);
    auto other         = lanes ? std::optional(rules::Other::Tuple) : root_of_lhs(lhs);
    if (!root && !other)
        rule->blame("{}: the lhs of `{}` must apply an axiom, extract, or build a tuple or pack", gen_.isel(), rule)
            .bail();

    // A family that takes the operation names all of its instances alike.
    auto name        = root ? std::format("{}({})", rule->sym().str(), root->sym().str()) : rule->sym().str();
    auto [tied, tie] = this->tied(rule->rhs());
    rewrites_.emplace_back(Rewrite{.name   = std::move(name),
                                   .rho    = std::format("{} ↝ {}", rule->dom(), rule->codom()),
                                   .insns  = insns(rule->rhs()),
                                   .costs  = costs(rule->rhs()),
                                   .root   = root ? root->flags() : flags_t(u8(*other)),
                                   .type   = type(rule),
                                   .lhs    = node(lhs),
                                   .rhs    = node(rule->rhs()),
                                   .mapped = mapped,
                                   .tied   = tied,
                                   .tie    = tie,
                                   .metas  = metas(rule),
                                   .checks = {}});
    for (auto c : checks_)
        rewrites_.back().checks.emplace_back(node(c));
    cover(rule);
    var_ = nullptr;
}

/// Records the current @p rule if it takes any operands of an operation that Target::has_vop is asked for.
void Table::cover(const Rule* rule) {
    auto app  = rule->lhs()->isa<App>();
    auto from = holds_from(rule->guard());
    if (!app || !from) return;

    auto op    = std::get<0>(Axm::get(app));
    auto args  = app->arg()->projs();
    auto type  = Gen::value(app->type());
    auto flags = u8(0b11);
    if (auto zip = Axm::isa<vec::pzip>(app)) {
        args = zip->arg()->projs(vec::num_vecs(zip));
        op   = std::get<0>(Axm::get(vec::fn(zip)));
        for (auto f = vec::fn(zip)->isa<App>(); f; f = f->callee()->isa<App>()) {
            if (f->callee_type()->isa_mut()) continue; // the type tells the argument
            if (auto b = Lit::isa<bool>(f->arg()))
                flags = u8(1) << *b;
            else if (!meta_ids_.contains(f->arg()))
                return;
        }
    } else if (Axm::isa<mstore>(app)) {
        type = args.back()->type();
    } else if (Axm::isa<vwiden>(app)) {
        args = DefVec{app->arg()};
    } else if (!Axm::isa<mload>(app) && !Axm::isa<vshl>(app) && !Axm::isa<vshr>(app) && !Axm::isa<vsar>(app)) {
        return;
    }
    if (!op || num_lanes(type) == 1 || !(is_flanes(type) || is_ilanes(type))) return;
    for (auto arg : args) {
        if (!meta_ids_.contains(arg)) return;
        // Such a predicate only exists for Target::mask_preds.
        if (is_mask_pred(arg->type())) from = 512;
    }
    covers_.emplace_back(Cover{op->flags(), is_flanes(type), flags, lane_bits(type), vec_width(type), *from});
}

/// Do the rules cover @p op on lanes of @p bits bits in each register of a Target with @p vec_bits?
bool Table::covers(flags_t op, u64 bits, u64 vec_bits) const {
    // A conversion only widens a whole vector.
    auto least = Annex::flags2base(op) == Annex::base<core::conv>() ? 256 : 128;
    for (bool is_float : {false, true}) {
        auto of_kind = [&](const Cover& c) { return c.op == op && c.is_float == is_float; };
        if (std::ranges::none_of(covers_, of_kind) || (is_float && bits < 32)) continue;
        for (u64 width = least; width <= vec_bits; width *= 2) {
            if (!is_float && width == 2 * bits) continue; // no is_ilanes()
            auto flags = u8(0);
            for (const auto& c : covers_ | std::views::filter(of_kind))
                if (c.bits == bits && c.width == width && c.vec_bits <= vec_bits) flags |= c.flags;
            if (flags != 0b11) return false;
        }
    }
    return true;
}

std::vector<VOp> Table::vops(u64 max) const {
    auto res = std::vector<VOp>();
    for (const auto& c : covers_) {
        if (std::ranges::contains(res, c.op, &VOp::op)) continue;
        auto first = res.size();
        for (u64 bits = 8; bits <= 64; bits *= 2) {
            if (std::ranges::none_of(covers_, [&](const Cover& d) { return d.op == c.op && d.bits == bits; })) continue;
            auto least = 2 * max;
            while (least > 128 && covers(c.op, bits, least / 2))
                least /= 2;
            if (least > max) continue;
            auto row = std::find_if(res.begin() + first, res.end(), [&](const VOp& v) { return v.vec_bits == least; });
            if (row == res.end()) row = res.insert(row, VOp{c.op, 0, u16(least)});
            row->lanes |= u8(1) << column(Format{}, bits);
        }
    }
    return res;
}

/// Marks a meta variable that @p rhs uses only once, as an operand of `imm_ops`, as if under its marker.
void Table::imm_ops(const Def* rhs) {
    auto num  = fe::Vector<size_t>(num_metas(), 0);
    auto done = DefSet();
    auto todo = DefVec{rhs};
    auto ops  = fe::Vector<std::pair<size_t, Want>>();
    while (!todo.empty()) {
        auto def = todo.back();
        todo.pop_back();
        if (def->isa_mut() || !done.emplace(def).second) continue;
        if (auto [axm, curry, _] = Axm::get(def); axm && curry == 0 && axm->plugin() == gen_.backend_id()) {
            auto arg = def->as<App>()->arg();
            for (size_t i = 0, n = arg->num_projs(); i != n; ++i)
                if (auto want = gen_.imm_op(axm->base(), i))
                    if (auto m = fe::lookup(meta_ids_, arg->proj(n, i))) ops.emplace_back(*m, *want);
        }
        // `(c, c)` is the Pack `‹2; c›`.
        auto times = def->isa<Pack>() ? size_t(Lit::isa(def->arity()).value_or(2)) : 1;
        for (auto op : def->ops()) {
            if (auto m = fe::lookup(meta_ids_, op)) {
                num[*m] += times;
            } else if (var_ && op == var_) {
                for (size_t m = 0; m != num_metas(); ++m)
                    if (auto ex = metas_[m]->isa<Extract>(); ex && ex->tuple() == var_) ++num[m];
            } else {
                todo.emplace_back(op);
            }
        }
    }
    for (auto [m, want] : ops)
        if (num[m] == 1) marks_.try_emplace(m, want);
}

std::pair<u64, flags_t> Table::tied(const Def* rhs) const {
    u64 res   = 0;
    auto tie  = std::optional<flags_t>();
    auto done = DefSet();
    auto todo = DefVec{rhs};
    while (!todo.empty()) {
        auto def = todo.back();
        todo.pop_back();
        if (def->isa_mut() || !done.emplace(def).second) continue;
        if (auto [axm, curry, _] = Axm::get(def); axm && curry == 0 && axm->plugin() == gen_.backend_id())
            if (auto i = gen_.tied(def->as<App>())) {
                auto arg = def->as<App>()->arg();
                if (auto m = meta(arg->proj(arg->num_projs(), *i))) {
                    res |= u64(1) << *m;
                    auto base = gen_.tie(def->as<App>());
                    tie       = !tie || *tie == base ? base : flags_t(0);
                }
            }
        for (auto op : def->ops())
            todo.emplace_back(op);
    }
    return {res, tie.value_or(0)};
}

fe::Vector<Table::Meta> Table::metas(const Rule* rule) {
    auto res = fe::Vector<Meta>();
    auto n   = num_metas();
    for (size_t i = 0; i != n; ++i) {
        auto meta  = metas_[i];
        auto type  = meta->type();
        bool param = !uses(rule->rhs(), meta, var_);
        for (size_t j = 0; j != n && !param; ++j)
            param = j != i && uses(metas_[j]->type(), meta, var_);

        auto want = Want::Param;
        if (!param) {
            auto mark   = marks_.find(i);
            auto marked = [&](Want dflt) { return mark == marks_.end() ? dflt : mark->second; };
            if (Idx::isa(type)) {
                want = marked(Want::Reg);
            } else if (is_flanes(type) || is_ilanes(type) || Axm::isa<mach::Pred>(type)) {
                auto any  = false;
                auto done = DefSet();
                want      = marked(pooled(rule->rhs(), meta, any, done) && any ? Want::FRegPool : Want::FReg);
            } else if (type->isa<Nat>() || Axm::isa<core::M>(type) || type->isa<Pi>()) {
                want = Want::Param;
            } else if (auto addr = address(type)) {
                want = *addr;
            } else {
                rule->blame("{}: meta variable `{}` of `{}` has type `{}`, which is no operand", gen_.isel(), meta,
                            rule, type)
                    .bail();
            }
        }
        res.emplace_back(want, node(type));
    }
    checks_.clear();
    guard(rule->guard(), res);
    return res;
}

/// Is @p meta, wherever @p def uses it, the last operand of an instruction that Gen::pools, as @p any is set once?
bool Table::pooled(const Def* def, const Def* meta, bool& any, DefSet& done) const {
    if (def == meta) return false;
    if (!def || def->isa_mut() || !done.emplace(def).second) return true;
    if (auto ex = meta->isa<Extract>(); def == var_ && ex && ex->tuple() == var_) return false;
    if (auto ex = def->isa<Extract>(); ex && ex->tuple() == var_ && Lit::isa(ex->index())) return true;
    if (auto type = def->type(); type && !pooled(type, meta, any, done)) return false;
    if (auto [axm, curry, _] = Axm::get(def); axm && curry == 0 && axm->plugin() == gen_.backend_id())
        // The tuple of all metas in order is η-collapsed to the Var.
        if (auto app = def->as<App>(); app->arg()->isa<Tuple>() || app->arg() == var_) {
            auto n   = app->arg() == var_ ? num_metas() : app->arg()->num_ops();
            auto ops = app->arg()->projs(n);
            if (n >= 2 && ops.back() == meta && gen_.pools(app)) {
                any = true;
                for (auto op : ops.view().first(n - 1))
                    if (!pooled(op, meta, any, done)) return false;
                return pooled(app->callee(), meta, any, done);
            }
        }
    for (auto op : def->ops())
        if (!pooled(op, meta, any, done)) return false;
    return true;
}

void Table::guard(const Def* g, fe::Span<Meta> metas) {
    auto& w = g->world();
    if (g == w.lit_tt()) return;
    if (auto conj = Axm::isa(core::bit2::and_, g)) {
        auto [a, b] = conj->args<2>();
        guard(a, metas);
        guard(b, metas);
        return;
    }

    auto set = [&](const Def* meta, Want from, Want to) {
        for (size_t i = 0; i != num_metas(); ++i)
            if (metas_[i] == meta && metas[i].want == from) {
                metas[i].want = to;
                return;
            }
        g->blame("{}: guard `{}` must constrain an operand of type `Idx s` or, for `lit`, a `Nat`", gen_.isel(), g)
            .bail();
    };

    if (auto imm = isa_marker(gen_.annexes().imm, g)) {
        set(imm->arg(), Want::Reg, Want::Imm);
    } else if (auto lit = isa_marker(gen_.annexes().lit, g)) {
        set(lit->arg(), Want::Param, Want::Lit);
    } else if (Axm::isa<has_vec>(g)) {
        // It folds in the World of isel, which has a Target.
        checks_.emplace_back(g);
    } else if (auto [axm, curry, _] = Axm::get(g);
               axm && curry == 0
               && (axm->plugin() == gen_.backend_id() || Axm::isa<contracts>(g) || Axm::isa<nnan>(g))) {
        // The normalizer decides it once isel has bound its meta variables to literals.
        auto any = false;
        for (size_t i = 0; i != num_metas(); ++i)
            if (uses(g, metas_[i], var_)) {
                if (metas[i].want != Want::Param && metas[i].want != Want::Reg && metas[i].want != Want::Lit)
                    g->blame("{}: guard `{}` constrains `{}`, which is no operand", gen_.isel(), g, metas_[i]).bail();
                metas[i].want = Want::Lit;
                any           = true;
            }
        if (!any) g->blame("{}: guard `{}` constrains no meta variable", gen_.isel(), g).bail();
        checks_.emplace_back(g);
    } else {
        g->blame("{}: guard `{}` is no conjunction of `imm`, `lit`, `mach.has_vec`, `mach.contracts`, `mach.nnan`, "
                 "and atoms of `{}`",
                 gen_.isel(), g, gen_.backend())
            .bail();
    }
}

u32 Table::node(const Def* def) {
    if (auto id = fe::lookup(def2node_, def)) return *id;
    auto id               = node_(def);
    return def2node_[def] = id;
}

u32 Table::node_(const Def* def) {
    if (auto i = fe::lookup(meta_ids_, def)) return hole(*i);
    if (var_ && def == var_) {
        auto ops = fe::Vector<u32>();
        for (size_t i = num_metas() - var_->num_projs(); i != num_metas(); ++i)
            ops.emplace_back(hole(i));
        return make({Kind::Tuple, 0, std::move(ops)});
    }

    const auto& a = gen_.annexes();
    if (auto addr = isa_marker(a.addr, def)) return marked(addr->arg(), Want::Addr);
    if (auto ri = isa_marker(a.reg_imm, def)) return marked(ri->arg(), Want::RegImm);
    if (auto rs = isa_marker(a.reg_sh, def)) return marked(rs->arg(), Want::RegSh);
    if (auto l2 = isa_marker(a.log2, def)) return marked(l2->arg(), Want::Log2);
    if (auto rm = isa_marker(a.reg_mask, def)) return marked(rm->arg(), Want::RegMask);
    if (auto scaled = isa_marker(a.scaled, def)) return marked(scaled->arg(), Want::Scaled);
    if (auto zx = isa_marker(a.zx, def))
        return meta_ids_.contains(zx->arg()) ? marked(zx->arg(), Want::Zx) : node(zx->arg());
    if (auto axm = def->isa<Axm>()) return make({Kind::Axm, axm->flags(), {}}, axm->sym().str());
    if (auto lit = def->isa<Lit>()) return make({Kind::Lit, lit->get(), {node(lit->type())}});
    if (def->isa<Nat>()) return make({Kind::Nat, 0, {}});
    if (def->isa<Idx>()) return make({Kind::Idx, 0, {}});
    if (auto app = def->isa<App>()) {
        auto [axm, curry, _] = Axm::get(app);
        u64 flags            = app->callee_type()->is_implicit() ? u64(Implicit) : 0;
        auto arg             = node(app->arg());
        if (axm && curry == 0 && !app->type()->isa<Type>()) {
            flags |= Inner;
            // The arg may also be the meta variables as a whole.
            if (commutes_.contains(axm->flags()) && nodes_[arg].kind == Kind::Tuple && nodes_[arg].ops.size() == 2)
                flags |= Commutes;
        }
        return make({Kind::App, flags, {node(app->callee()), arg}});
    }
    if (auto ex = def->isa<Extract>()) {
        auto flags = core::isa_mem(ex) ? Mem : 0;
        return make({Kind::Extract, flags, {node(ex->tuple()), node(ex->index())}});
    }
    if (auto pack = def->isa_imm<Pack>()) return make({Kind::Pack, 0, {node(pack->arity()), node(pack->elem())}});
    if (auto arr = def->isa_imm<Arr>()) return make({Kind::Arr, 0, {node(arr->arity()), node(arr->elem())}});
    if (auto pi = def->isa_imm<Pi>()) return make({Kind::Pi, pi->is_implicit(), {node(pi->dom()), node(pi->codom())}});
    if (def->isa<Bot>()) return make({Kind::Bot, 0, {}});

    auto ops = fe::Vector<u32>();
    if (def->isa<Tuple>() || def->isa_imm<Sigma>())
        for (auto op : def->ops())
            ops.emplace_back(node(op));
    if (def->isa<Tuple>()) return make({Kind::Tuple, 0, std::move(ops)});
    if (def->isa_imm<Sigma>()) return make({Kind::Sigma, 0, std::move(ops)});

    def->blame("{}: cannot put `{}` into a rule table", gen_.isel(), def).bail();
}

u32 Table::make(Node node, std::string comment) {
    if (auto id = fe::lookup(node2id_, node)) return *id;
    auto id = u32(nodes_.size());
    node2id_.emplace(node, id);
    nodes_.emplace_back(std::move(node));
    comments_.emplace_back(std::move(comment));
    return id;
}

/// Emits C++ that matches and builds the terms of the node pool of a Table.
class Code {
public:
    Code(std::ostream& os, const Table& table)
        : os_(os)
        , t_(table) {}

    Shape match(size_t id, u32 lhs, std::span<const u32> types);
    void build(u32 rhs);
    /// Writes `check_{id}`, which builds each of @p atoms and holds if all are `tt`.
    void check(size_t id, fe::View<u32> atoms);

private:
    template<class... Args>
    void line(std::format_string<Args...> fmt, Args&&... args) {
        std::println(os_, "    {}", std::format(fmt, std::forward<Args>(args)...));
    }

    void walk(u32 lhs);
    std::string fresh(char prefix) { return std::format("{}{}", prefix, next_++); }
    const Table::Node& node(u32 n) const { return t_.nodes_[n]; }
    const std::string& comment(u32 n) const { return t_.comments_[n]; }
    bool inner(u32 n) const {
        return !in_type_ && node(n).kind == Kind::App && (u64(node(n).val) & Inner) && n != root_;
    }
    /// Binds @p expr to a fresh variable, unless it is one.
    std::string name(const std::string& expr);
    /// Matches @p n against @p expr; on the root's callee @p spine, isel already checked the axiom.
    void match(u32 n, const std::string& expr, bool spine = false);
    void match_inner(u32 n, const std::string& expr);
    void match_app(u32 n, const std::string& expr, bool spine = false);
    void match2(u32 n, const std::string& expr, std::string_view isa, std::string_view op0, std::string_view op1);
    void ref(u32 n, const std::string& expr, Ref kind);
    std::string build_(u32 n);

    std::ostream& os_;
    const Table& t_;
    size_t next_  = 0;
    bool in_type_ = false;
    u32 root_     = 0;
    u8 owner_     = 0;
    fe::Bitset bound_;
    ankerl::unordered_dense::map<u32, std::string> cover_vars_;
    std::span<const u32> types_;
    ankerl::unordered_dense::map<u32, std::string> built_;
    Shape shape_;
};

Shape Code::match(size_t id, u32 lhs, std::span<const u32> types) {
    types_ = types;
    std::println(os_,
                 "inline bool match_{}(const Def* def, [[maybe_unused]] u32 swap, [[maybe_unused]] const Def** m, "
                 "[[maybe_unused]] const Def** r) {{",
                 id);
    walk(lhs);
    line("return true;");
    std::println(os_, "}}");
    std::println(os_);

    // Number the covers in preorder of the Value refs, so a cover's operands follow it.
    auto children = fe::Vector<fe::Vector<u8>>(shape_.covers.size() + 1);
    for (const auto& r : shape_.refs)
        if (r.kind == Ref::Value) children[r.owner].emplace_back(r.cover);
    auto perm  = fe::Vector<u8>(shape_.covers.size(), u8(-1));
    auto stack = fe::Vector<u8>(children[0].rbegin(), children[0].rend());
    u8 next    = 0;
    while (!stack.empty()) {
        auto c = stack.back();
        stack.pop_back();
        if (perm[c] != u8(-1)) continue;
        perm[c] = next++;
        stack.insert(stack.end(), children[c + 1].rbegin(), children[c + 1].rend());
    }
    if (next != shape_.covers.size()) fe::throwf("{}: an inner node is no operand of its rule", t_.gen_.isel());
    auto res   = std::move(shape_);
    auto owner = [&](u8 o) { return o == 0 ? o : u8(perm[o - 1] + 1); };
    for (auto& r : res.refs)
        r.cover = perm[r.cover], r.owner = owner(r.owner);
    for (auto& u : res.uses)
        u.owner = owner(u.owner);
    auto covers = res.covers;
    for (size_t k = 0; k != covers.size(); ++k)
        res.covers[perm[k]] = covers[k];
    return res;
}

void Code::walk(u32 lhs) {
    next_  = 0;
    owner_ = 0;
    root_  = lhs;
    shape_ = {};
    cover_vars_.clear();
    bound_.clear();
    match(lhs, "def", true);
}

std::string Code::name(const std::string& expr) {
    if (std::ranges::all_of(expr, [](char c) { return std::isalnum(c) || c == '_'; })) return expr;
    auto res = fresh('d');
    line("auto {} = {};", res, expr);
    return res;
}

void Code::match2(u32 n, const std::string& e, std::string_view isa, std::string_view op0, std::string_view op1) {
    auto x = fresh('d');
    line("auto {} = {}->{};", x, e, isa);
    line("if (!{}) return false;", x);
    match(node(n).ops[0], std::format("{}->{}()", x, op0));
    match(node(n).ops[1], std::format("{}->{}()", x, op1));
}

void Code::ref(u32 n, const std::string& e, Ref kind) {
    auto k = std::ranges::find(shape_.covers, n) - shape_.covers.begin();
    if (size_t(k) == shape_.covers.size()) shape_.covers.emplace_back(n);
    auto j = shape_.refs.size();
    shape_.refs.emplace_back(RefInfo{u8(k), owner_, kind});
    if (kind == Ref::Value) shape_.uses.emplace_back(rules::Use{owner_, u8(j), true});
    line("r[{}] = {};", j, e);
}

void Code::match_inner(u32 n, const std::string& e) {
    if (auto var = cover_vars_.find(n); var != cover_vars_.end()) {
        line("if ({} != {}) return false;", e, var->second);
        return;
    }
    auto var       = name(e);
    cover_vars_[n] = var;
    auto outer     = owner_;
    owner_         = u8(std::ranges::find(shape_.covers, n) - shape_.covers.begin() + 1);
    match_app(n, var);
    owner_ = outer;
}

void Code::match_app(u32 n, const std::string& e, bool spine) {
    const auto& x = node(n);
    auto app      = fresh('d');
    line("auto {} = {}->isa<App>();", app, e);
    line("if (!{}) return false;", app);
    match(x.ops[0], app + "->callee()", spine);
    if (in_type_ || !(u64(x.val) & Commutes)) return match(x.ops[1], app + "->arg()");
    auto arg = name(app + "->arg()");
    auto bit = shape_.swaps.size();
    auto& t  = node(x.ops[1]);
    shape_.swaps.emplace_back(t.ops[0], t.ops[1]);
    line("if (Lit::isa({}->arity()) != 2) return false;", arg);
    match(t.ops[0], std::format("{}->proj(2, swap >> {} & 1)", arg, bit));
    match(t.ops[1], std::format("{}->proj(2, ~swap >> {} & 1)", arg, bit));
}

void Code::match(u32 n, const std::string& e, bool spine) {
    const auto& x = node(n);
    switch (x.kind) {
        case Kind::Hole: {
            auto i = u32(x.val);
            if (!in_type_) shape_.uses.emplace_back(rules::Use{owner_, u8(i), false});
            if (bound_[i]) {
                line("if (m[{}] != {}) return false;", i, e);
                return;
            }
            bound_[i] = true;
            line("m[{}] = {};", i, e);
            auto outer = std::exchange(in_type_, true);
            match(types_[i], std::format("m[{}]->type()", i));
            in_type_ = outer;
            return;
        }
        case Kind::Axm: {
            if (spine) return;
            auto d = name(e);
            line("if (!{0}->isa<Axm>() || {0}->flags() != {1}) return false; // {2}", d, u128_lit(x.val), comment(n));
            return;
        }
        case Kind::Lit: {
            auto lit = fresh('d');
            line("auto {} = {}->isa<Lit>();", lit, e);
            line("if (!{0} || {0}->get() != {1}) return false;", lit, u128_lit(x.val));
            auto outer = std::exchange(in_type_, true);
            match(x.ops[0], lit + "->type()");
            in_type_ = outer;
            return;
        }
        case Kind::Nat: line("if (!{}->isa<Nat>()) return false;", e); return;
        case Kind::Idx: line("if (!{}->isa<Idx>()) return false;", e); return;
        case Kind::App: {
            if (!inner(n)) return match_app(n, e, spine);
            auto d = name(e);
            if (!cover_vars_.contains(n)) ref(n, d, Ref::Value);
            return match_inner(n, d);
        }
        case Kind::Extract: {
            auto tuple = x.ops[0];
            auto ex    = fresh('d');
            line("auto {} = {}->isa<Extract>();", ex, e);
            line("if (!{}) return false;", ex);
            if (!inner(tuple)) {
                auto [t, i] = std::pair(fresh('d'), fresh('d'));
                line("auto [{}, {}] = mim::plug::mach::unfuse({});", t, i, ex);
                match(x.ops[0], t);
                match(x.ops[1], i);
                return;
            }
            ref(tuple, ex, u64(x.val) & Mem ? Ref::Mem : Ref::Value);
            match_inner(tuple, ex + "->tuple()");
            match(x.ops[1], ex + "->index()");
            return;
        }
        case Kind::Pack: return match2(n, e, "isa_imm<Pack>()", "arity", "elem");
        case Kind::Arr: return match2(n, e, "isa_imm<Arr>()", "arity", "elem");
        case Kind::Pi: return match2(n, e, "isa_imm<Pi>()", "dom", "codom");
        case Kind::Bot: line("if (!{}->isa<Bot>()) return false;", e); return;
        case Kind::Sigma: {
            auto sigma = fresh('d');
            line("auto {} = {}->isa_imm<Sigma>();", sigma, e);
            line("if (!{0} || {0}->num_ops() != {1}) return false;", sigma, x.ops.size());
            for (size_t j = 0; j != x.ops.size(); ++j)
                match(x.ops[j], std::format("{}->op({})", sigma, j));
            return;
        }
        case Kind::Tuple: {
            // η: any term of the tuple's arity matches by its projections.
            auto d = name(e);
            line("if (Lit::isa({}->arity()) != {}) return false;", d, x.ops.size());
            for (size_t j = 0; j != x.ops.size(); ++j)
                match(x.ops[j], std::format("{}->proj({}, {})", d, x.ops.size(), j));
            return;
        }
    }
    std::unreachable();
}

void Code::check(size_t id, fe::View<u32> atoms) {
    next_ = 0;
    built_.clear();
    std::println(os_, "inline bool check_{}([[maybe_unused]] World& w, [[maybe_unused]] const Def* const* h) {{", id);
    for (auto a : atoms)
        line("if ({} != w.lit_tt()) return false;", build_(a));
    line("return true;");
    std::println(os_, "}}");
    std::println(os_);
}

void Code::build(u32 rhs) {
    next_ = 0;
    built_.clear();
    std::println(os_, "inline const Def* build_{}([[maybe_unused]] World& w, [[maybe_unused]] const Def* const* h) {{",
                 rhs);
    line("return {};", build_(rhs));
    std::println(os_, "}}");
    std::println(os_);
}

std::string Code::build_(u32 n) {
    if (auto i = built_.find(n); i != built_.end()) return i->second;
    const auto& x = node(n);
    if (x.kind == Kind::Hole) return built_[n] = std::format("h[{}]", x.val);

    // The holes determine the implicit arguments, which may differ from the rule's, e.g. `i` of a `mach.Addr i`.
    const auto& callee = node(x.kind == Kind::App ? x.ops[0] : n);
    if (x.kind == Kind::App && !(u64(x.val) & Implicit) && callee.kind == Kind::App && (u64(callee.val) & Implicit)) {
        auto c = callee.ops[0];
        while (node(c).kind == Kind::App && (u64(node(c).val) & Implicit))
            c = node(c).ops[0];
        auto f   = build_(c);
        auto a   = build_(x.ops[1]);
        auto res = fresh('b');
        line("auto {} = w.implicit_app({}, {});", res, f, a);
        return built_[n] = res;
    }

    auto ops = fe::Vector<std::string>();
    for (auto op : x.ops)
        ops.emplace_back(build_(op));
    auto res = fresh('b');
    switch (x.kind) {
        case Kind::Axm: line("auto {} = w.annex({}); // {}", res, u128_lit(x.val), comment(n)); break;
        case Kind::Lit: line("auto {} = w.lit({}, {});", res, ops[0], u128_lit(x.val)); break;
        case Kind::Nat: line("auto {} = w.type_nat();", res); break;
        case Kind::Idx: line("auto {} = w.type_idx();", res); break;
        case Kind::App: line("auto {} = w.app({}, {});", res, ops[0], ops[1]); break;
        case Kind::Extract: line("auto {} = w.extract({}, {});", res, ops[0], ops[1]); break;
        case Kind::Pack: line("auto {} = w.pack({}, {});", res, ops[0], ops[1]); break;
        case Kind::Arr: line("auto {} = w.arr({}, {});", res, ops[0], ops[1]); break;
        case Kind::Tuple: line("auto {} = w.tuple({{{}}});", res, fe::Join(ops, ", ")); break;
        case Kind::Sigma: line("auto {} = w.sigma({{{}}});", res, fe::Join(ops, ", ")); break;
        case Kind::Pi: line("auto {} = w.pi({}, {}, {});", res, ops[0], ops[1], x.val != 0); break;
        case Kind::Bot: line("auto {} = w.bot(w.type());", res); break;
        case Kind::Hole: std::unreachable();
    }
    return built_[n] = res;
}

/// Hashes an lhs followed by the types of its meta variables.
struct LhsHash {
    size_t operator()(fe::View<u32> v) const noexcept {
        size_t h = 0;
        for (auto x : v)
            h = fe::hash_combine(h, x);
        return h;
    }
};

/// The signature of the subpattern @p n under @p metas: equal ones match the same terms.
/// If @p reg, a RegImm or RegSh hole is a Reg.
std::string sig(const Table& t, u32 n, fe::View<Table::Meta> metas, bool reg);

void Table::check(fe::View<Shape> shapes, fe::View<size_t> ids) const {
    auto chains = rules::Chains(convs_, [&](size_t n) { return convs_[n].costs[0]; });
    auto atomic = ankerl::unordered_dense::set<flags_t>();
    for (size_t i = 0, e = rewrites_.size(); i != e; ++i) {
        const auto& r = rewrites_[i];
        if (chains.conv(r.type, rules::reg_want(r.type)) == rules::Inf)
            fe::throwf("{}: rule `{}` yields a value that does not convert to a register", gen_.isel(), r.name);
        for (auto m : r.metas)
            if (!rules::is_param(m.want) && !rules::is_literal(m.want) && !chains.reachable(m.want))
                fe::throwf("{}: no rule type converts to a hole of `{}`", gen_.isel(), r.name);
        auto total = [&](Meta m) { return rules::is_param(m.want) || chains.total(m.want); };
        if (shapes[ids[i]].covers.empty() && std::ranges::all_of(r.metas, total)) atomic.emplace(r.root);
    }
    for (const auto& r : rewrites_)
        if (!atomic.contains(r.root)) fe::throwf("{}: no atomic rule shares the root of `{}`", gen_.isel(), r.name);
}

void Table::dump(std::ostream& os) const {
    std::println(os, "// Generated by `{}.gen`; do not edit.", gen_.isel());
    std::println(os, "#pragma once");
    std::println(os);
    std::println(os, "#include <mim/world.h>");
    std::println(os);
    std::println(os, "#include <mim/plug/mach/rule_table.h>");
    std::println(os, "#include <mim/plug/mach/target.h>");
    std::println(os);
    std::println(os, "#include \"mim/plug/{0}/{0}.h\"", gen_.backend());
    std::println(os);
    std::println(os, "namespace mim::plug::{}::rules {{", gen_.backend());
    std::println(os);
    std::println(os, "using namespace mim::plug::mach::rules;");
    std::println(os);

    auto code     = Code(os, *this);
    auto matchers = ankerl::unordered_dense::map<fe::Vector<u32>, size_t, LhsHash>();
    auto shapes   = fe::Vector<Shape>();
    auto ids      = fe::Vector<size_t>();
    for (const auto& r : rewrites_) {
        auto types = fe::Vector<u32>{r.lhs};
        for (auto m : r.metas)
            types.emplace_back(m.type);
        auto [i, fresh] = matchers.emplace(types, matchers.size());
        if (fresh) shapes.emplace_back(code.match(i->second, r.lhs, std::span(types).subspan(1)));
        ids.emplace_back(i->second);
    }
    check(shapes, ids);

    auto built = ankerl::unordered_dense::set<u32>();
    for (const auto& r : rewrites_)
        if (built.emplace(r.rhs).second) code.build(r.rhs);
    for (const auto& c : convs_)
        if (built.emplace(c.rhs).second) code.build(c.rhs);
    for (size_t i = 0, e = rewrites_.size(); i != e; ++i)
        if (!rewrites_[i].checks.empty()) code.check(i, rewrites_[i].checks);

    std::println(os, "// clang-format off");
    std::println(os, "inline constexpr Want wants[] = {{");
    size_t num_wants = 0;
    for (const auto& r : rewrites_) {
        if (r.metas.empty()) continue;
        std::print(os, "   ");
        for (auto m : r.metas)
            std::print(os, " Want::{},", name(m.want));
        std::println(os, " // {}: {}", r.name, r.rho);
        num_wants += r.metas.size();
    }
    // An empty array is ill-formed.
    if (num_wants == 0) std::println(os, "    Want::Param,");
    std::println(os, "}};");
    std::println(os);

    constexpr std::string_view refs[] = {"Value", "Mem"};
    std::println(os, "inline constexpr Use all_uses[] = {{");
    std::println(os, "    {{0, 0, false}},");
    for (const auto& s : shapes)
        for (auto u : s.uses)
            std::println(os, "    {{{}, {}, {}}},", u.owner, u.index, u.ref);
    std::println(os, "}};");
    std::println(os);
    std::println(os, "inline constexpr RefInfo all_refs[] = {{");
    std::println(os, "    {{0, Ref::Value}},");
    for (const auto& s : shapes)
        for (auto r : s.refs)
            std::println(os, "    {{{}, Ref::{}}},", r.cover, refs[size_t(r.kind)]);
    std::println(os, "}};");
    std::println(os);
    auto max = [&](auto f) { return std::ranges::max(shapes | std::views::transform(f)); };
    std::println(os, "inline constexpr size_t Max_Refs   = {};", max([](const Shape& s) { return s.refs.size(); }));
    std::println(os, "inline constexpr size_t Max_Covers = {};", max([](const Shape& s) { return s.covers.size(); }));
    std::println(os, "inline constexpr size_t Max_Metas  = {};",
                 std::ranges::max(rewrites_ | std::views::transform([](const Rewrite& r) { return r.metas.size(); })));
    std::println(os);
    std::println(os, "inline constexpr Matcher matchers[] = {{");
    size_t num_uses = 1, num_refs = 1;
    for (size_t i = 0; i != shapes.size(); ++i) {
        const auto& s = shapes[i];
        std::println(os, "    {{&match_{}, {}, {}, {}, {}, {}}},", i, num_uses, s.uses.size(), num_refs, s.refs.size(),
                     s.covers.size());
        num_uses += s.uses.size();
        num_refs += s.refs.size();
    }
    std::println(os, "}};");
    std::println(os);

    std::println(os, "inline constexpr Rewrite rewrites[] = {{");
    size_t first = 0;
    for (size_t i = 0, e = rewrites_.size(); i != e; ++i) {
        const auto& r = rewrites_[i];
        const auto& s = shapes[ids[i]];
        u32 swaps = 0, reg_swaps = 0;
        for (size_t b = 0; b != s.swaps.size(); ++b) {
            auto [x, y] = s.swaps[b];
            if (sig(*this, x, r.metas, false) != sig(*this, y, r.metas, false)) swaps |= 1u << b;
            if (sig(*this, x, r.metas, true) != sig(*this, y, r.metas, true)) reg_swaps |= 1u << b;
        }
        size_t maps = 0;
        if (r.mapped != u32(-1)) {
            auto k = std::ranges::find(s.covers, nodes_[r.mapped].ops[0]) - s.covers.begin();
            if (size_t(k) == s.covers.size())
                fe::throwf("{}: `{}` maps the memory of no inner node", gen_.isel(), r.name);
            maps = k + 1;
        }
        auto check = r.checks.empty() ? std::string("nullptr") : std::format("&check_{}", i);
        std::println(os,
                     "    {{\"{}\", \"{}\", {}, Ty::{}, &matchers[{}], &build_{}, {}, {}, {:#x}, {:#x}, {:#x}, {}, {}, "
                     "{}}}, // {}",
                     r.name, r.insns, u128_lit(r.root), name(r.type), ids[i], r.rhs, first, r.metas.size(), swaps,
                     swaps & ~reg_swaps, r.tied, u128_lit(r.tie), maps, check, r.rho);
        first += r.metas.size();
    }
    std::println(os, "}};");
    std::println(os);
    std::println(os, "inline constexpr Root roots[] = {{");
    for (size_t i = 0, e = rewrites_.size(); i != e;) {
        auto j = i;
        while (j != e && rewrites_[j].root == rewrites_[i].root)
            ++j;
        std::println(os, "    {{{}, {}, {}}},", u128_lit(rewrites_[i].root), i, j - i);
        i = j;
    }
    std::println(os, "}};");
    std::println(os);
    // An empty array is ill-formed.
    if (convs_.empty()) fe::throwf("{}: there is no conversion", gen_.isel());
    std::println(os, "inline constexpr Conversion conversions[] = {{");
    for (const auto& c : convs_)
        std::println(os, "    {{\"{}\", \"{}\", Ty::{}, Ty::{}, {}, &build_{}}}, // {}", c.name, c.insns, name(c.from),
                     name(c.to), c.arity, c.rhs, c.rho);
    std::println(os, "}};");
    std::println(os);

    auto archs = gen_.archs();
    std::print(os, "inline constexpr std::string_view archs[] = {{");
    for (size_t a = 0; a != archs.size(); ++a)
        std::print(os, "{}\"{}\"", a == 0 ? "" : ", ", archs[a]);
    std::println(os, "}};");
    auto costs = [&](std::string_view name, const auto& rows) {
        std::println(os, "inline constexpr u32 {}[] = {{", name);
        for (const auto& r : rows)
            std::println(os, "    {}, // {}", fe::Join(r.costs, ", "), r.name);
        std::println(os, "}};");
    };
    costs("costs", rewrites_);
    costs("conversion_costs", convs_);
    std::println(os, "inline constexpr Chains chains[] = {{");
    for (size_t a = 0; a != archs.size(); ++a)
        std::println(os, "    Chains{{conversions, [](size_t n) {{ return conversion_costs[n * {} + {}]; }}}},",
                     archs.size(), a);
    std::println(os, "}};");
    std::println(os);
    std::println(os,
                 "inline constexpr Table table{{wants, all_uses, all_refs, matchers, rewrites, roots, conversions,");
    std::println(
        os, "                             archs, costs, conversion_costs, chains, Max_Refs, Max_Covers, Max_Metas}};");
    std::println(os, "// clang-format on");
    std::println(os);
    std::println(os, "}} // namespace mim::plug::{}::rules", gen_.backend());
}

std::string sig(const Table& t, u32 n, fe::View<Table::Meta> metas, bool reg) {
    const auto& x = t.nodes_[n];
    if (x.kind == Kind::Hole) {
        auto w = metas[size_t(x.val)].want;
        if (reg) w = rules::reg_of(w);
        return std::format("{}:{}", name(w), sig(t, metas[size_t(x.val)].type, metas, reg));
    }
    auto res = std::format("{}.{}(", size_t(x.kind), x.val);
    for (auto op : x.ops)
        res += sig(t, op, metas, reg) + ",";
    return res + ")";
}

/// The number of operands and of results of the instruction @p axm; lanes are one result, as in Target::result.
std::pair<size_t, size_t> arity(const Axm* axm) {
    auto pi    = axm->innermost_pi();
    auto codom = pi->codom();
    return {pi->dom()->num_projs(), is_flanes(codom) || is_ilanes(codom) ? 1 : codom->num_projs()};
}

using OpcodeRow = Gen::OpcodeRow;

/// A table `(n, ((arch, n'), …))`.
struct PerArch {
    const Def* entry = nullptr;
    u16 dflt         = 0;
    std::vector<std::pair<std::string, u16>> archs;

    u16 operator[](std::string_view arch) const {
        auto i = std::ranges::find(archs, arch, [](const auto& p) { return std::string_view(p.first); });
        return i == archs.end() ? dflt : i->second;
    }
};

/// The machine facts of a backend and the names of the instructions they are about.
struct FactTables {
    std::vector<Facts> facts;
    std::vector<Fixed> fixed;
    fe::Vector<OpcodeRow> opcodes;    ///< Sorted by base.
    std::vector<flags_t> noncommutes; ///< Instructions the catalog marks Commutes although they do not commute.
    std::array<std::array<std::string, 4>, 3> copies;
    const Def* copies_entry = nullptr;
    RegFile reg_file;
    Caps caps;
    PerArch vec_bits;
    PerArch gathers;
    std::vector<VOp> vops;
    std::vector<Untie> untie; ///< Sorted by base.
    std::vector<Share> shares;
    std::vector<flags_t> share_readers;
    const Def* shares_entry = nullptr;
    std::vector<Gen::ImmOp> imm_ops;
    std::vector<std::pair<std::string, Want>> imm_kinds; ///< The immediate kinds of the catalog that take no `reg_imm`.
    std::vector<const Axm*> axms;                        ///< The instructions they are about.

    std::string name(flags_t base) const { return axm(base)->sym().str(); }
    const Axm* axm(flags_t base) const { return *std::ranges::find(axms, base, &Axm::base); }
};

/// Reads the tables of the backend's family `facts`, see Gen::Annexes::facts.
FactTables read_facts(Gen& gen) {
    auto res    = FactTables();
    auto& facts = res.facts;
    auto& fixed = res.fixed;
    auto base   = gen.annexes().facts;
    if (base == 0) return res;

    auto& w         = gen.world();
    auto facts_base = Annex::flags(Annex::flags2plugin(base), Annex::flags2tag(base), 0);
    auto table      = [&w, facts_base](sub_t i) { return w.annex(facts_base + i); };

    auto insn = [&](const Def* def, const Def* at) {
        auto axm = def->isa<Axm>();
        if (!axm || (axm->plugin() != gen.backend_id() && axm->plugin() != Plugin_Id))
            at->blame("{}: `{}` is no instruction of `{}`", gen.isel(), def, gen.backend()).bail();
        if (!std::ranges::contains(res.axms, axm->base(), &Axm::base)) res.axms.emplace_back(axm);
        return axm;
    };
    auto row = [&](const Axm* axm) -> Facts& {
        for (auto& f : facts)
            if (f.base == axm->base()) return f;
        return facts.emplace_back(Facts{.base = axm->base()});
    };
    auto index = [&](const Def* def, size_t n, const Def* entry) {
        auto i = Lit::isa(def);
        if (!i || *i >= n) entry->blame("{}: `{}` is no index below {} in `{}`", gen.isel(), def, n, entry).bail();
        return u8(*i);
    };

    // A table of one row is that row, which starts with an instruction.
    auto tied = table(Annex::flags2sub(mach::facts::tied));
    for (auto entry : tied->num_projs() == 2 && tied->proj(2, 0)->isa<Axm>() ? DefVec{tied} : DefVec(tied->projs())) {
        if (entry->num_projs() != 2) tied->blame("{}: `{}` is no `(insn, i)`", gen.isel(), entry).bail();
        auto [op, i]  = entry->projs<2>();
        auto axm      = insn(op, entry);
        row(axm).tied = s8(index(i, arity(axm).first, entry));
    }
    for (auto commutes = table(Annex::flags2sub(mach::facts::commutes)); auto op : commutes->projs())
        row(insn(op, commutes)).commutes = true;
    for (auto noncommutes = table(Annex::flags2sub(mach::facts::noncommutes)); auto op : noncommutes->projs())
        res.noncommutes.emplace_back(insn(op, noncommutes)->base());
    for (auto keeps = table(Annex::flags2sub(mach::facts::keeps_flags)); auto op : keeps->projs())
        row(insn(op, keeps)).keeps_flags = true;
    for (auto sized = table(Annex::flags2sub(mach::facts::sized_by_op)); auto op : sized->projs())
        row(insn(op, sized)).sized_by_op = true;
    for (auto f : {mach::facts::operands, mach::facts::results}) {
        auto kind = f == mach::facts::operands ? Fixed::Operand : Fixed::Result;
        for (auto entry : table(Annex::flags2sub(f))->projs()) {
            auto [i, j, r]  = entry->projs<3>();
            auto axm        = insn(i, entry);
            auto [ops, res] = arity(axm);
            fixed.emplace_back(axm->base(), kind, index(j, kind == Fixed::Operand ? ops : res, entry), u8(Lit::as(r)));
        }
    }
    for (auto entry : table(Annex::flags2sub(mach::facts::clobbers))->projs()) {
        auto [i, r] = entry->projs<2>();
        fixed.emplace_back(insn(i, entry)->base(), Fixed::Clobber, u8(0), u8(Lit::as(r)));
    }

    for (auto entry : table(Annex::flags2sub(mach::facts::opcodes))->projs()) {
        auto [i, f, ops] = entry->projs<3>();
        auto& row        = res.opcodes.emplace_back(entry, insn(i, entry), tuple2str(f));
        for (size_t k = 0; k != 4; ++k)
            row.names[k] = tuple2str(ops->proj(4, k));
    }
    for (auto entry : table(Annex::flags2sub(mach::facts::vopcodes))->projs()) {
        auto [i, f, pe, ops] = entry->projs<4>();
        auto& row            = res.opcodes.emplace_back(entry, insn(i, entry), tuple2str(f));
        auto [p, e]          = pe->projs<2>([](const Def* d) { return Lit::isa(d); });
        // `(0, w)` is a lane of an integer vector of `w` bits.
        auto ilane = p == 0 && e && (*e == 8 || *e == 16 || *e == 32 || *e == 64);
        if (!p || !e || (*p == 0 && !ilane) || *p > 255 || *e > 255)
            entry->blame("{}: `{}` is no float or integer lane format in `{}`", gen.isel(), pe, entry).bail();
        row.format = {u8(*p), u8(*e)};
        for (size_t k = 0; k != 4; ++k)
            row.names[k] = tuple2str(ops->proj(4, k));
    }
    if (auto copies = table(Annex::flags2sub(mach::facts::copies)); copies->num_projs() != 0) {
        res.copies_entry = copies;
        for (size_t c = 0; c != 3; ++c)
            for (size_t k = 0; k != 4; ++k)
                res.copies[c][k] = tuple2str(copies->proj(3, c)->proj(4, k));
    }

    for (auto unary = table(Annex::flags2sub(mach::facts::unary)); auto op : unary->projs())
        row(insn(op, unary)).unary = true;

    auto nat = [&](const Def* def, const Def* entry) {
        auto n = Lit::isa<u64>(def);
        if (!n) entry->blame("{}: `{}` is no literal in `{}`", gen.isel(), def, entry).bail();
        return *n;
    };
    // A table with one entry per register class `Gpr`, `Vec`, `Mask`, and `Flags`.
    auto per_class = [&](auto f, auto&& each) {
        auto t = table(Annex::flags2sub(f));
        if (t->num_projs() != 4) t->blame("{}: `{}` has no entry per register class", gen.isel(), t).bail();
        for (size_t c = 0; c != 4; ++c)
            each(c, t->proj(4, c), t);
    };
    auto& rf = res.reg_file;
    per_class(mach::facts::num_regs, [&](size_t c, const Def* n, const Def* t) {
        auto k = nat(n, t);
        if (k > 64) t->blame("{}: more than 64 registers in `{}`", gen.isel(), t).bail();
        rf.num_regs[c] = u8(k);
    });
    auto reg = [&](size_t c, const Def* r, const Def* t) {
        auto k = nat(r, t);
        if (k >= rf.num_regs[c]) t->blame("{}: `{}` is no register of class {} in `{}`", gen.isel(), r, c, t).bail();
        return u8(k);
    };
    auto set = [&](auto f, decltype(rf.reserved)& bits) {
        per_class(f, [&](size_t c, const Def* regs, const Def* t) {
            for (auto r : regs->projs())
                bits[c] |= u64(1) << reg(c, r, t);
        });
    };
    auto list = [&](auto f, decltype(rf.arg_regs)& lists) {
        per_class(f, [&](size_t c, const Def* regs, const Def* t) {
            auto n = regs->num_projs();
            if (n > lists[c].regs.size()) t->blame("{}: too many registers in `{}`", gen.isel(), t).bail();
            lists[c].size = u8(n);
            for (size_t i = 0; i != n; ++i)
                lists[c].regs[i] = reg(c, regs->proj(n, i), t);
        });
    };
    set(mach::facts::reserved, rf.reserved);
    set(mach::facts::callee_saved, rf.callee_saved);
    per_class(mach::facts::saved_bits,
              [&](size_t c, const Def* b, const Def* t) { rf.saved_bits[c] = u16(nat(b, t)); });
    list(mach::facts::arg_regs, rf.arg_regs);
    list(mach::facts::ret_regs, rf.ret_regs);
    per_class(mach::facts::c_ret_regs, [&](size_t c, const Def* n, const Def* t) {
        if (nat(n, t) > rf.ret_regs[c].size)
            t->blame("{}: more C than other return registers in `{}`", gen.isel(), t).bail();
        rf.c_ret_regs[c] = u8(nat(n, t));
    });
    per_class(mach::facts::scratch, [&](size_t c, const Def* regs, const Def* t) {
        if (regs->num_projs() > 1) t->blame("{}: more than one scratch register in `{}`", gen.isel(), t).bail();
        if (regs->num_projs() == 1) rf.scratch[c] = s8(reg(c, regs, t));
    });
    if (auto t = table(Annex::flags2sub(mach::facts::sret_reg)); t->num_projs() != 0)
        rf.sret_reg = s8(reg(Target::Gpr, t, t));

    auto per_arch = [&](auto f) {
        auto t = table(Annex::flags2sub(f));
        if (t->num_projs() != 2) t->blame("{}: `{}` is no `(n, ((arch, n), …))`", gen.isel(), t).bail();
        auto res = PerArch{.entry = t, .dflt = u16(nat(t->proj(2, 0), t)), .archs = {}};
        for (auto arch : t->proj(2, 1)->projs()) {
            if (arch->num_projs() != 2) t->blame("{}: `{}` is no `(arch, n)` in `{}`", gen.isel(), arch, t).bail();
            res.archs.emplace_back(tuple2str(arch->proj(2, 0)), u16(nat(arch->proj(2, 1), t)));
        }
        return res;
    };
    res.vec_bits = per_arch(mach::facts::vec_bits);
    res.gathers  = per_arch(mach::facts::gathers);
    for (auto n : res.gathers.archs | std::views::values)
        if (n > u16(Target::Gathers::All))
            res.gathers.entry->blame("{}: {} is above 2 in `{}`", gen.isel(), n, res.gathers.entry).bail();
    for (auto t = table(Annex::flags2sub(mach::facts::scales)); auto c : t->projs()) {
        auto k = nat(c, t);
        if (k >= 64) t->blame("{}: no scale {} below 64 in `{}`", gen.isel(), k, t).bail();
        res.caps.scales |= u64(1) << k;
    }
    auto boolean = [&](auto f) {
        auto t = table(Annex::flags2sub(f));
        auto b = Lit::isa<bool>(t);
        if (!b) t->blame("{}: `{}` is no `Bool`", gen.isel(), t).bail();
        return *b;
    };
    res.caps.traps_div        = boolean(mach::facts::traps_div);
    res.caps.has_extrema      = boolean(mach::facts::has_extrema);
    res.caps.has_preds        = boolean(mach::facts::has_preds);
    res.caps.has_ivecs        = boolean(mach::facts::has_ivecs);
    res.caps.big_by_reference = boolean(mach::facts::big_by_reference);

    for (auto t = table(Annex::flags2sub(mach::facts::untie)); auto entry : t->projs()) {
        if (entry->num_projs() != 3) t->blame("{}: `{}` is no `(insn, twin, how)`", gen.isel(), entry).bail();
        auto [i, j, how] = entry->projs<3>();
        auto h           = nat(how, entry);
        if (h > encoding(mach::untie::dec)) entry->blame("{}: `{}` is no `mach.untie`", gen.isel(), how).bail();
        res.untie.emplace_back(insn(i, entry)->base(), insn(j, entry)->base(), u8(h));
    }
    auto shares = res.shares_entry = table(Annex::flags2sub(mach::facts::shares_flags));
    auto reader_sets               = DefMap<std::pair<size_t, size_t>>();
    for (auto entry : shares->projs()) {
        if (entry->num_projs() != 4)
            shares->blame("{}: `{}` is no `(insn, setter, how, readers)`", gen.isel(), entry).bail();
        auto [i, j, how, readers] = entry->projs<4>();
        auto h                    = nat(how, entry);
        if (h > encoding(mach::share::res)) entry->blame("{}: `{}` is no `mach.share`", gen.isel(), how).bail();
        auto [it, fresh] = reader_sets.emplace(readers, std::pair{res.share_readers.size(), size_t(0)});
        if (fresh) {
            for (auto r : readers->projs()) {
                auto axm = r->isa<Axm>();
                if (!axm || axm->plugin() != gen.backend_id())
                    entry->blame("{}: `{}` is no condition of `{}`", gen.isel(), r, gen.backend()).bail();
                res.share_readers.emplace_back(axm->flags());
            }
            it->second.second = res.share_readers.size();
        }
        auto [first, last] = it->second;
        res.shares.push_back({insn(i, entry)->base(), insn(j, entry)->base(), u8(h), 0, u16(first), u16(last)});
    }

    auto want = [&](const Def* marker, const Def* entry) {
        const auto& a = gen.annexes();
        auto m        = marker->isa<Axm>();
        auto flags    = m ? m->flags() : flags_t(0);
        auto res      = flags == a.reg_imm  ? std::optional(Want::RegImm)
                      : flags == a.reg_sh   ? std::optional(Want::RegSh)
                      : flags == a.reg_mask ? std::optional(Want::RegMask)
                                            : std::nullopt;
        if (!m || !res) entry->blame("{}: `{}` is no `reg_imm`, `reg_sh`, or `reg_mask`", gen.isel(), marker).bail();
        return *res;
    };
    // A table of one row is that row, whose last component is a marker.
    auto rows = [](const Def* t) {
        return t->num_projs() != 0 && t->proj(t->num_projs(), t->num_projs() - 1)->isa<Axm>() ? DefVec{t}
                                                                                              : DefVec(t->projs());
    };
    for (auto t = table(Annex::flags2sub(mach::facts::imm_ops)); auto entry : rows(t)) {
        if (entry->num_projs() != 3) t->blame("{}: `{}` is no `(insn, i, marker)`", gen.isel(), entry).bail();
        auto [i, j, marker] = entry->projs<3>();
        auto axm            = insn(i, entry);
        auto k              = nat(j, entry);
        if (k >= arity(axm).first) entry->blame("{}: `{}` has no operand {}", gen.isel(), i, k).bail();
        res.imm_ops.push_back({axm->base(), size_t(k), want(marker, entry)});
    }
    for (auto t = table(Annex::flags2sub(mach::facts::imm_kinds)); auto entry : rows(t)) {
        if (entry->num_projs() != 2) t->blame("{}: `{}` is no `(kind, marker)`", gen.isel(), entry).bail();
        auto [kind, marker] = entry->projs<2>();
        res.imm_kinds.emplace_back(tuple2str(kind), want(marker, entry));
    }

    std::ranges::sort(facts, {}, &Facts::base);
    std::ranges::stable_sort(res.untie, {}, &Untie::base);
    std::ranges::stable_sort(fixed, {}, &Fixed::base);
    std::ranges::stable_sort(res.opcodes, {}, [](const OpcodeRow& r) { return r.axm->base(); });
    return res;
}

/// The `+`-separated opcodes of @p names.
auto parts(std::string_view names) {
    return names | std::views::split('+') | std::views::transform([](auto w) { return std::string_view(w); });
}

/// The kinds of the operands `kind:$name` in @p list.
auto kinds(std::string_view list) {
    return words(list) | std::views::transform([](std::string_view w) { return w.substr(0, w.find(':')); });
}

bool is_flags(std::string_view reg) { return reg == "EFLAGS" || reg == "NZCV"; }

bool has(std::string_view list, auto pred) { return std::ranges::any_of(words(list), pred); }

/// Can a single opcode in the form @p form tie its result to an operand?
bool ties(std::string_view form) { return form.starts_with("rr") || form.starts_with("ri") || form.starts_with("rm"); }

/// The Mim operand index of the @p llvm-th operand of @p dom, skipping the implicit `mach.Flags` operands; -1 for a
/// memory instruction, whose operands LLVM orders otherwise, such as the address before the registers.
s8 mim_operand(const Def* dom, s8 llvm) {
    auto n = dom->num_projs();
    if (n != 0 && Axm::isa<mem::M>(dom->proj(n, 0))) return -1;
    for (size_t m = 0, k = 0; m != n; ++m)
        if (!Axm::isa<mach::Flags>(dom->proj(n, m)) && k++ == size_t(llvm)) return s8(m);
    return -1;
}

/// Adds to the facts what the single opcodes of an instruction's rows in `opcodes` say: the tie of one in a form that
/// `ties`, that a binary tied one commutes if each in the form `rr` does, and `keeps_flags` if no opcode of any row
/// defines the flags.
void derive(const Gen& gen, FactTables& t) {
    auto catalog = gen.catalog();
    for (auto i = t.opcodes.begin(); i != t.opcodes.end();) {
        auto axm = i->axm;
        // `read_facts` sorts the rows by base, so one instruction's rows are contiguous.
        auto rows = std::span(i, std::find_if(i, t.opcodes.end(), [&](const OpcodeRow& r) { return r.axm != axm; }));
        i += rows.size();
        auto f = std::ranges::find(t.facts, axm->base(), &Facts::base);
        if (f == t.facts.end())
            f = t.facts.insert(std::ranges::upper_bound(t.facts, axm->base(), {}, &Facts::base), {axm->base()});

        auto dom      = axm->innermost_pi()->dom();
        auto n        = dom->num_projs();
        auto flags_at = [&](size_t j) { return Axm::isa<mach::Flags>(dom->proj(n, j)) != nullptr; };
        auto keeps    = true;
        auto rr       = false;
        auto commutes = true;
        auto tied     = s8(-1);
        for (const auto& row : rows)
            for (const auto& names : row.names) {
                if (names.empty()) continue;
                for (auto name : parts(names))
                    if (auto op = lookup(catalog.opcodes, name); op && has(op->defs, is_flags)) keeps = false;
                auto op = mach::lookup(catalog.opcodes, std::string_view(names));
                if (!op) continue;
                if (row.form == "rr") {
                    rr = true;
                    commutes &= op->is(OpcodeFlags::Commutes);
                }
                if (tied < 0 && op->tied >= 0 && ties(row.form)) tied = mim_operand(dom, op->tied);
            }

        auto noncommutes = std::ranges::find(t.noncommutes, axm->base()) != t.noncommutes.end();
        f->keeps_flags |= keeps;
        if (f->tied < 0) f->tied = tied;
        f->commutes |= rr && commutes && !noncommutes && f->tied >= 0 && n == 2 && !flags_at(0) && !flags_at(1);
    }
}

/// Adds to `imm_ops` the last operand of an instruction whose form `ri` or `mi` is one opcode that takes it as an
/// immediate where the form `rr` or `mr` takes a register; the kind of that immediate picks its marker by `imm_kinds`.
void imm_ops(const Gen& gen, FactTables& t) {
    auto catalog = gen.catalog();
    for (const auto& row : t.opcodes) {
        if (row.format != Format{} || (row.form != "ri" && row.form != "mi")) continue;
        auto reg = row.form == "ri" ? "rr" : "mr";
        if (!std::ranges::any_of(t.opcodes, [&](const OpcodeRow& r) {
                return r.axm == row.axm && r.form == reg && r.format == Format{};
            }))
            continue;
        auto names = std::ranges::find_if(row.names, [](const std::string& n) { return !n.empty(); });
        auto op    = names == row.names.end() ? nullptr : lookup(catalog.opcodes, std::string_view(*names));
        if (!op) continue;
        auto ins = std::ranges::to<std::vector<std::string_view>>(kinds(op->ins));
        auto k   = std::ranges::find_if(ins, [&](auto kind) { return lookup(catalog.kinds, kind).imm; });
        if (k == ins.end()) continue;
        // The opcode's operands are the instruction's without its memory token and flags.
        auto dom = row.axm->innermost_pi()->dom();
        auto n   = dom->num_projs();
        auto i   = std::optional<size_t>();
        for (size_t m = 0, l = 0; m != n && !i; ++m)
            if (auto d = dom->proj(n, m);
                !Axm::isa<mem::M>(d) && !Axm::isa<mach::Flags>(d) && l++ == size_t(k - ins.begin()))
                i = m;
        if (!i || std::ranges::contains(t.imm_ops, std::pair(row.axm->base(), *i), [](const Gen::ImmOp& o) {
                return std::pair(o.base, o.index);
            }))
            continue;
        auto kind = std::ranges::find(t.imm_kinds, *k, [](const auto& p) { return std::string_view(p.first); });
        t.imm_ops.push_back({row.axm->base(), *i, kind == t.imm_kinds.end() ? Want::RegImm : kind->second});
    }
}

/// Sets the widths of each row of `shares_flags` at which the single `rr` opcode of its producer writes its whole
/// register.
void share_bits(const Gen& gen, FactTables& t) {
    auto catalog = gen.catalog();
    for (auto& share : t.shares) {
        auto row = std::ranges::find_if(t.opcodes, [&](const OpcodeRow& r) {
            return r.axm->base() == share.producer && r.form == "rr" && r.format == Format{};
        });
        if (row == t.opcodes.end())
            t.shares_entry
                ->blame("{}: `{}` in `{}` has no form `rr`", gen.isel(), t.name(share.producer), t.shares_entry)
                .bail();
        for (size_t k = 0; k != 4; ++k) {
            if (auto op = mach::lookup(catalog.opcodes, std::string_view(row->names[k])))
                for (auto out : kinds(op->outs)) {
                    if (lookup(catalog.kinds, out).reg_bits == u64(8) << k) share.bits |= u8(1) << k;
                    break;
                }
        }
    }
}

/// Checks the opcodes of @p row against the Catalog and a single one also against the facts of its instruction.
void check(const Gen& gen, const FactTables& t, const OpcodeRow& row) {
    auto catalog = gen.catalog();
    auto base    = row.axm->base();
    auto facts   = mach::lookup(t.facts, base);
    // A lane of format `(p, e)` has `p + e + 1` bits, one of `(0, w)` `w` bits.
    auto lane = row.format[0] == 0 ? u64(row.format[1]) : u64(row.format[0]) + row.format[1] + 1;
    for (size_t k = 0; k != 4; ++k) {
        auto w     = row.format == Format{} ? u64(8) << k : k == 0 ? lane : u64(64) << k;
        auto names = std::string_view(row.names[k]);
        if (names.empty()) continue;
        auto fail = [&](std::string_view name, std::string_view what) {
            row.entry
                ->blame("{}: `{}` for `{}` in the form `{}` at {} bits {}", gen.isel(), name, row.axm, row.form, w,
                        what)
                .bail();
        };

        const Opcode* op = nullptr;
        for (auto name : parts(names))
            if (!(op = lookup(catalog.opcodes, name))) fail(name, "is no opcode of the LLVM catalog");
        if (std::ranges::distance(parts(names)) != 1) continue;

        auto ins  = fe::Vector<std::string_view>();
        auto regs = fe::Vector<std::string_view>();
        for (auto k : kinds(op->outs))
            regs.emplace_back(k);
        for (auto k : kinds(op->ins)) {
            ins.emplace_back(k);
            regs.emplace_back(k);
        }
        auto form = std::string_view(row.form);

        if (facts && facts->keeps_flags && has(op->defs, is_flags))
            fail(op->name, "clobbers the flags, which `keeps_flags` says it leaves alone");
        if (op->tied >= 0) {
            auto tied = facts ? facts->tied : s8(-1);
            if (!ties(form)) tied = -1;
            if (auto m = mim_operand(row.axm->innermost_pi()->dom(), op->tied); m >= 0 && m != tied)
                fail(op->name, std::format("ties its result to input {}, unlike the facts", op->tied));
        }
        if (form == "rr" && facts && facts->commutes && !op->is(OpcodeFlags::Commutes))
            fail(op->name, "does not commute, unlike the facts");
        if (form == "rr")
            for (const auto& f : t.fixed) {
                if (f.base != base) continue;
                auto list = f.kind == Fixed::Operand ? op->uses : op->defs;
                if (!has(list, [&](auto r) { return gen.is_reg(f.reg, r); }))
                    fail(op->name, std::format("has no implicit register {} like the facts", f.reg));
            }

        auto kind = [&](std::string_view k) -> const mach::Kind& { return lookup(catalog.kinds, k); };
        auto imm  = [&](std::string_view k) { return kind(k).imm; };
        if (form.size() >= 2 && form[1] == 'i' && std::ranges::none_of(ins, imm)) fail(op->name, "takes no immediate");
        if (form.starts_with("rr") && std::ranges::any_of(ins, imm)) fail(op->name, "takes an immediate");
        if (form.size() >= 2 && (form[0] == 'm' || form[1] == 'm')) {
            auto mem = std::ranges::find_if(regs, [&](auto k) { return kind(k).mem; });
            if (mem == regs.end()) fail(op->name, "takes no memory operand");
            if (auto n = kind(*mem).mem_bits; n != 0 && n != w && form.size() == 2)
                fail(op->name, std::format("accesses {} bits of memory", n));
        }
        // An instruction in `sized_by_op` yields no register of its width, such as an AVX-512 mask.
        if (form.size() == 2)
            for (auto k : facts && facts->sized_by_op ? ins : regs)
                if (auto n = kind(k).reg_bits) {
                    if (n < w) fail(op->name, std::format("has a register of only {} bits", n));
                    break;
                }
    }
}

/// The C++ string literal of @p s.
std::string cstr(std::string_view s) {
    auto res = std::string("\"");
    for (auto c : s) {
        if (c == '"' || c == '\\') res += '\\';
        res += c;
    }
    return res + '"';
}

void write_facts(std::ostream& os, const Gen& gen, const FactTables& t) {
    auto kind = [](Fixed::Kind k) {
        return k == Fixed::Operand ? "Operand" : k == Fixed::Result ? "Result" : "Clobber";
    };
    std::println(os, "// Generated by `{}.gen`; do not edit.", gen.isel());
    std::println(os, "#pragma once");
    std::println(os);
    std::println(os, "#include <array>");
    std::println(os, "#include <string_view>");
    std::println(os);
    std::println(os, "#include <mim/plug/mach/catalog.h>");
    std::println(os, "#include <mim/plug/mach/facts.h>");
    std::println(os);
    std::println(os, "namespace mim::plug::{}::insn {{", gen.backend());
    std::println(os);
    std::println(os, "// clang-format off");
    // An empty std::array takes `{}`.
    auto open = [&](std::string_view type, std::string_view name, size_t n) {
        std::print(os, "inline constexpr std::array<mach::{}, {}> {}{{", type, n, name);
        std::println(os, "{}", n == 0 ? "" : "{");
    };
    auto close = [&](size_t n) { std::println(os, "{}}};", n == 0 ? "" : "}"); };
    open("Facts", "facts", t.facts.size());
    for (const auto& f : t.facts)
        std::println(os, "    {{{}, {}, {}, {}, {}, {}, {}, {}}}, // {}", u128_lit(f.base), int(f.tied), f.commutes,
                     f.keeps_flags, f.sized_by_op, f.unary, int(f.num_ops), int(f.num_res), t.name(f.base));
    close(t.facts.size());
    std::println(os);
    open("Fixed", "fixed", t.fixed.size());
    for (const auto& f : t.fixed)
        std::println(os, "    {{{}, mach::Fixed::{}, {}, {}}}, // {}", u128_lit(f.base), kind(f.kind), int(f.index),
                     int(f.reg), t.name(f.base));
    close(t.fixed.size());

    if (!t.opcodes.empty()) {
        auto catalog = gen.catalog();
        auto names   = fe::Vector<std::string_view>();
        for (const auto& row : t.opcodes)
            for (const auto& n : row.names)
                for (auto part : parts(n))
                    if (!part.empty()) names.emplace_back(part);
        for (size_t i = 0, e = names.size(); i != e; ++i)
            if (auto twin = gen.twin(*lookup(catalog.opcodes, names[i]))) names.emplace_back(twin->name);
        for (const auto& row : t.copies)
            for (const auto& n : row)
                if (!n.empty()) names.emplace_back(n);
        std::ranges::sort(names);
        auto [end, _] = std::ranges::unique(names);
        names.erase(end, names.end());

        auto a = catalog.archs.size();
        std::println(os);
        std::println(os, "inline constexpr std::array<std::string_view, {}> archs{{{{{}}}}};", a,
                     fe::Join(catalog.archs | std::views::transform(cstr), ", "));
        std::println(os);
        open("Opcode", "catalog", names.size());
        for (auto name : names) {
            auto op = lookup(catalog.opcodes, name);
            std::println(os, "    {{{}, {}, {}, {}, {}, mach::OpcodeFlags{{{}}}, {}, {}, {}, {}, {}}},", cstr(op->name),
                         cstr(op->asm_string), cstr(op->outs), cstr(op->ins), int(op->tied), int(op->flags),
                         cstr(op->defs), cstr(op->uses), cstr(op->predicates), cstr(op->assembles_to), int(op->size));
        }
        close(names.size());
        std::println(os);
        std::println(os, "inline constexpr std::array<mach::Cost, {} * {}> costs{{{{", a, names.size());
        for (auto name : names) {
            auto i = size_t(lookup(catalog.opcodes, name) - catalog.opcodes.data());
            std::print(os, "   ");
            for (const auto& c : catalog.costs.subspan(i * a, a))
                std::print(os, " {{{}, {}, {}}},", c.latency, c.uops, c.rthroughput);
            std::println(os, " // {}", name);
        }
        std::println(os, "}}}};");
        auto used = fe::Vector<const Alias*>();
        for (const auto& alias : catalog.aliases)
            if (std::ranges::binary_search(names, alias.opcode)) used.emplace_back(&alias);
        std::println(os);
        open("Alias", "aliases", used.size());
        for (auto alias : used)
            std::println(os, "    {{{}, {}, {}, {}}},", cstr(alias->opcode), cstr(alias->asm_string), cstr(alias->ops),
                         int(alias->priority));
        close(used.size());
        std::println(os);
        open("RegNames", "reg_names", catalog.reg_names.size());
        for (const auto& names : catalog.reg_names)
            std::println(os, "    {{{}}},", fe::Join(names | std::views::transform(cstr), ", "));
        close(catalog.reg_names.size());
        std::println(os);
        open("Kind", "kinds", catalog.kinds.size());
        for (const auto& k : catalog.kinds)
            std::println(os, "    {{{}, {}, {}, {}, {}, {}}},", cstr(k.kind), int(k.names), k.imm, k.mem, k.reg_bits,
                         k.mem_bits);
        close(catalog.kinds.size());
        std::println(os);
        open("Opcodes", "opcodes", t.opcodes.size());
        for (const auto& row : t.opcodes) {
            std::print(os, "    {{{}, {}, {{{}}}", u128_lit(row.axm->base()), cstr(row.form),
                       fe::Join(row.names | std::views::transform(cstr), ", "));
            auto pools = 0u;
            if (row.form == "rm" || row.form == "rmx")
                for (size_t k = 0; k != row.names.size(); ++k)
                    if (!row.names[k].empty() && gen.reads_pool(row.axm->base(), row.names[k])) pools |= 1u << k;
            if (row.format != Format{} || pools) std::print(os, ", {{{}, {}}}", row.format[0], row.format[1]);
            if (pools) std::print(os, ", {}", pools);
            std::println(os, "}}, // {}", t.name(row.axm->base()));
        }
        close(t.opcodes.size());
        std::println(os);
        std::println(os, "inline constexpr mach::Copies copies{{{{");
        for (const auto& row : t.copies)
            std::println(os, "    {{{}, {}, {}, {}}},", cstr(row[0]), cstr(row[1]), cstr(row[2]), cstr(row[3]));
        std::println(os, "}}}};");

        const auto& rf = t.reg_file;
        auto array     = [&](std::string_view field, const auto& xs, auto fmt) {
            std::println(os, "    .{} = {{{{{}}}}},", field, fe::Join(xs | std::views::transform(fmt), ", "));
        };
        auto num  = [](auto x) { return std::format("{}", int(x)); };
        auto hex  = [](u64 x) { return std::format("0x{:x}", x); };
        auto regs = [](const RegList& l) {
            auto regs = std::span(l.regs).first(l.size) | std::views::transform([](auto r) { return int(r); });
            return std::format("{{{}, {{{}}}}}", int(l.size), fe::Join(regs, ", "));
        };
        std::println(os);
        std::println(os, "inline constexpr mach::RegFile reg_file{{");
        array("num_regs", rf.num_regs, num);
        array("reserved", rf.reserved, hex);
        array("callee_saved", rf.callee_saved, hex);
        array("saved_bits", rf.saved_bits, num);
        array("arg_regs", rf.arg_regs, regs);
        array("ret_regs", rf.ret_regs, regs);
        array("c_ret_regs", rf.c_ret_regs, num);
        array("scratch", rf.scratch, num);
        std::println(os, "    .sret_reg = {},", int(rf.sret_reg));
        std::println(os, "}};");
        std::println(os);
        std::println(os, "inline constexpr mach::Caps caps{{");
        std::println(os, "    .scales = {},", hex(t.caps.scales));
        std::println(os, "    .traps_div = {},", t.caps.traps_div);
        std::println(os, "    .has_extrema = {},", t.caps.has_extrema);
        std::println(os, "    .has_preds = {},", t.caps.has_preds);
        std::println(os, "    .has_ivecs = {},", t.caps.has_ivecs);
        std::println(os, "    .big_by_reference = {},", t.caps.big_by_reference);
        std::println(os, "}};");
        std::println(os);
        for (auto [name, table] : {std::pair("vec_bits", &t.vec_bits), std::pair("gathers", &t.gathers)}) {
            auto ns = catalog.archs | std::views::transform([&](auto arch) { return (*table)[arch]; });
            std::println(os, "inline constexpr std::array<u16, {}> {}{{{{{}}}}};", a, name, fe::Join(ns, ", "));
        }
        std::println(os);
        open("VOp", "vops", t.vops.size());
        for (const auto& v : t.vops)
            std::println(os, "    {{{}, {}, {}}},", u128_lit(v.op), hex(v.lanes), v.vec_bits);
        close(t.vops.size());
        std::println(os);
        open("Untie", "untie", t.untie.size());
        for (const auto& u : t.untie)
            std::println(os, "    {{{}, {}, {}}}, // {} as {}", u128_lit(u.base), u128_lit(u.twin), int(u.how),
                         t.name(u.base), t.name(u.twin));
        close(t.untie.size());
        std::println(os);
        open("Share", "shares", t.shares.size());
        for (const auto& sh : t.shares)
            std::println(os, "    {{{}, {}, {}, {}, {}, {}}}, // {} and {}", u128_lit(sh.producer), u128_lit(sh.setter),
                         int(sh.how), hex(sh.bits), sh.first, sh.last, t.name(sh.producer), t.name(sh.setter));
        close(t.shares.size());
        std::println(os);
        std::print(os, "inline constexpr std::array<flags_t, {}> share_readers{{", t.share_readers.size());
        std::println(os, "{}", t.share_readers.empty() ? "" : "{");
        for (auto f : t.share_readers)
            std::println(os, "    {},", u128_lit(f));
        close(t.share_readers.size());
        std::println(os);
        std::println(
            os, "inline constexpr mach::Tables tables{{archs, catalog, costs, copies, facts, fixed, opcodes, "
                "aliases, reg_names, kinds, reg_file, caps, vec_bits, gathers, vops, untie, shares, share_readers}};");
    }
    std::println(os, "// clang-format on");
    std::println(os);
    std::println(os, "}} // namespace mim::plug::{}::insn", gen.backend());
}

} // namespace

u32 Gen::cost_by_form(const App* insn, size_t arch, const DefSet& imms) const {
    auto base = insn->axm()->base();
    if (Axm::isa<mach::Addr>(insn->type()) || base == Annex::base<mach::index>() || base == Annex::base<mach::slot>())
        return 0;
    auto rows = opcodes_ | std::views::filter([&](const OpcodeRow& r) { return r.axm->base() == base; });
    // The memory token, the flags, and an address are no operands of the form's width.
    auto dom = insn->axm()->innermost_pi()->dom();
    auto n   = dom->num_projs();
    auto ops = DefVec();
    for (size_t i = 0; i != n; ++i)
        if (auto op = insn->arg(n, i);
            !Axm::isa<mem::M>(op->type()) && !Axm::isa<mach::Flags>(op->type()) && !Axm::isa<mach::Addr>(op->type()))
            ops.emplace_back(op);
    auto b     = ops.empty() ? nullptr : ops.back();
    auto res_t = value(insn->type());
    // A store is as wide as what it stores.
    auto by_op = sized_by_op(facts(base), res_t);
    auto type  = !by_op ? res_t : Axm::isa<mem::M>(res_t) ? b->type() : ops.front()->type();
    auto of    = [&](std::string_view form, const Def* type) {
        return opcode_cost(opcodes_or_bail(insn, base, form, width(type), format(base, type)), arch);
    };
    auto either
        = [&](std::string_view reg) { return b ? this->either(insn, base, reg, type, b, arch, imms) : of(reg, type); };
    auto has = [&](std::string_view form) { return std::ranges::contains(rows, form, &OpcodeRow::form); };

    auto conv = by_op ? std::string() : std::format("rr{}", width(res_t));
    auto mem  = [&](std::string_view form) {
        return is_lit(b) && !opcodes(base, form, width(type), format(base, type)).empty();
    };
    auto form = pick_form(rows, &OpcodeRow::form, b && (is_lit(b) || is_log2(b)), mem, conv);
    if (form == "rr") return either("rr");
    if (!form.empty()) return form == conv ? of(conv, b->type()) : of(form, type);
    if (has("mr")) return either("mr");
    if (!has("ri")) insn->blame("{}: no form of `{}` in `{}.facts.opcodes` to price", isel(), insn, isel()).bail();
    return of("ri", type);
}

void mim_mach_gen(Gen& gen) {
    auto& lib  = *gen.driver().library();
    auto flags = std::vector<flags_t>();
    for (const auto& [f, _] : lib.annexes().flags2entry())
        if (Annex::flags2plugin(f) == gen.isel_id()) flags.emplace_back(f);
    std::ranges::sort(flags);

    auto facts = read_facts(gen);
    if (!facts.opcodes.empty() && gen.catalog().opcodes.empty())
        facts.opcodes.front()
            .entry->blame("{}: the table `opcodes` needs a catalog of LLVM's opcodes", gen.isel())
            .bail();
    derive(gen, facts);
    share_bits(gen, facts);
    imm_ops(gen, facts);
    for (auto& f : facts.facts) {
        auto [ops, res] = arity(facts.axm(f.base));
        f.num_ops       = u8(ops);
        f.num_res       = u8(res);
    }
    for (const auto& row : facts.opcodes)
        check(gen, facts, row);
    for (const auto& names : facts.copies)
        for (const auto& name : names)
            if (!name.empty() && !lookup(gen.catalog().opcodes, name))
                facts.copies_entry->blame("{}: `{}` is no opcode of the catalog", gen.isel(), name).bail();
    for (auto table : {&facts.vec_bits, &facts.gathers})
        for (const auto& [arch, _] : table->archs)
            if (!std::ranges::contains(gen.catalog().archs, std::string_view(arch)))
                table->entry->blame("{}: `{}` is no µarch of the catalog", gen.isel(), arch).bail();
    gen.facts_   = facts.facts;
    gen.opcodes_ = facts.opcodes;
    gen.copies_  = facts.copies;
    gen.imm_ops_ = facts.imm_ops;

    auto& w    = gen.world();
    auto table = Table(gen);
    table.commutes(w.annex(gen.annexes().commutes));
    table.universes(w.annex(gen.annexes().formats), w.annex(gen.annexes().sizes));
    for (auto f : flags)
        table.collect(w.annex(f));
    table.sort();

    if (auto name = arg_value(gen.args(), "facts")) {
        auto max   = std::ranges::max(gen.archs() | std::views::transform([&](auto a) { return facts.vec_bits[a]; }));
        facts.vops = table.vops(max);
        auto out   = Out(std::string(*name));
        write_facts(*out.os(), gen, facts);
    }

    auto out = Out(std::string(arg_value(gen.args(), "o", "output").value_or("-")));
    table.dump(*out.os());
}

} // namespace mim::plug::mach
