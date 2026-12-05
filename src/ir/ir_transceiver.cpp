#include "ir/ir_transceiver.h"

#if !defined(__linux__)
#error "IrTransceiver is only available on Linux"
#endif

#include <dirent.h>
#include <fcntl.h>
#include <gpiod.h>
#include <linux/lirc.h>
#include <poll.h>
#include <spdlog/spdlog.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <thread>

namespace sigil::ir {
namespace {

struct PinSnapshot {
    int gpio = -1;
    std::string function;
    std::string output;
    std::string pull;
    bool valid = false;

    static PinSnapshot capture(int gpio)
    {
        PinSnapshot s;
        s.gpio = gpio;
        std::string out;
        FILE* pipe = ::popen(("pinctrl get " + std::to_string(gpio) + " 2>/dev/null").c_str(), "r");
        if (!pipe) return s;
        char buf[256];
        while (std::fgets(buf, sizeof buf, pipe)) out += buf;
        ::pclose(pipe);

        std::istringstream ss(out);
        std::vector<std::string> parts;
        std::string tok;
        while (ss >> tok) parts.push_back(tok);
        if (parts.size() < 4 || parts[0] != std::to_string(gpio) + ":") return s;

        s.function = parts[1];
        size_t idx = 2;
        if (s.function == "op" && idx < parts.size() && (parts[idx] == "dh" || parts[idx] == "dl")) {
            s.output = parts[idx++];
        }
        if (idx < parts.size() &&
            (parts[idx] == "pn" || parts[idx] == "pu" || parts[idx] == "pd" || parts[idx] == "--")) {
            s.pull = parts[idx];
        }
        s.valid = true;
        return s;
    }

    void restore() const
    {
        if (!valid) return;
        std::string cmd = "pinctrl set " + std::to_string(gpio) + " " + function;
        if (function == "op" && !output.empty()) cmd += " " + output;
        if (!pull.empty() && pull != "--") cmd += " " + pull;
        cmd += " >/dev/null 2>&1";
        (void)std::system(cmd.c_str());
    }
};

struct PinGuard {
    PinSnapshot snap;
    explicit PinGuard(int gpio) : snap(PinSnapshot::capture(gpio)) {}
    ~PinGuard() { snap.restore(); }
};

struct RawEdge {
    bool mark; // true = IR carrier present (pin LOW on TSOP receiver)
    uint64_t ns;
};

std::vector<Pulse> edgesToPulses(const std::vector<RawEdge>& edges, uint32_t min_us = 120)
{
    std::vector<Pulse> pulses;
    if (edges.size() < 2) return pulses;
    pulses.reserve(edges.size());
    for (size_t i = 1; i < edges.size(); ++i) {
        if (edges[i].ns <= edges[i - 1].ns) continue;
        const uint32_t us = static_cast<uint32_t>((edges[i].ns - edges[i - 1].ns) / 1000ULL);
        if (us < min_us) {
            if (!pulses.empty()) pulses.back().us += us;
            continue;
        }
        if (!pulses.empty() && pulses.back().on == edges[i - 1].mark) {
            pulses.back().us += us;
        } else {
            pulses.push_back({ edges[i - 1].mark, us });
        }
    }
    // Strip leading idle space if present
    while (!pulses.empty() && !pulses.front().on) {
        pulses.erase(pulses.begin());
    }
    return pulses;
}

bool receiveViaGpiod(int gpio, std::chrono::milliseconds timeout, std::vector<RawEdge>& edges,
                     const std::function<bool()>& should_cancel, bool& line_busy, std::string& error)
{
    line_busy = false;
    gpiod_chip* chip = gpiod_chip_open("/dev/gpiochip0");
    if (!chip) {
        error = std::string("open /dev/gpiochip0: ") + std::strerror(errno);
        return false;
    }

    gpiod_line_settings* settings  = gpiod_line_settings_new();
    gpiod_line_config* line_cfg    = gpiod_line_config_new();
    gpiod_request_config* req_cfg  = gpiod_request_config_new();
    if (!settings || !line_cfg || !req_cfg) {
        if (req_cfg) gpiod_request_config_free(req_cfg);
        if (line_cfg) gpiod_line_config_free(line_cfg);
        if (settings) gpiod_line_settings_free(settings);
        gpiod_chip_close(chip);
        error = "cannot allocate libgpiod settings";
        return false;
    }

    gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_INPUT);
    gpiod_line_settings_set_bias(settings, GPIOD_LINE_BIAS_PULL_UP);
    gpiod_line_settings_set_edge_detection(settings, GPIOD_LINE_EDGE_BOTH);
    gpiod_line_settings_set_event_clock(settings, GPIOD_LINE_CLOCK_MONOTONIC);

