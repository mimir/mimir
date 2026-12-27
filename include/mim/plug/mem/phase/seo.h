#pragma once

#include <algorithm>
#include <optional>

#include <fe/worklist.h>

#include <mim/def.h>
#include <mim/phase.h>
#include <mim/tuple.h>

#include <mim/util/gid.h>

#include <mim/plug/core/core.h>

namespace mim::plug::mem::phase {

/// Symbolic Expression Optimization.
/// Based on [SSA Translation Is an Abstract Interpretation](https://dl.acm.org/doi/10.1145/3571258).
/// In addition:
/// * propagates whole expressions - not just constants
/// * optimistically combines φs/Vars that are already present with those being constructed through SSA translation
/// * since abstract domain is a MimIR expression, stack slots themselves can be propagated etc.
/// * contifies for free: a continuation parameter that all call sites agree on is propagated away
/// * reduces operator strength: `x * c` becomes a new param if `x` is affine in ⊤ vars that call sites step by `± t`
///
/// Additional papers worth reading:
/// * [Constant propagation with conditional branches](https://dl.acm.org/doi/pdf/10.1145/103135.103136)
/// * [Detecting equality of variables in programs](https://dl.acm.org/doi/10.1145/73560.73561)
/// * [Combining analyses, combining optimizations](https://dl.acm.org/doi/pdf/10.1145/201059.201061)
/// * [Simple and efficient construction of static single assignment
/// form](https://dl.acm.org/doi/10.1007/978-3-642-37051-9_6)
/// * [Contification using dominators](https://dl.acm.org/doi/10.1145/507635.507639)
/// * [Operator Strength Reduction](https://dl.acm.org/doi/10.1145/504709.504710)
///
/// Due to MimIR's sea of node structure a number of other optimizations kick in such as arithmetic simplifications and
/// code motion.
///
/// Lattice per Lam::var:
/// ```
///  ⊤      ← Keep as is
///  |
/// Bundle  ← Vars that (horizontally) behave the same build a single congruence class
///  |
/// Expr    ← Whole expression is propagated (vertically) through var
///  |
///  ⊥
/// ```
/// A var that has reached ⊤ for propagation but still awaits GVN bundling is marked with a dedicated Proxy sentinel.
class SEO : public RWPhase {
public:
    enum class Op { add, sub, mul };

    /// `i ↦ i op t` at a call site; `t == nullptr` means `i ↦ i`.
    struct Step {
        Op op;
        const Def* t;
        core::Mode mode; ///< Which wraps of `i op t` are ⊥.
    };

    /// `x * c` with `x` affine in the tvars of a Lam.
    struct Mul {
        const Def* x;
        const Def* c;

        bool operator==(const Mul&) const = default;
    };

    using Steps = fe::Vector<std::optional<Step>>;
    using Muls  = fe::Vector<Mul>;

private:
    using Super = mim::RWPhase;

    class Analysis : public mim::Analysis {
    public:
        using Super = mim::Analysis;

        Analysis(World& world)
            : mim::Analysis(world, "SEO::Analyzer") {}

        void reset() final;

        // SSA
        const auto& slots() const { return slots_; }
        const Def* lam2sloxy2val(Lam* lam, const Def* sloxy);
        /// Can *every* recorded call site of @p lam supply a value for @p sloxy?
        /// Only then may build_args() find an argument for a phi threaded through @p lam.
        bool can_supply(Lam* lam, const Def* sloxy);

        // OSR
        const Steps* steps(const App* site) const { return fe::lookup(app2steps_, site); }
        const Muls* muls(Lam* lam) const { return fe::lookup(lam2muls_, lam); }
        /// Every step of @p var must have @p mode.
        bool is_iv(const Def* var, core::Mode mode) const {
            auto i = wraps_.find(var);
            return is_top(var) && i != wraps_.end() && (i->second & mode) == core::Mode::none;
        }
        /// The virtual slots that shadow @p sloxy's value times a constant.
        const DefVec* mulxies(const Def* sloxy) const { return fe::lookup(sloxy2mulxies_, sloxy); }

    private:
        // SCCP
        const Proxy* mk_sccp_top(const Def* var);
        const Def* sccp_join(Lam*, const Def*, const Def*);

