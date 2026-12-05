#include "rf/pulses.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace sigil {
namespace pulses {
namespace {

int outliers(const std::vector<uint32_t>& durations, uint32_t te)
{
    if (te == 0) return static_cast<int>(durations.size());
    int bad = 0;
    for (uint32_t value : durations) {
        const int multiple = std::max(1, static_cast<int>(std::lround(static_cast<double>(value) / te)));
        if (std::fabs(static_cast<double>(value) - static_cast<double>(multiple) * te) > 0.32 * te) ++bad;
    }
    return bad;
}

}  // namespace

uint64_t Frame::value() const
{
    uint64_t packed = 0;
    for (uint8_t bit : symbols) packed = (packed << 1) | (bit & 1U);
    return packed;
}

uint32_t estimateTe(const std::vector<Pulse>& train)
{
    std::vector<uint32_t> durations;
    durations.reserve(train.size());
    for (const auto& pulse : train) {
        if (pulse.us >= 60 && pulse.us <= 5000) durations.push_back(pulse.us);
    }
    if (durations.empty()) return 0;
    std::sort(durations.begin(), durations.end());

    const uint32_t low = durations[durations.size() / 10];
    const std::vector<uint32_t> candidates = { low, low / 2, low / 3, durations[durations.size() / 4] };
    uint32_t best     = low ? low : 350;
    int best_outliers = outliers(durations, best);
    for (uint32_t candidate : candidates) {
        if (candidate < 80) continue;
        const int score = outliers(durations, candidate);
        if (score < best_outliers) {
            best_outliers = score;
            best          = candidate;
        }
    }
    return best;
}

std::vector<Frame> split(const std::vector<Pulse>& train, uint32_t te_us)
{
    std::vector<Frame> frames;
    if (te_us == 0) return frames;

    const uint32_t gap = std::max<uint32_t>(te_us * 8, 2000);
    Frame current;
    uint64_t elapsed_us = 0;

    auto close = [&]() {
        if (current.symbols.size() >= 12 && current.symbols.size() <= 64) {
            frames.push_back(current);
        }
        current = Frame{};
    };

    for (size_t i = 0; i < train.size();) {
        const Pulse& pulse = train[i];
        if (!pulse.on) {
            elapsed_us += pulse.us;
            if (pulse.us > gap) close();
            ++i;
            continue;
        }
        if (current.symbols.empty()) current.start_us = elapsed_us;
        const uint32_t off = (i + 1 < train.size()) ? train[i + 1].us : te_us;
        elapsed_us += pulse.us + off;
        if (off > gap) {
            close();
        } else {
            current.symbols.push_back(pulse.us > off ? 1 : 0);
        }
        i += 2;
    }
    close();
    return frames;
}

Decoded decode(const std::vector<Pulse>& train, uint32_t te_us)
{
    Decoded out;
    if (te_us == 0) te_us = estimateTe(train);
    out.te_us = te_us ? te_us : 350;
    const auto frames = split(train, out.te_us);
    out.frames        = static_cast<int>(frames.size());
    if (frames.empty()) return out;

    int best_count = 0;
    for (const auto& candidate : frames) {
        int count = 0;
        for (const auto& other : frames) {
            if (other.value() == candidate.value() && other.symbols.size() == candidate.symbols.size()) ++count;
        }
        if (count > best_count) {
            best_count  = count;
            out.value   = candidate.value();
            out.bits    = static_cast<int>(candidate.symbols.size());
            out.repeats = count;
        }
    }

    if (out.bits == 24) {
        out.protocol = "Princeton";
    } else if (out.bits == 12) {
        out.protocol = (out.te_us >= 520) ? "Nice FLO" : "Came";
    } else if (out.bits > 0) {
        out.protocol = "OOK_" + std::to_string(out.bits);
    }
    return out;
}

std::vector<Pulse> encode(const std::string& protocol, int bits, uint64_t value,
                          uint32_t te_us, int repeat_frames)
{
    std::vector<Pulse> out;
    if (bits <= 0 || bits > 64) return out;
    if (te_us < 80) {
        if (protocol == "Nice FLO") te_us = 700;
        else if (protocol == "Came") te_us = 320;
        else te_us = 350;
    }
    if (repeat_frames < 1) repeat_frames = 1;

    const bool came_or_nice = (protocol == "Came" || protocol == "Nice FLO");
    out.reserve(static_cast<size_t>(repeat_frames * (bits * 2 + 4)));

    for (int r = 0; r < repeat_frames; ++r) {
        if (came_or_nice) {
            // Pilot + 1-TE start bit
            out.push_back({ true, te_us });
            out.push_back({ false, te_us });
            for (int b = bits - 1; b >= 0; --b) {
                const bool one = ((value >> b) & 1ULL) != 0;
                // Came/Nice FLO via our PWM decoder convention: high > low => 1
                out.push_back({ true, one ? te_us * 2 : te_us });
                out.push_back({ false, one ? te_us : te_us * 2 });
            }
            out.push_back({ false, te_us * 36 });
        } else {
            // Princeton / EV1527 / PT2262 standard 1:3 / 3:1 PWM + 1:31 sync tail
            for (int b = bits - 1; b >= 0; --b) {
                const bool one = ((value >> b) & 1ULL) != 0;
                out.push_back({ true, one ? te_us * 3 : te_us });
                out.push_back({ false, one ? te_us : te_us * 3 });
            }
            out.push_back({ true, te_us });
            out.push_back({ false, te_us * 31 });
        }
    }
    return out;
}

std::vector<std::pair<uint32_t, int>> widthHistogram(const std::vector<Pulse>& train, uint32_t bin_us)
{
    std::map<uint32_t, int> bins;
    if (bin_us == 0) bin_us = 10;
    for (const auto& pulse : train) {
        const uint32_t bucket = (pulse.us / bin_us) * bin_us;
        bins[bucket] += 1;
    }
    std::vector<std::pair<uint32_t, int>> out(bins.begin(), bins.end());
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    return out;
}

std::string format(const std::vector<Pulse>& train, size_t limit)
{
    std::string text;
    char buffer[32];
    const size_t count = std::min(limit, train.size());
    for (size_t i = 0; i < count; ++i) {
        std::snprintf(buffer, sizeof buffer, "%s%u ", train[i].on ? "" : "-", train[i].us);
        text += buffer;
    }
    if (train.size() > count) text += "... (" + std::to_string(train.size()) + " pulses)";
    return text;
}

}  // namespace pulses
}  // namespace sigil
