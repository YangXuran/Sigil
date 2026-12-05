/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <cstdint>

namespace view {

// Icon font constants
constexpr const char* ICON_SIGN_OUT           = "\uE42A";
constexpr const char* ICON_TEXT_BOLD          = "\uE5BE";
constexpr const char* ICON_MOON               = "\uE330";
constexpr const char* ICON_SUN                = "\uE474";
constexpr const char* ICON_SQUARE_ARROW_LEFT  = "\uE074";
constexpr const char* ICON_SQUARE_ARROW_RIGHT = "\uE076";
constexpr const char* ICON_MINUS              = "\uE32A";
constexpr const char* ICON_PLUS               = "\uE3D4";
constexpr const char* ICON_INFO               = "\uE2CE";
constexpr const char* ICON_WIFI_NONE          = "\uE4F0";
constexpr const char* ICON_WIFI_LOW           = "\uE4EC";
constexpr const char* ICON_WIFI_MEDIUM        = "\uE4EE";
constexpr const char* ICON_WIFI_HIGH          = "\uE4EA";
constexpr const char* ICON_ETHERNET           = "\uEDDE";
constexpr const char* ICON_BAT_FULL           = "\uE7C4";
constexpr const char* ICON_BAT_HIGH           = "\uE7C2";
constexpr const char* ICON_BAT_MEDIUM         = "\uE7C0";
constexpr const char* ICON_BAT_LOW            = "\uE7BE";
constexpr const char* ICON_BAT_EMPTY          = "\uE7C6";
constexpr const char* ICON_BAT_CHARGING       = "\uE0BC";

namespace color {

// Light mode = Classic Flipper Zero Backlit Orange LCD palette!
namespace light {
constexpr uint32_t kPrimary      = 0x111111;
constexpr uint32_t kInfo         = 0x111111;
constexpr uint32_t kSuccess      = 0x111111;
constexpr uint32_t kWarning      = 0x331A00;
constexpr uint32_t kError        = 0x7A0000;
constexpr uint32_t kBody         = 0xFF8200;
constexpr uint32_t kCard         = 0xFF8200;
constexpr uint32_t kAction       = 0xE87400;
constexpr uint32_t kButton       = 0xD46800;
constexpr uint32_t kBorder       = 0x1A1A1A;
constexpr uint32_t kTextPrimary  = 0x111111;
constexpr uint32_t kTextDisabled = 0x6E3800;
} // namespace light

// Dark mode = Flipper Zero Dark OLED + Orange (#FF8200) accents!
namespace dark {
constexpr uint32_t kPrimary      = 0xFF8200;
constexpr uint32_t kInfo         = 0xFFA340;
constexpr uint32_t kSuccess      = 0x5CE0A8;
constexpr uint32_t kWarning      = 0xFFC857;
constexpr uint32_t kError        = 0xFF6B6B;
constexpr uint32_t kBody         = 0x0D0D10;
constexpr uint32_t kCard         = 0x131317;
constexpr uint32_t kAction       = 0x09090B;
constexpr uint32_t kButton       = 0x1C1C22;
constexpr uint32_t kBorder       = 0x383842;
constexpr uint32_t kTextPrimary  = 0xF2F2F5;
constexpr uint32_t kTextDisabled = 0x767682;
} // namespace dark

} // namespace color

} // namespace view
