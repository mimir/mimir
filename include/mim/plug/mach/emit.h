#pragma once

#include <algorithm>
#include <array>
#include <initializer_list>
#include <optional>
#include <print>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include <fe/bitset.h>

#include <mim/driver.h>

#include "mim/plug/mach/asm.h"
#include "mim/plug/mach/catalog.h"
#include "mim/plug/mach/facts.h"
#include "mim/plug/mach/layout.h"
#include "mim/plug/mach/liveness.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

class Emitter;

/// Emitter::emit, compiled once into `libmim_mach`; Emitter reaches it via `GET_FUN_PTR`.
extern "C" MIM_EXPORT void mim_mach_emit(Emitter&);
/// Emitter::print_insn, likewise.
extern "C" MIM_EXPORT bool mim_mach_print_insn(Emitter&, const Def* res, const Def* f, const Def* x);

/// An immediate or a condition code.
struct Imm {
    u64 val;
};

/// An operand of an Opcode's asm template: a register, an Imm, or the text of an operand.
using Operand = std::variant<size_t, Imm, std::string>;

/// A physical register of a register class.
struct Reg {
    size_t num;
    Target::Class cls                 = Target::Gpr;
    bool operator==(const Reg&) const = default;
};

/// The source of a copy: a register or a literal; `reg.cls` is the class of either.
struct Src {
    Reg reg        = {};
    const Def* imm = nullptr;
    u64 bits       = 0; ///< The width of a value of class `Vec`, which a move has to copy.
};

using Moves = fe::Vector<std::pair<Reg, Src>>;

/// An 8-byte stack slot: the @p i-th spill slot (`Slot`), or of the stack slots of a call, which hold the results
/// beyond the result registers and then the arguments beyond the argument registers, the @p i-th of those that this
/// function passes in the out() bytes (`Out`) or receives from its caller (`In`).
struct FrameLoc {
    enum Area : u8 { Slot, Out, In };
    Area area;
    size_t i;
};

/// A slot that a jump fills with its argument, since the target block only spills that parameter on entry.
struct Store {
    size_t slot;
    Src src;
    const Def* type;
};
using Stores = fe::Vector<Store>;

/// Writes the GNU assembler code of one function on the registers that Color assigned.
/// The control flow is target-independent: jumps, calls, returns, and the entry are parallel copies, the blocks are
/// laid out by layout(), and the callee-saved registers that hold values are saved.
/// A backend derives from it and emits its instructions, moves, branches, prologue, and epilogue.
class Emitter {
public:
    Emitter(std::ostream& os, AsmEmit& emit, Lam* fun)
        : target_(emit.target())
        , os_(os)
        , emit_(emit)
        , fun_(fun) {}
    virtual ~Emitter() = default;

