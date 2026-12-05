/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <cstdint>

#include "cap_profile.h"

namespace model {

enum class AppPage {
    Overview = 0, // Main Flipper screen
    SubGhz   = 1,
    Nfc      = 2,
    Infrared = 3,
    Nrf24    = 4,
    Settings = 5,
};

class BaseModel {
public:
    bool dark_mode() const { return dark_mode_; }
    void set_dark_mode(bool enabled) { dark_mode_ = enabled; }

    AppPage current_page() const { return current_page_; }
    void set_current_page(AppPage page) { current_page_ = page; }

    uint32_t frequency_khz() const { return frequency_khz_; }
    void set_frequency_khz(uint32_t value) { frequency_khz_ = value; }

    int tx_power_dbm() const { return tx_power_dbm_; }
    void set_tx_power_dbm(int value) { tx_power_dbm_ = value; }

    uint8_t nrf_channel() const { return nrf_channel_; }
    void set_nrf_channel(uint8_t ch) { nrf_channel_ = ch > 100 ? 100 : ch; }

    CapProfile cap_profile() const { return cap_profile_; }
    void set_cap_profile(CapProfile value) { cap_profile_ = value; }

    // Effective active hardware variant (resolved from Auto detection or manual selection).
    CapProfile resolved_hardware() const {
        if (cap_profile_ == CapProfile::Auto) return detected_hardware_;
        return cap_profile_;
    }
    void set_detected_hardware(CapProfile hw) {
        if (hw != CapProfile::Auto) detected_hardware_ = hw;
    }

    bool has_subghz() const { return true; }
    bool has_nfc() const { return resolved_hardware() == CapProfile::Cc1101Nfc; }
    bool has_infrared() const { return resolved_hardware() == CapProfile::DualRadio; }
    bool has_nrf24() const { return resolved_hardware() == CapProfile::DualRadio; }

private:
    bool dark_mode_ = true;
    AppPage current_page_ = AppPage::Overview;
    uint32_t frequency_khz_ = 433920;
    int tx_power_dbm_ = -10;
    uint8_t nrf_channel_ = 42;
    CapProfile cap_profile_ = CapProfile::Auto;
    CapProfile detected_hardware_ = CapProfile::DualRadio;
};

} // namespace model
