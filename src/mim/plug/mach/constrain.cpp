#include <ranges>

#include "mim/plug/mach/liveness.h"
#include "mim/plug/mach/regalloc.h"
#include "mim/plug/mach/subst.h"

namespace mim::plug::mach {

namespace {

/// Per instruction, its Target::untie()d replacement, the copies() before it, and the fixed results that stay live
/// after it.
/// The last one is that of the terminator.
struct Split {
    const App* untied = nullptr;
    DefVec live; ///< The other values that the jump before it passes along with the copies.
    fe::Vector<std::pair<size_t, std::optional<size_t>>> pre;
    fe::Vector<std::pair<size_t, size_t>> post;
};
using Splits = fe::Vector<Split>;

/// With @p full, the jump before whatever restricts the registers of a class passes all live values of that class.
Splits splits(const Liveness& live, const Liveness::Block& block, bool full) {
    const auto& target = live.target();
    auto res           = Splits(block.insns.size() + 1);
    auto phis          = Def2Def();
    for (auto [x, a] : block.cfg->passes())
        phis.emplace(a, x);

    // What lives on has to avoid at least as many registers as what dies here, so Colorer decides it first.
    auto all = [&](const fe::Bitset& classes, const DefSet& after, Defs defs, Defs uses) {
        auto res = live.sorted(after);
        std::erase_if(res, [&](const Def* v) { return std::ranges::contains(defs, v); });
        for (auto v : uses)
            if (!after.contains(v)) res.emplace_back(v);
        std::erase_if(res, [&](const Def* v) { return !classes.test(target.cls(v)); });
        return res;
    };

    if (auto k = block.cfg->cont; k && full) {
        auto classes = fe::Bitset();
        for (auto v : live[k].live_in)
            if (auto cls = target.cls(v); cls != Target::Flags && cls != Target::Stack) classes.set(cls);
        res.back().live = all(classes, live[k].live_in, {}, block.term_uses);
    }

    auto every = [](const Def*) { return true; };
    block.backwards(every, [&](size_t i, const DefSet& after) {
        auto insn = block.insns[i];
        auto c    = target.constraint(insn);
        auto phi  = c.tied && c.results.empty() ? fe::lookup(phis, Target::result(insn, 0)) : nullptr;
        if (c.tied && (after.contains(c.ops[*c.tied]) || phi))
            if (auto untied = target.untie(insn, after, phi)) c = target.constraint(res[i].untied = untied);
        res[i].pre = copies(c, [&](const Def* v) { return after.contains(v); });
        for (auto [j, reg] : c.results)
            if (after.contains(Target::result(insn, j))) res[i].post.emplace_back(j, reg);

        if (!full) return;
        auto classes = fe::Bitset();
        for (auto [j, _] : c.fixed)
            classes.set(target.cls(c.ops[j]));
        if (!c.results.empty() || !c.clobbers.empty()) classes.set(Target::Gpr);
        res[i].live = all(classes, after, block.defs[i], live.kept(c, res[i].pre));
    });
    return res;
}

} // namespace

Lam* constrain_fun(const Liveness& live, bool full) {
    const auto& t = live.target();
    auto all      = fe::Vector<Splits>();
    for (const auto& block : live.blocks())
        all.emplace_back(splits(live, block, full));
    if (std::ranges::all_of(all | std::views::join, [](const auto& s) {
            return !s.untied && s.live.empty() && s.pre.empty() && s.post.empty();
        }))
        return live.fun();

    auto subst = Subst(live);
    auto& w    = subst.world();
    auto segs  = fe::Vector<std::pair<Lam*, Lam*>>(); // each with the one it is split from
    subst.renew_blocks();
    for (const auto& block : live.blocks())
        subst.set_version(block.lam->var(), subst.fresh(block.lam)->var());
    // A block comes after the block it is nested in, so a value is rebuilt before any block nested in its own.
    for (size_t b = 0; const auto& block : live.blocks()) {
        auto lam = block.lam;
        auto seg = subst.fresh(lam);
        subst.enter(block);
        // Ends the segment with a jump to a fresh one that takes the current memory, the values @p vals, whose new
        // versions its parameters are, and @p args.
        auto split = [&](Defs vals, Defs args) {
            auto ops = DefVec{subst.mem()};
            // A parameter of type `mach.Env` would make the segment a landing block.
            auto env = [](const Def* v) { return Axm::isa<Env>(v->type()) != nullptr; };
            for (auto v : vals)
                ops.emplace_back(env(v) ? w.call<view>(w.type_i64(), subst.rewrite(v)) : subst.rewrite(v));
            ops.insert(ops.end(), args.begin(), args.end());
            auto n    = ops.size();
            auto next = w.mut_con(DefVec(n, [&](size_t i) { return ops[i]->type(); }))->set(lam->dbg());
            segs.emplace_back(next, seg->set(w.lit_ff(), w.app(next, ops)));
            seg = next;
            subst.set_mem(seg->var(n, 0));
            for (size_t i = 0; auto v : vals) {
                auto x = seg->var(n, ++i)->set(v->sym());
                subst.set_version(v, env(v) ? w.call<view>(v->type(), x) : x);
            }
        };

        for (size_t i = 0; auto insn : block.insns) {
            const auto& [untied, vals, pre, post] = all[b][i++];
            auto src                              = untied ? untied : insn;
            auto ops                              = t.operands(src);
            if (!vals.empty() || !pre.empty())
                split(vals, DefVec(pre.size(), [&](size_t k) { return subst.rewrite(ops[pre[k].first]); }));
            for (auto& op : ops)
                op = subst.rewrite(op);
            for (size_t n = seg->num_vars(), k = n - pre.size(); auto [j, reg] : pre) {
                auto x = seg->var(n, k++)->set(ops[j]->sym());
                ops[j] = reg ? t.in(t.cls(x), *reg, x) : x;
            }

            auto new_app = t.rebuild(src, subst.mem(), ops);
            subst.set_mem(Target::next_mem(new_app));
            for (auto d : live.defs(insn))
                if (auto new_d = Target::reroot(d, insn, new_app)) subst.set_version(d, new_d);

            // A fixed result leaves its register right away, so its own live range is short.
            if (post.empty()) continue;
            split({}, DefVec(post.size(), [&](size_t k) {
                      auto [j, reg] = post[k];
                      return t.in(Target::Gpr, reg, Target::result(new_app, j));
                  }));
            for (size_t k = 0; auto [j, _] : post)
                subst.set_version(Target::result(insn, j), seg->var(post.size() + 1, ++k));
        }
        if (const auto& vals = all[b++].back().live; !vals.empty()) split(vals, {});
        seg->set(w.lit_ff(), subst.rebuild(block.term()));
        subst.leave(block);
    }
    for (auto [seg, outer] : segs)
        BlockRewriter::nest(seg, outer);
    return subst.fun();
}

Lam* Constrain::visit(Lam* fun) { return constrain_fun(Liveness(target(), fun)); }

} // namespace mim::plug::mach
