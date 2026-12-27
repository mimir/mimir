#include <print>
#include <ranges>
#include <utility>

#include <mim/plugin.h>

#include <mim/plug/mach/emit.h>

#include "mim/plug/arm/target.h"

namespace mim::plug::arm {

using namespace std::string_literals;
using mach::FrameLoc;
using mach::Reg;
using mach::Src;
using mach::width;

namespace {

/// The encoding of the zero register in an operand that is no `sp`.
constexpr size_t Zr = 31;

/// `x17` holds a literal operand; `x16` holds a second one, breaks a copy cycle, or carries a spill slot.
constexpr size_t Scratch = encoding(reg::x16), Scratch2 = encoding(reg::x17);

using mach::Imm;
using mach::Operand;

/// The prefix of a whole 64-bit register of class @p cls.
char wide(Target::Class cls) { return cls == Target::Vec ? 'd' : 'x'; }

/// Writes one function in AArch64 syntax.
class Emitter : public mach::Emitter {
public:
    using mach::Emitter::Emitter;

private:
    /// The frame address @p off bytes above `sp`.
    static std::string at(size_t off) { return std::format("[sp, #{}]", off); }
    std::string slot(size_t i) const { return at(slot_off(i)); }
    /// The slots lie above the saved registers, from a multiple of slot_align() above `sp`.
    size_t slot_off(size_t i) const { return save_off(0) + size_t(fe::pad(8 * num_saved(), slot_align())) + 8 * i; }
    /// The saved registers lie above the out() bytes for the arguments of calls.
    size_t save_off(size_t i) const { return out() + 8 * i; }
    size_t frame_size() const { return size_t(fe::pad(slot_off(num_slots()), 16)); }
    /// The saved registers in frame order.
    fe::Vector<Reg> saved_regs() const;
    /// Stores or loads the saved registers, two of one class at a time.
    void move_saved(std::ostream&, std::string_view pair, std::string_view single) const;
    /// The `mach.Pred` @p type gathered into or spread from a general-purpose register @p r by pbits/pfrombits.
    void pbits(size_t dst, size_t p, const Def* type);
    void pfrombits(size_t dst, size_t x, const Def* type);
    std::string imm_text(std::string_view kind, u64 n) const final;
    /// Appends the operands of the address @p a of an access of @p bytes bytes to @p ops and yields the suffix of its
    /// form: `""` for `[base, #off]` as `ldr`/`str`, `u` for it as `ldur`/`stur`, and `x` for `[base, i, lsl #s]`.
    std::string_view address(const Def* a, u64 bytes, fe::Vector<Operand>& ops);
    /// Prints the load or store @p id of a value of @p type in the form @p form from @p first and the operands of
    /// @p addr.
    void mem(flags_t id, std::string_view form, const Def* type, Operand first, const Def* addr);
    /// The `ldr` or `str` @p op of the `q` register @p r at @p off bytes above `sp`, which `ldr` only takes in steps of
    /// 16.
    void qmem(std::string_view op, size_t r, size_t off);

    /// The register of the operand @p def; a literal goes into @p scratch.
    size_t operand(const Def* def, size_t scratch);
    /// The register of the operand @p b after @p a, whose literal took `x17`.
    size_t second(const Def* a, const Def* b) { return operand(b, Lit::isa(a) ? Scratch : Scratch2); }
    size_t lit_reg(const Def* lit, size_t i) final { return operand(lit, i == 0 ? Scratch2 : Scratch); }
    void insn(const Def* res, const Def* f, const Def* x);
    void fmov_imm(size_t dst, const Def* lit);
    /// Puts the vector literal @p lit into `v`@p dst: zero and all ones by `movi`, else from the pool via `x17`.
    void vconst(size_t dst, const Def* lit);
    /// Loads the constant of @p words from the pool into `q`@p dst via `x17`.
    void ldr_pool(size_t dst, fe::View<u64> words);