    void emit() { fun_->world().driver().GET_FUN_PTR("mach", mim_mach_emit)(*this); }

protected:
    /// @name Hooks
    ///@{
    /// Emits the instruction @p app on the chain.
    virtual void step(const App* app) = 0;
    /// Copies @p src to @p dst, a register of class `Vec` holding a value of @p bits, by the opcode of `facts.copies`.
    void move(Reg dst, Reg src, u64 bits) {
        if (dst == src) return;
        const auto& t  = target_.tables();
        const auto& op = twin(*mach::lookup(t.catalog, t.copies[dst.cls][copy_column(bits)]));
        auto ops       = fe::Vector<Operand>(operands(op).size(), src.num);
        ops.front()    = dst.num;
        // An alias of one source may fix another input, such as AArch64's `mov` for `orr` with `xzr`.
        for (const auto& alias : std::ranges::equal_range(t.aliases, op.name, {}, &Alias::opcode)) {
            auto ws    = operands(alias.ops);
            auto names = ws | std::views::drop(1) | std::views::values
                       | std::views::filter([](std::string_view n) { return !n.empty(); });
            if (std::ranges::adjacent_find(names, std::ranges::not_equal_to{}) != names.end()) continue;
            for (size_t k = 1; k != ws.size(); ++k)
                if (ws[k].first[0] == '=') ops[k] = size_t(std::stoull(std::string(ws[k].first.substr(1))));
            break;
        }
        print(op, ops);
    }
    virtual void mov_imm(Reg dst, const Def* lit) = 0;
    /// Exchanges two registers of one class, whose values have at most @p bits; only called if a copy cycle has no
    /// spare register.
    virtual void swap(Reg, Reg, u64 /*bits*/) { std::unreachable(); }
    /// A reserved register of class @p cls that breaks a copy cycle instead of swap(), if any.
    std::optional<Reg> scratch(Target::Class cls) const {
        if (auto r = target_.scratch(cls)) return Reg{*r, cls};
        return {};
    }
    /// Copies the spill slots `from` to `to` of @p copies, `(to, from)` pairs, in order.
    /// @p free is a general-purpose register that the function may clobber and that nothing occupies there, if any.
    virtual void copy_slots(fe::View<std::pair<size_t, size_t>> copies, std::optional<size_t> free) = 0;
    /// Does the backend borrow a register, such as in copy_slots() if borrows(), which it keeps in the save_slot()
    /// meanwhile?
    virtual bool saves() const { return false; }
    /// Stores @p src, a value of @p type, into @p loc.
    virtual void store_slot(Src src, const Def* type, FrameLoc loc) = 0;
    /// Loads @p loc, a value of @p type, into @p dst.
    virtual void load_slot(Reg dst, const Def* type, FrameLoc loc) = 0;
    /// Puts the address of @p loc into the general-purpose register @p dst.
    virtual void slot_addr(size_t dst, FrameLoc loc) = 0;
    /// Copies the 8 bytes of @p from to @p to, which need no free register.
    virtual void copy_word(FrameLoc to, FrameLoc from) = 0;
    /// Can a tail jump reach the incoming slots, or must it call and return?
    virtual bool tail_args() const { return true; }
    virtual void jmp(std::string_view label) = 0;
    /// Branches to @p label if the condition code @p cc holds.
    virtual void branch_cc(size_t cc, std::string_view label) = 0;
    /// Branches to @p label if the `Bool` in register @p r is set, or with @p unless, if it is clear.
    virtual void branch_if(size_t r, std::string_view label, bool unless) = 0;
    virtual void call_insn(std::string_view sym)                          = 0;
    virtual void jmp_addr(size_t r)  = 0; ///< Jumps to the address in the general-purpose register @p r.
    virtual void call_addr(size_t r) = 0; ///< Calls the address in the general-purpose register @p r.
    /// The caller-saved register that holds the address of a call or jump if its own does not survive the arguments.
    /// The C ABI passes nothing in it.
    virtual size_t addr_reg() const = 0;
    /// Puts the address of the function @p symbol from elsewhere into the general-purpose register @p dst.
    /// The linker only knows it through the global offset table.
    virtual void extern_addr(size_t dst, std::string_view symbol) = 0;
    /// Puts the address of @p label in this file into the general-purpose register @p dst.
    virtual void label_addr(size_t dst, std::string_view label) = 0;
    /// Computes the stack pointer of this function's frame from the address of @p loc in the register @p r.
    virtual void restore_sp(size_t r, FrameLoc loc) = 0;
    /// The code between the function's label and its body; slots() and saved() are final by then.
    virtual void prologue(std::ostream& os) = 0;
    /// Tears down the frame of prologue() and pops @p pop bytes of the `In` slots, or leaves `-pop` bytes of the gap().
    virtual void leave(s64 pop = 0) = 0;
    /// Moves the return address, if it is on the stack, by @p pop bytes to where leave() expects it.
    virtual void move_ret(s64 /*pop*/) {}
    /// Returns after leave() and pops @p pop bytes of the `In` slots.
    virtual void ret(size_t pop) = 0;
    /// Takes back the @p n bytes of the frame that a callee popped.
    virtual void take_back(size_t n) = 0;
    /// Runs right before control passes to code that only knows the ABI: a call, return, or tail jump.
    /// @p passed is the widest value of class `Vec` that it passes in a register.
    virtual void to_abi(u64 /*passed*/) {}
    /// Do widest_vec() bits leave registers in a state that to_abi() must clean up?
    virtual bool dirty() const { return false; }
    /// The argument of `.type`, e.g. `@function`.
    virtual std::string_view function_type() const { return "@function"; }
    /// Prints @p op with @p ops, its outputs first, through the alias that LLVM's printer prefers.
    virtual void print(const Opcode& op, fe::View<Operand> ops) {
        assert(ops.size() == operands(op).size());
        auto fixed = [&](size_t i, std::string_view w) {
            auto n = std::stoull(std::string(w.substr(1)));
            if (w[0] == '=') return std::holds_alternative<size_t>(ops[i]) && std::get<size_t>(ops[i]) == n;
            return std::holds_alternative<Imm>(ops[i]) && std::get<Imm>(ops[i]).val == n;
        };
        auto text = [&](size_t i, std::string_view kind) -> std::string {
            if (auto r = std::get_if<size_t>(&ops[i])) return std::string(reg_name(kind, *r));
            if (auto t = std::get_if<std::string>(&ops[i])) return *t;
            return imm_text(kind, std::get<Imm>(ops[i]).val);
        };
        line("{}", mach::print(op, target_.tables().aliases, fixed, text));
    }
    void print(const Opcode& op, std::initializer_list<Operand> ops) {
        print(op, fe::View<Operand>(ops.begin(), ops.size()));
    }
    /// The text of the immediate @p n as an operand of the kind @p kind.
    virtual std::string imm_text(std::string_view kind, u64 n) const = 0;
    /// The name of the register @p r as an operand of the kind @p kind.
    std::string_view reg_name(std::string_view kind, size_t r) const {
        const auto& t = target_.tables();
        return mach::reg_name(t.reg_names, t.kinds, kind, r);
    }
    /// The literal @p lit as the immediate of the kind @p kind of an opcode for @p w bits.
    virtual Operand imm(const Def* lit, std::string_view /*kind*/, u64 /*w*/) const { return Imm{Lit::as<u64>(lit)}; }
    /// The register that the literal @p lit, the @p i-th literal register operand of an instruction, goes into.
    virtual size_t lit_reg(const Def* lit, size_t /*i*/) { return use_reg(lit); }
    /// The memory operand that holds the literal @p lit, if the backend has one (x86's constant pool).
    virtual std::optional<std::string> lit_mem(const Def* /*lit*/) { return {}; }
    ///@}

