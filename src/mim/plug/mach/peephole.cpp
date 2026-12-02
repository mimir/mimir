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
    const auto& blocks = live.blocks();
    auto pairs         = fe::Vector<std::pair<const App*, const App*>>();
    for (size_t b = 0, n = blocks.size(); b != n; ++b) {
        const auto& block   = blocks[b];
        const App* producer = nullptr;
        for (auto insn : block.insns) {
            auto sched  = Axm::isa<mach::sched>(insn) != nullptr;
            auto flags  = sched ? insn->proj(2, 1) : nullptr;
            auto setter = flags && target_.cls(flags) == Target::Flags;

            if (setter && producer) {
                auto readers = DefVec();
                for (auto [rb, ri] : live.readers(flags)) {
                    auto reader = rb != b              ? nullptr
                                : ri == Liveness::npos ? target_.isa_cond(block.lam->body()->as<App>()->callee())
                                : Axm::isa<mach::sched>(block.insns[ri]) ? Target::sched_insn(block.insns[ri])
                                                                         : nullptr;
                    if (!reader) {
                        readers.clear();
                        break;
                    }
                    readers.emplace_back(reader);
                }
                if (!readers.empty()
                    && target_.shares_flags(producer, origins(live, producer), insn, origins(live, insn), readers))
                    pairs.emplace_back(insn, producer);
            }

            if (setter || target_.constraint(insn).clobbers_flags)
                producer = sched && !setter && flags->num_projs() == 1 ? insn : nullptr;
        }
    }

    // A producer whose value only the dropped setters read has no register to write it to.
    auto setters = DefSet();
    for (auto [setter, _] : pairs)
        setters.emplace(setter);
    auto read = [&](const Def* value) {
        return std::ranges::any_of(live.readers(value), [&](Liveness::Read r) {
            return r.insn == Liveness::npos || !setters.contains(blocks[r.block].insns[r.insn]);
        });
    };
    for (auto [setter, producer] : pairs)
        if (read(producer->proj(2, 1))) {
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
