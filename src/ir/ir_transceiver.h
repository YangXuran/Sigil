#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/cap_detector.h"
#include "core/pulse.h"
#include "ir/ir_protocol.h"

namespace sigil::ir {

// Hardware IR transceiver for the Dual-Radio + IR Cap (IR-RX = BCM7, IR-TX = BCM22).
// Automatically snapshots and restores BCM7/BCM22 pinctrl state around each operation.
class IrTransceiver {
public:
    struct Config {
        int rx_gpio = dual_cap_pins::kIrRx;   // BCM7  (drawing G5, active-low TSOP receiver)
        int tx_gpio = dual_cap_pins::kIrTx;   // BCM22 (drawing G6, active-high IR LED driver)
    };

    IrTransceiver() = default;
    explicit IrTransceiver(const Config& config) : config_(config) {}

    // Waits up to `timeout` for an IR burst and returns as soon as a complete burst finishes.
    bool receive(std::chrono::milliseconds timeout, std::vector<Pulse>& pulses, std::string& error,
                 const std::function<bool()>& should_cancel = {});

    // Transmits an IrSignal (38 kHz / 40 kHz carrier modulated in software on BCM22).
    bool transmit(const IrSignal& signal, int repeat_frames, std::string& error);
    bool transmitPulses(const std::vector<Pulse>& pulses, uint32_t carrier_hz, float duty_cycle,
                        std::string& error);

private:
    Config config_{};
};

}  // namespace sigil::ir
