#include "mim/plug/attr/attr.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <map>
#include <sstream>

#include <fe/algo.h>

#include <mim/driver.h>
#include <mim/phase.h>
#include <mim/plugin.h>
#include <mim/rewrite.h>
#include <mim/tuple.h>

#include <mim/plug/core/core.h>

namespace mim::plug::attr {

static bool has_attrs(World&);

class Drop : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    void start() final {
        if (has_attrs(old_world())) RWPhase::start();
    }

    const Def* rewrite_imm_App(const App* app) final {
        if (Axm::isa<on>(app)) return rewrite(app->arg());
        return RWPhase::rewrite_imm_App(app);
    }
};

/// A jump table that Profile counts: a Switch over a Tuple of basic blocks.
/// It need not be the callee of a Lam's body: a branch target that only branches again is η-reduced to its Switch.
static std::optional<Switch> isa_site(const Def* def) {
    auto sw = Switch(def);
    if (!sw || !sw.tuple()->isa<Tuple>()) return {};
    if (auto pi = Pi::isa_basicblock(def->type()); !pi || pi->isa_mut()) return {};
    return sw;
}

/// Does `-X attr:prof-gen` or `-X attr:prof-gen=<kind>` ask to record @p kind?
static bool records(fe::View<std::string> args, std::string_view kind) {
    if (arg_flag(args, "prof-gen")) return true;
    auto val = arg_value(args, "prof-gen");
    return val && (*val == kind || *val == "all");
}

static bool is_int(const Def* type) { return type->isa<Nat>() || Idx::isa_lit(type); }

/// Looks through what a comparison usually wraps its operand in: an offset, as in `x - lo ≤ᵤ w`, or a conversion.
static const Def* peel(const Def* def) {
    for (;;)
        if (auto add = Axm::isa(core::wrap::add, def); add && add->arg(2, 1)->isa<Lit>())
            def = add->arg(2, 0);
        else if (auto conv = Axm::isa<core::conv>(def))
            def = conv->arg();
        else if (auto nat = Axm::isa<core::idx2nat>(def))
            def = nat->arg();
        else if (auto cast = Axm::isa<core::bitcast>(def); cast && is_int(cast->arg()->type()))
            def = cast->arg();
        else
            return def;
}

static constexpr size_t Max_Operands = 6;

static void add_operand(const Def* op, DefVec& res) {
    if (!op->isa<Lit>() && is_int(op->type()) && res.size() != Max_Operands && std::ranges::find(res, op) == res.end())
        res.emplace_back(op);
}

static void compared(const Def* cond, DefVec& res) {
    if (auto wrapped = Axm::isa<on>(cond)) return compared(wrapped->arg(), res);
    if (auto bit = Axm::isa<core::bit2>(cond)) {
        for (auto op : bit->args<2>())
            compared(op, res);
        return;
    }
    auto cmp = (const App*)nullptr;
    if (auto icmp = Axm::isa<core::icmp>(cond)) cmp = icmp;
    if (auto ncmp = Axm::isa<core::ncmp>(cond)) cmp = ncmp;
    if (!cmp) return;
    for (auto op : cmp->args<2>())
        add_operand(peel(op), res);
}

static u32 fnv(u32 h, u32 x) { return (h ^ x) * 16777619u; }

static u32 fnv(u32 h, std::string_view s) {
    for (auto c : s)
        h = fnv(h, u8(c));
    return h;
}

/// A hash of what @p def computes that no gid enters, so that another run of the compiler yields the same.
/// Attributes do not count: a condition is the same branch with and without them.
static u32 shape(const Def* def, int depth = 6) {
    if (auto wrapped = Axm::isa<on>(def)) return shape(wrapped->arg(), depth);
    auto h = fnv(2166136261u, u32(def->node()));
    if (auto lit = def->isa<Lit>()) return fnv(h, u32(lit->get<u64>()));
    if (auto var = def->isa<Var>()) return fnv(h, var->binder()->sym().view());
    if (def->isa<Axm>() || def->isa_mut()) return fnv(h, def->sym().view());
    if (depth == 0) return h;
    for (auto op : def->ops())
        h = fnv(h, shape(op, depth - 1));
    return h;
}

/// What a profile records at a branch: the integers its condition compares and the `Nat` parameters its targets
/// mention. The latter are the sizes a target computes with, whether the condition tests them or not. A record names
/// its operand by its shape(), so the order here is of no concern.
static DefVec operands(const Switch& site) {
    auto res = DefVec();
    compared(site.index(), res);
    for (size_t i = 0, n = site.num_targets(); i != n; ++i)
        for (auto var : site.target(i)->free_vars())
            if (auto lam = var->binder()->isa<Lam>())
                for (size_t j = 0, m = lam->num_tvars(); j != m; ++j)
                    if (auto param = lam->tvar(j); param->type()->isa<Nat>()) add_operand(param, res);
    return res;
}

/// The Lams of a curried function `f {m n: Nat} (a: T, return: Cn U)`; only the last one is a continuation.
static fe::Vector<Lam*> curried(Lam* lam) {
    auto chain = fe::Vector<Lam*>();
    for (; lam && lam->is_set(); lam = lam->body()->isa_mut<Lam>()) {
        chain.emplace_back(lam);
        if (Pi::isa_cn(lam->type())) return chain;
    }
    return {};
}

/// Converts @p val to the type @p to that it has for the special values.
/// A continuation is wrapped instead, as it must convert what it is passed back again.
static const Def* cast(const Def* to, const Def* val) {
    auto& w   = val->world();
    auto from = val->type();
    if (from == to) return val;
    if (auto sigma = to->isa_imm<Sigma>(); sigma && from->isa_imm<Sigma>()) {
        auto n = sigma->num_ops();
        return w.tuple(DefVec(n, [&](size_t i) { return cast(sigma->op(i), val->proj(n, i)); }));
    }
    if (auto pi = Pi::isa_cn(to); pi && Pi::isa_cn(from)) {
        auto wrapper = w.mut_con(pi->dom())->set(val->sym());
        wrapper->app(false, val, cast(from->as<Pi>()->dom(), wrapper->var()));
        return wrapper;
    }
    return w.call<core::bitcast>(to, val);
}

