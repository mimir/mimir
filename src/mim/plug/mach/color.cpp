#include <print>
#include <ranges>

#include <pbqp/dot.h>
#include <pbqp/solver.h>

#include <mim/rewrite.h>

#include "mim/plug/mach/liveness.h"
#include "mim/plug/mach/regalloc.h"

namespace mim::plug::mach {

namespace {

using Rep = pbqp::Cost::Rep;

// The most that a value pays for the bytes of Target::extra_size, one each.
constexpr Rep Max_Size = 7;
// A callee-saved register costs a save and a restore once per function, so a value only pays a tie-breaker.
constexpr pbqp::Cost Callee_Saved = Max_Size + 1;
// Copies cost Target::copy_cost times this, so that Callee_Saved stays below the cheapest one.
constexpr Rep Unit = 2 * (Max_Size + 1);
// Each loop level multiplies how often a copy runs; the cap keeps sums of costs below Cost::inf.
constexpr Rep Loop_Weight    = 8;
constexpr uint32_t Max_Depth = 4;
// How often Colorer::solve tries before it gives up.
constexpr size_t Max_Rounds = 16;

Rep frequency(uint32_t loop_depth) {
    Rep res = 1;
    for (uint32_t d = std::min(loop_depth, Max_Depth); d != 0; --d)
        res *= Loop_Weight;
    return res;
}

Rep frequency(const Liveness::Block& block) { return frequency(block.node->loop_depth()); }

class Prune : public BlockRewriter {
public:
    Prune(const Liveness& live, const DefSet& dead)
        : BlockRewriter(live)
        , dead_(dead) {}

    const Def* rewrite(const Def* def) final {
        if (auto ex = def->isa<Extract>(); ex && target().is_mem(def))
            if (auto app = ex->tuple()->isa<App>(); app && dead_.contains(app)) return rewrite(target().prev_mem(app));
        return BlockRewriter::rewrite(def);
    }

private:
    const DefSet& dead_;
};

/// Removes dead instructions; returns the new version of @p fun, or @p fun itself if there were none.
Lam* prune(const Target& target, Lam* fun, const Liveness& live) {
    auto count = DefMap<size_t>();
    for_each_use(live, [&](const Def* u) { ++count[u]; });

    auto unused = [&](const Def* d) {
        auto n = fe::lookup(count, d);
        return !n || *n == 0;
    };
    auto dead = DefSet();
    for (bool todo = true; todo;) {
        todo = false;
        for (const auto& block : live.blocks() | std::views::reverse) {
            for (auto insn : block.insns | std::views::reverse) {
                if (dead.contains(insn) || !target.is_removable(insn)) continue;
                auto ds = live.defs(insn);
                if (ds.empty() || !std::ranges::all_of(ds, unused)) continue;
                dead.emplace(insn);
                todo = true;
                for (auto u : live.uses(insn))
                    --count[u];
            }
        }
    }
    if (dead.empty()) return fun;

    return Prune(live, dead).rewrite_blocks();
}

fe::Vector<size_t> allocatable(const Target& target, Liveness::Class cls) {
    auto res = fe::Vector<size_t>();
    for (size_t r = 0, e = target.num_regs(cls); r != e; ++r)
        if (!target.reserved(cls, r)) res.emplace_back(r);
    return res;
}

class Colorer {
public:
    Colorer(const Target& target,
            Lam* fun,
            const Liveness& live,
            const LamMap<Conv>& convs,
            bool known,
            bool own_results,
            Liveness::Class cls,
            std::ostream* dot)
        : target_(target)
        , fun_(fun)
        , live_(live)
        , convs_(convs)
        , known_(known)
        , own_results_(own_results)
        , cls_(cls)
        , dot_(dot)
        , allocatable_(allocatable(target, cls))
        , n_(allocatable_.size())
        , interfere_(n_, n_, [](size_t i, size_t j) { return i == j ? pbqp::Cost::inf() : 0; })
        , tie_(n_, n_, [](size_t i, size_t j) { return i == j ? 0 : pbqp::Cost::inf(); })
        , base_(n_,
                [&](size_t o) { return target.caller_saved(cls, allocatable_[o]) ? pbqp::Cost(0) : Callee_Saved; }) {}

