#include "mim/plug/mach/heap.h"

#include "mim/plug/mach/aggregate.h"

namespace mim::plug::mach {

void Heap::start() {
    escape_.emplace(old_world());
    if (!escape_->heap().empty()) {
        free_ = escape_->free();
        for (const auto& [k, free] : free_) {
            for (auto def : free)
                if (!is_reg(def) && !Pi::isa_cn(def->type()))
                    k->blame("{} backend: `{}` cannot keep `{}` in a record", target_.name(), k, def).bail();
            if (is_heap(k)) conts_[escape_->maker(k)].emplace_back(k);
        }
        for (auto def : escape_->slots())
            slots_[Escape::maker(def->as<App>())].emplace_back(def->as<App>());
        RWPhase::start();
    }
    escape_.reset();
}

const Pi* Heap::lifted_type(Lam* lam) {
    return is_heap(lam) ? rewrite(lam->type())->as<Pi>() : Lifter::lifted_type(lam);
}

/// The type that memory holds a @p type as.
static const Def* stored_type(const Def* type) {
    auto p = isa_pred(type);
    return p ? type->world().type_idx(p->second <= 32 ? 1_u64 << 32 : 0_u64) : type;
}

DefVec Heap::fields(Lam* k) {
    auto& w  = new_world();
    auto res = DefVec{w.type_i64()};
    for (auto def : fe::assert_lookup(free_, k))
        res.emplace_back(Pi::isa_cn(def->type()) ? w.type_i64() : stored_type(rewrite(def->type())));
    return res;
}

void Heap::thread(Lam* old_lam, const Def* m) {
    auto n     = old_lam->num_vars();
    auto old_m = core::mem_var(old_lam);
    map(old_m, m);
    if (n != 1) map(old_lam->var(), DefVec(n, [&](size_t i) { return rewrite(old_lam->var(n, i)); }));
}

void Heap::take(Lam* k, Lam* new_k) {
    if (!is_heap(k)) return Lifter::take(k, new_k);
    auto& w          = new_world();
    const auto& free = fe::assert_lookup(free_, k);
    auto types       = fields(k);
    auto layout      = core::layout(types);
    auto n           = k->num_vars();
    auto self        = new_k->var(n, 1);
    auto m           = core::mem_var(new_k);
    map(k->var(), new_k->var());
    map(cont_of(k), self);
    for (size_t i = 0; i != free.size(); ++i) {
        auto def = free[i];
        auto val = load_leaves(m, at(self, layout->offsets[i + 1]), types[i + 1], &target_);
        if (Pi::isa_cn(def->type())) {
            exits_[def] = val;
        } else {
            if (auto p = isa_pred(rewrite(def->type())))
                val = w.app(w.app(w.app(w.annex<punbits>(), w.lit_nat(p->first)), w.lit_nat(p->second)), val);
            map(def, val);
        }
    }
    thread(k, m);
}

const Def* Heap::rewrite_imm_App(const App* app) {
    if (auto area = fe::lookup(areas_, app)) return new_world().tuple({rewrite(app->arg()), area});
    return Lifter::rewrite_imm_App(app);
}

std::array<const Def*, 2> Heap::rewrite_filter_body(Lam* old_lam, Lam* new_lam) {
    auto conts = fe::Vector<Lam*>();
    auto areas = fe::Vector<const App*>();
    if (auto ks = fe::lookup(conts_, old_lam)) conts = *ks;
    if (auto as = fe::lookup(slots_, old_lam)) areas = *as;
    if (conts.empty() && areas.empty()) return Lifter::rewrite_filter_body(old_lam, new_lam);

    // All records and areas are one allocation.
    auto& w    = new_world();
    auto size  = 0_u64;
    auto alloc = [&](u64 bytes, u64 align) {
        auto off = u64(fe::pad(size, align));
        size     = off + bytes;
        return off;
    };
    auto m    = rewrite(core::mem_var(old_lam));
    auto next = w.mut_con({m->type(), w.type_i64()})->set("record");
    auto p    = next->var(2, 1);
    thread(old_lam, next->var(2, 0));

    for (auto k : conts) {
        if (fe::assert_lookup(free_, k).empty()) {
            map(cont_of(k), w.call<cont>(0, lifted(k)));
            continue;
        }
        auto layout = core::layout(fields(k));
        map(cont_of(k), at(p, alloc(layout->size, layout->align)));
    }
    for (auto area : areas)
        areas_[area] = at(p, alloc(Lit::as<u64>(area->decurry()->arg()), 16));

    auto term  = old_lam->body()->as<App>();
    auto old_m = core::mem_def(term->arg());
    auto end   = rewrite(old_m);
    for (auto k : conts) {
        const auto& free = fe::assert_lookup(free_, k);
        if (free.empty()) continue;
        auto vals = DefVec{w.call<code>(lifted(k))};
        for (auto def : free) {
            auto val = pass(def);
            vals.emplace_back(isa_pred(val->type()) ? w.call<pbits>(val) : val);
        }
        end = store_leaves(target_, end, rewrite(cont_of(k)), w.tuple(vals));
    }
    if (old_m == core::mem_var(old_lam))
        thread(old_lam, end);
    else
        map(old_m, end);

    auto body = rewrite(term);
    if (size == 0) {
        // Every continuation turned out to be closed.
        return {w.lit_ff(), w.app<true>(next->set(true, body), {m, w.lit_i64(0)})};
    }
    if (!malloc_) malloc_ = w.mut_con({m->type(), w.type_i64(), w.cn({m->type(), w.type_i64()})})->set("malloc");
    return {w.lit_ff(), w.app(malloc_, {m, w.lit_i64(size), next->set(false, body)})};
}

} // namespace mim::plug::mach
