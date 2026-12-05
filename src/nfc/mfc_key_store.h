#pragma once

#include "nfc/mifare_classic.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sigil::nfc {

inline constexpr uint64_t kMfcKeyspaceSize = 1ULL << 48;

struct MfcBruteState {
    uint64_t next_key = 0;
    std::size_t attempts = 0;
    uint64_t range_start = 0;
    uint64_t range_end = 0xFFFFFFFFFFFFULL;
};

// The learned-key file is deliberately separate from the public dictionary. Records are
// UID/sector specific on disk; the loader returns same-UID keys first, then global candidates.
// Missing files are normal and return an empty result. Malformed files return an error.
std::vector<MfcKeyCandidate> loadMfcLearnedKeys(const std::string& path, const std::string& uid,
                                                std::string& error);
bool recordMfcLearnedKey(const std::string& path, const std::string& uid, std::size_t sector,
                         const MfcKeyCandidate& candidate, std::string& error);

// Resume positions identify the next untried 48-bit candidate. kMfcKeyspaceSize means exhausted
// or completed. State is maintained independently for every UID and sector.
std::array<MfcBruteState, 16> loadMfcBruteStates(const std::string& path, const std::string& uid,
                                                 uint64_t range_start, uint64_t range_end,
                                                 std::string& error);
bool saveMfcBruteState(const std::string& path, const std::string& uid, std::size_t sector,
                       uint64_t next_key, std::size_t attempts, uint64_t range_start,
                       uint64_t range_end, std::string& error);

} // namespace sigil::nfc
