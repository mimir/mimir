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
        collect(b.term(), done, regs);
    }
    return regs;
}

bool is_spill(const App* app) { return Target::isa_sched<mach::spill>(app); }

} // namespace

// A memory φ shares its argument's slot unless their groups interfere.
// Groups take the lowest free slots in definition order, which is optimal on the chordal graph of single-slot values.
// A group of 2, 4, or 8 slots starts at a multiple of its size, an area of several slots at a multiple of 2.
// Nothing tells how long an area's address lives, so it interferes with everything.
// Areas go last, so that the values' slots stay within an 8-bit displacement.
void Emitter::lay_out(const Liveness& live) {
    auto keep      = [&](const Def* v) { return target_.cls(v) == Target::Stack; };
    auto key       = [&](const Def* v) { return keep(v) ? std::optional(live.index(v)) : std::nullopt; };
    auto interfere = fe::Vector<fe::Bitset>(live.num_values());
    for (const auto& block : live.blocks())
        interferences(block, key, [&](auto a, auto b) {
            interfere[a.second].set(b.second);
            interfere[b.second].set(a.second);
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
            for (auto y : members[b])
                if (interfere[live.index(x)].test(live.index(y))) return;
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
        if (auto to = jump_target(live, block))
            for (size_t i = 0, n = to->lam->num_vars(); i != n; ++i)
                if (auto x = to->lam->var(n, i), a = block.term()->arg(n, i); keep(x) && live.local(a) && keep(a))
                    unite(x, a);
    }

    std::ranges::stable_partition(order, [](const Def* v) { return !Axm::isa<slot>(v); });
    auto mark = [](fe::Bitset& slots, size_t first, size_t size) {
        for (size_t s = first; s != first + size; ++s)
            slots.set(s);
    };
    auto used  = fe::Bitset();
    auto place = [&](const fe::Bitset& busy, size_t size, size_t al) {
        size_t first = 0;
        while (busy.next(first) < first + size)
            first += al;
        slot_align_ = std::max(slot_align_, 8 * al);
        num_slots_  = std::max(num_slots_, first + size);
        mark(used, first, size);
        return first;
    };
    auto placed = fe::Vector<std::pair<size_t, size_t>>(live.num_values()); // the first slot and the size
    for (auto v : order)
        if (auto area = Axm::isa<slot>(v)) {
            auto size = size_t((nat(area->decurry()->arg()) + 7) / 8);
            areas_[v] = place(used, size, size > 1 ? 2 : 1);
        } else if (auto ms = fe::lookup(members, v)) {
            auto busy = fe::Bitset();
            auto size = size_t(0);
            for (auto x : *ms) {
                size = std::max(size, mach::num_slots(x->type()));
                for (auto y : interfere[live.index(x)])
                    mark(busy, placed[y].first, placed[y].second);
            }
            auto first = place(busy, size, std::has_single_bit(size) ? size : 1);
            for (auto x : *ms)
                slots_[x] = first, placed[live.index(x)] = {first, mach::num_slots(x->type())};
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
            res.emplace_back(temp_, to);
            for (auto& m : moves)
                if (m.second == to) m.second = temp_;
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
    for (const auto& block : blocks) {
        auto to = jump_target(live, block);
        for (auto s : block.targets)
            if (to == &blocks[s])
                args[s].emplace_back(block.term()->arg());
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

void Emitter::jump(Lam* target) {
    target = forward(target);
    if (target != next_) jmp(label(target));
}

void Emitter::pass(const Locs& locs, Lam* ret) {
    auto moves = Moves();
    for (auto [x, loc] : locs)
        if (loc.reg) moves.emplace_back(Reg{*loc.reg, target_.cls(Target::strip(x))}, source(x));
    parallel(std::move(moves), ret);
}

Moves Emitter::receive(const Locs& locs) const {
    auto res = Moves();
    for (auto [x, loc] : locs) {
        auto cls = target_.cls(x);
        if (auto r = fe::lookup(regs_, x); r && loc.reg)
            res.emplace_back(Reg{*r, cls}, Src{.reg = {*loc.reg, cls}, .bits = target_.value_bits(x)});
    }
    return res;
}

void Emitter::call(Lam* callee, const Def* arg) {
    auto n    = arg->num_projs();
    auto conv = this->conv(callee);
    auto k    = Lam::isa_mut_basicblock(arg->proj(n, n - 1));
    pass(arg_locs(target_, arg, conv), k);
    if (!conv) to_abi(widest_vec(arg->type()));
    call_insn(symbol(callee));

    if (!k) {
        for (size_t i = 0; i != out_res_; ++i)
            copy_word({FrameLoc::In, i}, {FrameLoc::Out, i});
        return epilogue();
    }
    parallel(receive(ret_locs(target_, k->var(), conv)), k);
    jump(k);
}

void Emitter::insn(const App* app) {
    if (folded_spills_.contains(app)) return;
    auto load  = [&](const Def* res, FrameLoc loc) { load_slot({def_reg(res), target_.cls(res)}, res->type(), loc); };
    auto store = [&](const Def* x, FrameLoc loc) { store_slot(source(x), x->type(), loc); };
    auto nat   = [](const Def* i) { return Lit::as<size_t>(i); };
    auto in    = [&](const Def* i) { return FrameLoc{FrameLoc::In, num_res_ + *locs_[nat(i)].second.stack}; };

    if (Axm::isa<sched>(app)) {
        auto f = Target::sched_insn(app), x = app->arg(), res = app->proj(2, 1);
        if (Axm::isa<mach::spill, 1>(f)) return store(x, {FrameLoc::Slot, spill_slot(res)});
        if (Axm::isa<mach::reload, 1>(f)) return load(res, {FrameLoc::Slot, spill_slot(x)});
        if (Axm::isa<mach::arg, 1>(f)) return load(res, in(x));
    } else if (Axm::isa<slot>(app)) {
        return slot_addr(def_reg(app->proj(2, 1)), {FrameLoc::Slot, fe::assert_lookup(areas_, app)});
    } else if (Axm::isa<argp>(app)) {
        return slot_addr(def_reg(app->proj(2, 1)), in(app->decurry()->arg()));
    } else if (Axm::isa<get_res>(app)) {
        return load(app->proj(2, 1), {FrameLoc::Out, nat(app->decurry()->arg())});
    } else if (Axm::isa<mach::put>(app)) {
        return store(app->arg(2, 1), {FrameLoc::Out, out_res_ + nat(app->decurry()->arg())});
    } else if (Axm::isa<put_res>(app)) {
        return store(app->arg(2, 1), {FrameLoc::In, nat(app->decurry()->arg())});
    }

    step(app);
}

void Emitter::block(const Liveness::Block& b) {
    auto lam    = b.lam;
    auto callee = b.term()->callee();
    auto arg    = b.term()->arg();
    auto f      = called(b);
    out_res_    = f ? res_slots(target_, f) : 0;

    auto is_flags = [&](const Def* v) { return target_.cls(v) == Target::Flags; };
    auto reads    = [&](const auto& values) { return std::ranges::any_of(values, is_flags); };
    auto live     = fe::Bitset();
    b.backwards(is_flags, [&](size_t i, const DefSet& after) { live[i] = !after.empty() || reads(b.uses[i]); });
    for (size_t i = 0; auto app : b.insns) {
        flags_live_ = live.test(i++);
        insn(app);
    }
    flags_live_ = reads(b.live_out) || reads(b.term_uses);

    if (returns(*live_, b)) {
        // A `mach.put_res` has stored each result on the stack already.
        pass(ret_locs(target_, arg, conv(fun_)));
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
            auto cc = cond->axm()->sub();
            branch_cc(flip ? target_.negate_cc(cc) : cc, taken);
        } else if (Lit::isa(c)) {
            c->blame("{} backend: a branch on the literal `{}`", backend(), c).bail();
        } else {
            branch_if(use_reg(c), taken, flip);
        }
        jump(flip ? t : e);
    } else if (auto to = jump_target(*live_, b)) {
        copy(to->lam, arg);
        if (auto final = forward(to->lam); final != next_ && layout_.dup.contains(final))
            block(*live_->block(final));
        else
            jump(to->lam);
    } else if (auto f = mach::callee(*live_, b)) {
        // Another function or a bodyless one; this function's frame is dead from here on.
        auto conv = this->conv(f);
        auto tail = !untail_.contains(lam);
        auto locs = arg_locs(target_, arg, conv);
        if (tail)
            for (auto [_, loc] : locs)
                for (size_t j = 0; loc.stack && j != loc.words; ++j)
                    copy_word({FrameLoc::In, *loc.stack + j}, {FrameLoc::Out, *loc.stack + j});
        pass(locs);
        if (!conv) to_abi(widest_vec(arg->type()));
        if (tail) {
            leave();
            jmp(symbol(f));
        } else {
            call_insn(symbol(f));
            // Should it return anyway, it returns to this function's caller, as after a tail jump.
            leave();
            line("ret");
        }
    } else {
        lam->blame("{} backend: cannot emit the jump to `{}`", backend(), callee).bail();
    }
}

void Emitter::run() {
    auto live  = Liveness(target_, fun_);
    auto known = emit_.known().contains(fun_);
    live_      = &live;
    num_res_   = res_slots(target_, fun_);
    lay_out(live);

    regs_ = collect(live);
    for (const auto& b : live.blocks())
        for (auto insn : b.insns)
            for (auto [j, r] : target_.constraint(insn).results)
                regs_.emplace(Target::result(insn, j), r);
    fold_spills(live);
    for (auto [def, r] : regs_) {
        clobberable_[target_.cls(def)].set(r);
        widest_vec_ = std::max(widest_vec_, target_.value_bits(def));
    }
    for (size_t c = 0; c != Target::Num_Classes; ++c)
        for (auto r : target_.allocatable(Target::Class(c)))
            if (!target_.caller_saved(Target::Class(c), r)) {
                if (clobberable_[c].test(r)) saved_[c].emplace_back(r);
            } else if (!known) {
                // A caller of a known() function keeps values in the caller-saved registers that it does not use.
                clobberable_[c].set(r);
            }

    if (known) emit_.convs()[fun_] = Conv(live, regs_, emit_.own_results().contains(fun_));
    locs_ = arg_locs(target_, fun_->var(), conv(fun_));
    for (auto [x, loc] : locs_)
        if (auto r = fe::lookup(regs_, x); r && loc.stack)
            stack_args_.emplace_back(Reg{*r, target_.cls(x)}, x->type(), num_res_ + *loc.stack);

    auto num_in = num_res_ + num_stack(locs_ | std::views::values);
    for (const auto& b : live.blocks()) {
        auto f = callee(live, b);
        if (!f) continue;
        auto locs = arg_locs(target_, b.term()->arg(), conv(f));
        auto num  = num_stack(locs | std::views::values) + res_slots(target_, f);
        auto tail = !called(b);
        // A call that leaves this frame in place until the callee returns is as good.
        if (tail && (num > num_in || (num != 0 && !tail_args()))) untail_.emplace(b.lam), tail = false;
        calls_ |= !tail;
        out_ = std::max(out_, size_t(fe::pad(8 * num, std::max(size_t(16), slot_align()))));
    }

    temp_       = num_slots_;
    auto cycles = false;
    auto skip   = LamSet();
    for (const auto& b : live.blocks()) {
        auto to = jump_target(live, b);
        if (!to) continue;
        auto [reg_moves, slot_moves, stores] = this->moves(to->lam, b.term()->arg());
        if (b.lam != fun_ && std::ranges::all_of(b.insns, [this](auto app) { return folded_spills_.contains(app); })
            && reg_moves.empty() && slot_moves.empty() && stores.empty())
            skip.emplace(b.lam);
        auto copies = sequence(std::move(slot_moves));
        borrows_ |= !copies.empty() && !free_gpr(to->lam, reg_moves, stores);
        cycles |= std::ranges::contains(copies, temp_, &std::pair<size_t, size_t>::first);
    }
    num_slots_ += cycles;
    save_slot_ = num_slots_;
    num_slots_ += saves();

    layout_ = layout(live, skip);

    flags_live_ = false;
    parallel(receive(locs_));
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
        block(*b);
    }

    auto sym = symbol(fun_);
    if (fun_->is_external()) std::println(os_, "\t.globl {}", sym);
    if (Target::is_elf()) std::println(os_, "\t.type {}, {}", sym, function_type());
    std::println(os_, "\t.p2align 4");
    std::println(os_, "{}:", sym);
    prologue(os_);
    os_ << body_.view();
    if (Target::is_elf()) std::println(os_, "\t.size {}, .-{}", sym, sym);
}

void mim_mach_emit(Emitter& emitter) { emitter.run(); }

bool mim_mach_print_insn(Emitter& emitter, const Def* res, const Def* f, const Def* x) {
    return emitter.print_by_kinds(res, f, x);
}

bool Emitter::print_by_kinds(const Def* res, const Def* f, const Def* x) {
    auto axm = std::get<0>(Axm::get(f));
    if (!axm) return false;
    auto id            = axm->base();
    const auto& tables = target_.tables();
    const auto& facts  = target_.facts(id);
    if (facts.num_ops == 0) return false;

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
    auto ins  = values(x, facts.num_ops, Fixed::Operand);
    auto outs = values(res, facts.num_res, Fixed::Result);

    auto rows  = std::ranges::equal_range(tables.opcodes, id, {}, &Opcodes::base);
    auto by_op = sized_by_op(facts, res->type());
    auto conv  = by_op ? std::string() : std::format("rr{}", width(res->type()));
    auto mem   = std::optional<std::string>();
    auto lit   = !ins.empty() && is_lit(ins.back());
    auto form
        = pick_form(rows, &Opcodes::form, lit, [&](auto) { return (mem = lit_mem(ins.back())).has_value(); }, conv);
    if (form.empty()) return false;
    by_op |= form == conv;

    auto type = by_op ? x->proj(facts.num_ops, 0)->type() : res->type();
    auto fmt  = is_vinsn(tables.opcodes, id) ? lane_format(type) : Format{};
    auto w    = fmt == Format{} ? reg_width_bits(width(type)) : width(type);
    auto row  = mach::lookup(tables.opcodes, id, form, fmt);
    auto name = row ? (*row)[w] : std::string_view();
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
            list.emplace_back(imm(ins[i], kinds[i].first, w));
        else if (mem && i + 1 == ins.size())
            list.emplace_back(*mem);
        else
            list.emplace_back(lit_reg(ins[i], l++));
    if (cc) list.emplace_back(Imm{axm->sub()});
    print(twin(*op), list);
    return true;
}

} // namespace mim::plug::mach
