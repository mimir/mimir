#include "mim/plug/arm/arm.h"

#include <mim/plugin.h>

#include <mim/plug/mach/isel.h>

#include "mim/plug/arm/isel_rules.h"
#include "mim/plug/arm/target.h"

using namespace mim;

static void reg_phases(Flags2Phases& phases) {
    plug::mach::hook_isel<plug::arm::isel>(phases, plug::arm::rules::table);
    plug::arm::reg_emit(phases);
}

// clang-format off
static constexpr PluginArg known_args[] = {
    {"o=<file>, output=<file>", "Writes the assembly to `<file>` instead of the default `<world>.s`/`a.s`; `<file>` may be `-` for stdout."},
    {"live=<file>", "Writes the output of `mach.live` to `<file>` instead of stdout."},
    {"k=<n>", "Lets `mach.spilling` keep at most `<n>` values of each register class in registers instead of as many as the class has allocatable ones, e.g. 26 general-purpose ones."},
    {"arch=<uarch>", "Lets isel minimize the costs of `<uarch>`: `generic` (default), `cortex-a72`, `neoverse-n1`, `neoverse-n2`, `neoverse-v2`, `apple-m1`, or `native` for the closest to the host."},
    {"isel-in-dot=<file>", "Writes the program that `arm.isel` gets in Graphviz DOT format to `<file>`, with the names that `isel-dot` uses; `<file>` may be `-` for stdout."},
    {"isel-dot=<file>", "Writes the instruction-selection PBQP graph of `arm.isel` in Graphviz DOT format to `<file>`, with the instructions and operands of each match and the chosen cover highlighted; `<file>` may be `-` for stdout."},
    {"color-in-dot=<file>", "Writes each function right before its registers are assigned in Graphviz DOT format to `<file>`: its blocks with their instructions in execution order, with the names that `color-dot` uses; `<file>` may be `-` for stdout."},
    {"color-dot=<file>", "Writes the register-assignment PBQP graph of each function and register class in Graphviz DOT format to `<file>`, with the registers of each value by their cost and the chosen one as its color; `<file>` may be `-` for stdout."},
};
// clang-format on

MIM_PLUGIN_ENTRY(arm) {
    plugin.register_normalizers = plug::arm::register_normalizers;
    plugin.register_phases      = reg_phases;
    plugin.args                 = known_args;
    plugin.num_args             = std::size(known_args);
    plugin.target               = [](Driver& driver) -> mim::Target* { return new plug::arm::Target(driver); };
}
