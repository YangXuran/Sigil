#include "rf/capture.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace sigil {

bool saveCapture(const Capture& capture, const std::string& path, std::string& error)
{
    std::ofstream out(path);
    if (!out) {
        error = "cannot write " + path;
        return false;
    }
    out << "sigil-capture 1\n";
    out << "freq " << capture.freq_hz << "\n";
    out << "te " << capture.te_us << "\n";
    out << "protocol " << (capture.protocol.empty() ? "unknown" : capture.protocol) << "\n";
    out << "label " << capture.label << "\n";
    out << "bits " << capture.bits << "\n";
    char value[32];
    std::snprintf(value, sizeof value, "0x%llX", static_cast<unsigned long long>(capture.value));
    out << "value " << value << "\n";
    if (!capture.rssi.empty()) {
        out << "rssi";
        for (const auto& sample : capture.rssi) out << ' ' << sample.ms << ':' << sample.dbm10;
        out << '\n';
    }
    out << "pulses";
    for (const auto& pulse : capture.pulses) {
        out << ' ' << (pulse.on ? '+' : '-') << pulse.us;
    }
    out << '\n';
    return out.good();
}

bool loadCapture(const std::string& path, Capture& capture, std::string& error)
{
    std::ifstream in(path);
    if (!in) {
        error = "cannot read " + path;
        return false;
    }
    std::string line;
    if (!std::getline(in, line) || line.rfind("sigil-capture", 0) != 0) {
        error = path + " is not a sigil capture";
        return false;
    }
    capture = Capture{};
    while (std::getline(in, line)) {
        std::istringstream stream(line);
        std::string key;
        stream >> key;
        if (key == "freq") {
            stream >> capture.freq_hz;
        } else if (key == "te") {
            stream >> capture.te_us;
        } else if (key == "protocol") {
            stream >> capture.protocol;
        } else if (key == "label") {
            std::getline(stream, capture.label);
            if (!capture.label.empty() && capture.label.front() == ' ') capture.label.erase(0, 1);
        } else if (key == "bits") {
            stream >> capture.bits;
        } else if (key == "value") {
            std::string text;
            stream >> text;
            capture.value = std::strtoull(text.c_str(), nullptr, 0);
        } else if (key == "rssi") {
            std::string token;
            while (stream >> token) {
                const size_t colon = token.find(':');
                if (colon == std::string::npos) continue;
                RssiSample sample;
                sample.ms    = static_cast<uint32_t>(std::strtoul(token.substr(0, colon).c_str(), nullptr, 10));
                sample.dbm10 = static_cast<int16_t>(std::strtol(token.substr(colon + 1).c_str(), nullptr, 10));
                capture.rssi.push_back(sample);
            }
        } else if (key == "pulses") {
            std::string token;
            while (stream >> token) {
                if (token.empty()) continue;
                const bool on = token[0] != '-';
                const long us = std::strtol(on ? token.c_str() : token.c_str() + 1, nullptr, 10);
                if (us > 0) capture.pulses.push_back({ on, static_cast<uint32_t>(us) });
            }
        }
    }
    if (capture.pulses.empty()) {
        error = path + " contains no pulses";
        return false;
    }
    return true;
}

bool rssiAt(const Capture& capture, uint32_t ms, int16_t& dbm10)
{
    if (capture.rssi.empty()) return false;
    size_t best      = 0;
    uint32_t delta   = UINT32_MAX;
    for (size_t i = 0; i < capture.rssi.size(); ++i) {
        const uint32_t diff = capture.rssi[i].ms > ms ? capture.rssi[i].ms - ms : ms - capture.rssi[i].ms;
        if (diff < delta) {
            delta = diff;
            best  = i;
        }
        if (capture.rssi[i].ms > ms) break;
    }
    dbm10 = capture.rssi[best].dbm10;
    return true;
}

std::string describe(const Capture& capture)
{
    char buffer[192];
    std::snprintf(buffer, sizeof buffer, "%s %d-bit 0x%llX, te %u us, %zu pulses, %.1f MHz",
                  capture.protocol.empty() ? "OOK" : capture.protocol.c_str(), capture.bits,
                  static_cast<unsigned long long>(capture.value), capture.te_us, capture.pulses.size(),
                  capture.freq_hz / 1e6);
    return buffer;
}

}  // namespace sigil
