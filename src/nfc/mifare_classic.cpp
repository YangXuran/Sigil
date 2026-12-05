#include "nfc/mifare_classic.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <unordered_set>
#include <sstream>
#include <system_error>

namespace sigil::nfc {
namespace {
using namespace std::chrono_literals;

uint16_t crcA(const uint8_t* data, std::size_t size) {
    uint16_t crc = 0x6363;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = static_cast<uint16_t>((crc & 1) ? (crc >> 1) ^ 0x8408 : crc >> 1);
        }
    }
    return crc;
}

std::vector<uint8_t> packNineBitGroups(const std::vector<uint8_t>& data,
                                       const std::vector<uint8_t>& parity, std::size_t& bit_count) {
    if (data.size() != parity.size()) return {};
    bit_count = data.size() * 9;
    std::vector<uint8_t> fifo((bit_count + 7) / 8, 0);
    for (std::size_t i = 0; i < data.size(); ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            const std::size_t position = i * 9 + bit;
            fifo[position / 8] |= static_cast<uint8_t>(((data[i] >> bit) & 1) << (position % 8));
        }
        const std::size_t position = i * 9 + 8;
        fifo[position / 8] |= static_cast<uint8_t>((parity[i] & 1) << (position % 8));
    }
    return fifo;
}

bool unpackNineBitGroups(const uint8_t* fifo, std::size_t fifo_size, std::size_t count,
                         std::vector<uint8_t>& data, std::vector<uint8_t>& parity) {
    if (!fifo || fifo_size < (count * 9 + 7) / 8) return false;
    data.assign(count, 0);
    parity.assign(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            const std::size_t position = i * 9 + bit;
            data[i] |= static_cast<uint8_t>(((fifo[position / 8] >> (position % 8)) & 1) << bit);
        }
        const std::size_t position = i * 9 + 8;
        parity[i] = static_cast<uint8_t>((fifo[position / 8] >> (position % 8)) & 1);
    }
    return true;
}

bool keyEqual(const MfcKeyCandidate& left, const MfcKeyCandidate& right) {
    return left.key == right.key && left.type == right.type;
}

bool writeTemporary(const std::filesystem::path& path, const void* data, std::size_t size,
                    std::string& error) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        error = "cannot create " + path.string() + ": " + std::strerror(errno);
        return false;
    }
    stream.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    stream.flush();
    if (!stream) {
        error = "cannot write " + path.string();
        stream.close();
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        return false;
    }
    stream.close();
    return true;
}

bool replaceFile(const std::filesystem::path& temporary, const std::filesystem::path& final,
                 std::string& error) {
    std::error_code filesystem_error;
    std::filesystem::rename(temporary, final, filesystem_error);
    if (filesystem_error) {
        error = "cannot replace " + final.string() + ": " + filesystem_error.message();
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return false;
    }
    return true;
}

std::vector<uint8_t> withCrc(const uint8_t* data, std::size_t size) {
    std::vector<uint8_t> frame(data, data + size);
    const uint16_t crc = crcA(data, size);
    frame.push_back(static_cast<uint8_t>(crc));
    frame.push_back(static_cast<uint8_t>(crc >> 8));
    return frame;
}

std::vector<uint8_t> encryptFrame(const std::vector<uint8_t>& plain, Crypto1& cipher,
                                  std::size_t& bit_count) {
    std::vector<uint8_t> encrypted(plain.size());
    std::vector<uint8_t> parity(plain.size());
    for (std::size_t i = 0; i < plain.size(); ++i) {
        encrypted[i] = static_cast<uint8_t>(plain[i] ^ cipher.byte(0, false));
        parity[i] = static_cast<uint8_t>(oddParity8(plain[i]) ^ cipher.peekKeystream());
    }
    return packNineBitGroups(encrypted, parity, bit_count);
}

bool decodeAck(const uint8_t* response, std::size_t response_size, Crypto1* cipher,
               std::string& error) {
    if (!response || response_size == 0) {
        error = "write returned no ACK";
        return false;
    }
    uint8_t ack = response[0] & 0x0F;
    if (cipher) {
        ack = 0;
        for (int bit = 0; bit < 4; ++bit) {
            const uint8_t encrypted = static_cast<uint8_t>((response[0] >> bit) & 1U);
            ack |= static_cast<uint8_t>((encrypted ^ cipher->bit(0, false)) << bit);
        }
    }
    if (ack != 0x0A) {
        char text[80]{};
        std::snprintf(text, sizeof(text), "write ACK mismatch (raw %02X, decoded %X)", response[0], ack);
        error = text;
        return false;
    }
    return true;
}

} // namespace

