#pragma once

#include <cstdint>

namespace sigil::nfc {

// Crypto1, the MIFARE Classic stream cipher. Clean-room implementation from the published
// algorithm (Garcia et al., "Dismantling MIFARE Classic"): a 48-bit LFSR split into odd/even
// halves, a 20-bit non-linear filter output, and bit-serial state updates.
//
// The ST25R3916 has no Crypto1 engine, so every keystream bit here is computed by the CPU and
// the resulting frames must be sent with manually controlled parity bits.
class Crypto1 {
public:
    Crypto1() = default;
    explicit Crypto1(uint64_t key) { init(key); }

    void init(uint64_t key);

    // One bit. `encrypted` selects whether the input bit feeds back (encrypt/decrypt) or is
    // ignored (when the card's plaintext nonce is shifted in). Returns one keystream bit.
    uint8_t bit(uint8_t input, bool encrypted);

    // MSB-first byte/word helpers. Return the keystream; XOR it with the data to encrypt.
    uint8_t byte(uint8_t input, bool encrypted);
    uint32_t word(uint32_t input, bool encrypted);

    // Reverse the LFSR by one bit, used by the key-recovery code and by round-trip tests.
    uint8_t rollbackBit(uint8_t input, bool encrypted);

    // The keystream bit the cipher would emit next, without advancing. MIFARE uses it as the
    // per-byte parity keystream bit.
    uint8_t peekKeystream() const;

    uint32_t odd() const { return odd_; }
    uint32_t even() const { return even_; }
    uint64_t lfsr() const;

    // MIFARE's 16-bit nonce generator: advances the 32-bit PRNG by n steps.
    static uint32_t prngSuccessor(uint32_t value, uint32_t steps);

private:
    uint32_t odd_  = 0;
    uint32_t even_ = 0;
};

uint8_t evenParity32(uint32_t value);

// MIFARE protects each byte with odd parity, not even.
uint8_t oddParity8(uint8_t value);

}  // namespace sigil::nfc
