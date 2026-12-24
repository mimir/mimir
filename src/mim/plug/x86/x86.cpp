#include "mim/plug/x86/x86.h"

#include <mim/plugin.h>

#include <mim/plug/mach/isel.h>

#include "mim/plug/x86/emit.h"
#include "mim/plug/x86/isel_rules.h"
#include "mim/plug/x86/target.h"

using namespace mim;

static void reg_phases(Flags2Phases& phases) {
    plug::mach::hook_isel<plug::x86::isel>(phases, plug::x86::rules::table);
    plug::mach::hook<plug::x86::emit, plug::x86::Emit>(phases);
}

// clang-format off
static constexpr PluginArg known_args[] = {
    {"o=<file>, output=<file>", "Writes the assembly to `<file>` instead of the default `<world>.s`/`a.s`; `<file>` may be `-` for stdout."},
    {"live=<file>", "Writes the output of `mach.live` to `<file>` instead of stdout."},
    {"k=<n>", "Lets `mach.spilling` keep at most `<n>` general-purpose values in registers instead of 14."},
    {"vec=<bits>", "Lets `mach.legalize` keep vectors of at most `<bits>` (128, 256, or 512) instead of the widest that `arch` has: 512 on `sapphirerapids`, `znver4`, and `znver5`, else 256."},
    {"arch=<uarch>", "Lets isel minimize the costs of `<uarch>` and legalize split vectors at its width: `x86-64-v3` (default), `skylake`, `alderlake`, `sapphirerapids`, `znver4`, `znver5`, or `native` for the closest to the host."},
    {"isel-dot=<file>", "Writes the instruction-selection PBQP graph of `x86.isel` in Graphviz DOT format to `<file>`, with the instructions and operands of each match and the chosen cover highlighted; `<file>` may be `-` for stdout."},
    {"color-dot=<file>", "Writes the register-assignment PBQP graph of each function and register class in Graphviz DOT format to `<file>`, with the registers of each value by their cost and the chosen one as its color; `<file>` may be `-` for stdout."},
    {"dot-dark", "Like `--dot-dark`, but for `isel-dot` and `color-dot`."},
};
// clang-format on

MIM_PLUGIN_ENTRY(x86) {
    plugin.register_normalizers = plug::x86::register_normalizers;
    plugin.register_phases      = reg_phases;
    plugin.args                 = known_args;
    plugin.num_args             = std::size(known_args);
    plugin.target               = [](Driver& driver) -> mim::Target* { return new plug::x86::Target(driver); };
}
