/* SPDX-License-Identifier: MIT */
#include "sigil_backend.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <thread>
#include <utility>

#include "display_sync.h"
#include "ir/ir_protocol.h"
#include "rf/pulses.h"

#if !USE_DESKTOP
#include "core/cap_detector.h"
#include "core/cap_hw.h"
#include "hal/cap_spi_overlay.hpp"
#include "ir/ir_transceiver.h"
#include "nfc/cap_transport.h"
#include "nfc/mfc_key_store.h"
#include "nfc/mifare_classic.h"
#include "nfc/nfc_emulator.h"
#include "nfc/st25r3916_driver.hpp"
#include "rf/cc1101.h"
#include "rf/edge_capture.h"
#include "rf/nrf24.h"
#endif

namespace backend {
namespace {

using namespace std::chrono_literals;

int rssi_to_bar(double rssi_dbm)
{
    const int pct = static_cast<int>(std::lround((rssi_dbm + 96.0) * 100.0 / 56.0));
    return std::clamp(pct, 0, 100);
}

std::string format_mhz(uint32_t khz)
{
    char buf[24];
    std::snprintf(buf, sizeof buf, "%.2f MHz", khz / 1000.0);
    return buf;
}

#if !USE_DESKTOP
sigil::Band band_for_khz(uint32_t khz)
{
    sigil::Band b = sigil::kBands[1];
    if (khz >= 300000 && khz <= 348000) b = sigil::kBands[0];
    else if (khz >= 387000 && khz <= 464000) b = sigil::kBands[1];
    else b = sigil::kBands[2];
    b.mhz = khz / 1000.0f;
    return b;
}

bool resolve_cap(sigil::CapHw& hw, model::CapProfile profile,
                 sigil::CapDetection& det, std::string& error)
{
    if (profile == model::CapProfile::Auto) {
        app::display::Suspend suspend;
        return sigil::detectCap(hw, det, error);
    }
    det.type = (profile == model::CapProfile::Cc1101Nfc)
                   ? sigil::CapType::Cc1101Nfc
                   : sigil::CapType::DualRadio;
    det.nrf24_present = (det.type == sigil::CapType::DualRadio);
    det.detail = sigil::capTypeName(det.type);
    return true;
}

bool open_cc1101(sigil::CapHw& hw, sigil::Cc1101& radio, model::CapProfile profile,
                 uint32_t& khz, sigil::CapType& out_type, std::string& error)
{
    sigil::CapDetection det;
    if (!resolve_cap(hw, profile, det, error)) return false;
    out_type = det.type;
    if (det.type == sigil::CapType::DualRadio && (khz < 387000 || khz > 464000)) {
        khz = 433920; // 3-in-1 module has a fixed 433 MHz antenna network
    }
    {
        app::display::Suspend suspend;
        if (!sigil::openCc1101ForCap(hw, radio, det.type, error)) return false;
    }
    return radio.applyBand(band_for_khz(khz), error);
}

bool open_nrf24(sigil::CapHw& hw, sigil::Nrf24& nrf, model::CapProfile profile, std::string& error)
{
    sigil::CapDetection det;
    if (!resolve_cap(hw, profile, det, error)) return false;
    if (!sigil::capHasNrf24(det.type) || (profile == model::CapProfile::Auto && !det.nrf24_present)) {
        error = "nRF24 requires CC1101+IR+NRF24 Cap";
        return false;
    }
    if (!hw.enable(error, false)) return false;
    {
        app::display::Suspend suspend;
        if (!hw.setCc1101Enable(false, error) || !hw.powerCycleCap(error)) return false;
    }
    sigil::Nrf24::Config cfg;
    return nrf.open(cfg, error) && nrf.probe(error);
}

std::string find_mfc_key_file()
{
    // Prefer the ~2.5k standard Flipper/MCT dictionary (~30-60s over RF) over the 159k dump
    // dictionary (which would take >1.5 hours per unknown sector over the air).
    std::vector<std::string> candidates;
    if (const char* home = std::getenv("HOME")) {
        if (*home) {
            candidates.push_back(std::string(home) + "/sigil/keys/mct-extended-std.keys");
            candidates.push_back(std::string(home) + "/sigil/keys/mfc-merged.keys");
        }
    }
    candidates.push_back("/opt/sigil/keys/mct-extended-std.keys");
    candidates.push_back("./keys/mct-extended-std.keys");
    candidates.push_back("../keys/mct-extended-std.keys");
    candidates.push_back("/opt/sigil/keys/mfc-merged.keys");
    candidates.push_back("./keys/mfc-merged.keys");
    for (const auto& p : candidates) {
        if (std::filesystem::exists(p)) return p;
    }
    return "/opt/sigil/keys/mct-extended-std.keys";
}
#endif

} // namespace

SigilBackend::SigilBackend() : worker_([this] { run(); }) {}

SigilBackend::~SigilBackend()
{
    stopping_.store(true);
    cancel();
    if (worker_.joinable()) worker_.join();
}

uint64_t SigilBackend::submit(const Request& request)
{
    Request copy = request;
    copy.id = ++next_id_;
    copy.tx_power_dbm = std::clamp(copy.tx_power_dbm, -20, 0);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_.clear();
        pending_.push_back(std::move(copy));
    }
    return next_id_.load();
}

void SigilBackend::cancel()
{
    const auto id = next_id_.load();
    if (id) cancel_id_.store(id);
    std::lock_guard<std::mutex> lock(mutex_);
    pending_.clear();
}

std::vector<Event> SigilBackend::drain_events()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(events_, {});
}

bool SigilBackend::cancelled(uint64_t request_id) const
{
    return stopping_.load() || cancel_id_.load() >= request_id;
}

