#include "mim/use.h"

#include <fe/container.h>
#include <fe/worklist.h>

#include "mim/world.h"

namespace mim {

UseMap::UseMap(const Nest& nest) {
    auto queue   = fe::BFSWorklist<DefSet>();
    auto enqueue = [&](const Def* def, size_t i, const Def* op) {
        if (nest.contains(op)) {
            fe::assert_emplace(def2uses_[op], def, i);
            queue.push(op);
        }
    };

    for (auto mut : nest.muts())
        if (mut) queue.push(mut);

    while (!queue.empty()) {
        auto def = queue.pop();
        if (!def->is_set()) continue;

        for (size_t i = 0, e = def->num_ops(); i != e; ++i)
            // A mutable of the Nest is a root already; one outside it is unreachable.
            if (!def->op(i)->isa_mut()) enqueue(def, i, def->op(i));

        if (!def->type()->isa_mut()) enqueue(def, Use::Type, def->type());
    }
}

UseMap::UseMap(const World& world) {
    auto queue = fe::BFSWorklist<DefSet>();
    for (auto mut : world.externals().muts())
        queue.push(mut);

    while (!queue.empty()) {
        auto def = queue.pop();
        for (size_t i = 0, e = def->num_ops(); i != e; ++i) {
            if (auto op = def->op(i)) {
                fe::assert_emplace(def2uses_[op], def, i);
                queue.push(op);
            }
        }
    }
}

} // namespace mim