std::string mfcKeyHex(uint64_t key) {
    char text[13]{};
    std::snprintf(text, sizeof(text), "%012llX", static_cast<unsigned long long>(key & 0xFFFFFFFFFFFFULL));
    return text;
}

std::string mfcUidHex(const std::vector<uint8_t>& uid) {
    std::string text;
    char byte[3]{};
    for (uint8_t value : uid) {
        std::snprintf(byte, sizeof(byte), "%02X", value);
        text += byte;
    }
    return text;
}

bool validateMfcCloneSource(const MfcDumpResult& dump, std::string& error) {
    if (dump.completed_blocks != MfcDumpResult::kBlocks) {
        error = "clone source is not a complete 64-block dump";
        return false;
    }
    if (dump.uid.size() != 8 || dump.uid.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
        error = "clone source has no valid four-byte UID";
        return false;
    }
    std::array<uint8_t, 4> uid{};
    for (std::size_t i = 0; i < uid.size(); ++i) {
        uid[i] = static_cast<uint8_t>(std::strtoul(dump.uid.substr(i * 2, 2).c_str(), nullptr, 16));
        if (dump.blocks[0][i] != uid[i]) {
            error = "clone source UID does not match block 0";
            return false;
        }
    }
    if (dump.blocks[0][4] != (uid[0] ^ uid[1] ^ uid[2] ^ uid[3])) {
        error = "clone source block 0 has an invalid BCC";
        return false;
    }
    for (std::size_t sector = 0; sector < dump.sectors.size(); ++sector) {
        if (!dump.sectors[sector].authenticated_with) {
            error = "clone source has no authenticated key for sector " + std::to_string(sector);
            return false;
        }
    }
    return true;
}

std::size_t countMfcValueBlocks(const MfcDumpResult& dump) {
    if (dump.completed_blocks != MfcDumpResult::kBlocks) return 0;
    std::size_t count = 0;
    for (std::size_t block = 1; block < dump.blocks.size(); ++block) {
        if (block % 4 == 3) continue;
        const auto& b = dump.blocks[block];
        bool value_ok = true;
        for (std::size_t i = 0; i < 4; ++i) {
            value_ok = value_ok && b[i] == b[i + 8] && static_cast<uint8_t>(b[i] ^ 0xFFU) == b[i + 4];
        }
        value_ok = value_ok && b[12] == b[14] && b[13] == b[15] &&
                   static_cast<uint8_t>(b[12] ^ 0xFFU) == b[13];
        if (value_ok) ++count;
    }
    return count;
}

std::vector<uint64_t> loadMfcKeys(const std::string& path, std::string& error) {
    std::ifstream input(path);
    if (!input) {
        error = "cannot open key dictionary: " + path;
        return {};
    }
    std::vector<uint64_t> keys;
    keys.reserve(160000);
    std::unordered_set<uint64_t> seen;
    seen.reserve(160000);
    std::string line;
    std::size_t line_number = 0;
    while (std::getline(input, line)) {
        ++line_number;
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos || line[first] == '#' || line[first] == ';') continue;
        const auto last = line.find_last_not_of(" \t\r");
        const auto candidate = line.substr(first, last - first + 1);
        if (candidate.size() != 12 || candidate.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
            error = path + ":" + std::to_string(line_number) + ": expected one 12-digit hexadecimal key";
            return {};
        }
        const uint64_t key = std::strtoull(candidate.c_str(), nullptr, 16);
        if (seen.insert(key).second) keys.push_back(key);
    }
    if (keys.empty()) error = "key dictionary contains no keys: " + path;
    return keys;
}