    unsigned int offset = static_cast<unsigned int>(gpio);
    gpiod_line_config_add_line_settings(line_cfg, &offset, 1, settings);
    gpiod_request_config_set_consumer(req_cfg, "sigil-ir-rx");

    gpiod_line_request* req = gpiod_chip_request_lines(chip, req_cfg, line_cfg);
    const int req_errno = errno;
    gpiod_request_config_free(req_cfg);
    gpiod_line_config_free(line_cfg);
    gpiod_line_settings_free(settings);

    if (!req) {
        gpiod_chip_close(chip);
        line_busy = (req_errno == EBUSY);
        error = std::string("request IR RX GPIO") + std::to_string(gpio) + ": " + std::strerror(req_errno);
        return false;
    }

    gpiod_edge_event_buffer* buf = gpiod_edge_event_buffer_new(256);
    if (!buf) {
        gpiod_line_request_release(req);
        gpiod_chip_close(chip);
        error = "cannot allocate IR edge buffer";
        return false;
    }

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    auto last_edge_wall = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() < deadline) {
        if (should_cancel && should_cancel()) break;
        const int ready = gpiod_line_request_wait_edge_events(req, 40'000'000); // 40 ms slice
        if (ready < 0) break;
        if (ready == 0) {
            if (edges.size() >= 16 &&
                std::chrono::steady_clock::now() - last_edge_wall > std::chrono::milliseconds(75)) {
                break; // Complete IR burst captured
            }
            continue;
        }
        const int count = gpiod_line_request_read_edge_events(req, buf, 256);
        for (int i = 0; i < count; ++i) {
            gpiod_edge_event* ev = gpiod_edge_event_buffer_get_event(buf, static_cast<unsigned long>(i));
            if (!ev) continue;
            // TSOP receiver is active-low: falling edge starts a 38 kHz mark, rising edge starts space.
            const bool mark = gpiod_edge_event_get_event_type(ev) == GPIOD_EDGE_EVENT_FALLING_EDGE;
            edges.push_back({ mark, gpiod_edge_event_get_timestamp_ns(ev) });
            last_edge_wall = std::chrono::steady_clock::now();
        }
        if (edges.size() > 8192) break;
    }

    gpiod_edge_event_buffer_free(buf);
    gpiod_line_request_release(req);
    gpiod_chip_close(chip);
    return true;
}

// Fallback when BCM7 (SPI0_CE1_N) is reserved in gpiochip0 by spi-bcm2835 cs-gpios:
// read-only poll of Raspberry Pi BCM2835/BCM2710 GPLEV0 via /dev/gpiomem.
bool receiveViaGpiomem(int gpio, std::chrono::milliseconds timeout, std::vector<RawEdge>& edges,
                       const std::function<bool()>& should_cancel, std::string& error)
{
    const int fd = ::open("/dev/gpiomem", O_RDONLY | O_SYNC);
    if (fd < 0) {
        error = std::string("open /dev/gpiomem: ") + std::strerror(errno);
        return false;
    }
    void* map = ::mmap(nullptr, 4096, PROT_READ, MAP_SHARED, fd, 0);
    ::close(fd);
    if (map == MAP_FAILED) {
        error = std::string("mmap /dev/gpiomem: ") + std::strerror(errno);
        return false;
    }

    const auto* regs = static_cast<const volatile uint32_t*>(map);
    constexpr size_t kGpLev0Index = 0x34 / sizeof(uint32_t);
    const uint32_t mask = 1U << static_cast<unsigned>(gpio);

    auto nowNs = []() -> uint64_t {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch())
                .count());
    };

    const uint64_t start_ns    = nowNs();
    const uint64_t deadline_ns = start_ns + static_cast<uint64_t>(timeout.count()) * 1'000'000ULL;
    bool prev_mark = ((regs[kGpLev0Index] & mask) == 0);
    uint64_t last_edge_ns = start_ns;
    uint32_t spin = 0;

    while (true) {
        const uint64_t t = nowNs();
        if (t >= deadline_ns) break;
        if ((++spin & 0x3FFFU) == 0) {
            if (should_cancel && should_cancel()) break;
            if (edges.empty()) {
                // Sleep briefly while idle; once the 9 ms leader mark begins, spin tight for 1 us precision.
                std::this_thread::sleep_for(std::chrono::microseconds(150));
            }
        }
        const bool mark = ((regs[kGpLev0Index] & mask) == 0);
        if (mark != prev_mark) {
            edges.push_back({ mark, t });
            prev_mark    = mark;
            last_edge_ns = t;
            if (edges.size() > 8192) break;
        } else if (edges.size() >= 16 && !mark && (t - last_edge_ns) > 75'000'000ULL) {
            break;
        }
    }

    ::munmap(const_cast<void*>(map), 4096);
    return true;
}

