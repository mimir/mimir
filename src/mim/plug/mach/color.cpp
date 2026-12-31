#include <charconv>
#include <cmath>

#include <array>
#include <map>
#include <optional>
#include <print>
#include <ranges>

#include <pbqp/solver.h>

#include <mim/dot.h>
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

Rep frequency(const CFG::Block& block) {
    Rep res = 1;
    for (uint32_t d = std::min(block.loop_depth(), Max_Depth); d != 0; --d)
        res *= Loop_Weight;
    return res;
}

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

/// Removes dead instructions; returns the new version of the function of @p live, or the function itself if there were
/// none.
Lam* prune(const Liveness& live) {
    auto dead = DefSet();
    // A value is read after its definition, also in later blocks, so one pass backwards finds all.
    for (const auto& block : live.blocks() | std::views::reverse)
        for (size_t i = block.insns.size(); i-- != 0;) {
            const auto& ds = block.defs[i];
            if (live.target().is_removable(block.insns[i]) && !ds.empty()
                && std::ranges::none_of(ds, [&](const Def* d) { return live.is_read(d, dead); }))
                dead.emplace(block.insns[i]);
        }
    return dead.empty() ? live.fun() : Prune(live, dead).rewrite_blocks();
}

/// The registers of @p cls that register allocation may assign, as the options of a value.
fe::Vector<size_t> allocatable(const Target& target, Liveness::Class cls) {
    auto res = fe::Vector<size_t>();
    for (auto r : target.allocatable(cls))
        res.emplace_back(r);
    return res;
}

/// Assigns a register to each value of one class.
class Colorer {
public:
    Colorer(const Liveness& live, const LamMap<Conv>& convs, bool known, bool own_results, Liveness::Class cls)
        : target_(live.target())
        , live_(live)
        , convs_(convs)
        , known_(known)
        , own_results_(own_results)
        , cls_(cls)
        , style_(target_.driver().flags().dot_dark)
        , allocatable_(allocatable(target_, cls))
        , n_(allocatable_.size())
        , interfere_(n_, n_, [](size_t i, size_t j) { return i == j ? pbqp::Cost::inf() : 0; })
        , tie_(n_, n_, [](size_t i, size_t j) { return i == j ? 0 : pbqp::Cost::inf(); })
        , base_(n_,
                [&](size_t o) { return target_.caller_saved(cls, allocatable_[o]) ? pbqp::Cost(0) : Callee_Saved; }) {}

    void run() {
        nodes();
        for (const auto& block : live_.blocks())
            interferences(
                block, [&](const Def* v) { return fe::lookup(ids_, v); },
                [&](auto a, auto b) { graph_.add_edge_costs(a.second, b.second, interfere_); });
        constraints();
        sizes();
        copies();
        solve();
    }
    /// Writes the graph with the registers that run() chose.
    void dot(std::ostream& os) const;
    /// Adds the register of each value to @p regs, or bails if there is no assignment.
    void assign(DefMap<size_t>& regs) const;

private:
    void nodes();
    void constraints();
    void sizes();
    void copies();
    void solve();
    /// The table of the value @p id that @p op computes, with its registers by their cost.
    std::string dot_value(pbqp::NodeId id, std::string_view op) const;
    std::string dot_edge(pbqp::EdgeId id) const;

