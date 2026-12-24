#include "mim/infer.h"

#include "mim/axm.h"
#include "mim/world.h"

namespace mim::infer {

const Def* type(const Def* def) {
    auto type = def->has_hole() ? nullptr : def->unfold_type();
    return type && !type->has_hole() ? type : nullptr;
}

const Def* idx(const Def* type) {
    auto app = type ? type->isa<App>() : nullptr;
    return app && app->callee()->isa<Idx>() ? app->arg() : nullptr;
}

const Def* arg(const Def* type, flags_t flags, size_t depth) {
    auto app = type ? type->isa<App>() : nullptr;
    auto axm = app ? app->uncurry_callee()->isa<Axm>() : nullptr;
    return axm && axm->flags() == flags ? arg(type, axm, depth) : nullptr;
}

const Def* arg(const Def* type, const Def* head, size_t depth) {
    auto app = type ? type->isa<App>() : nullptr;
    if (!app || app->uncurry_callee() != head) return nullptr;
    for (; app && depth != 0; --depth)
        app = app->callee()->isa<App>();
    return app ? app->arg() : nullptr;
}

const Def* arity(const Def* type) {
    if (!type) return nullptr;
    if (type->isa_imm<Sigma>()) return type->arity();
    if (auto arr = type->isa_imm<Arr>()) return arr->shape().is_fused() ? nullptr : arr->arity();
    return nullptr;
}

const Def* elem(const Def* type) {
    auto arr = type ? type->isa_imm<Arr>() : nullptr;
    return arr ? arr->elem() : nullptr;
}

const Def* elems(const Def* type) {
    return type && (type->isa_imm<Arr>() || type->isa_imm<Sigma>()) ? tuple_of_types(type) : nullptr;
}

const Def* dom(const Def* type) {
    auto pi = type ? type->isa_imm<Pi>() : nullptr;
    return pi && !pi->is_implicit() ? pi->dom() : nullptr;
}

const Def* codom(const Def* type) {
    auto pi = type ? type->isa_imm<Pi>() : nullptr;
    return pi && !pi->is_implicit() ? pi->codom() : nullptr;
}

const Def* component(const Def* type, size_t n, size_t i) {
    if (!type) return nullptr;
    if (auto sigma = type->isa_imm<Sigma>()) return sigma->num_ops() == n ? sigma->op(i) : nullptr;
    auto arr = type->isa_imm<Arr>();
    return arr && Lit::isa(arr->arity()) == n ? arr->elem() : nullptr;
}

const Def* proj(const Def* def, size_t n, size_t i) { return def ? def->proj(n, i) : nullptr; }

const Def* tuple(std::initializer_list<const Def*> ops) {
    if (std::ranges::contains(ops, nullptr)) return nullptr;
    return (*ops.begin())->world().tuple(Defs(ops.begin(), ops.size()));
}

} // namespace mim::infer
