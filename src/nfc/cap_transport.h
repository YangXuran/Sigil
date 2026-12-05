#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>

#include "hal/linux_gpio_line.hpp"
#include "hal/linux_spi_device.hpp"
#include "nfc/st25r3916_driver.hpp"

namespace sigil::nfc {

// Wires the ST25R3916 driver to the Cap's NFC path: /dev/spidev0.2 at 500 kHz in SPI mode 1
// (mode 0 returns bit-shifted garbage from this part) with the interrupt on GPIO23.
class CapNfcTransport : public St25r3916Transport {
public:
    CapNfcTransport();
    ~CapNfcTransport() override;

    void open();

    void transfer(const uint8_t* transmit, uint8_t* receive, std::size_t size) override;
    bool interruptAsserted() const override;
    bool waitForInterrupt(std::chrono::milliseconds timeout, const CancellationToken& cancellation) override;
    void sleepFor(std::chrono::milliseconds duration, const CancellationToken& cancellation) override;

private:
    hal::LinuxSpiDevice spi_;
    hal::LinuxGpioLine irq_;
    bool irq_ready_ = false;
};

}  // namespace sigil::nfc