/// A body of a continuation for special values of parameters, and the test for these values.
struct Clone {
    const Def* cond;
    const Def* body;
    u64 other, taken; ///< How often a profile saw `cond` fail and hold.
};

/// The body of @p where with the vars of @p chain replaced by @p subst; @p where itself stays as it is.
/// @p where is `chain.back()` or nested in it.
/// @returns `std::nullopt` if the body does not depend on what @p subst replaces, or if it needs more new Defs than
/// @p budget has left.
static std::optional<Clone> specialize(const fe::Vector<Lam*>& chain,
                                       fe::Vector<DefVec> subst,
                                       const Def* cond,
                                       u64 other,
                                       u64 taken,
                                       Lam* where,
                                       u64* budget = nullptr) {
    auto& w = where->world();

    // A parameter whose type mentions a specialized one is converted to that type for the special value.
    auto types = VarRewriter(w);
    auto terms = VarRewriter(w);
    for (size_t i = 0, e = chain.size(); i != e; ++i)
        if (auto var = chain[i]->has_var()) types.add(var, w.tuple(subst[i]));
    for (auto& arg : subst.back())
        arg = cast(types.rewrite(arg->type()), arg);
    for (size_t i = 0, e = chain.size(); i != e; ++i)
        if (auto var = chain[i]->has_var()) terms.add(var, w.tuple(subst[i]));

    auto gid  = w.curr_gid();
    auto body = terms.rewrite(where->body());
    if (body == where->body()) return {};
    if (budget) {
        auto cost = u64(w.curr_gid() - gid);
        if (cost > *budget) return {};
        *budget -= cost;
    }
    return Clone{cond, body, other, taken};
}

/// An RWPhase that gives continuations clones of their bodies.
/// A subclass plans them on the old World, which it leaves as it is; the rebuilt continuation then gets
/// `(generic, special)#cond ()` as its body, where `generic` is its own body and `special` the clone's.
class Cloner : public RWPhase {
public:
    using RWPhase::RWPhase;

protected:
    std::array<const Def*, 2> rewrite_filter_body(Lam* old_lam, Lam* new_lam) override {
        auto res = RWPhase::rewrite_filter_body(old_lam, new_lam);
        auto i   = clones_.find(old_lam);
        if (i == clones_.end()) return res;

        auto& w = new_world();
        for (const auto& clone : i->second) {
            auto generic = w.mut_con(w.sigma())->set("generic");
            auto special = w.mut_con(w.sigma())->set("special");
            generic->set(false, res[1]);
            special->set(false, rewrite(clone.body));
            auto counts = w.tuple({w.lit_nat(clone.other), w.lit_nat(clone.taken)});
            auto attr   = w.call<all>(Defs{w.call<hits>(counts), w.annex<cloned>()});
            res[1] = w.app(w.extract(w.tuple({generic, special}), w.call<on>(attr, rewrite(clone.cond))), w.tuple());
        }
        return res;
    }

    /// Per continuation of the old World, in the order in which the tests wrap its body: the last one is outermost.
    LamMap<fe::Vector<Clone>> clones_;
};

/// Does @p fn already hold a clone made for a profile? Other external functions are not looked into.
static bool has_clone(Lam* fn) {
    auto marker = fn->world().annex<cloned>();
    for (auto queue = fe::BFSWorklist<DefSet>{fn->body()}; !queue.empty();) {
        auto def = queue.pop();
        if (def == marker) return true;
        if (auto lam = def->isa_mut<Lam>(); lam && lam->is_external()) continue;
        for (auto dep : def->deps())
            queue.push(dep);
    }
    return false;
}

