#pragma once

#include <gpiod.h>

#include <string>

namespace sigil {

// Owns the Cap's power rails and the two pins we borrow.
//
// EXT5V and POWER_EN are never cut on exit: the Cap shares SPI0 with the LCD, and an
// unpowered Cap loads the bus, which freezes the panel while APPLaunch keeps drawing into
// the framebuffer. Only the pin functions we changed are handed back (GPIO14 / GPIO15).
class CapHw {
public:
    ~CapHw();

    // legacy_power=true drives GPIO26 high for the original Cap's POWER_EN. On the
    // dual-radio Cap the same physical contact is nRF24 CE, so auto/dual probing uses false.
    bool enable(std::string& error, bool legacy_power = true);
    bool selectPowerMode(bool legacy_power, std::string& error);
    void release();

    // The nRF24+CC1101 Cap uses BCM15 (drawing G13) as the CC1101 CE, not GDO0.
    // Low enables the CC1101 and makes the nRF24 disappear until EXT5V is cycled.
    bool setCc1101Enable(bool enabled, std::string& error);
    // Hands BCM15 back as an input so the original Cap can use it as GDO0.
    bool releaseCc1101Control(std::string& error);
    // Briefly drops and restores EXT5V. Required to bring the nRF24 back after CC1101 CE
    // has been asserted; it also powers up whichever radio CE selects.
    bool powerCycleCap(std::string& error);

    // RF_SW0 (GPIO14). RF_SW1 is not on the connector: the module drives it from the
    // CC1101's GDO2, so it is set through IOCFG2 inside the radio driver.
    bool setRfSwitch(bool high);

    // GDO0 is also routed to GPIO15. In asynchronous serial TX mode the CC1101 samples
    // this pin directly, so raw OOK captures do not need the packet FIFO.
    bool setGdo0(bool high, std::string& error);

    static constexpr int kRfSw0Gpio = 14;
    static constexpr int kGdo0Gpio  = 15;

private:
    struct PinState {
        int gpio = -1;
        std::string function;
        std::string output;   // "dh" / "dl" / ""
        std::string pull;     // "pn" / "pu" / "pd" / "--"
        bool valid = false;
    };

    bool snapshotPin(int gpio, PinState& state, std::string& error);
    void restorePin(const PinState& state);
    void closeGpio();

    PinState pin14_;
    PinState pin15_;
    PinState pin26_;
    bool powered_ = false;

    gpiod_chip* chip_ = nullptr;
    gpiod_line_request* rf_sw_request_ = nullptr;
    gpiod_line_request* gdo0_request_ = nullptr;
};

}  // namespace sigil
