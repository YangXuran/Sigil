#include "nfc/mfc_key_store.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>
#include <unordered_set>

namespace sigil::nfc {
namespace {

constexpr uint64_t kKeyMask = kMfcKeyspaceSize - 1;

struct LearnedRecord {
    std::string uid;
    std::size_t sector = 0;
    MfcKeyCandidate candidate;
    std::uint64_t verified_at = 0;
    std::uint64_t hits = 1;
};

struct BruteRecord {
    std::string uid;
    std::size_t sector = 0;
    MfcBruteState state;
};

bool parseUnsigned(const std::string& text, int base, uint64_t maximum, uint64_t& value) {
    if (text.empty()) return false;
    char* end = nullptr;
    errno = 0;
    const unsigned long long parsed = std::strtoull(text.c_str(), &end, base);
    if (errno || !end || *end || parsed > maximum) return false;
    value = static_cast<uint64_t>(parsed);
    return true;
}

bool atomicWrite(const std::string& path, const std::string& contents, std::string& error) {
    namespace fs = std::filesystem;
    const fs::path final_path(path);
    std::error_code filesystem_error;
    if (final_path.has_parent_path()) {
        fs::create_directories(final_path.parent_path(), filesystem_error);
        if (filesystem_error) {
            error = "cannot create key-store directory: " + filesystem_error.message();
            return false;
        }
    }
    const fs::path temporary(path + ".tmp");
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            error = "cannot create key-store file: " + temporary.string();
            return false;
        }
        output << contents;
        output.flush();
        if (!output) {
            error = "cannot write key-store file: " + temporary.string();
            output.close();
            fs::remove(temporary, filesystem_error);
            return false;
        }
    }
    fs::permissions(temporary, fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, filesystem_error);
    if (filesystem_error) {
        error = "cannot restrict key-store permissions: " + filesystem_error.message();
        fs::remove(temporary, filesystem_error);
        return false;
    }
    fs::rename(temporary, final_path, filesystem_error);
    if (filesystem_error) {
        error = "cannot replace key-store file: " + filesystem_error.message();
        fs::remove(temporary, filesystem_error);
        return false;
    }
    return true;
}

bool loadLearnedRecords(const std::string& path, std::vector<LearnedRecord>& records,
                        std::string& error) {
    std::ifstream input(path);
    if (!input) {
        if (std::filesystem::exists(path)) {
            error = "cannot open learned-key store: " + path;
            return false;
        }
        return true;
    }
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        if (line.empty() || line[0] == '#' || line == "SIGIL-MFC-LEARNED-1") continue;
        std::istringstream fields(line);
        LearnedRecord record;
        std::string sector, type, key, verified_at, hits, extra;
        if (!(fields >> record.uid >> sector >> type >> key >> verified_at >> hits) ||
            (fields >> extra) || record.uid.empty() || (type != "A" && type != "B")) {
            error = path + ":" + std::to_string(line_number) + ": malformed learned-key record";
            return false;
        }
        uint64_t parsed_sector = 0, parsed_key = 0;
        if (!parseUnsigned(sector, 10, 15, parsed_sector) ||
            !parseUnsigned(key, 16, kKeyMask, parsed_key) ||
            !parseUnsigned(verified_at, 10, UINT64_MAX, record.verified_at) ||
            !parseUnsigned(hits, 10, UINT64_MAX, record.hits) || !record.hits) {
            error = path + ":" + std::to_string(line_number) + ": invalid learned-key value";
            return false;
        }
        record.sector = static_cast<std::size_t>(parsed_sector);
        record.candidate = {parsed_key, type == "A" ? MfcKeyType::A : MfcKeyType::B};
        records.push_back(record);
    }
    return true;
}

bool loadBruteRecords(const std::string& path, std::vector<BruteRecord>& records,
                      std::string& error) {
    std::ifstream input(path);
    if (!input) {
        if (std::filesystem::exists(path)) {
            error = "cannot open brute-force state: " + path;
            return false;
        }
        return true;
    }
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        if (line.empty() || line[0] == '#' || line == "SIGIL-MFC-BRUTE-1" ||
            line == "SIGIL-MFC-BRUTE-2") continue;
        std::istringstream fields(line);
        BruteRecord record;
        std::string sector, next_key, attempts, range_start, range_end, extra;
        if (!(fields >> record.uid >> sector >> next_key >> attempts) || record.uid.empty()) {
            error = path + ":" + std::to_string(line_number) + ": malformed brute-force record";
            return false;
        }
        const bool has_range = static_cast<bool>(fields >> range_start);
        if ((has_range && (!(fields >> range_end) || (fields >> extra)))) {
            error = path + ":" + std::to_string(line_number) + ": malformed brute-force range";
            return false;
        }
        uint64_t parsed_sector = 0, parsed_attempts = 0;
        record.state.range_start = 0;
        record.state.range_end = kMfcKeyspaceSize - 1;
        if (!parseUnsigned(sector, 10, 15, parsed_sector) ||
            !parseUnsigned(next_key, 16, kMfcKeyspaceSize, record.state.next_key) ||
            !parseUnsigned(attempts, 10, UINT64_MAX, parsed_attempts) ||
            (has_range && (!parseUnsigned(range_start, 16, kMfcKeyspaceSize - 1, record.state.range_start) ||
                           !parseUnsigned(range_end, 16, kMfcKeyspaceSize - 1, record.state.range_end))) ||
            record.state.range_start > record.state.range_end) {
            error = path + ":" + std::to_string(line_number) + ": invalid brute-force value";
            return false;
        }
        record.sector = static_cast<std::size_t>(parsed_sector);
        record.state.attempts = static_cast<std::size_t>(parsed_attempts);
        records.push_back(record);
    }
    return true;
}

} // namespace