    void run() {
        nodes();
        for (const auto& block : live_.blocks())
            interferences(
                live_, block, [&](const Def* v) { return ids_.contains(v); },
                [&](const Def* a, const Def* b) { link(a, b, interfere_); });
        constraints();
        sizes();
        copies();
        solve();
    }

    const DefMap<size_t>& regs() const { return regs_; }

private:
    void nodes();
    void constraints();
    void sizes();
    void copies();
    void solve();

    bool is_value(const Def* v) const { return mach::is_value(v, cls_, target_); }
    void add(const Def* v);
    std::optional<fe::Span<pbqp::Cost>> costs(const Def* v) {
        if (auto id = fe::lookup(ids_, target_.strip(v))) return graph_.node_costs(*id);
        return {};
    }
    /// Charges @p v the cost @p c in each register that satisfies @p pred.
    void charge(const Def* v, pbqp::Cost c, auto&& pred) {
        if (auto cs = costs(v))
            for (size_t o = 0; o != n_; ++o)
                if (pred(allocatable_[o])) (*cs)[o] += c;
    }
    void fix(const Def* v, size_t r) {
        charge(v, pbqp::Cost::inf(), [r](size_t reg) { return reg != r; });
    }
    void forbid(const Def* v, size_t r) {
        charge(v, pbqp::Cost::inf(), [r](size_t reg) { return reg == r; });
    }
    /// The cost of a copy of @p v that runs @p freq times.
    Rep copy(const Def* v, Rep freq) const {
        return Unit * Rep(target_.copy_cost(cls_, target_.value_bits(target_.strip(v)))) * freq;
    }
    /// Charges @p v a copy that runs @p freq times unless it is in @p r.
    void prefer(const Def* v, size_t r, Rep freq) {
        charge(v, copy(v, freq), [r](size_t reg) { return reg != r; });
    }
    void link(const Def* a, const Def* b, pbqp::MatrixView m) {
        a = target_.strip(a), b = target_.strip(b);
        if (a == b) return;
        if (auto i = fe::lookup(ids_, a))
            if (auto j = fe::lookup(ids_, b)) graph_.add_edge_costs(*i, *j, m);
    }
    void jump(Lam* target, const Def* arg, Rep freq) {
        auto n = target->num_vars();
        for (size_t k = 0; k != n; ++k) {
            auto x = target->var(n, k);
            if (!ids_.contains(target_.strip(x))) continue;
            auto c      = copy(x, freq);
            auto [m, _] = moves_.try_emplace(c, n_, n_, [c](size_t i, size_t j) { return i == j ? pbqp::Cost(0) : c; });
            link(arg->proj(n, k), x, m->second);
        }
    }

