#include "mim/plug/x86/target.h"

#include <cstring>

#include <algorithm>
#include <array>

#include <fe/sys.h>

#include "mim/plug/x86/insn_table.h"

namespace mim::plug::x86 {

Target::Target(Driver& driver)
    : mach::Target(driver, "x86", Plugin_Id, insn::tables) {}

u64 Target::find_vec_bits() const {
    auto isa = mach::Target::vec_bits();
    auto vec = driver().arg_nat(name(), "vec");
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

std::optional<fe::Vector<mach::Target::Piece>> Target::pieces(const Def* type) const {
    auto parts = fe::Vector<mach::Leaf>();
    mach::leaves(type, 0, parts);
    return eightbytes(type, parts, true);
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
