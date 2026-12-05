#include "rf/cc1101.h"

#include <fcntl.h>
#include <linux/spi/spidev.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstring>
#include <thread>

namespace sigil {
namespace {

uint8_t preambleCode(int bytes)
{
    switch (bytes) {
        case 2: return 0;
        case 3: return 1;
        case 4: return 2;
        case 6: return 3;
        case 8: return 4;
        case 12: return 5;
        case 16: return 6;
        default: return 2;
    }
}

// Configuration registers. These offsets are the classic trap: writing 0x0B or 0x17
// "succeeds" but lands in FSCTRL1 / MCSM0, and the band switch then looks dead.
constexpr uint8_t kIocfg2   = 0x00;
constexpr uint8_t kIocfg1   = 0x01;
constexpr uint8_t kIocfg0   = 0x02;
constexpr uint8_t kPktCtrl1 = 0x07;
constexpr uint8_t kPktCtrl0 = 0x08;
constexpr uint8_t kFsCtrl1  = 0x0B;
constexpr uint8_t kFreq2    = 0x0D;
constexpr uint8_t kFreq1    = 0x0E;
constexpr uint8_t kFreq0    = 0x0F;
constexpr uint8_t kMdmCfg4  = 0x10;
constexpr uint8_t kMdmCfg3  = 0x11;
constexpr uint8_t kMdmCfg2  = 0x12;
constexpr uint8_t kMdmCfg1  = 0x13;
constexpr uint8_t kMdmCfg0  = 0x14;
constexpr uint8_t kMcsm2    = 0x16;
constexpr uint8_t kMcsm1    = 0x17;
constexpr uint8_t kMcsm0    = 0x18;
constexpr uint8_t kFrend0   = 0x22;
constexpr uint8_t kPaTable  = 0x3E;

// Status registers (read with the burst bit, 0xC0 | address).
constexpr uint8_t kStatusPartNum  = 0x30;
constexpr uint8_t kStatusVersion  = 0x31;
constexpr uint8_t kStatusRssi     = 0x34;
constexpr uint8_t kStatusMarcState = 0x35;
constexpr uint8_t kStatusTxBytes  = 0x3A;

constexpr uint8_t kStrobeSres = 0x30;
constexpr uint8_t kStrobeScal = 0x33;
constexpr uint8_t kStrobeSrx  = 0x34;
constexpr uint8_t kStrobeStx  = 0x35;
constexpr uint8_t kStrobeFstxon = 0x31;
constexpr uint8_t kStrobeSidle = 0x36;
constexpr uint8_t kStrobeSftx = 0x3B;

constexpr float kXoscHz = 26'000'000.0f;

}  // namespace

const Band kBands[4] = {
    { "315", 315.000f, false, true },
    { "433", 433.920f, true, false },
    { "868", 868.350f, true, true },
    { "915", 915.000f, true, true },
};

Cc1101::~Cc1101()
{
    close();
}

bool Cc1101::open(const std::string& path, std::string& error)
{
    Connection connection;
    connection.path = path;
    return open(connection, error);
}

bool Cc1101::open(const Connection& connection, std::string& error)
{
    close();
    rf_switch_ = connection.rf_switch;
    fd_ = ::open(connection.path.c_str(), O_RDWR);
    if (fd_ < 0) {
        error = "open " + connection.path + ": " + std::strerror(errno);
        return false;
    }
    uint8_t mode = SPI_MODE_0;
    uint8_t bits = 8;
    uint32_t hz  = speed_hz_;
    try {
        if (connection.cs_gpio >= 0) {
            mode |= SPI_NO_CS;
            manual_cs_ = std::make_unique<hal::LinuxGpioLine>(
                "/dev/gpiochip0", static_cast<unsigned int>(connection.cs_gpio), "sigil-cc1101-cs");
            manual_cs_->requestOutput(true);
        }
        if (connection.inactive_nrf_cs_gpio >= 0) {
            inactive_nrf_cs_ = std::make_unique<hal::LinuxGpioLine>(
                "/dev/gpiochip0", static_cast<unsigned int>(connection.inactive_nrf_cs_gpio),
                "sigil-nrf24-cs-idle");
            inactive_nrf_cs_->requestOutput(true);
        }
    } catch (const std::exception& exception) {
        error = exception.what();
        close();
        return false;
    }
    if (ioctl(fd_, SPI_IOC_WR_MODE, &mode) < 0 || ioctl(fd_, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0 ||
        ioctl(fd_, SPI_IOC_WR_MAX_SPEED_HZ, &hz) < 0) {
        error = std::string("spidev setup: ") + std::strerror(errno);
        close();
        return false;
    }
    return true;
}

void Cc1101::close()
{
    manual_cs_.reset();
    inactive_nrf_cs_.reset();
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

void Cc1101::transfer(const uint8_t* tx, uint8_t* rx, size_t len)
{
    if (fd_ < 0) return;
    struct spi_ioc_transfer tr;
    std::memset(&tr, 0, sizeof tr);
    tr.tx_buf        = reinterpret_cast<unsigned long>(tx);
    tr.rx_buf        = reinterpret_cast<unsigned long>(rx);
    tr.len           = static_cast<uint32_t>(len);
    tr.speed_hz      = speed_hz_;
    tr.bits_per_word = 8;
    if (manual_cs_) manual_cs_->setValue(false);
    try {
        ioctl(fd_, SPI_IOC_MESSAGE(1), &tr);
        if (manual_cs_) manual_cs_->setValue(true);
    } catch (...) {
        if (manual_cs_) {
            try {
                manual_cs_->setValue(true);
            } catch (...) {
            }
        }
        throw;
    }
}

uint8_t Cc1101::readStatus(uint8_t address)
{
    uint8_t tx[2] = { static_cast<uint8_t>(0xC0 | (address & 0x3F)), 0 };
    uint8_t rx[2] = { 0, 0 };
    transfer(tx, rx, 2);
    return rx[1];
}

void Cc1101::readFifo(size_t length, std::vector<uint8_t>& out)
{
    out.clear();
    if (length == 0) return;
    std::vector<uint8_t> tx(length + 1, 0);
    tx[0] = 0xFF;                            // burst read of the RX FIFO
    std::vector<uint8_t> rx(length + 1, 0);
    transfer(tx.data(), rx.data(), tx.size());
    out.assign(rx.begin() + 1, rx.end());
}

uint8_t Cc1101::readRegister(uint8_t address)
{
    uint8_t tx[2] = { static_cast<uint8_t>(0x80 | (address & 0x3F)), 0 };
    uint8_t rx[2] = { 0, 0 };
    transfer(tx, rx, 2);
    return rx[1];
}

void Cc1101::writeRegister(uint8_t address, uint8_t value)
{
    uint8_t tx[2] = { static_cast<uint8_t>(address & 0x3F), value };
    uint8_t rx[2] = { 0, 0 };
    transfer(tx, rx, 2);
}

void Cc1101::writeBurst(uint8_t address, const uint8_t* data, size_t len)
{
    if (len == 0) return;
    std::vector<uint8_t> tx;
    tx.reserve(len + 1);
    tx.push_back(static_cast<uint8_t>(0x40 | (address & 0x3F)));
    tx.insert(tx.end(), data, data + len);
    std::vector<uint8_t> rx(tx.size(), 0);
    transfer(tx.data(), rx.data(), tx.size());
}

void Cc1101::strobe(uint8_t command)
{
    uint8_t tx[1] = { command };
    uint8_t rx[1] = { 0 };
    transfer(tx, rx, 1);
}

uint8_t Cc1101::partnum()
{
    return readStatus(kStatusPartNum);
}

uint8_t Cc1101::version()
{
    return readStatus(kStatusVersion);
}

uint8_t Cc1101::marcState()
{
    return readStatus(kStatusMarcState) & 0x1F;
}

void Cc1101::reset()
{
    // CC1101 manual reset sequence (datasheet 19.1.2): CSn low/high, hold CSn high >= 40 us,
    // pull CSn low, wait for CHIP_RDYn, then SRES. A bare SRES strobe can leave the chip in a
    // non-IDLE state on this board, making later MCSM1/TX configuration writes ineffective.
    if (manual_cs_) {
        manual_cs_->setValue(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        manual_cs_->setValue(true);
        std::this_thread::sleep_for(std::chrono::microseconds(100));
        manual_cs_->setValue(false);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    strobe(kStrobeSres);
    if (manual_cs_) manual_cs_->setValue(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
}

void Cc1101::waitForIdle(int timeout_ms)
{
    for (int waited = 0; waited < timeout_ms; waited += 2) {
        if (marcState() == 0x01) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void Cc1101::setDataRate(float bps)
{
    // rate = (256 + M) * 2^E * XOSC / 2^28
    int best_e = 0;
    int best_m = 0;
    float best_error = 1e9f;
    for (int e = 0; e <= 15; ++e) {
        const float ideal = bps * 268435456.0f / (kXoscHz * static_cast<float>(1 << e)) - 256.0f;
        if (ideal < 0.0f || ideal > 255.0f) continue;
        const float m     = std::round(ideal);
        const float rate  = (256.0f + m) * static_cast<float>(1 << e) * kXoscHz / 268435456.0f;
        const float error = std::fabs(rate - bps);
        if (error < best_error) {
            best_error = error;
            best_e     = e;
            best_m     = static_cast<int>(m);
        }
    }
    writeRegister(kMdmCfg4, static_cast<uint8_t>((readRegister(kMdmCfg4) & 0xF0) | (best_e & 0x0F)));
    writeRegister(kMdmCfg3, static_cast<uint8_t>(best_m));
}

void Cc1101::setChannelFilter(float bandwidth_khz)
{
    // BW = XOSC / (8 * (4 + M) * 2^E)
    int best_e = 0;
    int best_m = 0;
    float best_error = 1e18f;
    for (int e = 0; e <= 3; ++e) {
        for (int m = 0; m <= 3; ++m) {
            const float bw = kXoscHz / (8.0f * (4.0f + static_cast<float>(m)) *
                                        static_cast<float>(1 << e)) / 1000.0f;
            const float error = std::fabs(bw - bandwidth_khz);
            if (error < best_error) {
                best_error = error;
                best_e     = e;
                best_m     = m;
            }
        }
    }
    const uint8_t value = static_cast<uint8_t>((best_e << 6) | (best_m << 4) |
                                               (readRegister(kMdmCfg4) & 0x0F));
    writeRegister(kMdmCfg4, value);
}

void Cc1101::setPaTable(int dbm)
{
    // Values and hard-keyed ASK layout follow RadioLib CC1101::setOutputPower and
    // SmartRC setPA: PATABLE[0] is off, PATABLE[1] is the selected on level.
    // Keep this test tool at or below 0 dBm; PA codes are frequency-band dependent.
    if (dbm > 0) dbm = 0;
    if (dbm < -30) dbm = -30;
    static constexpr int kLevels[8] = { -30, -20, -15, -10, 0, 5, 7, 10 };
    static constexpr uint8_t kCodes[4][8] = {
        { 0x12, 0x0D, 0x1C, 0x34, 0x51, 0x85, 0xCB, 0xC2 },  // 315 MHz
        { 0x12, 0x0E, 0x1D, 0x34, 0x60, 0x84, 0xC8, 0xC0 },  // 433 MHz
        { 0x03, 0x0F, 0x1E, 0x27, 0x50, 0x81, 0xCB, 0xC2 },  // 868 MHz
        { 0x03, 0x0E, 0x1E, 0x27, 0x8E, 0xCD, 0xC7, 0xC0 },  // 915 MHz
    };
    const uint32_t frf = (static_cast<uint32_t>(readRegister(kFreq2)) << 16) |
                         (static_cast<uint32_t>(readRegister(kFreq1)) << 8) | readRegister(kFreq0);
    const float mhz = frf * 26.0f / 65536.0f;
    const int band = mhz < 374.0f ? 0 : (mhz < 650.5f ? 1 : (mhz < 891.5f ? 2 : 3));
    uint8_t code = kCodes[band][4];
    for (int i = 0; i < 8; ++i) {
        if (dbm <= kLevels[i]) {
            code = kCodes[band][i];
            break;
        }
    }
    // FSK uses PATABLE[0]; OOK uses PATABLE[0]=off, PATABLE[1]=on. Match the mature
    // RadioLib flow: write a single PATABLE entry for FSK instead of an 8-byte burst.
    const uint8_t mod = (readRegister(kMdmCfg2) >> 4) & 0x07;
    if (mod == 0x03) { // ASK/OOK: PATABLE[0]=off, PATABLE[1]=on
        const uint8_t table[2] = {0x00, code};
        writeBurst(kPaTable, table, 2);
        writeRegister(kFrend0, 0x11);
    } else {
        writeRegister(kPaTable, code);
        writeRegister(kFrend0, 0x10);   // PA_POWER = 0 -> PATABLE[0] for FSK
    }
}

bool Cc1101::applyBand(const Band& band, std::string& error)
{
    if (fd_ < 0) {
        error = "radio is not open";
        return false;
    }
    if (band.mhz < 300.0f || (band.mhz > 348.0f && band.mhz < 387.0f) || band.mhz > 928.0f) {
        error = "frequency outside the CC1101 range";
        return false;
    }
    strobe(kStrobeSidle);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));

    const uint32_t frf = static_cast<uint32_t>(band.mhz * 65536.0f / 26.0f + 0.5f);
    writeRegister(kFreq2, static_cast<uint8_t>((frf >> 16) & 0xFF));
    writeRegister(kFreq1, static_cast<uint8_t>((frf >> 8) & 0xFF));
    writeRegister(kFreq0, static_cast<uint8_t>(frf & 0xFF));

    if (rf_switch_) {
        if (!hw_.setRfSwitch(band.sw0)) {
            error = "cannot drive RF_SW0 (GPIO14)";
            return false;
        }
        // Original Cap: RF_SW1 is wired to GDO2. The dual-radio Cap has no such switch.
        writeRegister(kIocfg2, band.sw1 ? 0x6F : 0x2F);
    } else {
        writeRegister(kIocfg2, 0x2E);  // GDO2 high impedance on the fixed-433 dual-radio Cap
    }

    strobe(kStrobeSidle);
    strobe(kStrobeScal);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return true;
}

void Cc1101::configureOokRx(float bandwidth_khz)
{
    strobe(kStrobeSidle);
    writeRegister(kIocfg1, 0x2E);                    // high-Z (shared with SO)
    writeRegister(kIocfg0, 0x0D);                    // GDO0 = serial data output (async)
    writeRegister(kPktCtrl1, 0x00);
    writeRegister(kPktCtrl0, 0x32);                  // async serial, infinite, no CRC/whitening
    writeRegister(kMdmCfg2, 0x30);                   // ASK/OOK, no preamble, no sync
    writeRegister(kMdmCfg1, 0x22);
    writeRegister(kMdmCfg0, 0xF8);
    writeRegister(kFsCtrl1, 0x06);
    setChannelFilter(bandwidth_khz);
    setDataRate(4800.0f);
    writeRegister(kMcsm1, 0x00);                     // TXOFF/RXOFF -> IDLE
    writeRegister(kMcsm0, 0x18);
}

void Cc1101::setDeviation(float deviation_khz)
{
    // DEVIATN: deviation = XOSC / 2^17 * (8 + M) * 2^E
    int best_e = 0, best_m = 0;
    float best_error = 1e18f;
    for (int e = 0; e <= 7; ++e) {
        const float ideal = deviation_khz * 1000.0f * 131072.0f / kXoscHz / static_cast<float>(1 << e) - 8.0f;
        if (ideal < 0.0f || ideal > 7.0f) continue;
        const float m     = std::round(ideal);
        const float value = (8.0f + m) * static_cast<float>(1 << e) * kXoscHz / 131072.0f;
        const float error = std::fabs(value - deviation_khz * 1000.0f);
        if (error < best_error) {
            best_error = error;
            best_e     = e;
            best_m     = static_cast<int>(m);
        }
    }
    writeRegister(0x15, static_cast<uint8_t>((best_e << 4) | (best_m & 0x07)));
}

// 2-FSK receive for a known counterpart (SX1268 etc.): the demodulator still delivers NRZ on
// GDO0 in async mode, so the same edge capture and a bit-rate slicer decode the packet.
void Cc1101::configureFskRx(float bitrate_kbps, float deviation_khz, float bandwidth_khz)
{
    strobe(kStrobeSidle);
    writeRegister(kIocfg1, 0x2E);
    writeRegister(kIocfg0, 0x0D);
    writeRegister(kPktCtrl1, 0x00);
    writeRegister(kPktCtrl0, 0x32);
    writeRegister(kMdmCfg2, 0x00);          // MOD_FORMAT = 2-FSK, no preamble/sync
    writeRegister(kMdmCfg1, 0x22);
    writeRegister(kMdmCfg0, 0xF8);
    writeRegister(kFsCtrl1, 0x06);
    setChannelFilter(bandwidth_khz);
    setDataRate(bitrate_kbps * 1000.0f);
    setDeviation(deviation_khz);
    writeRegister(kMcsm1, 0x00);
    writeRegister(kMcsm0, 0x18);
    setPaTable(-20);
    writeRegister(kPktCtrl0, 0x32);
}

void Cc1101::configureFskPacketRx(float bitrate_kbps, float deviation_khz, float bandwidth_khz,
                                  uint8_t sync_hi, uint8_t sync_lo)
{
    strobe(kStrobeSidle);
    writeRegister(kIocfg1, 0x2E);
    writeRegister(kIocfg0, 0x06);            // GDO0 asserts on sync
    writeRegister(kPktCtrl1, 0x04);          // append RSSI + LQI, no address check
    writeRegister(kPktCtrl0, 0x05);          // variable length, CRC on, no whitening
    writeRegister(0x04, sync_hi);            // SYNC1
    writeRegister(0x05, sync_lo);            // SYNC0
    writeRegister(0x06, 0x3D);               // maximum safe payload: 61 bytes               // maximum variable payload accepted by pollPacket
    writeRegister(kMdmCfg2, 0x01);           // 2-FSK, tolerate one error in the 16-bit sync word
    writeRegister(kMdmCfg1, 0x22);           // 4-byte preamble, no FEC or Manchester
    writeRegister(kMdmCfg0, 0xF8);
    writeRegister(kFsCtrl1, 0x06);
    setChannelFilter(bandwidth_khz);
    setDataRate(bitrate_kbps * 1000.0f);
    setDeviation(deviation_khz);
    writeRegister(kMcsm1, 0x0C);             // RXOFF_MODE = RX: continue receiving after a packet
    writeRegister(kMcsm0, 0x18);
    setPaTable(-20);
    strobe(kStrobeSftx);
    strobe(0x3A);                            // SFRX: flush RX FIFO
}

void Cc1101::configureFskPacketTx(float bitrate_kbps, float deviation_khz, float bandwidth_khz,
                                  int dbm, uint8_t sync_hi, uint8_t sync_lo)
{
    strobe(kStrobeSidle);
    writeRegister(kIocfg1, 0x2E);
    writeRegister(kIocfg0, 0x06);            // sync word sent / packet sent
    writeRegister(kPktCtrl1, 0x04);
    writeRegister(kPktCtrl0, 0x05);          // variable length, hardware CRC, no whitening
    writeRegister(0x04, sync_hi);
    writeRegister(0x05, sync_lo);
    writeRegister(0x06, 0x3D);               // maximum safe payload: 61 bytes
    writeRegister(kMdmCfg2, 0x02);           // 2-FSK, 16-bit sync, no Manchester
    writeRegister(kMdmCfg1, 0x22);           // 4-byte preamble, matching the EoRa receiver
    writeRegister(kMdmCfg0, 0xF8);
    writeRegister(kFsCtrl1, 0x06);
    setChannelFilter(bandwidth_khz);
    setDataRate(bitrate_kbps * 1000.0f);
    setDeviation(deviation_khz);
    // Keep MCSM1 at its reset/default value; RadioLib's mature TX path does not program it.
    writeRegister(kMcsm0, 0x18);
    setPaTable(dbm);
    // Official M5Stack Cap-CC1101-SubG-Chat 868 MHz low-rate register profile.
    const uint32_t frf_now = (static_cast<uint32_t>(readRegister(kFreq2)) << 16) |
                             (static_cast<uint32_t>(readRegister(kFreq1)) << 8) | readRegister(kFreq0);
    const float mhz_now = frf_now * 26.0f / 65536.0f;
    if (mhz_now > 860.0f && mhz_now < 920.0f) {
        writeRegister(0x00, 0x6F); // IOCFG2 RF_SW1 high on GDO2
        writeRegister(0x01, 0x2E);
        writeRegister(0x02, 0x2E); // IOCFG0 high-Z until TX
        writeRegister(0x03, 0x07); // FIFOTHR TX33/RX32
        writeRegister(0x04, 0x12); // SYNC1
        writeRegister(0x05, 0xAD); // SYNC0
        writeRegister(0x06, 0xFF); // variable max
        writeRegister(0x07, 0x64); // PQT3 + append status
        writeRegister(0x08, 0x05); // variable + CRC
        writeRegister(0x0A, 0x00);
        writeRegister(0x0B, 0x0F); // FSCTRL1 IF
        writeRegister(0x0C, 0x00);
        writeRegister(0x10, 0xF6);
        writeRegister(0x11, 0x83);
        writeRegister(0x12, 0x02);
        writeRegister(0x13, 0x02);
        writeRegister(0x14, 0xF8);
        writeRegister(0x15, 0x40);
        writeRegister(0x16, 0x07);
        writeRegister(0x17, 0x30);
        writeRegister(0x18, 0x14);
        writeRegister(0x19, 0x76);
        writeRegister(0x1A, 0x6C);
        writeRegister(0x1B, 0x03);
        writeRegister(0x1C, 0x40);
        writeRegister(0x1D, 0x91);
        writeRegister(0x1E, 0x87);
        writeRegister(0x1F, 0x6B);
        writeRegister(0x20, 0xF8);
        writeRegister(0x21, 0x56);
        writeRegister(0x22, 0x10);
        writeRegister(0x23, 0xA9);
        writeRegister(0x24, 0x0A);
        writeRegister(0x25, 0x20);
        writeRegister(0x26, 0x0D);
        writeRegister(0x27, 0x41);
        writeRegister(0x28, 0x00);
        writeRegister(0x29, 0x59);
        writeRegister(0x2A, 0x7F);
        writeRegister(0x2B, 0x3F);
        writeRegister(0x2C, 0x88);
        writeRegister(0x2D, 0x31);
        writeRegister(0x2E, 0x0B);
        writeRegister(0x3E, 0xC2); // PATABLE
    }
    const double packet_bits = 32.0 + 16.0 + (1.0 + 61.0 + 2.0) * 8.0;
    fsk_tx_timeout_ms_ = static_cast<uint32_t>(std::max(200.0, 100.0 + 3000.0 * packet_bits /
                                                     (static_cast<double>(bitrate_kbps) * 1000.0)));
}

bool Cc1101::configurePacketRx(const PacketConfig& config, std::string& error)
{
    if (fd_ < 0) {
        error = "radio is not open";
        return false;
    }
    strobe(kStrobeSidle);
    writeRegister(kIocfg1, 0x2E);
    writeRegister(kIocfg0, 0x06);
    writeRegister(kPktCtrl1, 0x04);
    uint8_t pkt = 0x01; // variable length
    if (config.crc) pkt |= 0x04;
    if (config.whitening) pkt |= 0x40;
    writeRegister(kPktCtrl0, pkt);
    writeRegister(0x04, static_cast<uint8_t>((config.sync >> 8) & 0xFF));
    writeRegister(0x05, static_cast<uint8_t>(config.sync & 0xFF));
    writeRegister(0x06, 0x3D);
    const uint8_t mod = config.ook ? 0x30 : 0x00;
    const uint8_t sync_mode = config.sync_bits == 32 ? 0x03 : 0x01;
    writeRegister(kMdmCfg2, static_cast<uint8_t>(mod | sync_mode | (config.manchester ? 0x08 : 0)));
    const uint8_t fec = config.fec ? 0x80 : 0x00;
    writeRegister(kMdmCfg1, static_cast<uint8_t>(fec | (preambleCode(config.preamble_bytes) << 4) | 0x02));
    writeRegister(kMdmCfg0, 0xF8);
    writeRegister(kFsCtrl1, 0x06);
    setChannelFilter(config.bandwidth_khz);
    setDataRate(config.bitrate_kbps * 1000.0f);
    setDeviation(config.deviation_khz);
    writeRegister(kMcsm1, 0x0C); // RXOFF_MODE = RX (CLI fskp path works with this)
    writeRegister(kMcsm0, 0x18);
    setPaTable(-20);
    const uint32_t frf_now = (static_cast<uint32_t>(readRegister(kFreq2)) << 16) |
                             (static_cast<uint32_t>(readRegister(kFreq1)) << 8) | readRegister(kFreq0);
    const float mhz_now = frf_now * 26.0f / 65536.0f;
    if (mhz_now > 860.0f && mhz_now < 920.0f) {
        writeRegister(0x00, 0x6F);
        writeRegister(0x01, 0x2E);
        writeRegister(0x02, 0x01); // GDO0 RX FIFO full/packet end
        writeRegister(0x03, 0x07);
        writeRegister(0x04, 0x12);
        writeRegister(0x05, 0xAD);
        writeRegister(0x06, 0xFF);
        writeRegister(0x07, 0x64);
        writeRegister(0x08, 0x05);
        writeRegister(0x0A, 0x00);
        writeRegister(0x0B, 0x0F);
        writeRegister(0x0C, 0x00);
        writeRegister(0x10, 0xF6);
        writeRegister(0x11, 0x83);
        writeRegister(0x12, 0x02);
        writeRegister(0x13, 0x02);
        writeRegister(0x14, 0xF8);
        writeRegister(0x15, 0x40);
        writeRegister(0x16, 0x07);
        writeRegister(0x17, 0x0C);
        writeRegister(0x18, 0x14);
        writeRegister(0x19, 0x76);
        writeRegister(0x1A, 0x6C);
        writeRegister(0x1B, 0x03);
        writeRegister(0x1C, 0x40);
        writeRegister(0x1D, 0x91);
        writeRegister(0x1E, 0x87);
        writeRegister(0x1F, 0x6B);
        writeRegister(0x20, 0xF8);
        writeRegister(0x21, 0x56);
        writeRegister(0x22, 0x10);
        writeRegister(0x23, 0xA9);
        writeRegister(0x24, 0x0A);
        writeRegister(0x25, 0x20);
        writeRegister(0x26, 0x0D);
        writeRegister(0x27, 0x41);
        writeRegister(0x28, 0x00);
        writeRegister(0x29, 0x59);
        writeRegister(0x2A, 0x7F);
        writeRegister(0x2B, 0x3F);
        writeRegister(0x2C, 0x88);
        writeRegister(0x2D, 0x31);
        writeRegister(0x2E, 0x0B);
        writeRegister(0x3E, 0xC2);
    }
    strobe(0x3A); // SFRX
    return true;
}

bool Cc1101::configurePacketTx(const PacketConfig& config, std::string& error)
{
    if (fd_ < 0) {
        error = "radio is not open";
        return false;
    }
    strobe(kStrobeSidle);
    writeRegister(kIocfg1, 0x2E);
    writeRegister(kIocfg0, 0x06);
    writeRegister(kPktCtrl1, 0x04);
    uint8_t pkt = 0x01;
    if (config.crc) pkt |= 0x04;
    if (config.whitening) pkt |= 0x40;
    writeRegister(kPktCtrl0, pkt);
    writeRegister(0x04, static_cast<uint8_t>((config.sync >> 8) & 0xFF));
    writeRegister(0x05, static_cast<uint8_t>(config.sync & 0xFF));
    writeRegister(0x06, 0x3D);
    const uint8_t mod = config.ook ? 0x30 : 0x00;
    const uint8_t sync_mode = config.sync_bits == 32 ? 0x04 : 0x02;
    writeRegister(kMdmCfg2, static_cast<uint8_t>(mod | sync_mode | (config.manchester ? 0x08 : 0)));
    const uint8_t fec = config.fec ? 0x80 : 0x00;
    writeRegister(kMdmCfg1, static_cast<uint8_t>(fec | (preambleCode(config.preamble_bytes) << 4) | 0x02));
    writeRegister(kMdmCfg0, 0xF8);
    writeRegister(kFsCtrl1, 0x06);
    setChannelFilter(config.bandwidth_khz);
    setDataRate(config.bitrate_kbps * 1000.0f);
    setDeviation(config.deviation_khz);
    writeRegister(kMcsm1, 0x00);
    writeRegister(kMcsm0, 0x18);
    setPaTable(config.dbm);
    const double packet_bits = 32.0 + 16.0 + (1.0 + 61.0 + 2.0) * 8.0;
    fsk_tx_timeout_ms_ = static_cast<uint32_t>(std::max(200.0, 100.0 + 3000.0 * packet_bits /
                                                     (static_cast<double>(config.bitrate_kbps) * 1000.0)));
    strobe(kStrobeSftx);
    return true;
}

bool Cc1101::pollPacket(std::vector<uint8_t>& payload, int& rssi_raw, int timeout_ms)
{
    payload.clear();
    int expected_length = -1;
    auto recoverRx = [this]() {
        strobe(kStrobeSidle);
        strobe(0x3A);                            // SFRX
        rxOn();
    };

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        const uint8_t rx_bytes = readStatus(0x3B);
        if (rx_bytes & 0x80) {
            std::printf("RX FIFO overflow; flushing\n");
            expected_length = -1;
            recoverRx();
        } else if (expected_length < 0 && (rx_bytes & 0x7F) > 0) {
            // Reading the length pops it from the FIFO. The payload and two appended status
            // bytes may still be arriving, so do not read them until RXBYTES confirms a full packet.
            const uint8_t length = readRegister(0x3F);
            if (length == 0 || length > 61) {
                std::printf("RX packet dropped: invalid length=%u; flushing\n", length);
                recoverRx();
            } else {
                expected_length = length;
            }
        } else if (expected_length >= 0 &&
                   (rx_bytes & 0x7F) >= static_cast<uint8_t>(expected_length + 2)) {
            std::vector<uint8_t> rest;
            readFifo(static_cast<size_t>(expected_length) + 2, rest);
            if (rest.size() != static_cast<size_t>(expected_length) + 2) {
                std::printf("RX packet dropped: short FIFO read; flushing\n");
                expected_length = -1;
                recoverRx();
                continue;
            }

            // Appended LQI bit 7 is the hardware CRC result. Never report a failed CRC as a packet.
            const size_t length = static_cast<size_t>(expected_length);
            if ((rest[length + 1] & 0x80) == 0) {
                std::printf("RX packet dropped: CRC mismatch, length=%zu LQI=0x%02X data=",
                            length, rest[length + 1]);
                for (size_t i = 0; i < length; ++i) std::printf("%02X", rest[i]);
                std::printf("\n");
                expected_length = -1;
                recoverRx();
                continue;
            }
            payload.assign(rest.begin(), rest.begin() + length);
            rssi_raw = rest[length];
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    if (expected_length >= 0) {
        std::printf("RX packet dropped: incomplete packet, length=%d; flushing\n", expected_length);
        recoverRx();
    }
    return false;
}

bool Cc1101::transmitFskPacket(const std::vector<uint8_t>& payload, std::string& error)
{
    return transmitPacket(payload, error);
}

bool Cc1101::transmitPacket(const std::vector<uint8_t>& payload, std::string& error)
{
    if (fd_ < 0) {
        error = "radio is not open";
        return false;
    }
    if (payload.empty() || payload.size() > 61) {
        error = "FSK packet payload must contain 1..61 bytes";
        return false;
    }

    // IDLE -> flush -> FSTXON -> wait for synthesizer -> write length+payload -> STX.
    strobe(kStrobeSidle);
    waitForIdle(100);
    strobe(kStrobeSftx);
    writeRegister(0x18, 0x18);
    bool ready = false;
    for (int attempt = 0; attempt < 5 && !ready; ++attempt) {
        strobe(kStrobeFstxon);
        for (int waited = 0; waited < 1600; waited += 2) {
            if (marcState() == 0x12) { ready = true; break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (!ready) {
            strobe(kStrobeSidle);
            waitForIdle(100);
            strobe(kStrobeSftx);
        }
    }
    writeRegister(0x3F, static_cast<uint8_t>(payload.size()));
    for (uint8_t byte : payload) writeRegister(0x3F, byte);
    strobe(kStrobeStx);
    std::this_thread::sleep_for(std::chrono::milliseconds(std::max(20, static_cast<int>(fsk_tx_timeout_ms_))));
    strobe(kStrobeSidle);
    strobe(kStrobeSftx);
    return true;

}

void Cc1101::dumpConfig()
{
    const uint8_t m4 = readRegister(kMdmCfg4);
    const uint8_t m3 = readRegister(kMdmCfg3);
    const uint8_t m2 = readRegister(kMdmCfg2);
    const uint8_t m1 = readRegister(kMdmCfg1);
    const uint8_t m0 = readRegister(kMdmCfg0);
    const uint8_t dev = readRegister(0x15);
    const uint32_t frf = (static_cast<uint32_t>(readRegister(kFreq2)) << 16) |
                         (static_cast<uint32_t>(readRegister(kFreq1)) << 8) | readRegister(kFreq0);

    const int bw_e = (m4 >> 6) & 0x03;
    const int bw_m = (m4 >> 4) & 0x03;
    const float bw_khz = kXoscHz / (8.0f * (4.0f + bw_m) * static_cast<float>(1 << bw_e)) / 1000.0f;
    const int drate_e = m4 & 0x0F;
    const float rate = (256.0f + m3) * static_cast<float>(1 << drate_e) * kXoscHz / 268435456.0f;
    const int dev_e = (dev >> 4) & 0x07;
    const int dev_m = dev & 0x07;
    const float dev_hz = (8.0f + dev_m) * static_cast<float>(1 << dev_e) * kXoscHz / 131072.0f;

    std::printf("  FREQ=%.4f MHz  MDMCFG4=0x%02X MDMCFG3=0x%02X MDMCFG2=0x%02X MDMCFG1=0x%02X MDMCFG0=0x%02X\n",
                frf * 26.0f / 65536.0f, m4, m3, m2, m1, m0);
    std::printf("  rate=%.0f bps  filter=%.1f kHz  deviation=%.1f kHz  MOD_FORMAT=%d SYNC_MODE=%d\n",
                rate, bw_khz, dev_hz / 1000.0f, (m2 >> 4) & 0x07, m2 & 0x07);
    std::printf("  PKTCTRL0=0x%02X PKTCTRL1=0x%02X IOCFG0=0x%02X MARCSTATE=0x%02X\n",
                readRegister(kPktCtrl0), readRegister(kPktCtrl1), readRegister(kIocfg0), marcState());
}

void Cc1101::rxOn()
{
    strobe(kStrobeSrx);
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
}

void Cc1101::idle()
{
    strobe(kStrobeSidle);
}

double Cc1101::rssiDbm()
{
    int sum = 0;
    for (int i = 0; i < 8; ++i) {
        sum += readStatus(kStatusRssi);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const int raw = sum / 8;
    const int8_t signed_raw = raw >= 128 ? static_cast<int8_t>(raw - 256) : static_cast<int8_t>(raw);
    return signed_raw / 2.0 - 74.0;
}

void Cc1101::configureRawTx(int dbm, float tick_us)
{
    strobe(kStrobeSidle);
    writeRegister(kIocfg0, 0x2E);                    // GDO0 high-Z: we never bit-bang it
    writeRegister(kPktCtrl1, 0x00);
    writeRegister(kPktCtrl0, 0x02);                  // infinite length, CRC off, whitening off
    writeRegister(kMdmCfg2, 0x30);                   // ASK/OOK, no preamble, no sync
    writeRegister(kMdmCfg1, 0x22);
    writeRegister(kMdmCfg0, 0xF8);
    writeRegister(kFsCtrl1, 0x06);
    setChannelFilter(500.0f);
    setDataRate(1'000'000.0f / tick_us);
    writeRegister(kMcsm1, 0x00);                     // TXOFF_MODE = IDLE
    writeRegister(kMcsm0, 0x18);
    setPaTable(dbm);
}

bool Cc1101::transmit(const std::vector<Pulse>& pulses, float tick_us, std::string& error)
{
    if (fd_ < 0) {
        error = "radio is not open";
        return false;
    }
    if (pulses.empty() || tick_us <= 0.0f) {
        error = "nothing to transmit or invalid tick";
        return false;
    }

    uint64_t total_ticks = 0;
    for (const auto& pulse : pulses) total_ticks += std::max(1L, std::lround(pulse.us / tick_us));
    if (total_ticks > 512 * 1024) {
        error = "pulse train too long";
        return false;
    }

    // Asynchronous serial mode bypasses the packet FIFO entirely. GDO0 becomes the TX data
    // input and GPIO15 supplies the capture's pulse train directly to the OOK modulator.
    strobe(kStrobeSidle);
    strobe(kStrobeSftx);
    writeRegister(kIocfg0, 0x0D);
    writeRegister(kPktCtrl0, 0x32);
    if (!hw_.setGdo0(false, error)) {
        strobe(kStrobeSidle);
        return false;
    }
    strobe(kStrobeStx);
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    if (marcState() != 0x13) {
        char state[192];
        std::snprintf(state, sizeof state,
                      "asynchronous TX did not enter TX: MARCSTATE=0x%02X TXBYTES=0x%02X "
                      "MCSM0=0x%02X MCSM1=0x%02X MCSM2=0x%02X PKTSTATUS=0x%02X",
                      marcState(), readStatus(kStatusTxBytes), readRegister(kMcsm0), readRegister(kMcsm1),
                      readRegister(kMcsm2), readStatus(0x38));
        error = state;
        strobe(kStrobeSidle);
        return false;
    }

    auto next_edge = std::chrono::steady_clock::now();
    for (const auto& pulse : pulses) {
        if (!hw_.setGdo0(pulse.on, error)) {
            strobe(kStrobeSidle);
            return false;
        }
        const long ticks = std::max(1L, std::lround(pulse.us / tick_us));
        next_edge += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double, std::micro>(ticks * tick_us));
        std::this_thread::sleep_until(next_edge);
    }
    hw_.setGdo0(false, error);
    strobe(kStrobeSidle);
    return true;
}

std::vector<Pulse> Cc1101::captureOokFifo(std::chrono::milliseconds duration, uint32_t sample_us,
                                          const std::function<bool()>& should_cancel,
                                          bool stop_after_burst)
{
    std::vector<Pulse> raw;
    if (fd_ < 0 || sample_us < 15) return raw;

    strobe(kStrobeSidle);
    writeRegister(kIocfg1, 0x2E);
    writeRegister(kIocfg0, 0x2E);
    writeRegister(0x03, 0x07);                       // FIFOTHR
    writeRegister(kPktCtrl1, 0x00);
    writeRegister(kPktCtrl0, 0x02);                  // infinite packet length, normal FIFO
    writeRegister(kMdmCfg2, 0x30);                   // ASK/OOK, no preamble/sync
    writeRegister(kMdmCfg1, 0x22);
    writeRegister(kMdmCfg0, 0xF8);
    writeRegister(kFsCtrl1, 0x06);
    setChannelFilter(650.0f);
    setDataRate(1'000'000.0f / static_cast<float>(sample_us));
    writeRegister(kMcsm1, 0x00);
    writeRegister(kMcsm0, 0x18);
    writeRegister(kPktCtrl0, 0x02);
    strobe(0x3A);                                    // SFRX
    rxOn();

    bool have_level = false;
    bool current_level = false;
    uint32_t run_us = 0;
    size_t significant_highs = 0;

    auto flushRun = [&]() {
        if (!have_level || run_us == 0) return;
        if (!raw.empty() && raw.back().on == current_level) {
            raw.back().us += run_us;
        } else {
            raw.push_back({ current_level, run_us });
        }
        if (current_level && run_us >= 120) ++significant_highs;
        run_us = 0;
    };

    std::vector<uint8_t> chunk;
    const auto deadline = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < deadline) {
        if (should_cancel && should_cancel()) break;

        // Read RXBYTES twice to avoid CC1101 status-register ripple errata.
        uint8_t rx1 = readStatus(0x3B);
        uint8_t rx2 = readStatus(0x3B);
        while (rx1 != rx2) {
            rx1 = rx2;
            rx2 = readStatus(0x3B);
        }
        if (rx1 & 0x80) {
            flushRun();
            strobe(kStrobeSidle);
            strobe(0x3A);
            rxOn();
            continue;
        }
        const uint8_t avail = rx1 & 0x7F;
        if (avail <= 1) {
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
            continue;
        }

        // Leave 1 byte in RXFIFO while streaming per TI CC1101 errata.
        readFifo(static_cast<size_t>(avail - 1), chunk);
        for (uint8_t byte : chunk) {
            for (int bit = 7; bit >= 0; --bit) {
                const bool on = ((byte >> bit) & 1U) != 0;
                if (!have_level) {
                    have_level = true;
                    current_level = on;
                    run_us = sample_us;
                } else if (on == current_level) {
                    run_us += sample_us;
                } else {
                    flushRun();
                    current_level = on;
                    run_us = sample_us;
                }
            }
        }
        if (stop_after_burst && significant_highs >= 24 && !current_level && run_us >= 80'000) {
            break;
        }
    }
    flushRun();
    strobe(kStrobeSidle);
    strobe(0x3A);

    // Filter single-sample slicer glitches and merge resulting adjacent pulses.
    std::vector<Pulse> clean;
    clean.reserve(raw.size());
    const uint32_t min_us = std::max<uint32_t>(sample_us * 2, 80);
    for (const auto& p : raw) {
        if (p.us < min_us) {
            if (!clean.empty()) clean.back().us += p.us;
            continue;
        }
        if (!clean.empty() && clean.back().on == p.on) {
            clean.back().us += p.us;
        } else {
            clean.push_back(p);
        }
    }
    return clean;
}

bool Cc1101::transmitOokFifo(const std::vector<Pulse>& pulses, uint32_t sample_us, int dbm,
                             std::string& error)
{
    if (fd_ < 0) {
        error = "radio is not open";
        return false;
    }
    if (pulses.empty() || sample_us < 15) {
        error = "nothing to transmit or invalid sample interval";
        return false;
    }

    std::vector<uint8_t> bytes;
    bytes.reserve(2048);
    uint8_t acc = 0;
    int bit_pos = 7;
    for (const auto& p : pulses) {
        const uint32_t count = std::max<uint32_t>(1, (p.us + sample_us / 2) / sample_us);
        for (uint32_t i = 0; i < count; ++i) {
            if (p.on) acc |= static_cast<uint8_t>(1U << bit_pos);
            if (--bit_pos < 0) {
                bytes.push_back(acc);
                acc = 0;
                bit_pos = 7;
                if (bytes.size() > 65536) {
                    error = "OOK bitstream too long";
                    return false;
                }
            }
        }
    }
    if (bit_pos != 7) bytes.push_back(acc);
    bytes.push_back(0x00); // Ensure carrier drops cleanly at end of frame

    configureRawTx(dbm, static_cast<float>(sample_us));
    strobe(kStrobeSidle);
    waitForIdle(50);
    strobe(kStrobeSftx);

    const size_t total = bytes.size();
    bool infinite_mode = total > 255;
    writeRegister(0x06, static_cast<uint8_t>(total & 0xFF)); // PKTLEN
    writeRegister(kPktCtrl0, infinite_mode ? 0x02 : 0x00);

    size_t offset = std::min<size_t>(60, total);
    writeBurst(0x3F, bytes.data(), offset);
    if (infinite_mode && (total - offset) < 200) {
        writeRegister(kPktCtrl0, 0x00);
        infinite_mode = false;
    }

    strobe(kStrobeStx);
    const auto timeout = std::chrono::steady_clock::now() +
                         std::chrono::milliseconds(500 + (total * 8 * sample_us) / 1000);

    while (offset < total) {
        if (std::chrono::steady_clock::now() > timeout) {
            strobe(kStrobeSidle);
            strobe(kStrobeSftx);
            error = "OOK FIFO TX timed out while streaming";
            return false;
        }
        const uint8_t tx_bytes = readStatus(kStatusTxBytes);
        if (tx_bytes & 0x80) {
            strobe(kStrobeSidle);
            strobe(kStrobeSftx);
            error = "OOK FIFO TX underflow";
            return false;
        }
        const uint8_t in_fifo = tx_bytes & 0x7F;
        if (in_fifo < 36) {
            const size_t room = std::min<size_t>(60 - in_fifo, total - offset);
            if (room > 0) {
                writeBurst(0x3F, bytes.data() + offset, room);
                offset += room;
            }
            if (infinite_mode && (total - offset + in_fifo) < 250) {
                writeRegister(kPktCtrl0, 0x00);
                infinite_mode = false;
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    while (marcState() != 0x01 && std::chrono::steady_clock::now() < timeout) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    strobe(kStrobeSidle);
    strobe(kStrobeSftx);
    return true;
}

}  // namespace sigil
