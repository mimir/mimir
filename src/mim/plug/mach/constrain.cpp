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
    auto phis          = Def2Def();
    if (auto to = jump_target(live, block))
        for (size_t j = 0, n = to->lam->num_vars(); j != n; ++j)
            phis.emplace(block.term()->arg(n, j), to->lam->var(n, j));

    auto all = [](const Def*) { return true; };
    block.backwards(all, [&](size_t i, const DefSet& after) {
        auto insn = block.insns[i];
        auto c    = target.constraint(insn);
        auto phi  = c.tied && c.results.empty() ? fe::lookup(phis, Target::result(insn, 0)) : nullptr;
        if (c.tied && (after.contains(c.ops[*c.tied]) || phi))
            if (auto untied = target.untie(insn, after, phi)) c = target.constraint(res[i].untied = untied);
        res[i].pre = copies(c, [&](const Def* v) { return after.contains(v); });
        for (auto [j, reg] : c.results)
            if (after.contains(Target::result(insn, j))) res[i].post.emplace_back(j, reg);
    });
    return res;
}

} // namespace

Lam* constrain_fun(const Liveness& live) {
    const auto& t = live.target();
    auto all      = fe::Vector<Splits>();
    for (const auto& block : live.blocks())
        all.emplace_back(splits(live, block));
    if (std::ranges::all_of(all | std::views::join,
                            [](const auto& s) { return !s.untied && s.pre.empty() && s.post.empty(); }))
        return live.fun();

    auto subst = Subst(live);
    auto& w    = subst.world();
    subst.renew_blocks();
    for (const auto& block : live.blocks())
        subst.set_version(block.lam->var(), subst.fresh(block.lam)->var());
    // A block comes after the block it is nested in, so a value is rebuilt before any block nested in its own.
    for (size_t b = 0; const auto& block : live.blocks()) {
        auto lam = block.lam;
        auto seg = subst.fresh(lam);
        subst.set_mem(core::mem_var(seg));
        // Ends the segment with a jump to a fresh one that takes the current memory and @p vals.
        auto split = [&](DefVec vals) {
            vals.insert(vals.begin(), subst.mem());
            auto next = w.mut_con(DefVec(vals.size(), [&](size_t i) { return vals[i]->type(); }))->set(lam->dbg());
            seg->set(w.lit_ff(), w.app(next, vals));
            seg = next;
            subst.set_mem(seg->var(vals.size(), 0));
        };

        for (size_t i = 0; const auto& [untied, pre, post] : all[b++]) {
            auto insn = block.insns[i++];
            auto src  = untied ? untied : insn;
            auto ops  = t.operands(src);
            for (auto& op : ops)
                op = subst.rewrite(op);

            if (auto n = pre.size()) {
                split(DefVec(n, [&](size_t k) { return ops[pre[k].first]; }));
                for (size_t k = 0; auto [j, reg] : pre) {
                    auto x = seg->var(n + 1, ++k)->set(ops[j]->sym());
                    ops[j] = reg ? t.in(t.cls(x), *reg, x) : x;
                }
            }

            auto new_app = t.rebuild(src, subst.mem(), ops);
            subst.set_mem(Target::next_mem(new_app));
            for (auto d : live.defs(insn))
                if (auto new_d = Target::reroot(d, insn, new_app)) subst.set_version(d, new_d);

            // A fixed result leaves its register right away, so its own live range is short.
            if (auto n = post.size()) {
                split(DefVec(n, [&](size_t k) {
                    auto [j, reg] = post[k];
                    return t.in(Target::Gpr, reg, Target::result(new_app, j));
                }));
                for (size_t k = 0; auto [j, _] : post)
                    subst.set_version(Target::result(insn, j), seg->var(n + 1, ++k));
            }
        }
        seg->set(w.lit_ff(), subst.rebuild(block.term()));
    }
    return subst.fun();
}

Lam* Constrain::visit(Lam* fun) { return constrain_fun(Liveness(target(), fun)); }

} // namespace mim::plug::mach
