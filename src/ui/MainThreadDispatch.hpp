#pragma once

#include <Geode/loader/Loader.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <unordered_map>

namespace gdpp::ui {

    /// @brief Main-thread-only callback registry so background `std::thread` workers NEVER
    /// capture, copy, or destroy `geode::WeakRef<T>`, `CCNode*`, `GJGameLevel*`, or `this`.
    /// Workers capture only `(uint64_t reqId, std::shared_ptr<std::atomic<bool>> cancelFlag)`
    /// plus pure C++ value data.
    template <typename ResultT>
    class MainThreadRegistry {
    public:
        using Callback = std::function<void(ResultT)>;

        static MainThreadRegistry& get() {
            static MainThreadRegistry instance;
            return instance;
        }

        /// @brief Main thread only. Registers a callback and returns a unique task ID.
        [[nodiscard]] uint64_t registerTask(Callback cb) {
            const uint64_t id = ++m_nextId;
            m_callbacks[id] = std::move(cb);
            return id;
        }

        /// @brief Main thread only. Drops a pending callback so it will never run.
        void cancelTask(uint64_t id) {
            if (id != 0) {
                m_callbacks.erase(id);
            }
        }

        /// @brief Safe to call from any worker thread. Marshals `result` to the GD main thread.
        void dispatch(
            uint64_t id,
            std::shared_ptr<std::atomic<bool>> const& cancelFlag,
            ResultT result
        ) {
            if (id == 0 || (cancelFlag && cancelFlag->load(std::memory_order_relaxed))) {
                return;
            }
            geode::Loader::get()->queueInMainThread(
                [id, cancelFlag, res = std::move(result)]() mutable {
                    if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
                        MainThreadRegistry::get().cancelTask(id);
                        return;
                    }
                    auto& reg = MainThreadRegistry::get();
                    auto it = reg.m_callbacks.find(id);
                    if (it == reg.m_callbacks.end()) {
                        return;
                    }
                    auto cb = std::move(it->second);
                    reg.m_callbacks.erase(it);
                    if (cb) {
                        cb(std::move(res));
                    }
                }
            );
        }

    private:
        uint64_t m_nextId = 0;
        std::unordered_map<uint64_t, Callback> m_callbacks;
    };

} // namespace gdpp::ui
