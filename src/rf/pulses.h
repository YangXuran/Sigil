#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "core/pulse.h"

namespace sigil {
namespace pulses {

struct Frame {
    std::vector<uint8_t> symbols;   // one byte per decoded symbol (0/1)
    uint64_t start_us = 0;          // offset from the start of the capture
    uint64_t value() const;
};

struct Decoded {
    std::string protocol = "RAW";
    int bits             = 0;
    uint64_t value       = 0;
    uint32_t te_us       = 350;
    int frames           = 0;   // frames seen in the window
    int repeats          = 0;   // how often the reported value occurred
};

// Smallest pulse that explains the train.
uint32_t estimateTe(const std::vector<Pulse>& train);

// Groups pulses into frames: a low period longer than 8 TE ends a frame.
std::vector<Frame> split(const std::vector<Pulse>& train, uint32_t te_us);

Decoded decode(const std::vector<Pulse>& train, uint32_t te_us = 0);

// Synthesizes a clean pulse train from a parsed OOK key (Princeton / Came / Nice FLO / generic PWM).
std::vector<Pulse> encode(const std::string& protocol, int bits, uint64_t value,
                          uint32_t te_us = 350, int repeat_frames = 5);

std::vector<std::pair<uint32_t, int>> widthHistogram(const std::vector<Pulse>& train, uint32_t bin_us);

// Human-readable pulse train, positive = carrier on, negative = carrier off.
std::string format(const std::vector<Pulse>& train, size_t limit = 48);

}  // namespace pulses
}  // namespace sigil
