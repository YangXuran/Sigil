#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "nfc/st25r3916_driver.hpp"
#include "storage/flipper_storage.h"

namespace sigil::nfc {

struct EmulateStats {
    uint32_t select_count   = 0;
    uint32_t command_count  = 0;
    uint32_t auth_attempts  = 0;
    uint32_t auth_success   = 0;
    std::string last_event;
};

// Runs ISO14443-A Passive Target emulation on ST25R3916 until cancelled.
// Supports:
//   - Hardware-level UID / ATQA / SAK emulation (4-byte and 7-byte UIDs)
//   - NTAG / Type 2 READ (0x30), FAST_READ (0x3A), GET_VERSION (0x60)
//   - Best-effort experimental MIFARE Classic Crypto1 Auth (0x60/0x61) & Encrypted Read (0x30)
bool emulateNfcTag(St25r3916Driver& driver, const storage::NfcRecord& record,
                   const CancellationToken& cancellation,
                   const std::function<void(const EmulateStats&)>& on_update,
                   std::string& error);

} // namespace sigil::nfc
