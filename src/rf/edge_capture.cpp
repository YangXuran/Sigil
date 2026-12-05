#include "rf/edge_capture.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <vector>

namespace sigil {

EdgeCapture::~EdgeCapture()
{
    close();
}

bool EdgeCapture::open(int gpio, std::string& error)
{
    close();

    chip_ = gpiod_chip_open("/dev/gpiochip0");
    if (!chip_) {
        error = std::string("open /dev/gpiochip0: ") + std::strerror(errno);
        return false;
    }

    gpiod_line_settings* settings        = gpiod_line_settings_new();
    gpiod_line_config* line_config       = gpiod_line_config_new();
    gpiod_request_config* request_config = gpiod_request_config_new();
    if (!settings || !line_config || !request_config) {
        error = "cannot allocate libgpiod objects";
        close();
        return false;
    }

    gpiod_line_settings_set_direction(settings, GPIOD_LINE_DIRECTION_INPUT);
    gpiod_line_settings_set_edge_detection(settings, GPIOD_LINE_EDGE_BOTH);
    gpiod_line_settings_set_event_clock(settings, GPIOD_LINE_CLOCK_MONOTONIC);

    unsigned int offset = static_cast<unsigned int>(gpio);
    if (gpiod_line_config_add_line_settings(line_config, &offset, 1, settings) < 0) {
        error = "gpiod_line_config_add_line_settings failed";
        gpiod_request_config_free(request_config);
        gpiod_line_config_free(line_config);
        gpiod_line_settings_free(settings);
        close();
        return false;
    }

    gpiod_request_config_set_consumer(request_config, "sigil-capture");
    request_ = gpiod_chip_request_lines(chip_, request_config, line_config);

    gpiod_request_config_free(request_config);
    gpiod_line_config_free(line_config);
    gpiod_line_settings_free(settings);

    if (!request_) {
        error = std::string("cannot request GPIO") + std::to_string(gpio) + ": " + std::strerror(errno);
        close();
        return false;
    }

    buffer_ = gpiod_edge_event_buffer_new(256);
    if (!buffer_) {
        error = "cannot allocate the edge event buffer";
        close();
        return false;
    }

    gpio_ = gpio;
    return true;
}

void EdgeCapture::close()
{
    if (buffer_) {
        gpiod_edge_event_buffer_free(buffer_);
        buffer_ = nullptr;
    }
    if (request_) {
        gpiod_line_request_release(request_);
        request_ = nullptr;
    }
    if (chip_) {
        gpiod_chip_close(chip_);
        chip_ = nullptr;
    }
    gpio_ = -1;
}

std::vector<Pulse> EdgeCapture::collect(std::chrono::milliseconds duration, uint32_t min_pulse_us,
                                        const std::function<bool()>& should_cancel)
{
    std::vector<Pulse> pulses;
    if (!request_ || !buffer_) return pulses;

    struct Edge {
        bool high;
        uint64_t ns;
    };
    std::vector<Edge> edges;
    edges.reserve(8192);

    const auto deadline = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < deadline) {
        if (should_cancel && should_cancel()) break;
        const auto remaining = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                   deadline - std::chrono::steady_clock::now())
                                   .count();
        const auto wait_ns = std::min<int64_t>(remaining, 50'000'000);
        const int ready = gpiod_line_request_wait_edge_events(request_, wait_ns);
        if (ready < 0) break;
        if (ready == 0) continue;
        const int count = gpiod_line_request_read_edge_events(request_, buffer_, 256);
        if (count <= 0) continue;
        for (int i = 0; i < count; ++i) {
            gpiod_edge_event* event = gpiod_edge_event_buffer_get_event(buffer_, static_cast<unsigned long>(i));
            if (!event) continue;
            const bool high = gpiod_edge_event_get_event_type(event) == GPIOD_EDGE_EVENT_RISING_EDGE;
            edges.push_back({ high, gpiod_edge_event_get_timestamp_ns(event) });
        }
        if (edges.size() > 200000) break;   // runaway noise guard
    }

    pulses.reserve(edges.size());
    for (size_t i = 1; i < edges.size(); ++i) {
        const uint64_t dt_ns = edges[i].ns - edges[i - 1].ns;
        const uint32_t us    = static_cast<uint32_t>(dt_ns / 1000);
        if (us < min_pulse_us) continue;    // the datasheet warns about 37 ns slicer glitches
        pulses.push_back({ edges[i - 1].high, us });
    }
    return pulses;
}

}  // namespace sigil
