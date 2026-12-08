#include "mim/plug/mach/libcall.h"

#include <mim/plug/math/math.h>
#include <mim/plug/mem/mem.h>

#include "mim/plug/mach/mach.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

namespace {

/// The libm name of @p app without the format suffix and its arity, or an empty name.
std::pair<std::string, size_t> libm(const App* app) {
    if (auto exp = Axm::isa<math::exp>(app)) {
        if (exp.id() == math::exp::lBB || exp.id() == math::exp::LBB) return {};
        auto name = std::string(exp.sub() & sub_t(math::exp::log) ? "log" : "exp");
        if (exp.sub() & sub_t(math::exp::bin)) name += "2";
        if (exp.sub() & sub_t(math::exp::dec)) name += "10";
        return {name, 1};
    }
    if (auto tri = Axm::isa<math::tri>(app)) {
        auto name = std::string(tri.sub() & sub_t(math::tri::a) ? "a" : "");
        switch (Annex::id<math::tri>(Annex::Base<math::tri> | (tri.sub() & 0x3))) {
            case math::tri::sin: name += "sin"; break;
            case math::tri::cos: name += "cos"; break;
            case math::tri::tan: name += "tan"; break;
            default: return {};
        }
        if (tri.sub() & sub_t(math::tri::h)) name += "h";
        return {name, 1};
    }
    if (Axm::isa<math::pow>(app)) return {"pow", 2};
    if (auto rt = Axm::isa<math::rt>(app); rt && rt.id() == math::rt::cb) return {"cbrt", 1};
    if (auto er = Axm::isa<math::er>(app)) return {er.id() == math::er::f ? "erf" : "erfc", 1};
    if (auto gamma = Axm::isa<math::gamma>(app)) return {gamma.id() == math::gamma::t ? "tgamma" : "lgamma", 1};
    if (auto round = Axm::isa<math::round>(app)) {
        switch (round.id()) {
            case math::round::f: return {"floor", 1};
            case math::round::c: return {"ceil", 1};
            case math::round::r: return {"round", 1};
            case math::round::t: return {"trunc", 1};
        }
    }
    if (auto arith = Axm::isa<math::arith>(app); arith && arith.id() == math::arith::rem) return {"fmod", 2};
    if (auto extrema = Axm::isa<math::extrema>(app)) {
        if (extrema.id() == math::extrema::fmin) return {"fmin", 2};
        if (extrema.id() == math::extrema::fmax) return {"fmax", 2};
    }
    return {};
}

} // namespace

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
        auto& w = new_world();
        if (Axm::isa<mem::strlen>(app)) return call(w.sym("strlen"), app, rewrite(app->args()));
        if (auto malloc = Axm::isa<mem::malloc>(app); malloc || Axm::isa<mem::free>(app)) {
            check_addr_space(app, app->decurry()->arg(2, 1));
            return call(w.sym(malloc ? "malloc" : "free"), app, rewrite(app->args()));
        }

        auto width = math::isa_f(app->type());
        if (width == 32 || width == 64)
            if (auto extrema = Axm::isa<math::extrema>(app)) {
                auto mode = Lit::isa<math::Mode>(app->decurry()->decurry()->arg());
                if (auto target = static_cast<const Target*>(driver().isa_target());
                    target && target->has_extrema(extrema.id(), mode))
                    return DS2CPS::rewrite_imm_App(app);
            }

        auto [name, n] = libm(app);
        if (!name.empty() && (width == 32 || width == 64)) {
            auto args = DefVec(n, [&](size_t i) { return rewrite(app->arg(n, i)); });
            return call(w.sym(*width == 32 ? name + "f" : name), app, args);
        }
    }
    return DS2CPS::rewrite_imm_App(app);
}

} // namespace mim::plug::mach
