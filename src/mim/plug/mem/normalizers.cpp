#include <mim/world.h>

#include "mim/plug/mem/mem.h"

namespace mim::plug::mem {

const Def* normalize_lea(const Def*, const Def*, const Def* arg) {
    auto [ptr, index] = arg->projs<2>();
    if (auto a = Lit::isa(pointee(ptr)->arity()); a && *a == 1) return ptr;

    return {};
}

const Def* normalize_ptradd(const Def* type, const Def* callee, const Def* arg) {
    auto& w       = type->world();
    auto [p, off] = arg->projs<2>();
    if (Lit::isa(off) == 0) return p;
    if (auto inner = Axm::isa<ptradd>(p)) {
        auto [q, o] = inner->args<2>();
        return w.app(callee, w.tuple({q, w.call(core::wrap::add, 0, Defs{o, off})}));
    }
    return {};
}

const Def* normalize_load(const Def* type, const Def* callee, const Def* arg) {
    if (auto res = normalize_load_rules(type, callee, arg)) return res;

    auto& world     = type->world();
    auto [mem, ptr] = arg->projs<2>();

    // loading an empty tuple can only result in an empty tuple
    // TODO use common singleton magic here
    if (auto sigma = pointee(ptr)->isa<Sigma>(); sigma && sigma->num_ops() == 0)
        return world.tuple({mem, world.tuple(sigma->type(), {})});

    return {};
}

const Def* normalize_store(const Def* type, const Def* callee, const Def* arg) {
    if (auto res = normalize_store_rules(type, callee, arg)) return res;

    auto [mem, ptr, val] = arg->projs<3>();
    if (auto pack = val->isa<Pack>(); pack && pack->body()->isa<Bot>()) return mem;
    if (auto tuple = val->isa<Tuple>()) {
        if (std::ranges::all_of(tuple->ops(), [](const Def* op) { return op->isa<Bot>(); })) return mem;
    }

    return {};
}

MIM_mem_NORMALIZER_IMPL

} // namespace mim::plug::mem
