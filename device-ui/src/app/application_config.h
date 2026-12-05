/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>
#include <string>

#include "../model/cap_profile.h"

namespace app {

struct ApplicationConfig {
    bool dark_mode = false;
    uint32_t frequency_khz = 433920;
    int tx_power_dbm = -20;
    model::CapProfile cap_profile = model::CapProfile::Auto;
};

bool load_application_config(const std::string& path,
                             ApplicationConfig& config,
                             std::string& error);
bool save_application_config(const std::string& path,
                             const ApplicationConfig& config,
                             std::string& error);

} // namespace app