std::string findLircDevice(bool want_tx)
{
    DIR* dir = ::opendir("/dev");
    if (!dir) return {};
    std::vector<std::string> candidates;
    while (const dirent* ent = ::readdir(dir)) {
        if (std::strncmp(ent->d_name, "lirc", 4) == 0) {
            candidates.emplace_back(std::string("/dev/") + ent->d_name);
        }
    }
    ::closedir(dir);
    std::sort(candidates.begin(), candidates.end());

    const uint32_t required = want_tx ? LIRC_CAN_SEND_PULSE : LIRC_CAN_REC_MODE2;
    for (const auto& path : candidates) {
        const int fd = ::open(path.c_str(), (want_tx ? O_RDWR : O_RDONLY) | O_NONBLOCK);
        if (fd < 0) continue;
        uint32_t features = 0;
        const int rc = ::ioctl(fd, LIRC_GET_FEATURES, &features);
        ::close(fd);
        if (rc == 0 && (features & required) == required) {
            return path;
        }
    }
    return {};
}

bool receiveViaLirc(const std::string& path, std::chrono::milliseconds timeout, std::vector<Pulse>& pulses,
                    const std::function<bool()>& should_cancel, std::string& error)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK);
    if (fd < 0) {
        error = "open " + path + ": " + std::strerror(errno);
        return false;
    }

    uint32_t mode = LIRC_MODE_MODE2;
    if (::ioctl(fd, LIRC_SET_REC_MODE, &mode) < 0) {
        error = "LIRC_SET_REC_MODE on " + path + ": " + std::strerror(errno);
        ::close(fd);
        return false;
    }

    // Drain any stale queued events before listening for a fresh press.
    uint32_t drain_buf[64];
    while (::read(fd, drain_buf, sizeof(drain_buf)) > 0) {}

    const auto deadline = std::chrono::steady_clock::now() + timeout;
    auto last_edge_wall = std::chrono::steady_clock::now();
    bool saw_timeout_marker = false;

    while (std::chrono::steady_clock::now() < deadline) {
        if (should_cancel && should_cancel()) break;
        pollfd pfd{ fd, POLLIN, 0 };
        const int pr = ::poll(&pfd, 1, 40);
        if (pr < 0) {
            if (errno == EINTR) continue;
            error = "poll " + path + ": " + std::strerror(errno);
            ::close(fd);
            return false;
        }
        if (pr == 0) {
            if (pulses.size() >= 16 &&
                (saw_timeout_marker ||
                 std::chrono::steady_clock::now() - last_edge_wall > std::chrono::milliseconds(75))) {
                break;
            }
            continue;
        }

        uint32_t buf[128];
        const ssize_t nbytes = ::read(fd, buf, sizeof(buf));
        if (nbytes <= 0) continue;
        const size_t count = static_cast<size_t>(nbytes) / sizeof(uint32_t);
        for (size_t i = 0; i < count; ++i) {
            const uint32_t sample = buf[i];
            const uint32_t kind   = sample & LIRC_MODE2_MASK;
            const uint32_t us     = sample & LIRC_VALUE_MASK;
            if (kind == LIRC_MODE2_PULSE) {
                if (us > 0) {
                    if (!pulses.empty() && pulses.back().on) {
                        pulses.back().us += us;
                    } else {
                        pulses.push_back({ true, us });
                    }
                    last_edge_wall = std::chrono::steady_clock::now();
                    saw_timeout_marker = false;
                }
            } else if (kind == LIRC_MODE2_SPACE) {
                if (!pulses.empty() && us > 0) {
                    if (!pulses.back().on) {
                        pulses.back().us += us;
                    } else {
                        pulses.push_back({ false, us });
                    }
                    last_edge_wall = std::chrono::steady_clock::now();
                    saw_timeout_marker = false;
                }
            } else if (kind == LIRC_MODE2_TIMEOUT) {
                if (pulses.size() >= 16) {
                    saw_timeout_marker = true;
                }
            }
        }
        if (saw_timeout_marker && pulses.size() >= 16) break;
        if (pulses.size() > 8192) break;
    }

    ::close(fd);
    return true;
}