bool MifareClassic::authenticate(uint8_t block, uint64_t key, MfcKeyType type, Crypto1& cipher,
                                 const CancellationToken& cancellation, std::string& error) {
    cancellation.throwIfCancellationRequested();
    if (tag_.uid.size() < 4) {
        error = "MIFARE Classic authentication requires at least a four-byte UID";
        return false;
    }
    // Both a failed exchange and a previous read leave protocol state that must not be reused.
    if (!driver_.reactivateNfcA(tag_, cancellation)) {
        error = "card reactivation failed before authentication";
        return false;
    }
    const std::array<uint8_t, 2> command{type == MfcKeyType::A ? uint8_t{0x60} : uint8_t{0x61}, block};
    std::array<uint8_t, 8> nonce{};
    std::size_t nonce_size = nonce.size();
    if (!driver_.transceive(command.data(), command.size(), nonce.data(), nonce_size, 12ms, 4,
                            cancellation, false) || nonce_size != 4) {
        error = "no four-byte nonce";
        return false;
    }
    const uint32_t nt = (static_cast<uint32_t>(nonce[0]) << 24) |
                        (static_cast<uint32_t>(nonce[1]) << 16) |
                        (static_cast<uint32_t>(nonce[2]) << 8) | nonce[3];
    const uint32_t uid = (static_cast<uint32_t>(tag_.uid[0]) << 24) |
                         (static_cast<uint32_t>(tag_.uid[1]) << 16) |
                         (static_cast<uint32_t>(tag_.uid[2]) << 8) | tag_.uid[3];
    cipher.init(key);
    cipher.word(nt ^ uid, false);

    std::array<uint8_t, 8> plain{0x10, 0x21, 0x32, 0x43, 0, 0, 0, 0};
    const uint32_t ar = Crypto1::prngSuccessor(nt, 64);
    for (int i = 0; i < 4; ++i) plain[4 + i] = static_cast<uint8_t>(ar >> (24 - i * 8));
    std::vector<uint8_t> encrypted(8);
    std::vector<uint8_t> parity(8);
    for (std::size_t i = 0; i < plain.size(); ++i) {
        const uint8_t input = i < 4 ? plain[i] : 0;
        encrypted[i] = static_cast<uint8_t>(cipher.byte(input, false) ^ plain[i]);
        parity[i] = static_cast<uint8_t>(oddParity8(plain[i]) ^ cipher.peekKeystream());
    }
    std::size_t bit_count = 0;
    const auto fifo = packNineBitGroups(encrypted, parity, bit_count);
    std::array<uint8_t, 32> response{};
    std::size_t response_size = response.size();
    if (!driver_.transceiveBits(fifo.data(), fifo.size(), bit_count, response.data(), response_size,
                                20ms, cancellation)) {
        error = "reader authentication was rejected";
        return false;
    }
    std::vector<uint8_t> at_encrypted;
    std::vector<uint8_t> at_wire_parity;
    if (!unpackNineBitGroups(response.data(), response_size, 4, at_encrypted, at_wire_parity)) {
        error = "authentication response is not four parity-framed bytes";
        return false;
    }
    std::array<uint8_t, 4> at{};
    bool parity_ok = true;
    for (std::size_t i = 0; i < at.size(); ++i) {
        at[i] = static_cast<uint8_t>(at_encrypted[i] ^ cipher.byte(0, false));
        parity_ok = parity_ok && at_wire_parity[i] == (oddParity8(at[i]) ^ cipher.peekKeystream());
    }
    const uint32_t actual = (static_cast<uint32_t>(at[0]) << 24) |
                            (static_cast<uint32_t>(at[1]) << 16) |
                            (static_cast<uint32_t>(at[2]) << 8) | at[3];
    if (actual != Crypto1::prngSuccessor(nt, 96) || !parity_ok) {
        error = "card At or encrypted parity mismatch";
        return false;
    }
    return true;
}

