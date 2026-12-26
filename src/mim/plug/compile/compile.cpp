#include "mim/plug/compile/compile.h"

#include <memory>

#include <mim/config.h>
#include <mim/driver.h>
#include <mim/phase.h>

#include <mim/phase/adce.h>
#include <mim/phase/beta_red.h>
#include <mim/phase/dispatch_normalize.h>
#include <mim/phase/eta_conv.h>
#include <mim/phase/lam_spec.h>
#include <mim/phase/nom_erasure.h>
#include <mim/phase/ret_wrap.h>
#include <mim/phase/sccp.h>
#include <mim/phase/single_erasure.h>
#include <mim/phase/static_arg_opt.h>

#include "mim/plug/compile/autogen.h"

using namespace mim;
using namespace mim::plug;

/// Creates the Phase of the annex that `compile.named` spells as a string, e.g. `"clos.hoist_up"`.
/// It elides the stage, if the plugin part of the name is not loaded or the annex is missing.
static std::unique_ptr<Phase> named(World& world, const App* app) {
    if (!app) return {};

    auto& driver = world.driver();
    auto str     = tuple2str(app->arg());
    auto dot     = str.find('.');
    if (dot == std::string::npos || !driver.is_loaded(std::string_view(str).substr(0, dot))) return {};

    auto def = world.annex(driver.sym(str));
    return def ? Phase::create(def) : nullptr;
}

static void reg_phases(Flags2Phases& phases) {
    // clang-format off
    fe::assert_emplace(phases, Annex::base<compile::named>(), named);
    fe::assert_emplace(phases, Annex::base<compile::null>(), [](World&, const App*) { return nullptr; });
    Phase::hook<compile::adce,               ADCE             >(phases);
    Phase::hook<compile::beta_red,           BetaRed          >(phases);
    Phase::hook<compile::cleanup,            Cleanup          >(phases);
    Phase::hook<compile::dispatch_normalize, DispatchNormalize>(phases);
    Phase::hook<compile::eta_conv,           EtaConv          >(phases);
    Phase::hook<compile::lam_spec,           LamSpec          >(phases);
    Phase::hook<compile::nom_erasure,        NomErasure       >(phases);
    Phase::hook<compile::phases,             PhaseMan         >(phases);
    Phase::hook<compile::ret_wrap,           RetWrap          >(phases);
    Phase::hook<compile::sccp,               SCCP             >(phases);
    Phase::hook<compile::single_erasure,     SingleErasure    >(phases);
    Phase::hook<compile::static_arg_opt,     StaticArgOpt     >(phases);
    // clang-format on
}

// clang-format off
static constexpr PluginArg known_args[] = {
    {"aggr",    "Forces `compile.aggr` to `tt`, switching fixed-point iteration of the `opt` pipeline's `optimize` stage on (off by default)."},
    {"no-aggr", "Forces `compile.aggr` to `ff`, switching that fixed-point iteration off."},
};
// clang-format on

MIM_PLUGIN_ENTRY(compile) {
    plugin.register_normalizers = compile::register_normalizers;
    plugin.register_phases      = reg_phases;
    plugin.args                 = known_args;
    plugin.num_args             = std::size(known_args);
}
