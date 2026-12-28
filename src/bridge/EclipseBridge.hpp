#pragma once

#include "core/Types.hpp"

namespace gdpp::bridge {

    /// @brief Optional runtime integration with ulyxx3.eclipse-ulyx via FetchVTableEvent.
    class EclipseBridge {
    public:
        static bool isEclipseLoaded();

        /// @brief Synchronizes Eclipse's Safe Mode and Noclip flags for a GD-PP run.
        /// Forces Eclipse Safe Mode ON (belt-and-suspenders) and pauses Eclipse Noclip
        /// so GD-PP intercepts destroyPlayer cleanly for collision tracking.
        static void beginPPRunSync();

        /// @brief Restores Eclipse's Safe Mode and Noclip flags after exiting PP Mode.
        static void endPPRunSync();

        /// @brief Checks Eclipse config keys for gameplay-altering cheats during a ranked PP run.
        [[nodiscard]] static core::RunIntegrityStatus checkRunIntegrity();
    };

} // namespace gdpp::bridge