bool MifareClassic::readAuthenticatedBlock(uint8_t block, Crypto1& cipher, std::array<uint8_t, 16>& data,
                                           const CancellationToken& cancellation, std::string& error) {
    cancellation.throwIfCancellationRequested();
    std::array<uint8_t, 4> plain{0x30, block, 0, 0};
    const uint16_t crc = crcA(plain.data(), 2);
    plain[2] = static_cast<uint8_t>(crc);
    plain[3] = static_cast<uint8_t>(crc >> 8);
    std::vector<uint8_t> encrypted(4);
    std::vector<uint8_t> parity(4);
    for (std::size_t i = 0; i < plain.size(); ++i) {
        encrypted[i] = static_cast<uint8_t>(plain[i] ^ cipher.byte(0, false));
        parity[i] = static_cast<uint8_t>(oddParity8(plain[i]) ^ cipher.peekKeystream());
    }
    std::size_t bit_count = 0;
    const auto fifo = packNineBitGroups(encrypted, parity, bit_count);
    std::array<uint8_t, 64> response{};
    std::size_t response_size = response.size();
    if (!driver_.transceiveBits(fifo.data(), fifo.size(), bit_count, response.data(), response_size,
                                20ms, cancellation)) {
        error = "encrypted read returned no valid response";
        return false;
    }
    std::vector<uint8_t> block_encrypted;
    std::vector<uint8_t> wire_parity;
    if (!unpackNineBitGroups(response.data(), response_size, 18, block_encrypted, wire_parity)) {
        error = "encrypted read did not return 18 parity-framed bytes";
        return false;
    }
    std::array<uint8_t, 18> decoded{};
    for (std::size_t i = 0; i < decoded.size(); ++i) {
        decoded[i] = static_cast<uint8_t>(block_encrypted[i] ^ cipher.byte(0, false));
        if (wire_parity[i] != (oddParity8(decoded[i]) ^ cipher.peekKeystream())) {
            error = "encrypted block parity mismatch";
            return false;
        }
    }
    const uint16_t expected_crc = crcA(decoded.data(), 16);
    if (decoded[16] != static_cast<uint8_t>(expected_crc) ||
        decoded[17] != static_cast<uint8_t>(expected_crc >> 8)) {
        error = "block CRC-A mismatch";
        return false;
    }
    std::copy_n(decoded.begin(), 16, data.begin());
    return true;
}

bool MifareClassic::readBlock(uint8_t block, uint64_t key, MfcKeyType type, std::array<uint8_t, 16>& data,
                              const CancellationToken& cancellation, std::string& error) {
    Crypto1 cipher;
    return authenticate(block, key, type, cipher, cancellation, error) &&
           readAuthenticatedBlock(block, cipher, data, cancellation, error);
}

bool MifareClassic::writeAuthenticatedBlock(uint8_t block, Crypto1& cipher,
                                           const std::array<uint8_t, 16>& data,
                                           const CancellationToken& cancellation, std::string& error) {
    cancellation.throwIfCancellationRequested();
    std::array<uint8_t, 2> command{0xA0, block};
    auto encrypted_command = withCrc(command.data(), command.size());
    for (int stage = 0; stage < 2; ++stage) {
        const auto plain = stage == 0 ? encrypted_command : withCrc(data.data(), data.size());
        std::size_t bit_count = 0;
        const auto fifo = encryptFrame(plain, cipher, bit_count);
        std::array<uint8_t, 8> response{};
        std::size_t response_size = response.size();
        if (!driver_.transceiveBits(fifo.data(), fifo.size(), bit_count, response.data(), response_size,
                                    20ms, cancellation, false) ||
            !decodeAck(response.data(), response_size, &cipher, error)) {
            if (error.empty()) error = stage == 0 ? "write command returned no ACK" : "write data returned no ACK";
            return false;
        }
    }
    return true;
}

bool MifareClassic::writeBlock(uint8_t block, uint64_t key, MfcKeyType type,
                               const std::array<uint8_t, 16>& data,
                               const CancellationToken& cancellation, std::string& error) {
    Crypto1 cipher;
    std::array<uint8_t, 16> verified{};
    return authenticate(block, key, type, cipher, cancellation, error) &&
           writeAuthenticatedBlock(block, cipher, data, cancellation, error) &&
           readAuthenticatedBlock(block, cipher, verified, cancellation, error) && verified == data;
}