class Profile : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    enum class Mode { Off, Gen, Use };

    /// Is this the stage at the start of the pipeline?
    bool early() const { return annex() == Annex::base<attr::early>(); }

    void start() final {
        auto use = arg_value(args(), "prof-use");
        auto gen = records(args(), early() ? "early" : "branches");
        if (!(use && !use->empty()) && !gen) return;

        identify();
        if (use && !use->empty() && read(std::string(*use)))
            mode_ = Mode::Use;
        else if (gen)
            mode_ = Mode::Gen;
        else
            return;

        if (num_shared_ != 0)
            log().i("profile: {} of {} branches are only told apart by their order", num_shared_, num_sites_);
        RWPhase::start();
        if (mode_ == Mode::Use) log().i("profile: annotated {} of {} branches", num_annotated_, num_sites_);
    }

    /// Numbers every branch by where it is and what it tests, so that the number survives whatever else changes:
    /// the name of the first function that reaches it, its offset from the start of that function in the source,
    /// the shape of its condition, and the number of its targets.
    /// The targets themselves do not count: instrumenting or cloning one must not rename the branch.
    /// The two stages number apart.
    void identify() {
        auto fns = fe::Vector<Lam*>();
        for (auto mut : old_world().externals().muts())
            if (auto lam = mut->isa<Lam>()) fns.emplace_back(lam);
        // A Sym may hold a short name itself, so a view of one must not outlive it.
        std::ranges::sort(fns, [](Lam* a, Lam* b) { return a->sym() < b->sym(); });

        auto used  = ankerl::unordered_dense::map<u32, u32>();
        auto queue = fe::BFSWorklist<DefSet>();
        for (auto fn : fns) {
            // What is left of a function that an earlier stage cloned serves the cases the profile did not see.
            auto residue = fn->is_set() && has_clone(fn);
            queue.push(fn);
            while (!queue.empty()) {
                auto def = queue.pop();
                if (auto site = isa_site(def); site && residue) {
                    stale_.emplace(def);
                } else if (site) {
                    auto h = fnv(2166136261u, fn->sym().view());
                    if (auto loc = def->loc(), at = fn->loc(); loc && at && loc.src == at.src)
                        h = fnv(h, loc.begin.off - at.begin.off);
                    h = fnv(h, shape(site->index()));
                    h = fnv(h, u32(site->num_targets()));
                    // Branches that agree in all of the above are told apart by the order in which they are found.
                    if (auto nth = used[h]++; nth != 0) h = fnv(h, nth), ++num_shared_;
                    ids_.emplace(def, (h & ~Early_Bit) | (early() ? Early_Bit : 0));
                }
                for (auto dep : def->deps())
                    queue.push(dep);
            }
        }
        num_sites_ = ids_.size();
    }

    bool read(const std::string& file) {
        auto is  = std::ifstream(file);
        auto tag = std::string();
        if (u32 version; !(is >> tag >> version) || tag != "mimprof" || version != Version) {
            log().w("ignoring `-X attr:prof-use={}`: not a profile", file);
            return false;
        }
        for (std::string line; std::getline(is, line);) {
            auto ls = std::istringstream(line);
            u32 site, target;
            u64 count, work;
            if (!(ls >> tag >> site) || bool(site & Early_Bit) != early()) continue;
            if (tag == "b" && ls >> target >> count >> work) {
                auto& counts = profile_[site];
                if (counts.size() <= target) counts.resize(target + 1);
                counts[target].first += count;
                counts[target].second += work;
            } else if (Seen seen; tag == "r" && ls >> seen.operand >> seen.target >> seen.total >> seen.lo >> seen.hi) {
                for (auto& [value, n] : seen.tops)
                    ls >> value >> n;
                seen_[site].emplace_back(seen);
            } else if (Joint joint;
                       tag == "t" && ls >> joint.target >> joint.count >> work >> count && joint.target != Entry) {
                joint.items.resize(count);
                for (auto& [operand, value] : joint.items)
                    ls >> operand >> value;
                if (ls) joints_[site].emplace_back(std::move(joint));
            }
        }
        return !profile_.empty();
    }

    Lam* seen_fn() {
        if (!seen_fn_) {
            auto& w  = new_world();
            auto dom = DefVec{w.type_i32(), w.type_i32(), w.type_i32()};
            for (size_t i = 0; i != Max_Operands; ++i)
                dom.emplace_back(w.type_i32()), dom.emplace_back(w.type_i64());
            dom.emplace_back(w.cn(w.type_i64()));
            // The stages call the counters by names of their own: a phase in between may give one a `mem.M`.
            seen_fn_ = w.mut_con(dom)->set(early() ? "mim_prof_seen_early" : "mim_prof_seen");
        }
        return seen_fn_;
    }

    const Def* to_i64(const Def* val) {
        auto& w = new_world();
        if (val->type()->isa<Nat>()) return w.call<core::bitcast>(w.type_i64(), val);
        return core::zext(w, val);
    }

    Lam* hit() {
        if (!hit_) {
            auto& w = new_world();
            auto i  = w.type_i32();
            hit_    = w.mut_con({i, i, w.cn(i)})->set(early() ? "mim_prof_hit_early" : "mim_prof_hit");
        }
        return hit_;
    }

    const Def* rewrite_imm_Extract(const Extract* extract) final {
        auto site = isa_site(extract);
        if (!site) return RWPhase::rewrite_imm_Extract(extract);

        auto& w    = new_world();
        auto n     = site->num_targets();
        auto index = rewrite(site->index());
        auto tuple = rewrite(site->tuple());

        if (stale_.contains(extract)) return w.extract(tuple, index)->set(extract->dbg_key());
        auto ops = operands(*site);
        auto id  = ids_.at(extract);

        if (mode_ == Mode::Gen) {
            // The calls sit in Lams of their own, whose continuations take a value so that they are no η-redexes.
            auto edge   = w.mut_con(rewrite(extract->type())->as<Pi>()->dom())->set("prof_edge");
            auto target = w.call(core::conv::u, core::Mode::none, w.lit_i32(), index);
            auto next   = w.mut_con(ops.empty() ? w.type_i32() : w.type_i64())->set("prof_next");
            next->app(false, w.extract(tuple, index)->set(extract->dbg_key()), edge->var());
            if (!ops.empty()) {
                // One call takes all operands, so that the profile knows which values occur together.
                auto args = DefVec{w.lit_i32(id), target, w.lit_i32(u32(ops.size()))};
                for (size_t i = 0; i != Max_Operands; ++i) {
                    args.emplace_back(w.lit_i32(i < ops.size() ? shape(ops[i]) : 0));
                    args.emplace_back(i < ops.size() ? to_i64(rewrite(ops[i])) : w.lit(w.type_i64(), 0));
                }
                args.emplace_back(next);
                next = w.mut_con(w.type_i32())->set("prof_next");
                next->app(false, seen_fn(), args);
            }
            edge->app(false, hit(), {w.lit_i32(id), target, next});
            return edge;
        }

        auto attr = (const Def*)nullptr;
        if (auto i = profile_.find(id); i != profile_.end() && i->second.size() <= n) {
            auto get    = [&](size_t t) { return t < i->second.size() ? i->second[t] : std::pair<u64, u64>(0, 0); };
            auto counts = DefVec(n, [&](size_t t) { return w.lit_nat(get(t).first); });
            auto works  = DefVec(n, [&](size_t t) { return w.lit_nat(get(t).second); });
            attr        = w.call<hits>(w.tuple(counts));
            if (std::ranges::any_of(i->second, [](auto p) { return p.second != 0; }))
                attr = w.call<all>(Defs{attr, w.call<work>(w.tuple(works))});
            ++num_annotated_;
        }
        if (auto i = seen_.find(id); attr && i != seen_.end())
            for (const auto& seen : i->second) {
                auto op = std::ranges::find(ops, seen.operand, [](const Def* def) { return shape(def); });
                if (op == ops.end()) continue;
                auto tops = DefVec(seen.tops.size(), [&](size_t t) {
                    return w.tuple({w.lit_nat(seen.tops[t].first), w.lit_nat(seen.tops[t].second)});
                });
                auto what = w.tuple({w.lit_nat(seen.target), w.lit_nat(seen.lo), w.lit_nat(seen.hi),
                                     w.lit_nat(seen.total), w.tuple(tops)});
                attr      = w.call<all>(Defs{attr, w.call<attr::seen>(rewrite(*op), what)});
            }
        if (auto i = joints_.find(id); attr && i != joints_.end()) {
            auto counts = profile_.find(id);
            std::ranges::stable_sort(i->second, std::greater(), &Joint::count);
            auto shown = fe::Vector<size_t>(n, 0);
            for (const auto& joint : i->second) {
                if (joint.target >= n || shown[joint.target]++ == Max_Tuples) continue;
                auto xs = DefVec(), vs = DefVec();
                for (auto [operand, value] : joint.items)
                    if (auto op = std::ranges::find(ops, operand, [](const Def* def) { return shape(def); });
                        op != ops.end())
                        xs.emplace_back(rewrite(*op)), vs.emplace_back(w.lit_nat(value));
                if (xs.size() != joint.items.size() || xs.empty()) continue;
                auto cases = joint.target < counts->second.size() ? counts->second[joint.target].first : 0;
                auto what  = w.tuple({w.lit_nat(joint.target), w.lit_nat(cases), w.lit_nat(joint.count), w.tuple(vs)});
                attr       = w.call<all>(Defs{attr, w.call<attr::joint>(w.tuple(xs), w.lit_nat(xs.size()), what)});
            }
        }
        return w.extract(tuple, attr ? w.call<on>(attr, index) : index)->set(extract->dbg_key());
    }

    static constexpr u32 Version       = 1;
    static constexpr u32 Entry         = u32(-1); ///< The target of a function's entry, which attr.values reads.
    static constexpr size_t Max_Tuples = 4;
    static constexpr u32 Early_Bit     = u32(1) << 31;

    struct Seen {
        u32 operand, target;
        u64 total, lo, hi;
        std::array<std::pair<u64, u64>, 4> tops;
    };

    struct Joint {
        u32 target;
        u64 count;
        fe::Vector<std::pair<u32, u64>> items; ///< Operands and their values.
    };

    Mode mode_            = Mode::Off;
    size_t num_sites_     = 0;
    size_t num_shared_    = 0;
    size_t num_annotated_ = 0;
    Lam* hit_             = nullptr;
    Lam* seen_fn_         = nullptr;
    DefMap<u32> ids_;
    DefSet stale_; ///< Branches that get no records and no counters.
    ankerl::unordered_dense::map<u32, fe::Vector<std::pair<u64, u64>>> profile_; ///< Per target: its count and work.
    ankerl::unordered_dense::map<u32, fe::Vector<Seen>> seen_;
    ankerl::unordered_dense::map<u32, fe::Vector<Joint>> joints_;
};