    std::string_view reg_name(const Def* v, pbqp::OptionId o) const {
        auto name = target_.reg_name(cls_, target_.value_bits(v), allocatable_[o]);
        if (name.starts_with('%')) name.remove_prefix(1);
        return name;
    }
    bool is_value(const Def* v) const { return mach::is_value(v, cls_, target_); }
    void add(const Def* v);
    /// How many options of each value cost ∞, by themselves or next to a value that has only one?
    fe::Vector<size_t> num_blocked() const;
    /// Charges @p v the cost @p c in each register that satisfies @p pred.
    void charge(const Def* v, pbqp::Cost c, auto&& pred) {
        if (auto id = fe::lookup(ids_, target_.strip(v)))
            for (size_t o = 0; o != n_; ++o)
                if (pred(allocatable_[o])) graph_.node_costs(*id)[o] += c;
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
    /// Charges each value that goes to a register at @p locs a copy that runs @p freq times unless it is in that one.
    void prefer(const Locs& locs, Rep freq) {
        for (auto [v, loc] : locs)
            if (loc.reg && is_value(v)) charge(v, copy(v, freq), [r = *loc.reg](size_t reg) { return reg != r; });
    }
    void link(const Def* a, const Def* b, pbqp::MatrixView m) {
        a = target_.strip(a), b = target_.strip(b);
        if (a == b) return;
        if (auto i = fe::lookup(ids_, a))
            if (auto j = fe::lookup(ids_, b)) graph_.add_edge_costs(*i, *j, m);
    }
    void jump(const CFG::Block& block, Rep freq) {
        // A parameter continues the argument of its first predecessor, so both pay for their register once.
        auto once = block.target->preds.front() == &block;
        for (auto [x, a] : block.passes()) {
            if (!ids_.contains(target_.strip(x))) continue;
            auto c      = copy(x, freq);
            auto [m, _] = moves_[once].try_emplace(c, n_, n_, [&](size_t i, size_t j) {
                return i != j ? c : once ? -base_[i].value() : 0;
            });
            link(a, x, m->second);
        }
    }

    const Target& target_;
    const Liveness& live_;
    const LamMap<Conv>& convs_;
    bool known_;
    bool own_results_;
    Liveness::Class cls_;
    dot::Style style_;
    const fe::Vector<size_t> allocatable_; ///< The register behind each option: all but the reserved ones.
    size_t n_;
    pbqp::Graph graph_;
    DefMap<pbqp::NodeId> ids_;
    DefVec values_;
    fe::Vector<size_t> points_; ///< Where each value is defined; a block's parameters share one.
    size_t num_points_ = 0;
    const pbqp::Matrix interfere_, tie_;
    std::array<ankerl::unordered_dense::map<Rep, pbqp::Matrix>, 2> moves_; ///< A copy of each cost.
    const pbqp::Costs base_;
    pbqp::Solution sol_;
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
        for (auto x : block.params)
            if (is_value(x) && live_.is_read(x)) add(x);
        for (auto insn : block.insns) {
            ++num_points_;
            auto fixed = [&](const Def* d) {
                return std::ranges::any_of(target_.constraint(insn).results,
                                           [&](auto r) { return Target::result(insn, r.first) == d; });
            };
            for (auto d : live_.defs(insn))
                if (is_value(d) && (live_.is_read(d) || fixed(d))) add(d);
        }
    }
}

