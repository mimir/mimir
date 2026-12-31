#include "mim/plug/mach/close.h"

#include <bit>
#include <ranges>

#include <mim/rewrite.h>
#include <mim/world.h>

#include "mim/plug/mach/liveness.h"

namespace mim::plug::mach {

namespace {

/// The part of @p arg that a jump passes for @p e, if @p e is @p var or a projection of it.
const Def* part(const Def* var, const Def* arg, const Def* e) {
    if (e == var) return arg;
    if (auto ex = e->isa<Extract>())
        if (auto a = part(var, arg, ex->tuple())) return e->world().extract(a, ex->index());
    return nullptr;
}

/// What the frame holds for a landing block.
struct Record {
    size_t word;                                      ///< The word of its `mach.cont`.
    const Def* self;                                  ///< The address that its `mach.cont` yields.
    fe::Vector<std::pair<const Def*, size_t>> values; ///< The other values that it uses, each with its first word.
};

/// Rewrites each block into its closed version if it has one, else its fresh version.
class Closer : public BlockRewriter {
public:
    Closer(const Liveness& live, const LamMap<DefVec>& sigs, const LamMap<Lam*>& lams, const LamMap<Record>& records)
        : BlockRewriter(live)
        , sigs_(sigs)
        , lams_(lams)
        , records_(records) {}

    void run(const CFG::Block*);

private:
    const Def* rewrite(const Def*) final;

    void tree(const CFG::Block*);
    /// Loads the values that the landing block @p k uses at its entry.
    void land(Lam* k);
    /// Fills the Record%s of the CFG::Block::lands of @p b right before its jump, as nobody can throw before that.
    void save(const CFG::Block* b);
    const Def* rewrite_insn(const App* insn);
    /// Maps a parameter that the closed version splits to the tuple of its parts, and one that it lacks to `⊥`.
    const Def* join(const Def* x);
    /// Turns the return continuation @p k into a jump to its closed version.
    void forward(Lam* k);
    /// The rewritten jump at the end of @p b.
    const Def* jump(const CFG::Block* b);
    /// The arguments of the jump at the end of @p b for its closed target; a value that the target does not use is
    /// dead.
    DefVec args(const CFG::Block* b);
    Lam* closed(Lam* lam) const {
        if (auto new_lam = fe::lookup(lams_, lam)) return new_lam;
        return fresh(lam);
    }

