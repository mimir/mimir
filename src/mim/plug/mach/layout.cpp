#include "mim/plug/mach/layout.h"

#include <fe/worklist.h>

#include <mim/tuple.h>

namespace mim::plug::mach {

namespace {

/// The block that @p block should fall through to.
Lam* fall_through(const Liveness::Block& block) {
    auto term = block.term();
    if (called(block)) return Lam::isa_mut_basicblock(term->arg(term->num_args(), term->num_args() - 1));
    if (auto select = Select(term->callee())) return Lam::isa_mut_basicblock(select.ff());
    return Lam::isa_mut_basicblock(term->callee());
}

/// The successor of @p block to fall through to, if any: at a select, an unplaced target whose own fall-through
/// continues the chain and which lies in the deeper loop; the select's ff target breaks ties.
Lam* fall_through(const Liveness::Block& block, const LamSet& placed, const Liveness& live, const Layout& res) {
    auto select = Select(block.term()->callee());
    if (!select) return fall_through(block);
    Lam* lam   = nullptr;
    auto ends  = false;
    auto depth = uint32_t{};
    for (auto t : {select.ff(), select.tt()}) {
        auto bb = Lam::isa_mut_basicblock(t);
        if (!bb || !live.block(bb) || placed.contains(res.target(bb))) continue;
        auto s = fall_through(*live.block(bb));
        // A target like `fail` has basicblock type but is a unit of its own, so only one in `live` continues a chain.
        auto e = !s || !live.block(s);
        if (lam && (ends < e || (ends == e && depth >= live.block(bb)->node->loop_depth()))) continue;
        lam   = bb;
        ends  = e;
        depth = live.block(bb)->node->loop_depth();
    }
    return lam;
}

} // namespace

Layout layout(const Liveness& live, const LamSet& skip) {
    auto res  = Layout();
    auto jump = [&](Lam* lam) { return jump_target(live, *live.block(lam))->lam; };
    for (auto lam : skip) {
        auto seen = LamSet{lam};
        auto to   = jump(lam);
        while (skip.contains(to) && seen.emplace(to).second)
            to = jump(to);
        // A cycle of such blocks is an endless loop that keeps its jumps.
        if (!skip.contains(to)) res.forward[lam] = to;
    }

    auto latches = LamMap<fe::Vector<const Liveness::Block*>>();
    for (const auto& b : live.blocks())
        for (auto s : b.targets)
            if (auto h = live.block(res.target(live.blocks()[s].lam)); b.node->in_loop(h->node))
                latches[h->lam].emplace_back(&b);

    // Rotating a loop with one latch that can fall through to its header costs nothing per iteration.
    struct Loop {
        Lam* body;
        Lam* exit;
        Lam* latch;
    };
    auto loops = LamMap<Loop>();
    for (const auto& b : live.blocks() | std::views::drop(1)) {
        auto ls = fe::lookup(latches, b.lam);
        if (!b.node->is_recursive() || !ls || ls->size() != 1) continue;
        auto l = ls->front();
        if (res.forward.contains(l->lam) || l->lam == b.lam) continue;
        if (auto ft = fall_through(*l); !ft || res.target(ft) != b.lam) continue;
        if (auto select = Select(b.term()->callee())) {
            auto ff = Lam::isa_mut_basicblock(select.ff()), tt = Lam::isa_mut_basicblock(select.tt());
            if (!ff || !tt) continue;
            auto bf = live.block(res.target(ff)), bt = live.block(res.target(tt));
            if (!bf || !bt) continue;
            auto in_f = bf->node->in_loop(b.node), in_t = bt->node->in_loop(b.node);
            if (in_f == in_t) continue;
            auto [body, exit] = in_t ? std::pair(bt->lam, bf->lam) : std::pair(bf->lam, bt->lam);
            if (body != b.lam) loops[b.lam] = {body, exit, l->lam};
        }
    }

    // Duplicating a test saves the taken jump to it from each predecessor that does not fall through.
    const auto& target = live.target();
    for (const auto& b : live.blocks() | std::views::drop(1))
        if (Select(b.term()->callee()) && std::ranges::all_of(b.insns, [&](const App* insn) {
                return insn->num_projs() == 2 && target.is_flags(insn->proj(2, 1));
            }))
            res.dup.emplace(b.lam);

    auto placed   = LamSet();
    auto deferred = LamSet(), redirected = LamSet();
    auto rets  = fe::Vector<const Liveness::Block*>();
    auto queue = fe::VectorQueue<Lam*>();
    for (queue.push(live.fun()); !queue.empty(); queue.pop()) {
        // A block that returns ends its chain; scheduled last, a chain that branches to it can fall through.
        if (auto b = live.block(queue.front()); !placed.contains(queue.front()) && !fall_through(*b)) {
            placed.emplace(queue.front());
            rets.emplace_back(b);
            continue;
        }
        for (auto lam = queue.front(); lam && !placed.contains(lam);) {
            auto loop = fe::lookup(loops, lam);
            if (loop && deferred.emplace(lam).second) {
                queue.push(lam);
                lam = loop->body;
                continue;
            }
            if (loop && !placed.contains(loop->latch) && redirected.emplace(lam).second) {
                lam = loop->latch;
                continue;
            }
            placed.emplace(lam);
            auto b = live.block(lam);
            res.order.emplace_back(b);
            for (auto s : b->targets)
                queue.push(res.target(live.blocks()[s].lam));
            lam = loop ? loop->exit : fall_through(*b, placed, live, res);
            if (lam) lam = live.block(lam) ? res.target(lam) : nullptr;
        }
    }
    for (auto b : rets)
        res.order.emplace_back(b);
    return res;
}

} // namespace mim::plug::mach
