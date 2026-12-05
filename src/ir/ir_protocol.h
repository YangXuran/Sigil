#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/pulse.h"

namespace sigil::ir {

struct IrSignal {
    std::string name     = "Button";
    bool parsed          = false;       // true = parsed protocol, false = raw pulse train
    std::string protocol = "RAW";       // "NEC", "NECext", "Samsung32", "SIRC", "SIRC15", "SIRC20", "RAW"
    uint32_t address     = 0;
    uint32_t command     = 0;
    uint32_t frequency   = 38000;       // Hz
    float duty_cycle     = 0.33f;
    std::vector<Pulse> pulses;          // always populated or synthesized on demand
};

// Decodes an IR mark/space pulse train into a parsed protocol if recognized, else RAW.
IrSignal decode(const std::vector<Pulse>& train);

// Synthesizes a clean mark/space pulse train for any parsed IrSignal (or returns signal.pulses for RAW).
std::vector<Pulse> encode(const IrSignal& signal, int repeat_frames = 1);

// Flipper Zero .ir file format ("Filetype: IR signals file", Version: 1).
bool saveFlipperIr(const std::vector<IrSignal>& signals, const std::string& path, std::string& error);
bool saveFlipperIr(const IrSignal& signal, const std::string& path, std::string& error);
bool loadFlipperIr(const std::string& path, std::vector<IrSignal>& signals, std::string& error);

// Short summary for UI & CLI, e.g. "NEC A:0x04 C:0x08" or "RAW 68 pulses @ 38kHz".
std::string describe(const IrSignal& signal);

}  // namespace sigil::ir
