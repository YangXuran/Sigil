#include "nfc/nfc_emulator.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <vector>

#include "nfc/crypto1.h"

namespace sigil::nfc {
namespace {

using namespace std::chrono_literals;

uint16_t crcA(const uint8_t* data, std::size_t size)
{
    uint16_t crc = 0x6363;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = static_cast<uint16_t>((crc & 1U) ? (crc >> 1) ^ 0x8408U : crc >> 1);
        }
    }
    return crc;
}

std::vector<uint8_t> packNineBitGroups(const std::vector<uint8_t>& data,
                                       const std::vector<uint8_t>& parity,
                                       std::size_t& bit_count)
{
    if (data.size() != parity.size()) return {};
    bit_count = data.size() * 9;
    std::vector<uint8_t> fifo((bit_count + 7) / 8, 0);
    for (std::size_t i = 0; i < data.size(); ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            const std::size_t pos = i * 9 + bit;
            fifo[pos / 8] |= static_cast<uint8_t>(((data[i] >> bit) & 1U) << (pos % 8));
        }
        const std::size_t pos = i * 9 + 8;
        fifo[pos / 8] |= static_cast<uint8_t>((parity[i] & 1U) << (pos % 8));
    }
    return fifo;
}

bool unpackNineBitGroups(const uint8_t* fifo, std::size_t fifo_size, std::size_t count,
                         std::vector<uint8_t>& data, std::vector<uint8_t>& parity)
{
    if (!fifo || fifo_size < (count * 9 + 7) / 8) return false;
    data.assign(count, 0);
    parity.assign(count, 0);
    for (std::size_t i = 0; i < count; ++i) {
        for (int bit = 0; bit < 8; ++bit) {
            const std::size_t pos = i * 9 + bit;
            data[i] |= static_cast<uint8_t>(((fifo[pos / 8] >> (pos % 8)) & 1U) << bit);
        }
        const std::size_t pos = i * 9 + 8;
        parity[i] = static_cast<uint8_t>((fifo[pos / 8] >> (pos % 8)) & 1U);
    }
    return true;
}

uint64_t sectorKey(const storage::NfcRecord& rec, std::size_t sector, bool key_b)
{
    if (sector >= 16) return 0xFFFFFFFFFFFFULL;
    const auto& trailer = rec.blocks[sector * 4 + 3];
    const std::size_t offset = key_b ? 10 : 0;
    uint64_t k = 0;
    for (std::size_t i = 0; i < 6; ++i) {
        k = (k << 8) | trailer[offset + i];
    }
    return k;
}

} // namespace

