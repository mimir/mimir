#include "mim/plug/clos/phase/absclos_to_sjlj.h"

#include <mim/plug/core/core.h>
#include <mim/plug/mem/mem.h>

using namespace mim;
using namespace mim::plug;
using namespace mim::plug::clos;

// TODO: the jmp_buf and payload pointer should be slots (stack allocations)

const Def* AbsClosSjLj::rewrite_body2setjmp(Lam* old_lam) {
    log().d("body2setjmp {}", old_lam);

    auto& w = new_world();

    auto new_lam = w.mut_lam(rewrite(old_lam->type())->as<Pi>());
    map(old_lam, new_lam);

    push();
    bind_old(old_lam->has_var());
    bind_new(new_lam->var()->isa<Var>());

    auto m0 = mem::mem_var(new_lam);
    assert(m0);
    assert(new_lam->ret_var() && "new_lam must have a return continuation");
    auto ret_dom = payload_type(Pi::isa_cn(new_lam->ret_var()->type())->dom());

    bool skip_ret_pointer = ret_dom == new_world().sigma();

    const Def* tmp_m   = nullptr;
    const Def* ret_ptr = nullptr;
    if (!skip_ret_pointer) {
        auto tmp = w.call<mem::alloc>(Defs{ret_dom, w.lit_nat_0()}, m0);
        tmp_m    = tmp->proj(2, 0);
        ret_ptr  = tmp->proj(2, 1);
        tmp_m->set(m0->dbg_key());
        ret_ptr->set("payload");
    }

    auto [tmp2_m, jmp_buf] = w.call<alloc_jmpbuf>(skip_ret_pointer ? m0 : tmp_m)->projs<2>();
    tmp2_m->set(m0->dbg_key());
    // TODO(clos): workaround for llvm/llvm-project#57110, see "Workaround: `clos.expose`" in clos/AGENTS.md.
    if (!skip_ret_pointer) tmp2_m = w.call<expose>(tmp2_m, ret_ptr)->set(m0->dbg_key());
    auto [new_m, tag] = w.call<setjmp>(tmp2_m, jmp_buf)->projs<2>();

    jmp_buf->set("jmpbuf");
    new_m->set(m0->dbg_key());
    tag->set("setjmptag");

    auto return_body = mem::mut_con(w);
    auto ret_m       = return_body->var()->set(m0->dbg_key());
    if (skip_ret_pointer) {
        auto n    = new_lam->ret_pi()->num_doms();
        auto args = DefVec{n, [&](auto i) { return i == 0 ? ret_m : w.tuple(); }};
        return_body->set(true, w.app(new_lam->ret_var(), args));
    } else {
        auto [ret_new_m, ret_value] = w.call<mem::load>(ret_m, ret_ptr)->projs<2>();
        auto free_m                 = w.call<mem::free>(ret_new_m, ret_ptr);
        auto n                      = new_lam->ret_pi()->num_doms();
        auto args = DefVec{n, [&](size_t i) { return i == 0 ? free_m : ret_value->proj(n - 1, i - 1); }};
        return_body->set(true, w.app(new_lam->ret_var(), args));
    }

    auto body = mem::mut_con(w);
    bind_new(body->var()->isa<Var>());
    map(mem::mem_var(old_lam), body->var()->set(m0->dbg_key()));
    retcons_[old_lam->ret_var()] = skip_ret_pointer ? jmp_buf : w.tuple(Defs{jmp_buf, ret_ptr});

    body->set(rewrite(old_lam->filter()), rewrite(old_lam->body()));

    auto cond  = w.call(core::icmp::e, Defs{tag, w.lit_i32(0)});
    auto swtch = w.select(cond, body, return_body);

    new_lam->set(rewrite(old_lam->filter()), w.app(swtch, new_m));

    pop();
    return new_lam;
}

const Def* AbsClosSjLj::rewrite_hoist_capretcon(size_t i, const Def* old_op, const fe::Bitset& slots) {
    auto& w = new_world();

    if (!slots[i]) return rewrite(old_op);

    auto cn = Pi::isa_cn(old_op);
    assert(cn && "return continuations in hoistup env param should have type Cn");

    auto old_rettype = cn->dom();
    auto new_rettype = payload_type(rewrite(old_rettype));

    if (new_rettype == w.sigma()) return w.annex<JmpBufPtr>();

    return w.call<RetCont>(new_rettype);
}