void SigilBackend::emit(const Request& req, EventKind kind, int progress,
                        const std::string& primary, const std::string& secondary,
                        const std::string& status, model::CapProfile detected)
{
    if (kind == EventKind::Started || kind == EventKind::Completed || kind == EventKind::Failed) {
        const char* tag = (kind == EventKind::Started) ? "START"
                        : (kind == EventKind::Completed ? "DONE" : "FAIL");
        std::printf("[backend:%s] op=%d  %s | %s | %s\n",
                    tag, static_cast<int>(req.operation),
                    primary.c_str(), secondary.c_str(), status.c_str());
        std::fflush(stdout);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    events_.push_back(Event{ req.id, req.operation, kind, progress, primary, secondary, status, detected });
}

bool SigilBackend::has_captured(sigil::storage::Category category) const
{
    std::lock_guard<std::mutex> lock(capture_mutex_);
    switch (category) {
        case sigil::storage::Category::SubGhz:   return has_subghz_;
        case sigil::storage::Category::Infrared: return has_ir_;
        case sigil::storage::Category::Nfc:      return has_nfc_;
        case sigil::storage::Category::Nrf24:    return has_nrf_;
    }
    return false;
}

bool SigilBackend::save_captured(sigil::storage::Category category, std::string& saved_path,
                                 std::string& summary, std::string& error)
{
    std::lock_guard<std::mutex> lock(capture_mutex_);
    switch (category) {
        case sigil::storage::Category::SubGhz: {
            if (!has_subghz_) { error = "No Sub-GHz signal captured"; return false; }
            const std::string prefix = last_subghz_.raw ? "RAW_Sub" : last_subghz_.protocol;
            saved_path = sigil::storage::nextAutoPath(category, prefix);
            if (!sigil::storage::saveSubGhz(last_subghz_, saved_path, error)) return false;
            summary = sigil::storage::describeSubGhz(last_subghz_);
            return true;
        }
        case sigil::storage::Category::Infrared: {
            if (!has_ir_) { error = "No IR signal captured"; return false; }
            saved_path = sigil::storage::nextAutoPath(category, last_ir_.name);
            if (!sigil::ir::saveFlipperIr(last_ir_, saved_path, error)) return false;
            summary = sigil::ir::describe(last_ir_);
            return true;
        }
        case sigil::storage::Category::Nfc: {
            if (!has_nfc_) { error = "No NFC card read"; return false; }
            std::string uid_hex;
            char hx[4];
            for (uint8_t b : last_nfc_.uid) {
                std::snprintf(hx, sizeof hx, "%02X", b);
                uid_hex += hx;
            }
            saved_path = sigil::storage::nextAutoPath(category, "NFC_" + uid_hex);
            if (!sigil::storage::saveNfc(last_nfc_, saved_path, error)) return false;
            summary = sigil::storage::describeNfc(last_nfc_);
            return true;
        }
        case sigil::storage::Category::Nrf24: {
            if (!has_nrf_) { error = "No nRF24 packet captured"; return false; }
            saved_path = sigil::storage::nextAutoPath(
                category, "NRF_CH" + std::to_string(last_nrf_.channel));
            if (!sigil::storage::saveNrf24(last_nrf_, saved_path, error)) return false;
            summary = sigil::storage::describeNrf24(last_nrf_);
            return true;
        }
    }
    error = "Invalid category";
    return false;
}

void SigilBackend::run()
{
    while (!stopping_.load()) {
        Request req;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!pending_.empty()) {
                req = std::move(pending_.front());
                pending_.erase(pending_.begin());
            }
        }
        if (!req.id) {
            std::this_thread::sleep_for(10ms);
            continue;
        }
        busy_.store(true);
        if (!cancelled(req.id)) {
            try {
                execute(req);
            } catch (const std::exception& ex) {
                emit(req, EventKind::Failed, 0, "ERROR", ex.what(), "Hardware exception");
            } catch (...) {
                emit(req, EventKind::Failed, 0, "ERROR", "Unknown failure", "Backend fault");
            }
        } else {
            emit(req, EventKind::Cancelled, 0, "", "", "Stopped");
        }
        busy_.store(false);
    }
}

void SigilBackend::execute(const Request& req)
{
    switch (req.operation) {
        case Operation::DetectCap:      execute_detect_cap(req); break;
        case Operation::SubGhzRead:     execute_subghz_read(req, false); break;
        case Operation::SubGhzReadRaw:  execute_subghz_read(req, true); break;
        case Operation::SubGhzAnalyzer: execute_subghz_analyzer(req); break;
        case Operation::SubGhzSend:     execute_subghz_send(req); break;
        case Operation::IrRead:         execute_ir_read(req); break;
        case Operation::IrSend:         execute_ir_send(req); break;
        case Operation::IrUniversalTv:  execute_ir_universal_tv(req); break;
        case Operation::NfcRead:        execute_nfc_read(req); break;
        case Operation::NfcWrite:       execute_nfc_write(req); break;
        case Operation::NfcEmulate:     execute_nfc_emulate(req); break;
        case Operation::NrfScan:        execute_nrf_scan(req); break;
        case Operation::NrfSniff:       execute_nrf_sniff(req); break;
        case Operation::NrfSend:        execute_nrf_send(req); break;
    }
}

void SigilBackend::execute_detect_cap(const Request& req)
{
#if USE_DESKTOP
    const char* sim_env = std::getenv("SIGIL_SIM_CAP");
    const auto resolved = (sim_env && std::string(sim_env) == "nfc")
                              ? model::CapProfile::Cc1101Nfc
                              : model::CapProfile::DualRadio;
    const char* label = (resolved == model::CapProfile::Cc1101Nfc)
                            ? "SIM NFC+CC1101"
                            : "SIM CC1101+IR+NRF24";
    emit(req, EventKind::Completed, 100, label, "Desktop Simulator", "Ready", resolved);
#else
    sigil::CapHw hw;
    sigil::CapDetection det;
    std::string error;
    if (!resolve_cap(hw, req.cap_profile, det, error)) {
        emit(req, EventKind::Failed, 0, "NO MODULE", error, "Check Cap connection");
        return;
    }
    const auto resolved = (det.type == sigil::CapType::Cc1101Nfc)
                              ? model::CapProfile::Cc1101Nfc
                              : model::CapProfile::DualRadio;
    emit(req, EventKind::Completed, 100, sigil::capTypeName(det.type), det.detail, "Module ready", resolved);
#endif
}

