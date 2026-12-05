#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "hal/linux_gpio_line.hpp"
#include "hal/linux_spi_device.hpp"

namespace sigil {

// nRF24L01+ on the dual-radio Cap. The drawing's ESP32 names are translated to the
// CardputerZero signals at the same physical contacts: CE=BCM26, CSN=BCM23.
// There is no IRQ connection on this Cap, so packet completion is polled from STATUS.
class Nrf24 {
public:
    struct Config {
        std::string spi_path = "/dev/spidev0.1";
        int ce_gpio = 26;
        int cs_gpio = 23;
        int cc1101_cs_gpio = 14;
        uint32_t speed_hz = 1'000'000;
    };

    Nrf24();
    ~Nrf24();
    Nrf24(const Nrf24&) = delete;
    Nrf24& operator=(const Nrf24&) = delete;

    bool open(const Config& config, std::string& error);
    void close();
    bool isOpen() const;

    // Verifies SPI presence with a scratch read/write/readback of SETUP_RETR.
    // CE remains low and every register changed by the probe is restored.
    bool probe(std::string& error);

    bool configureRx(uint8_t channel, int dbm, std::string& error);
    // rate_2mbps=false selects 1 Mbps (needed to try BLE-style 1M GFSK).
    bool configureRxRate(uint8_t channel, int dbm, bool rate_2mbps, std::string& error);
    // rate_kbps is 250, 1000 or 2000 (nRF24L01+ supports all three).
    bool configureRxKbps(uint8_t channel, int dbm, int rate_kbps, std::string& error);
    // Sniffer configuration for an unknown peer: configurable address width, CRC length and
    // fixed payload width. crc_bytes=0 disables the nRF24 CRC so raw PDUs can be captured.
    bool configureSniff(uint8_t channel, int dbm, int rate_kbps, const uint8_t* address,
                        uint8_t address_width, uint8_t crc_bytes, uint8_t payload_width,
                        std::string& error);
    bool configureTx(uint8_t channel, int dbm, std::string& error);
    bool configureTxCustom(uint8_t channel, int dbm, int rate_kbps, const uint8_t* address,
                           uint8_t address_width, uint8_t crc_bytes, std::string& error);
    bool receive(std::vector<uint8_t>& payload, int timeout_ms, std::string& error);
    bool transmit(const std::vector<uint8_t>& payload, std::string& error);
    void powerDown();
    void forceCeLow() { ce_.setValue(false); }

    uint8_t status();
    uint8_t lastRxStatus() const { return last_rx_status_; }
    uint8_t readRegister(uint8_t address);
    void writeRegister(uint8_t address, uint8_t value);

    static uint8_t powerCode(int dbm);
    static int actualPowerDbm(int requested_dbm);

private:
    void command(uint8_t command, const uint8_t* data, uint8_t* response, size_t length);
    void writePayload(const std::vector<uint8_t>& payload);
    bool configure(uint8_t channel, int dbm, bool rx, int rate_kbps, std::string& error);
    bool setCe(bool high, std::string& error);

    hal::LinuxSpiDevice spi_;
    uint8_t last_rx_status_ = 0;
    uint8_t payload_width_ = 16;
    hal::LinuxGpioLine ce_;
    bool opened_ = false;
};

}  // namespace sigil
