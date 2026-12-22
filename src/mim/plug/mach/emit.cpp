#include "mim/plug/mach/emit.h"

#include <bit>
#include <ranges>

#include "mim/plug/mach/liveness.h"

namespace mim::plug::mach {

namespace {

void collect(const Def* def, DefSet& done, DefMap<size_t>& regs) {
    if (def->isa_mut() || def->is_closed() || Target::is_mem(def) || !done.emplace(def).second) return;
    if (Target::is_in(def)) {
        regs.emplace(Target::strip(def), Target::in_reg(def));
        return;
    }
    for (auto op : def->ops())
        collect(op, done, regs);
}

DefMap<size_t> collect(const Liveness& live) {
    auto regs = DefMap<size_t>();
    auto done = DefSet();
    for (const auto& b : live.blocks()) {
        for (auto insn : b.insns) {
            collect(insn->callee(), done, regs);
            collect(insn->arg(), done, regs);
        }
        collect(b.lam->body(), done, regs);
    }
    return regs;
}

bool is_spill(const App* app) { return Target::isa_sched<mach::spill>(app); }

} // namespace

const ParamLocs* Emitter::params(Lam* lam) {
    if (!emit_.known().contains(lam)) return nullptr;
    auto res = fe::lookup(emit_.params(), lam);
    assert(res && "a known function is emitted before its callers");
    return res;
}

const ParamLocs* Emitter::results(Lam* lam) {
    if (!emit_.known().contains(lam)) return nullptr;
    auto res = fe::lookup(emit_.results(), lam);
    assert(res && "a known function is emitted before its callers");
    return res;
}

// A memory φ shares its argument's slot unless their groups interfere.
// Groups take the lowest free slots in definition order, which is optimal on the chordal graph of single-slot values.
// A group of 2, 4, or 8 slots starts at a multiple of its size, an area of several slots at a multiple of 2.
// Nothing tells how long an area's address lives, so it interferes with everything.
// Areas go last, so that the values' slots stay within an 8-bit displacement.
void Emitter::lay_out(const Liveness& live) {
    auto keep      = [&](const Def* v) { return target_.cls(v) == Target::Stack; };
    auto interfere = DefMap<DefSet>();
    for (const auto& block : live.blocks())
        interferences(live, block, keep, [&](const Def* a, const Def* b) {
            interfere[a].emplace(b);
            interfere[b].emplace(a);
        });

    auto root    = Def2Def();
    auto members = DefMap<DefVec>();
    auto order   = DefVec();
    auto find    = [&](const Def* v) {
        auto [i, ins] = root.emplace(v, v);
        if (ins) members[v] = {v}, order.emplace_back(v);
        while (root[v] != v)
            v = root[v];
        return v;
    };
    auto unite = [&](const Def* a, const Def* b) {
        a = find(a), b = find(b);
        if (a == b) return;
        for (auto x : members[a])
            if (auto is = fe::lookup(interfere, x))
                for (auto y : members[b])
                    if (is->contains(y)) return;
        root[b]  = a;
        auto& ms = members[a];
        ms.insert(ms.end(), members[b].begin(), members[b].end());
        members.erase(b);
    };

    for (const auto& block : live.blocks()) {
        for (auto x : block.params)
            if (keep(x)) find(x);
        for (auto insn : block.insns) {
            if (Axm::isa<slot>(insn)) order.emplace_back(insn);
            for (auto d : live.defs(insn))
                if (keep(d)) find(d);
        }
        auto term = block.lam->body()->as<App>();
        for_each_succ(term, [&](Lam* s) {
            auto n = s->num_vars();
            if (term->num_args() != n) return;
            for (size_t i = 0; i != n; ++i)
                if (auto x = s->var(n, i), a = term->arg(n, i); keep(x) && live.local(a) && keep(a)) unite(x, a);
        });
    }

    std::ranges::stable_partition(order, [](const Def* v) { return !Axm::isa<slot>(v); });
    auto all   = fe::Vector<std::pair<size_t, size_t>>();
    auto areas = fe::Vector<std::pair<size_t, size_t>>();
    auto busy  = fe::Bitset();
    auto mark  = [&](std::pair<size_t, size_t> range) {
        for (auto s = range.first; s != range.second; ++s)
            busy.set(s);
    };
    auto fit = [&](size_t size, size_t al) {
        size_t first = 0;
        while (busy.next(first) < first + size)
            first += al;
        slot_align_ = std::max(slot_align_, 8 * al);
        num_slots_  = std::max(num_slots_, first + size);
        all.emplace_back(first, first + size);
        return first;
    };
    for (auto v : order) {
        busy.clear();
        if (auto area = Axm::isa<slot>(v)) {
            auto size = size_t((nat(area->callee()->as<App>()->arg()) + 7) / 8);
            std::ranges::for_each(all, mark);
            areas_[v] = fit(size, size > 1 ? 2 : 1);
            areas.emplace_back(all.back());
        } else if (auto ms = fe::lookup(members, v)) {
            size_t size = 0;
            std::ranges::for_each(areas, mark);
            for (auto x : *ms) {
                size = std::max(size, mach::num_slots(x->type()));
                if (auto is = fe::lookup(interfere, x))
                    for (auto y : *is)
                        if (auto first = fe::lookup(slots_, y)) mark({*first, *first + mach::num_slots(y->type())});
            }
            auto first = fit(size, std::has_single_bit(size) ? size : 1);
            for (auto x : *ms)
                slots_[x] = first;
        }
    }
}

Emitter::SlotMoves Emitter::sequence(SlotMoves moves) {
    std::erase_if(moves, [](auto m) { return m.first == m.second; });
    auto res  = SlotMoves();
    auto read = [&](size_t s) { return std::ranges::any_of(moves, [s](auto m) { return m.second == s; }); };
    while (!moves.empty()) {
        if (auto i = std::ranges::find_if(moves, [&](auto m) { return !read(m.first); }); i != moves.end()) {
            res.emplace_back(*i);
            moves.erase(i);
        } else {
            // Every slot that a move overwrites is still read, so the moves form cycles.
            auto to = moves.front().first;
            res.emplace_back(*temp_, to);
            for (auto& m : moves)
                if (m.second == to) m.second = *temp_;
        }
    }
    return res;
}

fe::Bitset Emitter::free_regs(Target::Class cls, Lam* target) const {
    auto free = clobberable_[cls];
    auto take = [&](const Def* v) {
        if (target_.cls(v) == cls)
            if (auto r = fe::lookup(regs_, v)) free.clear(*r);
    };
    if (target) {
        for (auto v : live_->block(target)->live_in)
            take(v);
        // A parameter may already be in its register, which no move then names.
        for (size_t i = 0, n = target->num_vars(); i != n; ++i)
            take(target->var(n, i));
    }
    return free;
}

std::optional<size_t> Emitter::free_gpr(Lam* target, const Moves& moves, const Stores& stores) const {
    auto free = free_regs(Target::Gpr, target);
    auto mark = [&](const Src& src) {
        if (!src.imm && src.reg.cls == Target::Gpr) free.clear(src.reg.num);
    };
    for (const auto& [_, src] : moves)
        mark(src);
    for (const auto& store : stores)
        mark(store.src);
    if (auto r = free.next(0); r != fe::Bitset::npos) return r;
    return {};
}

void Emitter::parallel(Moves moves, Lam* target) {
    auto imms = Moves();
    // The immediates go last, so their destinations are free until then.
    auto busy = std::array<fe::Bitset, Target::Num_Classes>{};
    for (const auto& [dst, src] : moves)
        if (src.imm)
            imms.emplace_back(dst, src);
        else
            busy[dst.cls].set(dst.num).set(src.reg.num);
    auto spare = [&](Target::Class cls) -> std::optional<Reg> {
        if (auto r = scratch(cls)) return r;
        auto free = free_regs(cls, target);
        free -= busy[cls];
        if (auto r = free.next(0); r != fe::Bitset::npos) return Reg{r, cls};
        return {};
    };
    std::erase_if(moves, [](const auto& m) { return m.second.imm || m.first == m.second.reg; });

    while (!moves.empty()) {
        auto free = std::ranges::find_if(moves, [&](const auto& m) {
            return std::ranges::none_of(moves, [&](const auto& n) { return n.second.reg == m.first; });
        });
        if (free != moves.end()) {
            move(free->first, free->second.reg, free->second.bits);
            moves.erase(free);
            continue;
        }
        // Only cycles are left.
        auto [d, s] = moves.back();
        moves.pop_back();
        auto next   = std::ranges::find(moves, d, [](const auto& m) { return m.second.reg; });
        auto bits_d = next != moves.end() ? next->second.bits : 0;
        if (auto tmp = spare(d.cls)) {
            move(*tmp, d, bits_d);
            for (auto& [_, from] : moves)
                if (from.reg == d) from.reg = *tmp;
            move(d, s.reg, s.bits);
        } else {
            swap(s.reg, d, std::max(s.bits, bits_d));
            for (auto& [_, from] : moves)
                if (from.reg == d)
                    from.reg = s.reg;
                else if (from.reg == s.reg)
                    from.reg = d;
            std::erase_if(moves, [](const auto& m) { return m.first == m.second.reg; });
        }
    }

    for (auto [dst, s] : imms)
        mov_imm(dst, s.imm);
}

// A parameter that its block only spills on entry needs no register: each jump stores the argument into the slot.
void Emitter::fold_spills(const Liveness& live) {
    const auto& blocks = live.blocks();

    // A block that a branch or a call reaches takes its parameters without a copy at the jump.
    auto args   = fe::Vector<DefVec>(blocks.size());
    auto jumped = fe::Bitset(blocks.size(), true);
    for (size_t p = 0; p != blocks.size(); ++p) {
        auto term = blocks[p].lam->body()->as<App>();
        auto bb   = Lam::isa_mut_basicblock(term->callee());
        for (auto s : blocks[p].targets)
            if (bb == blocks[s].lam)
                args[s].emplace_back(term->arg());
            else
                jumped.clear(s);
    }

    [[maybe_unused]] auto shared = [&](size_t b, size_t slot, size_t n) {
        return std::ranges::any_of(blocks[b].live_in, [&](const Def* z) {
            auto s = fe::lookup(slots_, z);
            return s && *s < slot + n && slot < *s + mach::num_slots(z->type());
        });
    };

    for (size_t b = 1; b != blocks.size(); ++b) {
        if (!jumped.test(b) || args[b].empty()) continue;
        auto lam = blocks[b].lam;
        auto n   = lam->num_vars();
        for (size_t i = 0; i != n; ++i) {
            auto x = lam->var(n, i);
            if (Target::is_mem(x) || !fe::lookup(regs_, x)) continue;
            auto reads = live.readers(x);
            if (reads.size() != 1 || reads.front().block != b || reads.front().insn == Liveness::npos) continue;
            auto pos = reads.front().insn;
            auto app = blocks[b].insns[pos];
            if (!is_spill(app)) continue;
            assert(std::ranges::all_of(blocks[b].insns | std::views::take(pos), is_spill)
                   && "an entry spill must sit at the top of its block");
            auto slot = spill_slot(app->proj(2, 1));
            assert(!shared(b, slot, mach::num_slots(x->type())) && "lay_out keeps a live-in value out of the slot");
            // A vector literal is cheaper through a register from the pool than as one store per word.
            if (std::ranges::any_of(args[b], [&](const Def* arg) {
                    auto a = arg->proj(n, i);
                    return is_lit(a) && mach::num_lanes(a->type()) > 1;
                }))
                continue;
            folded_[x] = slot;
            folded_spills_.emplace(app);
            regs_.erase(x);
        }
    }
}

std::tuple<Moves, Emitter::SlotMoves, Stores> Emitter::moves(Lam* target, const Def* arg) {
    auto moves      = Moves();
    auto slot_moves = SlotMoves();
    auto stores     = Stores();
    auto n          = target->num_vars();
    for (size_t i = 0; i != n; ++i) {
        auto x = target->var(n, i);
        auto a = arg->proj(n, i);
        if (Target::is_mem(x)) continue;
        if (auto cls = target_.cls(x); cls == Target::Stack) {
            if (auto from = spill_slot(a), to = spill_slot(x); from != to)
                for (size_t k = 0, e = mach::num_slots(x->type()); k != e; ++k)
                    slot_moves.emplace_back(to + k, from + k);
        } else if (auto slot = fe::lookup(folded_, x)) {
            stores.emplace_back(Store{*slot, source(a), x->type()});
        } else if (auto r = fe::lookup(regs_, x)) {
            if (auto src = source(a); src.imm || src.reg != Reg{*r, cls}) moves.emplace_back(Reg{*r, cls}, src);
        }
    }
    return {std::move(moves), std::move(slot_moves), std::move(stores)};
}

void Emitter::copy(Lam* target, const Def* arg) {
    auto [moves, slot_moves, stores] = this->moves(target, arg);
    // The slot copies read a value that a store may overwrite.
    if (auto copies = sequence(std::move(slot_moves)); !copies.empty())
        copy_slots(copies, free_gpr(target, moves, stores));
    for (auto [slot, src, type] : stores)
        store_slot(src, type, {FrameLoc::Slot, slot});
    parallel(std::move(moves), target);
}

void Emitter::enter(const Liveness::Block& block) {
    if (flags_ && !block.live_in.contains(flags_)) flags_ = nullptr;
}

void Emitter::jump(Lam* target) {
    target = forward(target);
    if (target != next_) jmp(label(target));
}

void Emitter::pass(const Def* arg, size_t num_args, const ParamLocs* conv, size_t res, Lam* ret, bool tail) {
    auto n     = target_.num_values(arg);
    auto locs  = arg_locs(target_, arg, n, num_args, conv);
    auto moves = Moves();
    for (size_t i = 0; i != num_args; ++i) {
        auto x   = arg->proj(n, i);
        auto cls = target_.cls(Target::strip(x));
        if (auto r = locs[i].reg) moves.emplace_back(Reg{*r, cls}, source(x));
        // A `mach.put` has stored it in the outgoing area already.
        if (auto s = locs[i].stack; s && tail)
            for (size_t j = 0; j != locs[i].words; ++j)
                copy_word({FrameLoc::In, res + *s + j}, {FrameLoc::Out, res + *s + j});
    }
    parallel(std::move(moves), ret);
}

void Emitter::call(Lam* callee, const Def* arg) {
    auto n    = arg->num_projs();
    auto conv = params(callee);
    auto k    = Lam::isa_mut_basicblock(arg->proj(n, n - 1));
    pass(arg, n - 1, conv, out_res_, k);
    if (!conv) to_abi(widest_vec(arg->type()));
    call_insn(symbol(callee));
    clobber_flags();

    if (!k) {
        for (size_t i = 0; i != out_res_; ++i)
            copy_word({FrameLoc::In, i}, {FrameLoc::Out, i});
        return epilogue();
    }

    auto back = Moves();
    for (auto [x, loc] : ret_locs(target_, k->var(), results(callee))) {
        auto cls = target_.cls(x);
        if (auto r = fe::lookup(regs_, x); r && loc.reg)
            back.emplace_back(Reg{*r, cls}, Src{.reg = {*loc.reg, cls}, .bits = target_.value_bits(x)});
    }
    parallel(std::move(back), k);
    jump(k);
}

void Emitter::insn(const App* app) {
    if (folded_spills_.contains(app)) return;
    if (Axm::isa<sched>(app)) {
        auto f   = Target::sched_insn(app);
        auto res = app->proj(2, 1);
        if (Axm::isa<mach::spill, 1>(f))
            return store_slot(source(app->arg()), app->arg()->type(), {FrameLoc::Slot, spill_slot(res)});
        if (Axm::isa<mach::reload, 1>(f))
            return load_slot(Reg{def_reg(res), target_.cls(res)}, res->type(),
                             {FrameLoc::Slot, spill_slot(app->arg())});
        if (Axm::isa<mach::arg, 1>(f))
            return load_slot(Reg{def_reg(res), target_.cls(res)}, res->type(),
                             {FrameLoc::In, num_res_ + *locs_[Lit::as<size_t>(app->arg())].stack});
    } else if (Axm::isa<slot>(app)) {
        return slot_addr(def_reg(app->proj(2, 1)), {FrameLoc::Slot, fe::assert_lookup(areas_, app)});
    } else if (Axm::isa<get_res>(app)) {
        auto res = app->proj(2, 1);
        return load_slot(Reg{def_reg(res), target_.cls(res)}, res->type(),
                         {FrameLoc::Out, Lit::as<size_t>(app->decurry()->arg())});
    } else if (Axm::isa<argp>(app)) {
        return slot_addr(def_reg(app->proj(2, 1)),
                         {FrameLoc::In, num_res_ + *locs_[Lit::as<size_t>(app->decurry()->arg())].stack});
    } else if (Axm::isa<mach::put>(app)) {
        auto x = app->arg(2, 1);
        return store_slot(source(x), x->type(), {FrameLoc::Out, out_res_ + Lit::as<size_t>(app->decurry()->arg())});
    } else if (Axm::isa<put_res>(app)) {
        auto x = app->arg(2, 1);
        return store_slot(source(x), x->type(), {FrameLoc::In, Lit::as<size_t>(app->decurry()->arg())});
    }

    auto c = target_.constraint(app);
    for (auto op : c.ops)
        if (target_.cls(op) == Target::Flags) use_flags(op);
    if (c.clobbers_flags) clobber_flags();
    step(app);
    if (Axm::isa<sched>(app)) {
        auto res = Target::sched_flags(app);
        if (target_.cls(res) == Target::Flags) live_->is_read(res) ? set_flags(res) : clobber_flags();
    }
}

void Emitter::block(Lam* lam, fe::View<const App*> insns) {
    auto term   = lam->body()->as<App>();
    auto arg    = term->arg();
    auto callee = term->callee();
    auto f      = Lam::isa_mut_returning(callee);
    out_res_    = f ? res_slots(target_, f) : 0;
    for (auto app : insns)
        insn(app);

    // Flags that the target does not take are dead, so a copy may clobber them.
    if (auto bb = Lam::isa_mut_basicblock(callee); bb && live_->block(bb))
        enter(*live_->block(bb));
    else if (!target_.isa_cond(callee))
        clobber_flags();
    if (callee == ret_) {
        auto moves = Moves();
        // A `mach.put_res` has stored each result on the stack already.
        for (auto [a, loc] : ret_locs(target_, arg, results(fun_)))
            if (loc.reg) moves.emplace_back(Reg{*loc.reg, target_.cls(Target::strip(a))}, source(a));
        parallel(std::move(moves));
        epilogue();
    } else if (f) {
        call(f, arg);
    } else if (auto ex = callee->isa<Extract>()) {
        auto targets = ex->tuple();
        if (targets->num_projs() != 2)
            lam->blame("{} backend: only two-way branches are supported yet", backend()).bail();
        auto [e, t] = targets->projs<2>([](const Def* d) { return Lam::isa_mut_basicblock(d); });
        if (!e || !t) lam->blame("{} backend: `{}` branches to something other than blocks", backend(), lam).bail();
        auto c = ex->index();
        // Branch away from the block that comes next, else into the deeper loop, whose iterations skip the jump.
        auto depth = [&](Lam* bb) {
            auto b = live_->block(forward(bb));
            return b ? b->node->loop_depth() : 0;
        };
        auto flip  = forward(t) == next_ ? forward(e) != next_ : forward(e) != next_ && depth(e) > depth(t);
        auto taken = label(forward(flip ? e : t));
        if (auto cond = target_.isa_cond(callee)) {
            use_flags(cond->arg());
            auto cc = cond->axm()->sub();
            branch_cc(flip ? target_.negate_cc(cc) : cc, taken);
        } else if (Lit::isa(c)) {
            c->blame("{} backend: a branch on the literal `{}`", backend(), c).bail();
        } else {
            branch_if(use_reg(c), taken, flip);
        }
        jump(flip ? t : e);
    } else if (auto bb = Lam::isa_mut_basicblock(callee); bb && live_->block(bb)) {
        copy(bb, arg);
        if (auto to = forward(bb); to != next_ && layout_.dup.contains(to)) {
            enter(*live_->block(to));
            block(to, live_->block(to)->insns);
        } else {
            jump(bb);
        }
    } else if (bb) {
        // Another function or a bodyless one; this function's frame is dead from here on.
        auto conv = params(bb);
        auto tail = !untail_.contains(lam);
        pass(arg, target_.num_values(arg), conv, 0, nullptr, tail);
        if (!conv) to_abi(widest_vec(arg->type()));
        if (tail) {
            leave();
            jmp(symbol(bb));
        } else {
            call_insn(symbol(bb));
            // Should it return anyway, it returns to this function's caller, as after a tail jump.
            leave();
            line("ret");
        }
    } else {
        lam->blame("{} backend: cannot emit the jump to `{}`", backend(), callee).bail();
    }
}

void Emitter::run(bool global) {
    auto live = Liveness(target_, fun_);
    live_     = &live;
    num_res_  = res_slots(target_, fun_);
    lay_out(live);

    regs_ = collect(live);
    for (const auto& b : live.blocks())
        for (auto insn : b.insns)
            for (auto [j, r] : target_.constraint(insn).results)
                regs_.emplace(Target::result(insn, j), r);
    fold_spills(live);
    for (auto [def, _] : regs_)
        if (target_.cls(def) == Target::Vec) widest_vec_ = std::max(widest_vec_, vec_width(def->type()));
    auto used = std::array<fe::Bitset, Target::Num_Classes>{};
    for (auto [def, r] : regs_)
        if (auto cls = target_.cls(def); r < target_.num_regs(cls)) used[cls].set(r);
    for (size_t c = 0; c != Target::Num_Classes; ++c) {
        auto cls = Target::Class(c);
        for (auto r : used[c])
            if (!target_.caller_saved(cls, r) && !target_.reserved(cls, r)) saved_[c].emplace_back(r);
        // A caller of a known() function keeps values in the caller-saved registers that it does not use.
        if (!emit_.known().contains(fun_))
            for (size_t r = 0, e = target_.num_regs(cls); r != e; ++r)
                if (target_.caller_saved(cls, r) && !target_.reserved(cls, r)) used[c].set(r);
    }
    clobberable_ = std::move(used);

    auto n     = fun_->num_vars();
    auto moves = Moves();
    if (emit_.known().contains(fun_)) {
        emit_.params()[fun_]  = param_locs(target_, live, regs_);
        emit_.results()[fun_] = emit_.own_results().contains(fun_) ? result_locs(target_, live, regs_)
                              : fun_->ret_pi()                     ? res_locs(target_, fun_->ret_dom())
                                                                   : ParamLocs();
    }
    locs_ = arg_locs(target_, fun_->var(), n, num_params(fun_), params(fun_));
    for (size_t i = 0; i != locs_.size(); ++i) {
        auto x = fun_->var(n, i);
        auto r = fe::lookup(regs_, x);
        if (!r) continue;
        auto cls = target_.cls(x);
        if (auto a = locs_[i].reg)
            moves.emplace_back(Reg{*r, cls}, Src{.reg = {*a, cls}, .bits = target_.value_bits(x)});
        else if (auto s = locs_[i].stack)
            stack_args_.emplace_back(Reg{*r, cls}, x->type(), num_res_ + *s);
    }

    auto num_in = num_res_ + num_stack(locs_);
    for (const auto& b : live.blocks()) {
        auto tail = tail_callee(live, b);
        if (!called(b) && !tail) continue;
        auto term = b.lam->body()->as<App>();
        auto n    = target_.num_values(term->arg());
        auto num  = num_stack(arg_locs(target_, term->arg(), n, tail ? n : n - 1, params(tail ? tail : called(b))));
        // A tail callee never returns, so it has no results on the stack.
        if (!tail) num += res_slots(target_, called(b));
        // A call that leaves this frame in place until the callee returns is as good.
        if (tail && (num > num_in || (num != 0 && !tail_args()))) untail_.emplace(b.lam), tail = nullptr;
        calls_ |= !tail;
        out_ = std::max(out_, size_t(fe::pad(8 * num, std::max(size_t(16), slot_align()))));
    }

    temp_       = num_slots_;
    auto cycles = false;
    auto skip   = LamSet();
    for (size_t i = 0; i != live.blocks().size(); ++i) {
        const auto& b = live.blocks()[i];
        auto term     = b.lam->body()->as<App>();
        if (auto bb = Lam::isa_mut_basicblock(term->callee()); bb && live.block(bb)) {
            auto [reg_moves, slot_moves, stores] = this->moves(bb, term->arg());
            if (i != 0 && std::ranges::all_of(b.insns, [this](const App* app) { return folded_spills_.contains(app); })
                && reg_moves.empty() && slot_moves.empty() && stores.empty())
                skip.emplace(b.lam);
            auto copies = sequence(std::move(slot_moves));
            borrows_ |= !copies.empty() && !free_gpr(bb, reg_moves, stores);
            cycles |= std::ranges::contains(copies, *temp_, &std::pair<size_t, size_t>::first);
        }
    }
    if (cycles)
        ++num_slots_;
    else
        temp_.reset();
    auto num_saves = saves();
    for (const auto& b : live.blocks())
        for (auto insn : b.insns)
            num_saves = std::max(num_saves, saves(insn));
    saves_ = num_slots_;
    num_slots_ += num_saves;

    layout_ = layout(live, skip);

    parallel(std::move(moves));
    // The argument registers are free once their parameters are in place.
    for (auto [dst, type, i] : stack_args_)
        load_slot(dst, type, {FrameLoc::In, i});

    const auto& order = layout_.order;
    for (size_t i = 0; i != order.size(); ++i) {
        auto b = order[i];
        next_  = i + 1 != order.size() ? order[i + 1]->lam : nullptr;
        if (i != 0) {
            // A loop's hot code would otherwise straddle fetch blocks wherever the function happens to land.
            if (b->node->loop_depth() > order[i - 1]->node->loop_depth()) line(".p2align 4");
            label_here(label(b->lam));
        }
        enter(*b);
        block(b->lam, b->insns);
    }

    auto sym = symbol(fun_);
    if (global) std::println(os_, "\t.globl {}", sym);
    if (Target::is_elf()) std::println(os_, "\t.type {}, {}", sym, function_type());
    std::println(os_, "\t.p2align 4");
    std::println(os_, "{}:", sym);
    prologue(os_);
    os_ << body_.view();
    if (Target::is_elf()) std::println(os_, "\t.size {}, .-{}", sym, sym);
}

void mim_mach_emit(Emitter& emitter, bool global) { emitter.run(global); }

bool mim_mach_print_insn(Emitter& emitter, const Def* res, const Def* f, const Def* x) {
    return emitter.print_by_kinds(res, f, x);
}

bool Emitter::print_by_kinds(const Def* res, const Def* f, const Def* x) {
    auto axm = std::get<0>(Axm::get(f));
    auto fs  = axm ? target_.facts(axm->base()) : nullptr;
    if (!fs || fs->num_ops == 0) return false;
    auto id            = axm->base();
    const auto& tables = target_.tables();

    // Flags and the operands and results in fixed registers are implicit.
    auto values = [&](const Def* def, size_t n, Fixed::Kind kind) {
        auto res = DefVec();
        for (size_t i = 0; i != n; ++i) {
            auto v     = n == 1 ? def : def->proj(n, i);
            auto fixed = !is_lit(v) && std::ranges::any_of(tables.fixed, [&](const Fixed& fx) {
                return fx.base == id && fx.kind == kind && fx.index == i;
            });
            if (!fixed && !Axm::isa<mach::Flags>(v->type())) res.emplace_back(v);
        }
        return res;
    };
    auto ins  = values(x, fs->num_ops, Fixed::Operand);
    auto outs = values(res, fs->num_res, Fixed::Result);

    auto rows  = std::ranges::equal_range(tables.opcodes, id, {}, &Opcodes::base);
    auto by_op = sized_by_op(fs, res->type());
    auto conv  = by_op ? std::string() : std::format("rr{}", width(res->type()));
    auto mem   = std::optional<std::string>();
    auto lit   = !ins.empty() && is_lit(ins.back());
    auto form
        = pick_form(rows, &Opcodes::form, lit, [&](auto) { return (mem = lit_mem(ins.back())).has_value(); }, conv);
    if (form.empty()) return false;
    by_op |= form == conv;

    auto type = by_op ? x->proj(fs->num_ops, 0)->type() : res->type();
    auto fmt  = is_vinsn(tables.opcodes, id) ? lane_format(type) : Format{};
    auto w    = has_vec_width(type) ? vec_width(type) : Idx::expect_bitwidth(type, "an integer");
    auto key  = fmt == Format{} ? reg_width_bits(w) : w;
    auto row  = mach::lookup(tables.opcodes, id, form, fmt);
    auto name = row ? (*row)[key] : std::string_view();
    auto op   = name.contains('+') ? nullptr : mach::lookup(tables.catalog, name);
    if (!op) return false;

    auto kinds = operands(op->ins);
    auto cc    = !kinds.empty() && kinds.back().first == "ccode";
    // A type cannot tell a vector from the operands of a scalar instruction, so the opcode decides.
    if (kinds.size() - cc == 1 && ins.size() > 1 && has_vec_width(x->type())) ins = {x};
    if (operands(op->outs).size() != outs.size() || kinds.size() - cc != ins.size()) return false;
    for (size_t i = 0; i != ins.size(); ++i)
        if (mach::lookup(tables.kinds, kinds[i].first).imm && !is_lit(ins[i])) return false;
    assert(op->tied < 0 || outs.empty() || use_reg(ins[size_t(op->tied)]) == def_reg(outs.front())
           || target_.untied(id));

    auto list = fe::Vector<Operand>();
    for (auto out : outs)
        list.emplace_back(def_reg(out));
    for (size_t i = 0, l = 0; i != ins.size(); ++i)
        if (!is_lit(ins[i]))
            list.emplace_back(use_reg(ins[i]));
        else if (mach::lookup(tables.kinds, kinds[i].first).imm)
            list.emplace_back(imm(ins[i], kinds[i].first, key));
        else if (mem && i + 1 == ins.size())
            list.emplace_back(*mem);
        else
            list.emplace_back(lit_reg(ins[i], l++));
    if (cc) list.emplace_back(Imm{axm->sub()});
    print(twin(*op), list);
    return true;
}

} // namespace mim::plug::mach