std::vector<MfcKeyCandidate> loadMfcLearnedKeys(const std::string& path, const std::string& uid,
                                                std::string& error) {
    std::vector<LearnedRecord> records;
    if (!loadLearnedRecords(path, records, error)) return {};
    std::stable_sort(records.begin(), records.end(), [](const auto& left, const auto& right) {
        return left.verified_at > right.verified_at;
    });
    std::vector<MfcKeyCandidate> candidates;
    std::unordered_set<uint64_t> seen;
    auto append = [&](bool same_uid) {
        for (const auto& record : records) {
            if ((record.uid == uid) != same_uid) continue;
            const uint64_t identity = (record.candidate.key << 1) |
                                      (record.candidate.type == MfcKeyType::B ? 1U : 0U);
            if (seen.insert(identity).second) candidates.push_back(record.candidate);
        }
    };
    append(true);
    append(false);
    return candidates;
}

bool recordMfcLearnedKey(const std::string& path, const std::string& uid, std::size_t sector,
                         const MfcKeyCandidate& candidate, std::string& error) {
    if (uid.empty() || sector >= 16 || candidate.key > kKeyMask) {
        error = "invalid learned-key identity";
        return false;
    }
    std::vector<LearnedRecord> records;
    if (!loadLearnedRecords(path, records, error)) return false;
    const auto now = static_cast<std::uint64_t>(std::time(nullptr));
    auto existing = std::find_if(records.begin(), records.end(), [&](const auto& record) {
        return record.uid == uid && record.sector == sector;
    });
    if (existing == records.end()) {
        records.push_back({uid, sector, candidate, now, 1});
    } else {
        if (existing->candidate.key == candidate.key && existing->candidate.type == candidate.type) {
            ++existing->hits;
        } else {
            existing->candidate = candidate;
            existing->hits = 1;
        }
        existing->verified_at = now;
    }
    std::ostringstream output;
    output << "SIGIL-MFC-LEARNED-1\n"
           << "# UID SECTOR KEY_TYPE KEY VERIFIED_AT HITS\n";
    for (const auto& record : records) {
        output << record.uid << ' ' << record.sector << ' '
               << (record.candidate.type == MfcKeyType::A ? 'A' : 'B') << ' '
               << mfcKeyHex(record.candidate.key) << ' ' << record.verified_at << ' '
               << record.hits << '\n';
    }
    return atomicWrite(path, output.str(), error);
}

std::array<MfcBruteState, 16> loadMfcBruteStates(const std::string& path, const std::string& uid,
                                                 uint64_t range_start, uint64_t range_end,
                                                 std::string& error) {
    std::array<MfcBruteState, 16> states{};
    for (auto& state : states) {
        state.next_key = range_start;
        state.range_start = range_start;
        state.range_end = range_end;
    }
    std::vector<BruteRecord> records;
    if (!loadBruteRecords(path, records, error)) return states;
    for (const auto& record : records) {
        if (record.uid == uid && record.state.range_start == range_start &&
            record.state.range_end == range_end) {
            states[record.sector] = record.state;
        }
    }
    return states;
}

bool saveMfcBruteState(const std::string& path, const std::string& uid, std::size_t sector,
                       uint64_t next_key, std::size_t attempts, uint64_t range_start,
                       uint64_t range_end, std::string& error) {
    if (uid.empty() || sector >= 16 || range_start > range_end || range_end > kKeyMask ||
        next_key < range_start || next_key > range_end + 1) {
        error = "invalid brute-force state";
        return false;
    }
    std::vector<BruteRecord> records;
    if (!loadBruteRecords(path, records, error)) return false;
    const MfcBruteState updated{next_key, attempts, range_start, range_end};
    auto existing = std::find_if(records.begin(), records.end(), [&](const auto& record) {
        return record.uid == uid && record.sector == sector;
    });
    if (existing == records.end()) records.push_back({uid, sector, updated});
    else existing->state = updated;
    std::ostringstream output;
    output << "SIGIL-MFC-BRUTE-2\n"
           << "# UID SECTOR NEXT_KEY_HEX ATTEMPTS RANGE_START_HEX RANGE_END_HEX\n";
    for (const auto& record : records) {
        char next[14]{};
        char start[13]{};
        char end[13]{};
        std::snprintf(next, sizeof(next), "%013llX",
                      static_cast<unsigned long long>(record.state.next_key));
        std::snprintf(start, sizeof(start), "%012llX",
                      static_cast<unsigned long long>(record.state.range_start));
        std::snprintf(end, sizeof(end), "%012llX",
                      static_cast<unsigned long long>(record.state.range_end));
        output << record.uid << ' ' << record.sector << ' ' << next << ' '
               << record.state.attempts << ' ' << start << ' ' << end << '\n';
    }
    return atomicWrite(path, output.str(), error);
}

} // namespace sigil::nfc
