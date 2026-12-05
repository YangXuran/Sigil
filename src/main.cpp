// Sigil CLI — Streamlined Flipper Zero-style hardware debug CLI for CardputerZero.
// Supports both hardware modules automatically:
//   1) NFC + CC1101 Cap (Sub-GHz + NFC)
//   2) CC1101 + IR + nRF24 3-in-1 Cap (Sub-GHz + Infrared + 2.4G nRF24)

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "core/cap_detector.h"
#include "core/cap_hw.h"
#include "hal/cap_spi_overlay.hpp"
#include "ir/ir_protocol.h"
#include "ir/ir_transceiver.h"
#include "nfc/cap_transport.h"
#include "nfc/mfc_key_store.h"
#include "nfc/mifare_classic.h"
#include "nfc/nfc_emulator.h"
#include "nfc/st25r3916_driver.hpp"
#include "rf/cc1101.h"
#include "rf/edge_capture.h"
#include "rf/nrf24.h"
#include "rf/pulses.h"
#include "storage/flipper_storage.h"

namespace {

using namespace sigil;
using namespace std::chrono_literals;

inline std::string defaultKeyFile()
{
    if (const char* home = std::getenv("HOME")) {
        if (*home) return std::string(home) + "/sigil/keys/mct-extended-std.keys";
    }
    return "/opt/sigil/keys/mct-extended-std.keys";
}

struct CliOptions {
    uint32_t freq_khz = 433920;
    int seconds       = 15;
    int repeat        = 4;
    int dbm           = -10;
    int channel       = 42;
    bool raw          = false;
    std::string out;
    std::string key_file = defaultKeyFile();
};

Band bandForKhz(uint32_t khz)
{
    Band b = kBands[1];
    if (khz >= 300000 && khz <= 348000) b = kBands[0];
    else if (khz >= 387000 && khz <= 464000) b = kBands[1];
    else b = kBands[2];
    b.mhz = khz / 1000.0f;
    return b;
}

void printUsage()
{
    std::printf(
        "Sigil Flipper-style CLI (auto-detects NFC+CC1101 or CC1101+IR+NRF24)\n\n"
        "Usage:\n"
        "  sigil selftest\n"
        "  sigil subghz-analyzer [--secs 8]\n"
        "  sigil subghz-read     [--freq 433920] [--raw] [--secs 15] [--out FILE.sub]\n"
        "  sigil subghz-send     FILE.sub [--repeat 5] [--dbm -10]\n"
        "  sigil ir-read         [--secs 15] [--out FILE.ir]\n"
        "  sigil ir-send         FILE.ir [--repeat 2]\n"
        "  sigil nfc-read        [--secs 15] [--out FILE.nfc]\n"
        "  sigil nfc-write       FILE.nfc [--secs 15]\n"
        "  sigil nfc-emulate     FILE.nfc [--secs 60]\n"
        "  sigil nrf-scan        [--secs 5]\n"
        "  sigil nrf-sniff       [--ch 42] [--secs 20] [--out FILE.nrf]\n"
        "  sigil nrf-send        FILE.nrf [--repeat 5] [--dbm -6]\n"
        "  sigil list            [subghz|ir|nfc|nrf24]\n");
}

int cmdSelftest()
{
    CapHw hw;
    CapDetection det;
    std::string error;
    if (!detectCap(hw, det, error)) {
        std::printf("CAP DETECT FAILED: %s\n", error.c_str());
        return 1;
    }
    std::printf("Detected module: %s (%s)\n", capTypeName(det.type), det.detail.c_str());
    std::printf("Capabilities: Sub-GHz=%s  NFC=%s  Infrared=%s  nRF24=%s\n",
                capHasSubGhz(det.type) ? "YES" : "no",
                capHasNfc(det.type) ? "YES" : "no",
                capHasInfrared(det.type) ? "YES" : "no",
                (capHasNrf24(det.type) && det.nrf24_present) ? "YES" : "no");

    if (capHasSubGhz(det.type)) {
        Cc1101 radio(hw);
        if (!openCc1101ForCap(hw, radio, det.type, error)) {
            std::printf("CC1101 FAIL: %s\n", error.c_str());
            return 1;
        }
        Band b = bandForKhz(433920);
        if (radio.applyBand(b, error)) {
            radio.configureOokRx(650.0f);
            radio.rxOn();
            std::printf("CC1101 PARTNUM=0x%02X VERSION=0x%02X 433.92MHz RSSI=%.1f dBm\n",
                        radio.partnum(), radio.version(), radio.rssiDbm());
            radio.idle();
        }
    }

    if (capHasNfc(det.type)) {
        if (!hal::ensureCapSpiOverlay("/dev/spidev0.2", error, nullptr)) {
            std::printf("NFC overlay note: %s\n", error.c_str());
        }
        try {
            nfc::CapNfcTransport transport;
            transport.open();
            nfc::St25r3916Driver driver(transport);
            std::atomic_bool cancel{false};
            nfc::CancellationToken token(cancel);
            const auto chip = driver.initialize(token);
            std::printf("ST25R3916 identity=0x%02X rev=%u\n", chip.identity, chip.revision);
            driver.stop();
        } catch (const std::exception& ex) {
            std::printf("ST25R3916 FAIL: %s\n", ex.what());
            return 1;
        }
    }
    return 0;
}

int cmdSubGhzAnalyzer(const CliOptions& opt)
{
    CapHw hw;
    CapDetection det;
    std::string error;
    if (!detectCap(hw, det, error) || !capHasSubGhz(det.type)) {
        std::printf("Sub-GHz unavailable: %s\n", error.c_str());
        return 1;
    }
    Cc1101 radio(hw);
    if (!openCc1101ForCap(hw, radio, det.type, error)) {
        std::printf("CC1101 open failed: %s\n", error.c_str());
        return 1;
    }

    std::vector<uint32_t> freqs = (det.type == CapType::DualRadio)
        ? std::vector<uint32_t>{ 433050, 433420, 433920, 434420, 434790 }
        : std::vector<uint32_t>{ 315000, 433420, 433920, 868350, 915000 };

    std::printf("Frequency Analyzer (%d s)...\n", opt.seconds);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(opt.seconds);
    while (std::chrono::steady_clock::now() < deadline) {
        uint32_t best_khz = freqs.front();
        double best_rssi  = -130.0;
        for (uint32_t khz : freqs) {
            Band b = bandForKhz(khz);
            if (!radio.applyBand(b, error)) continue;
            radio.configureOokRx(325.0f);
            radio.rxOn();
            const double rssi = radio.rssiDbm();
            if (rssi > best_rssi) {
                best_rssi = rssi;
                best_khz  = khz;
            }
        }
        if (best_rssi > -72.0) {
            std::printf("  HIT %.3f MHz  RSSI %.1f dBm\n", best_khz / 1000.0, best_rssi);
        }
    }
    radio.idle();
    return 0;
}

int cmdSubGhzRead(const CliOptions& opt)
{
    CapHw hw;
    CapDetection det;
    std::string error;
    if (!detectCap(hw, det, error) || !capHasSubGhz(det.type)) {
        std::printf("Sub-GHz unavailable: %s\n", error.c_str());
        return 1;
    }
    uint32_t khz = opt.freq_khz;
    if (det.type == CapType::DualRadio && (khz < 387000 || khz > 464000)) {
        khz = 433920;
    }

    Cc1101 radio(hw);
    if (!openCc1101ForCap(hw, radio, det.type, error)) {
        std::printf("CC1101 open failed: %s\n", error.c_str());
        return 1;
    }
    Band b = bandForKhz(khz);
    if (!radio.applyBand(b, error)) {
        std::printf("CC1101 band failed: %s\n", error.c_str());
        return 1;
    }

    std::printf("Listening on %.3f MHz (%s mode, %d s)...\n",
                khz / 1000.0, opt.raw ? "RAW" : "Protocol", opt.seconds);

    std::vector<Pulse> train;
    if (det.type == CapType::Cc1101Nfc) {
        EdgeCapture edges;
        if (!edges.open(CapHw::kGdo0Gpio, error)) {
            std::printf("GDO0 capture failed: %s\n", error.c_str());
            return 1;
        }
        radio.configureOokRx(650.0f);
        radio.rxOn();
        train = edges.collect(std::chrono::seconds(opt.seconds), 80);
        radio.idle();
    } else {
        train = radio.captureOokFifo(std::chrono::seconds(opt.seconds), 40, {}, !opt.raw);
    }

    if (train.size() < 12) {
        std::printf("No valid Sub-GHz signal captured (%zu pulses)\n", train.size());
        return 1;
    }

    storage::SubGhzRecord rec;
    rec.frequency_hz = static_cast<uint64_t>(khz) * 1000ULL;
    rec.pulses       = std::move(train);
    if (opt.raw) {
        rec.raw      = true;
        rec.protocol = "RAW";
    } else {
        const auto dec = pulses::decode(rec.pulses);
        if (dec.bits >= 12) {
            rec.raw      = false;
            rec.protocol = dec.protocol;
            rec.bits     = dec.bits;
            rec.key      = dec.value;
            rec.te_us    = dec.te_us;
        } else {
            rec.raw      = true;
            rec.protocol = "RAW";
        }
    }

    const std::string out_path = opt.out.empty()
        ? storage::nextAutoPath(storage::Category::SubGhz, rec.raw ? "RAW_433" : rec.protocol)
        : opt.out;
    if (!storage::saveSubGhz(rec, out_path, error)) {
        std::printf("Save failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("Captured: %s -> %s\n", storage::describeSubGhz(rec).c_str(), out_path.c_str());
    return 0;
}

int cmdSubGhzSend(const std::string& path, const CliOptions& opt)
{
    storage::SubGhzRecord rec;
    std::string error;
    if (!storage::loadSubGhz(path, rec, error)) {
        std::printf("Load failed: %s\n", error.c_str());
        return 1;
    }
    CapHw hw;
    CapDetection det;
    if (!detectCap(hw, det, error) || !capHasSubGhz(det.type)) {
        std::printf("Sub-GHz unavailable: %s\n", error.c_str());
        return 1;
    }
    Cc1101 radio(hw);
    if (!openCc1101ForCap(hw, radio, det.type, error)) {
        std::printf("CC1101 open failed: %s\n", error.c_str());
        return 1;
    }
    const uint32_t khz = static_cast<uint32_t>(rec.frequency_hz / 1000ULL);
    Band b = bandForKhz(khz);
    if (!radio.applyBand(b, error)) {
        std::printf("Band error: %s\n", error.c_str());
        return 1;
    }

    std::printf("Sending %s (%d repeats at %d dBm)...\n",
                storage::describeSubGhz(rec).c_str(), opt.repeat, opt.dbm);
    const int reps = rec.raw ? std::max(1, opt.repeat) : 1; // parsed pulses already include 5 frames
    for (int i = 0; i < reps; ++i) {
        bool ok = false;
        if (det.type == CapType::Cc1101Nfc) {
            const float tick = static_cast<float>(rec.te_us >= 50 ? std::min<uint32_t>(rec.te_us / 2, 100) : 50);
            radio.configureRawTx(opt.dbm, tick);
            ok = radio.transmit(rec.pulses, tick, error);
        } else {
            ok = radio.transmitOokFifo(rec.pulses, 40, opt.dbm, error);
        }
        if (!ok) {
            std::printf("TX failed: %s\n", error.c_str());
            return 1;
        }
        if (i + 1 < reps) std::this_thread::sleep_for(25ms);
    }
    std::printf("TX complete.\n");
    return 0;
}

int cmdIrRead(const CliOptions& opt)
{
    CapHw hw;
    CapDetection det;
    std::string error;
    if (!detectCap(hw, det, error) || !capHasInfrared(det.type)) {
        std::printf("Infrared requires CC1101+IR+NRF24 3-in-1 Cap (%s)\n",
                    error.empty() ? capTypeName(det.type) : error.c_str());
        return 1;
    }

    ir::IrTransceiver trx;
    std::vector<Pulse> pulses;
    std::printf("Waiting for IR remote signal (%d s)...\n", opt.seconds);
    if (!trx.receive(std::chrono::seconds(opt.seconds), pulses, error)) {
        std::printf("IR receive failed: %s\n", error.c_str());
        return 1;
    }

    auto sig = ir::decode(pulses);
    if (opt.raw) {
        sig.parsed   = false;
        sig.protocol = "RAW";
    }
    const std::string out_path = opt.out.empty()
        ? storage::nextAutoPath(storage::Category::Infrared, sig.name)
        : opt.out;
    if (!ir::saveFlipperIr(sig, out_path, error)) {
        std::printf("Save failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("Captured IR: %s -> %s\n", ir::describe(sig).c_str(), out_path.c_str());
    return 0;
}

int cmdIrSend(const std::string& path, const CliOptions& opt)
{
    std::vector<ir::IrSignal> signals;
    std::string error;
    if (!ir::loadFlipperIr(path, signals, error) || signals.empty()) {
        std::printf("Load failed: %s\n", error.c_str());
        return 1;
    }
    CapHw hw;
    CapDetection det;
    if (!detectCap(hw, det, error) || !capHasInfrared(det.type)) {
        std::printf("Infrared requires CC1101+IR+NRF24 3-in-1 Cap\n");
        return 1;
    }
    ir::IrTransceiver trx;
    std::printf("Transmitting IR %s (%d frame(s))...\n",
                ir::describe(signals.front()).c_str(), std::max(1, opt.repeat));
    if (!trx.transmit(signals.front(), std::max(1, opt.repeat), error)) {
        std::printf("IR TX failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("IR TX complete.\n");
    return 0;
}

int cmdNfcRead(const CliOptions& opt)
{
    CapHw hw;
    CapDetection det;
    std::string error;
    if (!detectCap(hw, det, error) || !capHasNfc(det.type)) {
        std::printf("NFC requires NFC+CC1101 Cap\n");
        return 1;
    }
    (void)hal::ensureCapSpiOverlay("/dev/spidev0.2", error, nullptr);

    nfc::CapNfcTransport transport;
    transport.open();
    nfc::St25r3916Driver driver(transport);
    std::atomic_bool cancel{false};
    nfc::CancellationToken token(cancel);
    driver.initialize(token);

    std::printf("Place NFC card on reader (%d s)...\n", opt.seconds);
    nfc::St25r3916NfcATag tag;
    bool found = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(opt.seconds);
    while (std::chrono::steady_clock::now() < deadline) {
        if (driver.activateNfcA(tag, token)) {
            found = true;
            break;
        }
        std::this_thread::sleep_for(120ms);
    }
    if (!found) {
        driver.stop();
        std::printf("No NFC card detected.\n");
        return 1;
    }

    storage::NfcRecord rec;
    rec.uid  = tag.uid;
    rec.atqa = static_cast<uint16_t>((static_cast<uint16_t>(tag.atqa[1]) << 8) | tag.atqa[0]);
    rec.sak  = tag.sak;
    const std::string uid_str = nfc::mfcUidHex(tag.uid);
    std::printf("Card UID=%s ATQA=0x%04X SAK=0x%02X (%s)\n",
                uid_str.c_str(), rec.atqa, tag.sak, tag.typeName.c_str());
    std::fflush(stdout);

    if (tag.sak == 0x08) {
        rec.device_type = "MIFARE Classic";
        nfc::MfcDumpOptions dump_opt;
        dump_opt.keys = nfc::loadMfcKeys(opt.key_file, error);
        if (dump_opt.keys.empty()) {
            std::printf("Note: dictionary %s unavailable (%s); trying common built-in keys\n",
                        opt.key_file.c_str(), error.c_str());
            error.clear();
            dump_opt.keys = {
                0xFFFFFFFFFFFFULL, 0xA0A1A2A3A4A5ULL, 0xD3F7D3F7D3F7ULL, 0x000000000000ULL,
                0xB0B1B2B3B4B5ULL, 0x4D3A99C351DDULL, 0x1A982C7E459AULL, 0xAABBCCDDEEFFULL
            };
        }
        dump_opt.priority.push_back({ 0xFFFFFFFFFFFFULL, nfc::MfcKeyType::A });
        dump_opt.sector_verified = [](std::size_t sector, const nfc::MfcKeyCandidate& cand) {
            std::printf("  [Sector %02zu] OK  Key %c = %s\n",
                        sector, cand.type == nfc::MfcKeyType::A ? 'A' : 'B',
                        nfc::mfcKeyHex(cand.key).c_str());
            std::fflush(stdout);
        };
        nfc::MifareClassic mfc(driver, tag);
        nfc::MfcDumpResult dump;
        const bool dump_ok = mfc.dump1k(dump_opt, dump, token, error);
        std::printf("Authenticated %zu/64 blocks in %zu key attempt(s).\n",
                    dump.completed_blocks, dump.authentication_attempts);
        for (std::size_t b = 0; b < dump.completed_blocks && b < 64; ++b) {
            std::printf("  Blk %02zu (S%02zu): %s  |",
                        b, b / 4, storage::bytesToSpacedHex(dump.blocks[b].data(), 16).c_str());
            for (uint8_t ch : dump.blocks[b]) {
                std::putchar((ch >= 32 && ch <= 126) ? static_cast<char>(ch) : '.');
            }
            std::printf("|\n");
        }
        std::fflush(stdout);
        if (!dump_ok) {
            driver.stop();
            std::printf("MFC 1K dump incomplete: %s\n", error.c_str());
            return 1;
        }
        rec.blocks      = dump.blocks;
        rec.block_count = dump.completed_blocks;
    } else if (tag.sak == 0x00) {
        rec.device_type = "NTAG/Ultralight";
        for (int p = 0; p < 140; p += 4) {
            std::array<uint8_t, 16> blk{};
            if (!driver.readType2Block(static_cast<uint8_t>(p), blk, token)) break;
            for (int off = 0; off < 16; off += 4) {
                std::array<uint8_t, 4> pg{ blk[off], blk[off + 1], blk[off + 2], blk[off + 3] };
                std::printf("  Page %03zu: %s\n", rec.pages.size(),
                            storage::bytesToSpacedHex(pg.data(), 4).c_str());
                rec.pages.push_back(pg);
            }
        }
        std::fflush(stdout);
    }
    driver.stop();

    const std::string out_path = opt.out.empty()
        ? storage::nextAutoPath(storage::Category::Nfc, "NFC_" + uid_str)
        : opt.out;
    if (!storage::saveNfc(rec, out_path, error)) {
        std::printf("Save failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("Saved %s -> %s\n", storage::describeNfc(rec).c_str(), out_path.c_str());
    return 0;
}

int cmdNfcWrite(const std::string& path, const CliOptions& opt)
{
    storage::NfcRecord rec;
    std::string error;
    if (!storage::loadNfc(path, rec, error)) {
        std::printf("Load failed: %s\n", error.c_str());
        return 1;
    }
    CapHw hw;
    CapDetection det;
    if (!detectCap(hw, det, error) || !capHasNfc(det.type)) {
        std::printf("NFC requires NFC+CC1101 Cap\n");
        return 1;
    }
    (void)hal::ensureCapSpiOverlay("/dev/spidev0.2", error, nullptr);
    nfc::CapNfcTransport transport;
    transport.open();
    nfc::St25r3916Driver driver(transport);
    std::atomic_bool cancel{false};
    nfc::CancellationToken token(cancel);
    driver.initialize(token);

    std::printf("Place target magic card / tag (%d s)...\n", opt.seconds);
    nfc::St25r3916NfcATag tag;
    bool found = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(opt.seconds);
    while (std::chrono::steady_clock::now() < deadline) {
        if (driver.activateNfcA(tag, token)) {
            found = true;
            break;
        }
        std::this_thread::sleep_for(120ms);
    }
    if (!found) {
        driver.stop();
        std::printf("No target card detected.\n");
        return 1;
    }

    if (rec.device_type == "MIFARE Classic" && rec.block_count == 64) {
        nfc::MfcDumpResult src;
        src.blocks           = rec.blocks;
        src.completed_blocks = 64;
        src.uid              = nfc::mfcUidHex(rec.uid);
        for (std::size_t s = 0; s < 16; ++s) {
            uint64_t key_a = 0;
            for (std::size_t i = 0; i < 6; ++i) {
                key_a = (key_a << 8) | rec.blocks[s * 4 + 3][i];
            }
            src.sectors[s].authenticated_with = nfc::MfcKeyCandidate{ key_a, nfc::MfcKeyType::A };
        }
        nfc::MifareClassic mfc(driver, tag);
        nfc::MfcCloneOptions clone_opt;
        if (!mfc.clone1k(src, clone_opt, token, error)) {
            driver.stop();
            std::printf("MFC write failed: %s\n", error.c_str());
            return 1;
        }
    } else if (!rec.pages.empty()) {
        for (size_t p = 4; p < rec.pages.size() && p < 130; ++p) {
            driver.writeType2Page(static_cast<uint8_t>(p), rec.pages[p], token);
        }
    }
    driver.stop();
    std::printf("NFC write complete.\n");
    return 0;
}

int cmdNfcEmulate(const std::string& path, const CliOptions& opt)
{
    storage::NfcRecord rec;
    std::string error;
    if (!storage::loadNfc(path, rec, error)) {
        std::printf("Load failed: %s\n", error.c_str());
        return 1;
    }
    CapHw hw;
    CapDetection det;
    if (!detectCap(hw, det, error) || !capHasNfc(det.type)) {
        std::printf("NFC requires NFC+CC1101 Cap\n");
        return 1;
    }
    (void)hal::ensureCapSpiOverlay("/dev/spidev0.2", error, nullptr);
    nfc::CapNfcTransport transport;
    transport.open();
    nfc::St25r3916Driver driver(transport);
    std::atomic_bool cancel{false};
    nfc::CancellationToken token(cancel);
    driver.initialize(token);

    std::printf("Emulating %s for %d s (hold near reader/phone)...\n",
                storage::describeNfc(rec).c_str(), opt.seconds);
    std::fflush(stdout);
    std::thread timer([&] {
        std::this_thread::sleep_for(std::chrono::seconds(std::max(1, opt.seconds)));
        cancel.store(true);
    });
    const bool ok = nfc::emulateNfcTag(driver, rec, token, nullptr, error);
    cancel.store(true);
    if (timer.joinable()) timer.join();
    if (!ok) {
        std::printf("Emulation failed: %s\n", error.c_str());
        return 1;
    }
    std::printf("Emulation stopped.\n");
    return 0;
}

bool openNrf24(CapHw& hw, Nrf24& nrf, std::string& error)
{
    CapDetection det;
    if (!detectCap(hw, det, error) || !capHasNrf24(det.type) || !det.nrf24_present) {
        if (error.empty()) error = "nRF24 requires CC1101+IR+NRF24 Cap";
        return false;
    }
    if (!hw.enable(error, false) || !hw.setCc1101Enable(false, error) || !hw.powerCycleCap(error)) {
        return false;
    }
    Nrf24::Config cfg;
    return nrf.open(cfg, error) && nrf.probe(error);
}

int cmdNrfScan(const CliOptions& opt)
{
    CapHw hw;
    Nrf24 nrf;
    std::string error;
    if (!openNrf24(hw, nrf, error)) {
        std::printf("nRF24 error: %s\n", error.c_str());
        return 1;
    }
    std::array<int, 101> hits{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(opt.seconds);
    int rounds = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        ++rounds;
        for (uint8_t ch = 0; ch <= 100; ++ch) {
            nrf.configureRxKbps(ch, -18, 2000, error);
            std::this_thread::sleep_for(2ms);
            if (nrf.readRegister(0x09) & 0x01) ++hits[ch];
        }
    }
    nrf.powerDown();
    std::printf("2.4G Channel Activity (%d sweeps):\n", rounds);
    for (int ch = 0; ch <= 100; ++ch) {
        if (hits[static_cast<size_t>(ch)] > 0) {
            std::printf("  CH %3d (24%02d MHz): %d/%d\n", ch, ch, hits[static_cast<size_t>(ch)], rounds);
        }
    }
    return 0;
}

int cmdNrfSniff(const CliOptions& opt)
{
    CapHw hw;
    Nrf24 nrf;
    std::string error;
    if (!openNrf24(hw, nrf, error)) {
        std::printf("nRF24 error: %s\n", error.c_str());
        return 1;
    }
    const std::vector<std::vector<uint8_t>> addrs = {
        { 0xE7, 0xE7, 0xE7, 0xE7, 0xE7 },
        { 0xC2, 0xC2, 0xC2, 0xC2, 0xC2 },
        { 0x12, 0x34, 0x56, 0x78, 0x9A },
        { 'S', 'G', 'L', '0', '1' },
    };
    const int rates[3] = { 2000, 1000, 250 };
    std::printf("Sniffing CH%d (%d s)...\n", opt.channel, opt.seconds);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(opt.seconds);
    while (std::chrono::steady_clock::now() < deadline) {
        for (int rate : rates) {
            for (const auto& addr : addrs) {
                if (!nrf.configureSniff(static_cast<uint8_t>(opt.channel), -18, rate,
                                        addr.data(), static_cast<uint8_t>(addr.size()), 2, 16, error)) {
                    continue;
                }
                std::vector<uint8_t> payload;
                if (nrf.receive(payload, 30, error) && !payload.empty()) {
                    storage::Nrf24Record rec;
                    rec.channel   = static_cast<uint8_t>(opt.channel);
                    rec.rate_kbps = rate;
                    rec.crc_bytes = 2;
                    rec.address   = addr;
                    rec.payload   = payload;
                    const std::string out_path = opt.out.empty()
                        ? storage::nextAutoPath(storage::Category::Nrf24, "NRF_CH" + std::to_string(opt.channel))
                        : opt.out;
                    storage::saveNrf24(rec, out_path, error);
                    std::printf("Captured %s -> %s\n", storage::describeNrf24(rec).c_str(), out_path.c_str());
                    nrf.powerDown();
                    return 0;
                }
            }
        }
    }
    nrf.powerDown();
    std::printf("No CRC-valid nRF24 packet captured.\n");
    return 1;
}

int cmdNrfSend(const std::string& path, const CliOptions& opt)
{
    storage::Nrf24Record rec;
    std::string error;
    if (!storage::loadNrf24(path, rec, error)) {
        std::printf("Load failed: %s\n", error.c_str());
        return 1;
    }
    CapHw hw;
    Nrf24 nrf;
    if (!openNrf24(hw, nrf, error)) {
        std::printf("nRF24 error: %s\n", error.c_str());
        return 1;
    }
    if (!nrf.configureTxCustom(rec.channel, opt.dbm, rec.rate_kbps, rec.address.data(),
                               static_cast<uint8_t>(rec.address.size()), rec.crc_bytes, error)) {
        std::printf("nRF24 TX config failed: %s\n", error.c_str());
        return 1;
    }
    for (int i = 0; i < std::max(1, opt.repeat); ++i) {
        if (!nrf.transmit(rec.payload, error)) {
            nrf.powerDown();
            std::printf("nRF24 TX failed: %s\n", error.c_str());
            return 1;
        }
        std::this_thread::sleep_for(20ms);
    }
    nrf.powerDown();
    std::printf("nRF24 TX complete (%s).\n", storage::describeNrf24(rec).c_str());
    return 0;
}

int cmdList(const std::string& filter)
{
    const std::pair<const char*, storage::Category> cats[] = {
        { "subghz", storage::Category::SubGhz },
        { "ir",     storage::Category::Infrared },
        { "nfc",    storage::Category::Nfc },
        { "nrf24",  storage::Category::Nrf24 },
    };
    for (const auto& [name, cat] : cats) {
        if (!filter.empty() && filter != name) continue;
        const auto items = storage::listSaved(cat);
        std::printf("[%s] (%zu)\n", name, items.size());
        for (const auto& it : items) {
            std::printf("  %-22s  %s  (%s)\n", it.name.c_str(), it.summary.c_str(), it.path.c_str());
        }
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        printUsage();
        return 1;
    }
    const std::string cmd = argv[1];
    CliOptions opt;
    std::string positional;

    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--raw") {
            opt.raw = true;
        } else if (arg == "--freq" && i + 1 < argc) {
            opt.freq_khz = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--secs" && i + 1 < argc) {
            opt.seconds = std::atoi(argv[++i]);
        } else if (arg == "--repeat" && i + 1 < argc) {
            opt.repeat = std::atoi(argv[++i]);
        } else if (arg == "--dbm" && i + 1 < argc) {
            opt.dbm = std::atoi(argv[++i]);
        } else if (arg == "--ch" && i + 1 < argc) {
            opt.channel = std::atoi(argv[++i]);
        } else if (arg == "--out" && i + 1 < argc) {
            opt.out = argv[++i];
        } else if (arg == "--keys" && i + 1 < argc) {
            opt.key_file = argv[++i];
        } else if (!arg.empty() && arg[0] != '-' && positional.empty()) {
            positional = arg;
        }
    }

    if (cmd == "selftest" || cmd == "detect") return cmdSelftest();
    if (cmd == "subghz-analyzer") return cmdSubGhzAnalyzer(opt);
    if (cmd == "subghz-read") return cmdSubGhzRead(opt);
    if (cmd == "subghz-send" && !positional.empty()) return cmdSubGhzSend(positional, opt);
    if (cmd == "ir-read") return cmdIrRead(opt);
    if (cmd == "ir-send" && !positional.empty()) return cmdIrSend(positional, opt);
    if (cmd == "nfc-read") return cmdNfcRead(opt);
    if (cmd == "nfc-write" && !positional.empty()) return cmdNfcWrite(positional, opt);
    if (cmd == "nfc-emulate" && !positional.empty()) return cmdNfcEmulate(positional, opt);
    if (cmd == "nrf-scan") return cmdNrfScan(opt);
    if (cmd == "nrf-sniff") return cmdNrfSniff(opt);
    if (cmd == "nrf-send" && !positional.empty()) return cmdNrfSend(positional, opt);
    if (cmd == "list") return cmdList(positional);

    printUsage();
    return 1;
}
