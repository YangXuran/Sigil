#pragma once

#include <cstdint>

namespace sigil {

struct Pulse {
    bool on = false;
    uint32_t us = 0;
};

}  // namespace sigil