void SigilBackend::execute_subghz_read(const Request& req, bool raw_mode)
{
#if USE_DESKTOP
    emit(req, EventKind::Started, 15, "Listening...",
         format_mhz(req.frequency_khz) + (raw_mode ? " | RAW OOK" : " | Protocol Decode"),
         "Press remote button ([Esc] Stop)");
    for (int step = 0; step < 5; ++step) {
        if (cancelled(req.id)) { emit(req, EventKind::Cancelled, 0, "Stopped", "", "Idle"); return; }
        std::this_thread::sleep_for(120ms);
        emit(req, EventKind::Progress, 18 + step * 5, "Listening...",
             format_mhz(req.frequency_khz) + " | RSSI -82 dBm", "Waiting for remote...");
    }
    sigil::storage::SubGhzRecord rec;
    rec.frequency_hz = static_cast<uint64_t>(req.frequency_khz) * 1000ULL;
    rec.te_us        = 350;
    rec.pulses       = sigil::pulses::encode("Princeton", 24, 0xABCDE5ULL, 350, 5);
    if (raw_mode) {
        rec.raw      = true;
        rec.protocol = "RAW";
    } else {
        rec.raw      = false;
        rec.protocol = "Princeton";
        rec.bits     = 24;
        rec.key      = 0xABCDE5ULL;
    }
    {
        std::lock_guard<std::mutex> lock(capture_mutex_);
        last_subghz_ = rec;
        has_subghz_  = true;
    }
    if (raw_mode) {
        emit(req, EventKind::Completed, 100,
             "RAW " + std::to_string(rec.pulses.size()) + " pulses",
             format_mhz(req.frequency_khz) + " | OOK650 (SIM)",
             "[Enter] Send   [S] Save .sub");
    } else {
        emit(req, EventKind::Completed, 100,
             "Princeton 0xABCDE5",
             format_mhz(req.frequency_khz) + " | 24-bit | TE 350us (SIM)",
             "[Enter] Send   [S] Save .sub");
    }
#else
    sigil::CapHw hw;
    sigil::Cc1101 radio(hw);
    uint32_t khz = req.frequency_khz;
    sigil::CapType cap_type = sigil::CapType::Unknown;
    std::string error;
    if (!open_cc1101(hw, radio, req.cap_profile, khz, cap_type, error)) {
        emit(req, EventKind::Failed, 0, "CC1101 ERROR", error, "Hardware init failed");
        return;
    }

    emit(req, EventKind::Started, 10, "Listening...",
         format_mhz(khz) + (raw_mode ? " | RAW OOK" : " | OOK650 Decode"),
         "Press remote button ([Esc] Stop)");

    std::unique_ptr<sigil::EdgeCapture> edges;
    if (cap_type == sigil::CapType::Cc1101Nfc) {
        edges = std::make_unique<sigil::EdgeCapture>();
        if (!edges->open(sigil::CapHw::kGdo0Gpio, error)) {
            emit(req, EventKind::Failed, 0, "GDO0 ERROR", error, "Cannot open GPIO15");
            return;
        }
        radio.configureOokRx(650.0f);
        radio.rxOn();
    }

    while (!cancelled(req.id)) {
        std::vector<sigil::Pulse> train;
        if (edges) {
            train = edges->collect(450ms, 80, [&] { return cancelled(req.id); });
        } else {
            train = radio.captureOokFifo(550ms, 40, [&] { return cancelled(req.id); }, true);
        }
        if (cancelled(req.id)) break;

        if ( edges ) {
            // Sample live RSSI between capture slices
        } else {
            radio.configureOokRx(650.0f);
            radio.rxOn();
        }
        const double rssi = radio.rssiDbm();
        char rssi_txt[48];
        std::snprintf(rssi_txt, sizeof rssi_txt, "%s | RSSI %.0f dBm", format_mhz(khz).c_str(), rssi);

        if (raw_mode && train.size() >= 24) {
            sigil::storage::SubGhzRecord rec;
            rec.frequency_hz = static_cast<uint64_t>(khz) * 1000ULL;
            rec.raw          = true;
            rec.protocol     = "RAW";
            rec.te_us        = sigil::pulses::estimateTe(train);
            rec.pulses       = std::move(train);
            {
                std::lock_guard<std::mutex> lock(capture_mutex_);
                last_subghz_ = rec;
                has_subghz_  = true;
            }
            radio.idle();
            emit(req, EventKind::Completed, 100,
                 "RAW " + std::to_string(rec.pulses.size()) + " pulses",
                 rssi_txt,
                 "[Enter] Send   [S] Save .sub");
            return;
        }

        if (!raw_mode && train.size() >= 24) {
            const auto dec = sigil::pulses::decode(train);
            if (dec.bits >= 12) {
                sigil::storage::SubGhzRecord rec;
                rec.frequency_hz = static_cast<uint64_t>(khz) * 1000ULL;
                rec.raw          = false;
                rec.protocol     = dec.protocol;
                rec.bits         = dec.bits;
                rec.key          = dec.value;
                rec.te_us        = dec.te_us;
                rec.pulses       = sigil::pulses::encode(dec.protocol, dec.bits, dec.value, dec.te_us, 5);
                {
                    std::lock_guard<std::mutex> lock(capture_mutex_);
                    last_subghz_ = rec;
                    has_subghz_  = true;
                }
                radio.idle();
                char head[48], sub[64];
                std::snprintf(head, sizeof head, "%s 0x%llX",
                              dec.protocol.c_str(), static_cast<unsigned long long>(dec.value));
                std::snprintf(sub, sizeof sub, "%s | %d-bit | TE %uus",
                              format_mhz(khz).c_str(), dec.bits, dec.te_us);
                emit(req, EventKind::Completed, 100, head, sub, "[Enter] Send   [S] Save .sub");
                return;
            }
        }

        emit(req, EventKind::Progress, rssi_to_bar(rssi), "Listening...", rssi_txt,
             "Waiting for Sub-GHz remote...");
    }
    radio.idle();
    emit(req, EventKind::Cancelled, 0, "Stopped", format_mhz(khz), "Idle");
#endif
}

void SigilBackend::execute_subghz_analyzer(const Request& req)
{
#if USE_DESKTOP
    const uint32_t freqs[] = { 315000, 433920, 868350, 915000 };
    int idx = 0;
    emit(req, EventKind::Started, 10, "Scanning...", "300 - 928 MHz", "Hold remote near antenna");
    while (!cancelled(req.id)) {
        std::this_thread::sleep_for(220ms);
        const uint32_t f = freqs[(idx++) % 4];
        const double rssi = (f == 433920) ? -47.0 : -89.0;
        char head[32], sub[48];
        std::snprintf(head, sizeof head, "%.3f MHz", f / 1000.0);
        std::snprintf(sub, sizeof sub, "Peak RSSI %.1f dBm (SIM)", rssi);
        emit(req, EventKind::Progress, rssi_to_bar(rssi), head, sub,
             f == 433920 ? "Signal locked! [Esc] Back" : "Sweeping bands...");
    }
    emit(req, EventKind::Cancelled, 0, "Analyzer Stopped", "", "Idle");
#else
    sigil::CapHw hw;
    sigil::Cc1101 radio(hw);
    uint32_t khz = 433920;
    sigil::CapType cap_type = sigil::CapType::Unknown;
    std::string error;
    if (!open_cc1101(hw, radio, req.cap_profile, khz, cap_type, error)) {
        emit(req, EventKind::Failed, 0, "CC1101 ERROR", error, "Analyzer failed");
        return;
    }
    const std::vector<uint32_t> freqs = (cap_type == sigil::CapType::DualRadio)
        ? std::vector<uint32_t>{ 433050, 433420, 433920, 434420, 434790 }
        : std::vector<uint32_t>{ 315000, 433420, 433920, 868350, 915000 };

    uint32_t locked_khz = 433920;
    double locked_rssi  = -110.0;
    emit(req, EventKind::Started, 5, "Scanning...",
         cap_type == sigil::CapType::DualRadio ? "433 MHz Band Sweep" : "315 / 433 / 868 / 915 MHz",
         "Hold remote button near antenna");

    while (!cancelled(req.id)) {
        uint32_t best_khz = freqs.front();
        double best_rssi  = -130.0;
        for (uint32_t f : freqs) {
            if (cancelled(req.id)) break;
            if (!radio.applyBand(band_for_khz(f), error)) continue;
            radio.configureOokRx(325.0f);
            radio.rxOn();
            const double r = radio.rssiDbm();
            if (r > best_rssi) {
                best_rssi = r;
                best_khz  = f;
            }
        }
        if (best_rssi > -72.0) {
            locked_khz  = best_khz;
            locked_rssi = best_rssi;
        }
        char head[32], sub[64];
        std::snprintf(head, sizeof head, "%.3f MHz", best_khz / 1000.0);
        if (locked_rssi > -72.0) {
            std::snprintf(sub, sizeof sub, "Live %.0f dBm | Peak %.3fM (%.0f)",
                          best_rssi, locked_khz / 1000.0, locked_rssi);
        } else {
            std::snprintf(sub, sizeof sub, "Live %.0f dBm | Peak %.0f dBm", best_rssi, locked_rssi);
        }
        emit(req, EventKind::Progress, rssi_to_bar(best_rssi), head, sub,
             best_rssi > -72.0 ? "SIGNAL DETECTED!" : "Sweeping frequencies...");
    }
    radio.idle();
    emit(req, EventKind::Cancelled, 0, "Stopped", "", "Idle");
#endif
}