/// Clones code for the values that a profile saw its sizes and tested integers have.
/// It reads them off the `seen` attributes on the branch conditions, so it works on whatever put them there.
/// What is cloned is a single branch target or a whole function; the hottest candidates go first, within a size budget.
class Version : public Cloner {
public:
    using Cloner::Cloner;

private:
    struct Stat {
        u64 total = 0, lo = std::numeric_limits<u64>::max(), hi = 0;
        std::map<u64, u64> tops;

        std::pair<u64, u64> top() const {
            auto res = std::pair<u64, u64>(0, 0);
            for (auto [value, count] : tops)
                if (count > res.second) res = {value, count};
            return res;
        }
    };

    /// The @p index-th parameter of @p binder.
    struct Key {
        Lam* binder;
        u64 index;

        bool operator==(const Key&) const = default;
        auto operator<=>(const Key& other) const {
            return std::pair(binder->gid(), index) <=> std::pair(other.binder->gid(), other.index);
        }
    };

    using Stats = std::map<Key, Stat>;
    /// Values that parameters had together, and how often.
    using Tuple  = std::vector<std::pair<Key, u64>>;
    using Tuples = std::map<Tuple, u64>;

    /// A branch target, how much of the recorded run it accounts for, and what its parameters were.
    struct Arm {
        Lam* lam   = nullptr;
        u64 weight = 0;
        Stats stats;
        Tuples tuples;
    };

    struct Pick {
        Key key;
        u64 value, count, total;
    };

    void start() final {
        if (!arg_value(args(), "prof-use")) return;
        if (auto min = driver().arg_nat("attr", "spec-min")) min_percent_ = u64(*min);
        if (auto hot = driver().arg_nat("attr", "spec-hot")) hot_percent_ = u64(*hot);
        auto growth = u64(100);
        if (auto size = driver().arg_nat("attr", "spec-size")) growth = u64(*size);

        auto size = u64(0);
        auto todo = fe::BFSWorklist<DefSet>();
        for (auto mut : old_world().externals().muts())
            todo.push(mut);
        while (!todo.empty()) {
            auto def = todo.pop();
            ++size;
            if (auto site = isa_site(def))
                if (auto wrapped = Axm::isa<on>(site->index()))
                    collect(def, *site, wrapped->decurry()->decurry()->arg());
            for (auto dep : def->deps())
                todo.push(dep);
        }
        if (all_.empty()) return;
        budget_ = size * growth / 100;

        // The hottest function goes first, as the budget may not last for all.
        auto chains = std::map<u32, fe::Vector<Lam*>>();
        for (const auto& [key, _] : all_)
            if (auto chain = chain_of(key.binder); !chain.empty()) chains.emplace(chain.front()->gid(), chain);
        auto order = fe::Vector<std::pair<u64, fe::Vector<Lam*>>>();
        for (const auto& [_, chain] : chains)
            order.emplace_back(weight(within(chain, all_)), chain);
        std::ranges::stable_sort(order, std::greater(), [](const auto& p) { return p.first; });

        for (const auto& [heat, chain] : order) {
            auto whole = within(chain, all_);
            auto fn    = chain.back();
            if (has_clone(fn)) continue;
            auto every = picks(chain, whole, joint_);

            // Targets that each have values of their own are cloned one by one; a clone of the function fits one only.
            auto targets = fe::Vector<std::tuple<u64, Lam*, fe::Vector<Pick>>>();
            for (const auto& [_, arm] : arms_)
                if (arm.lam && arm.lam != fn && usable(arm.lam) && hot(arm.weight, arm.lam))
                    if (auto ps = picks(chain, within(chain, arm.stats), arm.tuples); !ps.empty())
                        targets.emplace_back(arm.weight, arm.lam, ps);
            std::ranges::stable_sort(targets, std::greater(), [](const auto& t) { return std::get<0>(t); });
            auto differ = std::ranges::any_of(targets, [&](const auto& t) { return !same(std::get<2>(t), every); });

            auto cloned = false;
            if (differ)
                for (const auto& [_, lam, ps] : targets)
                    cloned |= clone(chain, ps, lam);
            if (cloned || !usable(fn) || !hot(heat, fn)) continue;
            if (every.empty() || !clone(chain, every, fn)) several(chain, whole, fn);
        }

        RWPhase::start();
    }