    /// Prints the instruction `f x` with the result @p res by the opcode of its form, its operands in order, and a
    /// condition code from its subtag; false if it needs more, such as a sequence or another order.
    bool print_insn(const Def* res, const Def* f, const Def* x) {
        return fun_->world().driver().GET_FUN_PTR("mach", mim_mach_print_insn)(*this, res, f, x);
    }

    template<class... Args>
    void line(std::format_string<Args...> fmt, Args&&... args) {
        std::print(body_, "\t");
        std::println(body_, fmt, std::forward<Args>(args)...);
    }
    void label_here(std::string_view label) { std::println(body_, "{}:", label); }

    /// The @p N opcodes that the backend's `opcodes` name for the instruction @p id in the form @p form at width @p w,
    /// for lanes of format @p f if it has one, each as its twin().
    template<size_t N>
    std::array<const Opcode*, N> opcodes(flags_t id, std::string_view form, u64 w, Format f = {}) const {
        const auto& tables = target_.tables();
        auto res           = std::array<const Opcode*, N>{};
        auto row           = mach::lookup(tables.opcodes, id, form, f);
        auto names         = row ? (*row)[w] : std::string_view();
        auto i             = size_t(0);
        for (auto name : names | std::views::split('+'))
            if (i != N) res[i++] = mach::lookup(tables.catalog, std::string_view(name));
        if (names.empty() || i != N || std::ranges::contains(res, nullptr))
            fun()
                ->blame("{} backend: `{}_isel.facts.opcodes` has no {} opcodes in the form `{}` at {} bits for `{}`",
                        backend(), backend(), N, form, w, fun()->world().annex(id))
                .bail();
        for (auto& op : res)
            op = &twin(*op);
        return res;
    }
    /// The @p N opcodes of @p id in the form @p form on operands of @p type, for its lanes if is_vinsn().
    template<size_t N>
    std::array<const Opcode*, N> opcodes(flags_t id, std::string_view form, const Def* type) const {
        return opcodes<N>(id, form, width(type), is_vinsn(target_.tables().opcodes, id) ? lane_format(type) : Format{});
    }
    const Opcode& opcode(flags_t id, std::string_view form, u64 w) const { return *opcodes<1>(id, form, w)[0]; }
    const Opcode& opcode(flags_t id, std::string_view form, const Def* type) const {
        return *opcodes<1>(id, form, type)[0];
    }
    /// The encoding of @p op that the backend prints, such as x86's VEX twin of an SSE opcode.
    virtual const Opcode& twin(const Opcode& op) const { return op; }

    const Target& target() const { return target_; }
    std::string_view backend() const { return target_.name(); }
    Lam* fun() const { return fun_; }
    std::string label(Lam* lam) const { return std::format("{}{}", Target::local_prefix(), lam->unique_name()); }
    std::string symbol(Lam* lam) { return emit_.symbol(lam); }
    /// The label of the constant of @p words in the pool.
    std::string pool_label(fe::View<u64> words) { return emit_.pool(words); }
    nat_t nat(const Def* def) const {
        if (auto l = Lit::isa(def)) return *l;
        def->blame("{} backend: expected a literal, got `{}`", backend(), def).bail();
    }