bool transmitViaLirc(const std::string& path, const std::vector<Pulse>& pulses, uint32_t carrier_hz,
                     float duty_cycle, std::string& error)
{
    std::vector<uint32_t> durations;
    durations.reserve(pulses.size());
    bool expecting_on = true;
    for (const auto& p : pulses) {
        if (p.us == 0) continue;
        if (durations.empty() && !p.on) continue; // Strip leading space
        if (p.on == expecting_on) {
            durations.push_back(p.us);
            expecting_on = !expecting_on;
        } else if (!durations.empty()) {
            durations.back() += p.us;
        }
    }
    // gpio-ir-tx requires an odd number of samples (ending with a mark/pulse).
    if (!durations.empty() && (durations.size() % 2) == 0) {
        durations.pop_back();
    }
    if (durations.empty()) {
        error = "IR pulse train has no marks";
        return false;
    }

    const int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        error = "open " + path + ": " + std::strerror(errno);
        return false;
    }

    uint32_t mode = LIRC_MODE_PULSE;
    if (::ioctl(fd, LIRC_SET_SEND_MODE, &mode) < 0) {
        error = "LIRC_SET_SEND_MODE on " + path + ": " + std::strerror(errno);
        ::close(fd);
        return false;
    }
    uint32_t freq = carrier_hz;
    if (::ioctl(fd, LIRC_SET_SEND_CARRIER, &freq) < 0) {
        spdlog::debug("[ir] LIRC_SET_SEND_CARRIER({}) ignored on {}: {}", freq, path, std::strerror(errno));
    }
    uint32_t duty = static_cast<uint32_t>(duty_cycle * 100.0f);
    (void)::ioctl(fd, LIRC_SET_SEND_DUTY_CYCLE, &duty);

    const ssize_t total = static_cast<ssize_t>(durations.size() * sizeof(uint32_t));
    const ssize_t written = ::write(fd, durations.data(), static_cast<size_t>(total));
    const int wr_errno = errno;
    ::close(fd);
    if (written != total) {
        error = "write " + path + ": " + std::strerror(wr_errno);
        return false;
    }
    return true;
}

}  // namespace

