#include "mim/phase/optimize.h"

#include "mim/driver.h"
#include "mim/phase.h"

namespace mim {

void optimize(World& world) {
    world.driver().move_to_library(world);

    const Def* compilation = nullptr;
    for (auto name : {"_compile", "_default_compile"})
        if (auto mut = world.externals()[world.sym(name)]) {
            if (!compilation) compilation = mut;
            mut->internalize();
        }

    // make all functions `[] -> compile.Phase` internal
    for (auto def : world.externals().mutate()) {
        if (auto lam = def->isa<Lam>(); lam && lam->num_doms() == 0) {
            if (lam->codom()->sym().view() == "compile.Phase") {
                if (!compilation) compilation = lam;
                def->internalize();
            }
        }
    }

    if (!compilation) {
        world.log().i("no compilation function found; skipping optimization");
    } else {
        world.log().d("compile with {}: {}", compilation, compilation->type());

        world.log().d("build pipeline");
        if (auto phase = Phase::create(compilation->as<Lam>()->body())) phase->run();
    }
}

} // namespace mim
