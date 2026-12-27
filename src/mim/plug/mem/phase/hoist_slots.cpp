#include "mim/plug/mem/phase/hoist_slots.h"

#include <mim/lam.h>
#include <mim/nest.h>

#include "mim/plug/mem/mem.h"

namespace mim::plug::mem::phase {

bool HoistSlots::analyze() {
    old_world().for_each<Lam>(true, [this](Lam* fun) {
        auto nest = Nest(fun, Nest::Place::Early);
        for (auto node : nest.pre_order()) {
            auto lam = node->mut()->isa<Lam>();
            if (node->is_root() || !lam || !lam->is_set()) continue;
            auto mslot = Axm::isa<mem::mslot>(lam->body());
            if (!mslot) continue;

            auto [pointee, addr_space] = mslot->decurry()->args<2>();
            auto [msize, _]            = mslot->args<2>();
            auto size                  = msize->proj(2, 1);
            auto is_local              = [&](const Def* def) { return nest.inest(def) != nest.root(); };
            if (mem_var(fun, addr_space) && std::ranges::none_of(std::array{pointee, addr_space, size}, is_local))
                fun2slots_[fun].emplace_back(mslot);
        }
    });

    log().d("hoist_slots: {} functions", fun2slots_.size());
    return false;
}

std::array<const Def*, 2> HoistSlots::rewrite_filter_body(Lam* old_lam, Lam* new_lam) {
    auto slots = fe::lookup(fun2slots_, old_lam);
    if (!slots) return RWPhase::rewrite_filter_body(old_lam, new_lam);

    auto& w    = new_world();
    auto mems  = DefMap<const Def*>();
    auto entry = static_cast<const Def*>(nullptr);
    Lam* last  = nullptr;
    for (auto mslot : *slots) {
        auto [pointee, addr_space] = mslot->decurry()->args<2>();
        auto [msize, k]            = mslot->args<2>();
        auto old_m                 = mem_var(old_lam, addr_space);
        auto& m                    = mems[old_m];
        if (!m) m = rewrite(old_m);
        auto next = w.mut_con(rewrite(k->type()->as<Pi>()->dom()))->set("slot");
        auto app  = w.app(w.app(w.annex<mem::mslot>(), {rewrite(pointee), rewrite(addr_space)}),
                          {w.tuple({m, rewrite(msize->proj(2, 1))}), next});
        if (last)
            last->set(false, app);
        else
            entry = app;
        slot2ptr_[mslot] = next->var(2, 1);
        m                = next->var(2, 0);
        last             = next;
    }

    for (auto [old_m, m] : mems)
        map(old_m, m);
    auto [filter, body] = RWPhase::rewrite_filter_body(old_lam, new_lam);
    last->set(false, body);
    return {filter, entry};
}

const Def* HoistSlots::rewrite_imm_App(const App* app) {
    if (auto ptr = fe::lookup(slot2ptr_, app)) {
        auto [msize, k] = app->args<2>();
        return new_world().app(rewrite(k), {rewrite(msize->proj(2, 0)), ptr});
    }
    return RWPhase::rewrite_imm_App(app);
}

} // namespace mim::plug::mem::phase
