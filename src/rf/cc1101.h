#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/cap_hw.h"
#include "core/pulse.h"
#include "hal/linux_gpio_line.hpp"

namespace sigil {

struct Band {
    const char* name;
    float mhz;
    bool sw0;    // RF_SW0 (GPIO14)
    bool sw1;    // RF_SW1 (module-internal, driven by GDO2 through IOCFG2)
};

// Truth table from the schematic (page 3): (SW0,SW1) = (0,1) 315, (1,0) 433, (1,1) 868/915.
extern const Band kBands[4];

// Minimal CC1101 driver over spidev: band switching and OOK asynchronous serial I/O through
// GDO0. Raw replay drives GDO0 directly from GPIO15, bypassing the packet FIFO; this follows
// the direct asynchronous TX architecture used by RadioLib and Flipper Zero.
class Cc1101 {
public:
    explicit Cc1101(CapHw& hw) : hw_(hw) {}
    ~Cc1101();

    struct Connection {
        std::string path = "/dev/spidev0.1";
        int cs_gpio = -1;               // -1 uses the kernel SPI0 CS1 on the original Cap
        int inactive_nrf_cs_gpio = -1;  // dual Cap: hold nRF24 CSN high while using CC1101
        bool rf_switch = true;          // original Cap has SW0/SW1; dual Cap is fixed 433 MHz
    };

    bool open(const std::string& path, std::string& error);
    bool open(const Connection& connection, std::string& error);
    void close();
    bool isOpen() const { return fd_ >= 0; }

    uint8_t partnum();
    uint8_t version();
    uint8_t marcState();
    void reset();

    bool applyBand(const Band& band, std::string& error);
    void configureOokRx(float bandwidth_khz);
    void configureFskRx(float bitrate_kbps, float deviation_khz, float bandwidth_khz);
    // Packet mode: the chip does bit sync, sync-word detection and CRC itself.
    void configureFskPacketRx(float bitrate_kbps, float deviation_khz, float bandwidth_khz,
                              uint8_t sync_hi, uint8_t sync_lo);
    bool pollPacket(std::vector<uint8_t>& payload, int& rssi_raw, int timeout_ms);
    void configureFskPacketTx(float bitrate_kbps, float deviation_khz, float bandwidth_khz,
                              int dbm, uint8_t sync_hi, uint8_t sync_lo);

    struct PacketConfig {
        float bitrate_kbps = 4.8f;
        float deviation_khz = 5.0f;
        float bandwidth_khz = 58.6f;
        int dbm = -20;
        bool ook = false;          // false = 2-FSK, true = ASK/OOK
        int preamble_bytes = 4;    // 2/3/4/6/8/12/16
        uint16_t sync = 0x12AD;    // 16-bit sync word
        int sync_bits = 16;         // 16 or 32 (32 uses the CC1101 fixed prefix)
        bool fec = false;
        bool crc = true;
        bool whitening = false;
        bool manchester = false;
    };
    bool transmitFskPacket(const std::vector<uint8_t>& payload, std::string& error);
    bool configurePacketRx(const PacketConfig& config, std::string& error);
    bool configurePacketTx(const PacketConfig& config, std::string& error);
    bool transmitPacket(const std::vector<uint8_t>& payload, std::string& error);
    void configureRawTx(int dbm, float tick_us);

    void rxOn();
    void idle();
    double rssiDbm();

    // Replays a captured pulse train via GDO0 asynchronous serial TX (original Cap).
    bool transmit(const std::vector<Pulse>& pulses, float tick_us, std::string& error);

    // SPI FIFO oversampled OOK RX/TX for boards without a GDO0 GPIO route (Dual-Radio Cap).
    std::vector<Pulse> captureOokFifo(std::chrono::milliseconds duration, uint32_t sample_us = 40,
                                      const std::function<bool()>& should_cancel = {},
                                      bool stop_after_burst = false);
    bool transmitOokFifo(const std::vector<Pulse>& pulses, uint32_t sample_us, int dbm,
                         std::string& error);

    void readFifo(size_t length, std::vector<uint8_t>& out);
    void dumpConfig();
    uint8_t readStatus(uint8_t address);
    uint8_t readRegister(uint8_t address);
    void writeRegister(uint8_t address, uint8_t value);
    void strobe(uint8_t command);

private:
    void transfer(const uint8_t* tx, uint8_t* rx, size_t len);
    void writeBurst(uint8_t address, const uint8_t* data, size_t len);
    void setDataRate(float bps);
    void setChannelFilter(float bandwidth_khz);
    void setDeviation(float deviation_khz);
    void setPaTable(int dbm);
    void waitForIdle(int timeout_ms);

    CapHw& hw_;
    int fd_ = -1;
    uint32_t speed_hz_ = 500'000;
    uint32_t fsk_tx_timeout_ms_ = 2000;
    bool rf_switch_ = true;
    std::unique_ptr<hal::LinuxGpioLine> manual_cs_;
    std::unique_ptr<hal::LinuxGpioLine> inactive_nrf_cs_;
};

}  // namespace sigil
