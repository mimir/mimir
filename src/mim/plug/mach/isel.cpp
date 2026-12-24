#include "mim/plug/mach/isel.h"

#include <algorithm>
#include <array>
#include <optional>
#include <print>
#include <span>

#include <pbqp/dot.h>
#include <pbqp/solver.h>

#include <mim/plugin.h>

#include <mim/plug/vec/vec.h>

namespace mim::plug::mach {

namespace {

/// Is @p def a memory operation, whose value is its second result?
bool mem_valued(const Def* def) {
    auto t = def->type();
    return t->num_projs() == 2 && Axm::isa<core::M>(t->proj(2, 0));
}

/// The continuation whose `mem.M` chain @p m is on.
Lam* chain(const Def* m) {
    for (;;) {
        if (auto ex = m->isa<Extract>()) m = ex->tuple();
        if (auto var = m->isa<Var>()) return var->binder()->isa<Lam>();
        auto app = m->isa<App>();
        if (!app) return nullptr;
        m = core::op_mem(app);
        if (!m) return nullptr;
    }
}

/// Does @p def depend on @p target without going through a mutable?
bool depends(const Def* def, const Def* target, DefSet& done) {
    if (def == target) return true;
    // An immutable is younger than its operands.
    if (def->gid() < target->gid()) return false;
    if (def->isa_mut() || !done.emplace(def).second) return false;
    for (auto op : def->ops())
        if (depends(op, target, done)) return true;
    return false;
}

constexpr pbqp::Cost Inf = pbqp::Cost::inf();

pbqp::Cost cost(u32 c) { return c == rules::Inf ? Inf : pbqp::Cost(c); }

/// Is @p def a Var or a projection of one?
bool is_param_var(const Def* def) {
    if (auto ex = def->isa<Extract>()) def = ex->tuple();
    return def->isa<Var>();
}

} // namespace

/*
 * Table
 */

/// The rewrites with the root axiom @p flags.
fe::View<rules::Rewrite> ISel::rewrites(flags_t flags) const {
    auto i = std::ranges::lower_bound(table_.roots, flags, {}, &rules::Root::flags);
    if (i == table_.roots.end() || i->flags != flags) return {};
    return table_.rewrites.subspan(i->first, i->num);
}

/// The root of the rules covering @p def: its axiom, or a rules::Other.
std::optional<flags_t> ISel::root_of(const Def* def) const {
    auto other = [this](rules::Other o) -> std::optional<flags_t> {
        auto flags = flags_t(u8(o));
        return rewrites(flags).empty() ? std::nullopt : std::optional(flags);
    };
    if (auto ex = def->isa<Extract>()) {
        auto [tuple, index] = unfuse(ex);
        if (!Lit::isa(index)) return flags_t(u8(rules::Other::Select));
        return is_lanes(tuple->type()) ? other(rules::Other::Lane) : std::nullopt;
    }
    // A vector that is only ever the operands of axioms is no value.
    if ((def->isa<Tuple>() || def->isa_imm<Pack>()) && is_lanes(def->type()) && !is_lit(def)
        && (!operands(def) || uses(def) != operands(def)))
        return other(def->isa<Tuple>() ? rules::Other::Tuple : rules::Other::Pack);
    auto [axm, curry, _] = Axm::get(def);
    if (!axm || curry) return {};
    if (!rewrites(axm->flags()).empty()) return axm->flags();
    return {};
}

pbqp::Cost ISel::conv(Ty from, Want want) const { return cost(table_.chains[arch_].conv(from, want)); }

/// The non-terminal of @p def, which is no node: a literal, a floating-point register, or a general-purpose one.
Ty ISel::leaf_ty(const Def* def) const {
    if (is_lit(def)) return Ty::Lit;
    return target_.cls(def) == Target::Vec ? Ty::FReg : Ty::Reg;
}

/// The hole of type @p want that @p def fills: a RegImm or RegSh is an immediate if @p def is a literal that fits.
Want ISel::resolve(const Def* def, Want want) const {
    if (auto l = rules::literal_of(want); l != want) return literal(def, l) ? l : rules::reg_of(want);
    return want;
}

/// An atomic rule has no inner nodes and only holes that every non-terminal converts into.
bool ISel::atomic(const rules::Rewrite& r) const {
    if (r.match->num_covers != 0) return false;
    for (size_t i = 0; i != r.num_metas; ++i)
        if (auto w = want_of(r, i); !rules::is_param(w) && !table_.chains[arch_].total(w)) return false;
    return true;
}

void ISel::append(const rules::Rewrite& rule, const Def* root, Alts& alts) {
    auto swaps  = rule.swaps;
    auto copies = ankerl::unordered_dense::map<u32, u32>();
    // Ascending subsets of `swaps`, so the rival of a swap comes first.
    for (u32 swap = 0;; swap = ((swap | ~swaps) + 1) & swaps) {
        auto rival = swap & rule.copy_swaps ? fe::lookup(copies, swap & ~rule.copy_swaps) : nullptr;
        if (auto c = append(rule, root, swap, rival ? std::optional(*rival) : std::nullopt, alts)) copies[swap] = *c;
        if (swap == swaps) break;
    }
}

std::optional<u32>
ISel::append(const rules::Rewrite& r, const Def* root, u32 swap, std::optional<u32> rival, Alts& alts) {
    const auto& m = *r.match;
    auto metas    = DefVec(table_.max_metas);
    auto refs     = DefVec(table_.max_refs);
    if (!m.fn(root, swap, metas.data(), refs.data())) return {};

    auto alt = Alt();
    alt.rule = &r;
    alt.covers.resize(m.num_covers);
    for (size_t j = 0; j != m.num_refs; ++j) {
        auto info                  = table_.refs[m.refs + j];
        auto ex                    = refs[j]->isa<Extract>();
        auto cover                 = ex ? ex->tuple() : refs[j];
        alt.covers[info.cover].def = cover;
        if (info.kind == rules::Ref::Mem && uses(refs[j]) != 1) return {};
    }

    // A pure inner node that something else uses is looked through: the match takes its operands but not the node.
    auto parent = fe::Vector<u8>(table_.max_covers);
    auto owner  = [&](u8 o) {
        while (o != 0 && alt.covers[o - 1].through)
            o = parent[o - 1];
        return o;
    };
    auto node    = [&](u8 o) { return o == 0 ? root : alt.covers[o - 1].def; };
    auto demands = [&](u8 o) -> auto& { return o == 0 ? alt.demands : alt.covers[o - 1].demands; };
    for (size_t j = 0; j != m.num_uses; ++j) {
        auto u = table_.uses[m.uses + j];
        auto o = owner(u.owner);
        if (u.ref) {
            auto def  = refs[u.index];
            auto c    = table_.refs[m.refs + u.index].cover;
            auto& cov = alt.covers[c];
            parent[c] = o;
            if (!root_of(cov.def)) return {};
            if (sole(node(u.owner), def) != cov.def) {
                if (mem_valued(cov.def) || c + 1u == r.maps) return {};
                cov.through = true;
                continue;
            }
            demands(o).emplace_back(Demand{def, Want::Reg, size_t(c) + 1});
        } else if (auto w = want_of(r, u.index); w == Want::Lit) {
            if (!is_lit(metas[u.index])) return {};
        } else if (w != Want::Param) {
            auto def = metas[u.index];
            auto rw  = resolve(def, w);
            if (rules::is_literal(rw) && !literal(def, rw)) return {};
            demands(o).emplace_back(Demand{def, rw});
        }
    }
    if (r.check) {
        auto holes
            = DefVec(r.num_metas, [&](size_t i) { return want_of(r, i) == Want::Lit ? rewrite(metas[i]) : nullptr; });
        if (!r.check(new_world(), holes.data())) return {};
    }
    for (size_t i = 0; i != r.num_metas; ++i)
        if (r.tied >> i & 1 && !target_.untied(r.tie) && overwritten(metas[i])) {
            ++alt.copies;
            alt.copy_cost += target_.copy_cost(target_.cls(metas[i]), target_.value_bits(metas[i]));
        }
    // Such a swap only differs from its rival in which operand it overwrites.
    if ((swap & r.copy_swaps) && !(rival && alt.copies < *rival)) return {};
    if (!holds(alt)) return {};
    alt.metas = DefVec(metas.begin(), metas.begin() + r.num_metas);
    auto res  = alt.copies;
    alts.emplace_back(std::move(alt));
    return res;
}

const Def* ISel::build(const Alt& alt) {
    const auto& r = *alt.rule;
    auto holes    = DefVec(r.num_metas, [&](size_t i) {
        // Normalizing the pattern may drop a parameter, such as the mode of a widening `core.conv.u`.
        if (!alt.metas[i]) return (const Def*)nullptr;
        auto w = want_of(r, i);
        return rules::is_param(w) ? rewrite(alt.metas[i]) : hole(alt.metas[i], resolve(alt.metas[i], w));
    });
    auto res      = r.build(new_world(), holes.data());
    if (!r.maps) return res;
    map(alt.covers[r.maps - 1].def, res);
    return res->proj(2, 1);
}

void ISel::match(const Def* def, Alts& alts) {
    auto r = root_of(def);
    if (!r) return;
    for (const auto& rule : rewrites(*r))
        append(rule, def, alts);
}

const App* ISel::sole(const Def* parent, const Def* def) const {
    if (auto ex = parent->isa<Extract>()) {
        auto [tuple, index] = unfuse(ex);
        auto in_tuple       = tuple == ex->tuple() && Lit::isa(tuple->arity()) && uses(tuple) == 1
                                ? std::ranges::count(tuple->projs(), def)
                                : 0;
        return (index == def) + in_tuple == 1 && uses(def) == 1 ? def->isa<App>() : nullptr;
    }
    auto app = parent->isa<App>();
    if (!app || !root_of(app) || uses(app->arg()) != 1) return nullptr;
    if (std::ranges::count(app->arg()->projs(), def) != 1) return nullptr;
    if (def->isa<Extract>() && key(def) != def) return sole_value(def);
    return uses(def) == 1 ? def->isa<App>() : nullptr;
}

bool ISel::holds(const Alt& alt) {
    // The replacement sits at the inner node whose memory it replaces, so all other nodes' holes must be there.
    auto maps = alt.rule->maps;
    if (!maps) return true;
    auto ld = alt.covers[maps - 1].def->as<App>();
    auto bb = chain(ld->arg(2, 0));
    if (!bb) return false;
    // `done` is shared, since a Def that does not reach `ld` never will.
    auto done = DefSet();
    for (size_t o = 0; o <= alt.covers.size(); ++o)
        if (o != maps)
            for (const auto& d : o == 0 ? alt.demands : alt.covers[o - 1].demands)
                if (!d.inner && (!d.def->in_scope(bb) || depends(d.def, ld, done))) return false;
    return true;
}

/*
 * Selection
 */

bool ISel::analyze() {
    arch_     = target_.arch_index();
    uses_     = UseMap(old_world());
    auto defs = DefVec(std::from_range, uses_.defs());
    // The operands `(v#0, v#1)` of an axiom or a select η-collapse into the vector `v`, so its lanes are nodes too.
    auto lanes   = DefSet();
    auto operand = [&](const Def* vec) {
        if (is_lanes(vec->type()) && !vec->isa<Tuple>() && !vec->isa_imm<Pack>())
            for (auto lane : vec->projs())
                lanes.emplace(lane);
    };
    for (auto def : defs)
        if (auto zip = Axm::isa<vec::pzip>(def);
            Axm::isa<view>(def) || Axm::isa<vwiden>(def) || (zip && vec::num_vecs(zip) == 1)) {
            continue;
        } else if (auto app = def->isa<App>(); app && app->axm()) {
            ++operands_[app->arg()];
            operand(app->arg());
        } else if (auto ex = def->isa<Extract>(); ex && !Lit::isa(ex->index())) {
            operand(ex->tuple());
        } else if (auto pack = def->isa_imm<Pack>(); pack && pack->elem() != pack->body()) {
            // The vector of a fused `‹2, 4; x›` is no Def of the program.
            if (is_lanes(pack->elem()->type())) lanes.emplace(pack->elem());
        }
    for (auto lane : lanes)
        if (!uses_.num_uses(lane)) defs.emplace_back(lane);
    for (auto mut : old_world().externals().muts())
        if (!uses_.num_uses(mut)) defs.emplace_back(mut);
    std::ranges::sort(defs, [](const Def* a, const Def* b) { return a->gid() < b->gid(); });

    auto nodes = DefVec();
    for (auto def : defs) {
        auto alts = Alts();
        match(def, alts);
        if (alts.empty()) continue;
        alts_[def] = std::move(alts);
        nodes.emplace_back(def);
    }

    // Each inner node of a match becomes an alternative of the node it covers; equal ones are one class.
    // A cover's operands follow it in preorder, so their classes are known before its own.
    auto resolve = [](const Alt& alt, fe::Span<Demand> demands) {
        for (auto& d : demands)
            if (d.inner) d.inner = alt.covers[d.inner - 1].inner;
    };
    auto throughs = DefSet();
    for (auto def : nodes)
        for (auto& alt : alts_[def]) {
            for (size_t j = alt.covers.size(); j-- != 0;) {
                auto& cover = alt.covers[j];
                if (cover.through) {
                    throughs.emplace(cover.def);
                    continue;
                }
                resolve(alt, cover.demands);
                auto& inner = alts_.at(cover.def);
                auto same   = [&](const Alt& a) { return !a.rule && std::ranges::equal(a.demands, cover.demands); };
                auto i      = std::ranges::find_if(inner, same);
                cover.inner = size_t(i - inner.begin()) + 1;
                if (i == inner.end()) {
                    auto a    = Alt();
                    a.demands = cover.demands;
                    inner.emplace_back(std::move(a));
                }
            }
            resolve(alt, alt.demands);
        }

    // A node whose value a non-node uses (a jump, a call) is converted into a register for it by `selected`.
    auto node_args = DefSet();
    for (auto def : nodes)
        if (auto ex = def->isa<Extract>())
            node_args.emplace(ex->tuple());
        else if (auto app = def->isa<App>())
            node_args.emplace(app->arg());
    auto escapes = DefSet();
    for (auto def : defs)
        if (!alts_.contains(def) && !node_args.contains(def) && key(def) == def)
            for (auto op : def->ops())
                if (op && alts_.contains(key(op))) escapes.emplace(key(op));
    // Every alternative of a user that needs the node's value is infinitely far from its dead one.
    for (auto def : throughs) {
        if (escapes.contains(def) || mem_valued(def)) continue;
        if (auto i = alts_.find(def); i != alts_.end()) i->second.emplace_back().dead = true;
    }

    auto graph = pbqp::Graph();
    auto ids   = DefMap<pbqp::NodeId>();
    for (auto def : nodes) {
        auto costs = pbqp::Costs();
        for (const auto& alt : alts_[def]) {
            auto c = alt.rule ? pbqp::Cost(table_.cost(*alt.rule, arch_) + alt.copy_cost) : pbqp::Cost(0);
            if (alt.rule && escapes.contains(def)) c += conv(alt.rule->type, rules::reg_want(alt.rule->type));
            for (const auto& d : alt.demands)
                if (!alts_.contains(key(d.def))) c += d.inner ? pbqp::Cost::inf() : leaf(d.def, d.want);
            costs.emplace_back(c);
        }
        ids[def] = graph.add(costs);
    }

    for (auto def : nodes) {
        const auto& alts = alts_[def];
        auto keys        = fe::Vector<DefVec>(alts.size());
        auto operands    = DefVec();
        auto seen        = DefSet();
        for (size_t i = 0; i != alts.size(); ++i)
            for (const auto& d : alts[i].demands) {
                auto op = keys[i].emplace_back(key(d.def));
                if (alts_.contains(op) && seen.emplace(op).second) operands.emplace_back(op);
            }
        for (auto op : operands) {
            const auto& op_alts = alts_[op];
            auto costs          = pbqp::Matrix(alts.size(), op_alts.size(), [&](size_t i, size_t j) {
                const auto& o = op_alts[j];
                auto c        = pbqp::Cost(0);
                for (size_t k = 0; k != alts[i].demands.size(); ++k) {
                    if (keys[i][k] != op) continue;
                    const auto& d = alts[i].demands[k];
                    if (d.inner)
                        c += !o.rule && j + 1 == d.inner ? 0 : pbqp::Cost::inf();
                    else
                        c += o.rule ? conv(o.rule->type, d.want) : pbqp::Cost::inf();
                }
                return c;
            });
            if (std::ranges::any_of(costs, [](pbqp::Cost c) { return c != 0; }))
                graph.add_edge_costs(ids[def], ids[op], costs);
        }
    }

    auto fallback = pbqp::Choices(graph.num_nodes(), 0);
    for (auto def : nodes) {
        auto i     = std::ranges::find_if(alts_[def], [this](const Alt& a) { return a.rule && atomic(*a.rule); });
        auto found = i != alts_[def].end();
        fallback[ids[def]] = found ? size_t(i - alts_[def].begin()) : 0;
#ifdef MIM_ENABLE_CHECKS
        if (!found) fe::throwf("{} isel: `{}` has no atomic rule", target_.name(), def);
#endif
    }
#ifdef MIM_ENABLE_CHECKS
    if (pbqp::evaluate(graph, fallback).is_inf()) fe::throwf("the atomic rules must cover the program");
#endif
    auto sol = pbqp::solve(graph);
    // RN is a heuristic that a dead alternative can mislead, so the cover without dead alternatives competes.
    auto deads = false;
    for (auto def : nodes)
        if (alts_[def].back().dead) {
            graph.node_costs(ids[def]).back() = Inf;
            deads                             = true;
        }
    if (deads)
        if (auto live = pbqp::solve(graph); live.cost < sol.cost) sol = std::move(live);
    log().d("{} isel: {} nodes, {} edges, cost {}", target_.name(), graph.num_nodes(), graph.num_edges(),
            sol.cost.value());
    // RN is a heuristic, but the atomic rules always remain a valid cover.
    const auto& picked = sol.feasible() ? sol.choices : fallback;
    if (auto d = arg_value(args(), "isel-dot")) {
        auto out = Out(std::string(*d));
        auto& os = *out.os();
        for (auto def : nodes)
            std::println(os, "// n{} = {}", ids[def], def);
        pbqp::write_dot(os, graph, picked);
    }
    for (auto def : nodes) {
        // Should a dead node be reached after all, its atomic rule builds it.
        auto c        = alts_[def][picked[ids[def]]].dead ? fallback[ids[def]] : picked[ids[def]];
        choices_[def] = c;
        for (const auto& cover : alts_[def][c].covers)
            if (!cover.through) roots_[cover.def] = def;
    }
    return false;
}

bool ISel::overwritten(const Def* def) const { return !is_lit(def) && !is_param_var(def) && uses(def) > 1; }

const App* ISel::sole_value(const Def* def) const {
    if (auto app = key(def)->isa<App>(); app != def && uses(def) == 1 && uses(app) == 2)
        if (auto m = app->proj(2, 0); m && uses(m) != 0) return app;
    return nullptr;
}

const Def* ISel::key(const Def* def) const {
    if (auto ex = def->isa<Extract>(); ex && Lit::isa(ex->index()) == 1)
        if (auto app = ex->tuple()->isa<App>(); app && root_of(app) && mem_valued(app)) return app;
    return def;
}

const Alt* ISel::choice(const Def* def) const {
    if (auto c = choices_.find(def); c != choices_.end()) return &alts_.at(def)[c->second];
    return nullptr;
}

/*
 * Replacement
 */

const Def* ISel::select(const Def* def) {
    if (auto i = repls_.find(def); i != repls_.end()) return i->second;
    auto alt = choice(def);
    auto res = build(*alt);
    if (!res) def->blame("{} backend: rule `{}` cannot select `{}`", target_.name(), alt->rule->name, def).bail();
    return repls_[def] = res;
}

const Def* ISel::selected(const Def* def) {
    auto alt = choice(def);
    if (!alt) return nullptr;
    if (alt->rule) return convert(select(def), alt->rule->type, rules::reg_want(alt->rule->type));
    // The root of the match covering this inner node builds it.
    rewrite(roots_.at(def));
    return lookup(def);
}

const Def* ISel::hole(const Def* def, Want want) {
    if (auto alt = choice(def); alt && alt->rule) return convert(select(def), alt->rule->type, want);
    // The value of a memory operation has the non-terminal of the operation's rule.
    if (auto app = key(def); app != def)
        if (auto alt = choice(app); alt && alt->rule) return convert(rewrite(def), alt->rule->type, want);
    return convert(rewrite(def), leaf_ty(def), want);
}

const Def* ISel::convert(const Def* x, Ty from, Want want) {
    auto& w = new_world();
    if (want == Want::Log2) return w.lit(x->type(), std::countr_zero(Lit::as<u64>(x)));
    if (rules::is_literal(want)) return x;
    if (is_lit(x) && (from == Ty::Reg || from == Ty::FReg)) from = Ty::Lit;
    auto to = table_.chains[arch_].target(from, want).first;
    for (auto t = from; t != to;) {
        auto c     = &table_.conversions[table_.chains[arch_].first[size_t(t)][size_t(to)]];
        auto holes = x->projs(c->arity);
        x          = c->build(w, holes.data());
        t          = c->to;
    }
    return x;
}

const Def* ISel::rewrite_imm_Extract(const Extract* ex) {
    if (auto res = selected(ex)) return res;
    return RWPhase::rewrite_imm_Extract(ex);
}

const Def* ISel::rewrite_imm_Tuple(const Tuple* tuple) {
    if (auto res = selected(tuple)) return res;
    return RWPhase::rewrite_imm_Tuple(tuple);
}

const Def* ISel::rewrite_imm_Pack(const Pack* pack) {
    if (auto res = selected(pack)) return res;
    if (auto elem = pack->elem(); elem != pack->body())
        if (auto res = selected(elem)) return new_world().pack(rewrite(pack->arity()), res);
    return RWPhase::rewrite_imm_Pack(pack);
}

const Def* ISel::rewrite_imm_App(const App* app) {
    auto& w = new_world();
    if (Axm::isa<core::M>(app)) return w.call<core::M>(w.lit_nat_0());
    if (auto res = selected(app)) return res;

    if (auto axm = app->axm(); axm && Target::is_lowered(axm) && !app->type()->isa<Pi>() && !app->type()->isa<Type>()
                               && !app->type()->isa<Nat>())
        app->blame("{} backend: instruction selection does not support `{}`", target_.name(), axm).bail();
    return RWPhase::rewrite_imm_App(app);
}

Phase* mim_mach_isel(World& world, flags_t annex, const rules::Table& table) {
    return new ISel(world, annex, Target::of(world.driver()), table);
}

} // namespace mim::plug::mach