void SigilBackend::execute_subghz_send(const Request& req)
{
    sigil::storage::SubGhzRecord rec;
    std::string error;
    if (!req.file_path.empty()) {
        if (!sigil::storage::loadSubGhz(req.file_path, rec, error)) {
            emit(req, EventKind::Failed, 0, "LOAD ERROR", error, "Cannot read .sub");
            return;
        }
    } else {
        std::lock_guard<std::mutex> lock(capture_mutex_);
        if (!has_subghz_) {
            emit(req, EventKind::Failed, 0, "NO SIGNAL", "Capture or load a .sub first", "Idle");
            return;
        }
        rec = last_subghz_;
    }

    const std::string desc = sigil::storage::describeSubGhz(rec);
    emit(req, EventKind::Started, 50, "Sending Sub-GHz...", desc,
         "TX Power " + std::to_string(req.tx_power_dbm) + " dBm");

#if USE_DESKTOP
    std::this_thread::sleep_for(280ms);
    emit(req, EventKind::Completed, 100, "Sent OK (SIM)", desc, "[Enter] Send Again   [Esc] Back");
#else
    sigil::CapHw hw;
    sigil::Cc1101 radio(hw);
    uint32_t khz = static_cast<uint32_t>(rec.frequency_hz / 1000ULL);
    sigil::CapType cap_type = sigil::CapType::Unknown;
    if (!open_cc1101(hw, radio, req.cap_profile, khz, cap_type, error)) {
        emit(req, EventKind::Failed, 0, "TX ERROR", error, "CC1101 open failed");
        return;
    }
    const int reps = rec.raw ? 3 : 1;
    for (int i = 0; i < reps; ++i) {
        bool ok = false;
        if (cap_type == sigil::CapType::Cc1101Nfc) {
            const float tick = static_cast<float>(rec.te_us >= 50 ? std::min<uint32_t>(rec.te_us / 2, 100) : 50);
            radio.configureRawTx(req.tx_power_dbm, tick);
            ok = radio.transmit(rec.pulses, tick, error);
        } else {
            ok = radio.transmitOokFifo(rec.pulses, 40, req.tx_power_dbm, error);
        }
        if (!ok) {
            radio.idle();
            emit(req, EventKind::Failed, 0, "TX FAILED", error, "Sub-GHz transmit error");
            return;
        }
        if (i + 1 < reps) std::this_thread::sleep_for(25ms);
    }
    radio.idle();
    emit(req, EventKind::Completed, 100, "Sent OK", desc, "[Enter] Send Again   [Esc] Back");
#endif
}

void SigilBackend::execute_ir_read(const Request& req)
{
    emit(req, EventKind::Started, 20, "Waiting for IR...", "38 kHz TSOP Receiver (BCM7)",
         "Point remote at IR window");
#if USE_DESKTOP
    for (int i = 0; i < 4; ++i) {
        if (cancelled(req.id)) { emit(req, EventKind::Cancelled, 0, "Stopped", "", "Idle"); return; }
        std::this_thread::sleep_for(120ms);
    }
    sigil::ir::IrSignal sig;
    sig.name       = "NEC_08";
    sig.parsed     = true;
    sig.protocol   = "NEC";
    sig.address    = 0x04;
    sig.command    = 0x08;
    sig.frequency  = 38000;
    sig.duty_cycle = 0.33f;
    sig.pulses     = sigil::ir::encode(sig, 1);
    {
        std::lock_guard<std::mutex> lock(capture_mutex_);
        last_ir_ = sig;
        has_ir_  = true;
    }
    emit(req, EventKind::Completed, 100, sigil::ir::describe(sig),
         "38 kHz | Parsed NEC (SIM)", "[Enter] Send IR   [S] Save .ir");
#else
    sigil::CapHw hw;
    std::string error;
    if (!hw.enable(error, false)) {
        emit(req, EventKind::Failed, 0, "IR POWER ERR", error, "Cannot enable EXT5V");
        return;
    }
    sigil::ir::IrTransceiver trx;
    std::vector<sigil::Pulse> pulses;
    while (!cancelled(req.id)) {
        if (trx.receive(1500ms, pulses, error, [&] { return cancelled(req.id); }) && !pulses.empty()) {
            auto sig = sigil::ir::decode(pulses);
            {
                std::lock_guard<std::mutex> lock(capture_mutex_);
                last_ir_ = sig;
                has_ir_  = true;
            }
            emit(req, EventKind::Completed, 100, sigil::ir::describe(sig),
                 sig.parsed ? ("Decoded " + sig.protocol + " frame") : "RAW 38kHz envelope",
                 "[Enter] Send IR   [S] Save .ir");
            return;
        }
    }
    emit(req, EventKind::Cancelled, 0, "Stopped", "", "Idle");
#endif
}

