#pragma once

#include <fe/bitset.h>

#include <mim/def.h>
#include <mim/lam.h>
#include <mim/phase.h>

#include "mim/plug/clos/clos.h"

namespace mim::plug::clos {

class AbsClosSjLj : public RWPhase {
public:
    AbsClosSjLj(World& world, flags_t annex)
        : RWPhase(world, annex) {}

private:
    /// Records the environment slots marked anno::captured_ret if @p def creates an abstract closure.
    void collect_ret_slots(const Def* def) {
        auto ano  = Axm::isa(anno::absclos, def);
        auto clos = ano ? ano->arg()->isa<App>() : nullptr; // a self-recursive repack is no App
        if (!clos) return;

        // a single capture is the environment itself
        auto env = clos->arg();
        auto n   = std::max(env->num_projs(), 1uz);
        for (size_t i = 0; i < n; i++)
            if (Axm::isa(anno::captured_ret, env->proj(n, i))) retslots_[clos->callee()->as_mut<Lam>()].set(i);
    }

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

        collect_ret_slots(def);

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
    const Def* rewrite_capretcon(const Def*);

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
    LamMap<fe::Bitset> retslots_; ///< The slots per procedure, as its type cannot say so.
};

} // namespace mim::plug::clos
