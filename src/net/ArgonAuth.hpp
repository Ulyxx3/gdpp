#pragma once

#include <Geode/Geode.hpp>
#include <functional>
#include <string>

namespace gdpp::net {

    /// @brief Optional runtime wrapper around `dankmeme.argon` (>= 2.0.0) GD account authentication.
    class ArgonAuth {
    public:
        [[nodiscard]] static bool isAvailable();

        /// @brief Requests a short-lived Argon v2 token asynchronously on the main thread callback.
        static void requestToken(std::function<void(geode::Result<std::string>)> callback);
    };

} // namespace gdpp::net