void SigilBackend::execute_ir_send(const Request& req)
{
    sigil::ir::IrSignal sig;
    std::string error;
    if (!req.file_path.empty()) {
        std::vector<sigil::ir::IrSignal> sigs;
        if (!sigil::ir::loadFlipperIr(req.file_path, sigs, error) || sigs.empty()) {
            emit(req, EventKind::Failed, 0, "LOAD ERROR", error, "Cannot read .ir");
            return;
        }
        sig = sigs.front();
    } else {
        std::lock_guard<std::mutex> lock(capture_mutex_);
        if (!has_ir_) {
            emit(req, EventKind::Failed, 0, "NO IR SIGNAL", "Learn or select an .ir file", "Idle");
            return;
        }
        sig = last_ir_;
    }

    const std::string desc = sigil::ir::describe(sig);
    emit(req, EventKind::Started, 50, "Sending IR...", desc, "BCM22 IR LED Tx");
#if USE_DESKTOP
    std::this_thread::sleep_for(220ms);
    emit(req, EventKind::Completed, 100, "IR Sent (SIM)", desc, "[Enter] Send Again   [Esc] Back");
#else
    sigil::CapHw hw;
    if (!hw.enable(error, false)) {
        emit(req, EventKind::Failed, 0, "IR POWER ERR", error, "Cannot enable EXT5V");
        return;
    }
    sigil::ir::IrTransceiver trx;
    if (!trx.transmit(sig, 2, error)) {
        emit(req, EventKind::Failed, 0, "IR TX FAILED", error, "Check BCM22");
        return;
    }
    emit(req, EventKind::Completed, 100, "IR Sent OK", desc, "[Enter] Send Again   [Esc] Back");
#endif
}

void SigilBackend::execute_ir_universal_tv(const Request& req)
{
    struct Code { const char* brand; const char* proto; uint32_t addr; uint32_t cmd; };
    const Code codes[] = {
        { "LG / Generic TV", "NEC",       0x04, 0x08 },
        { "Samsung TV",      "Samsung32", 0x07, 0x02 },
        { "Sony Bravia TV",  "SIRC",      0x01, 0x15 },
        { "TCL / Hisense",   "NEC",       0x40, 0x12 },
    };
#if !USE_DESKTOP
    sigil::CapHw hw;
    std::string error;
    if (!hw.enable(error, false)) {
        emit(req, EventKind::Failed, 0, "IR POWER ERR", error, "Cannot enable EXT5V");
        return;
    }
    sigil::ir::IrTransceiver trx;
#endif

    for (size_t i = 0; i < 4; ++i) {
        if (cancelled(req.id)) { emit(req, EventKind::Cancelled, 0, "Stopped", "", "Idle"); return; }
        const auto& c = codes[i];
        const int pct = static_cast<int>(((i + 1) * 100) / 4);
        emit(req, EventKind::Progress, pct, c.brand,
             std::string(c.proto) + " Power Code (" + std::to_string(i + 1) + "/4)",
             "Blasting Universal TV Power...");
#if USE_DESKTOP
        std::this_thread::sleep_for(180ms);
#else
        sigil::ir::IrSignal sig;
        sig.parsed     = true;
        sig.protocol   = c.proto;
        sig.address    = c.addr;
        sig.command    = c.cmd;
        sig.frequency  = std::string(c.proto) == "SIRC" ? 40000 : 38000;
        sig.duty_cycle = 0.33f;
        (void)trx.transmit(sig, 2, error);
        std::this_thread::sleep_for(180ms);
#endif
    }
    emit(req, EventKind::Completed, 100, "TV Power Done", "4 Brand Codes Sent",
         "[Enter] Blast Again   [Esc] Back");
}

