#include "nfc/cap_transport.h"

#include <algorithm>
#include <thread>

namespace sigil::nfc {

CapNfcTransport::CapNfcTransport()
    : irq_("/dev/gpiochip0", 23, "sigil-nfc-irq")
{
}

CapNfcTransport::~CapNfcTransport()
{
    spi_.close();
}

void CapNfcTransport::open()
{
    hal::LinuxSpiDevice::Config config;
    config.path         = "/dev/spidev0.2";
    config.speed_hz     = 500'000;
    config.mode         = 1;          // ST25R3916: SPI mode 1
    config.bits_per_word = 8;
    config.no_kernel_cs  = false;     // the overlay gives us a kernel-driven CS2
    spi_.open(config);

    try {
        irq_.requestRisingEdge();
        irq_ready_ = true;
    } catch (...) {
        // The driver can still poll if the interrupt line is unavailable.
        irq_ready_ = false;
    }
}

void CapNfcTransport::transfer(const uint8_t* transmit, uint8_t* receive, std::size_t size)
{
    spi_.transfer(transmit, receive, size);
}

bool CapNfcTransport::interruptAsserted() const
{
    if (!irq_ready_) return false;
    return irq_.value();
}

bool CapNfcTransport::waitForInterrupt(std::chrono::milliseconds timeout, const CancellationToken& cancellation)
{
    if (!irq_ready_) {
        // No interrupt line: fall back to a short sleep so the caller's polling loop still makes
        // progress. The driver checks the status registers itself.
        const auto slice = std::chrono::milliseconds(std::min<int64_t>(timeout.count(), 2));
        std::this_thread::sleep_for(slice);
        cancellation.throwIfCancellationRequested();
        return false;
    }
    const auto result = irq_.waitForRisingEdge(static_cast<int>(timeout.count()), cancellation.nativeFlag());
    if (result == hal::LinuxGpioLine::WaitResult::Cancelled) {
        cancellation.throwIfCancellationRequested();
    }
    return result == hal::LinuxGpioLine::WaitResult::RisingEdge;
}

void CapNfcTransport::sleepFor(std::chrono::milliseconds duration, const CancellationToken& cancellation)
{
    cancellation.throwIfCancellationRequested();
    std::this_thread::sleep_for(duration);
    cancellation.throwIfCancellationRequested();
}

}  // namespace sigil::nfc
