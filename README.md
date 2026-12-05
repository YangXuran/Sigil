# Sigil

A streamlined multi-protocol RF, NFC, Infrared, and 2.4 GHz hardware toolkit for **M5Stack CardputerZero** (Raspberry Pi CM0 / aarch64 Linux).

Sigil automatically probes the attached expansion Cap at startup and adapts both its LVGL device UI and hardware drivers accordingly.

## Supported Hardware

| Hardware Module | Enabled Apps | Notes |
| --- | --- | --- |
| **NFC + CC1101 Cap** (ST25R3916 + CC1101) | `Sub-GHz`, `NFC`, `Settings` | Multi-band Sub-GHz (`315 / 433.42 / 433.92 / 868.35 / 915 MHz`), ST25R3916 NFC reader/writer/emulator |
| **CC1101 + IR + nRF24 3-in-1 Cap** | `Sub-GHz`, `Infrared`, `2.4G nRF24`, `Settings` | Fixed `433.92 MHz` SPI-FIFO Sub-GHz, nRF24L01+ 2.4 GHz scanner/sniffer, Infrared |
| **CardputerZero Built-in IR** | `Infrared` | Automatically uses kernel LIRC (`/dev/lirc0` TX on BCM12, `/dev/lirc1` RX on BCM13) when present, with GPIO fallback |

## Features

- **Sub-GHz (`CC1101`)**
  - OOK/ASK decode and replay (Princeton, Came, Nice FLO, EV1527, RAW)
  - Multi-frequency / band-sweep Frequency Analyzer with live RSSI
  - Interoperable `.sub` file storage (`~/sigil/saved/subghz/`)
- **NFC (`ST25R3916`)**
  - ISO14443-A / NTAG / Type 2 read & write
  - MIFARE Classic 1K dictionary attack & full sector dump
  - Gen1a (`0x40/0x43`) magic card cloning
  - Passive Target Card Emulation (UID/ATQA/SAK, Type 2/NTAG, experimental Crypto1)
  - `.nfc` text format & `.mfd` binary dump support (`~/sigil/saved/nfc/`)
- **Infrared (`LIRC` / `GPIO`)**
  - NEC, NECext, Samsung32, SIRC, and RAW capture & transmit
  - `.ir` file storage (`~/sigil/saved/ir/`)
- **2.4 GHz (`nRF24L01+`)**
  - `2400–2500 MHz` (CH 0–100) RPD carrier spectrum scanner
  - Channel sniffer & packet replay (`.nrf` storage in `~/sigil/saved/nrf24/`)
- **Adaptive Device UI (`LVGL`, 240×135)**
  - Dark OLED & Classic Backlit Orange LCD themes
  - CardputerZero keyboard navigation (`F`/`X`/`Z`/`C` or arrows, `Enter`, `Esc`, `S` Save, `W` Write, `D` Delete)
  - Desktop SDL simulator (`SIGIL_UI_AUTOTEST=1` & `SIGIL_SIM_CAP=nfc|dual`)

## Building

### Prerequisites

- CMake ≥ 3.16, Ninja
- For desktop simulator: SDL2 (`libsdl2-dev` / Homebrew `sdl2`)
- For CardputerZero cross-compile: `aarch64-linux-gnu-g++` + CM0 BSP sysroot in `.cache/sdk_bsp-v0.0.4`

### Build Commands

```bash
# Build desktop simulator (build/sim/sigil_ui)
./tools/build.sh sim

# Run headless UI autotest
SIGIL_UI_AUTOTEST=1 ./build/sim/sigil_ui

# Cross-compile CardputerZero binaries (dist/device/sigil and dist/device/sigil_ui)
./tools/build.sh device
```

## Deploying to CardputerZero

```bash
SIGIL_DEVICE=user@cardputerzero.local SIGIL_SSH_PASS=your_password ./tools/deploy.sh --run
```

## CLI Reference

```text
sigil selftest
sigil subghz-analyzer [--secs 8]
sigil subghz-read     [--freq 433920] [--raw] [--secs 15] [--out FILE.sub]
sigil subghz-send     FILE.sub [--repeat 5] [--dbm -10]
sigil ir-read         [--secs 15] [--out FILE.ir]
sigil ir-send         FILE.ir [--repeat 2]
sigil nfc-read        [--secs 15] [--out FILE.nfc]
sigil nfc-write       FILE.nfc [--secs 15]
sigil nfc-emulate     FILE.nfc [--secs 60]
sigil nrf-scan        [--secs 5]
sigil nrf-sniff       [--ch 42] [--secs 20] [--out FILE.nrf]
sigil nrf-send        FILE.nrf [--repeat 5] [--dbm -6]
sigil list            [subghz|ir|nfc|nrf24]
```

## Architecture

- `src/core/` — Cap hardware power/GPIO control (`cap_hw.*`) and automatic module detection (`cap_detector.*`)
- `src/rf/` — CC1101, nRF24L01+, OOK pulse codecs, and GPIO/FIFO capture
- `src/nfc/` — ST25R3916 SPI driver, ISO14443-A, MIFARE Classic Crypto1, and Passive Target emulator
- `src/ir/` — Linux LIRC / GPIO IR transceiver and protocol codecs
- `src/storage/` — `.sub`, `.ir`, `.nfc`, `.nrf`, and `.mfd` persistence
- `device-ui/` — LVGL MVVM UI (`model`, `viewmodel`, `view`, `backend`)

## Note on File Formats

All hardware drivers, protocol codecs, and UI code are independently implemented in C++. Sigil supports plain-text `.sub`, `.ir`, and `.nfc` file formats for interoperability.