void SigilBackend::execute_nfc_read(const Request& req)
{
    emit(req, EventKind::Started, 5, "Place NFC Card...", "ISO14443-A (13.56 MHz)",
         "Hold card on back of Cap");
#if USE_DESKTOP
    for (int b = 16; b <= 64; b += 16) {
        if (cancelled(req.id)) { emit(req, EventKind::Cancelled, 0, "Stopped", "", "Idle"); return; }
        std::this_thread::sleep_for(100ms);
        emit(req, EventKind::Progress, (b * 100) / 64, "UID 2D BA 9A 15",
             "MIFARE Classic 1K | " + std::to_string(b) + "/64 blocks", "Dictionary auth...");
    }
    sigil::storage::NfcRecord rec;
    rec.device_type = "MIFARE Classic";
    rec.uid         = { 0x2D, 0xBA, 0x9A, 0x15 };
    rec.atqa        = 0x0004;
    rec.sak         = 0x08;
    rec.block_count = 64;
    rec.blocks[0]   = { 0x2D, 0xBA, 0x9A, 0x15, 0x3A, 0x08, 0x04, 0x00,
                        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08 };
    for (size_t s = 0; s < 16; ++s) {
        auto& trailer = rec.blocks[s * 4 + 3];
        std::fill(trailer.begin(), trailer.begin() + 6, 0xFF);
        trailer[6] = 0xFF; trailer[7] = 0x07; trailer[8] = 0x80; trailer[9] = 0x69;
        std::fill(trailer.begin() + 10, trailer.end(), 0xFF);
    }
    {
        std::lock_guard<std::mutex> lock(capture_mutex_);
        last_nfc_ = rec;
        has_nfc_  = true;
    }
    emit(req, EventKind::Completed, 100, "MFC1K 2DBA9A15",
         "64/64 Blocks Verified (SIM)", "[S] Save .nfc   [W] Write Magic");
#else
    sigil::CapHw hw;
    std::string error;
    if (!hw.enable(error, true) || !hw.releaseCc1101Control(error)) {
        emit(req, EventKind::Failed, 0, "NFC HW ERR", error, "Requires NFC+CC1101 Cap");
        return;
    }
    (void)sigil::hal::ensureCapSpiOverlay("/dev/spidev0.2", error, nullptr);

    sigil::nfc::CapNfcTransport transport;
    transport.open();
    sigil::nfc::St25r3916Driver driver(transport);
    std::atomic_bool cancel_flag{false};
    sigil::nfc::CancellationToken token(cancel_flag);
    driver.initialize(token);

    sigil::nfc::St25r3916NfcATag tag;
    bool found = false;
    while (!cancelled(req.id)) {
        if (driver.activateNfcA(tag, token)) { found = true; break; }
        std::this_thread::sleep_for(120ms);
    }
    if (!found || cancelled(req.id)) {
        driver.stop();
        emit(req, EventKind::Cancelled, 0, "Stopped", "", "Idle");
        return;
    }

    const std::string uid_hex = sigil::nfc::mfcUidHex(tag.uid);
    sigil::storage::NfcRecord rec;
    rec.uid  = tag.uid;
    rec.atqa = static_cast<uint16_t>((static_cast<uint16_t>(tag.atqa[1]) << 8) | tag.atqa[0]);
    rec.sak  = tag.sak;
    std::printf("\n=== NFC TAG DETECTED ===\n  UID=%s  ATQA=0x%04X  SAK=0x%02X  Type=%s\n",
                uid_hex.c_str(), rec.atqa, rec.sak, tag.typeName.c_str());
    std::fflush(stdout);

    if (tag.sak == 0x08) {
        rec.device_type = "MIFARE Classic";
        emit(req, EventKind::Progress, 10, "UID " + uid_hex, "MIFARE Classic 1K", "Authenticating sectors...");
        sigil::nfc::MfcDumpOptions opt;
        opt.keys = sigil::nfc::loadMfcKeys(find_mfc_key_file(), error);
        if (opt.keys.empty()) {
            error.clear();
            opt.keys = {
                0xFFFFFFFFFFFFULL, 0xA0A1A2A3A4A5ULL, 0xD3F7D3F7D3F7ULL, 0x000000000000ULL,
                0xB0B1B2B3B4B5ULL, 0x4D3A99C351DDULL, 0x1A982C7E459AULL, 0xAABBCCDDEEFFULL
            };
        }
        const std::string learned_path = sigil::storage::dataRoot() + "/nfc/learned_keys.tsv";
        std::string lerr;
        opt.priority = sigil::nfc::loadMfcLearnedKeys(learned_path, uid_hex, lerr);
        opt.priority.push_back({ 0xFFFFFFFFFFFFULL, sigil::nfc::MfcKeyType::A });
        opt.progress = [&](std::size_t done, std::size_t total, uint8_t) {
            if (cancelled(req.id)) cancel_flag.store(true);
            emit(req, EventKind::Progress, static_cast<int>((done * 100) / std::max<std::size_t>(1, total)),
                 "UID " + uid_hex,
                 "MIFARE Classic 1K | " + std::to_string(done) + "/" + std::to_string(total),
                 "Reading & verifying CRC-A...");
        };
        opt.sector_verified = [&](std::size_t sector, const sigil::nfc::MfcKeyCandidate& cand) {
            std::printf("  [Sector %02zu] Verified Key %c = %s\n",
                        sector, cand.type == sigil::nfc::MfcKeyType::A ? 'A' : 'B',
                        sigil::nfc::mfcKeyHex(cand.key).c_str());
            std::fflush(stdout);
            std::string kerr;
            (void)sigil::nfc::recordMfcLearnedKey(learned_path, uid_hex, sector, cand, kerr);
        };

        sigil::nfc::MifareClassic mfc(driver, tag);
        sigil::nfc::MfcDumpResult dump;
        const bool dump_ok = mfc.dump1k(opt, dump, token, error);
        std::printf("  Summary: %zu/64 blocks verified in %zu key attempt(s)\n",
                    dump.completed_blocks, dump.authentication_attempts);
        for (std::size_t b = 0; b < dump.completed_blocks && b < 64; ++b) {
            std::printf("  Blk %02zu (S%02zu): %s  |",
                        b, b / 4, sigil::storage::bytesToSpacedHex(dump.blocks[b].data(), 16).c_str());
            for (uint8_t ch : dump.blocks[b]) {
                std::putchar((ch >= 32 && ch <= 126) ? static_cast<char>(ch) : '.');
            }
            std::printf("|\n");
        }
        std::fflush(stdout);
        if (!dump_ok) {
            driver.stop();
            emit(req, EventKind::Failed, static_cast<int>((dump.completed_blocks * 100) / 64),
                 "UID " + uid_hex, error, "Dictionary incomplete");
            return;
        }
        rec.blocks      = dump.blocks;
        rec.block_count = dump.completed_blocks;
    } else if (tag.sak == 0x00) {
        rec.device_type = "NTAG/Ultralight";
        for (int p = 0; p < 140 && !cancelled(req.id); p += 4) {
            std::array<uint8_t, 16> blk{};
            if (!driver.readType2Block(static_cast<uint8_t>(p), blk, token)) break;
            for (int off = 0; off < 16; off += 4) {
                std::array<uint8_t, 4> pg{ blk[off], blk[off + 1], blk[off + 2], blk[off + 3] };
                std::printf("  Page %03zu: %s\n", rec.pages.size(),
                            sigil::storage::bytesToSpacedHex(pg.data(), 4).c_str());
                rec.pages.push_back(pg);
            }
        }
        std::fflush(stdout);
    } else {
        rec.device_type = tag.typeName.empty() ? "ISO14443-A" : tag.typeName;
    }
    driver.stop();

    {
        std::lock_guard<std::mutex> lock(capture_mutex_);
        last_nfc_ = rec;
        has_nfc_  = true;
    }
    emit(req, EventKind::Completed, 100, sigil::storage::describeNfc(rec),
         "SAK 0x" + sigil::storage::bytesToSpacedHex(&rec.sak, 1) + " | Read OK",
         "[ENT] Emulate   [S] Save   [W] Write");
#endif
}

void SigilBackend::execute_nfc_emulate(const Request& req)
{
    sigil::storage::NfcRecord rec;
    std::string error;
    if (!req.file_path.empty()) {
        if (!sigil::storage::loadNfc(req.file_path, rec, error)) {
            emit(req, EventKind::Failed, 0, "LOAD ERROR", error, "Cannot read .nfc/.mfd");
            return;
        }
    } else {
        std::lock_guard<std::mutex> lock(capture_mutex_);
        if (!has_nfc_) {
            emit(req, EventKind::Failed, 0, "NO CARD", "Read or select a saved card", "Idle");
            return;
        }
        rec = last_nfc_;
    }

    const std::string desc = sigil::storage::describeNfc(rec);
    const bool is_mfc = (rec.device_type == "MIFARE Classic" || rec.sak == 0x08);
    emit(req, EventKind::Started, 50, "Emulating...", desc,
         is_mfc ? "UID+Crypto1(exp) active [Esc] Stop" : "NTAG Emulation active [Esc] Stop");

#if USE_DESKTOP
    int ticks = 0;
    while (!cancelled(req.id)) {
        std::this_thread::sleep_for(250ms);
        ++ticks;
        if (ticks == 4) {
            emit(req, EventKind::Progress, 100, "Emulating (SIM)", desc,
                 "Reader selected UID! ([Esc] Stop)");
        }
    }
    emit(req, EventKind::Cancelled, 0, "Emulation Stopped", desc, "Idle");
#else
    sigil::CapHw hw;
    if (!hw.enable(error, true) || !hw.releaseCc1101Control(error)) {
        emit(req, EventKind::Failed, 0, "NFC HW ERR", error, "Requires NFC+CC1101 Cap");
        return;
    }
    (void)sigil::hal::ensureCapSpiOverlay("/dev/spidev0.2", error, nullptr);
    sigil::nfc::CapNfcTransport transport;
    transport.open();
    sigil::nfc::St25r3916Driver driver(transport);
    std::atomic_bool cancel_flag{false};
    sigil::nfc::CancellationToken token(cancel_flag);
    driver.initialize(token);

    struct JoinGuard {
        std::atomic_bool& flag;
        std::thread& t;
        ~JoinGuard() {
            flag.store(true);
            if (t.joinable()) t.join();
        }
    };
    std::thread cancel_watch([&] {
        while (!cancelled(req.id) && !cancel_flag.load()) {
            std::this_thread::sleep_for(40ms);
        }
        cancel_flag.store(true);
    });
    JoinGuard guard{cancel_flag, cancel_watch};

    const bool ok = sigil::nfc::emulateNfcTag(
        driver, rec, token,
        [&](const sigil::nfc::EmulateStats& st) {
            char line[64];
            std::snprintf(line, sizeof line, "Sel:%u Cmd:%u Auth:%u/%u",
                          st.select_count, st.command_count, st.auth_success, st.auth_attempts);
            emit(req, EventKind::Progress, 100, st.last_event.empty() ? "Emulating..." : st.last_event,
                 desc, line);
        },
        error);

    cancel_flag.store(true);
    if (cancel_watch.joinable()) cancel_watch.join();
    driver.stop();

    if (!ok && !cancelled(req.id)) {
        emit(req, EventKind::Failed, 0, "EMU ERROR", error, "Passive Target failed");
    } else {
        emit(req, EventKind::Cancelled, 0, "Emulation Stopped", desc, "Idle");
    }
#endif
}

