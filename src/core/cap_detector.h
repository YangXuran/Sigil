#pragma once

#include <string>

#include "core/cap_hw.h"
#include "rf/cc1101.h"

namespace sigil {

enum class CapType {
    Unknown,
    Cc1101Nfc,
    DualRadio,
    Nrf24Only,
};

struct CapDetection {
    CapType type = CapType::Unknown;
    bool nrf24_present = false;
    std::string detail;
};

namespace dual_cap_pins {
// The product drawing uses ESP32 GPIO names. These are the CardputerZero BCM GPIOs
// connected to the same physical EXT 2.54-14P contacts, not the printed numbers.
constexpr int kNrfCe = 26;   // drawing G3  / Zero HAT_P0
constexpr int kNrfCs = 23;   // drawing G4  / Zero HAT_P1
constexpr int kCc1101Cs = 14;   // drawing G15 / Zero GPIO14
constexpr int kCc1101Gdo0 = 15; // drawing G13 / Zero GPIO15
constexpr int kIrTx = 22;    // drawing G6  / Zero GPIO22
constexpr int kIrRx = 7;     // drawing G5  / Zero SPI0_CS1
}  // namespace dual_cap_pins

// Opens and verifies a selected Cap's CC1101 without transmitting. Dual-radio CS is
// bit-banged on BCM14 with SPI_NO_CS; the original Cap keeps the kernel SPI0 CS1 path.
bool openCc1101ForCap(CapHw& hw, Cc1101& radio, CapType type, std::string& error,
                      bool hold_nrf_cs_high = true);

// Safe automatic order: probe dual CC1101 first while BCM26/nRF CE is low. Only if that
// fails, raise the original Cap's POWER_EN and probe its kernel-CS CC1101. nRF24 is probed
// only after a dual CC1101 has already been found, avoiding the original Cap's NFC IRQ pin.
bool detectCap(CapHw& hw, CapDetection& detection, std::string& error);
const char* capTypeName(CapType type);

inline bool capHasSubGhz(CapType type) {
    return type == CapType::Cc1101Nfc || type == CapType::DualRadio;
}
inline bool capHasNfc(CapType type) {
    return type == CapType::Cc1101Nfc;
}
inline bool capHasInfrared(CapType type) {
    return type == CapType::DualRadio || type == CapType::Nrf24Only;
}
inline bool capHasNrf24(CapType type) {
    return type == CapType::DualRadio || type == CapType::Nrf24Only;
}

}  // namespace sigil
