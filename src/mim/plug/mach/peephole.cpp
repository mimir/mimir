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
    for (size_t b = 0; b != live.blocks().size(); ++b) {
        const auto& block   = live.blocks()[b];
        const App* producer = nullptr;
        for (auto insn : block.insns) {
            auto sched   = Axm::isa<mach::sched>(insn) != nullptr;
            auto flagged = sched && Target::is_flagged(insn);
            auto flags   = sched ? Target::sched_flags(insn) : nullptr;
            auto setter  = !flagged && flags && target_.cls(flags) == Target::Flags;

            if (setter && producer) {
                auto readers = DefVec(live.readers(flags), [&](Liveness::Read r) -> const Def* {
                    if (r.block != b) return nullptr;
                    if (r.insn == Liveness::npos) return target_.isa_cond(block.term()->callee());
                    auto insn = block.insns[r.insn];
                    return Axm::isa<mach::sched>(insn) ? Target::sched_insn(insn) : nullptr;
                });
                if (!readers.empty() && !std::ranges::contains(readers, nullptr)
                    && target_.shares_flags(producer, origins(live, producer), insn, origins(live, insn), readers))
                    pairs.emplace_back(insn, producer);
            }

            if (setter || flagged || target_.constraint(insn).clobbers_flags)
                producer = flagged && Target::sched_res(insn)->num_projs() == 1 ? insn : nullptr;
        }
    }

    // A producer whose value only the dropped setters read has no register to write it to.
    auto setters = DefSet();
    for (auto [setter, _] : pairs)
        setters.emplace(setter);
    for (auto [setter, producer] : pairs)
        if (live.is_read(Target::sched_res(producer), setters)) setter2producer_[setter] = producer;
}

const Def* Peephole::origin(const Liveness& live, const Def* def) const {
    def = Target::strip(def);
    if (auto [var, i] = Var::isa_tproj(def); i)
        if (auto lam = var->binder()->isa<Lam>())
            if (auto block = live.block(lam); block && block->parent != Liveness::npos) {
                auto term = live.blocks()[block->parent].term();
                if (term->callee() == lam) return origin(live, term->arg(lam->num_vars(), *i));
            }
    return def;
}

DefVec Peephole::origins(const Liveness& live, const App* insn) const {
    auto res = target_.operands(insn);
    for (auto& op : res)
        op = origin(live, op);
    return res;
}

const Def* Peephole::rewrite_imm_App(const App* app) {
    if (auto producer = fe::lookup(setter2producer_, app))
        return new_world().tuple({rewrite(target_.prev_mem(app)), rewrite(Target::sched_flags(producer))});
    return RWPhase::rewrite_imm_App(app);
}

} // namespace mim::plug::mach
