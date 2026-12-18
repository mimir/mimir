#include "mim/plug/clos2/phase/absclos_to_sjlj.h"

#include <mim/tuple.h>

#include <mim/plug/core/core.h>
#include <mim/plug/mem/mem.h>

using namespace mim;
using namespace mim::plug;
using namespace mim::plug::clos2;

// TODO: the jmp_buf and payload pointer should be slots (stack allocations)

const Def* AbsClosSjLj::rewrite_body2setjmp(Lam* old_lam) {
    log().d("body2setjmp {}", old_lam);

    auto& w = new_world();

    auto new_lam = w.mut_lam(rewrite(old_lam->type())->as<Pi>());
    map(old_lam, new_lam);

    push();
    bind_old(old_lam->has_var());
    bind_new(new_lam->var()->isa<Var>());

    // first job; find out which type we have to return
    auto m0 = mem::mem_var(new_lam);
    assert(m0);
    assert(new_lam->ret_var() && "new_lam must have a return continuation");
    auto ret_dom = core::strip_mem_ty(Pi::isa_cn(new_lam->ret_var()->type())->dom());

    bool skip_ret_pointer = ret_dom == new_world().sigma();

    // only allocate the return buffer if needed.
    const Def* tmp_m   = nullptr;
    const Def* ret_ptr = nullptr;
    if (!skip_ret_pointer) {
        auto tmp = mem::op_alloc(ret_dom, m0);
        tmp_m    = tmp->proj(2, 0);
        ret_ptr  = tmp->proj(2, 1);
        tmp_m->set(m0->dbg_key());
        ret_ptr->set("payload");
    }

    auto [tmp2_m, jmp_buf] = w.call<alloc_jmpbuf>(skip_ret_pointer ? m0 : tmp_m)->projs<2>();
    tmp2_m->set(m0->dbg_key());
    // TODO(clos2): workaround for llvm/llvm-project#57110, see "Workaround: `clos2.expose`" in clos2/AGENTS.md.
    if (!skip_ret_pointer) tmp2_m = w.call<expose>(Defs{tmp2_m, ret_ptr})->set(m0->dbg_key());
    auto [new_m, tag] = w.call<setjmp>(Defs{tmp2_m, jmp_buf})->projs<2>();

    jmp_buf->set("jmpbuf");
    new_m->set(m0->dbg_key());
    tag->set("setjmptag");

    // create the return body
    auto return_body = mem::mut_con(w);
    auto ret_m       = return_body->var()->set(m0->dbg_key());
    if (skip_ret_pointer)
        return_body->set(true, w.app(new_lam->ret_var(), ret_m));
    else {
        auto [ret_new_m, ret_value] = w.call<mem::load>(Defs{ret_m, ret_ptr})->projs<2>();
        auto ret_actual_value
            = Prod::cat(true, 1, ret_value->num_projs(), w.call<mem::free>(Defs{ret_new_m, ret_ptr}), ret_value);
        return_body->set(true, w.app(new_lam->ret_var(), ret_actual_value));
    }

    // create the actual body
    auto body = mem::mut_con(w);
    bind_new(body->var()->isa<Var>());
    map(mem::mem_var(old_lam), body->var()->set(m0->dbg_key()));
    retcons_[old_lam->ret_var()] = skip_ret_pointer ? jmp_buf : w.tuple(Defs{jmp_buf, ret_ptr});

    body->set(rewrite(old_lam->filter()), rewrite(old_lam->body()));

    // switch on tag
    auto cond  = w.call(core::icmp::e, Defs{tag, w.lit_i32(0)});
    auto swtch = w.select(cond, body, return_body);

    // now set stub
    new_lam->set(rewrite(old_lam->filter()), w.app(swtch, new_m));

    pop();
    return new_lam;
}

const Def* AbsClosSjLj::rewrite_hoist_capretcon(size_t i, const Def* old_op, size_t& idx_i, fe::Vector<size_t>& idx) {
    auto& w = new_world();

    if (idx_i >= idx.size() || idx[idx_i] != i) return rewrite(old_op);
    idx_i++;

    auto cn = Pi::isa_cn(old_op);
    assert(cn && "return continuations in hoistup env param should have type Cn");

    auto old_rettype = cn->dom();
    auto new_rettype = core::strip_mem_ty(rewrite(old_rettype));

    if (new_rettype == w.sigma()) return w.annex<JmpBufPtr>();

    return w.call<RetCont>(new_rettype);
}

