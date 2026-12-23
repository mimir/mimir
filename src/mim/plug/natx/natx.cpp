#include "mim/plug/natx/natx.h"

#include <mim/phase.h>
#include <mim/plugin.h>

using namespace mim;

/// Registers the normalizers for the Axm%s of this Plugin.
MIM_PLUGIN_ENTRY(natx) { plugin.register_normalizers = plug::natx::register_normalizers; }
