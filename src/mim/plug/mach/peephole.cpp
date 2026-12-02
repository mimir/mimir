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
                auto reader = [&](size_t rb, size_t ri) -> const Def* {
                    if (rb != b) return nullptr;
                    if (ri == Liveness::npos) return target_.isa_cond(block.lam->body()->as<App>()->callee());
                    auto insn = block.insns[ri];
                    return Axm::isa<mach::sched>(insn) ? Target::sched_insn(insn) : nullptr;
                };
                auto readers = DefVec();
                for (auto [rb, ri] : live.readers(flags)) {
                    auto r = reader(rb, ri);
                    if (!r) {
                        readers.clear();
                        break;
                    }
                    readers.emplace_back(r);
                }
                if (!readers.empty()
                    && target_.shares_flags(producer, origins(live, producer), insn, origins(live, insn), readers))
                    pairs.emplace_back(insn, producer);
            }

            if (setter)
                producer = nullptr;
            else if (target_.constraint(insn).clobbers_flags)
                producer = sched && flags->num_projs() == 1 ? insn : nullptr;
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
    if (auto ex = def->isa<Extract>())
        if (auto idx = Lit::isa<size_t>(ex->index())) {
            var = ex->tuple()->isa<Var>();
            i   = *idx;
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
    auto m                    = rewrite(target_.prev_mem(producer));
    auto x                    = rewrite(producer->arg());
    return flagged_[producer] = w.call<mach::sched>(w.call<mach::flagged>(f), m, x)->as<App>();
}

const Def* Peephole::rewrite_imm_App(const App* app) {
    auto& w = new_world();
    if (producers_.contains(app)) {
        auto res = flagged(app);
        return w.tuple({res->proj(2, 0), Target::sched_res(res)});
    }
    if (auto producer = fe::lookup(setter2producer_, app)) {
        auto m = rewrite(target_.prev_mem(app));
        return w.tuple({m, Target::sched_flags(flagged(producer))});
    }
    return RWPhase::rewrite_imm_App(app);
}

} // namespace mim::plug::mach
