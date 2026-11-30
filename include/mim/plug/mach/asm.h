#pragma once

#include <algorithm>
#include <ostream>
#include <print>
#include <string>

#include <mim/phase.h>
#include <mim/plugin.h>
#include <mim/world.h>

#include "mim/plug/mach/phase.h"
#include "mim/plug/mach/target.h"

namespace mim::plug::mach {

/// The `emit` Phase of a native backend: writes GNU assembler code for each external function and each function it
/// calls. The output goes to `<world>.s` (or `a.s` if the World is unnamed), or to `<file>` of `-X <plugin>:o=<file>`.
class AsmEmit : public FunPhase {
public:
    using FunPhase::FunPhase;

    /// The assembler symbol of @p lam.
    static std::string symbol(Lam* lam) {
        if (lam->is_external() || !lam->is_set()) return std::format("{}{}", Target::global_prefix(), lam->sym());
        return lam->unique_name();
    }

    /// The param_regs() of the known() functions emitted so far.
    LamMap<ParamRegs>& params() { return params_; }

protected:
    virtual void emit(std::ostream& os, Lam* fun, bool global) = 0;
    /// Writes what all functions together need after them, e.g. a constant pool.
    virtual void finish(std::ostream&) {}

private:
    void start() final {
        auto path = std::string(arg_value(args(), "o", "output").value_or(""));
        if (path.empty()) path = (world().name() ? world().name().str() : std::string("a")) + ".s";
        auto out = Out(path);
        os_      = out.os();

        for (auto mut : world().externals().muts())
            if (!mut->isa<Lam>()) mut->blame("{} backend: cannot emit `{}`", target().name(), mut).bail();

        std::println(*os_, "\t.text");
        FunPhase::start();
        finish(*os_);
        if (Target::is_elf()) std::println(*os_, "\t.section .note.GNU-stack,\"\",@progbits");
        os_ = nullptr;
    }

    /// Emits the functions callees first, so a caller finds the params() of a known callee.
    void visit(Lam* lam) final { emit(*os_, lam, lam->is_external()); }

    std::ostream* os_ = nullptr;
    LamMap<ParamRegs> params_;
};

} // namespace mim::plug::mach
