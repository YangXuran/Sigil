#pragma once

#include "nfc/crypto1.h"
#include "nfc/st25r3916_driver.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace sigil::nfc {

enum class MfcKeyType { A, B };

struct MfcKeyCandidate {
    uint64_t key = 0;
    MfcKeyType type = MfcKeyType::A;
};

struct MfcSectorAccess {
    std::optional<MfcKeyCandidate> authenticated_with;
};

struct MfcDumpResult {
    static constexpr std::size_t kBlocks = 64;
    std::array<std::array<uint8_t, 16>, kBlocks> blocks{};
    std::array<MfcSectorAccess, 16> sectors{};
    std::size_t completed_blocks = 0;
    std::size_t authentication_attempts = 0;
    std::string uid;
    bool brute_force_used = false;
};

struct MfcDumpOptions {
    std::vector<uint64_t> keys;
    std::vector<MfcKeyCandidate> priority;
    // Brute force is opt-in and resumes independently at each sector's next untried key.
    bool brute_force = false;
    std::array<uint64_t, 16> brute_next_key{};
    std::array<uint64_t, 16> brute_end_key = [] {
        std::array<uint64_t, 16> ends{};
        ends.fill(0xFFFFFFFFFFFFULL);
        return ends;
    }();
    // completed is in verified blocks, not a percentage or a simulated timer value.
    std::function<void(std::size_t completed, std::size_t total, uint8_t next_block)> progress;
    // Called only after authentication and all four encrypted block reads have passed verification.
    std::function<void(std::size_t sector, const MfcKeyCandidate& candidate)> sector_verified;
    // next_key is the next untried candidate; attempts includes both Key A and Key B trials.
    std::function<void(std::size_t sector, uint64_t next_key, std::size_t attempts)> brute_progress;
};

struct MfcCloneOptions {
    // completed counts blocks written and read back; verify_stage distinguishes the final pass.
    std::function<void(std::size_t completed, uint8_t block, bool verify_stage)> progress;
};

// Shared, read-only MIFARE Classic access. A successful authentication proves both At and its
// encrypted parity. Every returned block additionally has valid encrypted parity and CRC-A.
class MifareClassic {
public:
    MifareClassic(St25r3916Driver& driver, St25r3916NfcATag& tag) : driver_(driver), tag_(tag) {}

    bool authenticate(uint8_t block, uint64_t key, MfcKeyType type, Crypto1& cipher,
                      const CancellationToken& cancellation, std::string& error);
    bool readAuthenticatedBlock(uint8_t block, Crypto1& cipher, std::array<uint8_t, 16>& data,
                                const CancellationToken& cancellation, std::string& error);
    bool readBlock(uint8_t block, uint64_t key, MfcKeyType type, std::array<uint8_t, 16>& data,
                   const CancellationToken& cancellation, std::string& error);
    bool dump1k(const MfcDumpOptions& options, MfcDumpResult& result,
                const CancellationToken& cancellation, std::string& error);
    // Full-card copy to a Gen2/CUID target. The caller must obtain an explicit UI confirmation.
    bool clone1k(const MfcDumpResult& source, const MfcCloneOptions& options,
                 const CancellationToken& cancellation, std::string& error);

private:
    bool writeAuthenticatedBlock(uint8_t block, Crypto1& cipher, const std::array<uint8_t, 16>& data,
                                 const CancellationToken& cancellation, std::string& error);
    bool writeBlock(uint8_t block, uint64_t key, MfcKeyType type, const std::array<uint8_t, 16>& data,
                    const CancellationToken& cancellation, std::string& error);
    bool writeCuidBlock0(const std::array<uint8_t, 16>& data,
                         const CancellationToken& cancellation, std::string& error);
    bool readCuidBlock0(std::array<uint8_t, 16>& data,
                        const CancellationToken& cancellation, std::string& error);

    St25r3916Driver& driver_;
    St25r3916NfcATag& tag_;
};

std::vector<uint64_t> loadMfcKeys(const std::string& path, std::string& error);
std::string mfcKeyHex(uint64_t key);
std::string mfcUidHex(const std::vector<uint8_t>& uid);
// Pure dump checks shared by the parser, clone preflight, and non-card tests.
bool validateMfcCloneSource(const MfcDumpResult& dump, std::string& error);
std::size_t countMfcValueBlocks(const MfcDumpResult& dump);
// Writes only a complete, verified result. Callers choose the final destination explicitly.
bool saveMfcDump(const MfcDumpResult& dump, const St25r3916NfcATag& tag,
                 const std::string& output_prefix, std::string& error);

} // namespace sigil::nfc
