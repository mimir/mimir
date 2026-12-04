#include "mim/axm.h"

#include "mim/world.h"

namespace mim {

Axm::Axm(NormalizeFn normalizer, u8 curry, u8 trip, const Def* type, plugin_t plugin, tag_t tag, sub_t sub)
    : Def(Node, type, Defs{}, Annex::flags(plugin, tag, sub)) {
    normalizer_ = normalizer;
    curry_      = curry;
    trip_       = trip;
}

const Pi* Axm::innermost_pi() const {
    if (auto pi = type()->isa<Pi>()) return pi->innermost();
    return nullptr;
}

std::pair<u8, u8> Axm::infer_curry_and_trip(const Def* type) {
    u8 curry = 0;
    u8 trip  = 0;
    MutSet done;
    while (auto pi = type->isa<Pi>()) {
        if (auto mut = pi->isa_mut()) {
            if (auto [_, ins] = done.emplace(mut); !ins) {
                // infer trip
                auto curr = pi;
                do {
                    ++trip;
                    curr = curr->codom()->as<Pi>();
                } while (curr != mut);
                break;
            }
        }

        ++curry;
        type = pi->codom();
    }

    return {curry, trip};
}

std::tuple<const Axm*, u8, u8> Axm::get(const Def* def) {
    if (auto axm = def->isa<Axm>()) return {axm, axm->curry(), axm->trip()};
    if (auto app = def->isa<App>()) return {app->axm(), app->curry(), app->trip()};
    return {nullptr, 0, 0};
}

std::tuple<const Axm*, u8, u8> Axm::next(const Def* callee) {
    auto [axm, curry, trip] = get(callee);
    if (axm) {
        curry = curry == 0 ? trip : curry;             // counter exhausted - start the next trip
        curry = curry == Trip_End ? curry : curry - 1; // Trip_End sticks
    }
    return {axm, curry, trip};
}

} // namespace mim
