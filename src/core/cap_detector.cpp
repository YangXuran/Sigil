#include "core/cap_detector.h"

#include <cstdio>
#include <thread>

#include "rf/nrf24.h"

namespace sigil {

const char* capTypeName(CapType type)
{
    switch (type) {
        case CapType::Cc1101Nfc: return "NFC+CC1101";
        case CapType::DualRadio: return "CC1101+IR+NRF24";
        case CapType::Nrf24Only: return "NRF24L01";
        case CapType::Unknown: break;
    }
    return "UNKNOWN";
}

bool openCc1101ForCap(CapHw& hw, Cc1101& radio, CapType type, std::string& error,
                      bool hold_nrf_cs_high)
{
    if (type == CapType::Unknown) {
        error = "Cap type is not selected";
        return false;
    }
    if (type == CapType::DualRadio) {
        // This Cap's drawing G13/BCM15 is the CC1101 CE, not GDO0. Low selects the CC1101;
        // the nRF24 only comes back after EXT5V is cycled. Re-seat the CC1101 after an nRF24
        // session too: without a fresh rail the identity read is unreliable on this board.
        if (!hw.enable(error, false)) return false;
        if (!hw.setCc1101Enable(true, error)) return false;
        if (!hw.powerCycleCap(error)) return false;
    } else if (type == CapType::Nrf24Only) {
        if (!hw.enable(error, false)) return false;
        if (!hw.setCc1101Enable(false, error)) return false;
        if (!hw.powerCycleCap(error)) return false;
    } else {
        if (!hw.enable(error, true)) return false;
        if (!hw.releaseCc1101Control(error)) return false;
    }

    Cc1101::Connection connection;
    if (type == CapType::DualRadio) {
        connection.cs_gpio = dual_cap_pins::kCc1101Cs;
        if (hold_nrf_cs_high) connection.inactive_nrf_cs_gpio = dual_cap_pins::kNrfCs;
        connection.rf_switch = false;
    }
    if (!radio.open(connection, error)) return false;
    uint8_t ver = 0, part = 0;
    for (int cycle = 0; cycle < 2; ++cycle) {
        if (cycle > 0 && type == CapType::DualRadio) {
            radio.close();
            if (!hw.powerCycleCap(error)) return false;
            if (!radio.open(connection, error)) return false;
        }
        for (int attempt = 0; attempt < 3; ++attempt) {
            radio.reset();
            ver = radio.version();
            part = radio.partnum();
            if (ver == 0x14 && part == 0x00) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        if (type != CapType::DualRadio) break;
    }
    char msg[96];
    std::snprintf(msg, sizeof msg, "%s CC1101 identity mismatch (part=0x%02X ver=0x%02X)",
                  capTypeName(type), part, ver);
    error = msg;
    radio.close();
    return false;
}

bool detectCap(CapHw& hw, CapDetection& detection, std::string& error)
{
    detection = CapDetection{};
    if (!hw.enable(error, false)) return false;

    std::string dual_error;
    bool dual_ok = false;
    {
        Cc1101 dual_radio(hw);
        dual_ok = openCc1101ForCap(hw, dual_radio, CapType::DualRadio, dual_error, true);
    }

    if (dual_ok) {
        // Same Cap, other radio: CE high and an EXT5V cycle are both required to bring the
        // nRF24 back after the CC1101 CE has been asserted.
        std::string nrf_error;
        bool nrf_ok = false;
        if (hw.setCc1101Enable(false, nrf_error) && hw.powerCycleCap(nrf_error)) {
            Nrf24 nrf;
            Nrf24::Config config;
            nrf_ok = nrf.open(config, nrf_error) && nrf.probe(nrf_error);
            nrf.close();
        }
        detection.type = CapType::DualRadio;
        detection.nrf24_present = nrf_ok;
        detection.detail = nrf_ok ? "CC1101+IR+NRF24 (3-IN-1 CAP)"
                                  : "CC1101+IR CAP (NRF24 NOT FOUND)";
        return true;
    }

    std::string legacy_error;
    {
        hw.releaseCc1101Control(legacy_error);
        Cc1101 legacy_radio(hw);
        if (openCc1101ForCap(hw, legacy_radio, CapType::Cc1101Nfc, legacy_error)) {
            detection.type = CapType::Cc1101Nfc;
            detection.detail = "NFC+CC1101 (OFFICIAL CAP)";
            return true;
        }
    }

    std::string nrf_error;
    bool nrf_ok = false;
    if (hw.setCc1101Enable(false, nrf_error) && hw.powerCycleCap(nrf_error)) {
        Nrf24 nrf;
        Nrf24::Config config;
        nrf_ok = nrf.open(config, nrf_error) && nrf.probe(nrf_error);
        nrf.close();
    }
    if (nrf_ok) {
        detection.type = CapType::Nrf24Only;
        detection.nrf24_present = true;
        detection.detail = "NRF24 CAP / NRF24L01+ / NO CC1101";
        return true;
    }

    error = "NO CAP: dual[" + dual_error + "] legacy[" + legacy_error + "] nrf[" + nrf_error + "]";
    return false;
}

}  // namespace sigil