const Def* AbsClosSjLj::rewrite_hoist(Lam* old_proc) {
    if (auto new_def = lookup(old_proc)) return new_def;

    // if idx is empty this procedure does not capture any return continuations
    // this includes the case: empty environment
    if (retslots_.find(old_proc) == retslots_.end()) return RWPhase::rewrite_mut_Lam(old_proc);

    auto& w      = new_world();
    auto old_dom = old_proc->dom();
    auto n       = old_proc->num_doms();

    log().d("rewrite hoist {} with idx {}", old_proc, retslots_[old_proc]);

    // TODO: I want to get rid of the vector.
    auto idx = fe::Vector<size_t>{retslots_[old_proc].begin(), retslots_[old_proc].end()};

    const Def* new_dom = nullptr;

    // rebuild the environment sigma
    if (n == 1) {
        size_t idx_i = 0;
        new_dom      = rewrite_hoist_capretcon(0, old_dom, idx_i, idx);
    } else if (auto tel = old_dom->isa_mut<Sigma>()) {
        auto new_sig = w.mut_sigma(rewrite(tel->type()), n);
        push();
        bind_old(tel->has_var());
        bind_new(new_sig->var()->isa<Var>());
        if (auto v = tel->has_var()) map(v, new_sig->var());
        size_t idx_i = 0;
        for (size_t i = 0; i < n; i++)
            new_sig->set(i, rewrite_hoist_capretcon(i, tel->op(i), idx_i, idx));
        pop();
        new_dom = new_sig;
    } else {
        auto old_sig = old_dom->isa<Sigma>();
        assert(old_sig && "the domain of a procedure should be a sigma");
        size_t idx_i = 0;
        auto new_sig
            = w.sigma(DefVec{n, [&](auto i) { return rewrite_hoist_capretcon(i, old_sig->op(i), idx_i, idx); }});
        new_dom = new_sig;
    }

    // rewrite pi type of the procedure
    auto old_pi = old_proc->type()->as<Pi>();
    auto new_pi = w.mut_pi(rewrite(old_pi->type()));
    new_pi->set_dom(new_dom);

    // note that the codom should not have depended on the things we just modified in the domain
    push();
    bind_old(old_pi->has_var());
    bind_new(new_pi->var()->isa<Var>());
    if (auto v = old_pi->has_var()) map(v, new_pi->var());
    new_pi->set_codom(rewrite(old_pi->codom()));
    pop();

    // now recreate the hoisted procedure
    auto new_proc = w.mut_lam(new_pi);

    push();
    bind_old(old_proc->has_var());
    bind_new(new_proc->var()->as<Var>());
    if (auto v = old_proc->has_var()) map(v, new_proc->var());
    map(old_proc, new_proc);

    // rewrite captured return continuation usages
    for (auto i : idx) {
        // if old_proc->num_doms() > 1 then there is more than one thing in the environment
        auto v               = old_proc->num_doms() > 1 ? new_proc->var(new_proc->num_vars(), i) : new_proc->var();
        auto old_retcon      = old_proc->num_doms() > 1 ? old_proc->var(old_proc->num_vars(), i) : old_proc->var();
        retcons_[old_retcon] = v; // create a mapping outside of the push/pop machinery
        auto old_type        = old_retcon->type()->as<Pi>();
        auto new_type        = rewrite(old_type)->as<Pi>();
        auto retcon_wrapper  = w.mut_lam(new_type);
        if (old_type->num_doms() <= 1) { // only mem.M as domain thus no payload buffer
            assert(old_type->dom()->num_projs() == 1
                   && "the return continuation should at least take a memory effect thing");

            // in this case I expect the packed return continuation replacement to be just the jmp_buf.
            auto m = retcon_wrapper->var();
            retcon_wrapper->set(true, w.call<longjmp>(Defs{m, v, w.lit_i32(1)}));
        } else { // the return continuation carries a payload
            auto m1  = core::mem_var(retcon_wrapper);
            auto n   = retcon_wrapper->num_doms();
            auto ret = w.tuple(DefVec{n - 1, [&](auto j) { return retcon_wrapper->var(n, j + 1); }});
            assert(v->num_projs() == 2
                   && "I expect the passed return continuation value to be a tuple because it carries a payload");
            auto [jmpbuf, ptr] = v->projs<2>();
            auto m2            = w.call<mem::store>(Defs{m1, ptr, ret});
            retcon_wrapper->set(true, w.call<longjmp>(Defs{m2, jmpbuf, w.lit_i32(1)}));
        }

        map(old_retcon, retcon_wrapper);
    }

    // rewrite the body
    new_proc->set(rewrite(old_proc->filter()), rewrite(old_proc->body()));
    pop();

    return new_proc;
}