bool MifareClassic::writeCuidBlock0(const std::array<uint8_t, 16>& data,
                                    const CancellationToken& cancellation, std::string& error) {
    cancellation.throwIfCancellationRequested();
    if (!driver_.reactivateNfcA(tag_, cancellation)) {
        error = "magic card reactivation failed before block 0 write";
        return false;
    }
    // 1) Try Gen2 / CUID direct block-0 write (0xA0 0x00 with standard CRC).
    const std::array<uint8_t, 2> command{0xA0, 0};
    bool cuid_ok = true;
    for (int stage = 0; stage < 2; ++stage) {
        const uint8_t* frame = stage == 0 ? command.data() : data.data();
        const std::size_t frame_size = stage == 0 ? command.size() : data.size();
        std::array<uint8_t, 8> response{};
        std::size_t response_size = response.size();
        if (!driver_.transceive(frame, frame_size, response.data(), response_size, 20ms, 1,
                                cancellation, false) ||
            !decodeAck(response.data(), response_size, nullptr, error)) {
            cuid_ok = false;
            break;
        }
    }
    if (cuid_ok) return true;

    // 2) Fallback: Gen1a (UID magic card) backdoor unlock sequence:
    //    HLTA -> 7-bit 0x40 (ACK 0x0A) -> 9-bit 0x43+parity without CRC (ACK 0x0A) -> 0xA0 0x00 + data.
    error.clear();
    const std::array<uint8_t, 2> hlta{0x50, 0x00};
    std::array<uint8_t, 8> dummy{};
    std::size_t dummy_len = dummy.size();
    (void)driver_.transceive(hlta.data(), hlta.size(), dummy.data(), dummy_len, 5ms, 0, cancellation, false);

    const uint8_t unlock1 = 0x40; // 7 bits raw
    std::array<uint8_t, 8> resp1{};
    std::size_t resp1_len = resp1.size();
    if (!driver_.transceiveBits(&unlock1, 1, 7, resp1.data(), resp1_len, 15ms, cancellation, false) ||
        resp1_len == 0 || (resp1[0] & 0x0F) != 0x0A) {
        error = "Block 0 rejected (target is neither Gen2/CUID nor Gen1a/UID magic card)";
        return false;
    }

    std::size_t unlock2_bits = 0;
    const auto unlock2_fifo = packNineBitGroups({0x43}, {oddParity8(0x43)}, unlock2_bits);
    std::array<uint8_t, 8> resp2{};
    std::size_t resp2_len = resp2.size();
    if (!driver_.transceiveBits(unlock2_fifo.data(), unlock2_fifo.size(), unlock2_bits,
                                resp2.data(), resp2_len, 15ms, cancellation, false) ||
        resp2_len == 0 || (resp2[0] & 0x0F) != 0x0A) {
        error = "Gen1a magic card unlock step 2 (0x43) failed";
        return false;
    }

    for (int stage = 0; stage < 2; ++stage) {
        const uint8_t* frame = stage == 0 ? command.data() : data.data();
        const std::size_t frame_size = stage == 0 ? command.size() : data.size();
        std::array<uint8_t, 8> response{};
        std::size_t response_size = response.size();
        if (!driver_.transceive(frame, frame_size, response.data(), response_size, 25ms, 1,
                                cancellation, false) ||
            !decodeAck(response.data(), response_size, nullptr, error)) {
            if (error.empty()) error = "Gen1a magic card block 0 write failed";
            return false;
        }
    }
    return true;
}

bool MifareClassic::readCuidBlock0(std::array<uint8_t, 16>& data,
                                   const CancellationToken& cancellation, std::string& error) {
    if (!driver_.reactivateNfcA(tag_, cancellation)) {
        error = "Gen2 target reactivation failed after block 0 write";
        return false;
    }
    const std::array<uint8_t, 2> command{0x30, 0};
    std::array<uint8_t, 18> response{};
    std::size_t response_size = response.size();
    if (!driver_.transceive(command.data(), command.size(), response.data(), response_size,
                            20ms, data.size(), cancellation) ||
        (response_size != 16 && response_size != 18)) {
        error = "Gen2 block 0 readback failed";
        return false;
    }
    if (response_size == 18) {
        const uint16_t crc = crcA(response.data(), 16);
        if (response[16] != static_cast<uint8_t>(crc) || response[17] != static_cast<uint8_t>(crc >> 8)) {
            error = "Gen2 block 0 readback CRC-A mismatch";
            return false;
        }
    }
    std::copy_n(response.begin(), 16, data.begin());
    return true;
}