void Colorer::constraints() {
    for (const auto& block : live_.blocks()) {
        for (auto insn : block.insns) {
            auto c = target_.constraint(insn);
            for (auto [j, r] : c.fixed)
                fix(c.ops[j], r);
            for (auto [j, r] : c.results)
                fix(Target::result(insn, j), r);
            // Clobbers are general-purpose registers.
            if (cls_ == Liveness::Gpr)
                for (auto r : c.clobbers)
                    for (auto u : live_.uses(insn))
                        forbid(u, r);
            if (c.tied) link(c.ops[*c.tied], Target::result(insn, 0), tie_);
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
    if (!known_) prefer(arg_locs(target_, live_.fun()->var(), nullptr), 1);

    for (const auto& block : live_.cfg().blocks()) {
        auto arg  = block.term()->arg();
        auto freq = frequency(block);
        if (block.landing) prefer(arg_locs(target_, block.lam->var(), nullptr), 1);
        if (block.end == CFG::Return) {
            // Emitter rejects a return beyond the C ABI's registers, which this version cannot tell.
            if (!own_results_) prefer(ret_locs(target_, arg, nullptr), freq);
        } else if (block.end == CFG::Jump) {
            // An edge runs at most as often as either end.
            jump(block, std::min(freq, frequency(*block.target)));
        } else if (block.end != CFG::Branch) {
            auto conv = block.callee ? fe::lookup(convs_, block.callee) : nullptr;
            prefer(arg_locs(target_, arg, conv), freq);
            if (auto k = block.cont) {
                for (auto v : live_[k].live_in)
                    charge(v, pbqp::Cost::inf(),
                           [&](size_t r) { return clobbered(target_, conv, cls_, r, target_.value_bits(v)); });
                prefer(ret_locs(target_, k->lam->var(), conv), freq);
            }
        }
    }
}

fe::Vector<size_t> Colorer::num_blocked() const {
    auto blocked = fe::Vector<fe::Bitset>(values_.size());
    auto only    = fe::Vector<std::optional<size_t>>(values_.size());
    for (size_t i = 0; i != values_.size(); ++i) {
        auto costs = graph_.node_costs(i);
        for (size_t o = 0; o != n_; ++o)
            if (costs[o].is_inf()) blocked[i].set(o);
        if (blocked[i].count() + 1 == n_)
            only[i] = std::ranges::find_if(costs, [](auto c) { return !c.is_inf(); }) - costs.begin();
    }

    for (auto e : graph_.edges()) {
        auto [a, b] = graph_.edge(e);
        for (auto [i, j] : {std::pair(a, b), std::pair(b, a)})
            if (only[j])
                for (auto m = graph_.edge_matrix(e, i); auto o : std::views::iota(size_t(0), n_))
                    if (m[o, *only[j]].is_inf()) blocked[i].set(o);
    }
    return fe::Vector<size_t>(values_.size(), [&](size_t i) { return blocked[i].count(); });
}

void Colorer::solve() {
    // RN decides an earlier definition first, as the PEO demands, and the most constrained of a point first.
    auto order   = fe::Vector<size_t>(values_.size(), [](size_t i) { return i; });
    auto blocked = num_blocked();
    std::ranges::sort(order, {}, [&](size_t i) { return std::tuple(points_[i], n_ - blocked[i], i); });
    auto priority = fe::Vector<size_t>(values_.size());
    for (size_t r = 0; r != order.size(); ++r)
        priority[order[r]] = order.size() - 1 - r;
    sol_ = pbqp::solve(graph_, priority);
}

void Colorer::assign(DefMap<size_t>& regs) const {
    if (!sol_.feasible()) {
        auto conflicts = DefVec();
        for (auto i : sol_.conflicts)
            conflicts.emplace_back(values_[i]);
        live_.fun()
            ->blame("{} backend: cannot assign registers in `{}`; conflicting values: {}", target_.name(), live_.fun(),
                    fe::Join(conflicts, ", "))
            .bail();
    }
    for (size_t i = 0; i != values_.size(); ++i)
        regs[values_[i]] = allocatable_[sol_.choices[i]];
}

/// @p names with each run of at least three numbered ones like `r8 r9 r10` abbreviated.
std::string ranges(fe::View<std::string_view> names) {
    auto split = [](std::string_view name) {
        auto i = name.find_last_not_of("0123456789") + 1;
        auto n = size_t(0);
        std::from_chars(name.data() + i, name.data() + name.size(), n);
        return std::tuple(name.substr(0, i), i != name.size(), n);
    };
    auto res = std::string();
    for (size_t i = 0; i != names.size();) {
        auto [prefix, numbered, first] = split(names[i]);
        auto j                         = i + 1;
        while (numbered && j != names.size() && split(names[j]) == std::tuple(prefix, true, first + (j - i)))
            ++j;
        if (j - i < 3) j = i + 1;
        if (!res.empty()) res += ' ';
        res += names[i];
        if (j - i > 1) std::format_to(std::back_inserter(res), "–{}", names[j - 1]);
        i = j;
    }
    return res;
}

/// The hue of the @p o-th register, far from those of its neighbors.
float hue(size_t o) { return std::fmod(float(o) * 0.618034f, 1.f); }

void Colorer::dot(std::ostream& os) const {
    if (values_.empty()) return;
    auto tab = fe::Tab::spaces();
    auto cls = Target::class_name(cls_);
    auto fun = live_.fun()->unique_name();
    style_.open(os, tab, "graph", std::format("{}: {}", fun, cls));
    // Otherwise, the layout of a dense graph takes minutes and crashes the playground's Graphviz.
    if (graph_.num_edges() > 500) std::println(os, "{}nslimit=1;nslimit1=1;mclimit=0.1;splines=line;", tab);
    std::println(os, "{}labelloc=t;", tab);
    std::println(os, "{}label=<<b>{}</b>: {} registers>;", tab, dot::html(fun), cls);
    std::println(os, "{}node [shape=plain];", tab);

    // Graphviz moves a node into each cluster whose edges mention it, so all edges come last.
    auto order = fe::Vector<std::pair<pbqp::NodeId, pbqp::NodeId>>();
    auto last  = fe::Vector<std::optional<pbqp::NodeId>>(live_.blocks().size());
    for (size_t b = 0; b != live_.blocks().size(); ++b) {
        const auto& block = live_.blocks()[b];
        // Invisible edges put a value below those defined before it, which are in this block or those it is nested in.
        auto& prev = last[b];
        if (const auto& preds = block.cfg->preds; preds.size() == 1) prev = last[preds.front()->index];
        auto row = [&](Defs defs, std::string_view op) {
            for (auto v : defs)
                if (auto id = fe::lookup(ids_, v)) {
                    std::println(os, "{}n{} [label=<{}>];", tab, *id, dot_value(*id, op));
                    if (prev) order.emplace_back(*prev, *id);
                    prev = *id;
                }
        };

        auto label = dot::html(block.lam->unique_name());
        if (auto freq = frequency(*block.cfg); freq != 1) label += std::format(" · weight {}", freq);
        std::println(os, "{}subgraph cluster_{} {{", tab, b);
        ++tab;
        std::println(os, "{}labeljust=l;{}", tab, style_.cluster(label, style_.dim()));
        row(block.params, "param");
        for (auto insn : block.insns)
            row(live_.defs(insn), Target::op_name(insn));
        --tab;
        std::println(os, "{}}}", tab);
    }

    for (auto [a, b] : order)
        std::println(os, "{}n{} -- n{} [style=invis,weight=10];", tab, a, b);
    for (auto e : graph_.edges()) {
        // Ids follow the order of definitions as well; `constraint=false` would make Graphviz fail on larger graphs.
        auto [a, b] = graph_.edge(e);
        std::println(os, "{}n{} -- n{} [weight=0,{}];", tab, std::min(a, b), std::max(a, b), dot_edge(e));
    }
    style_.close(os, tab);
}

std::string Colorer::dot_value(pbqp::NodeId id, std::string_view op) const {
    auto v      = values_[id];
    auto choice = sol_.choices[id];
    auto costs  = graph_.node_costs(id);
    auto regs   = std::map<pbqp::Cost, fe::Vector<std::string_view>>();
    for (size_t o = 0; o != n_; ++o)
        regs[costs[o]].emplace_back(reg_name(v, o));

    auto title
        = std::format("<b>{}</b> {} = {}", reg_name(v, choice), dot::html(std::format("{}", v), 24), dot::html(op));
    auto res = style_.table(hue(choice), title, 2);
    for (const auto& [cost, names] : regs) {
        auto [open, close] = cost == costs[choice] ? std::pair("<b>", "</b>") : std::pair("", "");
        res += std::format(R"(<tr><td align="right">{0}{1}{2}</td><td align="left">{0}{3}{2}</td></tr>)", open,
                           cost.is_inf() ? "∞" : std::format("{}", cost.value()), close, ranges(names));
    }
    return res + "</table>";
}

/// Every edge has one cost for different registers.
std::string Colorer::dot_edge(pbqp::EdgeId id) const {
    const auto& choices = sol_.choices;
    auto [a, b]         = graph_.edge(id);
    auto matrix         = graph_.edge_matrix(id);
    auto cost           = matrix[choices[a], choices[b]];
    auto differ         = n_ > 1 ? matrix[0, 1] : pbqp::Cost(0);
    for (size_t i = 0; i != n_; ++i)
        for (size_t j = 0; j != n_; ++j)
            assert((i == j || matrix[i, j] == differ) && "dot_edge: distinguishes different registers");

    if (cost.is_inf()) return std::format("penwidth=4,color=\"{}\",label=\"conflict\"", style_.line(dot::Red));
    if (differ == 0) return std::format("color=\"{}\"", style_.dim());
    if (differ.is_inf()) return "penwidth=2.5,label=\"tied\"";
    auto paid = choices[a] != choices[b];
    return std::format("penwidth=1.5,style={},color=\"{}\",label=\"{} {}\"", matrix[0, 0].is_inf() ? "solid" : "dashed",
                       style_.line(paid ? dot::Red : dot::Green), paid ? "copy" : "saves",
                       differ.value() - (paid ? 0 : cost.value()));
}

/// Checks the invariants of an assignment over a Liveness of the function after Assign.
class Checker {
public:
    Checker(const Liveness& live, const LamMap<Conv>& convs, Liveness::Class cls)
        : target_(live.target())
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
        at->blame("{} backend: register assignment of `{}`: {}", target_.name(), live_.fun(), msg).bail();
    }

    const Target& target_;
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
        walk(block.term(), block.term());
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
            block, [&](const Def* v) { return fe::lookup(regs_, v); },
            [&](auto a, auto b) {
                if (a.second == b.second)
                    fail(block.lam, std::format("`{}` and `{}` interfere but share a register", a.first, b.first));
            });
        if (auto k = block.cfg->cont)
            for (auto v : live_[k].live_in)
                if (auto r = reg(v);
                    r && clobbered(target_, callee_conv(convs_, *block.cfg), cls_, *r, target_.value_bits(v)))
                    fail(block.lam, std::format("`{}` lives across a call in a clobbered register", v));
    }
}

