#include "mim/plug/mach/peephole.h"

#include <mim/world.h>

namespace mim::plug::mach {

bool Peephole::analyze() {
    old_world().for_each<Lam>(true, [&](Lam* lam) {
        if (Lam::isa_mut_cn(lam) && lam->is_closed() && lam->is_set()) fuse(Liveness(target_, lam));
    });
    return false;
}

void Peephole::fuse(const Liveness& live) {
    auto pairs = fe::Vector<std::pair<const App*, const App*>>();
    for (const auto& block : live.blocks()) {
        const App* producer = nullptr;
        for (size_t i = 0, e = block.insns.size(); i != e; ++i) {
            auto insn   = block.insns[i];
            auto sched  = Axm::isa<mach::sched>(insn) != nullptr;
            auto flags  = sched ? insn->proj(2, 1) : nullptr;
            auto setter = flags && target_.cls(flags) == Target::Flags;

            if (setter && producer && !block.live_out.contains(flags)) {
                auto readers = DefVec();
                auto ok      = true;
                for (size_t j = i + 1; j != e; ++j)
                    if (std::ranges::contains(block.uses[j], flags)) {
                        ok &= Axm::isa<mach::sched>(block.insns[j]) != nullptr;
                        if (ok) readers.emplace_back(Target::sched_insn(block.insns[j]));
                    }
                if (std::ranges::contains(block.term_uses, flags)) {
                    auto cond = target_.isa_cond(block.lam->body()->as<App>()->callee());
                    ok &= cond != nullptr;
                    if (ok) readers.emplace_back(cond);
                }
                if (ok && !readers.empty()
                    && target_.shares_flags(producer, origins(live, producer), insn, origins(live, insn), readers)) {
                    pairs.emplace_back(insn, producer);
                }
            }

            if (setter || target_.constraint(insn).clobbers_flags)
                producer = sched && !setter && flags->num_projs() == 1 ? insn : nullptr;
        }
    }

    // A producer whose value only the dropped setters read has no register to write it to.
    auto setters = DefSet();
    for (auto [setter, _] : pairs)
        setters.emplace(setter);
    auto used = DefSet();
    for (const auto& block : live.blocks()) {
        for (size_t i = 0, e = block.insns.size(); i != e; ++i)
            if (!setters.contains(block.insns[i])) used.insert(block.uses[i].begin(), block.uses[i].end());
        used.insert(block.term_uses.begin(), block.term_uses.end());
    }
    for (auto [setter, producer] : pairs)
        if (used.contains(producer->proj(2, 1))) {
            setter2producer_[setter] = producer;
            producers_.emplace(producer);
        }
}

const Def* Peephole::origin(const Liveness& live, const Def* def) const {
    def      = Target::strip(def);
    auto var = def->isa<Var>();
    auto i   = size_t(0);
    if (auto ex = def->isa<Extract>(); ex && Lit::isa(ex->index())) {
        var = ex->tuple()->isa<Var>();
        i   = *Lit::isa<size_t>(ex->index());
    }
    if (var)
        if (auto lam = var->binder()->isa<Lam>())
            if (auto block = live.block(lam); block && block->parent != Liveness::npos) {
                auto term = live.blocks()[block->parent].lam->body()->as<App>();
                if (term->callee() == lam) return origin(live, term->arg(lam->num_vars(), i));
            }
    return def;
}

DefVec Peephole::origins(const Liveness& live, const App* insn) const {
    auto res = DefVec();
    for (auto op : Target::operands(insn))
        res.emplace_back(origin(live, op));
    return res;
}

const App* Peephole::flagged(const App* producer) {
    if (auto res = fe::lookup(flagged_, producer)) return res;
    auto& w                   = new_world();
    auto f                    = rewrite(Target::sched_insn(producer));
    auto m                    = rewrite(producer->callee()->as<App>()->arg());
    auto x                    = rewrite(producer->arg());
    auto res                  = w.call<mach::sched>(w.call<mach::flagged>(f), m, x)->as<App>();
    return flagged_[producer] = res;
}

const Def* Peephole::rewrite_imm_App(const App* app) {
    auto& w = new_world();
    if (producers_.contains(app)) {
        auto res = flagged(app);
        return w.tuple({res->proj(2, 0), res->proj(2, 1)->proj(2, 0)});
    }
    if (auto producer = fe::lookup(setter2producer_, app)) {
        auto m = rewrite(app->callee()->as<App>()->arg());
        return w.tuple({m, flagged(producer)->proj(2, 1)->proj(2, 1)});
    }
    return RWPhase::rewrite_imm_App(app);
}

} // namespace mim::plug::mach
