#include <Geode/Geode.hpp>
#include <Geode/loader/Loader.hpp>

using namespace geode::prelude;

$on_mod(Loaded) {
    bool hasEclipse = Loader::get()->isModLoaded("ulyxx3.eclipse-ulyx");
    bool hasArgon = Loader::get()->isModLoaded("dankmeme.argon");

    log::info(
        "GD-PP v{} loaded (Eclipse Ulyx: {}, Argon v2: {})",
        Mod::get()->getVersion().toVString(),
        hasEclipse ? "connected" : "not loaded (standalone Safe-Noclip active)",
        hasArgon ? "available" : "not loaded (ranked submissions disabled until installed)"
    );
}
