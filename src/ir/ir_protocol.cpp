#include "ir/ir_protocol.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace sigil::ir {
namespace {

bool nearUs(uint32_t actual, uint32_t target, float tolerance = 0.30f)
{
    const float diff = std::fabs(static_cast<float>(actual) - static_cast<float>(target));
    return diff <= static_cast<float>(target) * tolerance;
}

std::vector<Pulse> trimToFirstBurst(const std::vector<Pulse>& train)
{
    std::vector<Pulse> out;
    bool started = false;
    for (const auto& p : train) {
        if (!started) {
            if (!p.on || p.us < 200) continue;
            started = true;
        }
        if (!p.on && p.us > 45'000) {
            break; // End of first complete IR frame before repeat gap
        }
        out.push_back(p);
    }
    while (!out.empty() && !out.back().on) {
        out.pop_back();
    }
    return out;
}

bool tryDecodeNecOrSamsung(const std::vector<Pulse>& burst, IrSignal& out)
{
    // Leader (mark + space) + 32 bits * (mark + space) + stop mark = 67 pulses
    if (burst.size() < 67) return false;
    const bool is_nec     = burst[0].on && nearUs(burst[0].us, 9000, 0.28f) && !burst[1].on && nearUs(burst[1].us, 4500, 0.28f);
    const bool is_samsung = burst[0].on && nearUs(burst[0].us, 4500, 0.28f) && !burst[1].on && nearUs(burst[1].us, 4500, 0.28f);
    if (!is_nec && !is_samsung) return false;

    uint32_t raw = 0;
    for (int bit = 0; bit < 32; ++bit) {
        const Pulse& mark  = burst[2 + bit * 2];
        const Pulse& space = burst[2 + bit * 2 + 1];
        if (!mark.on || space.on) return false;
        if (!nearUs(mark.us, 560, 0.42f)) return false;
        if (nearUs(space.us, 1690, 0.32f)) {
            raw |= (1UL << bit);
        } else if (!nearUs(space.us, 560, 0.42f)) {
            return false;
        }
    }

    const uint8_t b0 = static_cast<uint8_t>(raw & 0xFF);
    const uint8_t b1 = static_cast<uint8_t>((raw >> 8) & 0xFF);
    const uint8_t b2 = static_cast<uint8_t>((raw >> 16) & 0xFF);
    const uint8_t b3 = static_cast<uint8_t>((raw >> 24) & 0xFF);

    out.parsed     = true;
    out.frequency  = 38000;
    out.duty_cycle = 0.33f;
    if (is_samsung) {
        out.protocol = "Samsung32";
        out.address  = b0;
        out.command  = (static_cast<uint8_t>(~b2) == b3) ? b2 : (static_cast<uint32_t>(b2) | (static_cast<uint32_t>(b3) << 8));
    } else if (static_cast<uint8_t>(~b0) == b1 && static_cast<uint8_t>(~b2) == b3) {
        out.protocol = "NEC";
        out.address  = b0;
        out.command  = b2;
    } else {
        out.protocol = "NECext";
        out.address  = static_cast<uint32_t>(b0) | (static_cast<uint32_t>(b1) << 8);
        out.command  = (static_cast<uint8_t>(~b2) == b3)
                           ? b2
                           : (static_cast<uint32_t>(b2) | (static_cast<uint32_t>(b3) << 8));
    }
    return true;
}

bool tryDecodeSonySirc(const std::vector<Pulse>& burst, IrSignal& out)
{
    if (burst.size() < 25) return false; // 12-bit SIRC = leader mark/space (2) + 11*(mark+space) + last mark = 25
    if (!burst[0].on || !nearUs(burst[0].us, 2400, 0.28f)) return false;
    if (burst[1].on || !nearUs(burst[1].us, 600, 0.35f)) return false;

    int bits = 0;
    uint32_t raw = 0;
    for (size_t i = 2; i < burst.size() && bits < 20; i += 2) {
        const Pulse& mark = burst[i];
        if (!mark.on) return false;
        if (nearUs(mark.us, 1200, 0.32f)) {
            raw |= (1UL << bits);
        } else if (!nearUs(mark.us, 600, 0.38f)) {
            break;
        }
        ++bits;
        if (i + 1 < burst.size()) {
            if (burst[i + 1].on || !nearUs(burst[i + 1].us, 600, 0.40f)) break;
        }
    }

    if (bits != 12 && bits != 15 && bits != 20) return false;
    out.parsed     = true;
    out.protocol   = (bits == 12) ? "SIRC" : (bits == 15 ? "SIRC15" : "SIRC20");
    out.command    = raw & 0x7FU;
    out.address    = raw >> 7;
    out.frequency  = 40000;
    out.duty_cycle = 0.33f;
    return true;
}

std::string trim(const std::string& s)
{
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

std::string formatFlipperLeBytes(uint32_t v)
{
    char buf[24];
    std::snprintf(buf, sizeof buf, "%02X %02X %02X %02X",
                  v & 0xFFU, (v >> 8) & 0xFFU, (v >> 16) & 0xFFU, (v >> 24) & 0xFFU);
    return buf;
}

uint32_t parseFlipperLeBytes(const std::string& text)
{
    std::istringstream ss(text);
    std::string tok;
    uint32_t out = 0;
    int shift = 0;
    while (ss >> tok && shift < 32) {
        const uint32_t byte = static_cast<uint32_t>(std::strtoul(tok.c_str(), nullptr, 16)) & 0xFFU;
        out |= (byte << shift);
        shift += 8;
    }
    return out;
}

}  // namespace

IrSignal decode(const std::vector<Pulse>& train)
{
    IrSignal out;
    const auto burst = trimToFirstBurst(train);
    out.pulses = burst.empty() ? train : burst;
    if (out.pulses.empty()) return out;

    if (tryDecodeNecOrSamsung(out.pulses, out)) {
        char name_buf[32];
        std::snprintf(name_buf, sizeof name_buf, "%s_%02X", out.protocol.c_str(), out.command & 0xFFU);
        out.name = name_buf;
        return out;
    }
    if (tryDecodeSonySirc(out.pulses, out)) {
        char name_buf[32];
        std::snprintf(name_buf, sizeof name_buf, "%s_%02X", out.protocol.c_str(), out.command & 0xFFU);
        out.name = name_buf;
        return out;
    }

    out.parsed     = false;
    out.protocol   = "RAW";
    out.name       = "RAW_IR";
    out.frequency  = 38000;
    out.duty_cycle = 0.33f;
    return out;
}

std::vector<Pulse> encode(const IrSignal& signal, int repeat_frames)
{
    if (repeat_frames < 1) repeat_frames = 1;
    if (!signal.parsed || signal.protocol == "RAW") {
        if (repeat_frames == 1) return signal.pulses;
        std::vector<Pulse> repeated;
        for (int r = 0; r < repeat_frames; ++r) {
            repeated.insert(repeated.end(), signal.pulses.begin(), signal.pulses.end());
            if (r + 1 < repeat_frames) repeated.push_back({ false, 45'000 });
        }
        return repeated;
    }

    std::vector<Pulse> single;
    if (signal.protocol == "NEC" || signal.protocol == "NECext" || signal.protocol == "Samsung32") {
        const bool samsung = (signal.protocol == "Samsung32");
        uint32_t raw = 0;
        if (signal.protocol == "NEC") {
            const uint8_t a = static_cast<uint8_t>(signal.address & 0xFFU);
            const uint8_t c = static_cast<uint8_t>(signal.command & 0xFFU);
            raw = static_cast<uint32_t>(a) |
                  (static_cast<uint32_t>(static_cast<uint8_t>(~a)) << 8) |
                  (static_cast<uint32_t>(c) << 16) |
                  (static_cast<uint32_t>(static_cast<uint8_t>(~c)) << 24);
        } else if (samsung) {
            const uint8_t a = static_cast<uint8_t>(signal.address & 0xFFU);
            const uint8_t c = static_cast<uint8_t>(signal.command & 0xFFU);
            raw = static_cast<uint32_t>(a) |
                  (static_cast<uint32_t>(a) << 8) |
                  (static_cast<uint32_t>(c) << 16) |
                  (static_cast<uint32_t>(static_cast<uint8_t>(~c)) << 24);
        } else {
            const uint16_t a = static_cast<uint16_t>(signal.address & 0xFFFFU);
            const uint16_t c = (signal.command <= 0xFFU)
                                   ? static_cast<uint16_t>((signal.command & 0xFFU) |
                                                           ((~signal.command & 0xFFU) << 8))
                                   : static_cast<uint16_t>(signal.command & 0xFFFFU);
            raw = static_cast<uint32_t>(a) | (static_cast<uint32_t>(c) << 16);
        }

        single.push_back({ true, samsung ? 4500U : 9000U });
        single.push_back({ false, 4500U });
        for (int b = 0; b < 32; ++b) {
            const bool one = ((raw >> b) & 1UL) != 0;
            single.push_back({ true, 560U });
            single.push_back({ false, one ? 1690U : 560U });
        }
        single.push_back({ true, 560U });
    } else if (signal.protocol == "SIRC" || signal.protocol == "SIRC15" || signal.protocol == "SIRC20") {
        const int bits = (signal.protocol == "SIRC15") ? 15 : (signal.protocol == "SIRC20" ? 20 : 12);
        const uint32_t raw = (signal.command & 0x7FU) | (signal.address << 7);
        single.push_back({ true, 2400U });
        single.push_back({ false, 600U });
        for (int b = 0; b < bits; ++b) {
            const bool one = ((raw >> b) & 1UL) != 0;
            single.push_back({ true, one ? 1200U : 600U });
            if (b + 1 < bits) single.push_back({ false, 600U });
        }
    } else {
        single = signal.pulses;
    }

    std::vector<Pulse> out;
    for (int r = 0; r < repeat_frames; ++r) {
        out.insert(out.end(), single.begin(), single.end());
        if (r + 1 < repeat_frames) out.push_back({ false, 40'000U });
    }
    return out;
}

bool saveFlipperIr(const std::vector<IrSignal>& signals, const std::string& path, std::string& error)
{
    if (signals.empty()) {
        error = "no IR signals to save";
        return false;
    }
    std::ofstream out(path);
    if (!out) {
        error = "cannot write " + path;
        return false;
    }
    out << "Filetype: IR signals file\n";
    out << "Version: 1\n";
    for (const auto& sig : signals) {
        out << "#\n";
        out << "name: " << (sig.name.empty() ? "Button" : sig.name) << "\n";
        if (sig.parsed && sig.protocol != "RAW") {
            out << "type: parsed\n";
            out << "protocol: " << sig.protocol << "\n";
            out << "address: " << formatFlipperLeBytes(sig.address) << "\n";
            out << "command: " << formatFlipperLeBytes(sig.command) << "\n";
        } else {
            out << "type: raw\n";
            out << "frequency: " << (sig.frequency ? sig.frequency : 38000U) << "\n";
            char duty[24];
            std::snprintf(duty, sizeof duty, "%.6f", sig.duty_cycle > 0.0f ? sig.duty_cycle : 0.33f);
            out << "duty_cycle: " << duty << "\n";
            out << "data:";
            bool expect_on = true;
            for (const auto& p : sig.pulses) {
                if (p.us == 0) continue;
                if (p.on != expect_on && expect_on) {
                    continue; // Flipper raw IR always begins with a mark
                }
                out << ' ' << p.us;
                expect_on = !p.on;
            }
            out << "\n";
        }
    }
    return out.good();
}

bool saveFlipperIr(const IrSignal& signal, const std::string& path, std::string& error)
{
    return saveFlipperIr(std::vector<IrSignal>{ signal }, path, error);
}

bool loadFlipperIr(const std::string& path, std::vector<IrSignal>& signals, std::string& error)
{
    std::ifstream in(path);
    if (!in) {
        error = "cannot read " + path;
        return false;
    }
    signals.clear();
    std::string header;
    if (!std::getline(in, header) || trim(header) != "Filetype: IR signals file") {
        error = path + " is not a Flipper IR file";
        return false;
    }

    IrSignal current;
    bool in_block = false;
    auto flushCurrent = [&]() {
        if (!in_block) return;
        if (current.parsed && current.pulses.empty()) {
            current.pulses = encode(current, 1);
        }
        if (current.parsed || !current.pulses.empty()) {
            signals.push_back(current);
        }
        current  = IrSignal{};
        in_block = false;
    };

    std::string line;
    while (std::getline(in, line)) {
        const std::string t = trim(line);
        if (t.empty() || t.rfind("Version:", 0) == 0) continue;
        if (t[0] == '#') {
            flushCurrent();
            continue;
        }
        const auto colon = t.find(':');
        if (colon == std::string::npos) continue;
        const std::string key = trim(t.substr(0, colon));
        const std::string val = trim(t.substr(colon + 1));

        if (key == "name") {
            if (in_block) flushCurrent();
            in_block     = true;
            current.name = val;
        } else if (key == "type") {
            in_block       = true;
            current.parsed = (val == "parsed");
        } else if (key == "protocol") {
            current.protocol = val;
            if (val.rfind("SIRC", 0) == 0) current.frequency = 40000;
        } else if (key == "address") {
            current.address = parseFlipperLeBytes(val);
        } else if (key == "command") {
            current.command = parseFlipperLeBytes(val);
        } else if (key == "frequency") {
            current.frequency = static_cast<uint32_t>(std::strtoul(val.c_str(), nullptr, 10));
        } else if (key == "duty_cycle") {
            current.duty_cycle = std::strtof(val.c_str(), nullptr);
        } else if (key == "data") {
            std::istringstream ss(val);
            uint32_t dur = 0;
            bool on = true;
            while (ss >> dur) {
                if (dur > 0) {
                    current.pulses.push_back({ on, dur });
                    on = !on;
                }
            }
        }
    }
    flushCurrent();

    if (signals.empty()) {
        error = path + " contains no valid IR signals";
        return false;
    }
    return true;
}

std::string describe(const IrSignal& signal)
{
    char buf[96];
    if (signal.parsed && signal.protocol != "RAW") {
        std::snprintf(buf, sizeof buf, "%s A:0x%02X C:0x%02X",
                      signal.protocol.c_str(), signal.address, signal.command);
    } else {
        std::snprintf(buf, sizeof buf, "RAW %zu pulses @ %ukHz",
                      signal.pulses.size(), (signal.frequency ? signal.frequency : 38000U) / 1000U);
    }
    return buf;
}

}  // namespace sigil::ir