bool IrTransceiver::receive(std::chrono::milliseconds timeout, std::vector<Pulse>& pulses,
                            std::string& error, const std::function<bool()>& should_cancel)
{
    pulses.clear();
    if (const std::string lirc_rx = findLircDevice(false); !lirc_rx.empty()) {
        spdlog::info("[ir] receiving via built-in LIRC {}", lirc_rx);
        if (!receiveViaLirc(lirc_rx, timeout, pulses, should_cancel, error)) {
            return false;
        }
        if (pulses.empty()) {
            error = "no IR signal detected";
            return false;
        }
        return true;
    }
    PinGuard guard(config_.rx_gpio);
    (void)std::system(("pinctrl set " + std::to_string(config_.rx_gpio) + " ip pu >/dev/null 2>&1").c_str());

    std::vector<RawEdge> edges;
    edges.reserve(512);
    bool busy = false;
    if (!receiveViaGpiod(config_.rx_gpio, timeout, edges, should_cancel, busy, error)) {
        if (!busy || !receiveViaGpiomem(config_.rx_gpio, timeout, edges, should_cancel, error)) {
            return false;
        }
        error.clear();
    }

    // Close the final trailing mark if the capture ended while carrier was still active.
    if (!edges.empty() && edges.back().mark) {
        edges.push_back({ false, edges.back().ns + 600'000ULL });
    }

    pulses = edgesToPulses(edges, 120);
    if (pulses.empty()) {
        error = "no IR signal detected";
        return false;
    }
    return true;
}

bool IrTransceiver::transmit(const IrSignal& signal, int repeat_frames, std::string& error)
{
    const auto pulses = encode(signal, std::max(1, repeat_frames));
    const uint32_t hz = signal.frequency ? signal.frequency : 38000U;
    const float duty  = (signal.duty_cycle > 0.05f && signal.duty_cycle < 0.90f) ? signal.duty_cycle : 0.33f;
    return transmitPulses(pulses, hz, duty, error);
}

bool IrTransceiver::transmitPulses(const std::vector<Pulse>& pulses, uint32_t carrier_hz,
                                   float duty_cycle, std::string& error)
{
    if (pulses.empty()) {
        error = "IR pulse train is empty";
        return false;
    }
    if (carrier_hz < 10000 || carrier_hz > 100000) carrier_hz = 38000;
    if (duty_cycle <= 0.05f || duty_cycle >= 0.90f) duty_cycle = 0.33f;

    if (const std::string lirc_tx = findLircDevice(true); !lirc_tx.empty()) {
        spdlog::info("[ir] transmitting via built-in LIRC {} ({} pulses @ {} Hz)",
                     lirc_tx, pulses.size(), carrier_hz);
        return transmitViaLirc(lirc_tx, pulses, carrier_hz, duty_cycle, error);
    }

    PinGuard guard(config_.tx_gpio);
    (void)std::system(("pinctrl set " + std::to_string(config_.tx_gpio) + " op dl >/dev/null 2>&1").c_str());

    gpiod_chip* chip = gpiod_chip_open("/dev/gpiochip0");
    if (!chip) {
        error = std::string("open /dev/gpiochip0: ") + std::strerror(errno);
        return false;
    }

    gpiod_line_settings* settings = gpiod_line_settings_new();
    gpiod_line_config* line_cfg   = gpiod_line_config_new();
    gpiod_request_config* req_cfg = gpiod_request_config_new();
    if (!settings || !line_cfg || !req_cfg) {
        if (req_cfg) gpiod_request_config_free(req_cfg);
        if (line_cfg) gpiod_line_config_free(line_cfg);
        if (settings) gpiod_line_settings_free(settings);
        gpiod_chip_close(chip);
        error = "cannot allocate libgpiod IR TX request";
        return false;
    }

    gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_OUTPUT);
    gpiod_line_settings_set_output_value(settings, GPIOD_LINE_VALUE_INACTIVE);
    unsigned int offset = static_cast<unsigned int>(config_.tx_gpio);
    gpiod_line_config_add_line_settings(line_cfg, &offset, 1, settings);
    gpiod_request_config_set_consumer(req_cfg, "sigil-ir-tx");

    gpiod_line_request* req = gpiod_chip_request_lines(chip, req_cfg, line_cfg);
    gpiod_request_config_free(req_cfg);
    gpiod_line_config_free(line_cfg);
    gpiod_line_settings_free(settings);

    if (!req) {
        error = std::string("request IR TX GPIO") + std::to_string(config_.tx_gpio) + ": " + std::strerror(errno);
        gpiod_chip_close(chip);
        return false;
    }

    const int64_t period_ns = static_cast<int64_t>(1'000'000'000ULL / carrier_hz);
    const int64_t high_ns   = std::max<int64_t>(1000, static_cast<int64_t>(period_ns * duty_cycle));
    const int64_t low_ns    = std::max<int64_t>(1000, period_ns - high_ns);

    auto busyWaitUntil = [](std::chrono::steady_clock::time_point target) {
        while (std::chrono::steady_clock::now() < target) {
        }
    };

    auto timeline = std::chrono::steady_clock::now();
    for (const auto& pulse : pulses) {
        const auto pulse_end = timeline + std::chrono::microseconds(pulse.us);
        if (pulse.on) {
            auto cycle = std::chrono::steady_clock::now();
            while (cycle < pulse_end) {
                gpiod_line_request_set_value(req, offset, GPIOD_LINE_VALUE_ACTIVE);
                cycle += std::chrono::nanoseconds(high_ns);
                busyWaitUntil(std::min(cycle, pulse_end));
                gpiod_line_request_set_value(req, offset, GPIOD_LINE_VALUE_INACTIVE);
                cycle += std::chrono::nanoseconds(low_ns);
                busyWaitUntil(std::min(cycle, pulse_end));
            }
        } else {
            gpiod_line_request_set_value(req, offset, GPIOD_LINE_VALUE_INACTIVE);
            if (pulse.us > 1500) {
                std::this_thread::sleep_until(pulse_end - std::chrono::microseconds(300));
            }
            busyWaitUntil(pulse_end);
        }
        timeline = pulse_end;
    }

    gpiod_line_request_set_value(req, offset, GPIOD_LINE_VALUE_INACTIVE);
    gpiod_line_request_release(req);
    gpiod_chip_close(chip);
    return true;
}

}  // namespace sigil::ir
