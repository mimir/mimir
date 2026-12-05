#include "mim/plug/arm/target.h"

#include <cstdlib>

#include <fstream>
#include <string>

#include <mim/plug/mach/facts.h>

#include "mim/plug/arm/insn_table.h"

namespace mim::plug::arm {

Target::Target(Driver& driver)
    : mach::Target(driver, "arm", Plugin_Id, insn::archs, insn::catalog, insn::costs, insn::copies) {}

std::optional<std::string_view> Target::host_arch() const {
#if !defined(__aarch64__) && !defined(_M_ARM64)
    return {};
#elif defined(__APPLE__)
    return "apple-m1";
#else
    // The `MIDR_EL1` fields that Linux reports as "CPU implementer" and "CPU part".
    auto cpuinfo              = std::ifstream("/proc/cpuinfo");
    unsigned long implementer = 0, part = 0;
    for (std::string line; std::getline(cpuinfo, line) && (implementer == 0 || part == 0);) {
        auto field = line.starts_with("CPU implementer") ? &implementer
                   : line.starts_with("CPU part")        ? &part
                                                         : nullptr;
        if (auto colon = line.find(':'); field && colon != std::string::npos)
            *field = std::strtoul(line.c_str() + colon + 1, nullptr, 0);
    }
    if (implementer == 0x61) return "apple-m1";
    if (implementer == 0x41) {
        if (part == 0xd08) return "cortex-a72";
        if (part == 0xd0b || part == 0xd0c || part == 0xd0d || part == 0xd41) return "neoverse-n1";
        if (part == 0xd49) return "neoverse-n2";
        if (part == 0xd4f) return "neoverse-v2";
    }
    return "generic";
#endif
}

mach::Constraint Target::constraint(const App* insn) const {
    auto res           = mach::Target::constraint(insn);
    auto axm           = std::get<0>(Axm::get(Axm::isa<mach::sched>(insn) ? Target::sched_insn(insn) : insn));
    auto f             = axm ? mach::lookup(insn::facts, axm->base()) : nullptr;
    res.clobbers_flags = !f || !f->keeps_flags;
    if (f && f->tied >= 0) res.tied = size_t(f->tied);
    return res;
}

std::optional<fe::Vector<mach::Target::Piece>> Target::pieces(const Def* type) const {
    auto& w    = type->world();
    auto size  = Lit::isa<u64>(core::op(core::trait::size, type));
    auto parts = fe::Vector<mach::Leaf>();
    mach::leaves(type, 0, parts);
    auto res = fe::Vector<Piece>();
    // A homogeneous floating-point aggregate.
    if (parts.size() <= 4 && std::ranges::all_of(parts, [&](mach::Leaf l) {
            return math::isa_f(l.type) && l.type == parts.front().type;
        })) {
        for (auto [o, t] : parts)
            res.emplace_back(Vec, o, t);
        return res;
    }
    if (!size || *size > 16) return {};
    for (u64 off = 0; off < *size; off += 8)
        res.emplace_back(Gpr, off, w.type_i64());
    return res;
}

} // namespace mim::plug::arm