    /// The register of the result @p def.
    size_t def_reg(const Def* def) const {
        if (auto r = fe::lookup(regs_, def)) return *r;
        def->blame("{} backend: `{}` has no register", backend(), def).bail();
    }
    /// The register of the operand @p def, a Target::in, possibly under a Target::is_view.
    size_t use_reg(const Def* def) const {
        if (auto in = Target::unview(def); Target::is_in(in)) return Target::in_reg(in);
        if (is_lit(def)) def->blame("{} backend: literal `{}` cannot be an operand here", backend(), def).bail();
        def->blame("{} backend: `{}` is not in a register", backend(), def).bail();
    }
    Src source(const Def* def) const {
        auto cls = target_.cls(Target::strip(def));
        if (is_lit(def)) return Src{.reg = {0, cls}, .imm = def};
        return Src{.reg = {use_reg(def), cls}, .bits = cls == Target::Vec ? vec_width(def->type()) : 0};
    }

    /// Do the flags hold a value that the current instruction or a later one reads?
    bool flags_live() const { return flags_live_; }

    /// @name Frame
    /// The frame holds 8-byte slots upwards from an address aligned to slot_align(): spill slots, num_slots() of them
    /// per value, the areas of `slot` instructions, the environments of the landing blocks, a slot that breaks a cycle
    /// of copies, and the save_slot(). All of it is final before the body is emitted.
    ///@{
    /// The first slot of the spilled value @p def.
    size_t spill_slot(const Def* def) const {
        if (auto i = fe::lookup(slots_, def)) return *i;
        def->blame("{} backend: `{}` has no spill slot", backend(), def).bail();
    }
    size_t num_slots() const { return num_slots_; }
    /// The alignment in bytes of the first slot: 8, 16 for an area or a spilled vector of 16 bytes, or the size of a
    /// wider spilled vector, which then never splits a cache line.
    size_t slot_align() const { return slot_align_; }
    /// The slot that keeps the register of saves().
    size_t save_slot() const { return save_slot_; }
    /// Does a jump copy between slots where no register is free?
    bool borrows() const { return borrows_; }
    /// The registers, types, and stack positions of the parameters that the caller passes on the stack.
    const auto& stack_args() const { return stack_args_; }
    /// Does the function call another, which needs `sp` aligned to 16 bytes there?
    bool calls() const { return calls_; }
    /// The bytes at the bottom of the frame for the arguments that calls pass on the stack and their results there.
    size_t out() const { return out_; }
    /// The bytes between the frame and the return address for the arguments of a tail jump to one of the Funs::pops.
    size_t gap() const { return gap_; }
    /// The incoming stack slots for the results beyond the result registers, which come before the arguments.
    size_t num_res() const { return num_res_; }
    /// The callee-saved registers of class @p cls that hold values.
    fe::View<size_t> saved(Target::Class cls) const { return saved_[cls]; }
    size_t num_saved() const {
        return std::ranges::fold_left(saved_, size_t(0), [](size_t n, const auto& rs) { return n + rs.size(); });
    }
    ///@}

    std::ostringstream& body() { return body_; }

    /// The bits of the widest value in a register of class `Vec`, including what known() callees leave there.
    u64 widest_vec() const { return widest_vec_; }
    /// The bits of the widest value of class `Vec` among the values of @p type.
    u64 widest_vec(const Def* type) const {
        if (target_.is_vec(type)) return vec_width(type);
        auto n  = type->num_projs();
        u64 res = 0;
        if (n != 1)
            for (size_t i = 0; i != n; ++i)
                res = std::max(res, widest_vec(type->proj(n, i)));
        return res;
    }

private:
    friend void mim_mach_emit(Emitter&);
    friend bool mim_mach_print_insn(Emitter&, const Def*, const Def*, const Def*);
    using SlotMoves = fe::Vector<std::pair<size_t, size_t>>;

    void run();
    bool print_by_kinds(const Def* res, const Def* f, const Def* x);
    /// Lays out spill slots and areas by first fit, so that values that do not interfere share slots.
    void lay_out(const Liveness& live);
    /// Orders the parallel copies @p moves between slots, breaking a cycle through temp_.
    SlotMoves sequence(SlotMoves moves);
    void insn(const App*);
    void block(const CFG::Block*);

