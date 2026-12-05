#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/pulse.h"

namespace sigil {

struct RssiSample {
    uint32_t ms   = 0;   // offset from the start of the recording
    int16_t dbm10 = 0;   // RSSI in 0.1 dB steps (-850 = -85.0 dBm)
};

struct Capture {
    uint64_t freq_hz = 0;
    uint32_t te_us   = 0;
    std::string protocol;
    std::string label;
    int bits          = 0;
    uint64_t value    = 0;
    std::vector<Pulse> pulses;
    std::vector<RssiSample> rssi;   // coarse amplitude trace, sampled while recording
};

bool saveCapture(const Capture& capture, const std::string& path, std::string& error);
bool loadCapture(const std::string& path, Capture& capture, std::string& error);

// RSSI nearest to a point in the recording, false when the trace is empty.
bool rssiAt(const Capture& capture, uint32_t ms, int16_t& dbm10);

// "sigil: EV1527/PT2262-24 24-bit 0x9C8D27, 3 frames, te 350 us"
std::string describe(const Capture& capture);

}  // namespace sigil