        /// Records @p known's caller at @p site and taints all of them if known_edge() changes its abstract vars.
        const Def* apply_known(const App* site, Lam* known, DefVec abstr_targs);
        /// Propagates phis, runs SCCP + GVN + OSR, and sets the phis.
        DefVec join_args(const App* site, Lam* known, DefVec& abstr_targs) final;

        // GVN
        const Proxy* mk_bundle(Lam* lam, const Def* var, Defs bundle_vars);
        void gvn_bundle(Lam*, Defs, Defs, fe::Span<const Def*>);
        void gvn_split(Lam*, Defs, fe::Span<const Def*>, fe::Span<const Def*>);

        // SSA
        /// Grows lam2live_ by closing @p lam's free Var%s and @p abstr_args over the lattice and slot2stored_.
        void live(Lam* lam, Defs abstr_args);
        using VarWorklist = fe::DFSWorklist<GIDSet<const Var*>>;
        /// The slot Var%s reachable from @p todo through the lattice and slot2stored_.
        Vars reachable_slots(VarWorklist& todo);
        /// Like free_vars() but skips mem-typed parts, which cannot carry a slot's ptr.
        Vars non_mem_free_vars(const Def* def);
        /// A direct-style call may access every slot reachable from the non-mem parts of its abstract callee and arg.
        void pin_reachable_slots(const Def* abstr_callee, const Def* abstr_arg);
        void pin_slot(const App* slot);
        /// The Lam%s in the value @p abstr may run at any time and any number of times.
        /// So nothing is known about a slot whose address they use, except for a mere load if @p loads is false.
        void pin_captured(const Def* abstr, bool loads);
        /// Is any slot not pinned yet?
        bool promotes() const {
            return std::ranges::any_of(var2slot_ | std::views::values, [this](auto slot) { return !is_top(slot); });
        }
        /// Writes `concr ↦ abstr` resolved against @p sloxy, which pin_slot erases again.
        void resolve(const Def* sloxy, const Def* concr, const Def* abstr);
        void propagate_phis(Lam*, DefVec& vars, DefVec& abstr_args);

        // OSR
        void record_mul(const Def* x, const Def* c);
        /// `load(S) * c` reads the virtual slot that shadows `S * c` if @p c's abstract value stays fixed while `S`
        /// lives.
        const Def* load_mul(const App* mul, const Def* x, const Def* c);
        /// `x * c` spelled via @p mulxy's phis, if @p x is affine in its sloxy's phis.
        const Def* mul_of(const Proxy* mulxy, const Def* x);
        const Def* sloxy2val(const Def* sloxy) { return lam2sloxy2val(curr_mut<Lam>(), sloxy); }
        const Def* sloxy2val(const Def* sloxy, const Def* val) { return lam2sloxy2val_[curr_mut<Lam>()][sloxy] = val; }
        const Def* rewrite_imm_App(const App*) final;
        void leave() final;

        void finalize() final;
        std::pair<Lam*, DefVec> known_call(const App*) final;
        bool needs_targ(Lam*, size_t) final;
        /// A surviving sloxy pins its slot to ⊤.
        void reach(const Proxy*) final;

        // local (reset between iterations)
        LamMap<Def2Def> lam2sloxy2val_;
        DefSet first_;
        DefMap<Vars> non_mem_fvs_;
        DefMap<Steps> app2steps_;
        DefMap<core::Mode> wraps_; ///< The modes that some step `i op t` of a var lacks; only such vars have an entry.
        LamMap<Muls> lam2muls_;
        DefSet used_mulxies_;
        std::array<DefSet, 2> captured_; ///< What pin_captured() has seen, by its `loads`.

        // global (kept between iterations)
        DefSet slots_;                 // actually slot ptrs
        VarMap<const App*> var2slot_;  // slot continuation Var ↦ its slot
        VarMap<Vars> slot2stored_;     // free Var%s of the values stored behind a slot
        VarMap<DefSet> slot2resolved_; // promoted leas and loaded values whose lattice entry depends on the slot
        LamMap<Vars> lam2live_;        // slot Var%s a Lam may access; only grows
        LamSet retains_;               // functions whose return continuation may run again after they returned
        LamMap<MutSet> lam2callers_;   // all muts that apply a Lam; tainted when the Lam's abstract vars change