    /// The attributes are spent: a later run of this phase must not clone for them again.
    const Def* rewrite_imm_App(const App* app) final {
        if (Axm::isa<attr::seen>(app)) return new_world().annex<none>();
        return RWPhase::rewrite_imm_App(app);
    }

    static void flatten(const Def* attr, DefVec& res) {
        if (auto both = Axm::isa<attr::all>(attr))
            for (auto op : both->args<2>())
                flatten(op, res);
        else
            res.emplace_back(attr);
    }

    /// Reads the attributes of one branch.
    /// A target weighs its `work`, or else its count; what a target saw enters the totals of a parameter by that
    /// weight.
    void collect(const Def* site_def, const Switch& site, const Def* attr) {
        auto attrs = DefVec();
        flatten(attr, attrs);

        auto n      = site.num_targets();
        auto counts = fe::Vector<u64>(n, 0), works = fe::Vector<u64>(n, 0);
        auto read = [&](const Def* tuple, fe::Vector<u64>& into) {
            if (auto lits = tuple->projs([](const Def* def) { return Lit::isa<u64>(def); }); lits.size() == n)
                for (size_t i = 0; i != n; ++i)
                    into[i] = lits[i].value_or(0);
        };
        for (auto a : attrs) {
            if (auto hits = Axm::isa<attr::hits>(a)) read(hits->arg(), counts);
            if (auto work = Axm::isa<attr::work>(a)) read(work->arg(), works);
        }
        auto by_work = std::ranges::any_of(works, [](u64 w) { return w != 0; });

        auto seens = fe::Vector<const App*>();
        for (auto a : attrs)
            if (auto seen = Axm::isa<attr::seen>(a)) seens.emplace_back(seen);
        for (auto seen : seens)
            if (auto arm = Lit::as<u64>(seen->arg(5, 0)); arm < n)
                counts[arm] = std::max(counts[arm], Lit::as<u64>(seen->arg(5, 3)));
        const auto& weights = by_work ? works : counts;
        for (auto w : weights)
            total_ += w;

        for (auto a : attrs) {
            auto joint = Axm::isa<attr::joint>(a);
            if (!joint) continue;
            auto [arm, cases, count, vs] = joint->args<4>([](const Def* def) { return def; });
            auto m                       = Lit::as<nat_t>(joint->decurry()->arg());
            auto xs                      = joint->decurry()->decurry()->arg();
            auto target                  = Lit::as<u64>(arm);
            if (target >= n || Lit::as<u64>(cases) == 0) continue;

            // A value that is no parameter drops out, which merges the sets that only differ in it.
            auto tuple = Tuple();
            for (nat_t i = 0; i != m; ++i)
                if (auto key = key_of(xs->proj(m, i))) tuple.emplace_back(*key, Lit::as<u64>(vs->proj(m, i)));
            if (tuple.empty()) continue;
            std::ranges::sort(tuple);

            auto& slot  = arms_[{site_def->gid(), target}];
            slot.lam    = site.target(target)->isa_mut<Lam>();
            slot.weight = weights[target];
            slot.tuples[tuple] += Lit::as<u64>(count);
            joint_[tuple] += u64(double(Lit::as<u64>(count)) * double(weights[target]) / double(Lit::as<u64>(cases)));
        }

        for (auto seen : seens) {
            auto found = key_of(seen->decurry()->arg());
            if (!found) continue;
            auto key                        = *found;
            auto [arm, lo, hi, total, tops] = seen->args<5>([](const Def* def) { return def; });
            auto target                     = Lit::as<u64>(arm);
            auto cases                      = Lit::as<u64>(total);
            if (target >= n || cases == 0) continue;

            auto& slot  = arms_[{site_def->gid(), target}];
            slot.lam    = site.target(target)->isa_mut<Lam>();
            slot.weight = weights[target];
            auto scale  = double(weights[target]) / double(cases);
            for (auto [stat, factor] : {std::pair(&all_[key], scale), std::pair(&slot.stats[key], 1.0)}) {
                stat->total += u64(double(cases) * factor);
                stat->lo = std::min(stat->lo, Lit::as<u64>(lo));
                stat->hi = std::max(stat->hi, Lit::as<u64>(hi));
                for (auto top : tops->projs<4>()) {
                    auto [value, count] = top->projs<2>([](const Def* def) { return Lit::as<u64>(def); });
                    if (count != 0) stat->tops[value] += u64(double(count) * factor);
                }
            }
        }
    }

    /// The parameter that @p def is, if it is one.
    static std::optional<Key> key_of(const Def* def) {
        auto [var, index] = Var::isa_tproj(def);
        if (!var) return {};
        auto binder = var->binder()->isa<Lam>();
        if (!binder || (!index && binder->num_tvars() != 1)) return {};
        return Key{binder, index ? u64(*index) : 0};
    }

    /// The curried function that @p binder belongs to: the longest chain of a recorded binder that contains it.
    fe::Vector<Lam*> chain_of(Lam* binder) const {
        auto res = fe::Vector<Lam*>();
        for (const auto& [key, _] : all_)
            if (auto chain = curried(key.binder);
                chain.size() > res.size() && std::ranges::find(chain, binder) != chain.end())
                res = chain;
        return res;
    }

    static Stats within(const fe::Vector<Lam*>& chain, const Stats& stats) {
        auto res = Stats();
        for (const auto& [key, stat] : stats)
            if (std::ranges::find(chain, key.binder) != chain.end()) res.emplace(key, stat);
        return res;
    }

    static u64 weight(const Stats& stats) {
        auto res = u64(0);
        for (const auto& [_, stat] : stats)
            res = std::max(res, stat.total);
        return res;
    }

