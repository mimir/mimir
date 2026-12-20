#include "mim/plug/mach/short_circuit.h"

#include <mim/plug/core/core.h>

namespace mim::plug::mach {

std::array<const Def*, 2> ShortCircuit::rewrite_filter_body(Lam* old_lam, Lam* new_lam) {
    auto body = RWPhase::rewrite_filter_body(old_lam, new_lam)[1];
    if (auto br = Branch(body)) body = split(br.cond(), br.ff(), br.tt(), br.arg());
    // A later rewrite must not inline a block into a wrapper of split(), which would duplicate its edges.
    return {new_world().lit_ff(), body};
}

const Def* ShortCircuit::split(const Def* cond, const Def* ff, const Def* tt, const Def* arg) {
    auto& w = new_world();
    if (auto bit2 = Axm::isa<core::bit2>(cond);
        bit2 && (bit2.id() == core::bit2::or_ || bit2.id() == core::bit2::and_)) {
        auto [a, b] = bit2->args<2>();
        auto rest   = w.mut_con(arg->type());
        // Each edge gets its own wrapper, so no critical edge arises.
        auto wrap = [&](const Def* f) {
            auto eta = w.mut_lam(f->type()->as<Pi>());
            return eta->set(false, w.app<false>(f, eta->var()));
        };
        if (bit2.id() == core::bit2::or_) {
            rest->set(false, split(b, ff, wrap(tt), rest->var()));
            return split(a, rest, wrap(tt), arg);
        }
        rest->set(false, split(b, wrap(ff), tt, rest->var()));
        return split(a, wrap(ff), rest, arg);
    }
    return w.app(w.select(cond, tt, ff), arg);
}

} // namespace mim::plug::mach
