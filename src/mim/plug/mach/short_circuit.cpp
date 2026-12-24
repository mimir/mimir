#include "mim/plug/mach/short_circuit.h"

#include <bit>

#include <mim/plug/core/core.h>

#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// The @p cond as a comparison if it is a bit of an integer.
static const Def* test_bit(const Def* cond) {
    auto& w   = cond->world();
    auto conv = Axm::isa<core::conv>(cond);
    if (!conv || conv.id() != core::conv::u || cond->type() != w.type_bool()) return cond;
    auto x    = conv->arg();
    auto bits = isa_ilane(x->type());
    if (!bits) return cond;
    auto k = u64(0);
    if (auto shr = Axm::isa<core::shr>(x); shr && shr.id() == core::shr::l) {
        if (auto l = Lit::isa<u64>(shr->arg(2, 1)); l && *l < *bits) k = *l, x = shr->arg(2, 0);
    } else if (auto div = Axm::isa<core::divnz>(x); div && div.id() == core::divnz::udiv) {
        if (auto l = Lit::isa<u64>(div->arg(2, 1)); l && std::has_single_bit(*l))
            k = std::countr_zero(*l), x = div->arg(2, 0);
    }
    if (k > 30) return cond; // beyond the immediate of an instruction
    auto bit = w.call(core::bit2::and_, core::Mode::none, Defs{x, w.lit(x->type(), u64(1) << k)});
    return w.call(core::icmp::ne, Defs{bit, w.lit(x->type(), 0)});
}

const Def* ShortCircuit::rewrite_imm_Extract(const Extract* extract) {
    return new_world().extract(rewrite(extract->tuple()), test_bit(rewrite(extract->index())));
}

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
    return w.app(w.select(test_bit(cond), tt, ff), arg);
}

} // namespace mim::plug::mach
