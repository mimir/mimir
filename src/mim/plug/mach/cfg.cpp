#include "mim/plug/mach/cfg.h"

#include <mim/world.h>

namespace mim::plug::mach {

CFG::Block::Block(size_t index, Lam* lam, const Nest::Node* node)
    : index(index)
    , lam(lam)
    , landing(Target::is_landing(lam))
    , node_(node) {}

CFG::CFG(const Target& target, Lam* fun) {
    if (!fun->is_closed()) fun->blame("{} backend: `{}` is no closed function", target.name(), fun).bail();
    add(target, fun, nullptr);
    for (auto& block : blocks_)
        link(target, block);
}

void CFG::add(const Target& target, Lam* root, Block* outer) {
    const auto& nest = nests_.emplace_back(std::make_unique<const Nest>(root, Nest::Place::Late));
    add(target, nest->root(), outer);
}

void CFG::add(const Target& target, const Nest::Node* node, Block* outer) {
    auto lam = node->mut()->isa<Lam>();
    if (lam) {
        if (!lam->body()->isa<App>()) lam->blame("{} backend: `{}` does not end in a jump", target.name(), lam).bail();
        lam2block_.emplace(lam, blocks_.size());
        auto& b = blocks_.emplace_back(blocks_.size(), lam, node);
        if (b.landing) outer->lands.emplace_back(&b);
        outer = &b;
    }

    // The blocks nested in this one may mention a landing block, too, so the closed ones come first.
    if (lam)
        for_each_cont(outer->term(), [&](Lam* k) {
            if (k->is_closed() && k->is_rewritable() && !block(k)) add(target, k, outer);
        });
    for (const auto& scc : node->topo())
        for (auto n : *scc)
            add(target, n, outer);
}

void CFG::link(const Target& target, Block& b) {
    auto term  = b.term();
    auto local = [&](const Def* def) -> const Block* {
        auto bb  = Lam::isa_mut_basicblock(def);
        auto res = bb ? block(bb) : nullptr;
        return res != entry() ? res : nullptr;
    };
    auto add = [&](const Block* s) { b.succs.emplace_back(s), blocks_[s->index].preds.emplace_back(&b); };

    if (auto dispatch = Dispatch(term)) {
        b.end = Branch;
        for (size_t i = 0, n = dispatch.num_targets(); i != n; ++i)
            if (auto s = local(dispatch.target(i)))
                add(s);
            else
                b.lam->blame("{} backend: `{}` branches to something other than blocks", target.name(), b.lam).bail();
        return;
    }

    if (term->callee() == fun()->ret_var()) return;
    auto callee = term->callee();
    if (Target::is_view(callee)) b.addr = callee;
    if ((b.target = local(callee))) {
        b.end = Jump;
        add(b.target);
    } else if ((b.callee = Lam::isa_mut_cn(callee)) || b.addr) {
        if (b.callee && !b.callee->is_closed())
            b.callee->blame("{} backend: `{}` is no closed function", target.name(), b.callee).bail();
        b.end = Pi::isa_returning(callee->type()) ? Call : Tail;
        if (b.end == Tail) return;
        auto n = term->num_args();
        auto k = term->arg(n, n - 1);
        if ((b.cont = local(k)))
            add(b.cont);
        else if (k != fun()->ret_var())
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
