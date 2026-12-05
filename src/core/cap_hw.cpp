#include "core/cap_hw.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace sigil {
namespace {

constexpr const char* kExt5vBrightness = "/sys/class/leds/ext_5v_out/brightness";
constexpr int kPowerEnableGpio         = 26;

std::string runCapture(const std::string& command)
{
    std::string out;
    FILE* pipe = popen(command.c_str(), "r");
    if (!pipe) return out;
    char buffer[256];
    while (fgets(buffer, sizeof buffer, pipe)) out += buffer;
    pclose(pipe);
    return out;
}

bool runCommand(const std::string& command)
{
    return system(command.c_str()) == 0;
}

std::vector<std::string> tokens(const std::string& text)
{
    std::istringstream stream(text);
    std::vector<std::string> out;
    std::string token;
    while (stream >> token) out.push_back(token);
    return out;
}

}  // namespace

CapHw::~CapHw()
{
    release();
}

bool CapHw::snapshotPin(int gpio, PinState& state, std::string& error)
{
    const std::string text = runCapture("pinctrl get " + std::to_string(gpio) + " 2>/dev/null");
    const auto parts       = tokens(text);
    // Format: "14: a5    -- | hi // GPIO14 = TXD1"
    //         "26: op dh pu | hi // GPIO26 = output"
    if (parts.size() < 4 || parts[0] != std::to_string(gpio) + ":") {
        error = "cannot read pinctrl state for GPIO" + std::to_string(gpio);
        return false;
    }
    state.gpio     = gpio;
    state.function = parts[1];
    size_t index   = 2;
    if (state.function == "op" && index < parts.size() && parts[index].size() == 2 &&
        (parts[index] == "dh" || parts[index] == "dl")) {
        state.output = parts[index];
        ++index;
    }
    if (index < parts.size() && parts[index].size() == 2 &&
        (parts[index] == "pn" || parts[index] == "pu" || parts[index] == "pd" || parts[index] == "--")) {
        state.pull = parts[index];
    }
    state.valid = true;
    return true;
}

void CapHw::restorePin(const PinState& state)
{
    if (!state.valid) return;
    std::string command = "pinctrl set " + std::to_string(state.gpio) + " " + state.function;
    if (state.function == "op" && !state.output.empty()) command += " " + state.output;
    if (!state.pull.empty() && state.pull != "--") command += " " + state.pull;
    command += " >/dev/null 2>&1";
    runCommand(command);
}

bool CapHw::enable(std::string& error, bool legacy_power)
{
    if (powered_) return selectPowerMode(legacy_power, error);

    if (!snapshotPin(kRfSw0Gpio, pin14_, error)) return false;
    if (!snapshotPin(kGdo0Gpio, pin15_, error)) return false;
    if (!snapshotPin(kPowerEnableGpio, pin26_, error)) return false;

    // DC-DC rail shared by both Cap variants.
    const int fd = ::open(kExt5vBrightness, O_WRONLY);
    if (fd >= 0) {
        if (::write(fd, "1", 1) < 0) {
            error = std::string("cannot enable EXT5V: ") + std::strerror(errno);
            ::close(fd);
            return false;
        }
        ::close(fd);
    } else {
        error = std::string("cannot open ") + kExt5vBrightness + ": " + std::strerror(errno);
        return false;
    }

    powered_ = true;
    return selectPowerMode(legacy_power, error);
}

bool CapHw::selectPowerMode(bool legacy_power, std::string& error)
{
    // BCM26 is POWER_EN on the original Cap but nRF24 CE on the dual-radio Cap.
    // Automatic detection starts with it low so merely probing can never enable nRF24 TX/RX.
    const char* level = legacy_power ? "dh" : "dl";
    if (!runCommand(std::string("pinctrl set 26 op ") + level + " >/dev/null 2>&1")) {
        error = std::string("cannot drive GPIO26 ") + (legacy_power ? "high (POWER_EN)" : "low (nRF24 CE)");
        return false;
    }
    return true;
}

bool CapHw::setCc1101Enable(bool enabled, std::string& error)
{
    const std::string level = enabled ? "dl" : "dh";
    if (!runCommand("pinctrl set 15 op " + level + " >/dev/null 2>&1")) {
        error = std::string("cannot drive GPIO15 ") + (enabled ? "low (CC1101 CE)" : "high (nRF24 select)");
        return false;
    }
    return true;
}

