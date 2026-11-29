#include <mim/world.h>

#include <mim/plug/mach/mach.h>

#include "mim/plug/x86/imm.h"
#include "mim/plug/x86/x86.h"

namespace mim::plug::x86 {

const Def* normalize_movzx(const Def* type, const Def*, const Def* x) { return mach::fold_ext(type, x, false); }
const Def* normalize_movsx(const Def* type, const Def*, const Def* x) { return mach::fold_ext(type, x, true); }
const Def* normalize_trunc(const Def* type, const Def*, const Def* x) { return mach::fold_ext(type, x, false); }

const Def* normalize_addr(const Def* type, const Def*, const Def* arg) {
    auto& w           = type->world();
    auto [disp, base] = arg->projs<2>();
    auto d            = Lit::isa(disp);
    auto b            = Lit::isa(base);
    if (!d || !b || *b == 0) return nullptr;
    if (auto sum = s64(s32(*d)) + s64(*b); fits_i32(sum)) return w.call<addr>(Defs{w.lit_i32(u32(sum)), w.lit_i64(0)});
    return w.call<addr>(Defs{disp, w.call<mov>(base)});
}

const Def* normalize_lea(const Def* type, const Def*, const Def* a) {
    if (auto ad = Axm::isa<addr>(a)) {
        auto [disp, base] = ad->args<2>();
        auto d            = Lit::isa(disp);
        auto b            = Lit::isa(base);
        if (d && *d == 0) return base;
        if (d && b && *b == 0) return type->world().lit_i64(u64(s64(s32(*d))));
    }
    return nullptr;
}

template<cmovcc id>
const Def* normalize_cmovcc(const Def* type, const Def*, const Def* arg) {
    if constexpr (id == cmovcc::ne) {
        auto [f, x, y] = arg->projs<3>();
        if (auto t = Axm::isa<test>(f)) {
            auto [a, b] = t->args<2>();
            if (auto c = Axm::isa<cc>(a); c && a == b)
                return type->world().call(static_cast<cmovcc>(Annex::Base<cmovcc> | c.sub()), Defs{c->arg(), x, y});
        }
    }
    return nullptr;
}

MIM_x86_NORMALIZER_IMPL

} // namespace mim::plug::x86