    const Target& target_;
    Lam* fun_;
    const Liveness& live_;
    const LamMap<Conv>& convs_;
    bool known_;
    bool own_results_;
    Liveness::Class cls_;
    std::ostream* dot_;
    const fe::Vector<size_t> allocatable_; ///< The register behind each option: all but the reserved ones.
    size_t n_;
    pbqp::Graph graph_;
    DefMap<pbqp::NodeId> ids_;
    DefVec values_;
    fe::Vector<size_t> points_; ///< Where each value is defined; a block's parameters share one.
    size_t num_points_ = 0;
    const pbqp::Matrix interfere_, tie_;
    ankerl::unordered_dense::map<Rep, pbqp::Matrix> moves_; ///< A copy of each cost.
    const pbqp::Costs base_;
    DefMap<size_t> regs_;
};

void Colorer::add(const Def* v) {
    ids_[v] = graph_.add(base_);
    values_.emplace_back(v);
    points_.emplace_back(num_points_);
}

/// Values are added in an order that respects dominance, which is the reverse of a PEO.
void Colorer::nodes() {
    for (const auto& block : live_.blocks()) {
        ++num_points_;
        for (auto x : live_.params(block))
            if (is_value(x) && live_.is_read(x)) add(x);
        for (auto insn : block.insns) {
            ++num_points_;
            auto implied = DefSet();
            for (auto [j, _] : target_.constraint(insn).results)
                implied.emplace(Target::result(insn, j));
            for (auto d : live_.defs(insn))
                if (is_value(d) && (live_.is_read(d) || implied.contains(d))) add(d);
        }
    }
}

void Colorer::constraints() {
    for (const auto& block : live_.blocks()) {
        for (auto insn : block.insns) {
            auto c = target_.constraint(insn);
            for (auto [j, r] : c.fixed)
                if (target_.cls(c.ops[j]) == cls_) fix(c.ops[j], r);
            // Fixed results and clobbers of an instruction are general-purpose registers.
            if (cls_ == Liveness::Gpr) {
                for (auto [j, r] : c.results)
                    fix(Target::result(insn, j), r);
                for (auto r : c.clobbers)
                    for (auto u : live_.uses(insn))
                        forbid(u, r);
            }
            if (c.tied && is_value(c.ops[*c.tied])) link(c.ops[*c.tied], Target::result(insn, 0), tie_);
        }
    }
}

void Colorer::sizes() {
    if (cls_ != Liveness::Gpr) return;
    auto matrix = pbqp::Matrix(values_.size(), n_);
    auto sizes  = matrix.span();
    for (const auto& block : live_.blocks()) {
        for (auto insn : block.insns) {
            auto defs = live_.defs(insn);
            auto tied = target_.constraint(insn).tied.has_value();
            for (size_t o = 0; o != n_; ++o) {
                auto size = Rep(target_.extra_size(insn, defs, allocatable_[o]));
                if (size == 0) continue;
                auto add = [&](const Def* v) {
                    if (auto id = fe::lookup(ids_, target_.strip(v))) sizes[*id, o] += size;
                };
                std::ranges::for_each(live_.uses(insn), add);
                if (!tied) std::ranges::for_each(defs, add);
            }
        }
    }
    for (size_t i = 0; i != values_.size(); ++i)
        for (size_t o = 0; o != n_; ++o)
            graph_.node_costs(i)[o] += std::min<pbqp::Cost>(sizes[i, o], Max_Size);
}

void Colorer::copies() {
    auto args = [&](const Def* arg, size_t n, size_t num, const Conv* conv, Rep freq) {
        auto locs = arg_locs(target_, arg, n, num, conv ? &conv->params : nullptr);
        for (size_t i = 0; i != num; ++i)
            if (auto x = arg->proj(n, i); is_value(x) && locs[i].reg) prefer(x, *locs[i].reg, freq);
    };
    if (!known_) args(fun_->var(), fun_->num_vars(), num_params(fun_), nullptr, 1);

    for (const auto& block : live_.blocks()) {
        auto term   = block.lam->body()->as<App>();
        auto callee = term->callee();
        auto freq   = frequency(block);
        if (callee == fun_->ret_var()) {
            if (own_results_) continue;
            // Emitter rejects a return beyond the C ABI's registers, which this version cannot tell.
            for (auto [a, loc] : ret_locs(target_, term->arg(), nullptr))
                if (is_value(a) && loc.reg) prefer(a, *loc.reg, freq);
        } else if (auto bb = Lam::isa_mut_basicblock(callee); bb && live_.block(bb)) {
            // An edge runs at most as often as either end.
            jump(bb, term->arg(), std::min(freq, frequency(*live_.block(bb))));
        } else if (auto bb = Lam::isa_mut_basicblock(callee)) {
            args(term->arg(), term->num_args(), term->num_args(), fe::lookup(convs_, bb), freq);
        } else if (auto f = Lam::isa_mut_returning(callee)) {
            auto conv = fe::lookup(convs_, f);
            args(term->arg(), term->num_args(), term->num_args() - 1, conv, freq);
            if (auto k = call_cont(live_, block)) {
                for (auto v : k->live_in)
                    charge(v, pbqp::Cost::inf(),
                           [&](size_t r) { return clobbered(target_, conv, cls_, r, target_.value_bits(v)); });
                for (auto [x, loc] : ret_locs(target_, k->lam->var(), conv ? &conv->results : nullptr))
                    if (is_value(x) && loc.reg) prefer(x, *loc.reg, freq);
            }
        }
    }
}

void Colorer::solve() {
    // RN decides an earlier definition first, as the PEO demands, and the most constrained of a point first.
    // Fixed registers void the PEO's guarantee, so another round decides the values in conflict before all others.
    auto order = fe::Vector<size_t>(values_.size(), [](size_t i) { return i; });
    auto fixed = fe::Vector<std::ptrdiff_t>(
        values_.size(), [&](size_t i) { return std::ranges::count(graph_.node_costs(i), pbqp::Cost::inf()); });
    auto failed   = fe::Vector<std::ptrdiff_t>(values_.size(), 0);
    auto priority = fe::Vector<size_t>(values_.size());
    auto attempt  = [&] {
        std::ranges::sort(order, {}, [&](size_t i) { return std::tuple(-failed[i], points_[i], -fixed[i], i); });
        for (size_t r = 0; r != order.size(); ++r)
            priority[order[r]] = order.size() - 1 - r;
        return pbqp::solve(graph_, priority);
    };
    auto sol = attempt();
    for (size_t round = 1; round != Max_Rounds && !sol.feasible(); ++round) {
        for (auto i : sol.conflicts)
            ++failed[i];
        sol = attempt();
    }
    if (dot_) {
        std::println(*dot_, "// fun {}", fun_);
        std::println(*dot_, "// registers: {}", fe::Join(allocatable_, " "));
        for (size_t i = 0; i != values_.size(); ++i)
            std::println(*dot_, "// n{} = {}", i, values_[i]);
        pbqp::write_dot(*dot_, graph_, sol.choices);
    }
    if (!sol.feasible()) {
        auto conflicts = DefVec();
        for (auto i : sol.conflicts)
            conflicts.emplace_back(values_[i]);
        fun_->blame("{} backend: cannot assign registers in `{}`; conflicting values: {}", target_.name(), fun_,
                    fe::Join(conflicts, ", "))
            .bail();
    }
    for (size_t i = 0; i != values_.size(); ++i)
        regs_[values_[i]] = allocatable_[sol.choices[i]];
}

/// Checks the invariants of an assignment over a Liveness of @p fun after Assign.
class Checker {
public:
    Checker(const Target& target, Lam* fun, const Liveness& live, const LamMap<Conv>& convs, Liveness::Class cls)
        : target_(target)
        , fun_(fun)
        , live_(live)
        , convs_(convs)
        , cls_(cls) {}

