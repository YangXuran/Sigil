/*
 * SPDX-License-Identifier: MIT
 *
 * Serializes framebuffer flushes against Cap power switches.
 *
 * The dual-radio Cap shares SPI0 with the LCD. Cutting its EXT5V while LVGL is flushing
 * loads the bus and corrupts/freezes the panel, so every EXT5V cycle must happen while the
 * render path is parked. The backend worker takes Suspend; the main loop only calls
 * lv_timer_handler/lv_refr_now while holding the same render mutex.
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>

namespace app::display {

inline std::mutex& render_mutex()
{
    static std::mutex mutex;
    return mutex;
}

// Number of completed lv_timer_handler calls. Suspend logs it before/after the cut so the
// key test can prove that no frame was produced while the Cap was unpowered.
inline std::atomic<uint64_t>& frame_counter()
{
    static std::atomic<uint64_t> counter{0};
    return counter;
}

inline std::atomic<bool>& full_refresh_requested()
{
    static std::atomic<bool> requested{false};
    return requested;
}

inline std::atomic<int>& suspend_depth()
{
    static std::atomic<int> depth{0};
    return depth;
}

// Held by the main loop around every call that can flush the panel.
class RenderLock {
public:
    RenderLock() : lock_(render_mutex()) {}
    RenderLock(const RenderLock&) = delete;
    RenderLock& operator=(const RenderLock&) = delete;

private:
    std::lock_guard<std::mutex> lock_;
};

// Held by the backend worker around every Cap EXT5V cut. Only the single backend worker
// constructs this; nesting is allowed so detectCap + open_nrf can share the same gate.
class Suspend {
public:
    Suspend()
    {
        if (suspend_depth().fetch_add(1, std::memory_order_acq_rel) == 0) {
            render_mutex().lock();
            const auto frame = frame_counter().load(std::memory_order_relaxed);
            std::fprintf(stderr, "[display] suspend begin frame=%llu\n",
                         static_cast<unsigned long long>(frame));
            std::fflush(stderr);
        }
    }

    ~Suspend()
    {
        if (suspend_depth().fetch_sub(1, std::memory_order_acq_rel) == 1) {
            full_refresh_requested().store(true, std::memory_order_release);
            const auto frame = frame_counter().load(std::memory_order_relaxed);
            std::fprintf(stderr, "[display] suspend end frame=%llu\n",
                         static_cast<unsigned long long>(frame));
            std::fflush(stderr);
            render_mutex().unlock();
        }
    }

    Suspend(const Suspend&) = delete;
    Suspend& operator=(const Suspend&) = delete;
};

inline bool take_full_refresh()
{
    return full_refresh_requested().exchange(false, std::memory_order_acq_rel);
}

} // namespace app::display