bool MifareClassic::clone1k(const MfcDumpResult& source, const MfcCloneOptions& options,
                            const CancellationToken& cancellation, std::string& error) {
    if (!validateMfcCloneSource(source, error)) return false;
    if (tag_.sak != 0x08) {
        error = "clone target is not MIFARE Classic 1K-compatible (SAK 08)";
        return false;
    }
    if (mfcUidHex(tag_.uid) == source.uid) {
        error = "source card is still present; insert a different blank Gen2/CUID target";
        return false;
    }
    for (std::size_t sector = 0; sector < source.sectors.size(); ++sector) {
        const auto access = source.sectors[sector].authenticated_with;
        if (!access || access->type != MfcKeyType::A) {
            error = "clone requires every source sector's Key A before any write; sector " +
                    std::to_string(sector) + " has only Key B or no key";
            return false;
        }
    }

    // A trailer read never reveals Key A. Reconstruct it from the authenticated key rather than
    // writing the zero placeholder bytes returned by a normal MIFARE Classic read.
    auto expected = source.blocks;
    for (std::size_t sector = 0; sector < source.sectors.size(); ++sector) {
        const uint64_t key = source.sectors[sector].authenticated_with->key;
        auto& trailer = expected[sector * 4 + 3];
        for (std::size_t i = 0; i < 6; ++i) trailer[i] = static_cast<uint8_t>(key >> (40 - i * 8));
    }

    // Complete the whole target preflight before the first write, so an inaccessible later sector
    // cannot leave a partially cloned card. Authentication and reads never modify the target.
    std::array<uint64_t, 16> target_keys{};
    for (std::size_t sector = 0; sector < target_keys.size(); ++sector) {
        const uint8_t first = static_cast<uint8_t>(sector * 4);
        const uint64_t source_key = source.sectors[sector].authenticated_with->key;
        Crypto1 probe;
        std::string probe_error;
        if (authenticate(first, 0xFFFFFFFFFFFFULL, MfcKeyType::A, probe, cancellation, probe_error)) {
            target_keys[sector] = 0xFFFFFFFFFFFFULL;
        } else if (source_key != 0xFFFFFFFFFFFFULL &&
                   authenticate(first, source_key, MfcKeyType::A, probe, cancellation, probe_error)) {
            target_keys[sector] = source_key;
        } else {
            error = "target preflight failed at sector " + std::to_string(sector) +
                    ": neither FFFFFFFFFFFF nor the source Key A authenticates";
            return false;
        }
    }

    std::size_t completed = 0;
    for (std::size_t sector = 0; sector < source.sectors.size(); ++sector) {
        const uint8_t trailer_block = static_cast<uint8_t>(sector * 4 + 3);
        Crypto1 cipher;
        if (!authenticate(static_cast<uint8_t>(sector * 4), target_keys[sector], MfcKeyType::A,
                          cipher, cancellation, error)) {
            error = "target authentication changed after preflight at sector " + std::to_string(sector);
            return false;
        }
        for (std::size_t offset = 0; offset < 3; ++offset) {
            const uint8_t block = static_cast<uint8_t>(sector * 4 + offset);
            if (block == 0) continue; // UID/BCC are written only after every ordinary sector passes.
            if (!writeAuthenticatedBlock(block, cipher, expected[block], cancellation, error)) {
                error = "block " + std::to_string(block) + " write failed: " + error;
                return false;
            }
            std::array<uint8_t, 16> readback{};
            if (!readAuthenticatedBlock(block, cipher, readback, cancellation, error) ||
                readback != expected[block]) {
                error = "block " + std::to_string(block) + " readback mismatch after write";
                return false;
            }
            if (options.progress) options.progress(++completed, block, false);
        }
        if (!writeAuthenticatedBlock(trailer_block, cipher, expected[trailer_block], cancellation, error)) {
            error = "trailer block " + std::to_string(trailer_block) + " write failed: " + error;
            return false;
        }
        Crypto1 source_cipher;
        std::array<uint8_t, 16> trailer_readback{};
        // MIFARE Classic hardware always masks Key A (bytes 0..5) to 00..00 on read!
        auto expected_masked = expected[trailer_block];
        std::fill(expected_masked.begin(), expected_masked.begin() + 6, uint8_t{0});
        if (!authenticate(trailer_block, source.sectors[sector].authenticated_with->key, MfcKeyType::A,
                          source_cipher, cancellation, error) ||
            !readAuthenticatedBlock(trailer_block, source_cipher, trailer_readback, cancellation, error) ||
            (trailer_readback != expected[trailer_block] && trailer_readback != expected_masked)) {
            error = "trailer block " + std::to_string(trailer_block) + " source-key readback failed";
            return false;
        }
        if (options.progress) options.progress(++completed, trailer_block, false);
    }

    if (!writeCuidBlock0(expected[0], cancellation, error)) {
        error = "Gen2/CUID block 0 write failed: " + error;
        return false;
    }
    std::array<uint8_t, 16> uid_readback{};
    if (!readCuidBlock0(uid_readback, cancellation, error) || uid_readback != expected[0]) {
        error = "Gen2/CUID block 0 UID/BCC readback mismatch";
        return false;
    }
    if (options.progress) options.progress(++completed, 0, false);

    // The only successful result is a second, independent full-card read using every source Key A.
    for (std::size_t sector = 0; sector < source.sectors.size(); ++sector) {
        Crypto1 cipher;
        if (!authenticate(static_cast<uint8_t>(sector * 4), source.sectors[sector].authenticated_with->key,
                          MfcKeyType::A, cipher, cancellation, error)) {
            error = "final verification authentication failed at sector " + std::to_string(sector);
            return false;
        }
        for (std::size_t offset = 0; offset < 4; ++offset) {
            const uint8_t block = static_cast<uint8_t>(sector * 4 + offset);
            std::array<uint8_t, 16> readback{};
            auto expected_blk = expected[block];
            if (offset == 3) {
                std::fill(expected_blk.begin(), expected_blk.begin() + 6, uint8_t{0});
            }
            if (!readAuthenticatedBlock(block, cipher, readback, cancellation, error) ||
                (readback != expected[block] && readback != expected_blk)) {
                error = "final verification mismatch at block " + std::to_string(block);
                return false;
            }
            if (options.progress) options.progress(block + 1, block, true);
        }
    }
    return true;
}