        // kept across restarts
        DefMap<DefVec> sloxy2mulxies_; // a new mulxy restarts the analysis, as earlier rounds lacked its phis
        DefSet dead_mulxies_;          // never re-added, so restarts cannot oscillate
        bool restart_ = false;
    };

public:
    SEO(World& world, flags_t annex)
        : RWPhase(world, annex, &analysis_)
        , analysis_(world) {}

private:
    const Def* rewrite_imm_App(const App*) final;
    const Def* rewrite_imm_Var(const Var*) final;
    const Def* rewrite_mut_Lam(Lam*) final;

    /// A live phi for a Lam: the @p sloxy it stands for, the @p phi proxy, and its abstract @p val.
    struct Phi {
        const Def* sloxy;
        const Def* phi;
        const Def* val;
    };

    /// The new signature of an old Lam: the old Lam's tvars sieved, with Sig::phis and Sig::muls appended as
    /// candidates. So Sieve::num_new is the new Lam's arity, Sieve::operator[] the rank of an old tvar among the
    /// survivors, and Sieve::cat the rank of a phi or - behind them - a mul; Sig::var yields the parameter of a rank.
    struct Sig {
        fe::Vector<Phi> phis;      ///< Its live phis.
        Muls muls;                 ///< Its strength-reduced products; always kept.
        Sieve sieve{0};            ///< @see Sig
        std::optional<size_t> ret; ///< The rank of the return continuation, which stays last.
        bool todo = false;         ///< Does the old Lam need a new signature at all?

        /// The parameter of @p new_lam for the survivor @p rank.
        const Def* var(Lam* new_lam, size_t rank) const {
            auto last = sieve.num_new() - 1;
            return new_lam->var(last + 1, !ret || rank < *ret ? rank : rank == *ret ? last : rank - 1);
        }
        /// Puts @p defs, one per survivor, in the order of the new signature.
        DefVec order(DefVec defs) const {
            if (ret) std::rotate(defs.begin() + *ret, defs.begin() + *ret + 1, defs.end());
            return defs;
        }
    };

    bool analyze() final;

    /// Does @p old_ptr point (via literal mem.lea%s) into a promoted slot? Then yields its sloxy.
    const Def* isa_promoted(const Def* old_ptr) const;
    /// The (memoized) new signature of @p old_lam.
    const Sig& sig_of(Lam* old_lam);
    /// The new spelling of @p old_lam's var: kept projections become new vars, dropped ones their
    /// propagated value (⊥ for a promoted slot). The single source of truth for both build_lam() and
    /// rewrite_imm_Var(), and hence well-defined independent of build order.
    const Def* var_of(Lam* old_lam);
    /// Builds (and caches) the new Lam for @p old_lam with propagated vars removed and kept phis appended.
    Lam* build_lam(Lam* old_lam);
    /// Builds the argument list for the jump @p old_app to @p old_lam (with the given @p old_targs, one per tvar)
    /// matching the signature built by build_lam().
    DefVec build_args(const App* old_app, Lam* old_lam, Defs old_targs);
    /// The new param that replaces `x * c`, if any.
    const Def* reduced(const Def* x, const Def* c);
    /// `x' - x` across a call site of @p lam that steps its tvars by @p steps, if every tvar of @p x has a step.
    /// The new param of @p old_lam for its `k`-th Sig::muls.
    const Def* mul_var(Lam* old_lam, size_t k);
    std::optional<Step> delta(Lam* lam, const Def* x, const Steps& steps);
    /// @p x with @p lam's tvars replaced by @p old_targs.
    const Def* subst(Lam* lam, const Def* x, Defs old_targs);

    Analysis analysis_;
    LamBiMap lam_old2new_;
    GIDNodeMap<Lam*, Sig> lam2sig_; // a Sig& outlives nested rewrites
    DefVec sloxies_;                // the eliminated sloxies; every Lam's phi candidates
};

} // namespace mim::plug::mem::phase
