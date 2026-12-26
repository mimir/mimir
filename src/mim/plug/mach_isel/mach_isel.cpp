#include "mim/plug/mach_isel/mach_isel.h"

#include <mim/plugin.h>

#include "mim/plug/mach_isel/gen.h"

using namespace mim;
using namespace plug::mach_isel;

// MIM_PLUGIN_SYM stringifies its argument, so the name must stay unqualified.
static const PluginSym known_syms[] = {
    MIM_PLUGIN_SYM(mim_mach_isel_gen),
};

MIM_PLUGIN_ENTRY(mach_isel) {
    plugin.syms     = known_syms;
    plugin.num_syms = std::size(known_syms);
}