bool emulateNfcTag(St25r3916Driver& driver, const storage::NfcRecord& record,
                   const CancellationToken& cancellation,
                   const std::function<void(const EmulateStats&)>& on_update,
                   std::string& error)
{
    if (record.uid.size() != 4 && record.uid.size() != 7) {
        error = "Emulation requires a 4-byte or 7-byte UID";
        return false;
    }

    const std::array<uint8_t, 2> atqa{
        static_cast<uint8_t>(record.atqa & 0xFFU),
        static_cast<uint8_t>((record.atqa >> 8) & 0xFFU),
    };
    if (!driver.startPassiveTargetNfcA(record.uid, atqa, record.sak, cancellation)) {
        error = "Failed to enter ST25R3916 Passive Target mode";
        return false;
    }

    const bool is_mfc = (record.device_type == "MIFARE Classic" || record.sak == 0x08);
    const uint32_t uid32 = (record.uid.size() >= 4)
        ? ((static_cast<uint32_t>(record.uid[0]) << 24) |
           (static_cast<uint32_t>(record.uid[1]) << 16) |
           (static_cast<uint32_t>(record.uid[2]) << 8) | record.uid[3])
        : 0U;

    EmulateStats stats;
    bool mfc_authed = false;
    Crypto1 mfc_cipher;
    uint32_t nt_counter = 0x11223344U;

    try {
    while (!cancellation.nativeFlag() || !cancellation.nativeFlag()->load()) {
        std::vector<uint8_t> cmd;
        bool selected = false;
        bool ext_field = false;
        const bool got_cmd = driver.pollPassiveTargetCommand(
            cmd, selected, ext_field, mfc_authed, 120ms, cancellation);

        if (selected) {
            ++stats.select_count;
            mfc_authed = false;
            stats.last_event = "Reader selected UID";
            std::printf("[nfc-emu] Reader selected tag (count=%u)\n", stats.select_count);
            std::fflush(stdout);
            if (on_update) on_update(stats);
        }

        if (!got_cmd || cmd.empty()) {
            if (!ext_field && mfc_authed) {
                mfc_authed = false;
            }
            continue;
        }

        ++stats.command_count;

        // 1) If already in an authenticated MIFARE Classic Crypto1 session:
        if (is_mfc && mfc_authed) {
            std::vector<uint8_t> enc_data;
            std::vector<uint8_t> enc_par;
            const std::size_t nbytes = (cmd.size() * 8) / 9;
            if (nbytes >= 4 && unpackNineBitGroups(cmd.data(), cmd.size(), nbytes, enc_data, enc_par)) {
                std::vector<uint8_t> plain(nbytes);
                for (std::size_t i = 0; i < nbytes; ++i) {
                    plain[i] = static_cast<uint8_t>(enc_data[i] ^ mfc_cipher.byte(0, false));
                    (void)mfc_cipher.peekKeystream();
                }
                const uint8_t op = plain[0];
                const uint8_t blk = plain[1];
                std::printf("[nfc-emu] MFC encrypted cmd=0x%02X blk=%u\n", op, blk);
                std::fflush(stdout);

                if (op == 0x30 && blk < 64) {
                    std::array<uint8_t, 18> resp{};
                    std::copy_n(record.blocks[blk].begin(), 16, resp.begin());
                    if (blk % 4 == 3) {
                        std::fill(resp.begin(), resp.begin() + 6, uint8_t{0}); // Hardware masks Key A on read
                    }
                    const uint16_t crc = crcA(resp.data(), 16);
                    resp[16] = static_cast<uint8_t>(crc & 0xFFU);
                    resp[17] = static_cast<uint8_t>((crc >> 8) & 0xFFU);

                    std::vector<uint8_t> tx_enc(18);
                    std::vector<uint8_t> tx_par(18);
                    for (std::size_t i = 0; i < 18; ++i) {
                        tx_enc[i] = static_cast<uint8_t>(resp[i] ^ mfc_cipher.byte(0, false));
                        tx_par[i] = static_cast<uint8_t>(oddParity8(resp[i]) ^ mfc_cipher.peekKeystream());
                    }
                    std::size_t bits = 0;
                    const auto fifo = packNineBitGroups(tx_enc, tx_par, bits);
                    (void)driver.replyPassiveTargetBits(fifo.data(), fifo.size(), bits, cancellation);
                    stats.last_event = "Sent MFC Blk " + std::to_string(blk);
                    if (on_update) on_update(stats);
                    continue;
                } else if (op == 0x50) {
                    mfc_authed = false;
                    driver.goToSensePassiveTarget();
                    continue;
                }
            }
            mfc_authed = false;
            driver.goToSensePassiveTarget();
            continue;
        }

        // 2) Plaintext ISO14443-A / Type 2 / MIFARE commands:
        const uint8_t opcode = cmd[0];
        if (opcode == 0x50 && cmd.size() >= 2 && cmd[1] == 0x00) {
            // HLTA
            mfc_authed = false;
            driver.goToSensePassiveTarget();
            continue;
        }

        // MIFARE Classic Auth Key A (0x60) / Key B (0x61) (note: Type 2 GET_VERSION is 0x60 with len==1)
        if (is_mfc && (opcode == 0x60 || opcode == 0x61) && cmd.size() >= 2) {
            ++stats.auth_attempts;
            const uint8_t blk = cmd[1];
            const std::size_t sector = (blk < 64) ? (blk / 4) : 0;
            const bool use_key_b = (opcode == 0x61);
            const uint64_t key = sectorKey(record, sector, use_key_b);

            nt_counter = Crypto1::prngSuccessor(nt_counter, 17);
            const uint32_t nt = nt_counter;
            const std::array<uint8_t, 4> nt_bytes{
                static_cast<uint8_t>((nt >> 24) & 0xFFU),
                static_cast<uint8_t>((nt >> 16) & 0xFFU),
                static_cast<uint8_t>((nt >> 8) & 0xFFU),
                static_cast<uint8_t>(nt & 0xFFU),
            };
            // Send 4-byte plaintext Nt without CRC
            (void)driver.replyPassiveTarget(nt_bytes.data(), nt_bytes.size(), false, cancellation);

            // Receive 8-byte {Nr}{Ar} with encrypted parity
            std::vector<uint8_t> nr_ar_raw;
            bool dummy_sel = false, dummy_fld = false;
            if (driver.pollPassiveTargetCommand(nr_ar_raw, dummy_sel, dummy_fld, true, 15ms, cancellation)) {
                std::vector<uint8_t> enc_bytes, enc_par;
                if (unpackNineBitGroups(nr_ar_raw.data(), nr_ar_raw.size(), 8, enc_bytes, enc_par)) {
                    mfc_cipher.init(key);
                    mfc_cipher.word(nt ^ uid32, false);
                    for (std::size_t i = 0; i < 4; ++i) {
                        (void)mfc_cipher.byte(enc_bytes[i], true);
                    }
                    uint32_t ar_plain = 0;
                    for (std::size_t i = 0; i < 4; ++i) {
                        const uint8_t b = static_cast<uint8_t>(enc_bytes[4 + i] ^ mfc_cipher.byte(0, false));
                        ar_plain = (ar_plain << 8) | b;
                    }
                    if (ar_plain == Crypto1::prngSuccessor(nt, 64)) {
                        const uint32_t at = Crypto1::prngSuccessor(nt, 96);
                        std::vector<uint8_t> at_enc(4), at_par(4);
                        for (std::size_t i = 0; i < 4; ++i) {
                            const uint8_t plain_b = static_cast<uint8_t>((at >> (24 - i * 8)) & 0xFFU);
                            at_enc[i] = static_cast<uint8_t>(plain_b ^ mfc_cipher.byte(0, false));
                            at_par[i] = static_cast<uint8_t>(oddParity8(plain_b) ^ mfc_cipher.peekKeystream());
                        }
                        std::size_t at_bits = 0;
                        const auto fifo = packNineBitGroups(at_enc, at_par, at_bits);
                        (void)driver.replyPassiveTargetBits(fifo.data(), fifo.size(), at_bits, cancellation);
                        mfc_authed = true;
                        ++stats.auth_success;
                        stats.last_event = "Auth OK S" + std::to_string(sector);
                        std::printf("[nfc-emu] MFC Auth OK sector=%zu\n", sector);
                        std::fflush(stdout);
                        if (on_update) on_update(stats);
                        continue;
                    }
                }
            }
            stats.last_event = "Auth timeout/miss S" + std::to_string(sector);
            std::printf("[nfc-emu] MFC Auth S%zu (FDT/timing miss)\n", sector);
            std::fflush(stdout);
            if (on_update) on_update(stats);
            driver.goToSensePassiveTarget();
            continue;
        }

        // Type 2 / NTAG commands:
        if (!is_mfc && opcode == 0x30 && cmd.size() >= 2) {
            const uint8_t page = cmd[1];
            std::array<uint8_t, 16> out{};
            for (std::size_t i = 0; i < 4; ++i) {
                const std::size_t p = page + i;
                if (p < record.pages.size()) {
                    std::copy_n(record.pages[p].begin(), 4, out.begin() + i * 4);
                }
            }
            (void)driver.replyPassiveTarget(out.data(), out.size(), true, cancellation);
            stats.last_event = "NTAG READ p" + std::to_string(page);
            std::printf("[nfc-emu] NTAG READ page=%u\n", page);
            std::fflush(stdout);
            if (on_update) on_update(stats);
            continue;
        }

        if (!is_mfc && opcode == 0x3A && cmd.size() >= 3) {
            const uint8_t start_p = cmd[1];
            const uint8_t end_p   = cmd[2];
            if (end_p >= start_p && (end_p - start_p) < 64) {
                std::vector<uint8_t> out;
                for (uint8_t p = start_p; p <= end_p; ++p) {
                    if (p < record.pages.size()) {
                        out.insert(out.end(), record.pages[p].begin(), record.pages[p].end());
                    } else {
                        out.insert(out.end(), 4, 0x00);
                    }
                }
                (void)driver.replyPassiveTarget(out.data(), out.size(), true, cancellation);
                stats.last_event = "NTAG FAST_READ";
                if (on_update) on_update(stats);
                continue;
            }
        }

        if (!is_mfc && opcode == 0x60 && cmd.size() == 1) {
            // GET_VERSION for NTAG215
            const std::array<uint8_t, 8> ver{0x00, 0x04, 0x04, 0x02, 0x01, 0x00, 0x11, 0x03};
            (void)driver.replyPassiveTarget(ver.data(), ver.size(), true, cancellation);
            stats.last_event = "NTAG GET_VERSION";
            if (on_update) on_update(stats);
            continue;
        }

        if (!is_mfc && opcode == 0x1B && cmd.size() >= 5) {
            const std::array<uint8_t, 2> pack{0x00, 0x00};
            (void)driver.replyPassiveTarget(pack.data(), pack.size(), true, cancellation);
            continue;
        }
    }
    } catch (const NfcCancelled&) {
        // Normal cancellation exit via ESC
    }

    driver.stop();
    return true;
}

} // namespace sigil::nfc
