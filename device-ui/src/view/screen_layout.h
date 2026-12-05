/* SPDX-License-Identifier: MIT */
#pragma once

#include "lvgl.h"

namespace view {

// Single source of truth for the 320x170 page grid. Pages use content-relative coordinates;
// changing the bars here resizes every page without touching its individual implementation.
class ScreenLayout final {
public:
    ScreenLayout() = delete;

    static constexpr int kScreenWidth = 320;
    static constexpr int kScreenHeight = 170;
    static constexpr int kTitleBarHeight = 22;
    static constexpr int kNavBarHeight = 24;
    static constexpr int kContentY = kTitleBarHeight;
    static constexpr int kContentHeight = kScreenHeight - kTitleBarHeight - kNavBarHeight;

    static constexpr int kPagePadding = 10;
    static constexpr int kContentWidth = kScreenWidth - 2 * kPagePadding;
    static constexpr int kEyebrowY = 4;
    static constexpr int kPrimaryValueY = 19;
    static constexpr int kStatusY = 96;
    static constexpr int kFooterY = 110;
    static constexpr int kStatusFontSize = 10;
    static constexpr int kFooterFontSize = 9;

    static constexpr int kNavButtonWidth = 48;
    static constexpr int kNavButtonHeight = 22;
    static constexpr int kNavHorizontalPadding = 6;
    static constexpr int kTitleHorizontalPadding = 8;
    static constexpr int kTitleStatusWidth = 160;

    static void configure_content(lv_obj_t* content) {
        lv_obj_set_size(content, LV_PCT(100), kContentHeight);
        lv_obj_align(content, LV_ALIGN_TOP_MID, 0, kContentY);
    }

    static void configure_title_bar(lv_obj_t* bar) {
        lv_obj_set_size(bar, LV_PCT(100), kTitleBarHeight);
        lv_obj_align(bar, LV_ALIGN_TOP_MID, 0, 0);
    }

    static void configure_nav_bar(lv_obj_t* bar) {
        lv_obj_set_size(bar, LV_PCT(100), kNavBarHeight);
        lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_pad_hor(bar, kNavHorizontalPadding, 0);
    }

    static_assert(kContentHeight == 124, "Compact bars must preserve the expanded content grid");
    static_assert(kStatusY + 12 <= kFooterY, "Status and footer rows must not overlap");
    static_assert(kFooterY + 12 <= kContentHeight, "Footer must remain inside the content area");
};

// Compatibility for platform code that already uses these dimensions.
constexpr int kScreenWidth = ScreenLayout::kScreenWidth;
constexpr int kScreenHeight = ScreenLayout::kScreenHeight;
constexpr int kTitleBarHeight = ScreenLayout::kTitleBarHeight;
constexpr int kNavBarHeight = ScreenLayout::kNavBarHeight;

} // namespace view
