#include <ranges>

#include "mim/plug/mach/liveness.h"
#include "mim/plug/mach/regalloc.h"
#include "mim/plug/mach/subst.h"

namespace mim::plug::mach {

namespace {

/// Per instruction, its Target::untie()d replacement, the copies() before it, and the fixed results that stay live
/// after it.
struct Split {
    const App* untied = nullptr;
    fe::Vector<std::pair<size_t, std::optional<size_t>>> pre;
    fe::Vector<std::pair<size_t, size_t>> post;
};
using Splits = fe::Vector<Split>;

Splits splits(const Liveness& live, const Liveness::Block& block) {
    const auto& target = live.target();
    auto res           = Splits(block.insns.size());
    auto after         = block.live_out;
    for (auto v : live.term_uses(block))
        after.emplace(v);
    auto phis = Def2Def();
    auto term = block.lam->body()->as<App>();
    if (auto k = Lam::isa_mut_basicblock(term->callee()); k && live.block(k))
        for (size_t j = 0, n = term->num_args(); j != n; ++j)
            phis.emplace(term->arg(n, j), k->var(n, j));

    for (size_t i = block.insns.size(); i-- != 0;) {
        auto insn = block.insns[i];
        auto c    = target.constraint(insn);
        auto phi  = c.tied && !c.results.size() ? fe::lookup(phis, Target::result(insn, 0)) : nullptr;
        if (c.tied && (after.contains(c.ops[*c.tied]) || phi))
            if (auto untied = target.untie(insn, after, phi)) c = target.constraint(res[i].untied = untied);
        res[i].pre = copies(c, [&](const Def* v) { return after.contains(v); });
        for (auto [j, reg] : c.results)
            if (after.contains(Target::result(insn, j))) res[i].post.emplace_back(j, reg);
        for (auto d : live.defs(insn))
            after.erase(d);
        for (auto u : live.uses(insn))
            after.emplace(u);
    }
    return res;
}

} // namespace

bool constrain_fun(const Liveness& live) {
    const auto& t = live.target();
    auto all      = fe::Vector<Splits>();
    for (const auto& block : live.blocks())
        all.emplace_back(splits(live, block));
    if (std::ranges::all_of(all | std::views::join,
                            [](const auto& s) { return !s.untied && s.pre.empty() && s.post.empty(); }))
        return false;

    auto& w  = live.blocks().front().lam->world();
    auto map = Def2Def();
    // A block comes after the block it is nested in, so a value is rebuilt before any block nested in its own.
    for (size_t b = 0; b != live.blocks().size(); ++b) {
        const auto& block = live.blocks()[b];
        auto lam          = block.lam;
        auto filter       = lam->filter();
        auto term         = lam->body()->as<App>();
        auto seg          = lam;
        auto m            = core::mem_var(lam);

        auto finish = [&](const Def* body) {
            if (seg != lam)
                seg->set(w.lit_ff(), body);
            else if (body != lam->body())
                lam->unset()->set(filter, body);
        };

        for (size_t i = 0; i != block.insns.size(); ++i) {
            auto insn  = block.insns[i];
            auto subst = Subst(t, w, map, m);
            auto ops   = t.operands(all[b][i].untied ? all[b][i].untied : insn);
            for (auto& op : ops)
                op = subst.rewrite(op);

            if (const auto& cps = all[b][i].pre; !cps.empty()) {
                auto dom  = DefVec{m->type()};
                auto args = DefVec{m};
                for (auto [j, _] : cps) {
                    dom.emplace_back(ops[j]->type());
                    args.emplace_back(ops[j]);
                }
                auto pre = w.mut_con(dom)->set(lam->dbg());
                finish(w.app(pre, w.tuple(args)));

                auto n = dom.size();
                seg    = pre;
                m      = pre->var(n, 0);
                for (size_t k = 0; auto [j, reg] : cps) {
                    auto x = pre->var(n, ++k)->set(ops[j]->sym());
                    ops[j] = reg ? t.in(Target::Gpr, *reg, x) : x;
                }
            }

            auto new_app = t.rebuild(all[b][i].untied ? all[b][i].untied : insn, m, ops);
            map[insn]    = new_app;
            m            = t.is_mem(new_app) ? new_app : new_app->proj(2, 0);

            // A fixed result leaves its register right away, so its own live range is short.
            if (const auto& post = all[b][i].post; !post.empty()) {
                auto dom  = DefVec{m->type()};
                auto args = DefVec{m};
                for (auto [j, reg] : post) {
                    auto v = Target::result(new_app, j);
                    dom.emplace_back(v->type());
                    args.emplace_back(t.in(Target::Gpr, reg, v));
                }
                auto next = w.mut_con(dom)->set(lam->dbg());
                finish(w.app(next, w.tuple(args)));

                auto n = dom.size();
                seg    = next;
                m      = next->var(n, 0);
                for (size_t k = 0; auto [j, _] : post)
                    map[Target::result(insn, j)] = next->var(n, ++k);
            }
        }
        finish(Subst(t, w, map, m).rewrite_jump(term));
    }
    return true;
}

void Constrain::visit(Lam* fun) { constrain_fun(Liveness(*this, fun)); }

} // namespace mim::plug::mach