    void step(const App*) final;
    void mov_imm(Reg dst, const Def* lit) final;
    /// Puts @p val into the general-purpose register @p dst.
    void mov_int(size_t dst, u64 val);
    void copy_slots(fe::View<std::pair<size_t, size_t>> copies, std::optional<size_t>) final {
        for (auto [to, from] : copies) {
            line("ldr x{}, {}", Scratch, slot(from));
            line("str x{}, {}", Scratch, slot(to));
        }
    }
    void jmp(std::string_view label) final { line("b {}", label); }
    void branch_cc(size_t cc, std::string_view label) final { line("b.{} {}", cc_subs[cc], label); }
    void branch_if(size_t r, std::string_view label, bool unless) final {
        line("{} w{}, {}", unless ? "cbz" : "cbnz", r, label);
    }
    void call_insn(std::string_view sym) final { line("bl {}", sym); }
    void jmp_addr(size_t r) final { line("br x{}", r); }
    void call_addr(size_t r) final { line("blr x{}", r); }
    size_t addr_reg() const final { return encoding(reg::x9); }
    /// The linker only knows the address of a function from elsewhere through the global offset table.
    void code_addr(size_t dst, Lam* lam) final {
        auto s = symbol(lam);
        if (lam->is_set()) return label_addr(dst, s);
        if (Target::is_elf()) {
            line("adrp x{}, :got:{}", dst, s);
            return line("ldr x{}, [x{}, :got_lo12:{}]", dst, dst, s);
        }
        line("adrp x{}, {}@GOTPAGE", dst, s);
        line("ldr x{}, [x{}, {}@GOTPAGEOFF]", dst, dst, s);
    }
    void label_addr(size_t dst, std::string_view label) final {
        if (Target::is_elf()) {
            line("adrp x{}, {}", dst, label);
            return line("add x{}, x{}, :lo12:{}", dst, dst, label);
        }
        line("adrp x{}, {}@PAGE", dst, label);
        line("add x{}, x{}, {}@PAGEOFF", dst, dst, label);
    }
    void restore_sp(size_t r, FrameLoc loc) final {
        if (auto o = off(loc); o < 4096) {
            line("sub sp, x{}, #{}", r, o);
        } else {
            mov_int(Scratch, o);
            line("sub sp, x{}, x{}", r, Scratch);
        }
        if (calls()) line("add x29, sp, #{}", frame_size());
    }
    /// The offset of @p loc above `sp`; above the frame and the frame record are the `In` slots (AAPCS64, not
    /// Apple's).
    size_t off(FrameLoc loc) const {
        switch (loc.area) {
            case FrameLoc::Slot: return slot_off(loc.i);
            case FrameLoc::Out: return 8 * loc.i;
            case FrameLoc::In: return frame_size() + (calls() ? 16 : 0) + gap() + 8 * loc.i;
        }
        std::unreachable();
    }
    void store_slot(Src src, const Def* type, FrameLoc loc) final {
        auto o = off(loc);
        if (src.imm && mach::num_lanes(type) > 1) {
            for (auto word : mach::lit_words(src.imm)) {
                mov_int(Scratch2, word);
                line("str x{}, {}", Scratch2, at(o));
                o += 8;
            }
        } else if (src.imm) {
            line("str x{}, {}", operand(src.imm, Scratch2), at(o));
        } else if (width(type) > 64) {
            qmem("str", src.reg.num, o);
        } else {
            line("str {}{}, {}", wide(src.reg.cls), src.reg.num, at(o));
        }
    }
    void load_slot(Reg dst, const Def* type, FrameLoc loc) final {
        if (width(type) > 64) return qmem("ldr", dst.num, off(loc));
        line("ldr {}{}, {}", wide(dst.cls), dst.num, at(off(loc)));
    }
    void copy_word(FrameLoc to, FrameLoc from) final {
        line("ldr x{}, {}", Scratch, at(off(from)));
        line("str x{}, {}", Scratch, at(off(to)));
    }
    void slot_addr(size_t dst, FrameLoc loc) final {
        auto o = off(loc);
        if (o < 4096) return line("add x{}, sp, #{}", dst, o);
        mov_int(dst, o);
        line("add x{}, sp, x{}", dst, dst);
    }
    void prologue(std::ostream& os) final;
    void leave(s64) final;
    void ret(size_t pop) final {
        if (pop != 0) line("add sp, sp, #{}", pop);
        line("ret");
    }
    void take_back(size_t n) final { line("sub sp, sp, #{}", n); }
    std::string_view function_type() const final { return "%function"; }
};

std::string Emitter::imm_text(std::string_view kind, u64 n) const {
    if (kind == "ccode") return std::string(cc_subs[n]);
    if (kind == "inv_ccode") return std::string(cc_subs[n ^ 1]);
    if (kind.starts_with("ro_Xextend")) return std::format("lsl #{}", n);
    if (kind.starts_with("VectorIndex")) return std::format("[{}]", n);
    if (kind == "simm9") return std::format("#{}", std::bit_cast<s64>(n));
    return std::format("#{}", n);
}

size_t Emitter::operand(const Def* def, size_t scratch) {
    if (!Lit::isa(def)) return use_reg(def);
    mov_imm(Reg{scratch}, def);
    return scratch;
}

void Emitter::mov_imm(Reg dst, const Def* lit) {
    if (dst.cls == Target::Vec && mach::num_lanes(lit->type()) > 1) return vconst(dst.num, lit);
    if (dst.cls == Target::Vec) return fmov_imm(dst.num, lit);
    mov_int(dst.num, Lit::as<u64>(lit));
}

// A `movz` or, if more of its 16-bit chunks are all ones than zero, a `movn`, then a `movk` for each other chunk.
void Emitter::mov_int(size_t dst, u64 val) {
    // Writing a `w` register clears the upper half.
    auto w     = val >> 32 == 0 ? u64(32) : u64(64);
    auto chunk = [&](u64 i) { return val >> (16 * i) & 0xffff; };
    auto shift = [](u64 i) { return i == 0 ? ""s : std::format(", lsl #{}", 16 * i); };
    auto n     = w / 16;
    auto zeros = size_t(0), ones = size_t(0);
    for (u64 i = 0; i != n; ++i)
        zeros += chunk(i) == 0, ones += chunk(i) == 0xffff;
    auto inv   = ones > zeros;
    auto skip  = inv ? u64(0xffff) : u64(0);
    auto first = u64(0);
    while (first + 1 != n && chunk(first) == skip)
        ++first;
    auto c    = chunk(first);
    auto more = std::ranges::count_if(std::views::iota(first + 1, n), [&](u64 i) { return chunk(i) != skip; });
    if (more != 0 && fits_mask(val, w)) return print(opcode(Annex::Base<mov>, "rl", w), {dst, Zr, Imm{val}});
    print(opcode(Annex::Base<mov>, inv ? "rn" : "ri", w), {dst, Imm{inv ? ~c & 0xffff : c}, shift(first)});
    for (auto i = first + 1; i != n; ++i)
        if (chunk(i) != skip) print(*opcodes<2>(Annex::Base<mov>, "rk", w)[1], {dst, dst, Imm{chunk(i)}, shift(i)});
}

void Emitter::insn(const Def* res, const Def* f, const Def* x) {
    auto [axm, curry, _] = Axm::get(f);
    auto id              = axm->base();
    auto imm             = [](u64 n) { return Imm{n}; };

    // A shift by a literal is a bitfield move of the register's 32 or 64 bits.
    auto shift = [&]() {
        auto [a, b] = x->projs<2>();
        auto w      = width(res->type());
        auto l      = Lit::isa<u64>(b);
        if (!l || *l >= w) {
            auto ra = operand(a, Scratch2);
            return print(opcode(id, "rr", w), {def_reg(res), ra, second(a, b)});
        }
        auto n   = *l;
        auto rw  = w <= 32 ? u64(32) : u64(64);
        auto& op = opcode(id, "ri", w);
        if (id == Annex::Base<shl>) return print(op, {def_reg(res), use_reg(a), imm((rw - n) % rw), imm(rw - 1 - n)});
        print(op, {def_reg(res), use_reg(a), imm(n), imm(rw - 1)});
    };
    constexpr u64 Imm12 = 4096;

    if (id == Annex::Base<mvn>) {
        print(opcode(id, "rr", width(res->type())), {def_reg(res), Zr, use_reg(x)});
    } else if (id == Annex::Base<mul> || id == Annex::Base<umull> || id == Annex::Base<smull>) {
        auto [a, b] = x->projs<2>();
        auto ra     = operand(a, Scratch2);
        print(opcode(id, "rr", width(res->type())), {def_reg(res), ra, second(a, b), Zr});
    } else if (id == Annex::Base<shl> || id == Annex::Base<shr> || id == Annex::Base<sar>) {
        shift();
    } else if (id == Annex::Base<sext>) {
        auto ws = Idx::expect_bitwidth(x->type(), "an integer");
        auto wd = width(res->type());
        if (ws == 64) return move(Reg{def_reg(res)}, Reg{use_reg(x)}, 0);
        print(opcode(id, std::format("bf{}", mach::reg_width_bits(wd)), ws),
              {def_reg(res), use_reg(x), imm(0), imm(ws - 1)});
    } else if (id == Annex::Base<zero>) {
        auto w  = Idx::expect_bitwidth(x->type(), "an integer");
        auto rd = def_reg(res);
        auto rs = use_reg(x);
        if (w < 32) return print(opcode(id, "bf", w), {rd, rs, imm(0), imm(w - 1)});
        if (w == 32) return print(opcode(id, "bf", w), {rd, Zr, rs});
        move(Reg{rd}, Reg{rs}, 0);
    } else if (id == Annex::Base<trunc>) {
        move(Reg{def_reg(res)}, Reg{use_reg(x)}, 0);
    } else if (id == Annex::Base<mov>) {
        mov_imm(Reg{def_reg(res)}, x);
    } else if (id == Annex::Base<tst>) {
        auto [a, b] = x->projs<2>();
        auto w      = width(a->type());
        auto ra     = operand(a, Scratch2);
        if (auto l = Lit::isa<u64>(b); l && fits_mask(b)) return print(opcode(id, "ri", w), {Zr, ra, imm(*l)});
        print(opcode(id, "rr", w), {Zr, ra, second(a, b)});
    } else if (id == Annex::Base<cmp>) {
        auto [a, b] = x->projs<2>();
        auto w      = width(a->type());
        auto ra     = operand(a, Scratch2);
        if (auto l = Lit::isa<u64>(b); l && *l < Imm12) return print(opcode(id, "ri", w), {Zr, ra, imm(*l)});
        print(opcode(id, "rr", w), {Zr, ra, second(a, b)});
    } else if (id == Annex::Base<cc>) {
        // `cset` is `csinc` of the zero register under the negated condition.
        print(opcode(id, "rr", 8), {def_reg(res), Zr, Zr, Imm{u64(axm->sub() ^ 1)}});
    } else if (id == Annex::Base<cneg>) {
        // `cneg` is `csneg` of the operand twice under the negated condition.
        auto rx = operand(x->proj(2, 1), Scratch2);
        print(opcode(id, "rr", width(res->type())), {def_reg(res), rx, rx, Imm{u64(axm->sub() ^ 1)}});
    } else if (id == Annex::Base<vicmp>) {
        auto [a, b] = x->projs<2>();
        print(opcode(id, vicmp_form(axm->sub()), a->type()), {def_reg(res), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<vfcmp>) {
        auto [a, b] = x->projs<2>();
        print(opcode(id, vfcmp_form(axm->sub()), a->type()), {def_reg(res), use_reg(a), use_reg(b)});
    } else if (id == Annex::Base<arm::pbits>) {
        pbits(def_reg(res), use_reg(x), x->type());
    } else if (id == Annex::Base<arm::pfrombits>) {
        pfrombits(def_reg(res), use_reg(x), res->type());
    } else if (id == Annex::Base<psxtl>) {
        print(opcode(id, Lit::as(f->as<App>()->arg()) ? "rh" : "rl", res->type()), {def_reg(res), use_reg(x), imm(0)});
    } else if (id == Annex::Base<fmov>) {
        mov_imm(Reg{def_reg(res), Target::Vec}, x);
    } else if (!print_insn(res, f, x)) {
        f->blame("{} backend: cannot emit `{}`", backend(), axm).bail();
    }
}

// Shifts each lane's top bit down and accumulates neighbors into ever wider lanes of `v31`, down to the low bits.
void Emitter::pbits(size_t dst, size_t p, const Def* type) {
    auto v = scratch(Target::Vec)->num;
    // The lane bits sum pairwise into a byte per half, or into one halfword.
    if (auto w = mach::isa_pred(type)->first; w == 8 || w == 16) {
        ldr_pool(v, mach::lane_bit_words(w, 128 / w));
        line("and v{}.16b, v{}.16b, v{}.16b", v, v, p);
        if (w == 16)
            line("addv h{}, v{}.8h", v, v);
        else
            for (int i = 0; i != 3; ++i)
                line("addp v{}.16b, v{}.16b, v{}.16b", v, v, v);
        return line("umov w{}, v{}.h[0]", dst, v);
    }
    if (mach::isa_pred(type)->first == 32) {
        auto [ushr, usra, xtn, usrad, fmov] = opcodes<5>(Annex::Base<arm::pbits>, "rr32", type);
        print(*ushr, {v, p, Imm{31}});
        print(*usra, {v, v, v, Imm{31}});
        print(*xtn, {v, v});
        print(*usrad, {v, v, v, Imm{30}});
        return print(*fmov, {dst, v});
    }
    auto [ushr, xtn, usrad, fmov] = opcodes<4>(Annex::Base<arm::pbits>, "rr32", type);
    print(*ushr, {v, p, Imm{63}});
    print(*xtn, {v, v});
    print(*usrad, {v, v, v, Imm{31}});
    print(*fmov, {dst, v});
}

// The lane bits `1 << i` go through `x17` into `v31`, against which `cmtst` tests the broadcast bits.
void Emitter::pfrombits(size_t dst, size_t x, const Def* type) {
    auto v = scratch(Target::Vec)->num;
    if (auto w = mach::isa_pred(type)->first; w == 8 || w == 16) {
        if (w == 16) {
            line("dup v{}.8h, w{}", dst, x);
        } else {
            line("dup v{}.8b, w{}", dst, x);
            line("lsr w{}, w{}, #8", Scratch2, x);
            line("dup v{}.8b, w{}", v, Scratch2);
            line("mov v{}.d[1], v{}.d[0]", dst, v);
        }
        ldr_pool(v, mach::lane_bit_words(w, 128 / w));
        auto a = w == 8 ? "16b" : "8h";
        return line("cmtst v{}.{}, v{}.{}, v{}.{}", dst, a, dst, a, v, a);
    }
    auto w32      = mach::isa_pred(type)->first == 32;
    auto [lo, hi] = w32 ? std::pair<u64, u64>{0x2'0000'0001, 0x8'0000'0004} : std::pair<u64, u64>{1, 2};
    // The `mov`s are mov_int's; the others are `fmov`, `ins`, `dup`, and `cmtst`.
    auto spread = [&](const auto& ops) {
        auto n = ops.size();
        mov_int(Scratch2, lo);
        print(*ops[w32 ? 2 : 1], {v, Scratch2});
        mov_int(Scratch2, hi);
        print(*ops[n - 3], {v, v, Imm{1}, Scratch2});
        print(*ops[n - 2], {dst, x});
        print(*ops[n - 1], {dst, dst, v});
    };
    if (w32) return spread(opcodes<8>(Annex::Base<arm::pfrombits>, "rr32", type));
    spread(opcodes<6>(Annex::Base<arm::pfrombits>, "rr32", type));
}

void Emitter::fmov_imm(size_t dst, const Def* lit) {
    auto w    = width(lit->type());
    auto bits = Lit::as<u64>(lit);
    if (w != 32 && w != 64) lit->blame("{} backend: `math.F` of {} bits is not supported", backend(), w).bail();
    if (bits == 0) return print(opcode(Annex::Base<fmov>, "rz", w), {dst, Zr});
    if (is_fimm8(bits, w)) {
        auto imm = std::format("{}", w == 64 ? std::bit_cast<f64>(bits) : f64(std::bit_cast<f32>(u32(bits))));
        if (imm.find('.') == std::string::npos) imm += ".0";
        return print(opcode(Annex::Base<fmov>, "ri", w), {dst, "#" + imm});
    }
    mov_int(Scratch2, bits);
    print(opcode(Annex::Base<fmov>, "rz", w), {dst, Scratch2});
}

void Emitter::vconst(size_t dst, const Def* lit) {
    auto words = mach::lit_words(lit);
    if (std::ranges::all_of(words, [](u64 q) { return q == 0; })) return line("movi v{}.2d, #0", dst);
    if (std::ranges::all_of(words, [](u64 q) { return q == ~u64(0); }))
        return line("movi v{}.2d, #0xffffffffffffffff", dst);
    ldr_pool(dst, words);
}

void Emitter::ldr_pool(size_t dst, fe::View<u64> words) {
    auto l = pool_label(words);
    if (Target::is_elf()) {
        line("adrp x{}, {}", Scratch2, l);
        return line("ldr q{}, [x{}, :lo12:{}]", dst, Scratch2, l);
    }
    line("adrp x{}, {}@PAGE", Scratch2, l);
    line("ldr q{}, [x{}, {}@PAGEOFF]", dst, Scratch2, l);
}

void Emitter::step(const App* app) {
    if (Axm::isa<mach::sched>(app)) return insn(Target::sched_res(app), Target::sched_insn(app), app->arg());

    if (Axm::isa<load>(app) || Axm::isa<fload>(app) || Axm::isa<vload>(app)) {
        auto [_, p] = app->args<2>();
        auto res    = app->proj(2, 1);
        auto id     = app->axm()->base();
        return mem(id, "rm", res->type(), def_reg(res), p);
    }

    if (Axm::isa<store>(app) || Axm::isa<fstore>(app) || Axm::isa<vstore>(app)) {
        auto [_, p, v] = app->args<3>();
        auto id        = app->axm()->base();
        return mem(id, "mr", v->type(), operand(v, Scratch2), p);
    }

    app->blame("{} backend: cannot emit `{}`", backend(), app).bail();
}

std::string_view Emitter::address(const Def* a, u64 bytes, fe::Vector<Operand>& ops) {
    auto ix           = Axm::isa<mach::index>(a);
    auto [disp, base] = Axm::as<mach::addr>(ix ? ix->decurry()->arg() : a)->args<2>();
    auto d            = std::bit_cast<s64>(Lit::as<u64>(disp));
    ops.emplace_back(use_reg(base));
    if (ix) {
        auto [i, scale] = ix->args<2>();
        auto s          = Lit::as<u64>(scale);
        if (d != 0 || (s != 0 && u64(1) << s != bytes))
            a->blame("{} backend: AArch64 has no address `{}` for {} bytes", backend(), a, bytes).bail();
        ops.emplace_back(use_reg(i));
        ops.emplace_back(Imm{s});
        return "x";
    }
    ops.emplace_back(Imm{u64(d)});
    if (d >= 0 && d % s64(bytes) == 0 && d / s64(bytes) < 4096) return "";
    if (!fits_disp(bytes, d)) a->blame("{} backend: offset {} does not fit a load or store", backend(), d).bail();
    return "u";
}

void Emitter::mem(flags_t id, std::string_view form, const Def* type, Operand first, const Def* addr) {
    auto ops    = fe::Vector<Operand>{first};
    auto suffix = address(addr, std::max<u64>(width(type) / 8, 1), ops);
    print(opcode(id, std::format("{}{}", form, suffix), type), ops);
}

void Emitter::qmem(std::string_view op, size_t r, size_t off) {
    if (off % 16 == 0 && off / 16 < 4096) return line("{} q{}, [sp, #{}]", op, r, off);
    if (off < 256) return line("{}ur q{}, [sp, #{}]", op.substr(0, 2), r, off);
    line("add x{}, sp, #{}", Scratch2, off);
    line("{} q{}, [x{}]", op, r, Scratch2);
}

fe::Vector<Reg> Emitter::saved_regs() const {
    auto regs = fe::Vector<Reg>();
    for (auto cls : {Target::Gpr, Target::Vec})
        for (auto r : saved(cls))
            regs.emplace_back(r, cls);
    return regs;
}

void Emitter::move_saved(std::ostream& os, std::string_view pair, std::string_view single) const {
    auto regs = saved_regs();
    for (size_t i = 0; i != regs.size(); ++i) {
        auto [num, cls] = regs[i];
        if (i + 1 != regs.size() && regs[i + 1].cls == cls) {
            std::println(os, "\t{} {}{}, {}{}, {}", pair, wide(cls), num, wide(cls), regs[i + 1].num, at(save_off(i)));
            ++i;
        } else {
            std::println(os, "\t{} {}{}, {}", single, wide(cls), num, at(save_off(i)));
        }
    }
}

// A leaf keeps its return address in `x30` and needs no frame record.
void Emitter::prologue(std::ostream& os) {
    auto frame = frame_size() + (calls() ? 0 : gap());
    if (calls() && gap() != 0) std::println(os, "\tsub sp, sp, #{}", gap());
    if (calls()) {
        std::println(os, "\tstp x29, x30, [sp, #-16]!");
        std::println(os, "\tmov x29, sp");
    }
    if (frame != 0) std::println(os, "\tsub sp, sp, #{}", frame);
    move_saved(os, "stp", "str");
}

void Emitter::leave(s64 pop) {
    move_saved(body(), "ldp", "ldr");
    pop += s64(gap());
    if (auto n = s64(frame_size()) + (calls() ? 0 : std::exchange(pop, 0)); n != 0) line("add sp, sp, #{}", n);
    if (calls()) line("ldp x29, x30, [sp], #16");
    if (pop != 0) line("add sp, sp, #{}", pop);
}

} // namespace

void reg_emit(Flags2Phases& phases) { mach::hook<emit, mach::EmitBy<Emitter>>(phases); }

} // namespace mim::plug::arm