bool MifareClassic::dump1k(const MfcDumpOptions& options, MfcDumpResult& result,
                           const CancellationToken& cancellation, std::string& error) {
    if (tag_.sak != 0x08) {
        error = "only MIFARE Classic 1K (SAK 08) is supported; 4K/other cards are not treated as 1K";
        return false;
    }
    if (options.keys.empty() && options.priority.empty() && !options.brute_force) {
        error = "no dictionary keys supplied";
        return false;
    }
    result = MfcDumpResult{};
    result.uid = mfcUidHex(tag_.uid);
    constexpr uint64_t keyspace_size = 1ULL << 48;
    std::vector<MfcKeyCandidate> discovered;
    for (std::size_t sector = 0; sector < result.sectors.size(); ++sector) {
        bool sector_ok = false;
        bool read_failed = false;
        std::unordered_set<uint64_t> attempted;
        auto attempt = [&](const MfcKeyCandidate& candidate) {
            const uint64_t identity = (candidate.key << 1) | (candidate.type == MfcKeyType::B ? 1U : 0U);
            if (!attempted.insert(identity).second) return false;
            cancellation.throwIfCancellationRequested();
            ++result.authentication_attempts;
            Crypto1 cipher;
            std::string attempt_error;
            if (!authenticate(static_cast<uint8_t>(sector * 4), candidate.key, candidate.type, cipher,
                              cancellation, attempt_error)) return false;
            for (std::size_t offset = 0; offset < 4; ++offset) {
                const uint8_t block = static_cast<uint8_t>(sector * 4 + offset);
                if (!readAuthenticatedBlock(block, cipher, result.blocks[block], cancellation, attempt_error)) {
                    error = "block " + std::to_string(block) + ": " + attempt_error;
                    read_failed = true; // A valid authentication followed by a bad read is not a wrong key.
                    return false;
                }
                if (options.progress) options.progress(sector * 4 + offset + 1, MfcDumpResult::kBlocks, block);
            }
            result.sectors[sector].authenticated_with = candidate;
            if (candidate.type == MfcKeyType::A) {
                auto& trailer = result.blocks[sector * 4 + 3];
                for (std::size_t i = 0; i < 6; ++i) {
                    trailer[i] = static_cast<uint8_t>((candidate.key >> (40 - i * 8)) & 0xFFU);
                }
            }
            result.completed_blocks += 4;
            if (options.sector_verified) options.sector_verified(sector, candidate);
            if (std::none_of(discovered.begin(), discovered.end(), [&](const auto& old) {
                    return keyEqual(candidate, old);
                })) discovered.push_back(candidate);
            sector_ok = true;
            return true;
        };
        // Learned keys and keys discovered earlier in this run always precede the public dictionary.
        for (const auto& candidate : options.priority) {
            if (attempt(candidate)) break;
            if (read_failed) return false;
        }
        for (const auto& candidate : discovered) {
            if (sector_ok) break;
            if (attempt(candidate)) break;
            if (read_failed) return false;
        }
        for (uint64_t key : options.keys) {
            if (sector_ok) break;
            attempt({key, MfcKeyType::A});
            if (read_failed) return false;
            if (!sector_ok) attempt({key, MfcKeyType::B});
            if (read_failed) return false;
        }
        if (!sector_ok && options.brute_force) {
            result.brute_force_used = true;
            const uint64_t range_end = std::min(options.brute_end_key[sector], keyspace_size - 1);
            const uint64_t range_after = range_end + 1;
            uint64_t key = std::min(options.brute_next_key[sector], range_after);
            while (!sector_ok && key < range_after) {
                attempt({key, MfcKeyType::A});
                if (read_failed) return false;
                if (!sector_ok) attempt({key, MfcKeyType::B});
                if (read_failed) return false;
                ++key; // range_after may be 2^48; it still fits in uint64_t.
                if (!sector_ok && options.brute_progress) {
                    options.brute_progress(sector, key, result.authentication_attempts);
                }
            }
            if (!sector_ok) {
                error = "brute range exhausted sector " + std::to_string(sector) +
                        " (Key A and Key B)";
                return false;
            }
        }
        if (!sector_ok) {
            error = "no dictionary key authenticated sector " + std::to_string(sector) + " (Key A and Key B); " +
                    "brute force not attempted";
            return false;
        }
    }
    return true;
}

