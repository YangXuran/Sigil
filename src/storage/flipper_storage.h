#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "core/pulse.h"
#include "ir/ir_protocol.h"

namespace sigil::storage {

enum class Category {
    SubGhz,
    Infrared,
    Nfc,
    Nrf24,
};

struct SavedEntry {
    std::string name;
    std::string path;
    std::string summary;
};

struct SubGhzRecord {
    std::string name;
    uint64_t frequency_hz = 433'920'000ULL;
    bool raw              = false;
    std::string protocol  = "RAW";
    int bits              = 0;
    uint64_t key          = 0;
    uint32_t te_us        = 350;
    std::vector<Pulse> pulses;
};

struct NfcRecord {
    std::string name;
    std::string device_type = "MIFARE Classic"; // "MIFARE Classic" or "NTAG/Ultralight"
    std::vector<uint8_t> uid;
    uint16_t atqa = 0x0004;
    uint8_t sak   = 0x08;
    // MIFARE Classic 1K: 64 x 16-byte blocks
    std::array<std::array<uint8_t, 16>, 64> blocks{};
    size_t block_count = 0;
    // Type 2 / NTAG: 4-byte pages
    std::vector<std::array<uint8_t, 4>> pages;
};

struct Nrf24Record {
    std::string name;
    uint8_t channel   = 42;
    int rate_kbps     = 2000;
    uint8_t crc_bytes = 2;
    std::vector<uint8_t> address = { 0xE7, 0xE7, 0xE7, 0xE7, 0xE7 };
    std::vector<uint8_t> payload;
};

std::string dataRoot();
std::string categoryDir(Category category);
std::string nextAutoPath(Category category, const std::string& prefix);

std::vector<SavedEntry> listSaved(Category category);
bool deleteSaved(const std::string& path, std::string& error);

// Sub-GHz (.sub Flipper format + legacy .cap reader)
bool saveSubGhz(const SubGhzRecord& record, const std::string& path, std::string& error);
bool loadSubGhz(const std::string& path, SubGhzRecord& record, std::string& error);
std::string describeSubGhz(const SubGhzRecord& record);

// NFC (.nfc Flipper format + .mfd binary reader/writer)
bool saveNfc(const NfcRecord& record, const std::string& path, std::string& error);
bool loadNfc(const std::string& path, NfcRecord& record, std::string& error);
std::string describeNfc(const NfcRecord& record);

// nRF24 (.nrf packet capture file)
bool saveNrf24(const Nrf24Record& record, const std::string& path, std::string& error);
bool loadNrf24(const std::string& path, Nrf24Record& record, std::string& error);
std::string describeNrf24(const Nrf24Record& record);

// Hex utilities
std::string bytesToSpacedHex(const uint8_t* data, size_t len);
std::vector<uint8_t> parseSpacedHex(const std::string& text);

}  // namespace sigil::storage
