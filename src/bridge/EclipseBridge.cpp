#include "EclipseBridge.hpp"
#include "EclipseApi.hpp"

#include <cmath>
#include <Geode/loader/Loader.hpp>

using namespace geode::prelude;

namespace gdpp::bridge {

    namespace {
        struct SyncBackup {
            bool active = false;
            bool prevSafeMode = false;
            bool prevNoclip = false;
        };

        SyncBackup s_backup;

        bool getInternalBool(eclipse::__internal__::VTable const& vt, std::string_view key, bool fallback = false) {
            if (vt.Config_getBoolInternal) {
                return vt.Config_getBoolInternal(key, fallback);
            }
            return fallback;
        }

        double getInternalDouble(eclipse::__internal__::VTable const& vt, std::string_view key, double fallback = 0.0) {
            if (vt.Config_getDoubleInternal) {
                return vt.Config_getDoubleInternal(key, fallback);
            }
            return fallback;
        }

        int getInternalInt(eclipse::__internal__::VTable const& vt, std::string_view key, int fallback = 0) {
            if (vt.Config_getIntInternal) {
                return vt.Config_getIntInternal(key, fallback);
            }
            return fallback;
        }

        void setInternalBool(eclipse::__internal__::VTable const& vt, std::string_view key, bool value) {
            if (vt.Config_setBoolInternal) {
                vt.Config_setBoolInternal(key, value);
            }
        }
    } // namespace

    bool EclipseBridge::isEclipseLoaded() {
        return Loader::get()->isModLoaded("ulyxx3.eclipse-ulyx");
    }

    void EclipseBridge::beginPPRunSync() {
        if (!isEclipseLoaded() || s_backup.active) {
            return;
        }

        auto const& vt = eclipse::__internal__::getVTable();
        if (!vt.Config_getBoolInternal || !vt.Config_setBoolInternal) {
            return;
        }

        s_backup.active = true;
        s_backup.prevSafeMode = getInternalBool(vt, "global.safemode", false);
        s_backup.prevNoclip = getInternalBool(vt, "player.noclip", false);

        // Enforce Eclipse Safe Mode as a secondary safeguard and disable Eclipse Noclip
        // so GD-PP's SafeNoclip hook captures every yellow-on-red collision reliably.
        setInternalBool(vt, "global.safemode", true);
        setInternalBool(vt, "player.noclip", false);
    }

    void EclipseBridge::endPPRunSync() {
        if (!s_backup.active) {
            return;
        }

        if (isEclipseLoaded()) {
            auto const& vt = eclipse::__internal__::getVTable();
            setInternalBool(vt, "global.safemode", s_backup.prevSafeMode);
            setInternalBool(vt, "player.noclip", s_backup.prevNoclip);
        }

        s_backup = SyncBackup{};
    }

    core::RunIntegrityStatus EclipseBridge::checkRunIntegrity() {
        core::RunIntegrityStatus status;
        if (!isEclipseLoaded()) {
            return status;
        }

        auto const& vt = eclipse::__internal__::getVTable();
        if (!vt.Config_getBoolInternal) {
            return status;
        }

        if (getInternalBool(vt, "global.speedhack.toggle", false)) {
            double speed = getInternalDouble(vt, "global.speedhack", 1.0);
            if (std::abs(speed - 1.0) > 1e-4) {
                status.addViolation(fmt::format("Eclipse Speedhack active ({:.3f}x)", speed));
            }
        }

        if (getInternalBool(vt, "global.tpsbypass.toggle", false)) {
            double tps = getInternalDouble(vt, "global.tpsbypass", 240.0);
            if (tps < 239.99) {
                status.addViolation(fmt::format("Eclipse TPS Bypass below 240 ({:.1f} TPS)", tps));
            }
        }

        if (getInternalBool(vt, "level.hitbox_multiplier", false)) {
            status.addViolation("Eclipse Hitbox Multiplier enabled");
        }

        if (getInternalBool(vt, "level.startpos_switcher", false)) {
            status.addViolation("Eclipse StartPos Switcher enabled");
        }

        if (getInternalBool(vt, "level.allpassable", false)) {
            status.addViolation("Eclipse All Passable enabled");
        }

        if (getInternalBool(vt, "player.jumphack", false)) {
            status.addViolation("Eclipse Jump Hack enabled");
        }

        if (getInternalBool(vt, "player.framestepper", false)) {
            status.addViolation("Eclipse Frame Stepper enabled");
        }

        if (getInternalInt(vt, "bot.state", 0) != 0) {
            status.addViolation("Eclipse Bot recording/playback active");
        }

        return status;
    }

} // namespace gdpp::bridge
