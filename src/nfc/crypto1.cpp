#include "nfc/crypto1.h"

namespace sigil::nfc {
namespace {

// Feedback polynomials of the two interleaved halves of the 48-bit LFSR.
constexpr uint32_t kLfPolyOdd  = 0x29CE5C;
constexpr uint32_t kLfPolyEven = 0x870804;

constexpr uint32_t bit(uint32_t value, int index)
{
    return (value >> index) & 1;
}

// The key is 48 bits wide, so the loading step must not go through the 32-bit helper.
constexpr uint64_t bit64(uint64_t value, int index)
{
    return (value >> index) & 1;
}

// Big-endian bit order used by the 32-bit word helpers.
constexpr uint32_t beBit(uint32_t value, int index)
{
    return bit(value, index ^ 24);
}

// The 20-bit non-linear filter: five 4-bit lookups combined into an index into a constant.
int filter(uint32_t x)
{
    uint32_t f;
    f = 0xf22c0 >> (x & 0xf) & 16;
    f |= 0x6c9c0 >> (x >> 4 & 0xf) & 8;
    f |= 0x3c8b0 >> (x >> 8 & 0xf) & 4;
    f |= 0x1e458 >> (x >> 12 & 0xf) & 2;
    f |= 0x0d938 >> (x >> 16 & 0xf) & 1;
    return static_cast<int>(bit(0xEC57E80A, static_cast<int>(f)));
}

}  // namespace

uint8_t evenParity32(uint32_t value)
{
    value ^= value >> 16;
    value ^= value >> 8;
    value ^= value >> 4;
    value &= 0xf;
    return static_cast<uint8_t>((0x6996 >> value) & 1);
}

uint8_t oddParity8(uint8_t value)
{
    return static_cast<uint8_t>(~evenParity32(value) & 1);
}

uint8_t Crypto1::peekKeystream() const
{
    return static_cast<uint8_t>(filter(odd_));
}

void Crypto1::init(uint64_t key)
{
    odd_  = 0;
    even_ = 0;
    for (int i = 47; i > 0; i -= 2) {
        odd_  = (odd_ << 1) | static_cast<uint32_t>(bit64(key, (i - 1) ^ 7));
        even_ = (even_ << 1) | static_cast<uint32_t>(bit64(key, i ^ 7));
    }
}

uint8_t Crypto1::bit(uint8_t input, bool encrypted)
{
    const uint8_t keystream = static_cast<uint8_t>(filter(odd_));

    uint32_t feedback = keystream & (encrypted ? 1u : 0u);
    feedback ^= static_cast<uint32_t>(input & 1u);
    feedback ^= kLfPolyOdd & odd_;
    feedback ^= kLfPolyEven & even_;

    even_ = (even_ << 1) | evenParity32(feedback);
    // The two halves are interleaved, so a bit step swaps them.
    const uint32_t swap = odd_;
    odd_                = even_;
    even_               = swap;

    return keystream;
}

uint8_t Crypto1::byte(uint8_t input, bool encrypted)
{
    // LSB first: the card shifts the least significant bit in first.
    uint8_t keystream = 0;
    for (int i = 0; i < 8; ++i) {
        const uint8_t ks = bit(static_cast<uint8_t>((input >> i) & 1), encrypted);
        keystream        = static_cast<uint8_t>(keystream | (ks << i));
    }
    return keystream;
}

uint32_t Crypto1::word(uint32_t input, bool encrypted)
{
    uint32_t keystream = 0;
    for (int i = 0; i < 32; ++i) {
        const uint8_t ks = bit(static_cast<uint8_t>(beBit(input, i)), encrypted);
        keystream |= static_cast<uint32_t>(ks) << (i ^ 24);
    }
    return keystream;
}

uint8_t Crypto1::rollbackBit(uint8_t input, bool encrypted)
{
    odd_ &= 0xffffff;
    const uint32_t swap = odd_;
    odd_                = even_;
    even_               = swap;

    uint32_t out = even_ & 1;
    even_ >>= 1;
    out ^= kLfPolyEven & even_;
    out ^= kLfPolyOdd & odd_;
    out ^= static_cast<uint32_t>(input & 1);
    const uint8_t keystream = static_cast<uint8_t>(filter(odd_));
    out ^= keystream & (encrypted ? 1u : 0u);
    even_ |= static_cast<uint32_t>(evenParity32(out)) << 23;
    return keystream;
}

uint64_t Crypto1::lfsr() const
{
    uint64_t value = 0;
    for (int i = 23; i >= 0; --i) {
        value = (value << 1) | (odd_ >> (i ^ 3) & 1);
        value = (value << 1) | (even_ >> (i ^ 3) & 1);
    }
    return value;
}

uint32_t Crypto1::prngSuccessor(uint32_t value, uint32_t steps)
{
    // MIFARE's nonce PRNG in the reference byte-swapped 32-bit representation.
    // Known trace: 6317ECF0 +64 -> BB2A17BC, +96 -> 70010929.
    const auto swapEndian = [](uint32_t x) {
        return (x >> 24) | ((x >> 8) & 0x0000FF00U) | ((x << 8) & 0x00FF0000U) | (x << 24);
    };
    uint32_t reg = swapEndian(value);
    for (uint32_t i = 0; i < steps; ++i) {
        const uint32_t feedback = ((reg >> 16) ^ (reg >> 18) ^ (reg >> 19) ^ (reg >> 21)) & 1U;
        reg = (reg >> 1) | (feedback << 31);
    }
    return swapEndian(reg);
}

}  // namespace sigil::nfc
