/* SPDX-License-Identifier: MIT */
#pragma once

#include "cap_profile.h"
#include "storage/flipper_storage.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace backend {

enum class Operation {
    DetectCap,
    SubGhzRead,
    SubGhzReadRaw,
    SubGhzAnalyzer,
    SubGhzSend,
    IrRead,
    IrSend,
    IrUniversalTv,
    NfcRead,
    NfcWrite,
    NfcEmulate,
    NrfScan,
    NrfSniff,
    NrfSend,
};

enum class EventKind {
    Started,
    Progress,
    Completed,
    Failed,
    Cancelled,
};

struct Request {
    uint64_t id = 0;
    Operation operation = Operation::DetectCap;
    model::CapProfile cap_profile = model::CapProfile::Auto;
    uint32_t frequency_khz = 433920;
    int tx_power_dbm = -10;
    uint8_t nrf_channel = 42;
    std::string file_path; // optional saved file path for Send / Write operations
};

struct Event {
    uint64_t request_id = 0;
    Operation operation = Operation::DetectCap;
    EventKind kind = EventKind::Failed;
    int progress = 0;          // 0..100 for signal bar or block progress
    std::string primary;       // Main headline value (e.g. "Princeton 0xABCDE5", "NEC A:04 C:08")
    std::string secondary;     // Sub-headline (e.g. "433.92 MHz | 24-bit | TE 350us")
    std::string status;        // Bottom status line
    model::CapProfile detected_cap = model::CapProfile::Auto;
};

// Single background hardware worker. No LVGL calls cross this boundary.
class SigilBackend {
public:
    SigilBackend();
    ~SigilBackend();
    SigilBackend(const SigilBackend&) = delete;
    SigilBackend& operator=(const SigilBackend&) = delete;

    uint64_t submit(const Request& request);
    void cancel();
    std::vector<Event> drain_events();
    bool busy() const { return busy_.load(); }

    bool has_captured(sigil::storage::Category category) const;
    bool save_captured(sigil::storage::Category category, std::string& saved_path,
                       std::string& summary, std::string& error);

private:
    void run();
    void execute(const Request& req);
    void execute_detect_cap(const Request& req);
    void execute_subghz_read(const Request& req, bool raw_mode);
    void execute_subghz_analyzer(const Request& req);
    void execute_subghz_send(const Request& req);
    void execute_ir_read(const Request& req);
    void execute_ir_send(const Request& req);
    void execute_ir_universal_tv(const Request& req);
    void execute_nfc_read(const Request& req);
    void execute_nfc_write(const Request& req);
    void execute_nfc_emulate(const Request& req);
    void execute_nrf_scan(const Request& req);
    void execute_nrf_sniff(const Request& req);
    void execute_nrf_send(const Request& req);

    void emit(const Request& req, EventKind kind, int progress,
              const std::string& primary, const std::string& secondary,
              const std::string& status,
              model::CapProfile detected = model::CapProfile::Auto);
    bool cancelled(uint64_t request_id) const;

    mutable std::mutex mutex_;
    std::vector<Request> pending_;
    std::vector<Event> events_;
    std::thread worker_;
    std::atomic_bool stopping_{false};
    std::atomic_bool busy_{false};
    std::atomic_uint64_t next_id_{0};
    std::atomic_uint64_t cancel_id_{0};

    // Protected by capture_mutex_ so UI can press [S] Save at any time after capture completes.
    mutable std::mutex capture_mutex_;
    bool has_subghz_ = false;
    sigil::storage::SubGhzRecord last_subghz_;
    bool has_ir_ = false;
    sigil::ir::IrSignal last_ir_;
    bool has_nfc_ = false;
    sigil::storage::NfcRecord last_nfc_;
    bool has_nrf_ = false;
    sigil::storage::Nrf24Record last_nrf_;
};

} // namespace backend