void Checker::flags() {
    auto is_flags = [&](const Def* v) { return is_value(v); };
    auto key      = [&](const Def* v) { return is_value(v) ? std::optional(0uz) : std::nullopt; };
    for (const auto& block : live_.blocks()) {
        interferences(block, key, [&](auto a, auto b) {
            fail(block.lam, std::format("`{}` and `{}` interfere but share the flags", a.first, b.first));
        });
        block.backwards(is_flags, [&](size_t i, DefSet& alive) {
            for (auto d : block.defs[i])
                alive.erase(d);
            auto insn = block.insns[i];
            if (!alive.empty() && target_.constraint(insn).clobbers_flags)
                fail(insn, std::format("`{}` lives across a clobber of the flags", live_.sorted(alive).front()));
        });
        if (auto k = block.cfg->cont; k && clobbered(target_, callee_conv(convs_, *block.cfg), cls_, 0))
            for (auto v : live_[k].live_in)
                if (is_value(v)) fail(block.lam, std::format("`{}` lives across a call that clobbers the flags", v));
    }
}

/// The Conv of the known() function of @p live with the registers that a call of it clobbers.
Conv convention(const Liveness& live, const LamMap<Conv>& convs, const DefMap<size_t>& regs, bool own_results) {
    const auto& target = live.target();
    auto res           = Conv(live, regs, own_results);
    auto& cl           = res.clobbers;
    auto classes       = {Liveness::Gpr, Liveness::Vec};
    auto occupy        = [&](const Locs& locs) {
        for (auto [v, loc] : locs)
            if (loc.reg) cl[target.cls(Target::strip(v))].set(*loc.reg);
    };
    for (auto cls : classes)
        if (target.num_regs(cls) != 0) cl[cls].set(target.ret_reg(cls, 0));
    for (auto cls : {Liveness::Mask, Liveness::Flags})
        cl[cls] = fe::Bitset(target.num_regs(cls), true);
    for (auto [v, r] : regs)
        if (auto cls = target.cls(v); target.caller_saved(cls, r)) cl[cls].set(r);
    occupy(arg_locs(target, live.fun()->var(), &res));

    for (const auto& block : live.blocks()) {
        if (block.cfg->end == CFG::Return) occupy(ret_locs(target, block.term()->arg(), &res));
        for (auto insn : block.insns) {
            auto c = target.constraint(insn);
            for (auto [_, r] : c.results)
                cl[Liveness::Gpr].set(r);
            for (auto r : c.clobbers)
                cl[Liveness::Gpr].set(r);
        }
        if (block.cfg->end == CFG::Call) {
            auto conv = callee_conv(convs, *block.cfg);
            for (auto cls : classes)
                for (size_t r = 0, e = target.num_regs(cls); r != e; ++r)
                    if (clobbered(target, conv, cls, r)) cl[cls].set(r);
        }
    }
    return res;
}

} // namespace

