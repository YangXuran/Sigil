/* SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

namespace model {

enum class CapProfile : uint8_t {
    Auto      = 0,
    Cc1101Nfc = 1, // NFC + CC1101 Official Cap
    DualRadio = 2, // CC1101 + Infrared + nRF24 3-in-1 Cap
};

enum class FlipperApp : uint8_t {
    SubGhz   = 0,
    Nfc      = 1,
    Infrared = 2,
    Nrf24    = 3,
    Settings = 4,
};

} // namespace model
