#pragma once

#include <fe/bitset.h>

#include <mim/def.h>
#include <mim/lam.h>
#include <mim/phase.h>

#include "mim/plug/clos/autogen.h"

namespace mim::plug::clos {

class AbsClosSjLj : public RWPhase {
public:
    AbsClosSjLj(World& world, flags_t annex)
        : RWPhase(world, annex) {}

private:
    void analyze_visit(const Def* def, DefSet& done) {
        if (auto i = done.insert(def); !i.second) return;

        if (auto ano = Axm::isa(anno::captured_ret, def)) {
            found_captured_ret_ = true;
            auto v              = ano->arg();

            const Var* var = nullptr;
            if (auto ext = v->isa<Extract>())
                var = ext->tuple()->isa<Var>();
            else
                var = v->isa<Var>();

            if (var)
                if (auto lam = Lam::isa_mut_returning(var->binder()); lam && lam->ret_var() == v)
                    allocsites_.emplace(var->binder());
        }

        // a procedure's type cannot carry anno::captured_ret, so its environment slots are recorded here
        else if (auto ano = Axm::isa(anno::absclos, def))
            if (auto clos = ano->arg()->isa<App>()) { // a self-recursive repack is no App
                auto old_proc = clos->callee()->as_mut<Lam>();
                auto old_env  = clos->arg();

                if (old_env->num_projs() <= 1) {
                    // for single element environment 0 means the entire environment, not the first projection
                    if (Axm::isa(anno::captured_ret, old_env)) retslots_[old_proc].set(0);
                } else {
                    auto n = old_env->num_projs();
                    for (size_t i = 0; i < n; i++)
                        if (Axm::isa(anno::captured_ret, old_env->proj(n, i))) retslots_[old_proc].set(i);
                }
            }

        for (auto d : def->deps())
            analyze_visit(d, done);
    }

    void start() final {
        DefSet done{};
        for (auto root : old_world().externals().muts())
            analyze_visit(root, done);
        if (!found_captured_ret_) return;
        RWPhase::start();
    }

    /// drop the first mem::M from dom
    const Def* payload_type(const Def* dom) {
        auto n = dom->num_projs();
        return new_world().sigma(DefVec{n - 1, [&](auto i) { return dom->proj(n, i + 1); }});
    }

    const Def* rewrite_body2setjmp(Lam*);
    const Def* rewrite_hoist(Lam*);
    const Def* rewrite_hoist_capretcon(size_t i, const Def*, const fe::Bitset&);

    const Def* rewrite_mut_Lam(Lam* mut) {
        if (allocsites_.contains(mut)) return rewrite_body2setjmp(mut);
        return RWPhase::rewrite_mut_Lam(mut);
    }

    const Def* rewrite_imm_App(const App* app) {
        auto& w = new_world();

        if (auto ano = Axm::isa(anno::captured_ret, app)) {
            auto cr = ano->arg();
            auto it = retcons_.find(cr);
            if (it == retcons_.end()) cr->blame("captured return continuations should already be rewritten").bail();

            return it->second; // this annotation was only for this phase
        }

        if (auto ano = Axm::isa(anno::absclos, app)) {
            auto clos = ano->arg()->isa<App>();
            if (!clos) return RWPhase::rewrite_imm_App(app); // self-recursive repack
            auto old_proc = clos->callee()->as_mut<Lam>();
            auto old_env  = clos->arg();

            auto env  = rewrite(old_env);
            auto proc = rewrite_hoist(old_proc);

            return w.call(anno::absclos, w.app(proc, env));
        }

        return RWPhase::rewrite_imm_App(app);
    }

private:
    bool found_captured_ret_ = false;
    DefSet allocsites_;
    Def2Def retcons_;
    LamMap<fe::Bitset> retslots_;
};

} // namespace mim::plug::clos
