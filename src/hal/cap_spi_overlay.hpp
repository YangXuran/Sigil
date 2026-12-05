#pragma once

#include <atomic>
#include <string>

namespace sigil::hal {

bool ensureCapSpiOverlay(const std::string& expectedDevice, std::string& error,
                         const std::atomic_bool* cancel = nullptr);

}  // namespace sigil::hal
