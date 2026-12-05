#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace sigil::hal {

class LinuxGpioLine;

class LinuxSpiDevice {
public:
    struct Config {
        std::string path;
        std::uint32_t speed_hz     = 1'000'000;
        std::uint32_t mode         = 0;
        std::uint8_t bits_per_word = 8;
        bool no_kernel_cs          = true;
        // Optional software chip select for Caps that map radio CS to a plain GPIO.
        // A second radio on the same SPI bus can be held deselected for every transfer.
        int cs_gpio                = -1;
        int inactive_peer_cs_gpio  = -1;
    };

    LinuxSpiDevice() = default;
    explicit LinuxSpiDevice(const Config& config);
    ~LinuxSpiDevice();

    LinuxSpiDevice(const LinuxSpiDevice&)            = delete;
    LinuxSpiDevice& operator=(const LinuxSpiDevice&) = delete;
    LinuxSpiDevice(LinuxSpiDevice&&)                 = delete;
    LinuxSpiDevice& operator=(LinuxSpiDevice&&)      = delete;

    void open(const Config& config);
    void close() noexcept;
    bool isOpen() const noexcept;

    void transfer(const std::uint8_t* tx, std::uint8_t* rx, std::size_t size);
    std::uint8_t transfer(std::uint8_t value);
    void write(const std::uint8_t* data, std::size_t size);

    const Config& config() const noexcept;

private:
    int _fd = -1;
    Config _config;
    std::unique_ptr<LinuxGpioLine> _manual_cs;
    std::unique_ptr<LinuxGpioLine> _inactive_peer_cs;
};

}  // namespace sigil::hal
