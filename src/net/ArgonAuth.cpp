#include "ArgonAuth.hpp"

#include <Geode/loader/Loader.hpp>
#include <Geode/utils/async.hpp>

#if __has_include(<dankmeme.argon/argon.hpp>)
    #include <dankmeme.argon/argon.hpp>
    #define GDPP_HAS_ARGON_HEADER 1
#elif __has_include(<dankmeme.argon/argon/argon.hpp>)
    #include <dankmeme.argon/argon/argon.hpp>
    #define GDPP_HAS_ARGON_HEADER 1
#elif __has_include(<dankmeme.argon/include/argon.hpp>)
    #include <dankmeme.argon/include/argon.hpp>
    #define GDPP_HAS_ARGON_HEADER 1
#elif __has_include(<dankmeme.argon/include/argon/argon.hpp>)
    #include <dankmeme.argon/include/argon/argon.hpp>
    #define GDPP_HAS_ARGON_HEADER 1
#elif __has_include(<argon.hpp>)
    #include <argon.hpp>
    #define GDPP_HAS_ARGON_HEADER 1
#elif __has_include(<argon/argon.hpp>)
    #include <argon/argon.hpp>
    #define GDPP_HAS_ARGON_HEADER 1
#else
    #define GDPP_HAS_ARGON_HEADER 0
#endif

using namespace geode::prelude;

namespace gdpp::net {

    bool ArgonAuth::isAvailable() {
#if GDPP_HAS_ARGON_HEADER
        return Loader::get()->isModLoaded("dankmeme.argon");
#else
        return false;
#endif
    }

    void ArgonAuth::requestToken(std::function<void(geode::Result<std::string>)> callback) {
        if (!callback) {
            return;
        }

#if GDPP_HAS_ARGON_HEADER
        if (!Loader::get()->isModLoaded("dankmeme.argon")) {
            callback(geode::Err(
                "Argon (dankmeme.argon >= 2.0.0) is required to submit ranked scores. "
                "Please install it from the Geode Index."
            ));
            return;
        }

        geode::async::spawn(
            argon::startAuth(),
            [cb = std::move(callback)](geode::Result<std::string> res) mutable {
                cb(std::move(res));
            }
        );
#else
        callback(geode::Err(
            "This build was compiled without Argon headers (dankmeme.argon >= 2.0.0)."
        ));
#endif
    }

} // namespace gdpp::net
