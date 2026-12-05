/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#include "application_config.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <vector>

namespace app {
namespace {

std::string trim(std::string value) {
    const auto is_not_space = [](unsigned char character) {
        return !std::isspace(character);
    };

    value.erase(value.begin(), std::find_if(value.begin(), value.end(), is_not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), is_not_space).base(), value.end());
    return value;
}

std::string lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

bool parse_bool(const std::string& value, bool& result) {
    const auto normalized = lowercase(trim(value));
    if (normalized == "yes" || normalized == "true" || normalized == "1") {
        result = true;
        return true;
    }
    if (normalized == "no" || normalized == "false" || normalized == "0") {
        result = false;
        return true;
    }
    return false;
}

bool is_section(const std::string& line, const std::string& expected) {
    const auto normalized = trim(line);
    return normalized.size() >= 2 && normalized.front() == '[' && normalized.back() == ']' &&
           lowercase(trim(normalized.substr(1, normalized.size() - 2))) == expected;
}

bool is_key(const std::string& line, const std::string& expected) {
    const auto separator = line.find('=');
    return separator != std::string::npos &&
           lowercase(trim(line.substr(0, separator))) == expected;
}

} // namespace

bool load_application_config(const std::string& path,
                             ApplicationConfig& config,
                             std::string& error) {
    error.clear();
    std::ifstream input(path);
    if (!input) {
        error = "could not open file";
        return false;
    }

    std::string section;
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        line = trim(line);
        if (line.empty() || line.front() == '#' || line.front() == ';') {
            continue;
        }

        if (line.front() == '[' && line.back() == ']') {
            section = lowercase(trim(line.substr(1, line.size() - 2)));
            continue;
        }

        const auto separator = line.find('=');
        if (separator == std::string::npos) {
            continue;
        }

        const auto key = lowercase(trim(line.substr(0, separator)));
        if (section == "application" && key == "dark_mode") {
            if (!parse_bool(line.substr(separator + 1), config.dark_mode)) {
                error = "invalid dark_mode value at line " + std::to_string(line_number);
                return false;
            }
        } else if (section == "radio" && key == "cap_profile") {
            const auto value = lowercase(trim(line.substr(separator + 1)));
            if (value == "auto") config.cap_profile = model::CapProfile::Auto;
            else if (value == "cc1101_nfc") config.cap_profile = model::CapProfile::Cc1101Nfc;
            else if (value == "dual_rf") config.cap_profile = model::CapProfile::DualRadio;
            else {
                error = "invalid cap_profile value at line " + std::to_string(line_number);
                return false;
            }
        } else if (section == "radio" && (key == "frequency_khz" || key == "tx_power_dbm")) {
            try {
                const int value = std::stoi(trim(line.substr(separator + 1)));
                if (key == "frequency_khz") config.frequency_khz = static_cast<uint32_t>(value);
                else config.tx_power_dbm = value;
            } catch (...) {
                error = "invalid radio setting at line " + std::to_string(line_number);
                return false;
            }
        }
    }

    return true;
}

bool save_application_config(const std::string& path,
                             const ApplicationConfig& config,
                             std::string& error) {
    error.clear();

    const std::filesystem::path config_path(path);
    const auto parent = config_path.parent_path();
    if (!parent.empty()) {
        std::error_code filesystem_error;
        std::filesystem::create_directories(parent, filesystem_error);
        if (filesystem_error) {
            error = "could not create parent directory: " + filesystem_error.message();
            return false;
        }
    }

    std::vector<std::string> lines;
    std::ifstream input(path);
    std::string line;
    while (std::getline(input, line)) {
        lines.push_back(line);
    }

    std::vector<std::string> updated;
    bool in_application_section = false;
    bool found_application_section = false;
    bool wrote_dark_mode = false;
    const std::string dark_mode_line = config.dark_mode ? "dark_mode=yes" : "dark_mode=no";

    for (const auto& current_line : lines) {
        const auto normalized = trim(current_line);
        const bool section_header = normalized.size() >= 2 && normalized.front() == '[' &&
                                    normalized.back() == ']';
        if (section_header) {
            if (in_application_section && !wrote_dark_mode) {
                updated.push_back(dark_mode_line);
                wrote_dark_mode = true;
            }
            in_application_section = is_section(current_line, "application");
            found_application_section = found_application_section || in_application_section;
        }

        if (in_application_section && is_key(current_line, "dark_mode")) {
            if (!wrote_dark_mode) {
                updated.push_back(dark_mode_line);
                wrote_dark_mode = true;
            }
            continue;
        }
        updated.push_back(current_line);
    }

    if (!wrote_dark_mode) {
        if (!updated.empty() && !updated.back().empty()) {
            updated.emplace_back();
        }
        if (!found_application_section) {
            updated.emplace_back("[application]");
        }
        updated.push_back(dark_mode_line);
    }

    // Update managed radio keys in place and retain unknown settings and comments.
    std::vector<std::string> with_radio;
    bool in_radio = false;
    bool found_radio = false;
    bool wrote_frequency = false;
    bool wrote_power = false;
    bool wrote_cap = false;
    const std::string frequency_line = "frequency_khz=" + std::to_string(config.frequency_khz);
    const std::string power_line = "tx_power_dbm=" + std::to_string(config.tx_power_dbm);
    const char* cap_name = config.cap_profile == model::CapProfile::DualRadio ? "dual_rf" :
                           config.cap_profile == model::CapProfile::Cc1101Nfc ? "cc1101_nfc" : "auto";
    const std::string cap_line = std::string("cap_profile=") + cap_name;
    const auto append_missing_radio = [&] {
        if (!wrote_frequency) with_radio.push_back(frequency_line);
        if (!wrote_power) with_radio.push_back(power_line);
        if (!wrote_cap) with_radio.push_back(cap_line);
        wrote_frequency = wrote_power = wrote_cap = true;
    };
    for (const auto& current_line : updated) {
        const auto normalized = trim(current_line);
        if (normalized.size() >= 2 && normalized.front() == '[' && normalized.back() == ']') {
            if (in_radio) append_missing_radio();
            in_radio = is_section(current_line, "radio");
            found_radio = found_radio || in_radio;
        }
        if (in_radio && (is_key(current_line, "frequency_khz") || is_key(current_line, "tx_power_dbm") ||
                         is_key(current_line, "cap_profile"))) {
            if (is_key(current_line, "frequency_khz") && !wrote_frequency) {
                with_radio.push_back(frequency_line);
                wrote_frequency = true;
            } else if (is_key(current_line, "tx_power_dbm") && !wrote_power) {
                with_radio.push_back(power_line);
                wrote_power = true;
            } else if (is_key(current_line, "cap_profile") && !wrote_cap) {
                with_radio.push_back(cap_line);
                wrote_cap = true;
            }
            continue;
        }
        with_radio.push_back(current_line);
    }
    if (in_radio) append_missing_radio();
    if (!found_radio) {
        if (!with_radio.empty() && !with_radio.back().empty()) with_radio.emplace_back();
        with_radio.emplace_back("[radio]");
        append_missing_radio();
    }
    updated.swap(with_radio);

    std::ofstream output(path, std::ios::trunc);
    if (!output) {
        error = "could not open file for writing";
        return false;
    }
    for (const auto& updated_line : updated) {
        output << updated_line << '\n';
    }
    if (!output) {
        error = "failed while writing file";
        return false;
    }

    return true;
}

} // namespace app