bool CapHw::releaseCc1101Control(std::string& error)
{
    if (!runCommand("pinctrl set 15 ip >/dev/null 2>&1")) {
        error = "cannot return GPIO15 to input (GDO0)";
        return false;
    }
    return true;
}

bool CapHw::powerCycleCap(std::string& error)
{
    auto writeLevel = [&](const char* value) {
        const int fd = ::open(kExt5vBrightness, O_WRONLY);
        if (fd < 0) {
            error = std::string("cannot open ") + kExt5vBrightness + ": " + std::strerror(errno);
            return false;
        }
        const bool ok = ::write(fd, value, 1) == 1;
        ::close(fd);
        if (!ok) error = std::string("cannot set EXT5V ") + value + ": " + std::strerror(errno);
        return ok;
    };
    if (!writeLevel("0")) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    if (!writeLevel("1")) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    powered_ = true;
    return true;
}

bool CapHw::setRfSwitch(bool high)
{
    if (!chip_) {
        chip_ = gpiod_chip_open("/dev/gpiochip0");
        if (!chip_) return false;
    }
    if (!rf_sw_request_) {
        gpiod_line_settings* settings = gpiod_line_settings_new();
        gpiod_line_config* config     = gpiod_line_config_new();
        gpiod_request_config* request = gpiod_request_config_new();
        if (!settings || !config || !request) return false;
        gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_OUTPUT);
        gpiod_line_settings_set_output_value(settings, GPIOD_LINE_VALUE_INACTIVE);
        unsigned int offset = static_cast<unsigned int>(kRfSw0Gpio);
        gpiod_line_config_add_line_settings(config, &offset, 1, settings);
        gpiod_request_config_set_consumer(request, "sigil-rfsw");
        rf_sw_request_ = gpiod_chip_request_lines(chip_, request, config);
        gpiod_request_config_free(request);
        gpiod_line_config_free(config);
        gpiod_line_settings_free(settings);
        if (!rf_sw_request_) return false;
    }
    return gpiod_line_request_set_value(rf_sw_request_, static_cast<unsigned int>(kRfSw0Gpio),
                                        high ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE) == 0;
}

bool CapHw::setGdo0(bool high, std::string& error)
{
    if (!chip_) {
        chip_ = gpiod_chip_open("/dev/gpiochip0");
        if (!chip_) {
            error = "cannot open gpiochip0 for GDO0 TX";
            return false;
        }
    }
    if (!gdo0_request_) {
        gpiod_line_settings* settings = gpiod_line_settings_new();
        gpiod_line_config* config     = gpiod_line_config_new();
        gpiod_request_config* request = gpiod_request_config_new();
        if (!settings || !config || !request) {
            error = "cannot allocate GDO0 GPIO configuration";
            return false;
        }
        gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_OUTPUT);
        gpiod_line_settings_set_output_value(settings, GPIOD_LINE_VALUE_INACTIVE);
        unsigned int offset = static_cast<unsigned int>(kGdo0Gpio);
        gpiod_line_config_add_line_settings(config, &offset, 1, settings);
        gpiod_request_config_set_consumer(request, "sigil-gdo0-tx");
        gdo0_request_ = gpiod_chip_request_lines(chip_, request, config);
        gpiod_request_config_free(request);
        gpiod_line_config_free(config);
        gpiod_line_settings_free(settings);
        if (!gdo0_request_) {
            error = "cannot request GPIO15 for GDO0 TX";
            return false;
        }
    }
    if (gpiod_line_request_set_value(gdo0_request_, static_cast<unsigned int>(kGdo0Gpio),
                                     high ? GPIOD_LINE_VALUE_ACTIVE : GPIOD_LINE_VALUE_INACTIVE) != 0) {
        error = "cannot drive GPIO15 for GDO0 TX";
        return false;
    }
    return true;
}

void CapHw::closeGpio()
{
    if (gdo0_request_) {
        gpiod_line_request_release(gdo0_request_);
        gdo0_request_ = nullptr;
    }
    if (rf_sw_request_) {
        gpiod_line_request_release(rf_sw_request_);
        rf_sw_request_ = nullptr;
    }
    if (chip_) {
        gpiod_chip_close(chip_);
        chip_ = nullptr;
    }
}

void CapHw::release()
{
    closeGpio();
    // Hand back only the pin functions; the rails stay up on purpose.
    restorePin(pin14_);
    restorePin(pin15_);
    powered_ = false;
}

}  // namespace sigil