bool saveMfcDump(const MfcDumpResult& dump, const St25r3916NfcATag& tag,
                 const std::string& output_prefix, std::string& error) {
    if (tag.sak != 0x08 || dump.completed_blocks != MfcDumpResult::kBlocks) {
        error = "refusing to save an incomplete or non-1K dump";
        return false;
    }
    const std::filesystem::path prefix(output_prefix);
    std::error_code filesystem_error;
    if (prefix.has_parent_path()) std::filesystem::create_directories(prefix.parent_path(), filesystem_error);
    if (filesystem_error) {
        error = "cannot create dump directory: " + filesystem_error.message();
        return false;
    }
    std::array<uint8_t, 1024> image{};
    for (std::size_t block = 0; block < dump.blocks.size(); ++block) {
        std::copy(dump.blocks[block].begin(), dump.blocks[block].end(), image.begin() + block * 16);
    }
    std::ostringstream metadata;
    metadata << "{\n"
             << "  \"format\": \"sigil-mfc-dump-2\",\n"
             << "  \"uid\": \"" << dump.uid << "\",\n"
             << "  \"card_type\": \"MIFARE Classic 1K-compatible\",\n"
             << "  \"verification\": \"64/64 blocks; encrypted parity and CRC-A valid\",\n"
             << "  \"authentication_attempts\": " << dump.authentication_attempts << ",\n"
             << "  \"brute_force\": \"" << (dump.brute_force_used ? "sequential candidates; resumable" : "not attempted") << "\",\n"
             << "  \"note\": \"Discovered keys are authentication results, not bytes recovered from trailer blocks.\",\n"
             << "  \"sectors\": [\n";
    for (std::size_t sector = 0; sector < dump.sectors.size(); ++sector) {
        const auto access = dump.sectors[sector].authenticated_with;
        if (!access) {
            error = "missing authenticated sector " + std::to_string(sector);
            return false;
        }
        metadata << "    {\"sector\": " << sector << ", \"key_type\": \""
                 << (access->type == MfcKeyType::A ? "A" : "B") << "\", \"key\": \""
                 << mfcKeyHex(access->key) << "\"}" << (sector == 15 ? "\n" : ",\n");
    }
    metadata << "  ],\n  \"block_bytes\": 16,\n  \"blocks\": {\n";
    for (std::size_t block = 0; block < dump.blocks.size(); ++block) {
        metadata << "    \"" << std::dec << block << "\": \"";
        for (uint8_t byte : dump.blocks[block]) {
            metadata << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
                     << static_cast<unsigned>(byte);
        }
        metadata << "\"" << (block == 63 ? "\n" : ",\n");
    }
    metadata << "  }\n}\n";

    const std::filesystem::path mfd = prefix.string() + ".mfd";
    const std::filesystem::path json = prefix.string() + ".json";
    const auto mfd_tmp = std::filesystem::path(mfd.string() + ".tmp");
    const auto json_tmp = std::filesystem::path(json.string() + ".tmp");
    const std::string json_text = metadata.str();
    if (!writeTemporary(mfd_tmp, image.data(), image.size(), error) ||
        !writeTemporary(json_tmp, json_text.data(), json_text.size(), error)) {
        std::error_code ignored;
        std::filesystem::remove(mfd_tmp, ignored);
        std::filesystem::remove(json_tmp, ignored);
        return false;
    }
    return replaceFile(mfd_tmp, mfd, error) && replaceFile(json_tmp, json, error);
}

} // namespace sigil::nfc
