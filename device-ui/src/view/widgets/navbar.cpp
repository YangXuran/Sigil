/* SPDX-License-Identifier: MIT */
#include "navbar.h"
#include "asset_manager.h"
#include "bindings.h"
#include "linux_input.h"
#include "theme.h"
#include "ui_const.h"

#include <cstring>

namespace view::widgets {

NavBar::NavBar(lv_obj_t* parent, viewmodel::BaseViewModel& vm, app::AssetManager& assets)
    : BaseWidgets(parent), view_model_(vm), assets_(assets) {}

NavBar::~NavBar()
{
    for (std::size_t i = 0; i < buttons_.size(); ++i) {
        if (buttons_[i]) platform::unregister_nav_button(i, buttons_[i]->root());
        if (observers_[i]) lv_observer_remove(observers_[i]);
    }
}

void NavBar::build()
{
    if (core_obj_) return;
    core_obj_ = lv_obj_create(parent_);
    lv_obj_remove_style_all(core_obj_);
    ScreenLayout::configure_nav_bar(core_obj_);
    lv_obj_clear_flag(core_obj_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(core_obj_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(core_obj_, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    reactive::bind_theme(core_obj_, view_model_.dark_mode_subject(), reactive::ThemeRole::Bar);

    auto* font = assets_.load_standard_font(10, app::StandardFontWeight::Regular);
    for (std::size_t i = 0; i < buttons_.size(); ++i) {
        buttons_[i] = std::make_unique<IconButton>(
            core_obj_, view_model_,
            58, ScreenLayout::kNavButtonHeight, "",
            font ? font : &lv_font_montserrat_10,
            lv_color_hex(0x111111), lv_color_hex(0xFF8200),
            softkey_cb, &view_model_, false);
        buttons_[i]->build();
        lv_obj_set_user_data(buttons_[i]->root(), reinterpret_cast<void*>(i));
        lv_obj_set_style_radius(buttons_[i]->root(), 3, 0);
        platform::register_nav_button(i, buttons_[i]->root());
    }
    for (std::size_t i = 0; i < buttons_.size(); ++i) {
        observers_[i] = reactive::observe_obj(core_obj_, view_model_.softkey_subject(i), update_cb, this);
    }
    update_buttons();
}

void NavBar::update_buttons()
{
    for (std::size_t i = 0; i < buttons_.size(); ++i) {
        if (!buttons_[i]) continue;
        const char* txt = lv_subject_get_string(view_model_.softkey_subject(i));
        buttons_[i]->set_text(txt ? txt : "");
        const bool empty = (!txt || txt[0] == '\0');
        buttons_[i]->set_enabled(!empty);
        if (empty) {
            lv_obj_set_style_opa(buttons_[i]->root(), LV_OPA_0, 0);
        } else {
            lv_obj_set_style_opa(buttons_[i]->root(), LV_OPA_COVER, 0);
        }
    }
}

void NavBar::softkey_cb(lv_event_t* event)
{
    auto* vm = static_cast<viewmodel::BaseViewModel*>(lv_event_get_user_data(event));
    auto* button = lv_event_get_target_obj(event);
    const auto index = static_cast<std::size_t>(reinterpret_cast<uintptr_t>(lv_obj_get_user_data(button)));
    if (vm && index < viewmodel::BaseViewModel::kSoftKeyCount) {
        vm->trigger_softkey(index);
    }
}

void NavBar::update_cb(lv_observer_t* observer, lv_subject_t*)
{
    auto* self = static_cast<NavBar*>(lv_observer_get_user_data(observer));
    if (self) self->update_buttons();
}

} // namespace view::widgets
