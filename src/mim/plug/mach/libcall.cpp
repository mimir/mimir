#include "mim/plug/mach/libcall.h"

#include <mim/plug/math/math.h>
#include <mim/plug/mem/mem.h>
#include <mim/plug/vec/vec.h>

#include "mim/plug/mach/mach.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

namespace {

/// The @p Id of @p axm if it is one.
template<class Id>
std::optional<Id> isa_op(const Axm* axm) {
    if (axm && axm->base() == Annex::base<Id>()) return Annex::id<Id>(axm->flags());
    return {};
}

/// The libm name of @p axm without the format suffix and its arity, or an empty name.
std::pair<std::string, size_t> libm(const Axm* axm) {
    if (auto exp = isa_op<math::exp>(axm)) {
        if (*exp == math::exp::lBB || *exp == math::exp::LBB) return {};
        auto name = std::string(axm->sub() & sub_t(math::exp::log) ? "log" : "exp");
        if (axm->sub() & sub_t(math::exp::bin)) name += "2";
        if (axm->sub() & sub_t(math::exp::dec)) name += "10";
        return {name, 1};
    }
    if (auto tri = isa_op<math::tri>(axm)) {
        auto name = std::string(axm->sub() & sub_t(math::tri::a) ? "a" : "");
        switch (Annex::id<math::tri>(Annex::Base<math::tri> | (axm->sub() & 0x3))) {
            case math::tri::sin: name += "sin"; break;
            case math::tri::cos: name += "cos"; break;
            case math::tri::tan: name += "tan"; break;
            default: return {};
        }
        if (axm->sub() & sub_t(math::tri::h)) name += "h";
        return {name, 1};
    }
    if (isa_op<math::pow>(axm)) return {"pow", 2};
    if (auto rt = isa_op<math::rt>(axm); rt && *rt == math::rt::cb) return {"cbrt", 1};
    if (auto er = isa_op<math::er>(axm)) return {*er == math::er::f ? "erf" : "erfc", 1};
    if (auto gamma = isa_op<math::gamma>(axm)) return {*gamma == math::gamma::t ? "tgamma" : "lgamma", 1};
    if (auto round = isa_op<math::round>(axm)) {
        switch (*round) {
            case math::round::f: return {"floor", 1};
            case math::round::c: return {"ceil", 1};
            case math::round::r: return {"round", 1};
            case math::round::t: return {"trunc", 1};
        }
    }
    if (auto arith = isa_op<math::arith>(axm); arith && *arith == math::arith::rem) return {"fmod", 2};
    if (auto extrema = isa_op<math::extrema>(axm)) {
        if (*extrema == math::extrema::fmin) return {"fmin", 2};
        if (*extrema == math::extrema::fmax) return {"fmax", 2};
    }
    return {};
}

} // namespace

std::pair<std::string, size_t> LibCall::libm(const App* op, const Def* type) {
    auto width = math::isa_f(type);
    if (width != 32 && width != 64) return {};
    if (isa_op<math::extrema>(op->axm()))
        if (auto target = static_cast<const Target*>(driver().isa_target()); target && target->has_extrema()) return {};
    auto res = mach::libm(op->axm());
    if (!res.first.empty() && width == 32) res.first += "f";
    return res;
}

const Def* LibCall::call(Sym name, const App* app, Defs args) {
    auto& w   = new_world();
    auto type = rewrite(app->type());
    auto doms = DefVec(args.size(), [&](size_t i) { return args[i]->type(); });
    doms.emplace_back(w.cn(type));
    // One declaration per type: `malloc` of a `Ptr (T, 0)` for each `T`; all call the same symbol.
    auto& decl = decls_[name][w.cn(doms)];
    if (!decl) decl = w.mut_con(doms)->set(name);
    return lift(decl, args, type);
}

const Def* LibCall::rewrite_imm_App(const App* app) {
    if (liftable()) {
        auto& w   = new_world();
        auto args = [&] { return rewrite(Defs{core::op_mem(app), app->arg()}); };
        if (Axm::isa<mem::strlen>(app)) return call(w.sym("strlen"), app, args());
        if (auto malloc = Axm::isa<mem::malloc>(app); malloc || Axm::isa<mem::free>(app)) {
            check_addr_space(app, app->decurry()->decurry()->arg(2, 1));
            return call(w.sym(malloc ? "malloc" : "free"), app, args());
        }

        // The lanes of a zipped C function are calls, also if a Lam hides it.
        if (auto zip = Axm::isa<vec::pmzip>(app))
            if (auto lanes = vec::unroll(zip)) return rewrite(lanes);
        if (auto zip = Axm::isa<vec::pzip>(app))
            if (auto lanes = Lit::isa<u64>(app->type()->arity())) {
                auto f = vec::fn(zip);
                if (f->isa<Lam>() || (f->isa<App>() && !libm(f->as<App>(), lane(app->type())).first.empty()))
                    return rewrite(vec::unroll(zip, *lanes));
            }

        if (auto [name, n] = libm(app, app->type()); !name.empty()) {
            auto args = DefVec(n, [&](size_t i) { return rewrite(app->arg(n, i)); });
            return call(w.sym(name), app, args);
        }
    }
    return DS2CPS::rewrite_imm_App(app);
}

} // namespace mim::plug::mach
