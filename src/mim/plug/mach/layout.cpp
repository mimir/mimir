#include "mim/plug/mach/layout.h"

#include <optional>
#include <ranges>

#include <fe/worklist.h>

namespace mim::plug::mach {

namespace {

using Block = CFG::Block;

/// The block that @p b should fall through to.
const Block* fall_through(const Block* b) {
    if (b->end == CFG::Branch) return b->succs.front();
    return b->target ? b->target : b->cont;
}

/// The successor of @p b to fall through to, if any: at a branch, an unplaced target whose own fall-through
/// continues the chain and which lies in the deeper loop; the else target breaks ties.
const Block* fall_through(const Block* b, const fe::Bitset& placed, const Layout& layout) {
    if (b->end != CFG::Branch) return fall_through(b);
    const Block* res = nullptr;
    auto ends        = false;
    for (auto s : b->succs) {
        if (placed.test(layout.target(s)->index)) continue;
        auto e = !fall_through(s);
        if (res && (ends < e || (ends == e && res->loop_depth() >= s->loop_depth()))) continue;
        res  = s;
        ends = e;
    }
    return res;
}

} // namespace

Layout layout(const Liveness& live, const fe::Bitset& skip) {
    const auto& blocks = live.cfg().blocks();
    auto n             = blocks.size();
    auto res           = Layout();
    for (const auto& b : blocks) {
        auto to = &b;
        for (size_t i = 0; i != n && skip.test(to->index); ++i)
            to = to->target;
        // A cycle of such blocks is an endless loop that keeps its jumps.
        res.forward.emplace_back(skip.test(to->index) ? &b : to);
    }

    auto latches = fe::Vector<fe::Vector<const Block*>>(n);
    for (const auto& b : blocks)
        for (auto s : b.succs)
            if (auto h = res.target(s); b.in_loop(h)) latches[h->index].emplace_back(&b);

    // Rotating a loop with one latch that can fall through to its header costs nothing per iteration.
    struct Loop {
        const Block* body;
        const Block* exit;
        const Block* latch;
    };
    auto loops = fe::Vector<std::optional<Loop>>(n);
    for (const auto& h : blocks | std::views::drop(1)) {
        const auto& ls = latches[h.index];
        if (!h.is_loop_header() || h.end != CFG::Branch || ls.size() != 1) continue;
        auto latch = ls.front();
        if (res.target(latch) != latch || latch == &h) continue;
        if (auto ft = fall_through(latch); !ft || res.target(ft) != &h) continue;
        auto ff = res.target(h.succs[0]), tt = res.target(h.succs[1]);
        auto in_f = ff->in_loop(&h), in_t = tt->in_loop(&h);
        if (in_f == in_t) continue;
        auto [body, exit] = in_t ? std::pair(tt, ff) : std::pair(ff, tt);
        if (body != &h) loops[h.index] = {body, exit, latch};
    }

    // Duplicating a test saves the taken jump to it from each predecessor that does not fall through.
    const auto& target = live.target();
    for (const auto& b : live.blocks() | std::views::drop(1))
        if (b.cfg->end == CFG::Branch && std::ranges::all_of(b.insns, [&](const App* insn) {
                return insn->num_projs() == 2 && target.is_flags(insn->proj(2, 1));
            }))
            res.dup.set(b.cfg->index);

    auto placed   = fe::Bitset();
    auto deferred = fe::Bitset(), redirected = fe::Bitset();
    auto add   = [](fe::Bitset& set, const Block* b) { return !set.test(b->index) && (set.set(b->index), true); };
    auto rets  = fe::Vector<const Block*>();
    auto lands = fe::Vector<const Block*>(); // rarely run, so they go last
    auto queue = fe::VectorQueue<const Block*>();
    for (queue.push(live.cfg().entry()); !queue.empty(); queue.pop()) {
        auto b = queue.front();
        lands.insert(lands.end(), b->lands.begin(), b->lands.end());
        // A block that returns ends its chain; scheduled last, a chain that branches to it can fall through.
        auto returns = b->end == CFG::Return || (b->end == CFG::Call && !b->cont);
        if (returns && b != live.cfg().entry() && add(placed, b)) {
            rets.emplace_back(b);
            b = nullptr;
        }
        while (b && !placed.test(b->index)) {
            const auto& loop = loops[b->index];
            if (loop && add(deferred, b)) {
                queue.push(b);
                b = loop->body;
                continue;
            }
            if (loop && !placed.test(loop->latch->index) && add(redirected, b)) {
                b = loop->latch;
                continue;
            }
            placed.set(b->index);
            res.order.emplace_back(b);
            for (auto s : b->succs)
                queue.push(res.target(s));
            b = loop ? loop->exit : fall_through(b, placed, res);
            if (b) b = res.target(b);
        }
        if (queue.size() == 1)
            for (auto k : std::exchange(lands, {}))
                queue.push(k);
    }
    res.order.insert(res.order.end(), rets.begin(), rets.end());
    return res;
}

} // namespace mim::plug::mach
