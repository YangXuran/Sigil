cmake_minimum_required(VERSION 3.25)

project(sigil VERSION 0.3.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(FATAL_ERROR
        "sigil CLI targets CardputerZero (Linux aarch64). Cross-compile with:\n"
        "  cmake -S . -B build/cp0 -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux-gnu.cmake -DCMAKE_SYSROOT=$PWD/.cache/sdk_bsp-v0.0.4\n"
        "For the macOS desktop Flipper UI simulator, build device-ui/ instead.")
endif()

find_package(Threads REQUIRED)

find_path(GPIOD_INCLUDE_DIR NAMES gpiod.h REQUIRED)
find_library(GPIOD_LIBRARY NAMES gpiod libgpiod.so.3.1.1 libgpiod.so.3 REQUIRED)

add_executable(sigil
    src/main.cpp
    src/core/cap_hw.cpp
    src/core/cap_detector.cpp
    src/rf/cc1101.cpp
    src/rf/nrf24.cpp
    src/rf/edge_capture.cpp
    src/rf/pulses.cpp
    src/rf/capture.cpp
    src/ir/ir_protocol.cpp
    src/ir/ir_transceiver.cpp
    src/storage/flipper_storage.cpp
    src/nfc/st25r3916_driver.cpp
    src/nfc/nfc_types.cpp
    src/nfc/crypto1.cpp
    src/nfc/mifare_classic.cpp
    src/nfc/mfc_key_store.cpp
    src/nfc/nfc_emulator.cpp
    src/nfc/cap_transport.cpp
    src/hal/linux_spi_device.cpp
    src/hal/linux_gpio_line.cpp
    src/hal/cap_spi_overlay.cpp
)

target_include_directories(sigil PRIVATE src src/compat ${GPIOD_INCLUDE_DIR})
target_link_libraries(sigil PRIVATE ${GPIOD_LIBRARY} Threads::Threads m)
target_compile_definitions(sigil PRIVATE GPIOD_V2=1)
target_compile_options(sigil PRIVATE -Wall -Wextra -Wpedantic)

set_target_properties(sigil PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/dist/device")