    /// Does @p lam account for enough of the recorded run to be worth a clone?
    bool hot(u64 weight, Lam* lam) const {
        if (weight * 100 >= total_ * hot_percent_) return true;
        log().d("profile: `{}` is too cold to clone", lam->unique_name());
        return false;
    }

    /// A loop header would test its parameter anew in every iteration for nothing.
    static bool usable(Lam* lam) {
        if (!lam->is_set() || !Pi::isa_cn(lam->type())) return false;
        for (auto queue = fe::BFSWorklist<DefSet>{lam->body()}; !queue.empty();) {
            auto def = queue.pop();
            if (def == lam) return false;
            for (auto dep : def->deps())
                queue.push(dep);
        }
        return true;
    }

    const Def* cmp(core::icmp i, core::ncmp n, const Def* x, u64 val) {
        auto& w  = old_world();
        auto lit = w.lit(x->type(), val);
        if (x->type()->isa<Nat>()) return w.call(n, Defs{x, lit});
        return w.call(i, Defs{x, lit});
    }

    static fe::Vector<DefVec> params(const fe::Vector<Lam*>& chain) {
        auto res = fe::Vector<DefVec>();
        for (auto lam : chain)
            res.emplace_back(lam->num_tvars(), [&](size_t i) { return lam->tvar(i); });
        return res;
    }

    static const Def*& slot(const fe::Vector<Lam*>& chain, fe::Vector<DefVec>& subst, Key key) {
        return subst[std::ranges::find(chain, key.binder) - chain.begin()][key.index];
    }

    /// Clones @p where for all of @p picks at once.
    bool clone(const fe::Vector<Lam*>& chain, const fe::Vector<Pick>& picks, Lam* where) {
        auto& w    = old_world();
        auto subst = params(chain);
        auto cond  = (const Def*)nullptr;
        auto count = std::numeric_limits<u64>::max(), total = u64(0);
        for (const auto& pick : picks) {
            auto& arg = slot(chain, subst, pick.key);
            auto eq   = cmp(core::icmp::e, core::ncmp::e, arg, pick.value);
            cond      = cond ? w.call(core::bit2::and_, core::Mode::none, Defs{cond, eq}) : eq;
            count     = std::min(count, pick.count);
            total     = std::max(total, pick.total);
            arg       = w.lit(arg->type(), pick.value);
        }
        try {
            auto clone = specialize(chain, subst, cond, total - count, count, where, &budget_);
            if (!clone) {
                log().d("profile: no clone of `{}`: it gains nothing or exceeds the size budget", where->unique_name());
                return false;
            }
            clones_[where].emplace_back(*clone);
        } catch (const Error::Bail&) {
            log().i("profile: `{}` does not type-check for the profiled values", where->unique_name());
            return false;
        }
        log().i("profile: cloned `{}` for {} fixed parameter(s)", where->unique_name(), picks.size());
        return true;
    }

    bool valid(Key key) const {
        return key.index < key.binder->num_tvars() && is_int(key.binder->tvar(key.index)->type());
    }

    /// A value for every parameter that mostly has that one.
    fe::Vector<Pick> singles(const Stats& stats) const {
        auto picks = fe::Vector<Pick>();
        for (const auto& [key, stat] : stats)
            if (auto [value, count] = stat.top(); valid(key) && count * 100 >= stat.total * min_percent_)
                picks.emplace_back(Pick{key, value, count, stat.total});
        return picks;
    }

    /// The value sets of @p tuples for the parameters of @p chain, most frequent first, and the sum of their counts.
    /// Sets that name other parameters than the most frequent ones do are left out.
    std::pair<fe::Vector<std::pair<Tuple, u64>>, u64> project(const fe::Vector<Lam*>& chain,
                                                              const Tuples& tuples) const {
        auto by_keys = std::map<std::vector<Key>, std::pair<u64, Tuples>>();
        for (const auto& [tuple, count] : tuples) {
            auto mine = Tuple();
            auto keys = std::vector<Key>();
            for (auto [key, value] : tuple)
                if (std::ranges::find(chain, key.binder) != chain.end() && valid(key))
                    mine.emplace_back(key, value), keys.emplace_back(key);
            if (mine.empty()) continue;
            auto& [sum, sets] = by_keys[keys];
            sum += count;
            sets[mine] += count;
        }
        if (by_keys.empty()) return {};
        const auto& [sum, sets]
            = std::ranges::max_element(by_keys, {}, [](const auto& p) { return p.second.first; })->second;
        auto res = fe::Vector<std::pair<Tuple, u64>>(sets.begin(), sets.end());
        std::ranges::stable_sort(res, std::greater(), [](const auto& p) { return p.second; });
        return {res, sum};
    }

    static fe::Vector<Pick> picks_of(const Tuple& tuple, u64 count, u64 total) {
        auto res = fe::Vector<Pick>();
        for (auto [key, value] : tuple)
            res.emplace_back(Pick{key, value, count, total});
        return res;
    }

    /// What to fix in one clone: the values that several parameters mostly have together, where the profile knows
    /// that, and else a value for every parameter that mostly has that one.
    fe::Vector<Pick> picks(const fe::Vector<Lam*>& chain, const Stats& stats, const Tuples& tuples) const {
        if (auto [sets, total] = project(chain, tuples); !sets.empty() && sets.front().first.size() > 1) {
            if (sets.front().second * 100 >= total * min_percent_)
                return picks_of(sets.front().first, sets.front().second, total);
            return {};
        }
        return singles(stats);
    }

    static bool same(const fe::Vector<Pick>& a, const fe::Vector<Pick>& b) {
        return std::ranges::equal(a, b, [](const Pick& x, const Pick& y) {
            return x.key.binder == y.key.binder && x.key.index == y.key.index && x.value == y.value;
        });
    }

