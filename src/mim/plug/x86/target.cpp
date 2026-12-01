#include "mim/plug/x86/target.h"

#include "mim/plug/x86/insn.h"

namespace mim::plug::x86 {

bool Target::is_mem_insn(const App* app) const {
    return mach::Target::is_mem_insn(app) || Axm::isa<load>(app) || Axm::isa<store>(app) || Axm::isa<rm>(app)
        || Axm::isa<mr>(app) || Axm::isa<rm1>(app) || Axm::isa<fload>(app) || Axm::isa<fstore>(app);
}

mach::Constraint Target::constraint(const App* insn) const {
    auto res = mach::Target::constraint(insn);
    if (!Axm::isa<mach::sched>(insn)) {
        res.clobbers_flags = !insn::keeps_flags(insn);
        if (Axm::isa<rm>(insn)) res.tied = insn::tied(insn);
        return res;
    }

    auto axm = std::get<0>(Axm::get(Target::sched_insn(insn)));
    if (!axm) return res;
    auto id            = axm->base();
    res.clobbers_flags = !insn::keeps_flags(id);
    if (id == Annex::Base<div> || id == Annex::Base<idiv>) {
        res.fixed.emplace_back(0, encoding(reg::rax));
        res.results.emplace_back(0, encoding(reg::rax));
        res.results.emplace_back(1, encoding(reg::rdx));
        res.clobbers.emplace_back(encoding(reg::rdx));
    } else if (id == Annex::Base<shl> || id == Annex::Base<shr> || id == Annex::Base<sar>) {
        res.fixed.emplace_back(1, encoding(reg::rcx));
    }
    res.tied = insn::tied(id);
    std::erase_if(res.fixed, [&](auto fixed) { return Lit::isa(res.ops[fixed.first]); });
    if (res.tied && Lit::isa(res.ops[*res.tied])) res.tied.reset();
    return res;
}

const App* Target::untie(const App* insn, const DefSet& after, const Def* phi) const {
    if (!Axm::isa<mach::sched>(insn)) return nullptr;
    auto f  = sched_insn(insn);
    auto id = std::get<0>(Axm::get(f))->base();
    if (!insn::commutes(id) && id != Annex::Base<sub>) return nullptr;
    auto& w     = insn->world();
    auto m      = insn->callee()->as<App>()->arg();
    auto [x, y] = insn->arg()->projs<2>();
    auto a      = unview(x);
    auto b      = unview(y);
    auto live   = after.contains(a);
    // Overwrite `b` instead, which dies here.
    auto onto_b = !Lit::isa(b) && b != a && !after.contains(b) && (live || (b == phi && a != phi));
    auto as     = [&](const Def* annex) {
        return w.call<mach::sched>(w.app(annex, f->as<App>()->arg()), m, insn->arg())->as<App>();
    };
    if (onto_b && insn::commutes(id)) return w.call<mach::sched>(f, m, Defs{y, x})->as<App>();
    if (onto_b && id == Annex::Base<sub>) return as(w.annex<rsub>());
    if (live && id == Annex::Base<imul> && Lit::isa(b)) return as(w.annex<imul3>());
    if (live && id == Annex::Base<add>) return as(w.annex<add3>());
    return nullptr;
}

const App* Target::keep_flags(const App* insn) const {
    if (!Axm::isa<mach::sched>(insn)) return nullptr;
    auto f = sched_insn(insn);
    if (std::get<0>(Axm::get(f))->base() != Annex::Base<add>) return nullptr;
    auto& w = insn->world();
    auto m  = insn->callee()->as<App>()->arg();
    return w.call<mach::sched>(w.app(w.annex<add3>(), f->as<App>()->arg()), m, insn->arg())->as<App>();
}

bool Target::is_removable(const App* insn) const {
    return mach::Target::is_removable(insn) || Axm::isa<load>(insn) || Axm::isa<fload>(insn) || Axm::isa<rm>(insn)
        || Axm::isa<rm1>(insn);
}

} // namespace mim::plug::x86
