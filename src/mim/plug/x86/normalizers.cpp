#include <mim/world.h>

#include <mim/plug/mach/mach.h>

#include "mim/plug/x86/x86.h"

namespace mim::plug::x86 {

const Def* normalize_movzx(const Def* type, const Def*, const Def* x) { return mach::fold_ext(type, x, false); }
const Def* normalize_movsx(const Def* type, const Def*, const Def* x) { return mach::fold_ext(type, x, true); }

const Def* normalize_absolute(const Def* type, const Def* callee, const Def* x) {
    auto& w = type->world();
    if (auto l = Lit::isa(x)) {
        if (fits_i32(s64(*l))) return w.call<mach::addr>(Defs{x, w.lit_i64(0)});
        return w.call<mach::addr>(Defs{w.lit_i64(0), w.call<mov>(x)});
    }
    return w.raw_app(type, callee, x);
}

const Def* normalize_lea(const Def* type, const Def*, const Def* a) {
    if (auto ad = Axm::isa<mach::addr>(a)) {
        auto [disp, base] = ad->args<2>();
        auto d            = Lit::isa(disp);
        auto b            = Lit::isa(base);
        if (d && *d == 0) return base;
        if (d && b && *b == 0) return type->world().lit_i64(u64(*d));
    }
    return nullptr;
}

/// Fuses `sel.ne (test (cc.<c> f, cc.<c> f), x, y)` into `sel.<c> (f, x, y)`.
template<auto id>
static const Def* fuse_cc(const Def* type, const Def* arg) {
    using Sel = decltype(id);
    if constexpr (id == Sel::ne) {
        auto [f, x, y] = arg->projs<3>();
        if (auto t = Axm::isa<test>(f)) {
            auto [a, b] = t->args<2>();
            if (auto c = Axm::isa<cc>(a); c && a == b)
                return type->world().call(Annex::id<Sel>(Annex::Base<Sel> | c.sub()), Defs{c->arg(), x, y});
        }
    }
    return nullptr;
}

template<cmovcc id>
const Def* normalize_cmovcc(const Def* type, const Def*, const Def* arg) {
    return fuse_cc<id>(type, arg);
}

template<fsel id>
const Def* normalize_fsel(const Def* type, const Def*, const Def* arg) {
    return fuse_cc<id>(type, arg);
}

MIM_x86_NORMALIZER_IMPL

} // namespace mim::plug::x86