    /// Clones @p where for up to Max_Values sets of values that its parameters have together, if they make up most
    /// cases. Without such sets, it does so per value of the parameter recorded most often.
    void several(const fe::Vector<Lam*>& chain, const Stats& stats, Lam* where) {
        if (auto [sets, total] = project(chain, joint_); !sets.empty() && sets.front().first.size() > 1) {
            auto often = size_t(0);
            auto sum   = u64(0);
            for (; often != sets.size() && often != Max_Values && sets[often].second * 10 >= total; ++often)
                sum += sets[often].second;
            if (sum * 100 >= total * min_percent_)
                for (size_t t = often; t-- != 0;)
                    clone(chain, picks_of(sets[t].first, sets[t].second, total), where);
            return;
        }

        auto best
            = std::ranges::max_element(stats, {}, [&](const auto& p) { return valid(p.first) ? p.second.total : 0; });
        if (best == stats.end() || !valid(best->first)) return;
        const auto& [key, stat] = *best;

        auto tops = fe::Vector<std::pair<u64, u64>>(stat.tops.begin(), stat.tops.end());
        std::ranges::sort(
            tops, [](auto a, auto b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
        auto often = size_t(0);
        auto sum   = u64(0);
        for (; often != tops.size() && often != Max_Values && tops[often].second * 10 >= stat.total; ++often)
            sum += tops[often].second;

        if (sum * 100 >= stat.total * min_percent_) {
            // The rarest value goes first, so that the test of the most frequent one ends up outermost.
            for (size_t t = often; t-- != 0;)
                clone(chain, {Pick{key, tops[t].first, tops[t].second, stat.total}}, where);
        }
    }

    static constexpr size_t Max_Values = 4;
    u64 min_percent_                   = 90;
    u64 hot_percent_                   = 1;
    u64 budget_                        = 0;
    u64 total_                         = 0; ///< All recorded branch executions, by `work` where the profile has it.
    Stats all_;
    Tuples joint_; ///< Like all_: what the targets saw, each by its weight.
    std::map<std::pair<u32, u64>, Arm> arms_;
};

/// Profiles what the `Nat` parameters of the external functions are together, and clones a function for the sets
/// of values that most of its work goes to.
/// A parameter is identified by the name of its function and its position, so its profile survives other changes.
class Values : public Cloner {
public:
    using Cloner::Cloner;

private:
    /// Values that parameters had together: how often, and how many branches ran while they did.
    struct Entry {
        u64 count, work;
        fe::Vector<std::pair<u32, u64>> items;
    };

    static u32 site(Lam* lam) { return fnv(2166136261u, lam->sym().view()); }

    void start() final {
        auto use = arg_value(args(), "prof-use");
        if (use && !use->empty()) read(std::string(*use));
        auto gen = profile_.empty() && records(args(), "values");
        if (profile_.empty() && !gen) return;
        if (auto min = driver().arg_nat("attr", "spec-min")) min_percent_ = u64(*min);

        for (auto mut : old_world().externals().muts())
            if (auto lam = mut->isa<Lam>())
                if (auto chain = curried(lam); !chain.empty()) {
                    if (!gen)
                        clone(chain);
                    else if (!sizes(chain).empty())
                        counted_.emplace(chain.back(), chain);
                }
        if (!clones_.empty() || !counted_.empty()) RWPhase::start();
    }

    void read(const std::string& file) {
        auto is  = std::ifstream(file);
        auto tag = std::string();
        if (u32 version; !(is >> tag >> version) || tag != "mimprof" || version != Version) return;
        for (std::string line; std::getline(is, line);) {
            u32 site, target;
            size_t n;
            Entry entry;
            if (auto ls = std::istringstream(line);
                ls >> tag >> site >> target >> entry.count >> entry.work >> n && tag == "t" && target == Target) {
                entry.items.resize(n);
                for (auto& [param, value] : entry.items)
                    ls >> param >> value;
                if (ls) profile_[site].emplace_back(std::move(entry));
            }
        }
    }

    /// The `Nat` parameters of @p chain with their positions, which count across all of its Lams.
    static fe::Vector<std::pair<u32, const Def*>> sizes(const fe::Vector<Lam*>& chain) {
        auto res   = fe::Vector<std::pair<u32, const Def*>>();
        auto param = u32(0);
        for (auto lam : chain)
            for (size_t i = 0, n = lam->num_tvars(); i != n; ++i, ++param)
                if (auto var = lam->tvar(i); var->type()->isa<Nat>() && res.size() != Max_Operands)
                    res.emplace_back(param, var);
        return res;
    }

    /// The rebuilt continuation of a counted function first reports what its sizes are.
    std::array<const Def*, 2> rewrite_filter_body(Lam* old_lam, Lam* new_lam) final {
        auto res = Cloner::rewrite_filter_body(old_lam, new_lam);
        auto i   = counted_.find(old_lam);
        if (i == counted_.end()) return res;

        auto& w     = new_world();
        auto i32    = w.type_i32();
        auto i64    = w.type_i64();
        auto params = sizes(i->second);
        if (!value_) {
            auto dom = DefVec{i32, i32};
            for (size_t p = 0; p != Max_Operands; ++p)
                dom.emplace_back(i32), dom.emplace_back(i64);
            dom.emplace_back(w.cn(i64));
            value_ = w.mut_con(dom)->set("mim_prof_value");
        }

        auto next = w.mut_con(i64)->set("prof_next");
        next->set(false, res[1]);
        auto args = DefVec{w.lit_i32(site(i->second.front())), w.lit_i32(u32(params.size()))};
        for (size_t p = 0; p != Max_Operands; ++p) {
            args.emplace_back(w.lit_i32(p < params.size() ? params[p].first : 0));
            args.emplace_back(p < params.size() ? w.call<core::bitcast>(i64, rewrite(params[p].second))
                                                : w.lit(i64, 0));
        }
        args.emplace_back(next);
        return {res[0], w.app(value_, args)};
    }

    /// `f x = body` becomes `f x = (generic, special)#(x#i == v) ()`, where `special` is `body` for `x#i := v`,
    /// once per set of values that is frequent enough; a set weighs its work, or its count where no work was recorded.
    void clone(const fe::Vector<Lam*>& chain) {
        auto& w = old_world();
        auto it = profile_.find(site(chain.front()));
        if (it == profile_.end() || has_clone(chain.back())) return;

        auto by_work = std::ranges::any_of(it->second, [](const Entry& e) { return e.work != 0; });
        auto weight  = [&](const Entry& e) { return by_work ? e.work : e.count; };
        auto entries = it->second;
        std::ranges::stable_sort(entries, std::greater(), weight);
        auto total = u64(0);
        for (const auto& entry : entries)
            total += weight(entry);

        auto often = size_t(0);
        auto sum   = u64(0);
        for (; often != entries.size() && often != Max_Sets && weight(entries[often]) * 10 >= total; ++often)
            sum += weight(entries[often]);
        if (sum * 100 < total * min_percent_) return;

        // The rarest set goes first, so that the test of the most frequent one ends up outermost.
        auto params = sizes(chain);
        auto clones = size_t(0);
        for (size_t e = often; e-- != 0;) {
            auto plain = fe::Vector<DefVec>();
            for (auto lam : chain)
                plain.emplace_back(lam->num_tvars(), [&](size_t i) { return lam->tvar(i); });
            auto cond = (const Def*)nullptr;
            for (auto [param, value] : entries[e].items) {
                auto p = std::ranges::find(params, param, [](const auto& p) { return p.first; });
                if (p == params.end()) continue;
                auto lit = w.lit_nat(value);
                auto eq  = w.call(core::ncmp::e, Defs{p->second, lit});
                cond     = cond ? w.call(core::bit2::and_, core::Mode::none, Defs{cond, eq}) : eq;
                for (size_t l = 0, pos = 0; l != chain.size(); pos += plain[l++].size())
                    if (param >= pos && param < pos + plain[l].size()) plain[l][param - pos] = lit;
            }
            if (!cond) continue;
            if (auto res
                = specialize(chain, plain, cond, total - weight(entries[e]), weight(entries[e]), chain.back())) {
                clones_[chain.back()].emplace_back(*res);
                ++clones;
            }
        }
        if (clones != 0) log().i("profile: specialized `{}` for {} set(s) of values", chain.front()->sym(), clones);
    }

    static constexpr u32 Version     = 1;
    static constexpr u32 Target      = u32(-1); ///< The target that the records of a function's entry carry.
    static constexpr size_t Max_Sets = 4;
    Lam* value_                      = nullptr;
    u64 min_percent_                 = 90;
    LamMap<fe::Vector<Lam*>> counted_; ///< The functions to count, by their continuation.
    ankerl::unordered_dense::map<u32, fe::Vector<Entry>> profile_;
};

/// Does anything in @p world carry an attribute? A phase that only deals with them need not rebuild it otherwise.
static bool has_attrs(World& world) {
    auto queue = fe::BFSWorklist<DefSet>();
    for (auto mut : world.externals().muts())
        queue.push(mut);
    while (!queue.empty()) {
        auto def = queue.pop();
        if (Axm::isa<on>(def)) return true;
        for (auto dep : def->deps())
            queue.push(dep);
    }
    return false;
}

/// Spends what this plugin attached for its own phases - facts and the records of a profile but `hits`.
/// An attribute of another plugin stays for whoever reads it, as `ll` reads `hits` for its branch weights.
class Lower : public RWPhase {
public:
    using RWPhase::RWPhase;

private:
    void start() final {
        if (has_attrs(old_world())) RWPhase::start();
    }

    const Def* keep(const Def* a) {
        auto& w = new_world();
        if (auto both = Axm::isa<all>(a)) {
            auto [l, r] = both->args<2>([this](const Def* def) { return keep(def); });
            return w.call<all>(Defs{l, r});
        }
        if (Axm::isa<fact>(a) || Axm::isa<work>(a) || Axm::isa<seen>(a) || Axm::isa<joint>(a) || find<cloned>(a))
            return w.annex<none>();
        return rewrite(a);
    }

    const Def* rewrite_imm_App(const App* app) final {
        if (auto wrapped = Axm::isa<on>(app)) return new_world().call<on>(keep(of(wrapped)), rewrite(wrapped->arg()));
        return RWPhase::rewrite_imm_App(app);
    }
};

} // namespace mim::plug::attr

using namespace mim;

static void reg_phases(Flags2Phases& phases) {
    Phase::hook<plug::attr::drop, plug::attr::Drop>(phases);
    Phase::hook<plug::attr::profile, plug::attr::Profile>(phases);
    Phase::hook<plug::attr::early, plug::attr::Profile>(phases);
    Phase::hook<plug::attr::lower, plug::attr::Lower>(phases);
    Phase::hook<plug::attr::values, plug::attr::Values>(phases);
    Phase::hook<plug::attr::version, plug::attr::Version>(phases);
}

// clang-format off
static constexpr PluginArg known_args[] = {
    {"k<id>=<i>",       "Picks alternative `<i>` of the `attr.knob` `<id>`; a knob without a pick is its first alternative."},
    {"knobs=<file>",    "Appends `<id> <n>` to `<file>` for each `attr.knob` `<id>` with `<n>` alternatives."},
    {"prof-gen, prof-gen=early, prof-gen=branches, prof-gen=values",
                        "Makes the program record a profile and write it to `$MIM_PROF`: `early` and `branches` count the taken edges and record the tested integers and used sizes at the start of the pipeline and after the loops are lowered, `values` records the `Nat` parameters of the external functions."},
    {"prof-use=<file>", "Puts the records of `<file>` on the branch conditions as `attr.hits`, `attr.work`, and `attr.seen`, and clones code for the values they show."},
    {"spec-min=<n>",    "`attr.values` clones a function for a parameter value seen in at least `<n>` percent of its calls (default 90)."},
    {"spec-hot=<n>",    "`attr.version` only clones what accounts for at least `<n>` percent of the recorded branch executions (default 1)."},
    {"spec-size=<n>",   "`attr.version` lets all clones together add at most `<n>` percent to the number of Defs of the program (default 100)."},
};
// clang-format on

MIM_PLUGIN_ENTRY(attr) {
    plugin.register_normalizers = plug::attr::register_normalizers;
    plugin.register_phases      = reg_phases;
    plugin.args                 = known_args;
    plugin.num_args             = std::size(known_args);
}
