#include "mim/plug/x86/target.h"

#include <cstring>

#include <algorithm>
#include <array>

#include <fe/sys.h>

#include "mim/plug/x86/insn_table.h"

namespace mim::plug::x86 {

Target::Target(Driver& driver)
    : mach::Target(driver,
                   "x86",
                   Plugin_Id,
                   {insn::archs, insn::catalog, insn::costs, insn::copies, insn::facts, insn::fixed, insn::opcodes,
                    insn::aliases, insn::reg_names, insn::reg_kinds}) {}

u64 Target::find_vec_bits() const {
    auto avx512 = std::array<std::string_view, 3>{"sapphirerapids", "znver4", "znver5"};
    auto isa    = std::ranges::contains(avx512, arch()) ? u64(512) : u64(256);
    auto vec    = driver().arg_nat(name(), "vec");
    if (!vec) return isa;
    if (*vec != 128 && *vec != 256 && *vec != 512)
        fe::throwf("x86: `-X x86:vec={}` is none of 128, 256, and 512", u64(*vec));
    if (*vec > isa) fe::throwf("x86: `-X x86:vec={}` exceeds the {} bits of `{}`", u64(*vec), isa, arch());
    return u64(*vec);
}

bool Target::untied(flags_t base) const {
    if (!vex()) return false;
    // A merge-masked form ties its passthrough whatever the encoding, and `x86.mask` has only the facts' tie.
    auto any = false;
    for (auto& row : std::ranges::equal_range(insn::opcodes, base, {}, &mach::Opcodes::base))
        if (!row.form.ends_with('k'))
            for (auto name : row.names)
                if (!name.empty()) {
                    if (name.contains('+')) return false;
                    auto op = mach::lookup(insn::catalog, name);
                    any     = true;
                    if (op->tied < 0) continue;
                    if (auto twin = vex_twin(insn::catalog, *op); !twin || twin->tied >= 0) return false;
                }
    return any;
}

std::optional<std::string_view> Target::host_arch() const {
    auto id = fe::sys::cpuid(0);
    if (!id) return {};
    auto [max, b, c, d] = *id;
    if (max == 0) return "x86-64-v3";
    char vendor[12];
    std::memcpy(vendor + 0, &b, 4);
    std::memcpy(vendor + 4, &d, 4);
    std::memcpy(vendor + 8, &c, 4);

    auto a      = (*fe::sys::cpuid(1))[0];
    auto family = (a >> 8) & 0xf;
    auto model  = (a >> 4) & 0xf;
    if (family == 0x6 || family == 0xf) model |= ((a >> 16) & 0xf) << 4;
    if (family == 0xf) family += (a >> 20) & 0xff;
    auto in = [&](std::initializer_list<uint32_t> models) { return std::ranges::contains(models, model); };

    // Family and model numbers as LLVM's `getHostCPUName` decodes them.
    if (std::string_view(vendor, 12) == "AuthenticAMD") {
        if (family >= 0x1a) return "znver5";
        if (family == 0x19
            && ((0x10 <= model && model <= 0x1f) || (0x60 <= model && model <= 0x7f)
                || (0xa0 <= model && model <= 0xaf)))
            return "znver4";
    } else if (std::string_view(vendor, 12) == "GenuineIntel" && family == 0x6) {
        if (in({0x4e, 0x5e, 0x8e, 0x9e, 0xa5, 0xa6, 0x55})) return "skylake";
        if (in({0x97, 0x9a, 0xb7, 0xba, 0xbf, 0xaa, 0xac, 0xbd, 0xc5, 0xc6})) return "alderlake";
        if (in({0x8f, 0xcf, 0xad, 0xae})) return "sapphirerapids";
    }
    return "x86-64-v3";
}

bool Target::is_mem_insn(const App* app) const {
    return mach::Target::is_mem_insn(app) || Axm::isa<load>(app) || Axm::isa<store>(app) || is_rm_form(app)
        || Axm::isa<mr>(app) || Axm::isa<rm1>(app) || Axm::isa<fload>(app) || Axm::isa<fstore>(app)
        || Axm::isa<kfload>(app) || Axm::isa<kfloadz>(app) || Axm::isa<kfstore>(app) || Axm::isa<vload>(app)
        || Axm::isa<vstore>(app);
}

mach::Constraint Target::constraint(const App* insn) const {
    auto res = mach::Target::constraint(insn);
    if (Axm::isa<mach::sched>(insn)) return res;
    // `x86.rm f (m, a, addr)` and `x86.rrm f (m, a, b, addr)` overwrite `a` if `f` overwrites its first operand.
    auto mem_form      = is_rm_form(insn) || Axm::isa<rm1>(insn) || Axm::isa<mr>(insn);
    res.clobbers_flags = !keeps_flags(mem_form ? op(insn) : insn->axm()->base());
    res.tied.reset();
    if (is_rm_form(insn) && !untied(op(insn)) && tied(op(insn)) == 0) res.tied = 1;
    // The lanes outside the mask keep the pass-through operand.
    if (Axm::isa<kfload>(insn)) res.tied = 3;
    return res;
}

namespace {

const App* add3_step(const App* insn, const Def* f, flags_t id) {
    auto& w    = insn->world();
    auto m     = insn->callee()->as<App>()->arg();
    auto x     = insn->arg();
    auto size  = *Idx::isa_lit(x->type());
    auto step  = id == Annex::Base<inc> ? w.lit_idx(size, 1) : w.lit_idx(size, size - 1);
    auto annex = w.app(w.annex<add3>(), f->as<App>()->arg());
    return w.call<mach::sched>(annex, m, Defs{x, step})->as<App>();
}

bool is_step(flags_t id) { return id == Annex::Base<inc> || id == Annex::Base<dec>; }

} // namespace

const App* Target::untie(const App* insn, const DefSet& after, const Def* phi) const {
    if (!Axm::isa<mach::sched>(insn)) return nullptr;
    auto f  = sched_insn(insn);
    auto id = std::get<0>(Axm::get(f))->base();
    if (is_step(id)) return after.contains(unview(insn->arg())) ? add3_step(insn, f, id) : nullptr;
    if (!commutes(id) && id != Annex::Base<sub>) return nullptr;
    auto& w     = insn->world();
    auto m      = insn->callee()->as<App>()->arg();
    auto [x, y] = insn->arg()->projs<2>();
    auto a      = unview(x);
    auto b      = unview(y);
    auto live   = after.contains(a);
    // Overwrite `b` instead, which dies here.
    auto onto_b = !mach::is_lit(b) && b != a && !after.contains(b) && (live || (b == phi && a != phi));
    auto as     = [&](const Def* annex) {
        return w.call<mach::sched>(w.app(annex, f->as<App>()->arg()), m, insn->arg())->as<App>();
    };
    if (onto_b && commutes(id)) return w.call<mach::sched>(f, m, Defs{y, x})->as<App>();
    if (onto_b && id == Annex::Base<sub>) return as(w.annex<rsub>());
    if (live && id == Annex::Base<imul> && Lit::isa(b)) return as(w.annex<imul3>());
    if (live && id == Annex::Base<add>) return as(w.annex<add3>());
    return nullptr;
}

const App* Target::keep_flags(const App* insn) const {
    if (!Axm::isa<mach::sched>(insn)) return nullptr;
    auto f  = sched_insn(insn);
    auto id = std::get<0>(Axm::get(f))->base();
    if (is_step(id)) return add3_step(insn, f, id);
    if (id != Annex::Base<add>) return nullptr;
    auto& w = insn->world();
    auto m  = insn->callee()->as<App>()->arg();
    return w.call<mach::sched>(w.app(w.annex<add3>(), f->as<App>()->arg()), m, insn->arg())->as<App>();
}

bool Target::shares_flags(const App* producer,
                          fe::View<const Def*> producer_ops,
                          const App* setter,
                          fe::View<const Def*> setter_ops,
                          fe::View<const Def*> readers) const {
    auto p = std::get<0>(Axm::get(sched_insn(producer)));
    auto s = std::get<0>(Axm::get(sched_insn(setter)));
    if (!p || !s) return false;
    auto x = sched_res(producer);
    // An 8- or 16-bit instruction is emitted at 32 bits, whose flags see the undefined upper bits.
    if (auto w = Idx::size2bitwidth(Idx::isa(x->type())); w != 32 && w != 64) return false;
    if (setter_ops.size() != 2 || setter_ops[0]->type() != x->type()) return false;
    auto a = setter_ops[0], b = setter_ops[1];

    auto pid = p->base();
    if (s->base() == Annex::Base<cmp>)
        return pid == Annex::Base<sub> && producer_ops.size() == 2 && a == producer_ops[0] && b == producer_ops[1];
    if (s->base() != Annex::Base<test> || a != x || b != x) return false;
    if (pid == Annex::Base<and_> || pid == Annex::Base<or_> || pid == Annex::Base<xor_>) return true;
    if (pid != Annex::Base<add> && pid != Annex::Base<sub> && pid != Annex::Base<neg> && !is_step(pid)) return false;
    // OF and CF are the carry and overflow of the arithmetic, not 0 as after `test`.
    return std::ranges::all_of(readers, [](const Def* r) {
        auto axm = std::get<0>(Axm::get(r));
        if (!axm || (axm->base() != Annex::Base<cc> && axm->base() != Annex::Base<cmovcc>)) return false;
        auto is = [axm](cc c) { return axm->sub() == Annex::flags2sub(Annex::flags(c)); };
        return is(cc::e) || is(cc::ne) || is(cc::s) || is(cc::ns) || is(cc::p) || is(cc::np);
    });
}

std::optional<fe::Vector<mach::Target::Piece>> Target::pieces(const Def* type) const {
    auto parts = fe::Vector<mach::Leaf>();
    mach::leaves(type, 0, parts);
    return eightbytes(type, parts, true);
}

bool Target::is_removable(const App* insn) const {
    return mach::Target::is_removable(insn) || Axm::isa<load>(insn) || Axm::isa<fload>(insn) || is_rm_form(insn)
        || Axm::isa<rm1>(insn) || Axm::isa<kfload>(insn) || Axm::isa<kfloadz>(insn) || Axm::isa<vload>(insn);
}

const Def* Target::load_lit(const Def* lit) const {
    auto& w = lit->world();
    return w.app(w.app(w.annex<fmov>(), lit->type()), lit);
}

bool Target::pools(const App* insn) const {
    auto sched = Axm::isa<mach::sched>(insn) != nullptr;
    auto axm   = std::get<0>(Axm::get(sched ? sched_insn(insn) : insn->callee()));
    auto fs    = axm ? facts(axm->base()) : nullptr;
    if (!fs || fs->num_ops < 2) return false;
    auto id = axm->base();
    if (id == Annex::Base<fcmp>) return true;

    const auto& opcodes = tables().opcodes;
    auto rows           = std::ranges::equal_range(opcodes, id, {}, &mach::Opcodes::base);
    auto form           = std::ranges::contains(rows, "rm", &mach::Opcodes::form) ? "rm" : "rmx";
    auto res            = (sched ? insn->proj(2, 1) : insn)->type();
    auto by_op          = fs->sized_by_op || !(mach::has_vec_width(res) || Idx::isa(res));
    auto type           = by_op ? insn->arg()->proj(fs->num_ops, 0)->type() : res;
    if (!mach::has_vec_width(type)) return false;
    auto fmt  = mach::is_vinsn(opcodes, id) ? mach::lane_format(type) : mach::Format{};
    auto w    = mach::vec_width(type);
    auto row  = mach::lookup(opcodes, id, form, fmt);
    auto name = row ? (*row)[fmt == mach::Format{} ? mach::reg_width_bits(w) : w] : std::string_view();
    return !name.empty() && !name.contains('+');
}

} // namespace mim::plug::x86