    void run();
    void flags();

private:
    bool is_value(const Def* v) const { return mach::is_value(v, cls_, target_); }
    void walk(const Def* def, const Def* at);
    std::optional<size_t> reg(const Def* v) const {
        if (auto r = fe::lookup(regs_, target_.strip(v))) return *r;
        return std::nullopt;
    }
    [[noreturn]] void fail(const Def* at, std::string msg) {
        at->blame("{} backend: register assignment of `{}`: {}", target_.name(), fun_, msg).bail();
    }

    const Target& target_;
    Lam* fun_;
    const Liveness& live_;
    const LamMap<Conv>& convs_;
    Liveness::Class cls_;
    DefMap<size_t> regs_;
};

void Checker::walk(const Def* def, const Def* at) {
    if (def->isa_mut() || def->is_closed() || target_.is_mem(def)) return;
    if (target_.is_in(def)) {
        auto v = target_.strip(def);
        if (target_.cls(v) != cls_) return;
        auto r        = Target::in_reg(def);
        auto [i, ins] = regs_.emplace(v, r);
        if (!live_.local(v) || !is_value(v)) fail(at, std::format("`{}` is no value", v));
        if (target_.reserved(cls_, r)) fail(at, std::format("`{}` is in a reserved register", v));
        if (!ins && i->second != r) fail(at, std::format("`{}` is in two registers", v));
        return;
    }
    if (live_.local(def)) {
        for (auto d : def->projs(target_.num_values(def)))
            if (is_value(d)) fail(at, std::format("`{}` is used without a register", d));
        return;
    }
    if (auto app = def->isa<App>(); app && target_.prev_mem(app)) fail(at, std::format("`{}` is off the chain", app));
    for (auto op : def->ops())
        walk(op, at);
}

void Checker::run() {
    for (const auto& block : live_.blocks()) {
        for (auto insn : block.insns) {
            walk(insn->callee(), insn);
            walk(insn->arg(), insn);
        }
        auto term = block.lam->body();
        walk(term, term);
    }

    for (const auto& block : live_.blocks()) {
        for (auto insn : block.insns) {
            auto c = target_.constraint(insn);
            for (auto [j, r] : c.fixed)
                if (target_.cls(c.ops[j]) == cls_ && (!target_.is_in(c.ops[j]) || Target::in_reg(c.ops[j]) != r))
                    fail(insn, std::format("operand `{}` is not in its fixed register", c.ops[j]));
            if (cls_ == Liveness::Gpr) {
                for (auto [j, r] : c.results) {
                    auto d = Target::result(insn, j);
                    if (regs_.emplace(d, r).first->second != r)
                        fail(insn, std::format("`{}` is not in its fixed register", d));
                }
                for (auto r : c.clobbers)
                    for (auto u : live_.uses(insn))
                        if (reg(u) == r) fail(insn, std::format("operand `{}` is in a clobbered register", u));
            }
            if (c.tied && is_value(c.ops[*c.tied]) && reg(c.ops[*c.tied]) != reg(Target::result(insn, 0)))
                fail(insn, std::format("`{}` is not in the register of operand `{}`", Target::result(insn, 0),
                                       c.ops[*c.tied]));
        }
    }

    for (const auto& block : live_.blocks()) {
        interferences(
            live_, block, [&](const Def* v) { return regs_.contains(v); },
            [&](const Def* a, const Def* b) {
                if (regs_[a] == regs_[b])
                    fail(block.lam, std::format("`{}` and `{}` interfere but share a register", a, b));
            });
        if (auto k = call_cont(live_, block))
            for (auto v : k->live_in)
                if (auto r = reg(v);
                    r && clobbered(target_, callee_conv(convs_, block), cls_, *r, target_.value_bits(v)))
                    fail(block.lam, std::format("`{}` lives across a call in a clobbered register", v));
    }
}

void Checker::flags() {
    for (const auto& block : live_.blocks()) {
        interferences(
            live_, block, [&](const Def* v) { return is_value(v); },
            [&](const Def* a, const Def* b) {
                fail(block.lam, std::format("`{}` and `{}` interfere but share the flags", a, b));
            });
        auto alive = DefSet();
        auto gen   = [&](const auto& values) {
            for (auto v : values)
                if (is_value(v)) alive.emplace(v);
        };
        gen(block.live_out);
        gen(block.term_uses);
        for (size_t i = block.insns.size(); i-- != 0;) {
            for (auto d : block.defs[i])
                alive.erase(d);
            if (!alive.empty() && target_.constraint(block.insns[i]).clobbers_flags)
                fail(block.insns[i],
                     std::format("`{}` lives across a clobber of the flags", live_.sorted(alive).front()));
            gen(block.uses[i]);
        }
        if (auto k = call_cont(live_, block); k && clobbered(target_, callee_conv(convs_, block), cls_, 0))
            for (auto v : k->live_in)
                if (is_value(v)) fail(block.lam, std::format("`{}` lives across a call that clobbers the flags", v));
    }
}

Conv convention(const Target& target,
                Lam* fun,
                const Liveness& live,
                const LamMap<Conv>& convs,
                const DefMap<size_t>& regs,
                bool own_results) {
    auto results = conv_results(target, live, regs, own_results);
    auto res     = Conv{.params = param_locs(target, live, regs), .results = std::move(results), .clobbers = {}};
    auto& cl     = res.clobbers;
    auto classes = {Liveness::Gpr, Liveness::Vec};
    for (auto cls : classes)
        if (target.num_regs(cls) != 0) cl[cls].set(target.ret_reg(cls, 0));
    for (auto cls : {Liveness::Mask, Liveness::Flags})
        for (size_t r = 0, e = target.num_regs(cls); r != e; ++r)
            cl[cls].set(r);
    for (auto [v, r] : regs)
        if (auto cls = target.cls(v); target.caller_saved(cls, r)) cl[cls].set(r);
    for (size_t i = 0, n = fun->num_vars(); i != res.params.size(); ++i)
        if (auto r = res.params[i].reg) cl[target.cls(fun->var(n, i))].set(*r);

    for (const auto& block : live.blocks()) {
        if (auto term = block.lam->body()->as<App>(); term->callee() == fun->ret_var())
            for (auto [a, loc] : ret_locs(target, term->arg(), &res.results))
                if (loc.reg) cl[target.cls(Target::strip(a))].set(*loc.reg);
        for (auto insn : block.insns) {
            auto c = target.constraint(insn);
            for (auto [_, r] : c.results)
                cl[Liveness::Gpr].set(r);
            for (auto r : c.clobbers)
                cl[Liveness::Gpr].set(r);
        }
        if (called(block)) {
            auto conv = callee_conv(convs, block);
            for (auto cls : classes)
                for (size_t r = 0, e = target.num_regs(cls); r != e; ++r)
                    if (clobbered(target, conv, cls, r)) cl[cls].set(r);
        }
    }
    return res;
}

} // namespace

Lam* color_fun(const Target& t,
               Lam* fun,
               Liveness live,
               LamMap<Conv>& convs,
               Lam* known,
               bool own_results,
               std::ostream* dot) {
    if (auto pruned = prune(t, fun, live); pruned != fun) fun = pruned, live = Liveness(t, fun);
    auto regs = DefMap<size_t>();
    for (auto cls : {Liveness::Gpr, Liveness::Vec, Liveness::Mask}) {
        if (t.num_regs(cls) == 0) continue;
        auto colorer = Colorer(t, fun, live, convs, known != nullptr, own_results, cls, dot);
        colorer.run();
        regs.insert(colorer.regs().begin(), colorer.regs().end());
    }
    if (known) convs[known] = convention(t, fun, live, convs, regs, own_results);
    fun = Assign(live, regs).rewrite_blocks();

    live = Liveness(t, fun);
    for (auto cls : {Liveness::Gpr, Liveness::Vec, Liveness::Mask})
        if (t.num_regs(cls) != 0) Checker(t, fun, live, convs, cls).run();
    if (t.num_regs(Liveness::Flags) == 1) Checker(t, fun, live, convs, Liveness::Flags).flags();
    return fun;
}

Lam* RegAlloc::visit(Lam* fun) {
    const auto& t = target();
    auto version  = spill_fun(t, fun, convs_, k_, known().contains(fun));
    auto live     = Liveness(t, version);
    if (auto constrained = constrain_fun(live); constrained != version)
        version = constrained, live = Liveness(t, version);
    return color_fun(t, version, std::move(live), convs_, known().contains(fun) ? fun : nullptr,
                     own_results().contains(fun), dot());
}

std::ostream* RegAlloc::dot() {
    if (auto d = arg_value(target_args(), "color-dot")) {
        if (dot_.name().empty()) dot_.name() = std::string(*d);
        return dot_.os();
    }
    return nullptr;
}

} // namespace mim::plug::mach
