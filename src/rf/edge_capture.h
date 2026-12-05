#pragma once

#include <gpiod.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "rf/cc1101.h"

namespace sigil {

// Captures GDO0 edges through libgpiod and turns them into pulse widths.
//
// Timestamps come from the kernel (taken at interrupt time), so userspace scheduling
// latency does not add jitter to the measurement - only the CC1101 slicer's own +/-1/8 bit
// jitter shows up, which is what a protocol decoder expects anyway.
class EdgeCapture {
public:
    ~EdgeCapture();

    bool open(int gpio, std::string& error);
    void close();

    // Blocks in short slices so UI cancellation is prompt even while no RF edges arrive.
    // A default capture keeps the historical fixed-duration behavior.
    std::vector<Pulse> collect(std::chrono::milliseconds duration, uint32_t min_pulse_us = 60,
                               const std::function<bool()>& should_cancel = {});

    uint64_t droppedGlitches() const { return dropped_; }

private:
    gpiod_chip* chip_ = nullptr;
    gpiod_line_request* request_ = nullptr;
    gpiod_edge_event_buffer* buffer_ = nullptr;
    int gpio_ = -1;
    uint64_t dropped_ = 0;
};

}  // namespace sigil