Lam* color_fun(Liveness live, LamMap<Conv>& convs, Lam* known, bool own_results, std::ostream* dot) {
    const auto& t = live.target();
    auto regs     = DefMap<size_t>();
    for (auto cls : {Liveness::Gpr, Liveness::Vec, Liveness::Mask}) {
        if (!live.has(cls)) continue;
        auto colorer = Colorer(live, convs, known, own_results, cls);
        colorer.run();
        if (dot) colorer.dot(*dot);
        colorer.assign(regs);
    }
    if (known) convs[known] = convention(live, convs, regs, own_results);

    live = Liveness(t, Assign(live, regs).rewrite_blocks());
    for (auto cls : {Liveness::Gpr, Liveness::Vec, Liveness::Mask})
        if (cls == Liveness::Gpr || live.has(cls)) Checker(live, convs, cls).run();
    if (live.has(Liveness::Flags)) Checker(live, convs, Liveness::Flags).flags();
    return live.fun();
}

Lam* RegAlloc::visit(Lam* fun) {
    auto is_known = known().contains(fun);
    auto live     = spill_fun(target(), fun, convs_, k_, is_known);
    if (auto constrained = constrain_fun(live); constrained != live.fun()) live = Liveness(target(), constrained);
    if (auto pruned = prune(live); pruned != live.fun()) live = Liveness(target(), pruned);
    if (auto os = in_dot_.os()) dot_fun(live, *os);
    return color_fun(std::move(live), convs_, is_known ? fun : nullptr, own_results().contains(fun), dot_.os());
}

} // namespace mim::plug::mach
