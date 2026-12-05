#include "rf/nrf24.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <exception>
#include <thread>

namespace sigil {
namespace {

constexpr uint8_t kRegConfig = 0x00;
constexpr uint8_t kRegEnAa = 0x01;
constexpr uint8_t kRegEnRxAddr = 0x02;
constexpr uint8_t kRegSetupAw = 0x03;
constexpr uint8_t kRegSetupRetr = 0x04;
constexpr uint8_t kRegRfCh = 0x05;
constexpr uint8_t kRegRfSetup = 0x06;
constexpr uint8_t kRegStatus = 0x07;
constexpr uint8_t kRegRxAddrP0 = 0x0A;
constexpr uint8_t kRegTxAddr = 0x10;
constexpr uint8_t kRegRxPwP0 = 0x11;
constexpr uint8_t kRegFifoStatus = 0x17;
constexpr uint8_t kRegDynpd = 0x1C;
constexpr uint8_t kRegFeature = 0x1D;

constexpr uint8_t kCmdRRxPayload = 0x61;
constexpr uint8_t kCmdWTxPayload = 0xA0;
constexpr uint8_t kCmdFlushTx = 0xE1;
constexpr uint8_t kCmdFlushRx = 0xE2;
constexpr uint8_t kCmdNop = 0xFF;

constexpr uint8_t kStatusRxDr = 0x40;
constexpr uint8_t kStatusTxDs = 0x20;
constexpr uint8_t kStatusMaxRt = 0x10;
constexpr std::array<uint8_t, 5> kAddress = {'S', 'G', 'L', '0', '1'};

}  // namespace

Nrf24::Nrf24() : ce_("/dev/gpiochip0", 26, "sigil-nrf24-ce") {}

Nrf24::~Nrf24()
{
    close();
}

bool Nrf24::open(const Config& config, std::string& error)
{
    close();
    try {
        if (config.ce_gpio != 26) {
            error = "this dual-radio Cap maps nRF24 CE to BCM26";
            return false;
        }
        ce_.requestOutput(false);

        hal::LinuxSpiDevice::Config spi_config;
        spi_config.path = config.spi_path;
        spi_config.speed_hz = config.speed_hz;
        spi_config.mode = 0;
        spi_config.no_kernel_cs = true;
        spi_config.cs_gpio = config.cs_gpio;
        spi_config.inactive_peer_cs_gpio = config.cc1101_cs_gpio;
        spi_.open(spi_config);
        opened_ = true;
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        close();
        return false;
    }
}

void Nrf24::close()
{
    if (opened_) {
        try {
            powerDown();
        } catch (...) {
        }
    }
    opened_ = false;
    spi_.close();
    ce_.release();
}

bool Nrf24::isOpen() const
{
    return opened_ && spi_.isOpen();
}

void Nrf24::command(uint8_t value, const uint8_t* data, uint8_t* response, size_t length)
{
    std::vector<uint8_t> tx(length + 1, 0x00);
    std::vector<uint8_t> rx(length + 1, 0x00);
    tx[0] = value;
    if (data && length) std::memcpy(tx.data() + 1, data, length);
    spi_.transfer(tx.data(), rx.data(), tx.size());
    if (response && length) std::memcpy(response, rx.data() + 1, length);
}

uint8_t Nrf24::readRegister(uint8_t address)
{
    uint8_t value = 0;
    command(address & 0x1F, nullptr, &value, 1);
    return value;
}

void Nrf24::writeRegister(uint8_t address, uint8_t value)
{
    command(static_cast<uint8_t>(0x20 | (address & 0x1F)), &value, nullptr, 1);
}

uint8_t Nrf24::status()
{
    // STATUS is returned on MISO while NOP is shifted in. Use two bytes: single-byte
    // transfers on this software-CS path occasionally sample MISO before the nRF24 drives it.
    uint8_t tx[2] = {kCmdNop, kCmdNop};
    uint8_t rx[2] = {0, 0};
    spi_.transfer(tx, rx, 2);
    return rx[0];
}

bool Nrf24::probe(std::string& error)
{
    if (!isOpen()) {
        error = "nRF24 SPI is not open";
        return false;
    }
    try {
        const uint8_t original = readRegister(kRegSetupRetr);
        writeRegister(kRegSetupRetr, 0x5A);
        const uint8_t first = readRegister(kRegSetupRetr);
        writeRegister(kRegSetupRetr, 0xA5);
        const uint8_t second = readRegister(kRegSetupRetr);
        writeRegister(kRegSetupRetr, original);

        const std::array<uint8_t, 8> identity = {
            readRegister(kRegConfig), readRegister(kRegEnAa), readRegister(kRegEnRxAddr),
            readRegister(kRegSetupAw), readRegister(kRegSetupRetr), readRegister(kRegRfCh),
            readRegister(kRegRfSetup), readRegister(kRegStatus),
        };
        const bool uniform = std::all_of(identity.begin() + 1, identity.end(),
                                         [&](uint8_t value) { return value == identity.front(); });
        const bool sane = identity[3] <= 3 && identity[5] <= 125 && identity[7] != 0xFF;
        if (first != 0x5A || second != 0xA5 || uniform || !sane) {
            error = "nRF24 register readback mismatch";
            return false;
        }
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

uint8_t Nrf24::powerCode(int dbm)
{
    if (dbm <= -15) return 0x00;  // -18 dBm
    if (dbm <= -9) return 0x02;   // -12 dBm
    if (dbm <= -3) return 0x04;   // -6 dBm
    return 0x06;                  // 0 dBm; never enable a higher setting
}

int Nrf24::actualPowerDbm(int requested_dbm)
{
    static constexpr int levels[] = {-18, -12, -6, 0};
    return levels[powerCode(requested_dbm) >> 1];
}

bool Nrf24::setCe(bool high, std::string& error)
{
    try {
        ce_.setValue(high);
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

bool Nrf24::configure(uint8_t channel, int dbm, bool rx, int rate_kbps, std::string& error)
{
    if (!isOpen()) {
        error = "nRF24 SPI is not open";
        return false;
    }
    if (channel > 125) {
        error = "nRF24 channel must be in 0..125";
        return false;
    }
    try {
        if (!setCe(false, error)) return false;
        writeRegister(kRegConfig, 0x0C);  // CRC enabled, two-byte CRC, power down while configuring
        writeRegister(kRegEnAa, 0x00);    // raw point-to-point packets, no ShockBurst acknowledgement
        writeRegister(kRegEnRxAddr, 0x01);
        writeRegister(kRegSetupAw, 0x03);
        writeRegister(kRegSetupRetr, 0x00);
        writeRegister(kRegRfCh, channel);
        const uint8_t rate_bits = rate_kbps == 250 ? 0x20 : (rate_kbps == 2000 ? 0x08 : 0x00);
        writeRegister(kRegRfSetup, static_cast<uint8_t>(rate_bits | powerCode(dbm)));
        writeRegister(kRegRxPwP0, 16);
        payload_width_ = 16;
        writeRegister(kRegDynpd, 0x00);
        writeRegister(kRegFeature, 0x00);
        command(kRegTxAddr | 0x20, kAddress.data(), nullptr, kAddress.size());
        command(kRegRxAddrP0 | 0x20, kAddress.data(), nullptr, kAddress.size());
        writeRegister(kRegStatus, kStatusRxDr | kStatusTxDs | kStatusMaxRt);
        command(kCmdFlushTx, nullptr, nullptr, 0);
        command(kCmdFlushRx, nullptr, nullptr, 0);
        writeRegister(kRegConfig, rx ? 0x0F : 0x0E);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        if (rx && !setCe(true, error)) return false;
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

bool Nrf24::configureRx(uint8_t channel, int dbm, std::string& error)
{
    return configure(channel, dbm, true, 2000, error);
}

bool Nrf24::configureRxRate(uint8_t channel, int dbm, bool rate_2mbps, std::string& error)
{
    return configure(channel, dbm, true, rate_2mbps ? 2000 : 1000, error);
}

bool Nrf24::configureRxKbps(uint8_t channel, int dbm, int rate_kbps, std::string& error)
{
    return configure(channel, dbm, true, rate_kbps, error);
}

bool Nrf24::configureSniff(uint8_t channel, int dbm, int rate_kbps, const uint8_t* address,
                           uint8_t address_width, uint8_t crc_bytes, uint8_t payload_width,
                           std::string& error)
{
    if (!isOpen()) {
        error = "nRF24 SPI is not open";
        return false;
    }
    if (channel > 125) {
        error = "nRF24 channel must be in 0..125";
        return false;
    }
    if (address_width < 2 || address_width > 5) {
        // Width 2 is the promiscuous trick used by the open-source nRF24 sniffers:
        // SETUP_AW=0 makes the chip match only the upper two address bytes and return the
        // remaining address bytes as the start of the 32-byte payload.
        error = "nRF24 address width must be 2..5 bytes";
        return false;
    }
    if (crc_bytes > 2) {
        error = "nRF24 CRC width must be 0, 1 or 2 bytes";
        return false;
    }
    if (payload_width < 1 || payload_width > 32) {
        error = "nRF24 payload width must be 1..32 bytes";
        return false;
    }
    try {
        if (!setCe(false, error)) return false;
        writeRegister(kRegConfig, 0x0C);  // power down while reconfiguring
        writeRegister(kRegEnAa, 0x00);
        writeRegister(kRegEnRxAddr, 0x01);
        writeRegister(kRegSetupAw, static_cast<uint8_t>(address_width - 2));
        writeRegister(kRegSetupRetr, 0x00);
        writeRegister(kRegRfCh, channel);
        const uint8_t rate_bits = rate_kbps == 250 ? 0x20 : (rate_kbps == 2000 ? 0x08 : 0x00);
        writeRegister(kRegRfSetup, static_cast<uint8_t>(rate_bits | powerCode(dbm)));
        writeRegister(kRegRxPwP0, payload_width);
        writeRegister(kRegDynpd, 0x00);
        writeRegister(kRegFeature, 0x00);
        command(static_cast<uint8_t>(kRegTxAddr | 0x20), address, nullptr, address_width);
        command(static_cast<uint8_t>(kRegRxAddrP0 | 0x20), address, nullptr, address_width);
        writeRegister(kRegStatus, kStatusRxDr | kStatusTxDs | kStatusMaxRt);
        command(kCmdFlushTx, nullptr, nullptr, 0);
        command(kCmdFlushRx, nullptr, nullptr, 0);
        uint8_t config = 0x03;  // PWR_UP | PRIM_RX, no CRC
        if (crc_bytes == 2) config |= 0x0C;       // EN_CRC | CRCO
        else if (crc_bytes == 1) config |= 0x08;  // EN_CRC, one-byte CRC
        writeRegister(kRegConfig, config);
        payload_width_ = payload_width;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return setCe(true, error);
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

bool Nrf24::configureTxCustom(uint8_t channel, int dbm, int rate_kbps, const uint8_t* address,
                              uint8_t address_width, uint8_t crc_bytes, std::string& error)
{
    if (!isOpen()) {
        error = "nRF24 SPI is not open";
        return false;
    }
    if (address_width < 2 || address_width > 5) {
        error = "nRF24 address width must be 2..5 bytes";
        return false;
    }
    try {
        if (!setCe(false, error)) return false;
        writeRegister(kRegConfig, 0x0C);
        writeRegister(kRegEnAa, 0x00);
        writeRegister(kRegEnRxAddr, 0x01);
        writeRegister(kRegSetupAw, static_cast<uint8_t>(address_width - 2));
        writeRegister(kRegSetupRetr, 0x00);
        writeRegister(kRegRfCh, channel);
        const uint8_t rate_bits = rate_kbps == 250 ? 0x20 : (rate_kbps == 2000 ? 0x08 : 0x00);
        writeRegister(kRegRfSetup, static_cast<uint8_t>(rate_bits | powerCode(dbm)));
        writeRegister(kRegFeature, 0x00);
        command(static_cast<uint8_t>(kRegTxAddr | 0x20), address, nullptr, address_width);
        command(static_cast<uint8_t>(kRegRxAddrP0 | 0x20), address, nullptr, address_width);
        writeRegister(kRegStatus, kStatusRxDr | kStatusTxDs | kStatusMaxRt);
        command(kCmdFlushTx, nullptr, nullptr, 0);
        command(kCmdFlushRx, nullptr, nullptr, 0);
        uint8_t config = 0x02;  // PWR_UP, TX mode
        if (crc_bytes == 2) config |= 0x0C;
        else if (crc_bytes == 1) config |= 0x08;
        writeRegister(kRegConfig, config);
        payload_width_ = 32;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

bool Nrf24::configureTx(uint8_t channel, int dbm, std::string& error)
{
    return configure(channel, dbm, false, 2000, error);
}

bool Nrf24::receive(std::vector<uint8_t>& payload, int timeout_ms, std::string& error)
{
    payload.clear();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    try {
        while (std::chrono::steady_clock::now() < deadline) {
            const uint8_t current = status();
            if (current & kStatusRxDr) {
                last_rx_status_ = current;
                // Cheap clones on this Cap occasionally return a glitched STATUS with RX_DR
                // and every error flag set while the RX FIFO is empty. Require a FIFO entry
                // before consuming a packet so noise cannot masquerade as a reception.
                if (readRegister(kRegFifoStatus) & 0x01) {
                    writeRegister(kRegStatus, kStatusRxDr);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
                payload.resize(payload_width_);
                command(kCmdRRxPayload, nullptr, payload.data(), payload.size());
                writeRegister(kRegStatus, kStatusRxDr);
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}

void Nrf24::writePayload(const std::vector<uint8_t>& payload)
{
    command(kCmdWTxPayload, payload.data(), nullptr, payload.size());
}

bool Nrf24::transmit(const std::vector<uint8_t>& payload, std::string& error)
{
    if (!isOpen()) {
        error = "nRF24 SPI is not open";
        return false;
    }
    if (payload.empty() || payload.size() > 32) {
        error = "nRF24 payload must contain 1..32 bytes";
        return false;
    }
    try {
        if (!setCe(false, error)) return false;
        writeRegister(kRegStatus, kStatusRxDr | kStatusTxDs | kStatusMaxRt);
        command(kCmdFlushTx, nullptr, nullptr, 0);
        writePayload(payload);
        if (!setCe(true, error)) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(25));
        if (!setCe(false, error)) return false;

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
        while (std::chrono::steady_clock::now() < deadline) {
            const uint8_t current = status();
            if (current & kStatusTxDs) {
                // Auto-ACK is disabled, so MAX_RT is meaningless here. Require TX_DS on two
                // consecutive reads to reject the occasional glitched STATUS byte.
                if (status() & kStatusTxDs) {
                    writeRegister(kRegStatus, kStatusTxDs);
                    return true;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        error = "nRF24 TX completion timeout";
        return false;
    } catch (const std::exception& exception) {
        (void)setCe(false, error);
        error = exception.what();
        return false;
    }
}

void Nrf24::powerDown()
{
    ce_.setValue(false);
    const uint8_t config = readRegister(kRegConfig);
    writeRegister(kRegConfig, static_cast<uint8_t>(config & ~0x02));
}

}  // namespace sigil