const Def* AbsClosSjLj::rewrite_hoist(Lam* old_proc) {
    if (auto new_def = lookup(old_proc)) return new_def;

    auto it = retslots_.find(old_proc);
    if (it == retslots_.end()) return RWPhase::rewrite_mut_Lam(old_proc);

    auto& w           = new_world();
    const auto& slots = it->second;
    auto old_dom      = old_proc->dom();
    auto n            = old_proc->num_doms();

    const Def* new_dom = nullptr;
    if (n == 1)
        new_dom = rewrite_hoist_capretcon(0, old_dom, slots);
    else if (auto arr = old_dom->isa<Arr>())
        new_dom = w.sigma(DefVec{n, [&](auto i) { return rewrite_hoist_capretcon(i, arr->body(), slots); }});
    else if (auto tel = old_dom->isa_mut<Sigma>()) {
        auto new_sig = w.mut_sigma(rewrite(tel->type()), n);
        push();
        bind_old(tel->has_var());
        bind_new(new_sig->var()->isa<Var>());
        if (auto v = tel->has_var()) map(v, new_sig->var());
        for (size_t i = 0; i < n; i++)
            new_sig->set(i, rewrite_hoist_capretcon(i, tel->op(i), slots));
        pop();
        new_dom = new_sig;
    } else {
        auto old_sig = old_dom->isa<Sigma>();
        assert(old_sig && "the domain of a procedure should be a sigma");
        new_dom = w.sigma(DefVec{n, [&](auto i) { return rewrite_hoist_capretcon(i, old_sig->op(i), slots); }});
    }

    auto old_pi = old_proc->type()->as<Pi>();
    auto new_pi = w.mut_pi(rewrite(old_pi->type()));
    new_pi->set_dom(new_dom);

    // the codom must not depend on the rewritten environment slots
    push();
    bind_old(old_pi->has_var());
    bind_new(new_pi->var()->isa<Var>());
    if (auto v = old_pi->has_var()) map(v, new_pi->var());
    new_pi->set_codom(rewrite(old_pi->codom()));
    pop();

    auto new_proc = w.mut_lam(new_pi);

    push();
    bind_old(old_proc->has_var());
    bind_new(new_proc->var()->as<Var>());
    if (auto v = old_proc->has_var()) map(v, new_proc->var());
    map(old_proc, new_proc);

    for (auto i : slots) {
        auto v               = old_proc->num_doms() > 1 ? new_proc->var(new_proc->num_vars(), i) : new_proc->var();
        auto old_retcon      = old_proc->num_doms() > 1 ? old_proc->var(old_proc->num_vars(), i) : old_proc->var();
        retcons_[old_retcon] = v; // outside the push/pop scopes
        auto old_type        = old_retcon->type()->as<Pi>();
        auto new_type        = rewrite(old_type)->as<Pi>();
        auto retcon_wrapper  = w.mut_lam(new_type);
        if (payload_type(new_type->dom()) == w.sigma()) { // no payload
            auto m = core::mem_var(retcon_wrapper);
            retcon_wrapper->set(true, w.call<longjmp>(Defs{m, v, w.lit_i32(1)}));
        } else { // the return continuation carries a payload
            auto m1  = core::mem_var(retcon_wrapper);
            auto n   = retcon_wrapper->num_doms();
            auto ret = w.tuple(DefVec{n - 1, [&](auto j) { return retcon_wrapper->var(n, j + 1); }});
            assert(v->num_projs() == 2
                   && "a captured return continuation with a payload is a jmp_buf and a payload slot");
            auto [jmpbuf, ptr] = v->projs<2>();
            auto m2            = w.call<mem::store>(m1, Defs{ptr, ret});
            retcon_wrapper->set(true, w.call<longjmp>(Defs{m2, jmpbuf, w.lit_i32(1)}));
        }

        map(old_retcon, retcon_wrapper);
    }

    new_proc->set(rewrite(old_proc->filter()), rewrite(old_proc->body()));
    pop();

    return new_proc;
}
