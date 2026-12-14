#pragma once

#include <algorithm>
#include <bit>
#include <map>
#include <ostream>
#include <print>
#include <string>
#include <vector>

#include <fe/span.h>

#include <mim/phase.h>
#include <mim/plugin.h>
#include <mim/world.h>

#include "mim/plug/mach/phase.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// The `emit` Phase of a native backend: writes GNU assembler code for each external function and each function it
/// calls. The output goes to `<world>.s` (or `a.s` if the World is unnamed), or to `<file>` of `-X <plugin>:o=<file>`.
class AsmEmit : public FunWalk {
public:
    using FunWalk::FunWalk;

    /// The assembler symbol of @p lam.
    static std::string symbol(Lam* lam) {
        if (lam->is_external() || !lam->is_set()) return std::format("{}{}", Target::global_prefix(), lam->sym());
        return lam->unique_name();
    }

    /// The param_regs() of the known() functions emitted so far.
    LamMap<ParamRegs>& params() { return params_; }

    /// The label of the constant of the 64-bit @p words, lowest first, in the `.rodata` pool, aligned to its size.
    std::string pool(fe::View<u64> words) {
        auto i = pool_.emplace(std::vector<u64>(words.begin(), words.end()), pool_.size()).first->second;
        return std::format("{}pool{}", Target::local_prefix(), i);
    }

protected:
    virtual void emit(std::ostream& os, Lam* fun, bool global) = 0;

private:
    void start() final {
        auto path = std::string(arg_value(args(), "o", "output").value_or(""));
        if (path.empty()) path = (world().name() ? world().name().str() : std::string("a")) + ".s";
        auto out = Out(path);
        os_      = out.os();

        for (auto mut : world().externals().muts())
            if (!mut->isa<Lam>()) mut->blame("{} backend: cannot emit `{}`", target().name(), mut).bail();

        std::println(*os_, "\t.text");
        FunWalk::start();
        for (auto [sym, mut] : world().externals().names())
            if (sym != mut->sym()) {
                auto alias = std::format("{}{}", Target::global_prefix(), sym);
                std::println(*os_, "\t.globl {}\n\t.set {}, {}", alias, alias, symbol(mut->as<Lam>()));
            }
        finish(*os_);
        if (Target::is_elf()) std::println(*os_, "\t.section .note.GNU-stack,\"\",@progbits");
        os_ = nullptr;
    }

    void finish(std::ostream& os) {
        if (pool_.empty()) return;
        auto constants = std::vector<const std::vector<u64>*>(pool_.size());
        for (const auto& [words, i] : pool_)
            constants[i] = &words;
        std::println(os, "\t{}", Target::is_elf() ? ".section .rodata" : ".section __TEXT,__const");
        for (size_t i = 0; i != constants.size(); ++i) {
            std::println(os, "\t.p2align {}", std::countr_zero(8 * constants[i]->size()));
            std::println(os, "{}pool{}:", Target::local_prefix(), i);
            for (auto q : *constants[i])
                std::println(os, "\t.quad 0x{:016x}", q);
        }
    }

    /// Emits the functions callees first, so a caller finds the params() of a known callee.
    void visit(Lam* lam) final { emit(*os_, lam, lam->is_external()); }

    std::ostream* os_ = nullptr;
    LamMap<ParamRegs> params_;
    std::map<std::vector<u64>, size_t> pool_;
};

} // namespace mim::plug::mach