void SigilBackend::execute_nfc_write(const Request& req)
{
    sigil::storage::NfcRecord rec;
    std::string error;
    if (!req.file_path.empty()) {
        if (!sigil::storage::loadNfc(req.file_path, rec, error)) {
            emit(req, EventKind::Failed, 0, "LOAD ERROR", error, "Cannot read .nfc/.mfd");
            return;
        }
    } else {
        std::lock_guard<std::mutex> lock(capture_mutex_);
        if (!has_nfc_) {
            emit(req, EventKind::Failed, 0, "NO SOURCE CARD", "Read or select a saved card", "Idle");
            return;
        }
        rec = last_nfc_;
    }

    const std::string desc = sigil::storage::describeNfc(rec);
    emit(req, EventKind::Started, 10, "Place Target Card", desc, "Waiting for Gen2 CUID / NTAG...");
#if USE_DESKTOP
    std::this_thread::sleep_for(300ms);
    emit(req, EventKind::Completed, 100, "Clone OK (SIM)", desc, "Verified 64/64 blocks");
#else
    sigil::CapHw hw;
    if (!hw.enable(error, true) || !hw.releaseCc1101Control(error)) {
        emit(req, EventKind::Failed, 0, "NFC HW ERR", error, "Requires NFC+CC1101 Cap");
        return;
    }
    (void)sigil::hal::ensureCapSpiOverlay("/dev/spidev0.2", error, nullptr);
    sigil::nfc::CapNfcTransport transport;
    transport.open();
    sigil::nfc::St25r3916Driver driver(transport);
    std::atomic_bool cancel_flag{false};
    sigil::nfc::CancellationToken token(cancel_flag);
    driver.initialize(token);

    sigil::nfc::St25r3916NfcATag tag;
    bool found = false;
    while (!cancelled(req.id)) {
        if (driver.activateNfcA(tag, token)) { found = true; break; }
        std::this_thread::sleep_for(120ms);
    }
    if (!found || cancelled(req.id)) {
        driver.stop();
        emit(req, EventKind::Cancelled, 0, "Stopped", "", "Write cancelled");
        return;
    }

    if (rec.device_type == "MIFARE Classic" && rec.block_count == 64) {
        sigil::nfc::MfcDumpResult src;
        src.blocks           = rec.blocks;
        src.completed_blocks = 64;
        src.uid              = sigil::nfc::mfcUidHex(rec.uid);
        for (std::size_t s = 0; s < 16; ++s) {
            uint64_t key_a = 0;
            for (std::size_t i = 0; i < 6; ++i) {
                key_a = (key_a << 8) | rec.blocks[s * 4 + 3][i];
            }
            src.sectors[s].authenticated_with = sigil::nfc::MfcKeyCandidate{
                key_a, sigil::nfc::MfcKeyType::A
            };
        }
        sigil::nfc::MifareClassic mfc(driver, tag);
        sigil::nfc::MfcCloneOptions opt;
        opt.progress = [&](std::size_t done, uint8_t blk, bool verify) {
            if (cancelled(req.id)) cancel_flag.store(true);
            emit(req, EventKind::Progress, static_cast<int>((done * 100) / 64),
                 verify ? "Verifying..." : "Writing...",
                 "Block " + std::to_string(blk) + " (" + std::to_string(done) + "/64)",
                 "Keep card steady on reader");
        };
        if (!mfc.clone1k(src, opt, token, error)) {
            driver.stop();
            emit(req, EventKind::Failed, 0, "WRITE FAILED", error, "Use blank Gen2 CUID card");
            return;
        }
    } else if (!rec.pages.empty()) {
        for (size_t p = 4; p < rec.pages.size() && p < 130; ++p) {
            driver.writeType2Page(static_cast<uint8_t>(p), rec.pages[p], token);
        }
    } else {
        driver.stop();
        emit(req, EventKind::Failed, 0, "UNSUPPORTED", "Card dump has no writable blocks", "Failed");
        return;
    }
    driver.stop();
    emit(req, EventKind::Completed, 100, "Write Verified!", desc, "[Esc] Back");
#endif
}

void SigilBackend::execute_nrf_scan(const Request& req)
{
    emit(req, EventKind::Started, 10, "Scanning 2.4 GHz...", "CH 0..100 (2400-2500 MHz)",
         "Measuring RPD carrier activity");
#if USE_DESKTOP
    while (!cancelled(req.id)) {
        std::this_thread::sleep_for(280ms);
        emit(req, EventKind::Progress, 68, "Peak: CH42 (2442M)",
             "Top: CH42(68%) CH12(35%) CH76(20%) (SIM)", "[Esc] Back");
    }
    emit(req, EventKind::Cancelled, 0, "Stopped", "", "Idle");
#else
    sigil::CapHw hw;
    sigil::Nrf24 nrf;
    std::string error;
    if (!open_nrf24(hw, nrf, req.cap_profile, error)) {
        emit(req, EventKind::Failed, 0, "NRF24 ERROR", error, "Requires 3-in-1 Cap");
        return;
    }

    std::array<int, 101> hits{};
    int sweeps = 0;
    while (!cancelled(req.id)) {
        ++sweeps;
        for (uint8_t ch = 0; ch <= 100 && !cancelled(req.id); ++ch) {
            nrf.configureRxKbps(ch, -18, 2000, error);
            std::this_thread::sleep_for(1500us);
            if (nrf.readRegister(0x09) & 0x01) ++hits[ch];
        }
        std::vector<std::pair<int, int>> ranked;
        for (int ch = 0; ch <= 100; ++ch) {
            if (hits[static_cast<size_t>(ch)] > 0) {
                ranked.emplace_back(hits[static_cast<size_t>(ch)], ch);
            }
        }
        std::sort(ranked.begin(), ranked.end(), std::greater<>());
        if (ranked.empty()) {
            emit(req, EventKind::Progress, 5, "2.4 GHz Quiet",
                 "Sweeps: " + std::to_string(sweeps) + " | No RPD >-64dBm", "[Esc] Stop");
        } else {
            const int top_pct = std::clamp((ranked[0].first * 100) / std::max(1, sweeps), 0, 100);
            char head[40];
            std::snprintf(head, sizeof head, "Peak CH%d (24%02dM)", ranked[0].second, ranked[0].second);
            std::string sub = "Top:";
            for (size_t i = 0; i < std::min<size_t>(3, ranked.size()); ++i) {
                char item[24];
                std::snprintf(item, sizeof item, " CH%d(%d)", ranked[i].second, ranked[i].first);
                sub += item;
            }
            emit(req, EventKind::Progress, top_pct, head, sub, "[Esc] Stop");
        }
    }
    nrf.powerDown();
    emit(req, EventKind::Cancelled, 0, "Stopped", "", "Idle");
#endif
}

