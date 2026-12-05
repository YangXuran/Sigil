/* SPDX-License-Identifier: MIT */
#pragma once

#include "base_screen.h"

#include <array>

namespace screen {

class FlipperScreen : public BaseScreen {
public:
    FlipperScreen(viewmodel::BaseViewModel& vm, app::AssetManager& assets);
    ~FlipperScreen() override;

protected:
    void build_content(lv_obj_t* content) override;

private:
    struct MenuRowWidgets {
        lv_obj_t* box   = nullptr;
        lv_obj_t* label = nullptr;
        lv_obj_t* badge = nullptr;
    };

    void sync_state();
    static void observer_cb(lv_observer_t* observer, lv_subject_t* subject);
    static void row_click_cb(lv_event_t* event);

    lv_obj_t* list_panel_ = nullptr;
    lv_obj_t* tool_panel_ = nullptr;
    std::array<MenuRowWidgets, viewmodel::BaseViewModel::kVisibleRows> rows_{};
    lv_obj_t* eyebrow_   = nullptr;
    lv_obj_t* primary_   = nullptr;
    lv_obj_t* secondary_ = nullptr;
    lv_obj_t* bar_       = nullptr;
    lv_obj_t* divider_   = nullptr;
    lv_obj_t* status_    = nullptr;

    lv_observer_t* mode_obs_  = nullptr;
    lv_observer_t* sel_obs_   = nullptr;
    lv_observer_t* vis_obs_   = nullptr;
    lv_observer_t* theme_obs_ = nullptr;
};

} // namespace screen
