#include "mim/plug/mach/cfg.h"

#include <fe/worklist.h>

#include <mim/world.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

namespace {

/// The continuations that are values from the chain of @p lam on and Target::is_landing().
/// The jump of @p lam also mentions those of the blocks around it.
fe::Vector<Lam*> landings(const Target& target, Lam* lam) {
    auto res = fe::Vector<Lam*>();
    if (std::ranges::none_of(lam->body()->local_muts(), [](Def* mut) {
            auto bb = Lam::isa_mut_basicblock(mut);
            return bb && Target::is_landing(bb);
        }))
        return res;
    for (auto m = core::mem_def(lam->body()->as<App>()->arg()); m && m != core::mem_var(lam);) {
        auto ex  = m->isa<Extract>();
        auto app = (ex ? ex->tuple() : m)->isa<App>();
        if (!app) break;
        if (Target::isa_sched<cont>(app))
            if (auto k = app->arg()->as_mut<Lam>(); Target::is_landing(k)) res.emplace_back(k);
        m = target.prev_mem(app);
    }
    return res;
}

} // namespace

CFG::CFG(const Target& target, Lam* fun) {
    if (!fun->is_closed()) fun->blame("{} backend: `{}` is no closed function", target.name(), fun).bail();
    auto reach = LamSet();
    auto todo  = fe::DFSWorklist<LamSet&>(reach);
    for (todo.push(fun); !todo.empty();) {
        auto lam = todo.pop();
        if (!lam->body()->isa<App>()) lam->blame("{} backend: `{}` does not end in a jump", target.name(), lam).bail();
        for (auto mut : lam->body()->local_muts())
            if (auto bb = Lam::isa_mut_basicblock(mut); bb && (!bb->is_closed() || Target::is_landing(bb)))
                todo.push(bb);
        for_each_cont(lam->body()->as<App>(), [&](Lam* k) {
            if (k->is_rewritable()) todo.push(k);
        });
    }

    blocks_.reserve(reach.size());
    order(target, fun, reach, nullptr);
    assert(blocks_.size() == reach.size());
    for (auto& block : blocks_)
        link(target, block);
}

void CFG::order(const Target& target, Lam* root, const LamSet& reach, const Block* parent) {
    const auto& nest = nests_.emplace_back(std::make_unique<const Nest>(root, Nest::Place::Late));
    order(target, nest->root(), reach, parent);
}

void CFG::order(const Target& target, const Nest::Node* node, const LamSet& reach, const Block* parent) {
    auto lam = node->mut()->isa<Lam>();
    if (lam && reach.contains(lam)) {
        lam2block_.emplace(lam, blocks_.size());
        parent = &blocks_.emplace_back(blocks_.size(), lam, parent, node);
        has_landing_ |= Target::is_landing(lam);
    }
    for (const auto& scc : node->topo())
        for (auto n : *scc)
            order(target, n, reach, parent);
    if (parent && parent->lam == lam) {
        auto closed = [&](Lam* k) {
            if (reach.contains(k) && k->is_closed() && !block(k)) order(target, k, reach, parent);
        };
        for_each_cont(parent->term(), closed);
        std::ranges::for_each(landings(target, lam), closed);
    }
}

void CFG::link(const Target& target, Block& b) {
    auto term  = b.term();
    auto local = [&](const Def* def) -> const Block* {
        auto bb  = Lam::isa_mut_basicblock(def);
        auto res = bb ? block(bb) : nullptr;
        return res != entry() ? res : nullptr;
    };
    auto add = [&](const Block* s) { b.succs.emplace_back(s), blocks_[s->index].preds.emplace_back(&b); };

    b.landing = Target::is_landing(b.lam);
    for (auto k : landings(target, b.lam))
        b.lands.emplace_back(block(k));

    if (auto dispatch = Dispatch(term)) {
        b.end = Branch;
        for (size_t i = 0, n = dispatch.num_targets(); i != n; ++i)
            if (auto s = local(dispatch.target(i)))
                add(s);
            else
                b.lam->blame("{} backend: `{}` branches to something other than blocks", target.name(), b.lam).bail();
        return;
    }

    for (auto mut : term->local_muts())
        if (auto s = local(mut); s && !Target::is_landing(s->lam)) add(s);
    if (term->callee() == fun()->ret_var()) return;
    auto callee = term->callee();
    if (Target::is_view(callee)) b.addr = callee;
    if ((b.target = local(callee))) {
        b.end = Jump;
    } else if ((b.callee = Lam::isa_mut_cn(callee)) || b.addr) {
        if (b.callee && !b.callee->is_closed())
            b.callee->blame("{} backend: `{}` is no closed function", target.name(), b.callee).bail();
        b.end = Pi::isa_returning(callee->type()) ? Call : Tail;
        if (b.end == Tail) return;
        auto n = term->num_args();
        auto k = term->arg(n, n - 1);
        b.cont = local(k);
        if (!b.cont && k != fun()->ret_var())
            b.lam->blame("{} backend: `{}` returns from a call to something other than a block", target.name(), b.lam)
                .bail();
    } else {
        b.lam->blame("{} backend: cannot emit the jump to `{}`", target.name(), callee).bail();
    }
}

fe::Vector<std::pair<const Def*, const Def*>> CFG::Block::passes() const {
    if (!target) return {};
    auto n = target->lam->num_vars();
    return fe::Vector<std::pair<const Def*, const Def*>>(
        n, [&](size_t i) { return std::pair(target->lam->var(n, i), term()->arg(n, i)); });
}

} // namespace mim::plug::mach