    /// Sequentializes the register moves @p moves, after which the live-ins and parameters of @p target, if any,
    /// must be intact.
    void parallel(Moves moves, const CFG::Block* target = nullptr);
    /// The clobberable_ registers of class @p cls that hold no live-in or parameter of @p target, if any.
    fe::Bitset free_regs(Target::Class cls, const CFG::Block* target) const;
    /// A free_regs() general-purpose register that holds no source of @p moves or @p stores either.
    std::optional<size_t> free_gpr(const CFG::Block* target, const Moves& moves, const Stores& stores) const;
    /// The register moves, slot moves, and stores that the jump at the end of @p b needs.
    std::tuple<Moves, SlotMoves, Stores> moves(const CFG::Block* b);
    /// Folds each parameter that its block only spills on entry into a store at the jumps to it.
    void fold_spills(const Liveness& live);
    void copy(const CFG::Block* b);
    void jump(const CFG::Block* target);
    /// Moves the values of @p locs that go to registers there; `mach.put`s have stored the others.
    /// The live-ins of the return continuation @p ret, if any, survive the call.
    /// Yields the register of the address @p addr, if any, which leave() must not restore if this is a @p tail jump.
    size_t pass(const Locs& locs, const CFG::Block* ret = nullptr, const Def* addr = nullptr, bool tail = false);
    /// The moves of the values of @p locs that arrive in registers to their own.
    Moves receive(const Locs& locs) const;
    /// The Conv of @p lam if it is a known() function, which is emitted before its callers.
    const Conv* conv(Lam* lam) const {
        if (!lam) return nullptr;
        auto res = fe::lookup(emit_.convs(), lam);
        assert(!res != emit_.known().contains(lam));
        return res;
    }
    /// Runs to_abi() if a callee with the convention @p conv, which takes @p arg, reaches ABI code without one.
    void to_callee(const Conv* conv, const Def* arg) {
        if (!conv)
            to_abi(widest_vec(arg->type()));
        else if (conv->runs_abi)
            to_abi(0);
    }
    void call(const CFG::Block* b);
    void branch(const CFG::Block* b);
    /// The entry of the landing block @p b, which only knows the address of its record and its arguments.
    void land(const CFG::Block* b);
    /// Drops the frame and jumps; a callee that returns goes back to the caller of this function.
    void tail(const CFG::Block* b);
    /// The bytes that @p callee pops if it gets @p num stack slots.
    size_t pops(Lam* callee, size_t num) const {
        return callee && emit_.pops().contains(callee) ? size_t(fe::pad(8 * num, 16)) : 0;
    }
    void epilogue() {
        if (!emit_.known().contains(fun_)) to_abi(widest_vec(fun_->ret_dom()));
        leave();
        ret(own_);
    }

    const Target& target_;
    std::ostream& os_;
    AsmEmit& emit_;
    Lam* fun_;
    const Liveness* live_ = nullptr;
    std::ostringstream body_;
    DefMap<size_t> regs_;
    DefMap<size_t> slots_;
    DefMap<size_t> areas_;  ///< The first slot of each `slot` instruction.
    LamMap<size_t> lands_;  ///< The word of the environments that holds the record of each landing block.
    DefMap<size_t> folded_; ///< The slot of each parameter whose entry spill a jump stores instead.
    DefSet folded_spills_;  ///< The `mach.spill` instructions that folded_ replaces.
    size_t num_slots_  = 0;
    size_t env_        = 0; ///< The first slot of the environments.
    size_t slot_align_ = 8;
    size_t save_slot_  = 0;
    size_t temp_       = 0; ///< The slot that breaks a cycle of copies.
    bool calls_        = false;
    size_t out_        = 0;
    size_t gap_        = 0;
    size_t own_        = 0; ///< The bytes of the `In` slots that this function pops.
    size_t num_res_    = 0;
    size_t out_res_    = 0; ///< The stack slots of the results of the call that ends the current block.
    bool borrows_      = false;
    /// The registers of each class that the function uses, or that it may clobber anyway.
    std::array<fe::Bitset, Target::Num_Classes> clobberable_;
    fe::Vector<std::tuple<Reg, const Def*, size_t>> stack_args_;
    Locs locs_;        ///< The arg_locs() of the function.
    fe::Bitset tails_; ///< The blocks that drop the frame and jump to their callee.
    u64 widest_vec_ = 0;
    std::array<fe::Vector<size_t>, Target::Num_Classes> saved_;
    Layout layout_;
    const CFG::Block* next_ = nullptr;
    bool flags_live_        = false;
};

} // namespace mim::plug::mach