    const LamMap<DefVec>& sigs_;
    const LamMap<Lam*>& lams_;
    const LamMap<Record>& records_;
    DefSet owned_;
};

void Closer::run(const CFG::Block* b) {
    auto lam = b->lam;
    reset();
    owned_.clear();
    if (auto new_lam = fe::lookup(lams_, lam)) {
        const auto& sig = fe::assert_lookup(sigs_, lam);
        auto m          = sig.size();
        for (size_t i = 0; i != m; ++i)
            map(sig[i], new_lam->var(m, i));
        join(lam->var());
    }
    if (b->landing) land(lam);
    tree(b);
}

void Closer::land(Lam* k) {
    auto& w            = world();
    const auto& record = fe::assert_lookup(records_, k);
    auto new_k         = fresh(k);
    auto m             = core::mem_var(new_k);
    for (auto [v, word] : record.values) {
        auto get = w.app(w.app(w.app(w.annex<get_env>(), v->type()), w.lit_nat(word)), m);
        m        = get->proj(2, 0);
        map(v, get->proj(2, 1));
    }
    map(record.self, w.call<view>(w.type_i64(), new_k->var(new_k->num_vars(), first_value(new_k->doms()))));
    map(core::mem_var(k), m);
}

void Closer::save(const CFG::Block* b) {
    auto term = b->term();
    auto n    = term->num_args();
    auto end  = core::mem_def(term->arg());
    auto m    = rewrite(end);
    for (auto k : b->lands)
        for (auto [v, word] : fe::assert_lookup(records_, k->lam).values)
            m = world().call<put_env>(world().lit_nat(word), Defs{m, rewrite(v)});
    map(end, m);
    // The argument may be the whole last instruction.
    map(term->arg(), DefVec(n, [&](size_t i) { return rewrite(term->arg(n, i)); }));
}

const Def* Closer::rewrite_insn(const App* insn) {
    if (auto k = Target::isa_landing(insn)) {
        auto& w  = world();
        auto num = w.lit_nat(fe::assert_lookup(records_, k).word);
        return w.call<sched>(w.app(w.app(w.annex<cont>(), num), k->type()), rewrite(target().prev_mem(insn)), fresh(k));
    }
    return BlockRewriter::rewrite(insn);
}

const Def* Closer::join(const Def* x) {
    if (auto y = lookup(x)) return y;
    auto n = target().num_values(x);
    if (n == 1) return map(x, world().bot(rewrite(x->type())));
    return map(x, world().tuple(DefVec(n, [&](size_t i) { return join(x->proj(n, i)); })));
}

void Closer::tree(const CFG::Block* b) {
    const auto& insns = live()[b].insns;
    owned_.insert(insns.begin(), insns.end());
    if (!b->lands.empty()) save(b);
    closed(b->lam)->set(world().lit_ff(), jump(b));
    if (b->end == CFG::Jump) return;
    for (auto bb : b->succs)
        if (lams_.contains(bb->lam))
            forward(bb->lam);
        else
            tree(bb);
}

void Closer::forward(Lam* k) {
    auto args = DefVec();
    for (auto e : fe::assert_lookup(sigs_, k))
        args.emplace_back(rewrite(e));
    set(k, world().app(fe::assert_lookup(lams_, k), world().tuple(args)));
}

const Def* Closer::rewrite(const Def* def) {
    if (auto new_def = lookup(def)) return new_def;
    if (auto app = def->isa<App>(); app && target().prev_mem(app)) {
        if (!owned_.contains(app)) unavailable(def);
        return map(app, rewrite_insn(app));
    }
    return BlockRewriter::rewrite(def);
}

const Def* Closer::jump(const CFG::Block* b) {
    if (auto to = b->target; to && sigs_.contains(to->lam)) return world().app(closed(to->lam), world().tuple(args(b)));
    return rewrite(b->term());
}

DefVec Closer::args(const CFG::Block* b) {
    auto res         = DefVec();
    auto bb          = b->target->lam;
    const auto& used = live()[b->target].live_in;
    for (auto e : fe::assert_lookup(sigs_, bb))
        if (auto a = part(bb->var(), b->term()->arg(), e))
            res.emplace_back(rewrite(a));
        else if (used.contains(e))
            res.emplace_back(rewrite(e));
        else
            res.emplace_back(world().lit(e->type(), 0));
    return res;
}

} // namespace

Lam* Close::visit(Lam* fun) {
    const auto& t      = target();
    auto& w            = old_world();
    auto live          = Liveness(t, fun, true);
    const auto& blocks = live.cfg().blocks();

    auto nested = LamSet();
    for (const auto& b : blocks) {
        if (auto k = b.cont; k && !nested.emplace(k->lam).second)
            k->lam->blame("{} backend: return continuation `{}` of several calls", t.name(), k->lam).bail();
        if (b.end == CFG::Branch) {
            // mem.sink_args and mem.add_mem leave nothing but the memory.
            if (b.term()->num_args() != 1 || !t.is_mem(b.term()->arg()))
                b.lam->blame("{} backend: `{}` passes more than its memory to a branch", t.name(), b.lam).bail();
            for (auto s : b.succs)
                if (s->preds.size() != 1 || !nested.emplace(s->lam).second)
                    s->lam->blame("{} backend: branch target `{}` has several predecessors", t.name(), s->lam).bail();
        }
    }

    auto lifted = LamSet();
    for (const auto& b : blocks | std::views::drop(1))
        if (!nested.contains(b.lam) && !b.landing) lifted.emplace(b.lam);
    // A value lives across a call only up to the return continuation, which forwards it to a closed block.
    auto forwards = fe::Vector<const CFG::Block*>();
    for (const auto& b : blocks)
        if (auto k = b.cont; k && !live[k].live_in.empty()) {
            lifted.emplace(k->lam);
            forwards.emplace_back(k);
        }

    auto rank = [&](const Def* x) -> size_t {
        if (t.is_mem(x)) return 0;
        if (x->type()->isa<Pi>()) return Target::Num_Classes + 1;
        return 1 + t.cls(x);
    };

    auto sigs = LamMap<DefVec>();
    auto lams = LamMap<Lam*>();
    for (const auto& b : live.blocks()) {
        auto lam = b.lam;
        if (!lifted.contains(lam)) continue;
        auto params = lam->vars();
        auto sig    = DefVec();
        for (auto x : params)
            Prod::flatten(sig, x, [&](const Def* d) { return t.num_values(d) > 1; });
        // A jump would have to pass them in registers.
        std::erase_if(sig, [&](const Def* d) { return !t.is_mem(d) && !live.is_read(d); });
        auto extra = live.sorted(b.live_in);
        for (auto v : extra)
            if (auto c = t.cls(v); c == Target::Flags || c == Target::Stack)
                lam->blame("{} backend: `{}` of class {} would become a parameter of `{}`", t.name(), v, size_t(c), lam)
                    .bail();

        sig.insert(sig.end(), extra.begin(), extra.end());
        std::ranges::stable_sort(sig, {}, rank);
        sigs[lam] = sig;
        if (std::ranges::equal(sig, params)) continue;

        auto m       = sig.size();
        auto new_lam = w.mut_con(DefVec(m, [&](size_t i) { return sig[i]->type(); }))->set(lam->dbg());
        for (size_t i = 0; i != m; ++i)
            new_lam->var(m, i)->set(sig[i]->sym());
        lams[lam] = new_lam;
    }

    auto records = LamMap<Record>();
    for (size_t word = 0; const auto& b : live.blocks()) {
        for (auto insn : b.insns) {
            auto k = Target::isa_landing(insn);
            if (!k) continue;
            auto locs = arg_locs(t, k->var(), nullptr);
            if (num_stack(locs | std::views::values) != 0)
                k->blame("{} backend: continuation `{}` is a value but takes more arguments than registers", t.name(),
                         k)
                    .bail();
            auto& r = records.emplace(k, Record{word++, insn->proj(2, 1), {}}).first->second;
            for (auto v : live.sorted(live[live.cfg().block(k)].live_in)) {
                if (v == r.self) continue;
                if (auto c = t.cls(v); c == Target::Flags || c == Target::Stack)
                    k->blame("{} backend: `{}` cannot keep `{}` of class {}", t.name(), k, v, size_t(c)).bail();
                auto n = num_slots(v->type());
                if (std::has_single_bit(n)) word = fe::pad(word, n);
                r.values.emplace_back(v, word);
                word += n;
            }
        }
    }

    auto closer = Closer(live, sigs, lams, records);
    for (const auto& b : blocks)
        if (!lams.contains(b.lam)) closer.renew(b.lam);
    for (auto k : forwards)
        closer.renew(k->lam);

    for (auto k : forwards)
        closer.run(k);
    for (const auto& b : blocks)
        if (!nested.contains(b.lam)) closer.run(&b);
    return closer.fun();
}

} // namespace mim::plug::mach