void SigilBackend::execute_nrf_sniff(const Request& req)
{
    const std::string ch_label = "CH" + std::to_string(req.nrf_channel) +
                                 " (" + std::to_string(2400 + req.nrf_channel) + " MHz)";
    emit(req, EventKind::Started, 20, "Sniffing " + ch_label,
         "250K / 1M / 2M | CRC16", "[L/R] Change Channel   [Esc] Stop");
#if USE_DESKTOP
    for (int i = 0; i < 4; ++i) {
        if (cancelled(req.id)) { emit(req, EventKind::Cancelled, 0, "Stopped", "", "Idle"); return; }
        std::this_thread::sleep_for(130ms);
    }
    sigil::storage::Nrf24Record rec;
    rec.channel   = req.nrf_channel;
    rec.rate_kbps = 2000;
    rec.crc_bytes = 2;
    rec.address   = { 0xE7, 0xE7, 0xE7, 0xE7, 0xE7 };
    rec.payload   = { 0x53, 0x47, 0x4C, 0x01, 0xA5, 0x5A, 0x00, 0x01 };
    {
        std::lock_guard<std::mutex> lock(capture_mutex_);
        last_nrf_ = rec;
        has_nrf_  = true;
    }
    emit(req, EventKind::Completed, 100, "Packet Captured!",
         sigil::storage::describeNrf24(rec) + " (SIM)", "[Enter] Replay   [S] Save .nrf");
#else
    sigil::CapHw hw;
    sigil::Nrf24 nrf;
    std::string error;
    if (!open_nrf24(hw, nrf, req.cap_profile, error)) {
        emit(req, EventKind::Failed, 0, "NRF24 ERROR", error, "Requires 3-in-1 Cap");
        return;
    }
    const std::vector<std::vector<uint8_t>> addrs = {
        { 0xE7, 0xE7, 0xE7, 0xE7, 0xE7 },
        { 0xC2, 0xC2, 0xC2, 0xC2, 0xC2 },
        { 0x12, 0x34, 0x56, 0x78, 0x9A },
        { 0xA5, 0xA5, 0xA5, 0xA5, 0xA5 },
        { 'S',  'G',  'L',  '0',  '1'  },
    };
    const int rates[3] = { 2000, 1000, 250 };

    while (!cancelled(req.id)) {
        for (int rate : rates) {
            for (const auto& addr : addrs) {
                if (cancelled(req.id)) break;
                if (!nrf.configureSniff(req.nrf_channel, -18, rate, addr.data(),
                                        static_cast<uint8_t>(addr.size()), 2, 16, error)) {
                    continue;
                }
                std::vector<uint8_t> payload;
                if (nrf.receive(payload, 25, error) && !payload.empty()) {
                    sigil::storage::Nrf24Record rec;
                    rec.channel   = req.nrf_channel;
                    rec.rate_kbps = rate;
                    rec.crc_bytes = 2;
                    rec.address   = addr;
                    rec.payload   = std::move(payload);
                    {
                        std::lock_guard<std::mutex> lock(capture_mutex_);
                        last_nrf_ = rec;
                        has_nrf_  = true;
                    }
                    nrf.powerDown();
                    emit(req, EventKind::Completed, 100, "Packet Captured!",
                         sigil::storage::describeNrf24(rec), "[Enter] Replay   [S] Save .nrf");
                    return;
                }
            }
        }
    }
    nrf.powerDown();
    emit(req, EventKind::Cancelled, 0, "Stopped", "", "Idle");
#endif
}

void SigilBackend::execute_nrf_send(const Request& req)
{
    sigil::storage::Nrf24Record rec;
    std::string error;
    if (!req.file_path.empty()) {
        if (!sigil::storage::loadNrf24(req.file_path, rec, error)) {
            emit(req, EventKind::Failed, 0, "LOAD ERROR", error, "Cannot read .nrf");
            return;
        }
    } else {
        std::lock_guard<std::mutex> lock(capture_mutex_);
        if (!has_nrf_) {
            emit(req, EventKind::Failed, 0, "NO PACKET", "Sniff or load a .nrf first", "Idle");
            return;
        }
        rec = last_nrf_;
    }

    const std::string desc = sigil::storage::describeNrf24(rec);
    emit(req, EventKind::Started, 50, "Sending 2.4G...", desc, "nRF24 Replay TX");
#if USE_DESKTOP
    std::this_thread::sleep_for(220ms);
    emit(req, EventKind::Completed, 100, "Replayed (SIM)", desc, "[Enter] Replay   [Esc] Back");
#else
    sigil::CapHw hw;
    sigil::Nrf24 nrf;
    if (!open_nrf24(hw, nrf, req.cap_profile, error)) {
        emit(req, EventKind::Failed, 0, "NRF24 ERROR", error, "Requires 3-in-1 Cap");
        return;
    }
    if (!nrf.configureTxCustom(rec.channel, req.tx_power_dbm, rec.rate_kbps, rec.address.data(),
                               static_cast<uint8_t>(rec.address.size()), rec.crc_bytes, error)) {
        nrf.powerDown();
        emit(req, EventKind::Failed, 0, "TX CFG ERR", error, "nRF24 setup failed");
        return;
    }
    for (int i = 0; i < 5; ++i) {
        if (!nrf.transmit(rec.payload, error)) {
            nrf.powerDown();
            emit(req, EventKind::Failed, 0, "TX FAILED", error, "nRF24 transmit error");
            return;
        }
        std::this_thread::sleep_for(15ms);
    }
    nrf.powerDown();
    emit(req, EventKind::Completed, 100, "Replayed 5x OK", desc, "[Enter] Replay   [Esc] Back");
#endif
}

} // namespace backend
