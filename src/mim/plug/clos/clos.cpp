#include "mim/plug/clos/clos.h"

#include <mim/phase.h>
#include <mim/plugin.h>

#include "mim/plug/clos/phase/absclos_elim.h"
#include "mim/plug/clos/phase/absclos_to_sjlj.h"
#include "mim/plug/clos/phase/hoist_up.h"
#include "mim/plug/clos/phase/lowering.h"

using namespace mim;
using namespace mim::plug;

static void reg_phases(Flags2Phases& phases) {
    Phase::hook<clos::hoist_up, clos::HoistUp>(phases);
    Phase::hook<clos::absclos_to_sjlj, clos::AbsClosSjLj>(phases);
    Phase::hook<clos::absclos_elim, clos::AbsClosElim>(phases);
    Phase::hook<clos::lowering, clos::Lowering>(phases);
}

MIM_PLUGIN_ENTRY(clos) {
    plugin.register_phases      = reg_phases;
    plugin.register_normalizers = clos::register_normalizers;
}
