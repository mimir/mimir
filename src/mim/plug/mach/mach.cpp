#include "mim/plug/mach/mach.h"

#include <mim/phase.h>
#include <mim/plugin.h>

#include "mim/plug/mach/abi.h"
#include "mim/plug/mach/close.h"
#include "mim/plug/mach/emit.h"
#include "mim/plug/mach/heap.h"
#include "mim/plug/mach/isel.h"
#include "mim/plug/mach/legalize.h"
#include "mim/plug/mach/libcall.h"
#include "mim/plug/mach/lift.h"
#include "mim/plug/mach/peephole.h"
#include "mim/plug/mach/regalloc.h"
#include "mim/plug/mach/reify.h"
#include "mim/plug/mach/rescale.h"
#include "mim/plug/mach/schedule.h"
#include "mim/plug/mach/short_circuit.h"

using namespace mim;
using namespace plug::mach;

static void reg_phases(Flags2Phases& phases) {
    hook<legalize, Legalize>(phases);
    hook<libcall, LibCall>(phases);
    hook<abi, Abi>(phases);
    hook<rescale, Rescale>(phases);
    hook<reify, Reify>(phases);
    hook<lift, Lift>(phases);
    hook<heap, Heap>(phases);
    Phase::hook<short_circuit, ShortCircuit>(phases);
    hook<schedule, Schedule>(phases);
    hook<plug::mach::close, Close>(phases);
    hook<spilling, Spilling>(phases);
    hook<constrain, Constrain>(phases);
    hook<regalloc, RegAlloc>(phases);
    hook<peephole, Peephole>(phases);
    hook<live, Live>(phases);
}

// MIM_PLUGIN_SYM stringifies its argument, so the name must stay unqualified.
static const PluginSym known_syms[] = {
    MIM_PLUGIN_SYM(mim_mach_emit),
    MIM_PLUGIN_SYM(mim_mach_isel),
    MIM_PLUGIN_SYM(mim_mach_print_insn),
};

MIM_PLUGIN_ENTRY(mach) {
    plugin.register_normalizers = register_normalizers;
    plugin.register_phases      = reg_phases;
    plugin.syms                 = known_syms;
    plugin.num_syms             = std::size(known_syms);
}
