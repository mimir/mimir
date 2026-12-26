#include "mim/use.h"

#include <fe/worklist.h>

#include "mim/world.h"

namespace mim {

const App* Use::isa_call() const {
    auto app = def_->isa<App>();
    return index_ == 0 ? app : nullptr;
}

/// The uses that satisfy @p pred of everything that @p roots reach through them.
static DefMap<Uses> collect(auto&& roots, auto pred) {
    static_assert(Use::Type + 1 == 0, "the type is the first of Def::deps");
    auto res   = DefMap<Uses>();
    auto queue = fe::BFSWorklist<DefSet>();
    queue.push(roots);

    while (!queue.empty()) {
        auto def  = queue.pop();
        auto deps = def->deps();
        for (size_t i = 0, e = deps.size(); i != e; ++i)
            if (auto dep = deps[i]; pred(dep)) {
                res[dep].emplace_back(def, i - 1);
                queue.push(dep);
            }
    }
    return res;
}

// A mutable of the Nest is a root already; one outside it is unreachable.
UseMap::UseMap(const Nest& nest)
    : def2uses_(collect(nest.muts() | std::views::filter([](Def* mut) { return mut != nullptr; }),
                        [&](const Def* def) { return !def->isa_mut() && nest.contains(def); })) {}

UseMap::UseMap(const World& world)
    : def2uses_(collect(world.externals().muts(), [](const Def*) { return true; })) {}

UseMap::UseMap(Defs roots)
    : def2uses_(collect(roots, [](const Def*) { return true; })) {}

/// Does @p use only pass a component on?
static bool passes(Use use) { return use->isa<Tuple>() || (use->isa<Pack>() && use.index() == 1); }

size_t UseMap::num_reads(const Def* def) const {
    size_t res = 0;
    for (auto use : uses(def)) {
        auto times = use->isa<Pack>() ? Lit::isa<size_t>(use->arity()).value_or(2) : 1;
        res += passes(use) ? times * num_reads(use) : 1;
    }
    return res;
}

const Def* UseMap::sole_reader(const Def* def) const {
    const Def* res = nullptr;
    for (auto use : uses(def)) {
        auto reader = passes(use) ? sole_reader(use) : use;
        if (!reader || (res && reader != res)) return nullptr;
        res = reader;
    }
    return res;
}

} // namespace mim
