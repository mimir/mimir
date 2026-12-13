#include "mim/plug/refly/refly.h"

#include <mim/config.h>
#include <mim/phase.h>

using namespace mim;
using namespace mim::plug;

static void reg_phases(Flags2Phases& phases) {
    MIM_REPL(phases, refly::strip_repl, {
        if (auto dbg_perm = Axm::isa(refly::dbg::perm, def)) {
            auto [lvl, x] = dbg_perm->args<2>();
            log().d("dbg perm: {}", x);
            return x;
        }

        if (auto a = Axm::isa<refly::alpha>(def)) return refly::assert_alpha(a.id(), a->arg(), true);

        return {};
    });
}

MIM_PLUGIN_ENTRY(refly) {
    plugin.register_normalizers = refly::register_normalizers;
    plugin.register_phases      = reg_phases;
}
